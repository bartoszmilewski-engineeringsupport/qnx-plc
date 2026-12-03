/* The conveyor PLC program: what plc-scan runs every scan.
 *
 *   Start (rising edge) runs the line; stop or e-stop stops it.
 *   Two motors: M1 drives the belt C1, M2 the takeaway conveyor C2. C2 runs
 *   whenever the line runs, and C1 only while C2 reports running: C2 starts
 *   first, and if C2 stops, C1 stops with it, so no tote is pushed onto a
 *   belt that is not moving.
 *   C1 pauses while a tote waits at the outfeed eye and the area after C2
 *   is busy, and runs on when it is ready.
 *   Totes are released from the infeed while the belt runs and the infeed
 *   eye is clear, at an even pitch: the next one goes once the belt
 *   (measured speed, AI0) has carried the last one release_mm past the
 *   infeed eye. A pause holds the count, so the gaps stay even.
 *   Faults stop the line and latch: e-stop, no feedback from M1 or M2, a jam
 *   (a photo-eye blocked too long while the belt runs). A start press
 *   acknowledges a fault (for the e-stop, only once it is released) and
 *   leaves the line stopped; the next press starts. A jam that was not
 *   cleared trips again.
 *   Until the field I/O is alive (PLC_STATUS_FIELD_OK) the inputs mean
 *   nothing: the line waits in STOPPED, and losing the I/O while running is
 *   a fault.
 *   Lamps: green steady = running. Red flashing = fault still present, red
 *   steady = fault gone, waiting for reset.
 *
 * Pure C, no OS calls: time comes in as the scan period, so the program is
 * tested on the build host in a closed loop with the plant simulator.
 */
#ifndef QNXPLC_CONVEYOR_PROG_H
#define QNXPLC_CONVEYOR_PROG_H

#include <stdint.h>

#include "plc_types.h"

typedef enum {
    CONV_STOPPED = 0,
    CONV_RUNNING = 1,
    CONV_FAULT   = 2,
} conv_state_t;

typedef enum {
    CONV_FAULT_NONE    = 0,
    CONV_FAULT_ESTOP   = 1,
    CONV_FAULT_MOTOR   = 2,   /* motor commanded but no running feedback */
    CONV_FAULT_JAM_IN  = 3,   /* infeed eye blocked too long while running */
    CONV_FAULT_JAM_OUT = 4,   /* outfeed eye blocked too long while running */
    CONV_FAULT_IO      = 5,   /* field I/O lost while running */
    CONV_FAULT_MOTOR2  = 6,   /* M2 (C2) commanded but no running feedback */
} conv_fault_t;

/* Process image words the program writes for an HMI (the plant ignores them). */
enum {
    AQ_STATE = 0,             /* conv_state_t */
    AQ_FAULT = 1,             /* conv_fault_t */
};

typedef struct {
    uint32_t motor_fb_ms;     /* feedback must appear within this after the motor is commanded */
    uint32_t jam_ms;          /* an eye blocked this long with the belt running is a jam */
    uint32_t release_mm;      /* belt travel after the infeed eye sees a tote before the
                                 next is released: pitch = eye position + this */
} conv_params_t;

typedef struct {
    conv_params_t p;
    conv_state_t  state;
    conv_fault_t  fault;
    int           prev_start;      /* for the start edge */
    uint32_t      motor_wait_ms;   /* M1 commanded, feedback not yet seen */
    uint32_t      motor2_wait_ms;  /* M2 commanded, feedback not yet seen */
    uint32_t      pe_in_ms;        /* eye blocked with the belt running */
    uint32_t      pe_out_ms;
    uint32_t      clock_ms;        /* for lamp flashing */
    int           motor_cmd;       /* last scan's M1 command */
    int           motor2_cmd;      /* last scan's M2 command */
    uint32_t      travel_um;       /* belt travel since the infeed eye last saw a tote */
    int           prev_pe_in;      /* for the infeed eye's edge */
    uint32_t      gap_wait_ms;     /* belt running, eye clear, gap not yet counted */
} conv_prog_t;

void conv_default_params(conv_params_t *p);
void conv_init(conv_prog_t *c, const conv_params_t *p);

/* One scan: inputs in, outputs out, dt_ms since the last scan. */
void conv_scan(conv_prog_t *c, const plc_inputs_t *in, plc_outputs_t *out, uint32_t dt_ms);

const char *conv_state_name(conv_state_t s);
const char *conv_fault_name(conv_fault_t f);

#endif
