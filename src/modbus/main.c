/* plc-modbus: a Modbus TCP server for SCADA.
 *
 * Serves the PLC's inputs, outputs, state and scan timing (from plc-iomgr's
 * devctl PLC_DCMD_SNAPSHOT and plc-scan's shared memory), and takes START and
 * STOP, which press the same buttons as the web HMI: timed forces in
 * plc-iomgr. The register map is in modbus.h.
 *
 * One thread, select() over up to -c clients; a client idle for 60 s, or
 * whose request is not whole 5 s after its first byte, is dropped, and when
 * all slots are taken a new client replaces the one idle longest. It runs at
 * a normal priority: the PLC never waits for it. There is no login (Modbus
 * has none), so:
 *   - it is read-only unless started with -W (START and STOP coils);
 *   - -A addr/prefix (repeatable) lists the clients that may connect; the
 *     others are closed at once. No -A: anyone (a development run).
 * With -U it gives up root once the port is bound; plc-iomgr then lets it
 * read and press START/STOP, nothing else (plc_access.h).
 *
 * Usage: plc-modbus [-p port] [-a address] [-c max_clients] [-U uid:gid] [-W] [-A addr/prefix]...
 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "hmi_api.h"
#include "modbus.h"
#include "net_guard.h"
#include "plc_access.h"
#include "plc_io.h"
#include "plc_shm.h"

#define PRESS_MS    250      /* a button pressed again sooner is already pressed */
#define MAX_CLIENTS 64

typedef struct {
    int      fd;
    size_t   used;
    uint64_t last_ms;
    uint64_t frame_ms;       /* when the incomplete request in buf began */
    char     peer[48];
    uint8_t  buf[MB_ADU_MAX];
} client_t;

static volatile sig_atomic_t g_stop;
static int g_io_fd = -1;
static const plc_scan_shm_t *g_scan;
static int g_writes;                 /* -W: the command coils may be written */
static ng_allow_t g_allow;           /* -A */
static ng_ratelimit_t g_log_rl;      /* connection log lines */

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* A connection log line, rate-limited: a client connecting in a loop must
 * not fill the disk. Commands are logged by press(), always. */
static void conn_log(const char *fmt, ...)
{
    unsigned held;
    int ok = ng_log_ok(&g_log_rl, now_ms(), &held);
    if (held > 0) {
        printf("plc-modbus: %u connection messages suppressed\n", held);
    }
    if (ok) {
        va_list ap;
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
    }
    fflush(stdout);
}

static int io_fd(void)
{
    if (g_io_fd == -1) {
        g_io_fd = open(PLC_IO_PATH, O_RDWR | O_CLOEXEC);
    }
    return g_io_fd;
}

static void io_drop(void)
{
    if (g_io_fd != -1) {
        close(g_io_fd);
        g_io_fd = -1;
    }
}

/* A command to plc-iomgr; retried once on a new fd if it restarted. */
static int io_write(const char *line)
{
    size_t n = strlen(line);
    for (int attempt = 0; attempt < 2; attempt++) {
        int fd = io_fd();
        if (fd == -1) {
            return -1;
        }
        if (write(fd, line, n) == (ssize_t)n) {
            return 0;
        }
        io_drop();
    }
    return -1;
}

static int alive(int32_t pid)
{
    return pid > 0 && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

/* A fresh image for each request: a few microseconds of devctl and a copy. */
static void gather(mb_image_t *img)
{
    static plc_io_snapshot_t io;
    static plc_scan_shm_t scan;
    int io_ok = 0, scan_ok = 0;

    /* After plc-iomgr restarts, the old fd fails once: retry on a new one. */
    for (int attempt = 0; attempt < 2 && !io_ok; attempt++) {
        int fd = io_fd();
        if (fd == -1) {
            break;
        }
        if (devctl(fd, PLC_DCMD_SNAPSHOT, &io, sizeof io, NULL) == EOK) {
            io_ok = 1;
        } else {
            io_drop();
        }
    }
    static uint64_t next_map_ms;
    if (g_scan == NULL && now_ms() >= next_map_ms) {
        g_scan = plc_shm_map(PLC_SHM_SCAN, sizeof *g_scan, 0);
        next_map_ms = now_ms() + 1000;   /* plc-scan not up yet: try again in 1 s */
    }
    if (g_scan != NULL && g_scan->magic == PLC_SHM_MAGIC &&
        plc_shm_read(g_scan, &g_scan->seq, &scan, offsetof(plc_scan_shm_t, ring)) == 0) {
        scan_ok = alive(scan.pid);
    }
    mb_build_image(&io, io_ok, &scan, scan_ok, img);
}

/* Press the buttons; 0 if all were pressed. A press lasts 500 ms in
 * plc-iomgr, so one within PRESS_MS of the last is already in effect: it is
 * not sent again, which also keeps a flooding client out of plc-iomgr and
 * the log. */
static int press(uint32_t cmds, const char *peer)
{
    static const struct { uint32_t cmd; const char *button; } map[] = {
        { MB_CMD_STOP, "stop" },
        { MB_CMD_START, "start" },
    };
    static uint64_t last_ms[2];
    if (cmds & MB_CMD_STOP) {
        cmds = MB_CMD_STOP;   /* START and STOP together: only STOP */
    }
    uint64_t now = now_ms();
    int rc = 0;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        if (cmds & map[i].cmd) {
            if (last_ms[i] != 0 && now < last_ms[i] + PRESS_MS) {
                continue;
            }
            const hmi_button_t *b = hmi_button(map[i].button);
            if (b == NULL || b->press == NULL || io_write(b->press) != 0) {
                rc = -1;
                continue;
            }
            last_ms[i] = now;
            printf("plc-modbus: %s from %s\n", map[i].button, peer);
            fflush(stdout);
        }
    }
    return rc;
}

