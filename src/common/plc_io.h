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
 *   CLAIM, CTRL_EXCHANGE      control
 *   FIELD_EXCHANGE            field
 *   STATUS, SNAPSHOT, read()  read
 *   "force di 0 on for MS", "force di 1 off for MS" (MS 1..1000)
 *                             operate (press START, STOP)
 *   any other write() line    force
 * A refused request fails with EPERM. Without a policy only root clients
 * are allowed.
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

#endif
