/* plc-scan: the PLC scan cycle.
 *
 * A periodic QNX timer delivers a pulse to a private channel once per scan
 * period. The scan thread blocks in MsgReceivePulse() at a real-time
 * SCHED_FIFO priority, and each pulse runs one scan: read inputs, solve the
 * logic, write outputs. Every wake-up is timestamped so the jitter of the
 * cycle is measured and reported while it runs.
 *
 * I/O goes through the plc-iomgr resource manager (/dev/plc/io): one devctl
 * message per scan hands over the outputs of the previous scan and brings
 * back fresh inputs, like a cyclic fieldbus exchange. If this process dies or
 * stalls, plc-iomgr drops the outputs to the safe state. It refuses to start
 * when that watchdog could not catch it: a period over a fifth of the
 * watchdog timeout, or a priority not below the watchdog's.
 *
 * Nothing in the loop waits on the log: lines go through rtlog, written out
 * by a low-priority thread.
 *
 * Usage: plc-scan [-p period_us] [-P priority] [-n scans] [-r report_s]
 *                 [-i io_path|none] [-l conveyor|mirror]
 *
 * SIGUSR1 makes it hang (an endless loop at its priority), to test the
 * watchdog and plc-super.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/trace.h>

#include "jitter.h"
#include "conveyor_prog.h"
#include "io_image.h"
#include "plc_io.h"
#include "plc_shm.h"
#include "rtlog.h"

#define PULSE_CODE_SCAN (_PULSE_CODE_MINAVAIL + 1)
#define LOG_PRIO 10   /* rtlog's writer: far below the scan */

/* User events in a kernel trace (tracelogger), two numbers each:
 *   SCAN_START  scan number, wake-up deviation from the period in ns (signed)
 *   SCAN_END    scan number, time from wake-up to the end of the scan in ns
 * tools/trace-report.py reads them. */
#define PLC_TRACE_SCAN_START (_NTO_TRACE_USERFIRST + 0)
#define PLC_TRACE_SCAN_END   (_NTO_TRACE_USERFIRST + 1)

struct options {
    unsigned long period_us;
    int priority;
    unsigned long scans;      /* 0 = run until SIGINT/SIGTERM */
    unsigned long report_s;
    const char *io_path;      /* "none" = run without I/O */
    const char *logic;        /* "conveyor" or "mirror" */
};

static volatile sig_atomic_t g_stop;
static volatile sig_atomic_t g_hang;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* Fault injection: SIGUSR1 makes the scan hang in an endless loop at its
 * real-time priority, like a PLC program stuck in a bad loop. */
static void on_hang(int sig)
{
    (void)sig;
    g_hang = 1;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-p period_us] [-P priority] [-n scans] [-r report_s]"
            " [-i io_path|none] [-l conveyor|mirror]\n"
            "  -p  scan period in microseconds (default 10000)\n"
            "  -P  SCHED_FIFO priority of the scan thread (default 50)\n"
            "  -n  stop after this many scans (default 0 = run until Ctrl-C)\n"
            "  -r  print jitter every N seconds (default 1)\n"
            "  -i  I/O device (default " PLC_IO_PATH ", or none)\n"
            "  -l  PLC program: conveyor (default) or mirror (DQn = DIn)\n",
            prog);
}

static int parse_options(int argc, char **argv, struct options *o)
{
    o->period_us = 10000;
    o->priority = 50;
    o->scans = 0;
    o->report_s = 1;
    o->io_path = PLC_IO_PATH;
    o->logic = "conveyor";

    int c;
    while ((c = getopt(argc, argv, "p:P:n:r:i:l:h")) != -1) {
        switch (c) {
        case 'p': o->period_us = strtoul(optarg, NULL, 10); break;
        case 'P': o->priority = atoi(optarg); break;
        case 'n': o->scans = strtoul(optarg, NULL, 10); break;
        case 'r': o->report_s = strtoul(optarg, NULL, 10); break;
        case 'i': o->io_path = optarg; break;
        case 'l': o->logic = optarg; break;
        default:  usage(argv[0]); return -1;
        }
    }
    if (o->period_us < 100 || o->period_us > 1000000 || o->report_s == 0 ||
        o->priority < 1 || o->priority > 254 ||
        (strcmp(o->logic, "conveyor") != 0 && strcmp(o->logic, "mirror") != 0)) {
        fprintf(stderr, "period must be 100..1000000 us, priority 1..254, report >= 1 s, "
                        "logic conveyor or mirror\n");
        return -1;
    }
    return 0;
}

