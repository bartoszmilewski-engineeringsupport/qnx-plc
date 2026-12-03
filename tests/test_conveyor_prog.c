/* Closed-loop tests of the conveyor PLC program against the plant simulator:
 * each 10 ms step the program scans the simulated inputs (plus any buttons
 * the test presses) and the simulator runs on the program's outputs. */
#include <string.h>

#include "check.h"
#include "conveyor_io.h"
#include "conveyor_prog.h"
#include "conveyor_sim.h"

#define STEP_MS 10

typedef struct {
    conveyor_sim_t sim;
    conv_prog_t    prog;
    plc_inputs_t   in;
    plc_outputs_t  out;
    uint32_t       press;            /* DI bits forced to 1 (buttons pressed) */
    uint32_t       open;             /* DI bits forced to 0 (NC contacts opened) */
    int            io_down;          /* field I/O not alive: status without FIELD_OK */
    int            no_speed;         /* belt speed reading AI0 stuck at 0 */
    int            release_into_blocked_eye;
    int            red_on_scans, red_off_scans;
} loop_t;

static void loop_init(loop_t *l, double ds_ready_s, double ds_busy_s)
{
    sim_params_t sp;
    conv_params_t cp;
    memset(l, 0, sizeof *l);
    sim_default_params(&sp);
    sp.ds_ready_s = ds_ready_s;
    sp.ds_busy_s = ds_busy_s;
    sim_init(&l->sim, &sp);
    conv_default_params(&cp);
    conv_init(&l->prog, &cp);
}

static void loop_run(loop_t *l, double seconds)
{
    int steps = (int)(seconds * 1000.0 / STEP_MS + 0.5);
    for (int i = 0; i < steps; i++) {
        sim_inputs(&l->sim, &l->in);
        l->in.di = (l->in.di | l->press) & ~l->open;
        l->in.status = l->io_down ? 0 : PLC_STATUS_FIELD_OK;
        if (l->no_speed) {
            l->in.ai[AI_BELT_SPEED_MMS] = 0;
        }
        conv_scan(&l->prog, &l->in, &l->out, STEP_MS);
        if ((l->out.dq & PLC_BIT(DQ_INFEED_RELEASE)) && (l->in.di & PLC_BIT(DI_PE_INFEED))) {
            l->release_into_blocked_eye++;
        }
        if (l->out.dq & PLC_BIT(DQ_LAMP_FAULT)) {
            l->red_on_scans++;
        } else {
            l->red_off_scans++;
        }
        sim_step(&l->sim, &l->out, STEP_MS / 1000.0);
    }
}

static void press_start(loop_t *l)
{
    l->press &= ~PLC_BIT(DI_START_PB);
    loop_run(l, 0.05);
    l->press |= PLC_BIT(DI_START_PB);
    loop_run(l, 0.1);
    l->press &= ~PLC_BIT(DI_START_PB);
    loop_run(l, 0.1);
}

static int out_on(const loop_t *l, int bit)
{
    return (l->out.dq & PLC_BIT(bit)) != 0;
}

static void test_stopped_after_power_up(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    loop_run(&l, 5.0);
    CHECK(l.prog.state == CONV_STOPPED);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    CHECK(!out_on(&l, DQ_INFEED_RELEASE));
    CHECK(!out_on(&l, DQ_LAMP_RUN));
    CHECK(!out_on(&l, DQ_LAMP_FAULT));
    CHECK(l.sim.queue == 3);             /* one every 1.5 s */
}

static void test_start_runs_the_line(void)
{
    loop_t l;
    loop_init(&l, 8, 0);                 /* downstream always ready */
    press_start(&l);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(out_on(&l, DQ_MOTOR_RUN));
    CHECK(out_on(&l, DQ_LAMP_RUN));
    loop_run(&l, 60.0);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(l.prog.fault == CONV_FAULT_NONE);
    CHECK(l.sim.delivered >= 30);        /* one released every 1.6 s */
    CHECK(l.release_into_blocked_eye == 0);
    CHECK(l.out.aq[AQ_STATE] == CONV_RUNNING);
}

/* Tote fronts on the belt are pitch apart, within tol. The lead tote is
 * left out when it may be held at the end stop while the belt slows. */
static int even_pitch(const loop_t *l, int from, double pitch, double tol)
{
    if (l->sim.n < from + 3) {
        return 0;
    }
    for (int i = from; i + 1 < l->sim.n; i++) {
        double d = l->sim.tote[i] - l->sim.tote[i + 1];
        if (d < pitch - tol || d > pitch + tol) {
            return 0;
        }
    }
    return 1;
}

