/* Logging from a real-time thread without waiting on the output.
 *
 * printf + fflush on a log file can block a thread for as long as the file
 * system takes, and a 10 ms scan or the I/O manager's single dispatch thread
 * must not wait for that. rtlog() formats into a fixed ring of lines and
 * returns: the lock is held only for one memcpy, there is no allocation and
 * no system call (an uncontended mutex takes none). A writer thread at a low
 * priority does the write()s. When the ring is full the line is dropped and
 * counted, and the writer reports how many were lost.
 *
 * One log per process, for its standard output.
 */
#ifndef QNXPLC_RTLOG_H
#define QNXPLC_RTLOG_H

#include <stddef.h>

#define RTLOG_LINES    64    /* lines waiting at most */
#define RTLOG_LINE_MAX 256   /* bytes per line with its newline; longer lines are cut */

/* Start the writer thread: it writes the lines to fd every 20 ms. With
 * priority > 0 it runs SCHED_RR at that priority (keep it low), else at the
 * default for a new thread. 0 or an errno value. */
int rtlog_start(int fd, int priority);

/* Queue one line (a newline is added). Never blocks on the output. */
void rtlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Write what is queued to fd now, from the calling thread; returns the
 * number of lines. The writer thread uses this; call it directly only where
 * waiting is fine (start-up, exit, tests). fd -1 discards. */
int rtlog_drain(int fd);

/* Write everything queued to the writer's fd (standard output before
 * rtlog_start) now, from the calling thread: before exit. */
void rtlog_flush(void);

/* Lines lost to a full ring since the start. */
unsigned long rtlog_dropped(void);

/* Copy src for a log line: printable ASCII stays, '"' and '\' get a
 * backslash, anything else becomes \xNN, so a client's text cannot forge
 * log lines or send terminal escapes. Cut at a whole character to fit len
 * with its terminating NUL. Returns the length written. */
size_t rtlog_escape(char *dst, size_t len, const char *src);

#endif
