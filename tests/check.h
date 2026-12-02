/* Minimal test helper: CHECK(cond) counts failures; check_summary() at the end. */
#ifndef QNXPLC_CHECK_H
#define QNXPLC_CHECK_H

#include <stdio.h>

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

static inline int check_summary(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, g_checks, g_failed);
    return g_failed ? 1 : 0;
}

#endif