static void test_even_pitch(void)
{
    loop_t l;
    loop_init(&l, 8, 0);                 /* downstream always ready */
    press_start(&l);
    int ok = 1;
    for (int i = 0; i < 40; i++) {       /* 40 s, checked every second */
        loop_run(&l, 1.0);
        if (i >= 10) {                   /* once the belt holds four totes */
            ok = ok && even_pitch(&l, 1, 0.805, 0.01);   /* 10 ms scan: +5 mm */
        }
    }
    CHECK(ok);
}

static void test_even_pitch_through_pauses(void)
{
    loop_t l;
    loop_init(&l, 8, 3);                 /* the area after C2 is busy 3 s in 11 */
    press_start(&l);
    int ok = 1, paused = 0;
    for (int i = 0; i < 100; i++) {      /* 50 s, checked every 0.5 s */
        loop_run(&l, 0.5);
        paused += !out_on(&l, DQ_MOTOR_RUN);
        if (i >= 20) {
            ok = ok && even_pitch(&l, 1, 0.805, 0.01);
        }
    }
    CHECK(paused > 0);                   /* the belt did pause */
    CHECK(ok);
    CHECK(l.prog.state == CONV_RUNNING);
}

static void test_stuck_speed_reading_still_releases(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    l.no_speed = 1;                      /* AI0 reads 0, M1 feedback is fine */
    press_start(&l);
    loop_run(&l, 60.0);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(l.sim.delivered >= 4);         /* one per jam_ms (8 s) at worst */
    CHECK(l.release_into_blocked_eye == 0);
}

static void test_stop_button(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    press_start(&l);
    loop_run(&l, 5.0);
    l.open |= PLC_BIT(DI_STOP_PB_NC);
    loop_run(&l, 0.1);
    CHECK(l.prog.state == CONV_STOPPED);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    CHECK(!out_on(&l, DQ_INFEED_RELEASE));
    /* start held down while stop is pressed and released: no restart */
    l.press |= PLC_BIT(DI_START_PB);
    loop_run(&l, 0.2);
    l.open &= ~PLC_BIT(DI_STOP_PB_NC);
    loop_run(&l, 0.5);
    CHECK(l.prog.state == CONV_STOPPED);
    l.press = 0;
    loop_run(&l, 0.1);
    CHECK(l.prog.state == CONV_STOPPED);
}

static void test_estop_faults_and_needs_reset(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    press_start(&l);
    loop_run(&l, 3.0);
    l.open |= PLC_BIT(DI_ESTOP_NC);
    loop_run(&l, 0.01);                  /* one scan */
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_ESTOP);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    CHECK(l.out.aq[AQ_FAULT] == CONV_FAULT_ESTOP);

    l.red_on_scans = l.red_off_scans = 0;
    loop_run(&l, 2.0);                   /* still pressed: red flashes */
    CHECK(l.red_on_scans > 50 && l.red_off_scans > 50);

    press_start(&l);                     /* no reset while the e-stop is open */
    CHECK(l.prog.state == CONV_FAULT);

    l.open &= ~PLC_BIT(DI_ESTOP_NC);
    l.red_on_scans = l.red_off_scans = 0;
    loop_run(&l, 2.0);                   /* released: red steady */
    CHECK(l.red_off_scans == 0);

    press_start(&l);                     /* first press resets */
    CHECK(l.prog.state == CONV_STOPPED);
    CHECK(!out_on(&l, DQ_LAMP_FAULT));
    press_start(&l);                     /* second press starts */
    CHECK(l.prog.state == CONV_RUNNING);
}

static void test_busy_downstream_pauses_belt_without_jam(void)
{
    loop_t l;
    loop_init(&l, 0, 1);                 /* downstream never ready */
    press_start(&l);
    loop_run(&l, 30.0);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(l.prog.fault == CONV_FAULT_NONE);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));    /* paused */
    CHECK(sim_pe_blocked(&l.sim, l.sim.p.pe_outfeed));
    CHECK(l.sim.delivered == 0);

    l.sim.p.ds_busy_s = 0;               /* downstream ready again */
    loop_run(&l, 10.0);
    CHECK(l.sim.delivered >= 3);
    CHECK(l.prog.fault == CONV_FAULT_NONE);
}

static void test_jam_at_outfeed(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    press_start(&l);
    loop_run(&l, 10.0);
    sim_set_jam(&l.sim, 1);
    loop_run(&l, 12.0);
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_JAM_OUT);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    CHECK(l.sim.v == 0.0);

    sim_set_jam(&l.sim, 0);              /* operator clears the jam */
    press_start(&l);
    CHECK(l.prog.state == CONV_STOPPED);
    press_start(&l);
    uint64_t before = l.sim.delivered;
    /* the totes that piled up behind the jam now pass the eye nose to tail:
     * a long block, but not a jam */
    loop_run(&l, 30.0);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(l.prog.fault == CONV_FAULT_NONE);
    CHECK(l.sim.delivered > before + 5);
}

