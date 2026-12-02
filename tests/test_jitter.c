/* Host unit tests for the jitter statistics (plain C, runs on Linux or QNX). */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "jitter.h"

static int g_failed;
static int g_checks;

#define CHECK(cond)                                                     \
    do {                                                                \
        g_checks++;                                                     \
        if (!(cond)) {                                                  \
            g_failed++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while (0)

#define MS 1000000ULL
#define US 1000ULL

static void test_first_sample_only_sets_baseline(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 5 * MS);
    CHECK(s.count == 0);
    CHECK(s.late == 0);
    CHECK(s.missed == 0);
}

static void test_exact_period_has_zero_deviation(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 0);
    jitter_sample(&s, 10 * MS);
    jitter_sample(&s, 20 * MS);
    CHECK(s.count == 2);
    CHECK(s.min_dev_ns == 0);
    CHECK(s.max_dev_ns == 0);
    CHECK(s.max_abs_dev_ns == 0);
    CHECK(s.hist[0] == 2);
}

static void test_late_and_early_wakeups(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 0);
    jitter_sample(&s, 10 * MS + 30 * US);  /* interval 10.030 ms: +30 us */
    jitter_sample(&s, 20 * MS);            /* interval  9.970 ms: -30 us */
    CHECK(s.count == 2);
    CHECK(s.max_dev_ns == 30000);
    CHECK(s.min_dev_ns == -30000);
    CHECK(s.max_abs_dev_ns == 30000);
    /* 30 us falls in bucket [16, 32) us = index 5 */
    CHECK(s.hist[5] == 2);
}

static void test_histogram_buckets(void)
{
    CHECK(jitter_bucket(0) == 0);
    CHECK(jitter_bucket(999) == 0);          /* < 1 us */
    CHECK(jitter_bucket(1 * US) == 1);       /* [1, 2) us */
    CHECK(jitter_bucket(3 * US) == 2);       /* [2, 4) us */
    CHECK(jitter_bucket(1000 * US) == 10);   /* [512, 1024) us */
    CHECK(jitter_bucket(1000 * MS) == JITTER_HIST_BUCKETS - 1);
}

static void test_two_period_gap_counts_late(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 0);
    jitter_sample(&s, 15 * MS);  /* 1.5 periods: late but not counted */
    CHECK(s.late == 0);
    jitter_sample(&s, 40 * MS);  /* 2.5 periods */
    CHECK(s.late == 1);
    jitter_sample(&s, 50 * MS);
    CHECK(s.late == 1);
}

static void test_missed_expiries_add_up_and_reset(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_add_missed(&s, 2);
    jitter_add_missed(&s, 0);
    jitter_add_missed(&s, 3);
    CHECK(s.missed == 5);
    jitter_reset(&s);
    CHECK(s.missed == 0);
}

static void test_mean_and_stddev(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 0);
    jitter_sample(&s, 10 * MS + 10 * US);  /* +10 us */
    jitter_sample(&s, 20 * MS);            /* -10 us */
    CHECK(fabs(jitter_mean_ns(&s)) < 1e-6);
    CHECK(fabs(jitter_stddev_ns(&s) - 10000.0) < 1e-6);
}

static void test_reset_keeps_period_and_last_timestamp(void)
{
    jitter_stats_t s;
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 0);
    jitter_sample(&s, 10 * MS + 50 * US);
    jitter_reset(&s);
    CHECK(s.count == 0);
    CHECK(s.max_abs_dev_ns == 0);
    CHECK(s.period_ns == 10 * MS);
    /* the next sample still forms an interval with the one before the reset */
    jitter_sample(&s, 20 * MS + 50 * US);
    CHECK(s.count == 1);
    CHECK(s.max_abs_dev_ns == 0);
}

static void test_empty_stats_are_safe(void)
{
    jitter_stats_t s;
    char buf[256];
    jitter_init(&s, 10 * MS);
    CHECK(jitter_mean_ns(&s) == 0.0);
    CHECK(jitter_stddev_ns(&s) == 0.0);
    CHECK(jitter_format(&s, buf, sizeof buf) > 0);
}

static void test_format_reports_fields_in_microseconds(void)
{
    jitter_stats_t s;
    char buf[256];
    jitter_init(&s, 10 * MS);
    jitter_sample(&s, 0);
    jitter_sample(&s, 10 * MS + 12 * US);
    jitter_sample(&s, 20 * MS);
    jitter_format(&s, buf, sizeof buf);
    CHECK(strstr(buf, "scans=2") != NULL);
    CHECK(strstr(buf, "max=12.0us") != NULL);
    CHECK(strstr(buf, "min=-12.0us") != NULL);
    CHECK(strstr(buf, "late=0 missed=0") != NULL);
}

static void test_format_truncates_safely(void)
{
    jitter_stats_t s;
    char buf[8];
    jitter_init(&s, 10 * MS);
    memset(buf, 'x', sizeof buf);
    jitter_format(&s, buf, sizeof buf);
    CHECK(buf[sizeof buf - 1] == '\0');
}

int main(void)
{
    test_first_sample_only_sets_baseline();
    test_exact_period_has_zero_deviation();
    test_late_and_early_wakeups();
    test_histogram_buckets();
    test_two_period_gap_counts_late();
    test_missed_expiries_add_up_and_reset();
    test_mean_and_stddev();
    test_reset_keeps_period_and_last_timestamp();
    test_empty_stats_are_safe();
    test_format_reports_fields_in_microseconds();
    test_format_truncates_safely();

    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
