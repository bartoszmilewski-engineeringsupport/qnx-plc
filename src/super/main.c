/* plc-super: keeps the PLC processes running.
 *
 * Starts each command given on the command line, in order, and restarts any
 * that dies, with the policy in supervise.h: a short delay that grows if it
 * keeps dying, and giving up on a crash loop so the outputs stay safe.
 *
 * How it notices trouble, the QNX way:
 *   - Death: the process manager sends a pulse when any process dies
 *     (procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH)); waitpid() then
 *     says which child and how. A 20 ms tick reaps as well, as a fallback.
 *   - Hang: a process that is alive but stuck (endless loop, SIGSTOP, deadlock)
 *     never dies. plc-iomgr's watchdog already put the outputs in the safe
 *     state when it stopped exchanging; plc-super asks plc-iomgr which pid
 *     went silent (devctl PLC_DCMD_STATUS) and kills it, then restarts it.
 *     plc-super runs above the scan priority, so a scan stuck in a loop at
 *     its real-time priority cannot starve it.
 *
 * A restarted plc-scan starts with the line stopped (the conveyor program
 * never starts the line without a start press), so a restart is safe.
 *
 *   - A hung plc-iomgr: a status thread asks it every 20 ms; when a request
 *     has waited 200 ms, plc-iomgr is killed, so the field side drives its
 *     outputs to 0 and everything restarts in order. (Why a thread and not a
 *     timeout: see io_status_thread.)
 *
 * The first command is the I/O manager; the others start once it answers, so
 * after it dies everything comes back in order.
 *
 * If plc-super itself dies, the children keep running (the line is not
 * stopped by losing its supervisor); only the restarts are gone.
 *
 * With -S each PLC program runs as its own security type and user
 * (plc_access.h): least privilege, so one compromised process cannot drive
 * the outputs or kill the others.
 *
 * Usage: plc-super [-S] [-P priority] [-o log_dir] 'command' ...
 *   e.g. plc-super -o /tmp/plc 'plc-iomgr' 'plc-sim -r 500' 'plc-scan -r 5'
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/siginfo.h>
#include <sys/wait.h>

#include <secpol/secpol.h>

#include "plc_access.h"
#include "plc_io.h"
#include "supervise.h"

extern char **environ;

#define MAX_CHILDREN 8
#define MAX_ARGS     32
#define TICK_MS      20
#define PULSE_TICK   (_PULSE_CODE_MINAVAIL + 1)
#define PULSE_DEATH  (_PULSE_CODE_MINAVAIL + 2)
#define CHILD_PRIO   10   /* children start at the normal priority and set their own */
#define IO_REPLY_TIMEOUT_MS 200

typedef struct {
    char       *argv[MAX_ARGS];
    const char *name;          /* basename of argv[0] */
    sv_child_t  sv;
    pid_t       pid;           /* 0 = not running */
    int         needs_io;      /* starts only while plc-iomgr answers */
    int         wait_logged;
    int         killed_hung;
} child_t;

static child_t  g_child[MAX_CHILDREN];
static int      g_nchild;
static uint64_t g_t0_ms;
static const char *g_log_dir;
static int      g_separate;      /* -S: each child as its own type and user */
static int      g_io_up;         /* plc-iomgr answered the last status request */
static pid_t    g_ctrl_pid;      /* child that holds the I/O claim */
static uint64_t g_ctrl_lost_ms;  /* when the controller was lost, 0 = not lost */
static volatile sig_atomic_t g_stop;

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

static void logf_(const char *fmt, ...)
{
    uint64_t t = now_ms() - g_t0_ms;
    printf("%5llu.%03llu plc-super: ", (unsigned long long)(t / 1000), (unsigned long long)(t % 1000));
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static child_t *find_child(pid_t pid)
{
    for (int i = 0; pid > 0 && i < g_nchild; i++) {
        if (g_child[i].pid == pid) {
            return &g_child[i];
        }
    }
    return NULL;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-S] [-P priority] [-o log_dir] 'command' ...\n"
            "  -S  separate: start each PLC program as its own security type and user\n"
            "  -P  SCHED_FIFO priority (default 55; keep it above plc-scan's)\n"
            "  -o  send each child's output to log_dir/<name>.log (default: inherit)\n"
            "  The first command is the I/O manager; the others start once it answers.\n",
            prog);
}

