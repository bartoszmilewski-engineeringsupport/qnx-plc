/* plc-load: CPU hogs for the load test.
 *
 * Starts N threads that spin at the normal priority without making a single
 * system call, so they compete for the CPU and nothing else (a shell busy
 * loop makes a kernel call per iteration and floods a kernel trace).
 *
 * The main thread, which ends them, runs SCHED_FIFO one above them: at the
 * spinners' priority or below it would never get a CPU back to stop them.
 *
 * Usage: plc-load [-t threads] [-s seconds] [-P priority]
 */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_stop;

static void *spin(void *arg)
{
    (void)arg;
    volatile unsigned long n = 0;
    while (!__atomic_load_n(&g_stop, __ATOMIC_RELAXED)) {
        n++;
    }
    return NULL;
}

/* Strict decimal in lo..hi; -1 if anything else. */
static int parse_int(const char *s, int lo, int hi)
{
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < lo || v > hi) {
        return -1;
    }
    return (int)v;
}

int main(int argc, char **argv)
{
    int threads = 8, seconds = 20, priority = 10;
    int c;
    while ((c = getopt(argc, argv, "t:s:P:h")) != -1) {
        switch (c) {
        case 't': threads = parse_int(optarg, 1, 64); break;
        case 's': seconds = parse_int(optarg, 1, 86400); break;
        case 'P': priority = parse_int(optarg, 1, 62); break;
        default:
            fprintf(stderr, "usage: %s [-t threads (8)] [-s seconds (20)] [-P priority (10)]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (threads < 1 || seconds < 1 || priority < 1) {
        /* 62 at most: the main thread runs one above, and above 63 needs root. */
        fprintf(stderr, "threads 1..64, seconds 1..86400, priority 1..62\n");
        return EXIT_FAILURE;
    }

    /* Above the spinners before they start, or the stop may never run. */
    struct sched_param mp = { .sched_priority = priority + 1 };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &mp);
    if (rc != 0) {
        fprintf(stderr, "plc-load: SCHED_FIFO %d for the main thread: %s\n", priority + 1, strerror(rc));
        return EXIT_FAILURE;
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    struct sched_param sp = { .sched_priority = priority };
    if (pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED) != 0 ||
        pthread_attr_setschedpolicy(&attr, SCHED_RR) != 0 ||
        pthread_attr_setschedparam(&attr, &sp) != 0) {
        fprintf(stderr, "plc-load: priority %d not usable\n", priority);
        return EXIT_FAILURE;
    }

    pthread_t tid[64];
    for (int i = 0; i < threads; i++) {
        rc = pthread_create(&tid[i], &attr, spin, NULL);
        if (rc != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(rc));
            return EXIT_FAILURE;
        }
    }
    printf("plc-load: pid %d, %d threads spinning at priority %d for %d s\n", (int)getpid(), threads, priority,
           seconds);
    fflush(stdout);
    sleep((unsigned)seconds);
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < threads; i++) {
        pthread_join(tid[i], NULL);
    }
    return EXIT_SUCCESS;
}
