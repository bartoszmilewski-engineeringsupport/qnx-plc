/* plc-scan: the PLC scan cycle.
 *
 * A periodic QNX timer delivers a pulse to a private channel once per scan
 * period. The scan thread blocks in MsgReceivePulse() at a real-time
 * SCHED_FIFO priority, and each pulse runs one scan: read inputs, solve the
 * logic, write outputs. Every wake-up is timestamped so the jitter of the
 * cycle is measured and reported while it runs.
 *
 * Usage: plc-scan [-p period_us] [-P priority] [-n scans] [-r report_s]
 */
#include <errno.h>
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

#include "jitter.h"

#define PULSE_CODE_SCAN (_PULSE_CODE_MINAVAIL + 1)

struct options {
    unsigned long period_us;
    int priority;
    unsigned long scans;      /* 0 = run until SIGINT/SIGTERM */
    unsigned long report_s;
};

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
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
            "usage: %s [-p period_us] [-P priority] [-n scans] [-r report_s]\n"
            "  -p  scan period in microseconds (default 10000)\n"
            "  -P  SCHED_FIFO priority of the scan thread (default 50)\n"
            "  -n  stop after this many scans (default 0 = run until Ctrl-C)\n"
            "  -r  print jitter every N seconds (default 1)\n",
            prog);
}

static int parse_options(int argc, char **argv, struct options *o)
{
    o->period_us = 10000;
    o->priority = 50;
    o->scans = 0;
    o->report_s = 1;

    int c;
    while ((c = getopt(argc, argv, "p:P:n:r:h")) != -1) {
        switch (c) {
        case 'p': o->period_us = strtoul(optarg, NULL, 10); break;
        case 'P': o->priority = atoi(optarg); break;
        case 'n': o->scans = strtoul(optarg, NULL, 10); break;
        case 'r': o->report_s = strtoul(optarg, NULL, 10); break;
        default:  usage(argv[0]); return -1;
        }
    }
    if (o->period_us < 100 || o->period_us > 1000000 || o->report_s == 0 ||
        o->priority < 1 || o->priority > 254) {
        fprintf(stderr, "period must be 100..1000000 us, priority 1..254, report >= 1 s\n");
        return -1;
    }
    return 0;
}

/* One PLC scan. The I/O image and the conveyor logic plug in here. */
static void scan_once(unsigned long scan_no)
{
    (void)scan_no;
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

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    struct sched_param sp = { .sched_priority = opt.priority };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        fprintf(stderr, "warning: SCHED_FIFO %d not set: %s\n", opt.priority, strerror(rc));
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

    printf("plc-scan: period %lu us, priority %d, %s\n", opt.period_us, opt.priority,
           opt.scans ? "fixed scan count" : "Ctrl-C to stop");
    fflush(stdout);

    if (timer_settime(timer, 0, &its, NULL) == -1) {
        perror("timer_settime");
        return EXIT_FAILURE;
    }

    unsigned long scan_no = 0;
    uint64_t next_report = now_ns() + (uint64_t)opt.report_s * 1000000000ULL;
    char line[160];

    while (!g_stop && (opt.scans == 0 || scan_no < opt.scans)) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceivePulse");
            break;
        }
        if (pulse.code != PULSE_CODE_SCAN) {
            continue;
        }

        uint64_t t = now_ns();
        jitter_sample(&window, t);
        jitter_sample(&total, t);

        /* Expiries that fired while this pulse was still pending were folded
         * into it: those scan slots are lost. */
        int missed = timer_getoverrun(timer);
        if (missed > 0) {
            jitter_add_missed(&window, (uint64_t)missed);
            jitter_add_missed(&total, (uint64_t)missed);
        }
        scan_once(scan_no++);

        if (t >= next_report) {
            jitter_format(&window, line, sizeof line);
            printf("%s\n", line);
            fflush(stdout);
            jitter_reset(&window);
            next_report += (uint64_t)opt.report_s * 1000000000ULL;
        }
    }

    timer_delete(timer);
    ConnectDetach(coid);
    ChannelDestroy(chid);

    jitter_format(&total, line, sizeof line);
    printf("total: %s\n", line);
    print_histogram(&total);
    return EXIT_SUCCESS;
}
