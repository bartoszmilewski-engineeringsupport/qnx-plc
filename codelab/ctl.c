/* ctl: a controller for /dev/safeout. Every 10 ms, on a timer pulse, it
 * moves a running light one step along the 8 outputs and sends them.
 *
 *   ctl [-P priority]
 *
 * kill -USR1 <pid> makes it hang in an endless loop at its own priority,
 * like a bug would.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "safeout.h"

#define PERIOD_NS 10000000L
#define PULSE_CODE_TICK (_PULSE_CODE_MINAVAIL + 0)

static volatile sig_atomic_t hang;

static void on_usr1(int sig)
{
    (void)sig;
    hang = 1;
}

int main(int argc, char **argv)
{
    int prio = 50, c;
    while ((c = getopt(argc, argv, "P:")) != -1) {
        switch (c) {
        case 'P': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-P priority]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    signal(SIGUSR1, on_usr1);

    int fd = open(SAFEOUT_PATH, O_RDWR | O_CLOEXEC);
    if (fd == -1) {
        perror(SAFEOUT_PATH);
        return EXIT_FAILURE;
    }

    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        fprintf(stderr, "SCHED_FIFO %d: %s\n", prio, strerror(rc));
        return EXIT_FAILURE;
    }

    /* The same 10 ms timer pulse as tick.c. */
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, PULSE_CODE_TICK, 0);
    timer_t timer;
    struct itimerspec its = { .it_value = { 0, PERIOD_NS }, .it_interval = { 0, PERIOD_NS } };
    if (chid == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 ||
        timer_settime(timer, 0, &its, NULL) == -1) {
        perror("timer");
        return EXIT_FAILURE;
    }

    printf("ctl: pid %d drives %s every 10 ms at SCHED_FIFO %d\n", getpid(), SAFEOUT_PATH, prio);
    fflush(stdout);
    for (unsigned n = 0;; n++) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceivePulse");
            return EXIT_FAILURE;
        }
        while (hang) {
            /* the bug: spin here forever, at SCHED_FIFO prio */
        }
        uint8_t outputs = (uint8_t)(1u << (n / 25 % 8));   /* one step every 250 ms */
        rc = devctl(fd, SAFEOUT_DCMD_SET, &outputs, sizeof outputs, NULL);
        if (rc != EOK) {
            /* devctl() returns the error number; it does not set errno */
            fprintf(stderr, "ctl: devctl: %s\n", strerror(rc));
            return EXIT_FAILURE;
        }
        if (n % 100 == 0) {
            printf("ctl: %u s, outputs 0x%02x\n", n / 100, outputs);
            fflush(stdout);
        }
    }
}
