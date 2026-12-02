/* plc-sim: the conveyor plant, on the field side of /dev/plc/io.
 *
 * Every step (a QNX timer pulse, 10 ms by default) it sends the plant's
 * sensor values to plc-iomgr and gets back the outputs to drive, then moves
 * the plant on by one step. If plc-iomgr is gone it drives all outputs to 0
 * itself (the field side's half of the safe state) and reconnects once a
 * second.
 *
 * Faults to test the PLC program: SIGUSR1 toggles a jam (the lead tote
 * sticks at the outfeed eye), SIGUSR2 toggles a broken motor:
 *   slay -s USR1 plc-sim
 *
 * Usage: plc-sim [-p period_us] [-P priority] [-r report_ms] [-i io_path]
 *                [-a arrival_s] [-R ready_s] [-B busy_s]
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#include "conveyor_sim.h"
#include "plc_io.h"

#define PULSE_CODE_STEP (_PULSE_CODE_MINAVAIL + 1)
#define RETRY_NS 1000000000ULL

static volatile sig_atomic_t g_stop;
static volatile sig_atomic_t g_toggle_jam;
static volatile sig_atomic_t g_toggle_motor;

static void on_signal(int sig)
{
    if (sig == SIGUSR1) {
        g_toggle_jam = 1;
    } else if (sig == SIGUSR2) {
        g_toggle_motor = 1;
    } else {
        g_stop = 1;
    }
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
            "usage: %s [-p period_us] [-P priority] [-r report_ms] [-i io_path]\n"
            "          [-a arrival_s] [-R ready_s] [-B busy_s]\n"
            "  -p  simulation step in microseconds (default 10000)\n"
            "  -P  priority of the step pulse (default 40)\n"
            "  -r  print the belt every N ms (default 1000)\n"
            "  -i  I/O device (default " PLC_IO_PATH ")\n"
            "  -a  a tote arrives at the infeed every N s (default 2)\n"
            "  -R  downstream ready for N s ... (default 8)\n"
            "  -B  ... then busy for N s; 0 = always ready (default 3)\n",
            prog);
}

int main(int argc, char **argv)
{
    unsigned long period_us = 10000;
    int priority = 40;
    unsigned long report_ms = 1000;
    const char *io_path = PLC_IO_PATH;
    sim_params_t params;
    sim_default_params(&params);

    int c;
    while ((c = getopt(argc, argv, "p:P:r:i:a:R:B:h")) != -1) {
        switch (c) {
        case 'p': period_us = strtoul(optarg, NULL, 10); break;
        case 'P': priority = atoi(optarg); break;
        case 'r': report_ms = strtoul(optarg, NULL, 10); break;
        case 'i': io_path = optarg; break;
        case 'a': params.arrival_s = atof(optarg); break;
        case 'R': params.ds_ready_s = atof(optarg); break;
        case 'B': params.ds_busy_s = atof(optarg); break;
        default:  usage(argv[0]); return EXIT_FAILURE;
        }
    }
    if (period_us < 1000 || period_us > 100000 || priority < 1 || priority > 254 ||
        report_ms < 50 || !(params.arrival_s >= 0.1) || !(params.ds_ready_s >= 0) ||
        !(params.ds_busy_s >= 0)) {   /* written as !(>=) so NaN is rejected too */
        fprintf(stderr, "bad option value (step 1000..100000 us, priority 1..254, "
                        "report >= 50 ms, arrival >= 0.1 s)\n");
        return EXIT_FAILURE;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = chid == -1 ? -1 : ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("channel");
        return EXIT_FAILURE;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, priority, PULSE_CODE_STEP, 0);
    timer_t timer;
    struct itimerspec its;
    its.it_value.tv_sec = (time_t)(period_us / 1000000);
    its.it_value.tv_nsec = (long)(period_us % 1000000) * 1000;
    its.it_interval = its.it_value;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 ||
        timer_settime(timer, 0, &its, NULL) == -1) {
        perror("step timer");
        return EXIT_FAILURE;
    }

    conveyor_sim_t sim;
    sim_init(&sim, &params);
    const double dt = (double)period_us / 1e6;

    int fd = -1;
    uint64_t next_retry = 0;
    uint64_t next_report = now_ns();
    plc_outputs_t out;
    memset(&out, 0, sizeof out);
    char line[256];

    printf("plc-sim: step %lu us, priority %d, I/O %s\n", period_us, priority, io_path);
    fflush(stdout);

    while (!g_stop) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceivePulse");
            break;
        }
        if (pulse.code != PULSE_CODE_STEP) {
            continue;
        }
        uint64_t now = now_ns();

        if (g_toggle_jam) {
            g_toggle_jam = 0;
            sim_set_jam(&sim, !sim.jammed);
            printf("plc-sim: jam %s\n", sim.jammed ? "ON (lead tote sticks at the outfeed eye)" : "cleared");
            fflush(stdout);
        }
        if (g_toggle_motor) {
            g_toggle_motor = 0;
            sim_set_motor_broken(&sim, !sim.motor_broken);
            printf("plc-sim: motor %s\n", sim.motor_broken ? "BROKEN" : "repaired");
            fflush(stdout);
        }

        if (fd == -1 && now >= next_retry) {
            fd = open(io_path, O_RDWR);
            if (fd == -1) {
                next_retry = now + RETRY_NS;
            } else {
                printf("plc-sim: connected to %s\n", io_path);
                fflush(stdout);
            }
        }

        if (fd != -1) {
            plc_xchg_t x;
            memset(&x, 0, sizeof x);
            sim_inputs(&sim, &x.in);
            plc_inputs_t sensors = x.in;
            int rc;
            /* A fault-injection signal must not look like a lost manager. */
            do {
                x.in = sensors;
                rc = devctl(fd, PLC_DCMD_FIELD_EXCHANGE, &x, sizeof x, NULL);
            } while (rc == EINTR && !g_stop);
            if (rc == EOK) {
                out = x.out;
            } else {
                printf("plc-sim: lost %s (%s), driving outputs to 0\n", io_path, strerror(rc));
                fflush(stdout);
                close(fd);
                fd = -1;
                next_retry = now + RETRY_NS;
            }
        }
        if (fd == -1) {
            memset(&out, 0, sizeof out);
        }

        sim_step(&sim, &out, dt);

        if (now >= next_report) {
            sim_format(&sim, &out, line, sizeof line);
            printf("%7.2fs %s%s\n", sim.t, line, fd == -1 ? "  [no I/O]" : "");
            fflush(stdout);
            next_report = now + (uint64_t)report_ms * 1000000ULL;
        }
    }

    timer_delete(timer);
    if (fd != -1) {
        close(fd);
    }
    printf("plc-sim: stopped at %.2f s, %llu totes delivered\n", sim.t,
           (unsigned long long)sim.delivered);
    return EXIT_SUCCESS;
}
