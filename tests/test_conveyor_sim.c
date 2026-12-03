/* Host unit tests for the conveyor physics. */
#include <math.h>
#include <string.h>

#include "check.h"
#include "conveyor_io.h"
#include "conveyor_sim.h"

#define DT 0.01

static plc_outputs_t out_bits(uint32_t dq)
{
    plc_outputs_t o;
    memset(&o, 0, sizeof o);
    o.dq = dq;
    return o;
}

static void run(conveyor_sim_t *s, uint32_t dq, double seconds)
{
    plc_outputs_t o = out_bits(dq);
    int steps = (int)lround(seconds / DT);
    for (int i = 0; i < steps; i++) {
        sim_step(s, &o, DT);
    }
}

/* Plant with no arrivals and an always-ready downstream unless changed. */
static void quiet_plant(conveyor_sim_t *s)
{
    sim_params_t p;
    sim_default_params(&p);
    p.arrival_s = 1e9;
    p.ds_busy_s = 0;
    sim_init(s, &p);
}

static void test_inputs_at_rest(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    sim_inputs(&s, &in);
    CHECK(in.di & PLC_BIT(DI_STOP_PB_NC));
    CHECK(in.di & PLC_BIT(DI_ESTOP_NC));
    CHECK(!(in.di & PLC_BIT(DI_START_PB)));
    CHECK(!(in.di & PLC_BIT(DI_MOTOR_FB)));
    CHECK(in.di & PLC_BIT(DI_DOWNSTREAM_READY));
    CHECK(in.ai[AI_BELT_SPEED_MMS] == 0);
}

static void test_motor_ramps_up_and_down(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 0.1);
    CHECK(s.v > 0.15 && s.v < 0.25);           /* 2 m/s^2 for 0.1 s */
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 1.0);
    CHECK(fabs(s.v - s.p.speed) < 1e-9);
    sim_inputs(&s, &in);
    CHECK(in.di & PLC_BIT(DI_MOTOR_FB));
    CHECK(in.ai[AI_BELT_SPEED_MMS] == 500);
    run(&s, 0, 0.2);
    CHECK(s.v == 0.0);                          /* 4 m/s^2 stops it in 0.125 s */
    sim_inputs(&s, &in);
    CHECK(!(in.di & PLC_BIT(DI_MOTOR_FB)));
}

static void test_totes_arrive_in_queue(void)
{
    conveyor_sim_t s;
    sim_params_t p;
    sim_default_params(&p);
    p.arrival_s = 2.0;
    p.queue_max = 3;
    sim_init(&s, &p);
    run(&s, 0, 4.5);
    CHECK(s.queue == 2);
    run(&s, 0, 10.0);
    CHECK(s.queue == 3);                        /* capped */
    CHECK(s.n == 0);                            /* nothing released */
}

static void test_release_needs_space(void)
{
    conveyor_sim_t s;
    quiet_plant(&s);
    s.queue = 3;
    run(&s, PLC_BIT(DQ_INFEED_RELEASE), 1.0);   /* belt stopped: only one enters */
    CHECK(s.n == 1);
    CHECK(s.queue == 2);
    CHECK(s.tote[0] == 0.0);

    run(&s, PLC_BIT(DQ_INFEED_RELEASE) | PLC_BIT(DQ_MOTOR_RUN), 2.0);
    CHECK(s.n >= 2);
    for (int i = 1; i < s.n; i++) {             /* released with a gap */
        CHECK(s.tote[i - 1] - s.p.tote_len - s.tote[i] >= s.p.min_gap - 0.02);
    }
}

static void test_tote_rides_at_belt_speed(void)
{
    conveyor_sim_t s;
    quiet_plant(&s);
    s.queue = 1;
    run(&s, PLC_BIT(DQ_INFEED_RELEASE), DT);
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 0.5);         /* ramp: 0.25 s to 0.5 m/s */
    double x0 = s.tote[0];
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 1.0);
    CHECK(fabs(s.tote[0] - x0 - 0.5) < 0.01);
}

