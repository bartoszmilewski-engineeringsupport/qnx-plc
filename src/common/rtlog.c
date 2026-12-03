/* Logging from a real-time thread: see rtlog.h. */
#include "rtlog.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WRITER_PERIOD_NS (20 * 1000000L)

typedef struct {
    unsigned short len;
    char text[RTLOG_LINE_MAX];
} line_t;

static line_t g_ring[RTLOG_LINES];
static unsigned g_head;              /* next slot to fill */
static unsigned g_count;             /* lines waiting */
static unsigned long g_dropped;      /* lines lost to a full ring */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;   /* the ring: one memcpy at a time */

/* Writers (the thread, a flush) take turns, so lines keep their order. */
static pthread_mutex_t g_drain_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long g_dropped_told;
static int g_fd = STDOUT_FILENO;   /* the writer's, until rtlog_start */

void rtlog(const char *fmt, ...)
{
    /* Format on the caller's stack, outside the lock. */
    line_t l;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(l.text, sizeof l.text, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    /* Cut to leave room for the newline (in place of the NUL). */
    size_t len = (size_t)n < sizeof l.text - 1 ? (size_t)n : sizeof l.text - 1;
    l.text[len++] = '\n';
    l.len = (unsigned short)len;

    pthread_mutex_lock(&g_lock);
    if (g_count == RTLOG_LINES) {
        g_dropped++;
    } else {
        line_t *slot = &g_ring[g_head];
        slot->len = l.len;
        memcpy(slot->text, l.text, len);
        g_head = (g_head + 1) % RTLOG_LINES;
        g_count++;
    }
    pthread_mutex_unlock(&g_lock);
}

static void write_all(int fd, const char *p, size_t len)
{
    while (fd != -1 && len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return;   /* nowhere to log to: nothing better to do */
        }
        p += n;
        len -= (size_t)n;
    }
}

int rtlog_drain(int fd)
{
    int lines = 0;
    pthread_mutex_lock(&g_drain_lock);
    for (;;) {
        line_t l;
        unsigned long dropped;
        pthread_mutex_lock(&g_lock);
        int have = g_count > 0;
        if (have) {
            const line_t *slot = &g_ring[(g_head + RTLOG_LINES - g_count) % RTLOG_LINES];
            l.len = slot->len;
            memcpy(l.text, slot->text, slot->len);
            g_count--;
        }
        dropped = g_dropped;
        pthread_mutex_unlock(&g_lock);
        if (!have) {
            if (dropped != g_dropped_told) {
                char note[64];
                int n = snprintf(note, sizeof note, "rtlog: %lu lines dropped\n", dropped - g_dropped_told);
                write_all(fd, note, (size_t)n);
                g_dropped_told = dropped;
            }
            break;
        }
        write_all(fd, l.text, l.len);
        lines++;
    }
    pthread_mutex_unlock(&g_drain_lock);
    return lines;
}

void rtlog_flush(void)
{
    rtlog_drain(g_fd);
}

unsigned long rtlog_dropped(void)
{
    pthread_mutex_lock(&g_lock);
    unsigned long d = g_dropped;
    pthread_mutex_unlock(&g_lock);
    return d;
}

static void *writer(void *arg)
{
    (void)arg;
    for (;;) {
        rtlog_drain(g_fd);
        struct timespec ts = { 0, WRITER_PERIOD_NS };
        nanosleep(&ts, NULL);
    }
    return NULL;
}

int rtlog_start(int fd, int priority)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (priority > 0) {
        /* Not the creator's real-time priority: the writer must never
         * compete with the thread that logs. */
        struct sched_param sp = { .sched_priority = priority };
        pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&attr, SCHED_RR);
        pthread_attr_setschedparam(&attr, &sp);
    }
    g_fd = fd;
    pthread_t tid;
    int rc = pthread_create(&tid, &attr, writer, NULL);
    pthread_attr_destroy(&attr);
    return rc;
}

size_t rtlog_escape(char *dst, size_t len, const char *src)
{
    static const char hex[] = "0123456789abcdef";
    size_t o = 0;
    if (len == 0) {
        return 0;
    }
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        char e[4];
        size_t n;
        if (*p == '"' || *p == '\\') {
            e[0] = '\\';
            e[1] = (char)*p;
            n = 2;
        } else if (*p >= 0x20 && *p < 0x7f) {
            e[0] = (char)*p;
            n = 1;
        } else {
            e[0] = '\\';
            e[1] = 'x';
            e[2] = hex[*p >> 4];
            e[3] = hex[*p & 0xf];
            n = 4;
        }
        if (o + n >= len) {
            break;
        }
        memcpy(dst + o, e, n);
        o += n;
    }
    dst[o] = '\0';
    return o;
}
