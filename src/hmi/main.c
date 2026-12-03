/* plc-hmi: a web HMI for the conveyor.
 *
 * A small HTTP server that serves the operator page hmi.html, the 3D plant
 * view plant3d.html with its script and model, and a JSON API the pages poll:
 *   - I/O and PLC state from plc-iomgr (devctl PLC_DCMD_SNAPSHOT),
 *   - a picture of the plant from plc-sim and the scan timing from plc-scan,
 *     both read from shared memory without disturbing either,
 *   - pushbuttons, which force inputs in plc-iomgr like the field buttons,
 *     and fault injection, which signals plc-sim.
 * The protocol is in hmi_api.h.
 *
 * One thread per connection, at most MAX_CONNS at once and, while the
 * server is busy, MAX_PER_IP from one address (net_guard.h); each request
 * has deadlines, so a slow or idle client holds only its own thread, never
 * the others. It runs at a normal priority: the HMI is for people and may be
 * slow; the PLC does not wait for it.
 *
 * There is no login, so:
 *   - -A addr/prefix (repeatable) lists the clients that may connect; the
 *     others are closed at once. No -A: anyone (a development run);
 *   - the simulated e-stop and the plant faults work only with -T (test
 *     mode); START and STOP always do.
 *
 * Usage: plc-hmi [-p port] [-a address] [-d dir of the pages] [-T] [-A addr/prefix]...
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "hmi_api.h"
#include "net_guard.h"
#include "plc_io.h"
#include "plc_shm.h"

#define REQ_MAX     4096
#define BODY_MAX    32768
#define JITTER_MAX  1000     /* intervals per /api/jitter answer */
#define REQ_DEADLINE_MS 500    /* the request line and headers must arrive within this */
#define REPLY_DEADLINE_MS 1000 /* and an API reply must be sent within this */
#define FILE_DEADLINE_MS 5000  /* a page, script or model (2 MB in all) */
#define MAX_CONNS   16
#define MAX_PER_IP  4        /* once MAX_CONNS / 2 are open */
#define STACK_SIZE  (256 * 1024)   /* a request needs about 60 KB of buffers */

/* One client connection, owned by its thread. */
typedef struct {
    int      fd;
    uint32_t addr;           /* host byte order */
    char     peer[24];       /* a.b.c.d:port, for the log */
    uint64_t deadline;       /* now_ms() by which the reply must be out */
} conn_t;

static volatile sig_atomic_t g_stop;
static const char *g_dir = "/tmp/plc";
static int g_test_mode;              /* -T */
static ng_allow_t g_allow;           /* -A */

/* g_lock guards the connection counts, the log rate limit and the lazy
 * shared memory maps; g_io_lock the descriptor of /dev/plc/io, which one
 * thread may close (plc-iomgr restarted) while another would use it. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static ng_conns_t g_conns;
static ng_ratelimit_t g_log_rl;
static const plc_sim_shm_t *g_sim;
static const plc_scan_shm_t *g_scan;
static pthread_mutex_t g_io_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_io_fd = -1;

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
 * not fill the disk. Commands are logged always. */
static void conn_log(const char *fmt, ...)
{
    pthread_mutex_lock(&g_lock);
    unsigned held;
    int ok = ng_log_ok(&g_log_rl, now_ms(), &held);
    pthread_mutex_unlock(&g_lock);
    if (held > 0) {
        printf("plc-hmi: %u connection messages suppressed\n", held);
    }
    if (ok) {
        va_list ap;
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
    }
    fflush(stdout);
}

/* Callers hold g_io_lock. */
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

/* 0, or an errno: ENODEV when plc-iomgr is not there. A refusal (EPERM,
 * EBUSY, EINVAL) leaves the connection open: plc-iomgr is fine, it said no. */
static int io_write(const char *line)
{
    pthread_mutex_lock(&g_io_lock);
    int rc = ENODEV;
    int fd = io_fd();
    size_t n = strlen(line);
    if (fd != -1) {
        ssize_t w = write(fd, line, n);
        if (w == (ssize_t)n) {
            rc = 0;
        } else {
            rc = w == -1 ? errno : EIO;
            if (rc != EPERM && rc != EACCES && rc != EBUSY && rc != EINVAL) {
                io_drop();
                rc = ENODEV;
            }
        }
    }
    pthread_mutex_unlock(&g_io_lock);
    return rc;
}