static pid_t spawn_child(child_t *c)
{
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_init(&fa);

    /* Not this thread's real-time priority: the child sets its own. Its own
     * process group, so a Ctrl-C meant for plc-super does not hit it first;
     * plc-super stops the children in order. */
    sigset_t none, dflt;
    sigemptyset(&none);
    /* Default actions back: started with nohup or from a script, plc-super
     * may have SIGHUP or SIGINT ignored, and spawn would pass that on. */
    sigemptyset(&dflt);
    int dflt_sigs[] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGUSR1, SIGUSR2, SIGPIPE, SIGCHLD };
    for (unsigned i = 0; i < sizeof dflt_sigs / sizeof dflt_sigs[0]; i++) {
        sigaddset(&dflt, dflt_sigs[i]);
    }
    posix_spawnattr_setsigdefault(&attr, &dflt);
    struct sched_param sp = { .sched_priority = CHILD_PRIO };
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setschedpolicy(&attr, SCHED_RR);
    posix_spawnattr_setschedparam(&attr, &sp);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSCHEDULER |
                                    POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_SETPGROUP);

    /* Separated (-S): the child's own security type and user, so the policy
     * and plc-iomgr can tell the processes apart (plc_access.h). Without a
     * policy the type part does nothing. */
    int rc = 0;
    const plc_ident_t *id = g_separate ? plc_ident(c->name) : NULL;
    if (g_separate && id == NULL) {
        /* Fail closed: an unknown program would run as root. main() checks
         * this at start-up, so it cannot happen here. */
        logf_("%s: no identity in plc_access.c", c->name);
        rc = EPERM;
    }
    if (id != NULL) {
        if (secpol_posix_spawnattr_settypeid(NULL, &attr, id->type, SECPOL_TYPE_NAME) == -1) {
            logf_("%s: no security type %s: %s", c->name, id->type, strerror(errno));
            rc = EPERM;
        }
        if (id->uid != 0) {
            /* posix_spawnattr_* return the error number. If any fails the
             * child would run as root, so it does not start at all. */
            uint32_t xflags = 0;
            int e = posix_spawnattr_getxflags(&attr, &xflags);
            if (e == 0) {
                e = posix_spawnattr_setcred(&attr, (uid_t)id->uid, (gid_t)id->gid);
            }
            if (e == 0) {
                e = posix_spawnattr_setxflags(&attr, xflags | POSIX_SPAWN_SETCRED);
            }
            if (e != 0) {
                logf_("%s: cannot run it as %d:%d: %s", c->name, id->uid, id->gid, strerror(e));
                rc = e;
            }
        }
    }

    /* The log is opened here, as root, so a child running as its own user
     * can still write to it. */
    int log_fd = -1;
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (g_log_dir != NULL) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s.log", g_log_dir, c->name);
        log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (log_fd != -1) {
            posix_spawn_file_actions_adddup2(&fa, log_fd, 1);
            posix_spawn_file_actions_adddup2(&fa, log_fd, 2);
        }
    }

    pid_t pid = 0;
    if (rc == 0) {
        rc = posix_spawnp(&pid, c->argv[0], &fa, &attr, c->argv, environ);
    }
    if (log_fd != -1) {
        close(log_fd);
    }
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return pid;
}

