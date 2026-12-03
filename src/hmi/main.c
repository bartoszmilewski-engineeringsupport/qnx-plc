/* plc-hmi: a web HMI for the conveyor.
 *
 * A small HTTP server (one request at a time, no threads) that serves the
 * operator page hmi.html, the 3D plant view plant3d.html with its script
 * and model, and a JSON API the pages poll:
 *   - I/O and PLC state from plc-iomgr (devctl PLC_DCMD_SNAPSHOT),
 *   - a picture of the plant from plc-sim and the scan timing from plc-scan,
 *     both read from shared memory without disturbing either,
 *   - pushbuttons, which force inputs in plc-iomgr like the field buttons,
 *     and fault injection, which signals plc-sim.
 * The protocol is in hmi_api.h.
 *
 * It runs at a normal priority: the HMI is for people and may be slow; the
 * PLC does not wait for it. There is no login: keep it on a trusted network.
 *
 * Usage: plc-hmi [-p port] [-a address] [-d dir of the pages]
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "hmi_api.h"
#include "plc_io.h"
#include "plc_shm.h"

#define REQ_MAX     4096
#define BODY_MAX    32768
#define JITTER_MAX  1000     /* intervals per /api/jitter answer */
#define REQ_DEADLINE_MS 1000   /* a whole request must arrive within this */
#define REPLY_DEADLINE_MS 1000 /* and an API reply must be sent within this */
#define FILE_DEADLINE_MS 5000  /* a page, script or model (1.1 MB in all) */

static volatile sig_atomic_t g_stop;
static const char *g_dir = "/tmp/plc";
static int g_io_fd = -1;
static uint64_t g_send_deadline;   /* now_ms() by which the reply must be out */
static const plc_sim_shm_t *g_sim;
static const plc_scan_shm_t *g_scan;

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

static int io_write(const char *line)
{
    int fd = io_fd();
    if (fd == -1) {
        return -1;
    }
    size_t n = strlen(line);
    if (write(fd, line, n) != (ssize_t)n) {
        io_drop();
        return -1;
    }
    return 0;
}

static int alive(int32_t pid)
{
    return pid > 0 && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

static void gather(hmi_view_t *v)
{
    memset(v, 0, sizeof *v);

    int fd = io_fd();
    if (fd != -1) {
        if (devctl(fd, PLC_DCMD_SNAPSHOT, &v->io, sizeof v->io, NULL) == EOK) {
            v->io_ok = 1;
        } else {
            io_drop();   /* plc-iomgr went away; reopen next time */
        }
    }

    if (g_sim == NULL) {
        g_sim = plc_shm_map(PLC_SHM_SIM, sizeof *g_sim, 0);
    }
    if (g_sim != NULL && g_sim->magic == PLC_SHM_MAGIC &&
        plc_shm_read(g_sim, &g_sim->seq, &v->sim, sizeof v->sim) == 0) {
        v->sim_ok = alive(v->sim.pid);
    }

    if (g_scan == NULL) {
        g_scan = plc_shm_map(PLC_SHM_SCAN, sizeof *g_scan, 0);
    }
    if (g_scan != NULL && g_scan->magic == PLC_SHM_MAGIC &&
        plc_shm_read(g_scan, &g_scan->seq, &v->scan, offsetof(plc_scan_shm_t, ring)) == 0) {
        v->scan_ok = alive(v->scan.pid);
    }
}

static int send_all(int fd, const char *p, size_t n)
{
    /* SO_SNDTIMEO limits one send(); a client that keeps reading a few
     * bytes at a time would restart it forever. The deadline bounds the
     * whole reply, so no client holds the single-threaded server. */
    while (n > 0) {
        if (now_ms() > g_send_deadline) {
            return -1;
        }
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) {
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void respond_head(int fd, int code, const char *type, size_t len, int cacheable)
{
    const char *text = code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 404 ? "Not Found"
                     : code == 405 ? "Method Not Allowed"
                     : code == 400 ? "Bad Request" : "Service Unavailable";
    char head[256];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: %s\r\nConnection: close\r\n\r\n",
                     code, text, type, len, cacheable ? "max-age=600" : "no-store");
    send_all(fd, head, (size_t)n);
}

static void respond(int fd, int code, const char *type, const char *body, size_t len)
{
    respond_head(fd, code, type, len, 0);
    send_all(fd, body, len);
}

static void respond_json(int fd, int code, const char *body)
{
    respond(fd, code, "application/json", body, strlen(body));
}

/* A file from the table in hmi_api.c, streamed: the pages are read on every
 * request, so they can be edited live; the model and script are large. */
static void serve_file(int fd, const hmi_request_t *r)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_dir, r->file);
    int f = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (f == -1 || fstat(f, &st) == -1 || !S_ISREG(st.st_mode)) {
        if (f != -1) {
            close(f);
        }
        fprintf(stderr, "plc-hmi: %s: %s\n", path, f == -1 ? strerror(errno) : "not a file");
        respond(fd, 404, "text/plain", "not found\n", 10);
        return;
    }
    g_send_deadline = now_ms() + FILE_DEADLINE_MS;
    respond_head(fd, 200, r->type, (size_t)st.st_size, r->cacheable);
    static char buf[16384];
    off_t left = st.st_size;
    while (left > 0) {
        ssize_t n = read(f, buf, sizeof buf);
        /* A read error, or a client too slow for FILE_DEADLINE_MS, ends it:
         * the server must not hang on one client. */
        if (n <= 0 || send_all(fd, buf, (size_t)n) != 0) {
            break;
        }
        left -= n;
    }
    close(f);
}