static void test_jam_not_cleared_trips_again(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    press_start(&l);
    loop_run(&l, 10.0);
    sim_set_jam(&l.sim, 1);
    loop_run(&l, 12.0);
    press_start(&l);
    press_start(&l);                     /* restart without clearing */
    loop_run(&l, 10.0);
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_JAM_OUT);
}

static void test_motor_without_feedback_faults(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    sim_set_motor_broken(&l.sim, 1);
    press_start(&l);
    CHECK(l.prog.state == CONV_RUNNING);
    loop_run(&l, 1.5);
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_MOTOR);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
}

static void test_start_held_at_power_up_does_not_start(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    l.press |= PLC_BIT(DI_START_PB);     /* stuck or forced on before the PLC starts */
    loop_run(&l, 2.0);
    CHECK(l.prog.state == CONV_STOPPED);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
}

static void test_waits_for_field_io_at_power_up(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    l.io_down = 1;
    l.open |= PLC_BIT(DI_ESTOP_NC);      /* inputs read as 0 while I/O is down */
    loop_run(&l, 1.0);
    press_start(&l);
    CHECK(l.prog.state == CONV_STOPPED); /* no e-stop fault from stale inputs */
    CHECK(l.prog.fault == CONV_FAULT_NONE);
    CHECK(!out_on(&l, DQ_LAMP_FAULT));
    CHECK(!out_on(&l, DQ_MOTOR_RUN));

    l.io_down = 0;
    l.open = 0;
    press_start(&l);
    CHECK(l.prog.state == CONV_RUNNING);
}

static void test_io_lost_while_running(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    press_start(&l);
    loop_run(&l, 5.0);
    l.io_down = 1;
    loop_run(&l, 0.01);
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_IO);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    press_start(&l);                     /* no reset while the I/O is down */
    CHECK(l.prog.state == CONV_FAULT);

    l.io_down = 0;
    loop_run(&l, 0.5);
    press_start(&l);
    CHECK(l.prog.state == CONV_STOPPED);
    press_start(&l);
    CHECK(l.prog.state == CONV_RUNNING);
}

static void test_start_held_through_io_loss_does_not_start(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    loop_run(&l, 0.5);
    l.io_down = 1;
    l.press |= PLC_BIT(DI_START_PB);
    loop_run(&l, 0.5);
    l.io_down = 0;                       /* comes back with start already on */
    loop_run(&l, 1.0);
    CHECK(l.prog.state == CONV_STOPPED);
}

/* Direct scans, no simulator: a tote stuck on the outfeed eye while the
 * downstream conveyor cycles ready/busy. The belt pauses in every busy
 * window; the jam timer must hold, not restart. */
static void test_jam_timer_holds_through_pauses(void)
{
    conv_prog_t c;
    conv_params_t p;
    plc_inputs_t in;
    plc_outputs_t out;
    conv_default_params(&p);
    conv_init(&c, &p);
    memset(&in, 0, sizeof in);
    in.status = PLC_STATUS_FIELD_OK;
    in.di = PLC_BIT(DI_STOP_PB_NC) | PLC_BIT(DI_ESTOP_NC) | PLC_BIT(DI_DOWNSTREAM_READY);
    conv_scan(&c, &in, &out, STEP_MS);
    in.di |= PLC_BIT(DI_START_PB);
    conv_scan(&c, &in, &out, STEP_MS);
    in.di &= ~PLC_BIT(DI_START_PB);
    CHECK(c.state == CONV_RUNNING);

    in.di |= PLC_BIT(DI_PE_OUTFEED) | PLC_BIT(DI_MOTOR_FB)    /* stuck tote, belt turning */
           | PLC_BIT(DI_MOTOR2_FB);
    uint32_t t_ms = 0, running_ms = 0;
    while (c.state == CONV_RUNNING && t_ms < 30000) {
        int ready = (t_ms % 3000) < 2000;                      /* 2 s ready, 1 s busy */
        in.di = ready ? (in.di | PLC_BIT(DI_DOWNSTREAM_READY))
                      : (in.di & ~PLC_BIT(DI_DOWNSTREAM_READY));
        conv_scan(&c, &in, &out, STEP_MS);
        if (out.dq & PLC_BIT(DQ_MOTOR_RUN)) {
            running_ms += STEP_MS;
        }
        t_ms += STEP_MS;
    }
    CHECK(c.state == CONV_FAULT);
    CHECK(c.fault == CONV_FAULT_JAM_OUT);
    CHECK(running_ms >= p.jam_ms && running_ms <= p.jam_ms + 2 * STEP_MS);
    CHECK(t_ms > running_ms);                                  /* there were pauses */
}

/* Direct scans: C2 (M2) starts first; C1 (M1) waits for M2's feedback, and
 * M1's own feedback timer does not run while it waits. */
