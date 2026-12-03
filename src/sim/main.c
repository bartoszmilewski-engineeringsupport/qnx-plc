/* plc-sim: the conveyor plant, on the field side of /dev/plc/io.
 *
 * Every step (a QNX timer pulse, 10 ms by default) it sends the plant's
 * sensor values to plc-iomgr and gets back the outputs to drive, then moves
 * the plant on by one step. If plc-iomgr is gone it drives all outputs to 0
 * itself (the field side's half of the safe state) and reconnects once a
 * second.
 *
 * Faults to test the PLC program: SIGUSR1 toggles a jam (the lead tote
 * sticks at the outfeed eye), SIGUSR2 a broken M1, SIGRTMIN (41) a broken
 * M2 (plc_shm.h):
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

#include "conveyor_io.h"
#include "conveyor_sim.h"
#include "plc_shm.h"
#include "plc_io.h"

/* shm_publish copies at most PLC_SHM_TOTES; the HMI should see them all. */
_Static_assert(PLC_SHM_TOTES == SIM_MAX_TOTES, "the HMI picture must hold every tote");

#define PULSE_CODE_STEP (_PULSE_CODE_MINAVAIL + 1)
#define RETRY_NS 1000000000ULL

static volatile sig_atomic_t g_stop;
static volatile sig_atomic_t g_toggle_jam;
static volatile sig_atomic_t g_toggle_motor;
static volatile sig_atomic_t g_toggle_motor2;

static void on_signal(int sig)
{
    if (sig == PLC_SIM_SIG_JAM) {
        g_toggle_jam = 1;
    } else if (sig == PLC_SIM_SIG_MOTOR) {
        g_toggle_motor = 1;
    } else if (sig == PLC_SIM_SIG_MOTOR2) {
        g_toggle_motor2 = 1;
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

/* A picture of the plant for the HMI (a real plant would have a camera).
 * The PLC never sees this: its inputs come only through /dev/plc/io. */
static void shm_publish(plc_sim_shm_t *shm, const conveyor_sim_t *sim, const plc_outputs_t *out,
                        int io_connected)
{
    plc_shm_write_begin(&shm->seq);
    shm->belt_len_m = (float)sim->p.belt_len;
    shm->tote_len_m = (float)sim->p.tote_len;
    shm->pe_in_m = (float)sim->p.pe_infeed;
    shm->pe_out_m = (float)sim->p.pe_outfeed;
    shm->t_s = sim->t;
    shm->steps++;   /* the HMI checks this moves before it signals our pid */
    shm->speed_mps = (float)sim->v;
    int n = sim->n < PLC_SHM_TOTES ? sim->n : PLC_SHM_TOTES;
    shm->ntotes = n;
    for (int i = 0; i < n; i++) {
        shm->tote_m[i] = (float)sim->tote[i];
    }
    shm->queue = sim->queue;
    shm->delivered = (uint32_t)sim->delivered;
    shm->motor_on = (out->dq & PLC_BIT(DQ_MOTOR_RUN)) != 0;
    shm->release_on = (out->dq & PLC_BIT(DQ_INFEED_RELEASE)) != 0;
    shm->ds_ready = (uint32_t)sim_downstream_ready(sim);
    shm->jammed = (uint32_t)sim->jammed;
    shm->motor_broken = (uint32_t)sim->motor_broken;
    shm->io_connected = (uint32_t)io_connected;
    shm->speed2_mps = (float)sim->v2;
    shm->motor2_on = (out->dq & PLC_BIT(DQ_MOTOR2_RUN)) != 0;
    shm->motor2_broken = (uint32_t)sim->motor2_broken;
    plc_shm_write_end(&shm->seq);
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
            "  -a  a tote arrives at the infeed every N s (default 1.5)\n"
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
    sigaction(PLC_SIM_SIG_MOTOR2, &sa, NULL);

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
    plc_sim_shm_t *shm = plc_shm_map(PLC_SHM_SIM, sizeof *shm, 1);
    if (shm == NULL) {
        fprintf(stderr, "warning: no shared memory %s for the HMI\n", PLC_SHM_SIM);
    } else {
        shm->seq = (shm->seq + 1u) & ~1u;   /* even, even if a writer died mid-update */
        shm->pid = (int32_t)getpid();
        shm->magic = PLC_SHM_MAGIC;
    }
    const double dt = (double)period_us / 1e6;

    int fd = -1;
    uint64_t next_retry = 0;
    uint64_t next_report = now_ns();
    plc_outputs_t out;
    memset(&out, 0, sizeof out);
    char line[320];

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
            printf("plc-sim: motor M1 %s\n", sim.motor_broken ? "BROKEN" : "repaired");
            fflush(stdout);
        }
        if (g_toggle_motor2) {
            g_toggle_motor2 = 0;
            sim_set_motor2_broken(&sim, !sim.motor2_broken);
            printf("plc-sim: motor M2 %s\n", sim.motor2_broken ? "BROKEN" : "repaired");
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
        if (shm != NULL) {
            shm_publish(shm, &sim, &out, fd != -1);
        }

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
    if (shm != NULL) {
        shm->magic = 0;   /* nobody signals a pid that may be reused */
        shm->pid = 0;
    }
    printf("plc-sim: stopped at %.2f s, %llu totes delivered\n", sim.t,
           (unsigned long long)sim.delivered);
    return EXIT_SUCCESS;
}
