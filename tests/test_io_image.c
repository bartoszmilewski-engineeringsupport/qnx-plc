/* Host unit tests for the I/O image rules of plc-iomgr. */
#include <errno.h>
#include <string.h>

#include "check.h"
#include "io_image.h"

#define MS 1000000ULL
#define TIMEOUT (100 * MS)
#define CTRL 0x1111
#define OTHER 0x2222

static plc_outputs_t outputs(uint32_t dq)
{
    plc_outputs_t o;
    memset(&o, 0, sizeof o);
    o.dq = dq;
    o.aq[0] = 1234;
    return o;
}

static plc_inputs_t inputs(uint32_t di)
{
    plc_inputs_t i;
    memset(&i, 0, sizeof i);
    i.di = di;
    i.ai[3] = -50;
    return i;
}

static void test_starts_safe_without_controller(void)
{
    io_image_t img;
    plc_inputs_t in = inputs(0xFF);
    plc_outputs_t out = outputs(0xFFFFFFFF);
    io_image_init(&img, TIMEOUT);
    CHECK(img.safe == IO_SAFE_NO_CONTROLLER);
    CHECK(img.controller == 0);
    io_image_field_exchange(&img, &in, &out, 0);
    CHECK(out.dq == 0);
    CHECK(out.aq[0] == 0);
    CHECK(img.field_exchanges == 1);
}

static void test_claim_is_exclusive(void)
{
    io_image_t img;
    io_image_init(&img, TIMEOUT);
    CHECK(io_image_claim(&img, CTRL, 100, 0) == 0);
    CHECK(img.safe == IO_SAFE_NONE);
    CHECK(img.controller_pid == 100);
    CHECK(io_image_claim(&img, OTHER, 200, 0) == EBUSY);
    CHECK(io_image_claim(&img, CTRL, 100, 0) == 0);  /* re-claim is harmless */
    CHECK(img.controller == CTRL);
}

static void test_only_controller_may_exchange(void)
{
    io_image_t img;
    plc_outputs_t out = outputs(1);
    plc_inputs_t in;
    io_image_init(&img, TIMEOUT);
    CHECK(io_image_ctrl_exchange(&img, CTRL, &out, &in, 0) == EPERM);
    io_image_claim(&img, CTRL, 100, 0);
    CHECK(io_image_ctrl_exchange(&img, OTHER, &out, &in, 0) == EPERM);
    CHECK(img.ctrl_out.dq == 0);
}

static void test_exchange_moves_data_both_ways(void)
{
    io_image_t img;
    plc_inputs_t field = inputs(0x5), got;
    plc_outputs_t out = outputs(0xA0), to_field;
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);

    io_image_field_exchange(&img, &field, &to_field, 1 * MS);
    CHECK(io_image_ctrl_exchange(&img, CTRL, &out, &got, 2 * MS) == 0);
    CHECK(got.di == 0x5);
    CHECK(got.ai[3] == -50);

    io_image_field_exchange(&img, &field, &to_field, 3 * MS);
    CHECK(to_field.dq == 0xA0);
    CHECK(to_field.aq[0] == 1234);
    CHECK(img.ctrl_exchanges == 1);
    CHECK(img.field_exchanges == 2);
}

static void test_forces_override_field_inputs(void)
{
    io_image_t img;
    plc_inputs_t field = inputs(0x0F), got;
    io_image_init(&img, TIMEOUT);
    io_image_field_exchange(&img, &field, &(plc_outputs_t){0}, 0);

    CHECK(io_image_command(&img, "force di 0 off", 0, 0) == 0);
    CHECK(io_image_command(&img, "force di 31 on\n", 0, 0) == 0);
    io_image_inputs(&img, &got, 0);
    CHECK(got.di == 0x8000000E);

    CHECK(io_image_command(&img, "release di 0", 0, 0) == 0);
    io_image_inputs(&img, &got, 0);
    CHECK(got.di == 0x8000000F);

    CHECK(io_image_command(&img, "release all", 0, 0) == 0);
    io_image_inputs(&img, &got, 0);
    CHECK(got.di == 0x0F);
    CHECK(img.force_mask == 0);
}

