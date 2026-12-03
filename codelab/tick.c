/* tick: wake every 10 ms on a QNX timer pulse and measure how late each
 * wake-up is.
 *
 *   tick [-P priority] [-n seconds]
 *
 * -P 0 leaves the thread at its normal priority; the default, 50, makes it
 * SCHED_FIFO 50, above every normal program.
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>

#define PERIOD_NS 10000000L   /* 10 ms */
#define PULSE_CODE_TICK (_PULSE_CODE_MINAVAIL + 0)

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int main(int argc, char **argv)
{
    int prio = 50, seconds = 10, c;
    while ((c = getopt(argc, argv, "P:n:")) != -1) {
        switch (c) {
        case 'P': prio = atoi(optarg); break;
        case 'n': seconds = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-P priority, 0 = normal] [-n seconds]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    /* 1. A real-time priority for this thread. */
    if (prio > 0) {
        struct sched_param sp = { .sched_priority = prio };
        int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        if (rc != 0) {
            fprintf(stderr, "SCHED_FIFO %d: error %d\n", prio, rc);
            return EXIT_FAILURE;
        }
    }

    /* 2. A channel to receive on, and a connection to it for the timer. */
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (chid == -1 || coid == -1) {
        perror("ChannelCreate/ConnectAttach");
        return EXIT_FAILURE;
    }

    /* 3. A periodic timer that sends a pulse. The pulse carries a priority:
     * the thread that receives it runs at that priority. */
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio > 0 ? prio : SIGEV_PULSE_PRIO_INHERIT, PULSE_CODE_TICK, 0);
    timer_t timer;
    struct itimerspec its = { .it_value = { 0, PERIOD_NS }, .it_interval = { 0, PERIOD_NS } };
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 || timer_settime(timer, 0, &its, NULL) == -1) {
        perror("timer");
        return EXIT_FAILURE;
    }

    /* 4. The loop: block until the pulse, then do the periodic work. */
    struct sched_param now;
    int policy;
    pthread_getschedparam(pthread_self(), &policy, &now);
    printf("tick: every 10 ms at %s %d for %d s\n", policy == SCHED_FIFO ? "SCHED_FIFO" : "normal priority",
           now.sched_priority, seconds);
    int64_t last = now_ns(), lo = 0, hi = 0;
    unsigned late = 0;
    for (int n = 1; n <= seconds * 100; n++) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                n--;
                continue;
            }
            perror("MsgReceivePulse");
            return EXIT_FAILURE;
        }
        int64_t t = now_ns();
        int64_t dev = t - last - PERIOD_NS;   /* + late, - early */
        last = t;
        if (dev < lo) lo = dev;
        if (dev > hi) hi = dev;
        if (dev > PERIOD_NS) late++;          /* a whole period late */
        if (n % 100 == 0) {
            printf("%3d s: interval 10 ms %+7.1f .. %+7.1f us, %u late\n", n / 100, lo / 1000.0, hi / 1000.0, late);
            fflush(stdout);
            lo = hi = 0;
            late = 0;
        }
    }
    return EXIT_SUCCESS;
}