static void test_c2_starts_before_c1(void)
{
    conv_prog_t c;
    conv_params_t p;
    plc_inputs_t in;
    plc_outputs_t out;
    conv_default_params(&p);
    conv_init(&c, &p);
    memset(&in, 0, sizeof in);
    in.status = PLC_STATUS_FIELD_OK;
    in.di = PLC_BIT(DI_STOP_PB_NC) | PLC_BIT(DI_ESTOP_NC) | PLC_BIT(DI_DOWNSTREAM_READY);
    conv_scan(&c, &in, &out, STEP_MS);
    in.di |= PLC_BIT(DI_START_PB);
    conv_scan(&c, &in, &out, STEP_MS);
    in.di &= ~PLC_BIT(DI_START_PB);
    CHECK(c.state == CONV_RUNNING);
    CHECK(out.dq & PLC_BIT(DQ_MOTOR2_RUN));
    CHECK(!(out.dq & PLC_BIT(DQ_MOTOR_RUN)));       /* no M2 feedback yet */
    CHECK(!(out.dq & PLC_BIT(DQ_INFEED_RELEASE)));

    for (int i = 0; i < 50; i++) {                   /* 0.5 s: M2 still starting */
        conv_scan(&c, &in, &out, STEP_MS);
    }
    CHECK(c.state == CONV_RUNNING);
    CHECK(c.motor_wait_ms == 0);
    CHECK(!(out.dq & PLC_BIT(DQ_MOTOR_RUN)));

    in.di |= PLC_BIT(DI_MOTOR2_FB);                  /* C2 runs: C1 may start */
    conv_scan(&c, &in, &out, STEP_MS);
    CHECK(out.dq & PLC_BIT(DQ_MOTOR_RUN));
    CHECK(out.dq & PLC_BIT(DQ_MOTOR2_RUN));
}

static void test_m2_without_feedback_faults(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    sim_set_motor2_broken(&l.sim, 1);
    press_start(&l);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));                /* C1 never starts */
    loop_run(&l, 1.5);
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_MOTOR2);
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    CHECK(!out_on(&l, DQ_MOTOR2_RUN));
    CHECK(l.sim.v == 0.0);
}

/* M2 fails while the line runs: C1 stops at once (no tote is pushed onto a
 * belt that does not move), then the line trips on M2, not on M1. */
static void test_m2_lost_stops_c1(void)
{
    loop_t l;
    loop_init(&l, 8, 0);
    press_start(&l);
    loop_run(&l, 20.0);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(l.sim.delivered > 0);
    sim_set_motor2_broken(&l.sim, 1);
    loop_run(&l, 0.3);                               /* M2 coasting down */
    CHECK(!out_on(&l, DQ_MOTOR_RUN));
    uint64_t delivered = l.sim.delivered;
    loop_run(&l, 1.5);
    CHECK(l.prog.state == CONV_FAULT);
    CHECK(l.prog.fault == CONV_FAULT_MOTOR2);
    CHECK(l.sim.delivered <= delivered + 1);         /* at most one already crossing */
    CHECK(l.sim.v == 0.0 && l.sim.v2 == 0.0);

    sim_set_motor2_broken(&l.sim, 0);                /* repaired: reset, start */
    press_start(&l);
    CHECK(l.prog.state == CONV_STOPPED);
    press_start(&l);
    loop_run(&l, 10.0);
    CHECK(l.prog.state == CONV_RUNNING);
    CHECK(l.sim.delivered > delivered + 2);
}

static void test_names(void)
{
    CHECK(strcmp(conv_state_name(CONV_RUNNING), "RUNNING") == 0);
    CHECK(strcmp(conv_fault_name(CONV_FAULT_JAM_OUT), "jam at outfeed") == 0);
    CHECK(strcmp(conv_fault_name(CONV_FAULT_MOTOR2), "no C2 motor feedback") == 0);
    CHECK(strcmp(conv_fault_name((conv_fault_t)99), "?") == 0);
}

int main(void)
{
    test_stopped_after_power_up();
    test_start_runs_the_line();
    test_even_pitch();
    test_even_pitch_through_pauses();
    test_stuck_speed_reading_still_releases();
    test_stop_button();
    test_estop_faults_and_needs_reset();
    test_busy_downstream_pauses_belt_without_jam();
    test_jam_at_outfeed();
    test_jam_not_cleared_trips_again();
    test_motor_without_feedback_faults();
    test_start_held_at_power_up_does_not_start();
    test_waits_for_field_io_at_power_up();
    test_io_lost_while_running();
    test_start_held_through_io_loss_does_not_start();
    test_jam_timer_holds_through_pauses();
    test_c2_starts_before_c1();
    test_m2_without_feedback_faults();
    test_m2_lost_stops_c1();
    test_names();
    return check_summary("conveyor_prog");
}