static void test_bad_commands_are_rejected(void)
{
    io_image_t img;
    io_image_init(&img, TIMEOUT);
    CHECK(io_image_command(&img, "force di 32 on", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di -1 on", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 3 maybe", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force dq 3 on", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 3 on extra", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 3x on", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "explode", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "", 0, 0) == 0);
    CHECK(io_image_command(&img, "   # comment", 0, 0) == 0);
    CHECK(io_image_command(&img, "force di 3 1", 0, 0) == 0);
    CHECK(img.force_mask == 0x8 && img.force_val == 0x8);
}

static void test_controller_close_goes_safe(void)
{
    io_image_t img;
    plc_inputs_t in = inputs(0), got;
    plc_outputs_t out = outputs(0xFF), to_field;
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);
    io_image_ctrl_exchange(&img, CTRL, &out, &got, 1 * MS);

    io_image_release(&img, OTHER);  /* some other fd closing: no effect */
    CHECK(img.safe == IO_SAFE_NONE);

    io_image_release(&img, CTRL);
    CHECK(img.safe == IO_SAFE_CLOSED);
    CHECK(img.controller == 0);
    CHECK(img.safe_trips == 1);
    io_image_field_exchange(&img, &in, &to_field, 2 * MS);
    CHECK(to_field.dq == 0);
    CHECK(to_field.aq[0] == 0);
}

static void test_silent_controller_trips_watchdog(void)
{
    io_image_t img;
    plc_inputs_t got;
    plc_outputs_t out = outputs(0xFF);
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);
    io_image_ctrl_exchange(&img, CTRL, &out, &got, 10 * MS);

    CHECK(io_image_check(&img, 10 * MS + TIMEOUT) == 0);  /* exactly at the limit */
    CHECK(img.safe == IO_SAFE_NONE);
    CHECK(io_image_check(&img, 11 * MS + TIMEOUT) == 1);
    CHECK(img.safe == IO_SAFE_TIMEOUT);
    CHECK(img.controller == 0);
    CHECK(io_image_check(&img, 500 * MS) == 0);           /* trips only once */
    CHECK(img.safe_trips == 1);

    /* the stalled controller wakes up: it has lost control */
    CHECK(io_image_ctrl_exchange(&img, CTRL, &out, &got, 501 * MS) == EPERM);
}

static void test_silent_controller_cannot_reclaim_stale(void)
{
    io_image_t img;
    plc_inputs_t got;
    plc_outputs_t out = outputs(0xFF);
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);
    io_image_ctrl_exchange(&img, CTRL, &out, &got, 0);
    /* silent for 200 ms, then claims again before any watchdog tick */
    CHECK(io_image_claim(&img, CTRL, 100, 200 * MS) == 0);
    CHECK(img.safe_trips == 1);      /* the silence was still a trip */
    CHECK(img.ctrl_out.dq == 0);     /* and the stale outputs are gone */
}

static void test_field_exchange_runs_the_watchdog(void)
{
    io_image_t img;
    plc_inputs_t in = inputs(0), got;
    plc_outputs_t out = outputs(0xFF), to_field;
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);
    io_image_ctrl_exchange(&img, CTRL, &out, &got, 0);
    io_image_field_exchange(&img, &in, &to_field, 200 * MS);
    CHECK(img.safe == IO_SAFE_TIMEOUT);
    CHECK(to_field.dq == 0);
}

static void test_regular_exchanges_keep_running(void)
{
    io_image_t img;
    plc_inputs_t got;
    plc_outputs_t out = outputs(1);
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);
    for (uint64_t t = 0; t < 2000 * MS; t += 10 * MS) {
        CHECK(io_image_ctrl_exchange(&img, CTRL, &out, &got, t) == 0);
        io_image_check(&img, t + 5 * MS);
    }
    CHECK(img.safe == IO_SAFE_NONE);
    CHECK(img.safe_trips == 0);
}

