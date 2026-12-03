/* The client side of /dev/safeout: one devctl command that sets the 8
 * outputs. The first program to send it owns the outputs until it closes
 * the device or goes silent for longer than the watchdog. */
#ifndef SAFEOUT_H
#define SAFEOUT_H

#include <devctl.h>
#include <stdint.h>

#define SAFEOUT_PATH "/dev/safeout"

/* __DIOT: data goes To the device (one byte, the new outputs). */
#define SAFEOUT_DCMD_SET __DIOT(_DCMD_MISC, 0x01, uint8_t)

#endif
