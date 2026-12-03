#include <string.h>

#include "conveyor_io.h"
#include "conveyor_prog.h"

#define FLASH_HALF_MS 500   /* red lamp flashes at 1 Hz */

void conv_default_params(conv_params_t *p)
{
    p->motor_fb_ms = 1000;
    /* Totes that piled up nose to tail (after a jam or a stop with the belt
     * slipping) pass an eye as one long block. The jam time must exceed the
     * longest such train: a full 3 m belt plus a tote at the infeed, at
     * 0.5 m/s, about 6.6 s. */
    p->jam_ms = 8000;
    /* The infeed eye is 0.3 m in: a pitch of 0.8 m, a 0.4 m gap between
     * 0.4 m totes. */
    p->release_mm = 500;
}

void conv_init(conv_prog_t *c, const conv_params_t *p)
{
    memset(c, 0, sizeof *c);
    c->p = *p;
    c->state = CONV_STOPPED;
    c->fault = CONV_FAULT_NONE;
    /* Treat start as held at power-up, so a button stuck on (or forced on)
     * before the program starts does not start the line. */
    c->prev_start = 1;
    c->travel_um = p->release_mm * 1000u;   /* the first tote may go at once */
}

const char *conv_state_name(conv_state_t s)
{
    switch (s) {
    case CONV_STOPPED: return "STOPPED";
    case CONV_RUNNING: return "RUNNING";
    case CONV_FAULT:   return "FAULT";
    }
    return "?";
}

const char *conv_fault_name(conv_fault_t f)
{
    switch (f) {
    case CONV_FAULT_NONE:    return "none";
    case CONV_FAULT_ESTOP:   return "emergency stop";
    case CONV_FAULT_MOTOR:   return "no motor feedback";
    case CONV_FAULT_JAM_IN:  return "jam at infeed";
    case CONV_FAULT_JAM_OUT: return "jam at outfeed";
    case CONV_FAULT_IO:      return "field I/O lost";
    case CONV_FAULT_MOTOR2:  return "no C2 motor feedback";
    }
    return "?";
}

static void clear_timers(conv_prog_t *c)
{
    c->motor_wait_ms = 0;
    c->motor2_wait_ms = 0;
    c->pe_in_ms = 0;
    c->pe_out_ms = 0;
}

static void trip(conv_prog_t *c, conv_fault_t f)
{
    c->state = CONV_FAULT;
    c->fault = f;
    clear_timers(c);
}

static int di(const plc_inputs_t *in, int bit)
{
    return (in->di & PLC_BIT(bit)) != 0;
}

/* Is the fault's cause still there? Drives the flashing red lamp. */
static int cause_present(const conv_prog_t *c, const plc_inputs_t *in)
{
    switch (c->fault) {
    case CONV_FAULT_ESTOP:   return !di(in, DI_ESTOP_NC);
    case CONV_FAULT_JAM_IN:  return di(in, DI_PE_INFEED);
    case CONV_FAULT_JAM_OUT: return di(in, DI_PE_OUTFEED);
    case CONV_FAULT_IO:      return !(in->status & PLC_STATUS_FIELD_OK);
    default:                 return 0;
    }
}