static void test_photo_eyes_see_totes(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    s.n = 1;
    s.tote[0] = 0.5;                             /* covers 0.1 .. 0.5 */
    sim_inputs(&s, &in);
    CHECK(in.di & PLC_BIT(DI_PE_INFEED));        /* eye at 0.3 */
    CHECK(!(in.di & PLC_BIT(DI_PE_OUTFEED)));
    s.tote[0] = 2.95;
    sim_inputs(&s, &in);
    CHECK(!(in.di & PLC_BIT(DI_PE_INFEED)));
    CHECK(in.di & PLC_BIT(DI_PE_OUTFEED));       /* eye at 2.9 */
    CHECK(in.ai[AI_TOTES_ON_BELT] == 1);
}

static void test_ready_downstream_takes_totes(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    s.n = 1;
    s.tote[0] = 2.5;
    run(&s, PLC_BIT(DQ_MOTOR_RUN) | PLC_BIT(DQ_MOTOR2_RUN), 3.0);
    CHECK(s.n == 0);
    CHECK(s.delivered == 1);
    sim_inputs(&s, &in);
    CHECK(in.ai[AI_DELIVERED] == 1);
}

/* C2 stopped: the end stop holds the lead tote even though the area after
 * C2 is ready; once M2 runs, it crosses. */
static void test_stopped_c2_holds_totes(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    s.n = 1;
    s.tote[0] = 2.5;
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 3.0);
    CHECK(s.delivered == 0);
    CHECK(fabs(s.tote[0] - s.p.belt_len) < 1e-9);
    CHECK(!sim_transfer_open(&s));
    sim_inputs(&s, &in);
    CHECK(!(in.di & PLC_BIT(DI_MOTOR2_FB)));
    CHECK(in.ai[AI_C2_SPEED_MMS] == 0);

    run(&s, PLC_BIT(DQ_MOTOR_RUN) | PLC_BIT(DQ_MOTOR2_RUN), 2.0);
    CHECK(s.delivered == 1);
    CHECK(fabs(s.v2 - s.p.c2_speed) < 1e-9);
    sim_inputs(&s, &in);
    CHECK(in.di & PLC_BIT(DI_MOTOR2_FB));
    CHECK(in.ai[AI_C2_SPEED_MMS] == 600);
}

/* A tote already crossing when C1 pauses (area after C2 busy) is carried
 * off by C2, not left straddling the gap. */
static void test_crossing_tote_finishes_on_c2(void)
{
    conveyor_sim_t s;
    sim_params_t p;
    sim_default_params(&p);
    p.arrival_s = 1e9;
    p.ds_ready_s = 0.0;                           /* never ready */
    p.ds_busy_s = 1.0;
    sim_init(&s, &p);
    s.n = 1;
    s.tote[0] = p.belt_len + 0.1;                 /* front already on C2 */
    run(&s, PLC_BIT(DQ_MOTOR2_RUN), 2.0);         /* C1 stopped, C2 runs */
    CHECK(s.n == 0);
    CHECK(s.delivered == 1);
}

static void test_broken_m2_does_not_turn(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    sim_set_motor2_broken(&s, 1);
    run(&s, PLC_BIT(DQ_MOTOR_RUN) | PLC_BIT(DQ_MOTOR2_RUN), 1.0);
    CHECK(s.v2 == 0.0);
    CHECK(s.v > 0.0);                             /* M1 is a separate motor */
    sim_inputs(&s, &in);
    CHECK(!(in.di & PLC_BIT(DI_MOTOR2_FB)));
    CHECK(in.di & PLC_BIT(DI_MOTOR_FB));
}