static void test_new_controller_after_trip(void)
{
    io_image_t img;
    plc_inputs_t got;
    plc_outputs_t out = outputs(0x3);
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);
    io_image_check(&img, 1000 * MS);
    CHECK(io_image_claim(&img, OTHER, 200, 1001 * MS) == 0);
    CHECK(img.safe == IO_SAFE_NONE);
    CHECK(img.ctrl_out.dq == 0);   /* a new controller starts from zero outputs */
    CHECK(io_image_ctrl_exchange(&img, OTHER, &out, &got, 1002 * MS) == 0);
}

static void test_format_shows_state(void)
{
    io_image_t img;
    char buf[1024];
    io_image_init(&img, TIMEOUT);
    io_image_format(&img, buf, sizeof buf, 0);
    CHECK(strstr(buf, "state: SAFE (no controller)") != NULL);

    io_image_claim(&img, CTRL, 4242, 0);
    io_image_command(&img, "force di 0 on", 0, 0);
    io_image_format(&img, buf, sizeof buf, 0);
    CHECK(strstr(buf, "state: RUN") != NULL);
    CHECK(strstr(buf, "pid 4242") != NULL);
    CHECK(strstr(buf, "........ ........ ........ .......1") != NULL);
    CHECK(strstr(buf, "00000000 00000000 00000000 00000001") != NULL);
}

static void test_field_ok_follows_field_exchanges(void)
{
    io_image_t img;
    plc_inputs_t field = inputs(0x1), got;
    plc_outputs_t to_field;
    char buf[1024];
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 100, 0);

    io_image_inputs(&img, &got, 0);
    CHECK(!(got.status & PLC_STATUS_FIELD_OK));       /* field never connected */
    io_image_format(&img, buf, sizeof buf, 0);
    CHECK(strstr(buf, "field: NOT CONNECTED") != NULL);

    field.status = 0xFFFFFFFF;                        /* the field cannot fake it */
    io_image_field_exchange(&img, &field, &to_field, 10 * MS);
    CHECK(io_image_ctrl_exchange(&img, CTRL, &(plc_outputs_t){0}, &got, 20 * MS) == 0);
    CHECK(got.status == PLC_STATUS_FIELD_OK);
    io_image_format(&img, buf, sizeof buf, 20 * MS);
    CHECK(strstr(buf, "field: OK") != NULL);

    /* field silent past the timeout while the controller keeps exchanging */
    CHECK(io_image_ctrl_exchange(&img, CTRL, &(plc_outputs_t){0}, &got, 100 * MS) == 0);
    CHECK(io_image_ctrl_exchange(&img, CTRL, &(plc_outputs_t){0}, &got, 190 * MS) == 0);
    CHECK(!(got.status & PLC_STATUS_FIELD_OK));
    CHECK(got.di == 0x1);                             /* last values kept, flagged stale */
}

static void test_format_truncates_safely(void)
{
    io_image_t img;
    char buf[16];
    io_image_init(&img, TIMEOUT);
    memset(buf, 'x', sizeof buf);
    io_image_format(&img, buf, sizeof buf, 0);
    CHECK(buf[sizeof buf - 1] == '\0');
}

static void test_status_names_the_silent_controller(void)
{
    io_image_t img;
    plc_io_status_t st;
    plc_inputs_t in = inputs(0);
    plc_outputs_t out = outputs(0);
    io_image_init(&img, TIMEOUT);

    io_image_claim(&img, CTRL, 42, 0);
    io_image_field_exchange(&img, &in, &out, 10 * MS);
    io_image_status(&img, &st, 10 * MS);
    CHECK(st.safe == IO_SAFE_NONE);
    CHECK(st.controller_pid == 42);
    CHECK(st.silent_pid == 0);
    CHECK(st.field_ok == 1);

    /* Silent past the timeout: tripped, and its pid is kept for a supervisor. */
    io_image_check(&img, 200 * MS);
    io_image_status(&img, &st, 200 * MS);
    CHECK(st.safe == IO_SAFE_TIMEOUT);
    CHECK(st.controller_pid == 0);
    CHECK(st.silent_pid == 42);
    CHECK(st.field_ok == 0);
    CHECK(st.safe_trips == 1);

    /* A new claim clears it. */
    io_image_claim(&img, OTHER, 43, 210 * MS);
    io_image_status(&img, &st, 210 * MS);
    CHECK(st.controller_pid == 43);
    CHECK(st.silent_pid == 0);

    /* A controller that closes is gone, not silent. */
    io_image_release(&img, OTHER);
    io_image_status(&img, &st, 220 * MS);
    CHECK(st.safe == IO_SAFE_CLOSED);
    CHECK(st.silent_pid == 0);
}