void conv_scan(conv_prog_t *c, const plc_inputs_t *in, plc_outputs_t *out, uint32_t dt_ms)
{
    int start = di(in, DI_START_PB);
    int start_edge = start && !c->prev_start;   /* cleared below if the I/O is down */
    int stop_ok = di(in, DI_STOP_PB_NC);
    int estop_ok = di(in, DI_ESTOP_NC);
    int fb = di(in, DI_MOTOR_FB);
    int fb2 = di(in, DI_MOTOR2_FB);
    int pe_in = di(in, DI_PE_INFEED);
    int pe_out = di(in, DI_PE_OUTFEED);
    int ds_ready = di(in, DI_DOWNSTREAM_READY);

    int io_ok = (in->status & PLC_STATUS_FIELD_OK) != 0;

    c->clock_ms += dt_ms;

    if (!io_ok) {
        /* The inputs are stale or were never read: no decisions on them.
         * Treat start as held, so a press seen while the I/O was down (or a
         * stuck button) does not start the line when it comes back. */
        c->prev_start = 1;
        start_edge = 0;
        if (c->state == CONV_RUNNING) {
            trip(c, CONV_FAULT_IO);
        }
    } else {
        c->prev_start = start;
        /* The e-stop wins over everything. */
        if (!estop_ok && c->state != CONV_FAULT) {
            trip(c, CONV_FAULT_ESTOP);
        }
    }

    /* Mode changes. */
    switch (c->state) {
    case CONV_STOPPED:
        if (start_edge && stop_ok && estop_ok) {
            c->state = CONV_RUNNING;
            clear_timers(c);
        }
        break;
    case CONV_RUNNING:
        if (!stop_ok) {
            c->state = CONV_STOPPED;
        }
        break;
    case CONV_FAULT:
        /* A start press acknowledges the fault; the line stays stopped. */
        if (start_edge && stop_ok && estop_ok) {
            c->state = CONV_STOPPED;
            c->fault = CONV_FAULT_NONE;
        }
        break;
    }

    /* C2 (M2) runs while the line runs. */
    int motor2 = c->state == CONV_RUNNING;
    if (motor2) {
        c->motor2_wait_ms = fb2 ? 0 : c->motor2_wait_ms + dt_ms;
        if (c->motor2_wait_ms > c->p.motor_fb_ms) {
            trip(c, CONV_FAULT_MOTOR2);
            motor2 = 0;
        }
    } else {
        c->motor2_wait_ms = 0;
    }

    /* C1 (M1): runs while the line runs and C2 is running, except when a
     * tote waits at the outfeed eye for a busy area after C2. Waiting for
     * M2's feedback is the start sequence (C2 first) and the interlock (C1
     * stops if C2 stops); M1's own feedback timer does not run meanwhile. */
    int motor = c->state == CONV_RUNNING && fb2 && !(pe_out && !ds_ready);

    /* Supervision, only while the belt is commanded to run. */
    if (motor) {
        c->motor_wait_ms = fb ? 0 : c->motor_wait_ms + dt_ms;
        if (c->motor_wait_ms > c->p.motor_fb_ms) {
            trip(c, CONV_FAULT_MOTOR);
        }
    } else {
        c->motor_wait_ms = 0;
    }
    int moving = motor && fb;
    /* Jam timers count belt-running time with the eye blocked. A pause (the
     * belt waiting for downstream) holds them; only a clear eye resets them,
     * so a stuck tote cannot hide behind repeated pauses. */
    c->pe_in_ms = !pe_in ? 0 : c->pe_in_ms + (moving ? dt_ms : 0);
    c->pe_out_ms = !pe_out ? 0 : c->pe_out_ms + (moving ? dt_ms : 0);
    if (c->state == CONV_RUNNING && c->pe_out_ms > c->p.jam_ms) {
        trip(c, CONV_FAULT_JAM_OUT);
    }
    if (c->state == CONV_RUNNING && c->pe_in_ms > c->p.jam_ms) {
        trip(c, CONV_FAULT_JAM_IN);
    }
    if (c->state != CONV_RUNNING) {
        motor = 0;
        motor2 = 0;
        moving = 0;
    }
    c->motor_cmd = motor;
    c->motor2_cmd = motor2;

    /* Gap control: count belt travel from the moment the infeed eye sees a
     * tote's front; release the next one once the belt has carried it
     * release_mm on. The count follows the measured speed, so it includes
     * the belt coasting to a stop and holds through a pause: the pitch
     * stays even. It saturates, so it never wraps. */
    uint32_t need_um = c->p.release_mm * 1000u;
    int v_mms = in->ai[AI_BELT_SPEED_MMS];
    if (!io_ok) {
        /* Stale inputs: no edge from them. Whatever passed the eye
         * meanwhile is unknown, so wait for a full gap again. */
        c->travel_um = 0;
        c->gap_wait_ms = 0;
    } else {
        if (pe_in && !c->prev_pe_in) {
            c->travel_um = 0;
            c->gap_wait_ms = 0;
        } else if (v_mms > 0 && c->travel_um < need_um) {
            uint32_t d = (uint32_t)v_mms * dt_ms;     /* mm/s x ms = um */
            c->travel_um = need_um - c->travel_um > d ? c->travel_um + d : need_um;
        }
        c->prev_pe_in = pe_in;
    }
    /* A speed reading stuck at 0 while M1 reports running would hold the
     * infeed for good: after jam_ms of belt running without the gap, fall
     * back to releasing on a clear eye (uneven gaps, but the line flows). */
    if (moving && !pe_in && c->travel_um < need_um) {
        c->gap_wait_ms += dt_ms;
        if (c->gap_wait_ms > c->p.jam_ms) {
            c->travel_um = need_um;
        }
    }

    /* Release the next tote while the belt moves, the infeed eye is clear
     * and the last tote is far enough on. */
    int release = moving && !pe_in && c->travel_um >= need_um;

    int red = 0;
    if (c->state == CONV_FAULT) {
        int flash_on = (c->clock_ms / FLASH_HALF_MS) % 2 == 0;
        red = cause_present(c, in) ? flash_on : 1;
    }

    memset(out, 0, sizeof *out);
    if (motor) {
        out->dq |= PLC_BIT(DQ_MOTOR_RUN);
    }
    if (motor2) {
        out->dq |= PLC_BIT(DQ_MOTOR2_RUN);
    }
    if (release) {
        out->dq |= PLC_BIT(DQ_INFEED_RELEASE);
    }
    if (c->state == CONV_RUNNING) {
        out->dq |= PLC_BIT(DQ_LAMP_RUN);
    }
    if (red) {
        out->dq |= PLC_BIT(DQ_LAMP_FAULT);
    }
    out->aq[AQ_STATE] = (int16_t)c->state;
    out->aq[AQ_FAULT] = (int16_t)c->fault;
}
