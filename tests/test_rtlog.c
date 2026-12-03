/* Host tests for rtlog.c: the ring, dropping when full, escaping, the writer. */
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "rtlog.h"

/* Everything drained so far, read back from a pipe. */
static int g_pipe[2];

static size_t read_all(char *buf, size_t len)
{
    size_t got = 0;
    for (;;) {
        ssize_t n = read(g_pipe[0], buf + got, len - 1 - got);
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
        if (got == len - 1) {
            break;
        }
    }
    buf[got] = '\0';
    return got;
}

static void test_lines_come_out_in_order(void)
{
    char buf[4096];
    rtlog("first %d", 1);
    rtlog("second %s", "two");
    CHECK(rtlog_drain(g_pipe[1]) == 2);
    close(g_pipe[1]);
    read_all(buf, sizeof buf);
    CHECK(strcmp(buf, "first 1\nsecond two\n") == 0);
    CHECK(rtlog_drain(-1) == 0);   /* nothing left */
}

static void test_full_ring_drops_and_counts(void)
{
    char buf[RTLOG_LINES * RTLOG_LINE_MAX * 2];
    unsigned long before = rtlog_dropped();
    for (int i = 0; i < RTLOG_LINES + 10; i++) {
        rtlog("line %d", i);
    }
    CHECK(rtlog_dropped() == before + 10);
    /* The kept lines come out, then one note of how many were lost. */
    CHECK(rtlog_drain(g_pipe[1]) == RTLOG_LINES);
    close(g_pipe[1]);
    read_all(buf, sizeof buf);
    CHECK(strncmp(buf, "line 0\nline 1\n", 14) == 0);
    char last[32];
    snprintf(last, sizeof last, "line %d\n", RTLOG_LINES - 1);
    CHECK(strstr(buf, last) != NULL);
    CHECK(strstr(buf, "rtlog: 10 lines dropped\n") != NULL);
    snprintf(last, sizeof last, "line %d\n", RTLOG_LINES);
    CHECK(strstr(buf, last) == NULL);
}

static void test_long_lines_are_cut(void)
{
    char buf[4096];
    char big[RTLOG_LINE_MAX * 2];
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    rtlog("%s", big);
    rtlog_drain(g_pipe[1]);
    close(g_pipe[1]);
    size_t n = read_all(buf, sizeof buf);
    CHECK(n == RTLOG_LINE_MAX);          /* cut, and still ends in a newline */
    CHECK(buf[n - 1] == '\n');
}

static void test_escape(void)
{
    char out[64];
    CHECK(rtlog_escape(out, sizeof out, "force di 0 on") == 13);
    CHECK(strcmp(out, "force di 0 on") == 0);
    rtlog_escape(out, sizeof out, "a\x1b[2Jb\r\n\"\\");
    CHECK(strcmp(out, "a\\x1b[2Jb\\x0d\\x0a\\\"\\\\") == 0);
    rtlog_escape(out, sizeof out, "\xff\x7f");
    CHECK(strcmp(out, "\\xff\\x7f") == 0);

    /* Never splits an escape, always terminated. */
    char small[6];
    rtlog_escape(small, sizeof small, "ab\x01");
    CHECK(strcmp(small, "ab") == 0);
    rtlog_escape(small, sizeof small, "abcdefgh");
    CHECK(strcmp(small, "abcde") == 0);
    char one[1];
    rtlog_escape(one, sizeof one, "x");
    CHECK(one[0] == '\0');
}

static void test_writer_thread(void)
{
    char buf[256];
    CHECK(rtlog_start(g_pipe[1], 0) == 0);
    rtlog("from the writer");
    /* The writer drains within its period; read blocks until it has. */
    ssize_t n = read(g_pipe[0], buf, sizeof buf - 1);
    CHECK(n == 16);
    buf[n > 0 ? n : 0] = '\0';
    CHECK(strcmp(buf, "from the writer\n") == 0);
    rtlog("flushed");
    rtlog_flush();
    n = read(g_pipe[0], buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = '\0';
    CHECK(strcmp(buf, "flushed\n") == 0);
}

static void fresh_pipe(void)
{
    if (pipe(g_pipe) != 0) {
        perror("pipe");
    }
}

int main(void)
{
    fresh_pipe();
    test_lines_come_out_in_order();
    close(g_pipe[0]);
    fresh_pipe();
    test_full_ring_drops_and_counts();
    close(g_pipe[0]);
    fresh_pipe();
    test_long_lines_are_cut();
    close(g_pipe[0]);
    test_escape();
    fresh_pipe();
    test_writer_thread();
    return check_summary("rtlog");
}