/* The shared memory, mapped once found (plc-sim or plc-scan may start later). */
static const plc_sim_shm_t *sim_shm(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_sim == NULL) {
        g_sim = plc_shm_map(PLC_SHM_SIM, sizeof *g_sim, 0);
    }
    const plc_sim_shm_t *p = g_sim;
    pthread_mutex_unlock(&g_lock);
    return p;
}

static const plc_scan_shm_t *scan_shm(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_scan == NULL) {
        g_scan = plc_shm_map(PLC_SHM_SCAN, sizeof *g_scan, 0);
    }
    const plc_scan_shm_t *p = g_scan;
    pthread_mutex_unlock(&g_lock);
    return p;
}

static int alive(int32_t pid)
{
    return pid > 0 && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

static void gather(hmi_view_t *v)
{
    memset(v, 0, sizeof *v);

    pthread_mutex_lock(&g_io_lock);
    int fd = io_fd();
    if (fd != -1) {
        if (devctl(fd, PLC_DCMD_SNAPSHOT, &v->io, sizeof v->io, NULL) == EOK) {
            v->io_ok = 1;
        } else {
            io_drop();   /* plc-iomgr went away; reopen next time */
        }
    }
    pthread_mutex_unlock(&g_io_lock);

    const plc_sim_shm_t *sim = sim_shm();
    if (sim != NULL && sim->magic == PLC_SHM_MAGIC &&
        plc_shm_read(sim, &sim->seq, &v->sim, sizeof v->sim) == 0) {
        v->sim_ok = alive(v->sim.pid);
    }

    const plc_scan_shm_t *scan = scan_shm();
    if (scan != NULL && scan->magic == PLC_SHM_MAGIC &&
        plc_shm_read(scan, &scan->seq, &v->scan, offsetof(plc_scan_shm_t, ring)) == 0) {
        v->scan_ok = alive(v->scan.pid);
    }
    v->test_mode = g_test_mode;
}

static int send_all(conn_t *c, const char *p, size_t n)
{
    /* SO_SNDTIMEO limits one send(); a client that keeps reading a few
     * bytes at a time would restart it forever. The deadline bounds the
     * whole reply, so no client holds its thread (and slot) for long. */
    while (n > 0) {
        if (now_ms() > c->deadline) {
            return -1;
        }
        ssize_t w = send(c->fd, p, n, 0);
        if (w == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            continue;   /* a slow client: SO_SNDTIMEO expired, the deadline has not */
        }
        if (w <= 0) {
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void respond_head(conn_t *c, int code, const char *type, size_t len, int cacheable)
{
    const char *text = code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 404 ? "Not Found"
                     : code == 405 ? "Method Not Allowed"
                     : code == 400 ? "Bad Request" : "Service Unavailable";
    /* No other site may frame the pages (clickjacking: the HMI hidden under
     * a decoy button) or have them load anything from elsewhere, and the
     * browser must take each answer for the type it says. The pages keep
     * their scripts and styles inline, hence 'unsafe-inline' for those two;
     * a GLB with textures would load them from blob: URLs. */
    char head[640];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: %s\r\nConnection: close\r\n"
                     "X-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\n"
                     "Content-Security-Policy: frame-ancestors 'none'; default-src 'self'; "
                     "script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
                     "img-src 'self' blob: data:; connect-src 'self' blob:; base-uri 'none'; form-action 'none'\r\n"
                     "\r\n",
                     code, text, type, len, cacheable ? "max-age=600" : "no-store");
    if (n > 0 && (size_t)n < sizeof head) {
        send_all(c, head, (size_t)n);
    }
}

static void respond(conn_t *c, int code, const char *type, const char *body, size_t len)
{
    respond_head(c, code, type, len, 0);
    send_all(c, body, len);
}

static void respond_json(conn_t *c, int code, const char *body)
{
    respond(c, code, "application/json", body, strlen(body));
}

/* A file from the table in hmi_api.c, streamed: the pages are read on every
 * request, so they can be edited live; the model and script are large. */
static void serve_file(conn_t *c, const hmi_request_t *r)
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
        respond(c, 404, "text/plain", "not found\n", 10);
        return;
    }
    c->deadline = now_ms() + FILE_DEADLINE_MS;
    respond_head(c, 200, r->type, (size_t)st.st_size, r->cacheable);
    char buf[16384];
    off_t left = st.st_size;
    while (left > 0) {
        ssize_t n = read(f, buf, sizeof buf);
        /* A read error, or a client too slow for FILE_DEADLINE_MS, ends it. */
        if (n <= 0 || send_all(c, buf, (size_t)n) != 0) {
            break;
        }
        left -= n;
    }
    close(f);
}

static void serve_state(conn_t *c)
{
    hmi_view_t v;
    char body[BODY_MAX];
    gather(&v);
    v.uptime_ms = now_ms();
    int n = hmi_state_json(&v, body, sizeof body);
    if (n < 0) {
        respond_json(c, 503, "{\"ok\":false,\"error\":\"too big\"}");
        return;
    }
    respond(c, 200, "application/json", body, (size_t)n);
}

static void serve_jitter(conn_t *c, uint64_t since)
{
    int32_t dev[JITTER_MAX];
    char body[BODY_MAX];
    const plc_scan_shm_t *scan = scan_shm();
    size_t count = 0;
    uint32_t period_us = 0;
    int32_t pid = 0;
    if (scan != NULL && scan->magic == PLC_SHM_MAGIC) {
        count = plc_shm_ring_read(scan, &since, dev, JITTER_MAX);
        period_us = scan->period_us;
        pid = scan->pid;
    }
    int n = hmi_jitter_json(since, period_us, pid, dev, count, body, sizeof body);
    if (n < 0) {
        respond_json(c, 503, "{\"ok\":false,\"error\":\"too big\"}");
        return;
    }
    respond(c, 200, "application/json", body, (size_t)n);
}

/* The pid of a plc-sim that is running now, or 0. The pid in shared memory
 * may be stale (plc-sim killed, pid reused by another process), and the
 * signal would then hit that process: so only trust it while that pid is
 * still publishing steps. (Not by its clock: a float clock no longer moved
 * in 50 ms after days of uptime.) */
static pid_t sim_pid(void)
{
    const plc_sim_shm_t *sim = sim_shm();
    plc_sim_shm_t a, b;
    if (sim == NULL || sim->magic != PLC_SHM_MAGIC ||
        plc_shm_read(sim, &sim->seq, &a, sizeof a) != 0 || !alive(a.pid)) {
        return 0;
    }
    struct timespec ts = { 0, 50000000L };   /* 5 plant steps */
    nanosleep(&ts, NULL);
    if (plc_shm_read(sim, &sim->seq, &b, sizeof b) != 0 || !plc_sim_moved(&a, &b)) {
        return 0;
    }
    return (pid_t)b.pid;
}

static void serve_cmd(conn_t *c, const char *name)
{
    const hmi_button_t *btn = hmi_button(name);
    const char *refusal = hmi_cmd_refusal(btn, g_test_mode);
    if (refusal != NULL) {
        printf("plc-hmi: button %s from %s refused (not in test mode)\n", name, c->peer);
        fflush(stdout);
        respond_json(c, 403, refusal);
        return;
    }
    if (btn->press != NULL) {
        int err = io_write(btn->press);
        if (err == ENODEV) {
            respond_json(c, 503, "{\"ok\":false,\"error\":\"no I/O manager\"}");
            return;
        }
        if (err != 0) {
            printf("plc-hmi: button %s from %s refused by plc-iomgr (%s)\n", name, c->peer,
                   strerror(err));
            fflush(stdout);
            respond_json(c, 403, err == EBUSY
                ? "{\"ok\":false,\"error\":\"refused: the input is held by a maintenance force\"}"
                : "{\"ok\":false,\"error\":\"refused by the I/O manager\"}");
            return;
        }
    }
    if (btn->signal != HMI_SIG_NONE) {
        pid_t pid = sim_pid();
        int sig = btn->signal == HMI_SIG_JAM ? PLC_SIM_SIG_JAM
                : btn->signal == HMI_SIG_MOTOR ? PLC_SIM_SIG_MOTOR : PLC_SIM_SIG_MOTOR2;
        if (pid <= 0 || kill(pid, sig) != 0) {
            respond_json(c, 503, "{\"ok\":false,\"error\":\"plc-sim is not running\"}");
            return;
        }
    }
    printf("plc-hmi: button %s from %s\n", name, c->peer);
    fflush(stdout);
    respond_json(c, 200, "{\"ok\":true}");
}

/* The blank line after the headers: CRLF as HTTP says, or a bare LF as
 * hand-typed requests (nc) send. */
static int headers_end(const char *req)
{
    return strstr(req, "\r\n\r\n") != NULL || strstr(req, "\n\n") != NULL;
}

static void handle(conn_t *c)
{
    struct timeval tv = { 0, 200000 };   /* one send; send_all bounds the whole reply */
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    /* Only the request line and headers matter; no request has a body.
     * They must arrive within REQ_DEADLINE_MS, so a client that connects
     * and sends nothing, or trickles bytes, gives up its slot quickly. */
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
        FD_SET(c->fd, &rd);
        uint64_t left = deadline - now;
        struct timeval wait = { (time_t)(left / 1000), (suseconds_t)(left % 1000) * 1000 };
        if (select(c->fd + 1, &rd, NULL, NULL, &wait) <= 0) {
            break;
        }
        ssize_t n = recv(c->fd, req + used, sizeof req - 1 - used, 0);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        req[used] = '\0';
        if (headers_end(req)) {
            break;
        }
    }
    req[used] = '\0';
    /* Act only on a whole request: a half-sent one (timed out, too long, or
     * with a NUL byte that hides the blank line) is refused, never run. */
    if (!headers_end(req)) {
        c->deadline = now_ms() + REPLY_DEADLINE_MS;
        if (used > 0) {
            respond_json(c, 400, "{\"ok\":false,\"error\":\"bad request\"}");
        }
        return;
    }

    hmi_request_t r;
    hmi_parse_request(req, &r);
    c->deadline = now_ms() + REPLY_DEADLINE_MS;
    switch (r.route) {
    case HMI_PAGE:      serve_file(c, &r); break;
    case HMI_STATE:     serve_state(c); break;
    case HMI_JITTER:    serve_jitter(c, r.since); break;
    case HMI_CMD:       serve_cmd(c, r.cmd); break;
    case HMI_NOT_FOUND: respond_json(c, 404, "{\"ok\":false,\"error\":\"not found\"}"); break;
    case HMI_METHOD:    respond_json(c, 405, "{\"ok\":false,\"error\":\"wrong method\"}"); break;
    case HMI_FORBIDDEN: respond_json(c, 403, "{\"ok\":false,\"error\":\"forbidden\"}"); break;
    default:            respond_json(c, 400, "{\"ok\":false,\"error\":\"bad request\"}"); break;
    }
}