/* The PLC program, run once per scan on the input image, producing the
 * output image: the conveyor program, or with -l mirror a test program in
 * which each output follows the input with the same number. */
static conv_prog_t g_conv;
static int g_mirror;

static void scan_once(const plc_inputs_t *in, plc_outputs_t *out, uint32_t dt_ms)
{
    if (g_mirror) {
        memset(out, 0, sizeof *out);
        out->dq = in->di;
        return;
    }
    conv_state_t was_state = g_conv.state;
    conv_fault_t was_fault = g_conv.fault;
    conv_scan(&g_conv, in, out, dt_ms);
    if (g_conv.state != was_state || g_conv.fault != was_fault) {
        if (g_conv.state == CONV_FAULT) {
            rtlog("plc-scan: FAULT: %s", conv_fault_name(g_conv.fault));
        } else {
            rtlog("plc-scan: %s", conv_state_name(g_conv.state));
        }
    }
}

/* Open the I/O device and check the scan against its watchdog; -1 on
 * failure. A scan the watchdog does not outrank could starve it while stuck
 * in a loop, and one with too long a period would trip it in normal running. */
static int io_open(const char *path, const struct options *o)
{
    int fd = open(path, O_RDWR);
    if (fd == -1) {
        fprintf(stderr, "open %s: %s (is plc-iomgr running?)\n", path, strerror(errno));
        return -1;
    }
    plc_io_watchdog_t wd;
    memset(&wd, 0, sizeof wd);
    int rc = devctl(fd, PLC_DCMD_WATCHDOG, &wd, sizeof wd, NULL);
    if (rc != EOK) {
        fprintf(stderr, "plc-scan: cannot read the watchdog settings of %s: %s\n", path, strerror(rc));
        close(fd);
        return -1;
    }
    const char *why = io_watchdog_fits(o->period_us, o->priority, wd.timeout_ms, (int)wd.priority);
    if (why != NULL) {
        fprintf(stderr, "plc-scan: period %lu us at priority %d does not fit the watchdog of %s "
                        "(%u ms at priority %u): %s\n",
                o->period_us, o->priority, path, (unsigned)wd.timeout_ms, (unsigned)wd.priority, why);
        close(fd);
        return -1;
    }
    return fd;
}

/* Become the controller: from now on the watchdog counts. */
static int io_claim(int fd, const char *path)
{
    int rc = devctl(fd, PLC_DCMD_CLAIM, NULL, 0, NULL);
    if (rc != EOK) {
        fprintf(stderr, "claim %s: %s\n", path,
                rc == EBUSY ? "another controller is running" : strerror(rc));
        return -1;
    }
    return 0;
}

/* Timing for the HMI, in shared memory: written from the real-time loop
 * with no system call. Optional: without it the PLC runs the same. */
static plc_scan_shm_t *shm_open_scan(const struct options *o)
{
    plc_scan_shm_t *shm = plc_shm_map(PLC_SHM_SCAN, sizeof *shm, 1);
    if (shm == NULL) {
        fprintf(stderr, "warning: no shared memory %s for the HMI\n", PLC_SHM_SCAN);
        return NULL;
    }
    /* A writer that died mid-update left the count odd: make it even, so
     * the begin/end pairs below leave it even when readers may read. */
    shm->seq = (shm->seq + 1u) & ~1u;
    plc_shm_write_begin(&shm->seq);
    shm->pid = (int32_t)getpid();
    shm->period_us = (uint32_t)o->period_us;
    shm->priority = o->priority;
    shm->report_s = (uint32_t)o->report_s;
    shm->first_scan_ms = 0;
    memset(&shm->window, 0, sizeof shm->window);
    shm->scans = 0;
    memset(shm->ring, 0, sizeof shm->ring);   /* touch every page now, not in the loop */
    __atomic_store_n(&shm->head, 0, __ATOMIC_RELEASE);
    plc_shm_write_end(&shm->seq);
    shm->magic = PLC_SHM_MAGIC;
    return shm;
}