static void describe_exit(int status, char *buf, size_t len)
{
    if (WIFEXITED(status)) {
        snprintf(buf, len, "exited with status %d", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        snprintf(buf, len, "killed by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
    } else {
        snprintf(buf, len, "ended (status 0x%x)", (unsigned)status);
    }
}

/* Any end of a child is a death, exit status 0 too (supervise.h); only
 * while plc-super itself is stopping does it stay down. */
static void after_exit(child_t *c, uint64_t now, const char *how)
{
    uint64_t up = c->sv.state == SV_RUNNING ? now - c->sv.started_ms : 0;
    sv_state_t s = sv_exited(&c->sv, now, g_stop != 0);
    if (s == SV_WAITING) {
        logf_("%s %s after %llu.%01llu s; restart in %u ms", c->name, how,
              (unsigned long long)(up / 1000), (unsigned long long)(up % 1000 / 100), c->sv.delay_ms);
    } else if (s == SV_FAILED) {
        logf_("%s %s: %u deaths within %u s, crash loop: left down", c->name, how,
              c->sv.ndeaths, c->sv.p.window_ms / 1000);
    } else {
        logf_("%s %s: plc-super is stopping, not restarted", c->name, how);
    }
}

static void reap(uint64_t now)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        child_t *c = find_child(pid);
        if (c == NULL) {
            continue;
        }
        c->pid = 0;
        if (pid == g_ctrl_pid) {
            g_ctrl_pid = 0;
            if (g_ctrl_lost_ms == 0) {
                g_ctrl_lost_ms = now;
            }
        }
        char how[96];
        if (c->killed_hung) {
            snprintf(how, sizeof how, "(pid %d) killed for hanging", pid);
        } else {
            char what[64];
            describe_exit(status, what, sizeof what);
            snprintf(how, sizeof how, "(pid %d) %s", pid, what);
        }
        after_exit(c, now, how);
    }
}

/* The status of plc-iomgr is fetched by its own thread. A hung plc-iomgr
 * blocks whoever sends to it, and no timeout helps: a resource manager's
 * channel asks for unblock pulses (_NTO_CHF_UNBLOCK), so a client that times
 * out while REPLY-blocked stays blocked until the server answers, which a hung
 * server never does. So the main loop never sends to plc-iomgr; it only
 * looks at how long the status thread has been waiting, and kills plc-iomgr
 * past the limit. Killing the server also frees the waiting thread. */
static pthread_mutex_t g_io_lock = PTHREAD_MUTEX_INITIALIZER;
static plc_io_status_t g_io_st;      /* last answer */
static uint64_t g_io_seq;            /* answers so far */
static uint64_t g_io_wait_since;     /* request outstanding since, 0 = none */
static int      g_io_answered;       /* the last request was answered */

static void *io_status_thread(void *arg)
{
    (void)arg;
    int fd = -1;
    for (;;) {
        pthread_mutex_lock(&g_io_lock);
        g_io_wait_since = now_ms();
        pthread_mutex_unlock(&g_io_lock);

        plc_io_status_t st;
        int rc = ENOENT;
        if (fd == -1) {
            fd = open(PLC_IO_PATH, O_RDONLY | O_CLOEXEC);   /* also a message to plc-iomgr */
        }
        if (fd != -1) {
            rc = devctl(fd, PLC_DCMD_STATUS, &st, sizeof st, NULL);
            if (rc != EOK) {
                close(fd);   /* plc-iomgr is gone; reopen when it is back */
                fd = -1;
            }
        }

        pthread_mutex_lock(&g_io_lock);
        g_io_wait_since = 0;
        g_io_answered = rc == EOK;
        if (rc == EOK) {
            g_io_st = st;
            g_io_seq++;
        }
        pthread_mutex_unlock(&g_io_lock);

        struct timespec ts = { 0, TICK_MS * 1000000L };
        nanosleep(&ts, NULL);
    }
    return NULL;
}

/* Act on plc-iomgr's state: who holds the I/O, who went silent, is it hung.
 * Sets g_io_up while it answers. */
