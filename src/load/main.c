/* plc-load: CPU hogs for the load test.
 *
 * Starts N threads that spin at the normal priority without making a single
 * system call, so they compete for the CPU and nothing else (a shell busy
 * loop makes a kernel call per iteration and floods a kernel trace).
 *
 * Usage: plc-load [-t threads] [-s seconds] [-P priority]
 */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile int g_stop;

static void *spin(void *arg)
{
    (void)arg;
    volatile unsigned long n = 0;
    while (!g_stop) {
        n++;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int threads = 8, seconds = 20, priority = 10;
    int c;
    while ((c = getopt(argc, argv, "t:s:P:h")) != -1) {
        switch (c) {
        case 't': threads = atoi(optarg); break;
        case 's': seconds = atoi(optarg); break;
        case 'P': priority = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-t threads (8)] [-s seconds (20)] [-P priority (10)]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (threads < 1 || threads > 64 || seconds < 1 || priority < 1 || priority > 63) {
        fprintf(stderr, "threads 1..64, seconds >= 1, priority 1..63\n");
        return EXIT_FAILURE;
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    struct sched_param sp = { .sched_priority = priority };
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_RR);
    pthread_attr_setschedparam(&attr, &sp);

    pthread_t tid[64];
    for (int i = 0; i < threads; i++) {
        int rc = pthread_create(&tid[i], &attr, spin, NULL);
        if (rc != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(rc));
            return EXIT_FAILURE;
        }
    }
    printf("plc-load: pid %d, %d threads spinning at priority %d for %d s\n", (int)getpid(), threads, priority,
           seconds);
    fflush(stdout);
    sleep((unsigned)seconds);
    g_stop = 1;
    for (int i = 0; i < threads; i++) {
        pthread_join(tid[i], NULL);
    }
    return EXIT_SUCCESS;
}