static void serve_state(int fd)
{
    static hmi_view_t v;
    static char body[BODY_MAX];
    gather(&v);
    v.uptime_ms = now_ms();
    int n = hmi_state_json(&v, body, sizeof body);
    if (n < 0) {
        respond_json(fd, 503, "{\"ok\":false,\"error\":\"too big\"}");
        return;
    }
    respond(fd, 200, "application/json", body, (size_t)n);
}

static void serve_jitter(int fd, uint64_t since)
{
    static int32_t dev[JITTER_MAX];
    static char body[BODY_MAX];
    if (g_scan == NULL) {
        g_scan = plc_shm_map(PLC_SHM_SCAN, sizeof *g_scan, 0);
    }
    size_t count = 0;
    uint32_t period_us = 0;
    int32_t pid = 0;
    if (g_scan != NULL && g_scan->magic == PLC_SHM_MAGIC) {
        count = plc_shm_ring_read(g_scan, &since, dev, JITTER_MAX);
        period_us = g_scan->period_us;
        pid = g_scan->pid;
    }
    int n = hmi_jitter_json(since, period_us, pid, dev, count, body, sizeof body);
    if (n < 0) {
        respond_json(fd, 503, "{\"ok\":false,\"error\":\"too big\"}");
        return;
    }
    respond(fd, 200, "application/json", body, (size_t)n);
}

/* The pid of a plc-sim that is running now, or 0. The pid in shared memory
 * may be stale (plc-sim killed, pid reused by another process), and the
 * signal would then hit that process: so only trust it while the plant
 * clock is still moving under that pid. */
static pid_t sim_pid(void)
{
    if (g_sim == NULL) {
        g_sim = plc_shm_map(PLC_SHM_SIM, sizeof *g_sim, 0);
    }
    plc_sim_shm_t a, b;
    if (g_sim == NULL || g_sim->magic != PLC_SHM_MAGIC ||
        plc_shm_read(g_sim, &g_sim->seq, &a, sizeof a) != 0 || !alive(a.pid)) {
        return 0;
    }
    struct timespec ts = { 0, 50000000L };   /* 5 plant steps */
    nanosleep(&ts, NULL);
    if (plc_shm_read(g_sim, &g_sim->seq, &b, sizeof b) != 0 || b.pid != a.pid || !(b.t_s > a.t_s)) {
        return 0;
    }
    return (pid_t)b.pid;
}