static void check_io(uint64_t now)
{
    static uint64_t seen_seq;
    pthread_mutex_lock(&g_io_lock);
    plc_io_status_t st = g_io_st;
    uint64_t seq = g_io_seq;
    uint64_t wait_since = g_io_wait_since;
    int answered = g_io_answered;
    pthread_mutex_unlock(&g_io_lock);

    child_t *server = &g_child[0];   /* the first command is the I/O manager */
    /* The status thread runs on another CPU and may have started its request
     * after this loop read the clock: wait_since can be later than now, and
     * now - wait_since would wrap to a huge number. Compare without subtracting. */
    if (wait_since != 0 && now > wait_since + IO_REPLY_TIMEOUT_MS) {
        g_io_up = 0;
        if (server->pid > 0 && !server->killed_hung) {
            logf_("%s (pid %d) did not answer within %d ms: killing it", server->name,
                  (int)server->pid, IO_REPLY_TIMEOUT_MS);
            server->killed_hung = 1;
            kill(server->pid, SIGKILL);
        }
        return;
    }
    g_io_up = answered;
    if (!answered || seq == seen_seq) {
        return;
    }
    seen_seq = seq;

    child_t *ctrl = find_child(st.controller_pid);
    if (ctrl != NULL && st.controller_pid != g_ctrl_pid) {
        g_ctrl_pid = st.controller_pid;
        if (g_ctrl_lost_ms != 0) {
            logf_("%s (pid %d) has the I/O: controller back %llu ms after it was lost",
                  ctrl->name, (int)g_ctrl_pid, (unsigned long long)(now - g_ctrl_lost_ms));
            g_ctrl_lost_ms = 0;
        }
    }

    /* Kill only the controller this supervisor saw holding the claim. The
     * silent pid stays in plc-iomgr until the next claim; once that process is
     * gone its pid can be reused by another child, which must not be hit. A
     * hang takes 100 ms to trip, so the 20 ms poll has seen the claim. */
    child_t *silent = st.silent_pid == g_ctrl_pid ? find_child(st.silent_pid) : NULL;
    if (silent != NULL && !silent->killed_hung) {
        g_ctrl_pid = 0;
        if (g_ctrl_lost_ms == 0) {
            g_ctrl_lost_ms = now;
        }
        logf_("%s (pid %d) stopped exchanging I/O, outputs went safe (watchdog): killing it",
              silent->name, (int)silent->pid);
        silent->killed_hung = 1;
        kill(silent->pid, SIGKILL);
    }
}

static void start_due(uint64_t now)
{
    for (int i = 0; i < g_nchild && !g_stop; i++) {
        child_t *c = &g_child[i];
        if (!sv_due(&c->sv, now)) {
            continue;
        }
        if (c->needs_io && !g_io_up) {
            if (!c->wait_logged) {
                logf_("%s waits for %s", c->name, PLC_IO_PATH);
                c->wait_logged = 1;
            }
            continue;
        }
        c->wait_logged = 0;
        pid_t pid = spawn_child(c);
        if (pid == -1) {
            char how[96];
            snprintf(how, sizeof how, "could not start: %s", strerror(errno));
            after_exit(c, now, how);
            continue;
        }
        c->pid = pid;
        c->killed_hung = 0;
        sv_started(&c->sv, now);
        if (c->sv.starts == 1) {
            logf_("%s started, pid %d", c->name, (int)pid);
        } else {
            logf_("%s restarted, pid %d (start %u)", c->name, (int)pid, c->sv.starts);
        }
    }
}

/* Stop the children last to first: the controller goes before the I/O. */
static void stop_all(void)
{
    logf_("stopping");
    for (int i = g_nchild - 1; i >= 0; i--) {
        child_t *c = &g_child[i];
        if (c->pid <= 0) {
            continue;
        }
        kill(c->pid, SIGTERM);
        for (int n = 0; n < 100; n++) {   /* up to 1 s */
            if (waitpid(c->pid, NULL, WNOHANG) == c->pid) {
                c->pid = 0;
                break;
            }
            struct timespec ts = { 0, 10000000 };
            nanosleep(&ts, NULL);
        }
        if (c->pid > 0) {
            kill(c->pid, SIGKILL);
            waitpid(c->pid, NULL, 0);
            c->pid = 0;
        }
        logf_("%s stopped", c->name);
    }
}

