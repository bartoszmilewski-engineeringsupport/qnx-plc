/* Physics of the demo conveyor, stepped at a fixed time step. Pure C with no
 * OS calls, so it is unit-tested on the build host. plc-sim wraps it with a
 * timer and the field-side exchange through /dev/plc/io.
 *
 * Positions are in metres along the belt, 0 at the infeed end. A tote's
 * position is its front edge; it covers [x - tote_len, x]. tote[0] is the
 * lead tote (furthest along).
 */
#ifndef QNXPLC_CONVEYOR_SIM_H
#define QNXPLC_CONVEYOR_SIM_H

#include <stddef.h>
#include <stdint.h>

#include "plc_types.h"

#define SIM_MAX_TOTES 16

typedef struct {
    double belt_len;      /* m */
    double tote_len;      /* m */
    double min_gap;       /* m, free space needed behind the last tote to release the next */
    double speed;         /* m/s at full speed */
    double accel;         /* m/s^2 */
    double decel;         /* m/s^2 */
    double pe_infeed;     /* m, photo-eye positions */
    double pe_outfeed;
    double arrival_s;     /* a tote arrives at the infeed queue this often */
    int    queue_max;
    double c2_speed;      /* m/s, the takeaway conveyor C2 (motor M2) */
    double ds_ready_s;    /* the area after C2 cycles ready / busy; busy 0 = always ready */
    double ds_busy_s;
} sim_params_t;

typedef struct {
    sim_params_t p;
    double   t;                     /* simulated time, s */
    double   v;                     /* C1 belt speed, m/s */
    double   v2;                    /* C2 belt speed, m/s */
    double   tote[SIM_MAX_TOTES];
    int      n;
    int      queue;                 /* totes waiting at the infeed */
    double   next_arrival;
    uint64_t delivered;
    int      jammed;                /* injected fault: the lead tote sticks at the outfeed eye */
    int      motor_broken;          /* injected fault: M1 does not turn */
    int      motor2_broken;         /* injected fault: M2 does not turn */
} conveyor_sim_t;

void sim_default_params(sim_params_t *p);
void sim_init(conveyor_sim_t *s, const sim_params_t *p);

/* Field inputs as the plant presents them (buttons released). */
void sim_inputs(const conveyor_sim_t *s, plc_inputs_t *in);

/* Advance by dt seconds with these outputs applied. */
void sim_step(conveyor_sim_t *s, const plc_outputs_t *out, double dt);

/* Fault injection for testing the PLC program. */
void sim_set_jam(conveyor_sim_t *s, int on);
void sim_set_motor_broken(conveyor_sim_t *s, int on);
void sim_set_motor2_broken(conveyor_sim_t *s, int on);

int  sim_downstream_ready(const conveyor_sim_t *s);
/* Can a tote cross from C1 to C2 now: C2 moving and the area after it ready. */
int  sim_transfer_open(const conveyor_sim_t *s);
int  sim_pe_blocked(const conveyor_sim_t *s, double pos);

/* One status line with an ASCII picture of the belt. */
int  sim_format(const conveyor_sim_t *s, const plc_outputs_t *out, char *buf, size_t len);

#endif