static int32_t clamp_i32(int64_t v)
{
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

static void shm_publish_window(plc_scan_shm_t *shm, const jitter_stats_t *w, uint64_t scans,
                               uint64_t io_sum_ns, uint64_t io_count, uint64_t io_max_ns)
{
    plc_jitter_summary_t j;
    j.scans = (uint32_t)w->count;
    j.min_ns = clamp_i32(w->count ? w->min_dev_ns : 0);
    j.max_ns = clamp_i32(w->count ? w->max_dev_ns : 0);
    j.mean_ns = clamp_i32((int64_t)jitter_mean_ns(w));
    j.sd_ns = clamp_i32((int64_t)jitter_stddev_ns(w));
    j.late = (uint32_t)w->late;
    j.missed = (uint32_t)w->missed;
    j.io_avg_ns = (uint32_t)(io_count ? io_sum_ns / io_count : 0);
    j.io_max_ns = (uint32_t)io_max_ns;
    plc_shm_write_begin(&shm->seq);
    shm->window = j;
    shm->scans = scans;
    plc_shm_write_end(&shm->seq);
}

static void print_histogram(const jitter_stats_t *s)
{
    printf("jitter histogram (|deviation|):\n");
    for (int i = 0; i < JITTER_HIST_BUCKETS; i++) {
        if (s->hist[i] == 0) {
            continue;
        }
        char label[32];
        if (i == 0) {
            snprintf(label, sizeof label, "< 1 us");
        } else if (i == JITTER_HIST_BUCKETS - 1) {
            snprintf(label, sizeof label, ">= %u us", 1u << (i - 1));
        } else {
            snprintf(label, sizeof label, "%u .. %u us", 1u << (i - 1), 1u << i);
        }
        printf("  %18s : %llu\n", label, (unsigned long long)s->hist[i]);
    }
}

int main(int argc, char **argv)
{
    struct options opt;
    if (parse_options(argc, argv, &opt) != 0) {
        return EXIT_FAILURE;
    }
    g_mirror = strcmp(opt.logic, "mirror") == 0;
    conv_params_t conv_params;
    conv_default_params(&conv_params);
    conv_init(&g_conv, &conv_params);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sa.sa_handler = on_hang;
    sigaction(SIGUSR1, &sa, NULL);

    int io_fd = -1;
    if (strcmp(opt.io_path, "none") != 0) {
        io_fd = io_open(opt.io_path, &opt);
        if (io_fd == -1) {
            return EXIT_FAILURE;
        }
    }

    /* Without its real-time priority the scan is not the scan the watchdog
     * check above approved, and anything at normal priority can delay it. */
    struct sched_param sp = { .sched_priority = opt.priority };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        fprintf(stderr, "plc-scan: SCHED_FIFO %d not set: %s\n", opt.priority, strerror(rc));
        return EXIT_FAILURE;
    }
    rc = rtlog_start(STDOUT_FILENO, LOG_PRIO);
    if (rc != 0) {
        fprintf(stderr, "plc-scan: log thread: %s\n", strerror(rc));
        return EXIT_FAILURE;
    }

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (chid == -1) {
        perror("ChannelCreate");
        return EXIT_FAILURE;
    }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("ConnectAttach");
        return EXIT_FAILURE;
    }

    /* The pulse carries the scan priority, so the receiving thread runs at it. */
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, opt.priority, PULSE_CODE_SCAN, 0);

    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        perror("timer_create");
        return EXIT_FAILURE;
    }

    struct itimerspec its;
    its.it_value.tv_sec = opt.period_us / 1000000;
    its.it_value.tv_nsec = (long)(opt.period_us % 1000000) * 1000;
    its.it_interval = its.it_value;

    jitter_stats_t window, total;
    jitter_init(&window, (uint64_t)opt.period_us * 1000);
    jitter_init(&total, (uint64_t)opt.period_us * 1000);

    printf("plc-scan: period %lu us, priority %d, I/O %s, program %s, %s\n", opt.period_us,
           opt.priority, io_fd == -1 ? "none" : opt.io_path, opt.logic,
           opt.scans ? "fixed scan count" : "Ctrl-C to stop");
    fflush(stdout);

    unsigned long scan_no = 0;
    uint64_t next_report = now_ns() + (uint64_t)opt.report_s * 1000000000ULL;
    char line[200];
    plc_xchg_t xchg;
    plc_outputs_t outputs;
    uint64_t io_max_ns = 0, io_sum_ns = 0, io_count = 0;
    int exit_code = EXIT_SUCCESS;
    unsigned long us_carry = 0;

    memset(&outputs, 0, sizeof outputs);
    /* Only the controller feeds the HMI: a measuring run without I/O (load
     * tests) must not overwrite its timing. */
    plc_scan_shm_t *shm = io_fd != -1 ? shm_open_scan(&opt) : NULL;
    uint64_t prev_t = 0;

    /* Claim last, so the set-up above does not count against the watchdog:
     * the first exchange comes one period after the claim. */
    if (io_fd != -1 && io_claim(io_fd, opt.io_path) != 0) {
        return EXIT_FAILURE;
    }
    if (timer_settime(timer, 0, &its, NULL) == -1) {
        perror("timer_settime");
        return EXIT_FAILURE;
    }

    while (!g_stop && (opt.scans == 0 || scan_no < opt.scans)) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceivePulse");
            break;
        }
        if (g_hang) {
            printf("plc-scan: SIGUSR1: hanging in an endless loop at priority %d\n", opt.priority);
            fflush(stdout);
            for (;;) {
            }
        }
        if (pulse.code != PULSE_CODE_SCAN) {
            continue;
        }

        uint64_t t = now_ns();
        jitter_sample(&window, t);
        jitter_sample(&total, t);
        int32_t dev_ns = prev_t ? clamp_i32((int64_t)(t - prev_t) - (int64_t)opt.period_us * 1000) : 0;
        if (shm != NULL && prev_t != 0) {
            plc_shm_ring_push(shm, dev_ns);
        }
        prev_t = t;
        /* Kernel trace marker (seen only while tracelogger runs): this
         * scan's number and how far its wake-up was from the period. */
        trace_logi(PLC_TRACE_SCAN_START, (unsigned)scan_no, (unsigned)dev_ns);

        /* Expiries that fired while this pulse was still pending were folded
         * into it: those scan slots are lost. */
        int missed = timer_getoverrun(timer);
        if (missed > 0) {
            jitter_add_missed(&window, (uint64_t)missed);
            jitter_add_missed(&total, (uint64_t)missed);
        }
        /* Outputs of the last scan go out, fresh inputs come back. */
        memset(&xchg, 0, sizeof xchg);
        xchg.out = outputs;
        if (io_fd != -1) {
            uint64_t io_t0 = now_ns();
            int rc_io = devctl(io_fd, PLC_DCMD_CTRL_EXCHANGE, &xchg, sizeof xchg, NULL);
            uint64_t io_ns = now_ns() - io_t0;
            if (rc_io != EOK) {
                rtlog("plc-scan: I/O exchange failed: %s%s", strerror(rc_io),
                      rc_io == EPERM ? " (lost control, outputs are in the safe state)" : "");
                exit_code = 3;
                break;
            }
            io_sum_ns += io_ns;
            io_count++;
            if (io_ns > io_max_ns) {
                io_max_ns = io_ns;
            }
        }
        /* The program counts time in ms; carry sub-ms periods over. Lost
         * scan slots still passed in the plant, so the program's timers
         * (motor feedback, jam) advance by them too. */
        us_carry += (unsigned long)opt.period_us * (1ul + (missed > 0 ? (unsigned long)missed : 0ul));
        scan_once(&xchg.in, &outputs, (uint32_t)(us_carry / 1000));
        us_carry %= 1000;
        trace_logi(PLC_TRACE_SCAN_END, (unsigned)scan_no, (unsigned)(now_ns() - t));
        scan_no++;
        if (scan_no == 1) {
            /* CLOCK_MONOTONIC counts from boot: at power-on this is the time
             * from the kernel starting to the PLC controlling the outputs. */
            rtlog("plc-scan: first scan %.3f s after boot", (double)t / 1e9);
            if (shm != NULL) {
                plc_shm_write_begin(&shm->seq);
                shm->first_scan_ms = (uint32_t)(t / 1000000u);
                plc_shm_write_end(&shm->seq);
            }
        }

        if (t >= next_report) {
            int n = jitter_format(&window, line, sizeof line);
            if (io_count && n > 0 && (size_t)n < sizeof line) {
                snprintf(line + n, sizeof line - (size_t)n, " io_avg=%.1fus io_max=%.1fus",
                         (double)io_sum_ns / (double)io_count / 1000.0, (double)io_max_ns / 1000.0);
            }
            if (shm != NULL) {
                shm_publish_window(shm, &window, scan_no, io_sum_ns, io_count, io_max_ns);
            }
            io_max_ns = io_sum_ns = io_count = 0;
            rtlog("%s", line);
            jitter_reset(&window);
            next_report += (uint64_t)opt.report_s * 1000000000ULL;
        }
    }

    timer_delete(timer);
    ConnectDetach(coid);
    ChannelDestroy(chid);
    if (io_fd != -1) {
        close(io_fd);   /* plc-iomgr takes the outputs to the safe state */
    }
    rtlog_flush();      /* the loop's lines before the totals */

    jitter_format(&total, line, sizeof line);
    printf("total: %s\n", line);
    print_histogram(&total);
    return exit_code;
}