static void *conn_main(void *arg)
{
    conn_t *c = arg;
    handle(c);
    close(c->fd);
    pthread_mutex_lock(&g_lock);
    ng_conn_give(&g_conns, c->addr);
    pthread_mutex_unlock(&g_lock);
    free(c);
    return NULL;
}

/* Too many connections: say so without waiting for the client, and close. */
static void refuse_busy(int fd)
{
    static const char busy[] = "HTTP/1.0 503 Service Unavailable\r\nContent-Length: 0\r\n"
                               "Retry-After: 1\r\nConnection: close\r\n\r\n";
    (void)send(fd, busy, sizeof busy - 1, MSG_DONTWAIT);
    close(fd);
}

static void start_conn(int fd, const struct sockaddr_in *sin, const pthread_attr_t *attr)
{
    uint32_t addr = ntohl(sin->sin_addr.s_addr);
    char peer[24];
    ng_format_peer(peer, sizeof peer, addr, ntohs(sin->sin_port));
    if (!ng_allowed(&g_allow, addr)) {
        conn_log("plc-hmi: %s refused (not in the -A list)\n", peer);
        close(fd);
        return;
    }
    pthread_mutex_lock(&g_lock);
    int rc = ng_conn_take(&g_conns, addr, MAX_CONNS, MAX_PER_IP);
    pthread_mutex_unlock(&g_lock);
    if (rc != NG_OK) {
        conn_log("plc-hmi: %s refused (%s)\n", peer,
                 rc == NG_FULL ? "all connections busy" : "too many connections from it");
        refuse_busy(fd);
        return;
    }
    conn_t *c = malloc(sizeof *c);
    pthread_t tid;
    if (c != NULL) {
        c->fd = fd;
        c->addr = addr;
        memcpy(c->peer, peer, sizeof c->peer);
        c->deadline = 0;
        if (pthread_create(&tid, attr, conn_main, c) == 0) {
            return;
        }
        free(c);
    }
    conn_log("plc-hmi: %s refused (no thread)\n", peer);
    pthread_mutex_lock(&g_lock);
    ng_conn_give(&g_conns, addr);
    pthread_mutex_unlock(&g_lock);
    refuse_busy(fd);
}