int main(int argc, char **argv)
{
    int priority = 55;
    int c;
    while ((c = getopt(argc, argv, "SP:o:h")) != -1) {
        switch (c) {
        case 'S': g_separate = 1; break;
        case 'P': priority = atoi(optarg); break;
        case 'o': g_log_dir = optarg; break;
        default:  usage(argv[0]); return EXIT_FAILURE;
        }
    }
    if (priority < 1 || priority > 254 || optind >= argc || argc - optind > MAX_CHILDREN) {
        usage(argv[0]);
        fprintf(stderr, "priority 1..254, 1..%d commands\n", MAX_CHILDREN);
        return EXIT_FAILURE;
    }

    if (access(PLC_IO_PATH, F_OK) == 0) {
        fprintf(stderr, "%s exists: the PLC is already running (another plc-super?)\n", PLC_IO_PATH);
        return EXIT_FAILURE;
    }

    g_t0_ms = now_ms();
    sv_policy_t policy;
    sv_default_policy(&policy);
    for (int i = optind; i < argc; i++) {
        child_t *ch = &g_child[g_nchild];
        if (sv_split(argv[i], ch->argv, MAX_ARGS) < 1) {
            fprintf(stderr, "bad command: '%s'\n", argv[i]);
            return EXIT_FAILURE;
        }
        const char *slash = strrchr(ch->argv[0], '/');
        ch->name = slash ? slash + 1 : ch->argv[0];
        if (g_separate && plc_ident(ch->name) == NULL) {
            fprintf(stderr, "-S: %s has no type and user in plc_access.c; it would run as root\n", ch->name);
            return EXIT_FAILURE;
        }
        ch->needs_io = g_nchild > 0;
        sv_init(&ch->sv, &policy);
        g_nchild++;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    struct sched_param sp = { .sched_priority = priority };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        /* Below the scan priority a PLC stuck in a loop could starve us. */
        fprintf(stderr, "SCHED_FIFO %d not set: %s (run as root)\n", priority, strerror(rc));
        return EXIT_FAILURE;
    }

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = chid == -1 ? -1 : ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("channel");
        return EXIT_FAILURE;
    }

    /* Tick: hang checks, restart delays, and reaping if the death pulse is off. */
    struct sigevent tick;
    SIGEV_PULSE_INIT(&tick, coid, priority, PULSE_TICK, 0);
    timer_t timer;
    struct itimerspec its = { { 0, TICK_MS * 1000000L }, { 0, TICK_MS * 1000000L } };
    if (timer_create(CLOCK_MONOTONIC, &tick, &timer) == -1 || timer_settime(timer, 0, &its, NULL) == -1) {
        perror("timer");
        return EXIT_FAILURE;
    }

    /* Death: a pulse from the process manager the moment any process ends. */
    struct sigevent death;
    SIGEV_PULSE_INIT(&death, coid, priority, PULSE_DEATH, 0);
    if (MsgRegisterEvent(&death, SYSMGR_COID) == -1 ||
        procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH, &death) == -1) {
        logf_("death notification unavailable (%s): reaping every %d ms", strerror(errno), TICK_MS);
    }

    pthread_t io_thread;
    rc = pthread_create(&io_thread, NULL, io_status_thread, NULL);
    if (rc != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(rc));
        return EXIT_FAILURE;
    }

    logf_("supervising %d processes at priority %d", g_nchild, priority);
    start_due(now_ms());

    while (!g_stop) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceivePulse");
            break;
        }
        uint64_t now = now_ms();
        reap(now);
        check_io(now);
        start_due(now);
    }

    stop_all();
    return EXIT_SUCCESS;
}
