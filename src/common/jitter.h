/* Scan-cycle jitter statistics.
 *
 * Feed one monotonic timestamp per scan with jitter_sample(). Each pair of
 * consecutive timestamps is an interval; its deviation from the nominal
 * period is the jitter. Pure C with no OS calls, so it is unit-tested on the
 * build host.
 */
#ifndef QNXPLC_JITTER_H
#define QNXPLC_JITTER_H

#include <stddef.h>
#include <stdint.h>

/* Histogram of |deviation|: bucket 0 is < 1 us, bucket i (i >= 1) is
 * [2^(i-1), 2^i) us, and the last bucket also takes everything above. */
#define JITTER_HIST_BUCKETS 16

typedef struct {
    uint64_t period_ns;       /* nominal scan period */
    uint64_t count;           /* intervals measured since init/reset */
    int64_t  min_dev_ns;      /* most negative deviation (woke early) */
    int64_t  max_dev_ns;      /* most positive deviation (woke late) */
    uint64_t max_abs_dev_ns;
    double   sum_dev_ns;
    double   sum_sq_dev_ns;
    uint64_t late;            /* intervals of 2 periods or more: a late wake-up */
    uint64_t missed;          /* timer expiries that never became a scan */
    uint64_t hist[JITTER_HIST_BUCKETS];
    uint64_t last_ns;         /* timestamp of the previous sample */
    int      have_last;
} jitter_stats_t;

void   jitter_init(jitter_stats_t *s, uint64_t period_ns);
/* Clears the counters but keeps the period and the last timestamp, so the
 * next sample still measures a full interval. */
void   jitter_reset(jitter_stats_t *s);
void   jitter_sample(jitter_stats_t *s, uint64_t now_ns);
/* Adds expiries the timer dropped because the previous pulse was still
 * pending (timer_getoverrun() on QNX). */
void   jitter_add_missed(jitter_stats_t *s, uint64_t n);
int    jitter_bucket(uint64_t abs_dev_ns);
double jitter_mean_ns(const jitter_stats_t *s);
double jitter_stddev_ns(const jitter_stats_t *s);
/* One-line summary in microseconds; returns snprintf's result. */
int    jitter_format(const jitter_stats_t *s, char *buf, size_t len);

#endif