int main(int argc, char **argv)
{
    int port = 8080;
    const char *addr = "0.0.0.0";
    int c;
    while ((c = getopt(argc, argv, "p:a:d:TA:h")) != -1) {
        switch (c) {
        case 'p': port = atoi(optarg); break;
        case 'a': addr = optarg; break;
        case 'd': g_dir = optarg; break;
        case 'T': g_test_mode = 1; break;
        case 'A':
            if (ng_allow_add(&g_allow, optarg) != 0) {
                fprintf(stderr, "plc-hmi: -A %s: not addr/prefix, or more than %d\n", optarg, NG_ALLOW_MAX);
                return EXIT_FAILURE;
            }
            break;
        default:
            fprintf(stderr, "usage: %s [-p port (8080)] [-a address (0.0.0.0)] [-d dir of the pages (/tmp/plc)]\n"
                            "          [-T (test mode: simulated e-stop and faults)] [-A client addr/prefix, repeatable]\n",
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
        bind(lfd, (struct sockaddr *)&sin, sizeof sin) == -1 || listen(lfd, 32) == -1) {
        perror("listen");
        return EXIT_FAILURE;
    }
    printf("plc-hmi: http://%s:%d/ (pages from %s), %s\n", addr, port, g_dir,
           g_test_mode ? "test mode: simulation buttons on (-T)" : "simulation buttons off");
    if (g_allow.n == 0) {
        printf("plc-hmi: clients from any address (no -A)\n");
    }
    for (int i = 0; i < g_allow.n; i++) {
        char net[24];
        ng_format_net(net, sizeof net, &g_allow.net[i]);
        printf("plc-hmi: clients allowed from %s\n", net);
    }
    fflush(stdout);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, STACK_SIZE);

    /* SIGINT and SIGTERM must come to this thread, so accept() returns
     * EINTR and the loop ends: connection threads start with them blocked. */
    sigset_t stop_sigs, old;
    sigemptyset(&stop_sigs);
    sigaddset(&stop_sigs, SIGINT);
    sigaddset(&stop_sigs, SIGTERM);

    /* Momentary buttons need no cleanup: plc-iomgr ends those forces itself. */
    while (!g_stop) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        /* Wait at most 1 s, so a stop signal that lands just before the
         * wait is still seen within a second, with or without a client. */
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(lfd, &rd);
        struct timeval tick = { 1, 0 };
        if (select(lfd + 1, &rd, NULL, NULL, &tick) <= 0) {
            continue;   /* timeout, or EINTR from the stop signal */
        }
        int cfd = accept(lfd, (struct sockaddr *)&peer, &plen);
        if (cfd == -1) {
            if (errno != EINTR && errno != ECONNABORTED) {
                /* EMFILE, ENFILE, ENOBUFS ...: do not spin while it lasts */
                struct timespec ts = { 0, 100000000L };
                nanosleep(&ts, NULL);
            }
            continue;
        }
        pthread_sigmask(SIG_BLOCK, &stop_sigs, &old);
        start_conn(cfd, &peer, &attr);
        pthread_sigmask(SIG_SETMASK, &old, NULL);

        pthread_mutex_lock(&g_lock);
        unsigned held = ng_log_held(&g_log_rl, now_ms());
        pthread_mutex_unlock(&g_lock);
        if (held > 0) {
            printf("plc-hmi: %u connection messages suppressed\n", held);
            fflush(stdout);
        }
    }
    close(lfd);
    return EXIT_SUCCESS;
}
