/* The I/O image held by plc-iomgr: field inputs, controller outputs, input
 * forcing, controller ownership and the safe state. Pure C with no OS calls
 * (time is passed in), so the rules are unit-tested on the build host.
 *
 * Functions return 0 or a positive errno value, the convention of QNX
 * resource manager handlers.
 */
#ifndef QNXPLC_IO_IMAGE_H
#define QNXPLC_IO_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#include "plc_types.h"

typedef enum {
    IO_SAFE_NONE = 0,          /* running: controller outputs reach the field */
    IO_SAFE_NO_CONTROLLER,     /* never claimed since start */
    IO_SAFE_CLOSED,            /* controller closed its fd or its process died */
    IO_SAFE_TIMEOUT,           /* controller stopped exchanging */
} io_safe_reason_t;

typedef struct {
    plc_inputs_t  field_in;    /* inputs as last written by the field side */
    plc_outputs_t ctrl_out;    /* outputs as last written by the controller */
    uint32_t      force_mask;  /* DI bits overridden by a force */
    uint32_t      force_val;
    uint64_t      force_until[PLC_NUM_DI];  /* a timed force ends then; 0 = until released */
    uint64_t      controller;  /* id of the claiming connection, 0 = none */
    int           controller_pid;
    int           silent_pid;  /* controller tripped by the watchdog, until the next claim */
    io_safe_reason_t safe;     /* IO_SAFE_NONE when running */
    uint64_t      timeout_ns;
    uint64_t      last_ctrl_ns;
    uint64_t      last_field_ns;
    uint64_t      ctrl_exchanges;
    uint64_t      field_exchanges;
    uint64_t      safe_trips;  /* times the outputs dropped to safe */
} io_image_t;

void io_image_init(io_image_t *img, uint64_t timeout_ns);

/* Become the controller. EBUSY if another connection holds the claim. */
int  io_image_claim(io_image_t *img, uint64_t id, int pid, uint64_t now_ns);

/* The connection id is closing; if it is the controller, go safe. */
void io_image_release(io_image_t *img, uint64_t id);

/* Watchdog: go safe if the controller has been silent too long, and end
 * timed forces that are due. Returns 1 when this call tripped the watchdog. */
int  io_image_check(io_image_t *img, uint64_t now_ns);

/* Controller: store outputs, get inputs (forces applied). EPERM if id is
 * not the controller, e.g. after a watchdog trip. */
int  io_image_ctrl_exchange(io_image_t *img, uint64_t id, const plc_outputs_t *out,
                            plc_inputs_t *in, uint64_t now_ns);

/* Field side: store inputs, get the outputs to drive (zero when safe). */
void io_image_field_exchange(io_image_t *img, const plc_inputs_t *in,
                             plc_outputs_t *out, uint64_t now_ns);

/* Field side exchanged within the watchdog time? */
int  io_image_field_ok(const io_image_t *img, uint64_t now_ns);

/* Inputs as the controller sees them: field values with forces applied,
 * and PLC_STATUS_FIELD_OK in status while the field side is alive. */
void io_image_inputs(const io_image_t *img, plc_inputs_t *in, uint64_t now_ns);

/* Outputs as the field sees them: controller values, or zero when safe. */
void io_image_outputs(const io_image_t *img, plc_outputs_t *out);

/* io_image_command flags */
#define IO_CMD_OPERATE_ONLY 0x1u   /* the writer may only press buttons (plc_access.h: operate) */

/* One text command: "force di <bit> on|off [for <ms>]", "release di <bit>",
 * "release all". A force "for" ms ends by itself (at the next
 * io_image_check after that). Blank lines and "#" comments are ignored.
 *   EINVAL  bad command
 *   EPERM   it would force a normally closed safety input (STOP DI1, e-stop
 *           DI2) on, which defeats it: those may only be forced off; or,
 *           with IO_CMD_OPERATE_ONLY, it is not a timed force
 *   EBUSY   a timed force on a bit with a plain force; with
 *           IO_CMD_OPERATE_ONLY also on a bit with a timed force of the
 *           other value (a press may only extend a force it agrees with) */
int  io_image_command(io_image_t *img, const char *line, uint64_t now_ns, unsigned flags);

/* Does a scan of period_us at priority prio fit a watchdog of timeout_ms
 * whose pulse runs at wd_prio? NULL if it does, else why not. The watchdog
 * must outrank the scan (or a scan stuck in a loop starves it) and allow at
 * least 5 periods (or ordinary jitter trips it). */
const char *io_watchdog_fits(unsigned long period_us, int prio, unsigned long timeout_ms, int wd_prio);

/* State for a supervisor. */
void io_image_status(const io_image_t *img, plc_io_status_t *st, uint64_t now_ns);

/* Everything at once, for an HMI. */
void io_image_snapshot(const io_image_t *img, plc_io_snapshot_t *snap, uint64_t now_ns);

/* Multi-line text view for read(); returns snprintf's result. */
int  io_image_format(const io_image_t *img, char *buf, size_t len, uint64_t now_ns);

const char *io_safe_reason_name(io_safe_reason_t r);

#endif