static void test_busy_downstream_stops_and_accumulates(void)
{
    conveyor_sim_t s;
    sim_params_t p;
    sim_default_params(&p);
    p.arrival_s = 1e9;
    p.ds_ready_s = 0.0;                           /* never ready */
    p.ds_busy_s = 1.0;
    sim_init(&s, &p);
    CHECK(!sim_downstream_ready(&s));
    s.n = 3;
    s.tote[0] = 2.0;
    s.tote[1] = 1.0;
    s.tote[2] = 0.2;
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 10.0);
    CHECK(s.delivered == 0);
    CHECK(fabs(s.tote[0] - p.belt_len) < 1e-9);  /* at the end stop */
    CHECK(fabs(s.tote[1] - (p.belt_len - p.tote_len)) < 1e-9);
    CHECK(fabs(s.tote[2] - (p.belt_len - 2 * p.tote_len)) < 1e-9);
}

static void test_downstream_cycles(void)
{
    conveyor_sim_t s;
    sim_params_t p;
    sim_default_params(&p);
    p.ds_ready_s = 2.0;
    p.ds_busy_s = 1.0;
    sim_init(&s, &p);
    CHECK(sim_downstream_ready(&s));
    run(&s, 0, 2.5);
    CHECK(!sim_downstream_ready(&s));
    run(&s, 0, 1.0);
    CHECK(sim_downstream_ready(&s));
}

static void test_safe_outputs_stop_everything(void)
{
    conveyor_sim_t s;
    quiet_plant(&s);
    s.queue = 2;
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 1.0);
    run(&s, 0, 1.0);                              /* all outputs 0 */
    CHECK(s.v == 0.0);
    CHECK(s.n == 0);
    CHECK(s.queue == 2);
}

static void test_jam_holds_lead_tote_at_outfeed_eye(void)
{
    conveyor_sim_t s;
    quiet_plant(&s);
    s.n = 2;
    s.tote[0] = 2.0;
    s.tote[1] = 1.0;
    sim_set_jam(&s, 1);
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 10.0);
    CHECK(s.delivered == 0);
    CHECK(sim_pe_blocked(&s, s.p.pe_outfeed));     /* stuck on the eye */
    CHECK(s.tote[0] < s.p.belt_len);
    CHECK(fabs(s.tote[1] - (s.tote[0] - s.p.tote_len)) < 1e-9);  /* pushed up behind */
    sim_set_jam(&s, 0);
    run(&s, PLC_BIT(DQ_MOTOR_RUN) | PLC_BIT(DQ_MOTOR2_RUN), 5.0);
    CHECK(s.delivered == 2);
}

static void test_broken_motor_does_not_turn(void)
{
    conveyor_sim_t s;
    plc_inputs_t in;
    quiet_plant(&s);
    sim_set_motor_broken(&s, 1);
    run(&s, PLC_BIT(DQ_MOTOR_RUN), 1.0);
    CHECK(s.v == 0.0);
    sim_inputs(&s, &in);
    CHECK(!(in.di & PLC_BIT(DI_MOTOR_FB)));
}

static void test_format_draws_the_belt(void)
{
    conveyor_sim_t s;
    char buf[256];
    plc_outputs_t o = out_bits(PLC_BIT(DQ_MOTOR_RUN));
    quiet_plant(&s);
    s.n = 1;
    s.tote[0] = 3.0;                              /* last 4 of 30 cells */
    sim_format(&s, &o, buf, sizeof buf);
    CHECK(strstr(buf, "|..........................####|") != NULL);
    CHECK(strstr(buf, "motor=on") != NULL);
    CHECK(strstr(buf, "on_belt=1") != NULL);
}

int main(void)
{
    test_inputs_at_rest();
    test_motor_ramps_up_and_down();
    test_totes_arrive_in_queue();
    test_release_needs_space();
    test_tote_rides_at_belt_speed();
    test_photo_eyes_see_totes();
    test_ready_downstream_takes_totes();
    test_stopped_c2_holds_totes();
    test_broken_m2_does_not_turn();
    test_crossing_tote_finishes_on_c2();
    test_busy_downstream_stops_and_accumulates();
    test_downstream_cycles();
    test_safe_outputs_stop_everything();
    test_jam_holds_lead_tote_at_outfeed_eye();
    test_broken_motor_does_not_turn();
    test_format_draws_the_belt();
    return check_summary("conveyor_sim");
}
