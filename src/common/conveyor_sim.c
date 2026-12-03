#include <math.h>
#include <stdio.h>
#include <string.h>

#include "conveyor_io.h"
#include "conveyor_sim.h"

#define BELT_CELLS 30   /* width of the ASCII belt in sim_format() */

void sim_default_params(sim_params_t *p)
{
    p->belt_len = 3.0;
    p->tote_len = 0.4;
    p->min_gap = 0.1;
    p->speed = 0.5;
    p->accel = 2.0;
    p->decel = 4.0;
    p->pe_infeed = 0.3;
    p->pe_outfeed = 2.9;
    /* A little faster than the PLC releases them (0.8 m pitch at 0.5 m/s,
     * one every 1.6 s), so a tote is always waiting and the gaps are even;
     * the upstream holds the rest once the queue is full. */
    p->arrival_s = 1.5;
    p->queue_max = 5;
    p->c2_speed = 0.6;   /* a little faster than C1, so totes leave with a gap */
    p->ds_ready_s = 8.0;
    p->ds_busy_s = 3.0;
}

void sim_init(conveyor_sim_t *s, const sim_params_t *p)
{
    memset(s, 0, sizeof *s);
    s->p = *p;
    if (!(s->p.arrival_s >= 1e-3)) {   /* also catches NaN; keeps sim_step finite */
        s->p.arrival_s = 1e-3;
    }
    s->next_arrival = s->p.arrival_s;
}

int sim_downstream_ready(const conveyor_sim_t *s)
{
    if (s->p.ds_busy_s <= 0.0) {
        return 1;
    }
    if (s->p.ds_ready_s <= 0.0) {
        return 0;
    }
    return fmod(s->t, s->p.ds_ready_s + s->p.ds_busy_s) < s->p.ds_ready_s;
}

int sim_transfer_open(const conveyor_sim_t *s)
{
    return s->v2 > 0.05 && sim_downstream_ready(s);
}

int sim_pe_blocked(const conveyor_sim_t *s, double pos)
{
    for (int i = 0; i < s->n; i++) {
        if (s->tote[i] - s->p.tote_len <= pos && pos <= s->tote[i]) {
            return 1;
        }
    }
    return 0;
}

void sim_inputs(const conveyor_sim_t *s, plc_inputs_t *in)
{
    memset(in, 0, sizeof *in);
    in->di |= PLC_BIT(DI_STOP_PB_NC) | PLC_BIT(DI_ESTOP_NC);
    if (s->v > 0.05) {
        in->di |= PLC_BIT(DI_MOTOR_FB);
    }
    if (s->v2 > 0.05) {
        in->di |= PLC_BIT(DI_MOTOR2_FB);
    }
    if (sim_pe_blocked(s, s->p.pe_infeed)) {
        in->di |= PLC_BIT(DI_PE_INFEED);
    }
    if (sim_pe_blocked(s, s->p.pe_outfeed)) {
        in->di |= PLC_BIT(DI_PE_OUTFEED);
    }
    if (sim_downstream_ready(s)) {
        in->di |= PLC_BIT(DI_DOWNSTREAM_READY);
    }
    in->ai[AI_BELT_SPEED_MMS] = (int16_t)lround(s->v * 1000.0);
    in->ai[AI_TOTES_ON_BELT] = (int16_t)s->n;
    in->ai[AI_INFEED_QUEUE] = (int16_t)s->queue;
    in->ai[AI_DELIVERED] = (int16_t)(s->delivered % 32768);
    in->ai[AI_C2_SPEED_MMS] = (int16_t)lround(s->v2 * 1000.0);
}

void sim_set_jam(conveyor_sim_t *s, int on)
{
    s->jammed = on != 0;
}

void sim_set_motor_broken(conveyor_sim_t *s, int on)
{
    s->motor_broken = on != 0;
}

void sim_set_motor2_broken(conveyor_sim_t *s, int on)
{
    s->motor2_broken = on != 0;
}

static void ramp_motor(const conveyor_sim_t *s, double *v, double speed, int run, double dt)
{
    double target = run ? speed : 0.0;
    if (*v < target) {
        *v = fmin(target, *v + s->p.accel * dt);
    } else if (*v > target) {
        *v = fmax(target, *v - s->p.decel * dt);
    }
}

