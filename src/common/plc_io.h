/* Client API of the PLC I/O resource manager (plc-iomgr), QNX only.
 *
 * Controller (the scan cycle):
 *   fd = open(PLC_IO_PATH, O_RDWR);
 *   devctl(fd, PLC_DCMD_CLAIM, NULL, 0, NULL);          once; EBUSY if taken
 *   devctl(fd, PLC_DCMD_CTRL_EXCHANGE, &x, sizeof x, NULL);  every scan:
 *       x.out = outputs of the last scan in, x.in = fresh inputs out
 *
 * Field side (the plant simulator or real I/O driver):
 *   devctl(fd, PLC_DCMD_FIELD_EXCHANGE, &x, sizeof x, NULL);
 *       x.in = field inputs in, x.out = outputs to drive out (all 0 in SAFE)
 *
 * When the controller's file descriptor closes (exit, crash, slay) or it
 * stops exchanging for longer than the watchdog timeout, the outputs go to
 * the safe state (all 0) and the controller loses its claim; its next
 * exchange fails with EPERM.
 *
 * The field side polls, so it sees the safe state at its next exchange. If
 * plc-iomgr itself is gone (an exchange fails), the field side must drive
 * its outputs to 0 on its own.
 *
 * A controller checks first that its scan fits the watchdog (period at most
 * a fifth of the timeout, priority below the watchdog's; io_watchdog_fits):
 *   devctl(fd, PLC_DCMD_WATCHDOG, &wd, sizeof wd, NULL); wd: plc_io_watchdog_t
 *
 * Supervisor (any open fd, no claim needed):
 *   devctl(fd, PLC_DCMD_STATUS, &st, sizeof st, NULL);   st: plc_io_status_t
 * HMI (any open fd):
 *   devctl(fd, PLC_DCMD_SNAPSHOT, &s, sizeof s, NULL);   s: plc_io_snapshot_t
 *
 * read() returns a text view of the image; write() takes text commands:
 *   force di <bit> on|off [for <ms>]     release di <bit>     release all
 *
 * Access: under a security policy every request is checked against the
 * client's type in the class plc_io (plc_access.h, image/secpol-plc.txt):
 *   CLAIM, CTRL_EXCHANGE, WATCHDOG   control
 *   FIELD_EXCHANGE                   field
 *   STATUS, SNAPSHOT, read()         read
 *   "force di 0 on for MS", "force di 1 off for MS" (MS 1..1000)
 *                                    operate (press START, STOP)
 *   "force di 2 off", "release di 2" estop (simulated e-stop, reset)
 *   any other write() line           force
 * A refused request fails with EPERM. Without a policy only root clients
 * are allowed. Whatever the permission, DI1 (STOP) and DI2 (e-stop) can
 * only be forced off, and a press by a client without force never replaces
 * a force of the other value (io_image.h).
 */
#ifndef QNXPLC_PLC_IO_H
#define QNXPLC_PLC_IO_H

#include <devctl.h>

#include "plc_types.h"

#define PLC_IO_PATH "/dev/plc/io"

typedef union {
    plc_outputs_t out;
    plc_inputs_t  in;
} plc_xchg_t;

#define PLC_DCMD_CLAIM          __DION(_DCMD_MISC, 0x50)
#define PLC_DCMD_CTRL_EXCHANGE  __DIOTF(_DCMD_MISC, 0x51, plc_xchg_t)
#define PLC_DCMD_FIELD_EXCHANGE __DIOTF(_DCMD_MISC, 0x52, plc_xchg_t)
#define PLC_DCMD_STATUS         __DIOF(_DCMD_MISC, 0x53, plc_io_status_t)
#define PLC_DCMD_SNAPSHOT       __DIOF(_DCMD_MISC, 0x54, plc_io_snapshot_t)

/* The watchdog's settings (plc-iomgr -t, -P), for a controller to check its
 * scan period and priority against. */
typedef struct {
    uint32_t timeout_ms;   /* a controller silent this long loses the outputs */
    uint32_t priority;     /* of the watchdog pulse */
    uint32_t tick_ms;      /* how often the watchdog looks */
} plc_io_watchdog_t;

#define PLC_DCMD_WATCHDOG       __DIOF(_DCMD_MISC, 0x55, plc_io_watchdog_t)

#endif