static void test_snapshot_shows_what_both_sides_see(void)
{
    io_image_t img;
    plc_io_snapshot_t snap;
    plc_inputs_t in = inputs(0x5);
    plc_outputs_t out = outputs(0);
    plc_outputs_t ctrl = outputs(0x9);
    plc_inputs_t ctrl_in;
    io_image_init(&img, TIMEOUT);
    io_image_claim(&img, CTRL, 42, 0);
    io_image_field_exchange(&img, &in, &out, 1 * MS);
    CHECK(io_image_command(&img, "force di 3 on", 0, 0) == 0);
    io_image_ctrl_exchange(&img, CTRL, &ctrl, &ctrl_in, 2 * MS);

    io_image_snapshot(&img, &snap, 3 * MS);
    CHECK(snap.st.controller_pid == 42);
    CHECK(snap.in.di == 0xD);                 /* field 0x5 plus forced bit 3 */
    CHECK(snap.in.status == PLC_STATUS_FIELD_OK);
    CHECK(snap.out.dq == 0x9);
    CHECK(snap.ctrl_out.dq == 0x9);
    CHECK(snap.force_mask == 0x8 && snap.force_val == 0x8);

    /* Safe: the field sees 0. */
    io_image_release(&img, CTRL);
    io_image_snapshot(&img, &snap, 4 * MS);
    CHECK(snap.st.safe == IO_SAFE_CLOSED);
    CHECK(snap.out.dq == 0);
}