/* Never waits: a client that does not read its replies fills its socket
 * buffer, and is dropped rather than stalling everyone else. */
static int send_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_DONTWAIT);
        if (w <= 0) {
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void drop(client_t *c, const char *why)
{
    conn_log("plc-modbus: %s disconnected (%s)\n", c->peer, why);
    close(c->fd);
    c->fd = -1;
}

/* Answer every complete request in the client's buffer. */
static void serve(client_t *c)
{
    ssize_t n = recv(c->fd, c->buf + c->used, sizeof c->buf - c->used, 0);
    if (n <= 0) {
        drop(c, n == 0 ? "closed" : strerror(errno));
        return;
    }
    if (c->used == 0) {
        c->frame_ms = now_ms();
    }
    c->used += (size_t)n;
    c->last_ms = now_ms();

    for (;;) {
        int len = mb_adu_len(c->buf, c->used);
        if (len == 0) {
            return;   /* wait for the rest */
        }
        if (len < 0) {
            drop(c, "not Modbus TCP");
            return;
        }
        static mb_image_t img;
        static uint8_t resp[MB_ADU_MAX];
        uint32_t cmds;
        gather(&img);
        size_t rlen = mb_answer(&img, g_writes, c->buf, (size_t)len, resp, &cmds);
        if (cmds != 0 && press(cmds, c->peer) != 0) {
            rlen = mb_exception(c->buf, MB_EX_DEVICE, resp);
        }
        if (send_all(c->fd, resp, rlen) != 0) {
            drop(c, "send failed");
            return;
        }
        c->used -= (size_t)len;
        memmove(c->buf, c->buf + len, c->used);
        c->frame_ms = c->used > 0 ? now_ms() : 0;
    }
}

static void accept_client(int lfd, client_t *clients, int max)
{
    struct sockaddr_in sin;
    socklen_t slen = sizeof sin;
    int fd = accept(lfd, (struct sockaddr *)&sin, &slen);
    if (fd == -1) {
        if (errno == EMFILE || errno == ENFILE) {
            /* The connection stays queued and select() would wake at once
             * again: do not spin. */
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
        return;
    }
    char peer[48];
    uint32_t addr = ntohl(sin.sin_addr.s_addr);
    ng_format_peer(peer, sizeof peer, addr, ntohs(sin.sin_port));
    if (!ng_allowed(&g_allow, addr)) {
        conn_log("plc-modbus: %s refused (not in the -A list)\n", peer);
        close(fd);
        return;
    }
    if (fd >= FD_SETSIZE) {
        conn_log("plc-modbus: %s refused (no descriptor for select)\n", peer);
        close(fd);
        return;
    }

    client_t *c = NULL;
    for (int i = 0; i < max; i++) {
        if (clients[i].fd == -1) {
            c = &clients[i];
            break;
        }
    }
    if (c == NULL) {
        /* Full: the client idle longest makes room. Refusing the new one
         * instead would let a few idle sockets lock the SCADA out. */
        uint64_t last[MAX_CLIENTS];
        for (int i = 0; i < max; i++) {
            last[i] = clients[i].last_ms;
        }
        c = &clients[mb_evict(last, max)];
        drop(c, "idle longest, room for a new client");
    }
    struct timeval tv = { 1, 0 };
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    c->fd = fd;
    c->used = 0;
    c->frame_ms = 0;
    c->last_ms = now_ms();
    memcpy(c->peer, peer, sizeof c->peer);
    conn_log("plc-modbus: %s connected\n", peer);
}

int main(int argc, char **argv)
{
    int port = MB_PORT;
    const char *addr = "0.0.0.0";
    int max = 8;
    const char *drop_to = NULL;
    uint32_t uid = 0, gid = 0;
    int c;
    while ((c = getopt(argc, argv, "p:a:c:U:WA:h")) != -1) {
        switch (c) {
        case 'p': port = atoi(optarg); break;
        case 'a': addr = optarg; break;
        case 'c': max = atoi(optarg); break;
        case 'U': drop_to = optarg; break;
        case 'W': g_writes = 1; break;
        case 'A':
            if (ng_allow_add(&g_allow, optarg) != 0) {
                fprintf(stderr, "plc-modbus: -A %s: not addr/prefix, or more than %d\n", optarg, NG_ALLOW_MAX);
                return EXIT_FAILURE;
            }
            break;
        default:
            fprintf(stderr, "usage: %s [-p port (502)] [-a address (0.0.0.0)] [-c max clients (8)] [-U uid:gid]\n"
                            "          [-W (START/STOP coils writable)] [-A client addr/prefix, repeatable]\n",
                    argv[0]);
            return EXIT_FAILURE;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;   /* no SA_RESTART: select() returns EINTR */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)port);
    if (port < 1 || port > 65535 || max < 1 || max > MAX_CLIENTS ||
        inet_pton(AF_INET, addr, &sin.sin_addr) != 1) {
        fprintf(stderr, "bad port, address or client count (1..%d)\n", MAX_CLIENTS);
        return EXIT_FAILURE;
    }
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    if (lfd == -1 || setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == -1 ||
        bind(lfd, (struct sockaddr *)&sin, sizeof sin) == -1 || listen(lfd, 8) == -1 ||
        lfd >= FD_SETSIZE) {
        perror("listen");
        return EXIT_FAILURE;
    }
    if (drop_to != NULL && (plc_parse_ids(drop_to, &uid, &gid) != 0 || setgroups(0, NULL) == -1 ||
                            setgid((gid_t)gid) == -1 || setuid((uid_t)uid) == -1)) {
        fprintf(stderr, "plc-modbus: dropping root to %s failed: %s\n", drop_to, strerror(errno));
        return EXIT_FAILURE;
    }

    static client_t clients[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = -1;
    }
    printf("plc-modbus: Modbus TCP on %s:%d, up to %d clients, uid %d, %s\n", addr, port, max, (int)getuid(),
           g_writes ? "START/STOP writable (-W)" : "read-only");
    if (g_allow.n == 0) {
        printf("plc-modbus: clients from any address (no -A)\n");
    }
    for (int i = 0; i < g_allow.n; i++) {
        char net[24];
        ng_format_net(net, sizeof net, &g_allow.net[i]);
        printf("plc-modbus: clients allowed from %s\n", net);
    }
    fflush(stdout);

    while (!g_stop) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(lfd, &rd);
        int top = lfd;
        for (int i = 0; i < max; i++) {
            if (clients[i].fd != -1) {
                FD_SET(clients[i].fd, &rd);
                top = clients[i].fd > top ? clients[i].fd : top;
            }
        }
        struct timeval tv = { 1, 0 };
        int n = select(top + 1, &rd, NULL, NULL, &tv);
        if (n < 0) {
            continue;   /* EINTR: g_stop is checked above */
        }
        if (n > 0 && FD_ISSET(lfd, &rd)) {
            accept_client(lfd, clients, max);
        }
        for (int i = 0; i < max; i++) {
            client_t *cl = &clients[i];
            if (cl->fd != -1 && n > 0 && FD_ISSET(cl->fd, &rd)) {
                serve(cl);
            }
            /* Every time, also after serve(): a client trickling a byte at
             * a time is always readable, and must still be timed out. */
            const char *why = cl->fd != -1 ? mb_timed_out(cl->used, cl->frame_ms, cl->last_ms, now_ms()) : NULL;
            if (why != NULL) {
                drop(cl, why);
            }
        }
        unsigned held = ng_log_held(&g_log_rl, now_ms());
        if (held > 0) {
            printf("plc-modbus: %u connection messages suppressed\n", held);
            fflush(stdout);
        }
    }

    for (int i = 0; i < max; i++) {
        if (clients[i].fd != -1) {
            close(clients[i].fd);
        }
    }
    close(lfd);
    if (g_log_rl.held > 0) {
        printf("plc-modbus: %u connection messages suppressed\n", g_log_rl.held);
    }
    printf("plc-modbus: stopped\n");
    return EXIT_SUCCESS;
}