static void move_totes(conveyor_sim_t *s, double dt)
{
    double d = s->v * dt;
    int ready = sim_transfer_open(s);

    for (int i = 0; i < s->n; i++) {
        double x = s->tote[i];
        double nx = x + d;
        if (i == 0) {
            /* The end stop holds a tote that has not started across yet. */
            if (!ready && x <= s->p.belt_len) {
                nx = fmin(nx, s->p.belt_len);
            }
            /* One that has started across rests on C2 too: the faster
             * belt carries it, so it finishes crossing even when C1 has
             * paused for a busy area after C2. */
            if (x > s->p.belt_len) {
                nx = x + fmax(s->v, s->v2) * dt;
            }
            /* Injected jam: the lead tote sticks once it reaches the
             * outfeed eye, and the belt slips under it. */
            if (s->jammed && x >= s->p.pe_outfeed) {
                nx = x;
            } else if (s->jammed) {
                nx = fmin(nx, s->p.pe_outfeed);
            }
        } else {
            /* Totes cannot overlap: they queue nose to tail. */
            nx = fmin(nx, s->tote[i - 1] - s->p.tote_len);
        }
        s->tote[i] = fmax(nx, x);
    }

    /* A tote fully past the end belongs to the next conveyor. */
    while (s->n > 0 && s->tote[0] - s->p.tote_len >= s->p.belt_len) {
        memmove(&s->tote[0], &s->tote[1], (size_t)(s->n - 1) * sizeof s->tote[0]);
        s->n--;
        s->delivered++;
    }
}

static void infeed(conveyor_sim_t *s, int release)
{
    if (!release || s->queue == 0 || s->n == SIM_MAX_TOTES) {
        return;
    }
    if (s->n > 0 && s->tote[s->n - 1] - s->p.tote_len < s->p.min_gap) {
        return;
    }
    s->tote[s->n++] = 0.0;
    s->queue--;
}

void sim_step(conveyor_sim_t *s, const plc_outputs_t *out, double dt)
{
    s->t += dt;
    while (s->t >= s->next_arrival) {
        if (s->queue < s->p.queue_max) {
            s->queue++;
        }
        s->next_arrival += s->p.arrival_s;
    }
    ramp_motor(s, &s->v, s->p.speed,
               (out->dq & PLC_BIT(DQ_MOTOR_RUN)) != 0 && !s->motor_broken, dt);
    ramp_motor(s, &s->v2, s->p.c2_speed,
               (out->dq & PLC_BIT(DQ_MOTOR2_RUN)) != 0 && !s->motor2_broken, dt);
    move_totes(s, dt);
    infeed(s, (out->dq & PLC_BIT(DQ_INFEED_RELEASE)) != 0);
}

int sim_format(const conveyor_sim_t *s, const plc_outputs_t *out, char *buf, size_t len)
{
    char belt[BELT_CELLS + 1];
    double cell = s->p.belt_len / BELT_CELLS;
    for (int i = 0; i < BELT_CELLS; i++) {
        belt[i] = sim_pe_blocked(s, (i + 0.5) * cell) ? '#' : '.';
    }
    belt[BELT_CELLS] = '\0';

    return snprintf(buf, len,
                    "queue=%d >|%s|> %s  speed=%dmm/s motor=%s c2=%dmm/s m2=%s release=%s "
                    "on_belt=%d delivered=%llu PE=%d%d%s%s%s",
                    s->queue, belt, sim_downstream_ready(s) ? "ready" : "busy ",
                    (int)lround(s->v * 1000.0),
                    (out->dq & PLC_BIT(DQ_MOTOR_RUN)) ? "on" : "off",
                    (int)lround(s->v2 * 1000.0),
                    (out->dq & PLC_BIT(DQ_MOTOR2_RUN)) ? "on" : "off",
                    (out->dq & PLC_BIT(DQ_INFEED_RELEASE)) ? "on" : "off",
                    s->n, (unsigned long long)s->delivered,
                    sim_pe_blocked(s, s->p.pe_infeed), sim_pe_blocked(s, s->p.pe_outfeed),
                    s->jammed ? " [JAM]" : "", s->motor_broken ? " [MOTOR BROKEN]" : "",
                    s->motor2_broken ? " [M2 BROKEN]" : "");
}
