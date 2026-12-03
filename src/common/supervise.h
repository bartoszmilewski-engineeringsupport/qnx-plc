/* Restart policy of plc-super: when to restart a supervised process that
 * died, and when to give up on it.
 *
 *   A process that dies is restarted after a delay: 200 ms the first time,
 *   doubling on each death up to 5 s, back to 200 ms once it has run for
 *   10 s.
 *   More than 5 deaths within 60 s is a crash loop: the process is left
 *   down (FAILED). For the PLC that means the outputs stay safe and a person
 *   has to look, rather than a broken program flapping the line.
 *   Any end is a death, exit status 0 included: a PLC process has no reason
 *   to end by itself, and a stray SIGTERM must not leave the line without
 *   its controller or I/O. Only plc-super shutting down ends it for good.
 *
 * Pure C, no OS calls: time comes in as milliseconds, so the policy is tested
 * on the build host.
 */
#ifndef QNXPLC_SUPERVISE_H
#define QNXPLC_SUPERVISE_H

#include <stdint.h>

#define SV_MAX_DEATHS 16   /* upper limit of sv_policy_t.max_deaths */

typedef enum {
    SV_WAITING = 0,   /* not running; (re)start due at due_ms */
    SV_RUNNING,
    SV_FAILED,        /* crash loop: given up */
    SV_DONE,          /* ended while plc-super was stopping: not restarted */
} sv_state_t;

typedef struct {
    uint32_t delay_min_ms;   /* first restart delay */
    uint32_t delay_max_ms;   /* the delay doubles up to this */
    uint32_t stable_ms;      /* running this long resets the delay */
    uint32_t max_deaths;     /* more deaths than this ... */
    uint32_t window_ms;      /* ... within this window is a crash loop */
} sv_policy_t;

typedef struct {
    sv_policy_t p;
    sv_state_t  state;
    uint64_t    started_ms;
    uint64_t    due_ms;
    uint32_t    delay_ms;           /* delay used for the last restart, 0 = none yet */
    uint64_t    deaths[SV_MAX_DEATHS];
    unsigned    ndeaths;            /* deaths inside the window, oldest first */
    unsigned    starts;
} sv_child_t;

void sv_default_policy(sv_policy_t *p);
void sv_init(sv_child_t *c, const sv_policy_t *p);

/* The process was started (spawned) at now. */
void sv_started(sv_child_t *c, uint64_t now_ms);

/* The process ended (or could not be spawned) at now, however it ended.
 * stopping = plc-super is shutting down, so it stays down. Returns the new
 * state: SV_WAITING with due_ms set, SV_FAILED or SV_DONE (stopping only). */
sv_state_t sv_exited(sv_child_t *c, uint64_t now_ms, int stopping);

/* Is a (re)start due? */
int sv_due(const sv_child_t *c, uint64_t now_ms);

const char *sv_state_name(sv_state_t s);

/* Split a command line on blanks, in place, into argv (NULL-terminated).
 * Returns argc, or -1 if it is empty or needs more than max - 1 words. */
int sv_split(char *cmd, char **argv, int max);

#endif
