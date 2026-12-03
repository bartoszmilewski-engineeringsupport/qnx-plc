#include <string.h>

#include "supervise.h"

void sv_default_policy(sv_policy_t *p)
{
    p->delay_min_ms = 200;
    p->delay_max_ms = 5000;
    p->stable_ms = 10000;
    p->max_deaths = 5;
    p->window_ms = 60000;
}

void sv_init(sv_child_t *c, const sv_policy_t *p)
{
    memset(c, 0, sizeof *c);
    c->p = *p;
    if (c->p.max_deaths >= SV_MAX_DEATHS) {
        c->p.max_deaths = SV_MAX_DEATHS - 1;
    }
    if (c->p.delay_min_ms == 0) {
        c->p.delay_min_ms = 1;
    }
    if (c->p.delay_max_ms < c->p.delay_min_ms) {
        c->p.delay_max_ms = c->p.delay_min_ms;
    }
    c->state = SV_WAITING;
    c->due_ms = 0;   /* the first start is due at once */
}

void sv_started(sv_child_t *c, uint64_t now_ms)
{
    c->state = SV_RUNNING;
    c->started_ms = now_ms;
    c->starts++;
}

static void forget_old_deaths(sv_child_t *c, uint64_t now_ms)
{
    unsigned keep = 0;
    for (unsigned i = 0; i < c->ndeaths; i++) {
        if (now_ms - c->deaths[i] < c->p.window_ms) {
            c->deaths[keep++] = c->deaths[i];
        }
    }
    c->ndeaths = keep;
}

sv_state_t sv_exited(sv_child_t *c, uint64_t now_ms, int stopping)
{
    if (stopping) {
        c->state = SV_DONE;
        return c->state;
    }
    if (c->state == SV_RUNNING && now_ms - c->started_ms >= c->p.stable_ms) {
        c->delay_ms = 0;   /* it ran well for a while: restart quickly again */
    }

    forget_old_deaths(c, now_ms);
    if (c->ndeaths < SV_MAX_DEATHS) {
        c->deaths[c->ndeaths++] = now_ms;
    }
    if (c->ndeaths > c->p.max_deaths) {
        c->state = SV_FAILED;
        return c->state;
    }

    if (c->delay_ms == 0) {
        c->delay_ms = c->p.delay_min_ms;
    } else {
        c->delay_ms = c->delay_ms > c->p.delay_max_ms / 2 ? c->p.delay_max_ms : c->delay_ms * 2;
    }
    c->state = SV_WAITING;
    c->due_ms = now_ms + c->delay_ms;
    return c->state;
}

int sv_due(const sv_child_t *c, uint64_t now_ms)
{
    return c->state == SV_WAITING && now_ms >= c->due_ms;
}

const char *sv_state_name(sv_state_t s)
{
    switch (s) {
    case SV_WAITING: return "WAITING";
    case SV_RUNNING: return "RUNNING";
    case SV_FAILED:  return "FAILED";
    case SV_DONE:    return "DONE";
    }
    return "?";
}

int sv_split(char *cmd, char **argv, int max)
{
    int argc = 0;
    char *p = cmd;
    for (;;) {
        while (*p == ' ' || *p == '\t') {
            *p++ = '\0';
        }
        if (*p == '\0') {
            break;
        }
        if (argc >= max - 1) {
            return -1;
        }
        argv[argc++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
    }
    if (argc == 0) {
        return -1;
    }
    argv[argc] = NULL;
    return argc;
}
