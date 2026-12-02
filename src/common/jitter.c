#include <math.h>
#include <stdio.h>

#include "jitter.h"

void jitter_init(jitter_stats_t *s, uint64_t period_ns)
{
    s->period_ns = period_ns;
    s->have_last = 0;
    s->last_ns = 0;
    jitter_reset(s);
}

void jitter_reset(jitter_stats_t *s)
{
    s->count = 0;
    s->min_dev_ns = 0;
    s->max_dev_ns = 0;
    s->max_abs_dev_ns = 0;
    s->sum_dev_ns = 0.0;
    s->sum_sq_dev_ns = 0.0;
    s->late = 0;
    s->missed = 0;
    for (int i = 0; i < JITTER_HIST_BUCKETS; i++) {
        s->hist[i] = 0;
    }
}

int jitter_bucket(uint64_t abs_dev_ns)
{
    uint64_t us = abs_dev_ns / 1000;
    int b = 0;
    while (us > 0 && b < JITTER_HIST_BUCKETS - 1) {
        us >>= 1;
        b++;
    }
    return b;
}

void jitter_sample(jitter_stats_t *s, uint64_t now_ns)
{
    if (!s->have_last) {
        s->have_last = 1;
        s->last_ns = now_ns;
        return;
    }

    uint64_t interval = now_ns - s->last_ns;
    s->last_ns = now_ns;

    int64_t dev = (int64_t)interval - (int64_t)s->period_ns;
    uint64_t abs_dev = dev < 0 ? (uint64_t)(-dev) : (uint64_t)dev;

    if (s->count == 0 || dev < s->min_dev_ns) {
        s->min_dev_ns = dev;
    }
    if (s->count == 0 || dev > s->max_dev_ns) {
        s->max_dev_ns = dev;
    }
    if (abs_dev > s->max_abs_dev_ns) {
        s->max_abs_dev_ns = abs_dev;
    }
    s->sum_dev_ns += (double)dev;
    s->sum_sq_dev_ns += (double)dev * (double)dev;
    if (interval >= 2 * s->period_ns) {
        s->late++;
    }
    s->hist[jitter_bucket(abs_dev)]++;
    s->count++;
}

double jitter_mean_ns(const jitter_stats_t *s)
{
    return s->count ? s->sum_dev_ns / (double)s->count : 0.0;
}

double jitter_stddev_ns(const jitter_stats_t *s)
{
    if (s->count == 0) {
        return 0.0;
    }
    double mean = jitter_mean_ns(s);
    double var = s->sum_sq_dev_ns / (double)s->count - mean * mean;
    return var > 0.0 ? sqrt(var) : 0.0;
}

int jitter_format(const jitter_stats_t *s, char *buf, size_t len)
{
    return snprintf(buf, len,
                    "scans=%llu min=%.1fus max=%.1fus mean=%.1fus sd=%.1fus late=%llu missed=%llu",
                    (unsigned long long)s->count,
                    (double)s->min_dev_ns / 1000.0,
                    (double)s->max_dev_ns / 1000.0,
                    jitter_mean_ns(s) / 1000.0,
                    jitter_stddev_ns(s) / 1000.0,
                    (unsigned long long)s->late,
                    (unsigned long long)s->missed);
}

void jitter_add_missed(jitter_stats_t *s, uint64_t n)
{
    s->missed += n;
}