static void serve_cmd(int fd, const char *name)
{
    const hmi_button_t *btn = hmi_button(name);
    if (btn->press != NULL) {
        if (io_write(btn->press) != 0) {
            respond_json(fd, 503, "{\"ok\":false,\"error\":\"no I/O manager\"}");
            return;
        }
    }
    if (btn->signal != HMI_SIG_NONE) {
        pid_t pid = sim_pid();
        if (pid <= 0 || kill(pid, btn->signal == HMI_SIG_JAM ? SIGUSR1 : SIGUSR2) != 0) {
            respond_json(fd, 503, "{\"ok\":false,\"error\":\"plc-sim is not running\"}");
            return;
        }
    }
    printf("plc-hmi: button %s\n", name);
    fflush(stdout);
    respond_json(fd, 200, "{\"ok\":true}");
}

static void handle(int cfd)
{
    struct timeval tv = { 0, 200000 };   /* one send; send_all bounds the whole reply */
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    /* Only the request line and headers matter; no request has a body.
     * The whole request must arrive within REQ_DEADLINE_MS, so a client
     * trickling bytes cannot hold the (single-threaded) server. */
    char req[REQ_MAX];
    size_t used = 0;
    uint64_t deadline = now_ms() + REQ_DEADLINE_MS;
    while (used < sizeof req - 1) {
        uint64_t now = now_ms();
        if (now >= deadline) {
            break;
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(cfd, &rd);
        uint64_t left = deadline - now;
        struct timeval wait = { (time_t)(left / 1000), (suseconds_t)(left % 1000) * 1000 };
        if (select(cfd + 1, &rd, NULL, NULL, &wait) <= 0) {
            break;
        }
        ssize_t n = recv(cfd, req + used, sizeof req - 1 - used, 0);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        req[used] = '\0';
        if (strstr(req, "\r\n\r\n") != NULL) {
            break;
        }
    }
    req[used] = '\0';

    hmi_request_t r;
    hmi_parse_request(req, &r);
    g_send_deadline = now_ms() + REPLY_DEADLINE_MS;
    switch (r.route) {
    case HMI_PAGE:      serve_file(cfd, &r); break;
    case HMI_STATE:     serve_state(cfd); break;
    case HMI_JITTER:    serve_jitter(cfd, r.since); break;
    case HMI_CMD:       serve_cmd(cfd, r.cmd); break;
    case HMI_NOT_FOUND: respond_json(cfd, 404, "{\"ok\":false,\"error\":\"not found\"}"); break;
    case HMI_METHOD:    respond_json(cfd, 405, "{\"ok\":false,\"error\":\"wrong method\"}"); break;
    case HMI_FORBIDDEN: respond_json(cfd, 403, "{\"ok\":false,\"error\":\"forbidden\"}"); break;
    default:            respond_json(cfd, 400, "{\"ok\":false,\"error\":\"bad request\"}"); break;
    }
}

int main(int argc, char **argv)
{
    int port = 8080;
    const char *addr = "0.0.0.0";
    int c;
    while ((c = getopt(argc, argv, "p:a:d:h")) != -1) {
        switch (c) {
        case 'p': port = atoi(optarg); break;
        case 'a': addr = optarg; break;
        case 'd': g_dir = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-p port (8080)] [-a address (0.0.0.0)] [-d dir of the pages (/tmp/plc)]\n",
                    argv[0]);
            return EXIT_FAILURE;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)port);
    if (port < 1 || port > 65535 || inet_pton(AF_INET, addr, &sin.sin_addr) != 1) {
        fprintf(stderr, "bad port or address\n");
        return EXIT_FAILURE;
    }
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    if (lfd == -1 || setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == -1 ||
        bind(lfd, (struct sockaddr *)&sin, sizeof sin) == -1 || listen(lfd, 8) == -1) {
        perror("listen");
        return EXIT_FAILURE;
    }
    printf("plc-hmi: http://%s:%d/ (pages from %s)\n", addr, port, g_dir);
    fflush(stdout);

    /* accept() returns EINTR on SIGTERM, and the loop ends. Momentary
     * buttons need no cleanup: plc-iomgr ends those forces itself. */
    while (!g_stop) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd == -1) {
            continue;
        }
        handle(cfd);
        close(cfd);
    }
    close(lfd);
    return EXIT_SUCCESS;
}