static void test_timed_force_ends_by_itself(void)
{
    io_image_t img;
    plc_inputs_t in;
    io_image_init(&img, TIMEOUT);
    CHECK(io_image_command(&img, "force di 0 on for 500", 1000 * MS, 0) == 0);
    io_image_inputs(&img, &in, 1000 * MS);
    CHECK(in.di & 1u);
    io_image_check(&img, 1499 * MS);
    io_image_inputs(&img, &in, 1499 * MS);
    CHECK(in.di & 1u);
    io_image_check(&img, 1500 * MS);
    io_image_inputs(&img, &in, 1500 * MS);
    CHECK((in.di & 1u) == 0);
    CHECK(img.force_mask == 0);

    /* A plain force stays; a later plain force cancels the timer. */
    CHECK(io_image_command(&img, "force di 1 off for 100", 0, 0) == 0);
    CHECK(io_image_command(&img, "force di 1 off", 0, 0) == 0);
    io_image_check(&img, 1000 * MS);
    CHECK(img.force_mask == 0x2);

    /* A press cannot override or end a plain (maintenance) force: plc-modbus
     * may press buttons but not release forces (plc_access.h). */
    CHECK(io_image_command(&img, "force di 0 off", 1000 * MS, 0) == 0);
    CHECK(io_image_command(&img, "force di 0 on for 100", 1000 * MS, 0) == EBUSY);
    io_image_check(&img, 2000 * MS);
    CHECK(img.force_mask == 0x3);
    CHECK((img.force_val & 0x3) == 0);
    CHECK(img.force_until[0] == 0);

    CHECK(io_image_command(&img, "force di 0 on for 0", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 0 on for 60001", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 0 on for 5x", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 0 on in 5", 0, 0) == EINVAL);
    CHECK(io_image_command(&img, "force di 0 on for", 0, 0) == EINVAL);
}

static void test_safety_inputs_cannot_be_forced_on(void)
{
    /* DI1 (STOP, normally closed) and DI2 (e-stop chain, normally closed)
     * stop the line when 0. Forced to 1 they could never stop it, so only
     * the safe value, 0, may be forced; that is also a pressed button. */
    io_image_t img;
    io_image_init(&img, TIMEOUT);
    CHECK(io_image_command(&img, "force di 1 on", 0, 0) == EPERM);
    CHECK(io_image_command(&img, "force di 1 1", 0, 0) == EPERM);
    CHECK(io_image_command(&img, "force di 2 on", 0, 0) == EPERM);
    CHECK(io_image_command(&img, "force di 2 on for 500", 0, 0) == EPERM);
    CHECK(io_image_command(&img, "force di 1 on for 500", 0, IO_CMD_OPERATE_ONLY) == EPERM);
    CHECK(img.force_mask == 0);

    /* Off (pressed) is allowed, latched or timed, and so is releasing. */
    CHECK(io_image_command(&img, "force di 2 off", 0, 0) == 0);
    CHECK(io_image_command(&img, "force di 1 off for 500", 0, 0) == 0);
    CHECK(img.force_mask == 0x6 && img.force_val == 0);
    /* A forced-off e-stop cannot be turned into a forced-on one. */
    CHECK(io_image_command(&img, "force di 2 on", 0, 0) == EPERM);
    CHECK(img.force_mask == 0x6 && img.force_val == 0);
    CHECK(io_image_command(&img, "release di 2", 0, 0) == 0);
    CHECK(io_image_command(&img, "release all", 0, 0) == 0);
    CHECK(img.force_mask == 0);

    /* Other inputs may still be forced either way. */
    CHECK(io_image_command(&img, "force di 0 on", 0, 0) == 0);
    CHECK(io_image_command(&img, "force di 3 on", 0, 0) == 0);
}

static void test_estop_force_survives_trip_and_reclaim(void)
{
    /* A simulated e-stop is not dropped when the controller is lost or a
     * new one claims: the line must not see it released by itself. */
    io_image_t img;
    plc_inputs_t field = inputs(0x6), got;   /* STOP and e-stop chain closed */
    io_image_init(&img, TIMEOUT);
    io_image_field_exchange(&img, &field, &(plc_outputs_t){0}, 0);
    io_image_claim(&img, CTRL, 100, 0);
    CHECK(io_image_command(&img, "force di 2 off", 0, 0) == 0);
    io_image_check(&img, 500 * MS);                      /* watchdog trip */
    CHECK(img.safe == IO_SAFE_TIMEOUT);
    CHECK(io_image_claim(&img, OTHER, 200, 501 * MS) == 0);
    CHECK(io_image_ctrl_exchange(&img, OTHER, &(plc_outputs_t){0}, &got, 502 * MS) == 0);
    CHECK((got.di & 0x4) == 0);                          /* still pressed */
    CHECK(got.di & 0x2);
}

static void test_press_does_not_overwrite_a_maintenance_force(void)
{
    io_image_t img;
    io_image_init(&img, TIMEOUT);

    /* Maintenance holds START released for 30 s (a timed force with FORCE). */
    CHECK(io_image_command(&img, "force di 0 off for 30000", 0, 0) == 0);
    /* An operator's START press (OPERATE only) must not replace it: when the
     * press ran out it would end the maintenance force too. */
    CHECK(io_image_command(&img, "force di 0 on for 500", 1000 * MS, IO_CMD_OPERATE_ONLY) == EBUSY);
    CHECK(img.force_mask == 0x1 && img.force_val == 0);
    CHECK(img.force_until[0] == 30000 * MS);
    io_image_check(&img, 2000 * MS);
    CHECK(img.force_mask == 0x1);

    /* The same with a plain force: EBUSY, unchanged. */
    CHECK(io_image_command(&img, "force di 0 on", 2000 * MS, 0) == 0);
    CHECK(io_image_command(&img, "force di 0 on for 500", 2000 * MS, IO_CMD_OPERATE_ONLY) == EBUSY);
    CHECK(img.force_until[0] == 0);
    CHECK(io_image_command(&img, "release all", 2000 * MS, 0) == 0);

    /* A press in the same direction may extend a timed force, never shorten it. */
    CHECK(io_image_command(&img, "force di 0 on for 30000", 0, 0) == 0);
    CHECK(io_image_command(&img, "force di 0 on for 500", 1000 * MS, IO_CMD_OPERATE_ONLY) == 0);
    CHECK(img.force_until[0] == 30000 * MS);
    CHECK(io_image_command(&img, "force di 0 on for 1000", 29500 * MS, IO_CMD_OPERATE_ONLY) == 0);
    CHECK(img.force_until[0] == 30500 * MS);
    CHECK(img.force_mask == 0x1 && img.force_val == 0x1);
}

static void test_presses_repeat_and_maintenance_overrides(void)
{
    io_image_t img;
    io_image_init(&img, TIMEOUT);

    /* Pressing START twice keeps it pressed until the later end. */
    CHECK(io_image_command(&img, "force di 0 on for 500", 0, IO_CMD_OPERATE_ONLY) == 0);
    CHECK(io_image_command(&img, "force di 0 on for 500", 300 * MS, IO_CMD_OPERATE_ONLY) == 0);
    CHECK(img.force_until[0] == 800 * MS);
    io_image_check(&img, 799 * MS);
    CHECK(img.force_mask == 0x1);
    io_image_check(&img, 800 * MS);
    CHECK(img.force_mask == 0);

    /* A press of another button on a free bit works. */
    CHECK(io_image_command(&img, "force di 1 off for 500", 0, IO_CMD_OPERATE_ONLY) == 0);
    CHECK(img.force_mask == 0x2 && img.force_val == 0);

    /* A writer with FORCE may still replace a timed force. */
    CHECK(io_image_command(&img, "force di 0 on for 500", 0, IO_CMD_OPERATE_ONLY) == 0);
    CHECK(io_image_command(&img, "force di 0 off for 5000", 0, 0) == 0);
    CHECK(img.force_until[0] == 5000 * MS && (img.force_val & 0x1) == 0);

    /* Operate-only gets presses and nothing else, whatever the caller checked. */
    io_image_init(&img, TIMEOUT);
    CHECK(io_image_command(&img, "force di 0 on", 0, IO_CMD_OPERATE_ONLY) == EPERM);
    CHECK(io_image_command(&img, "release di 0", 0, IO_CMD_OPERATE_ONLY) == EPERM);
    CHECK(io_image_command(&img, "release all", 0, IO_CMD_OPERATE_ONLY) == EPERM);
    CHECK(img.force_mask == 0);
}

static void test_scan_must_fit_the_watchdog(void)
{
    /* The defaults: 10 ms at 50 under a 100 ms watchdog at 60. */
    CHECK(io_watchdog_fits(10000, 50, 100, 60) == NULL);
    CHECK(io_watchdog_fits(20000, 59, 100, 60) == NULL);     /* exactly 5 periods */
    CHECK(io_watchdog_fits(20001, 50, 100, 60) != NULL);     /* fewer than 5 periods */
    CHECK(io_watchdog_fits(100000, 50, 100, 60) != NULL);
    CHECK(io_watchdog_fits(10000, 60, 100, 60) != NULL);     /* the watchdog must preempt */
    CHECK(io_watchdog_fits(10000, 61, 100, 60) != NULL);
    CHECK(io_watchdog_fits(1000000, 50, 60000, 60) == NULL);
}

int main(void)
{
    test_starts_safe_without_controller();
    test_claim_is_exclusive();
    test_only_controller_may_exchange();
    test_exchange_moves_data_both_ways();
    test_forces_override_field_inputs();
    test_bad_commands_are_rejected();
    test_controller_close_goes_safe();
    test_silent_controller_trips_watchdog();
    test_silent_controller_cannot_reclaim_stale();
    test_field_exchange_runs_the_watchdog();
    test_regular_exchanges_keep_running();
    test_new_controller_after_trip();
    test_format_shows_state();
    test_field_ok_follows_field_exchanges();
    test_format_truncates_safely();
    test_status_names_the_silent_controller();
    test_snapshot_shows_what_both_sides_see();
    test_timed_force_ends_by_itself();
    test_safety_inputs_cannot_be_forced_on();
    test_estop_force_survives_trip_and_reclaim();
    test_press_does_not_overwrite_a_maintenance_force();
    test_presses_repeat_and_maintenance_overrides();
    test_scan_must_fit_the_watchdog();
    return check_summary("io_image");
}
