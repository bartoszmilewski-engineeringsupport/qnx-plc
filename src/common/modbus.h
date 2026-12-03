/* Modbus TCP for SCADA: the PLC's I/O, state and scan timing as a Modbus
 * server, plus START / STOP. Pure C with no OS calls, so it is unit-tested on
 * the host; plc-modbus adds the sockets and /dev/plc/io.
 *
 * Map (addresses from 0):
 *   discrete inputs (FC2)  0..31   digital inputs, as the PLC sees them
 *   coils (FC1)            0..31   digital outputs, as the field sees them
 *                                  (read-only: the PLC owns them)
 *                          100     START: write ON (FC5/FC15) to press it
 *                          101     STOP:  write ON to press it
 *                                  (both read back as 0; only with
 *                                  plc-modbus -W, else FC5/FC15 answer 01)
 *   input registers (FC4)  0..32   see MB_IR_*; FC3 reads the same, read-only
 *
 * No e-stop and no fault injection over Modbus: an e-stop is hard-wired.
 * Exceptions: 01 unknown function (and FC5/FC15 on a read-only server),
 * 02 bad address, 03 bad quantity or
 * value, 04 the I/O manager does not answer (FC1/FC2, even for the command
 * coils: there is no I/O to read). FC3/FC4 always answer; register 0 says
 * what is valid.
 */
#ifndef QNXPLC_MODBUS_H
#define QNXPLC_MODBUS_H

#include <stddef.h>
#include <stdint.h>

#include "plc_shm.h"
#include "plc_types.h"

#define MB_PORT     502
#define MB_ADU_MAX  260        /* 7 bytes MBAP header + 253 bytes PDU */
#define MB_FRAME_MS 5000       /* a request must be whole this long after its first byte */
#define MB_IDLE_MS  60000      /* a client silent this long is dropped */

/* Function codes */
enum {
    MB_FC_READ_COILS     = 0x01,
    MB_FC_READ_DISCRETE  = 0x02,
    MB_FC_READ_HOLDING   = 0x03,
    MB_FC_READ_INPUT     = 0x04,
    MB_FC_WRITE_COIL     = 0x05,
    MB_FC_WRITE_COILS    = 0x0F,
};

/* Exception codes */
enum {
    MB_EX_FUNCTION = 0x01,
    MB_EX_ADDRESS  = 0x02,
    MB_EX_VALUE    = 0x03,
    MB_EX_DEVICE   = 0x04,
};

/* Command coils */
#define MB_COIL_START 100
#define MB_COIL_STOP  101

/* Commands pressed by one request (bits of *cmds) */
#define MB_CMD_START 0x1u
#define MB_CMD_STOP  0x2u

/* Input registers */
enum {
    MB_IR_STATUS = 0,        /* MB_ST_* bits */
    MB_IR_PLC_STATE,         /* conv_state_t, 0xFFFF when the PLC is not in control */
    MB_IR_FAULT,             /* conv_fault_t, 0xFFFF when the PLC is not in control */
    MB_IR_SAFE_REASON,       /* io_safe_reason_t, 0 = PLC in control */
    MB_IR_AI0,               /* 8 analog inputs */
    MB_IR_AQ0 = MB_IR_AI0 + PLC_NUM_AI,   /* 8 analog outputs, as the field sees them */
    MB_IR_PERIOD_US = MB_IR_AQ0 + PLC_NUM_AQ,
    MB_IR_MIN_US,            /* scan interval minus period, last window, signed */
    MB_IR_MAX_US,
    MB_IR_MEAN_US,
    MB_IR_SD_US,
    MB_IR_LATE,              /* late and missed scans, last window */
    MB_IR_MISSED,
    MB_IR_IO_AVG_US,         /* I/O exchange round trip, last window */
    MB_IR_IO_MAX_US,
    MB_IR_SCANS_HI,          /* scans since plc-scan started, low 32 bits (wraps) */
    MB_IR_SCANS_LO,
    MB_IR_TRIPS_HI,          /* safe-state trips since plc-iomgr started, low 32 bits */
    MB_IR_TRIPS_LO,
    MB_NUM_IR,
};

/* MB_IR_STATUS bits */
#define MB_ST_IO    0x1u     /* plc-iomgr answers */
#define MB_ST_PLC   0x2u     /* the PLC is in control (outputs live) */
#define MB_ST_FIELD 0x4u     /* the field side exchanged within the watchdog time */
#define MB_ST_SCAN  0x8u     /* scan timing is valid (plc-scan running) */

#define MB_NONE 0xFFFFu

/* What a Modbus master can read. */
typedef struct {
    int      io_ok;
    uint32_t di;
    uint32_t dq;
    uint16_t ir[MB_NUM_IR];
} mb_image_t;

/* Length of the complete request at the start of buf: 0 = need more bytes,
 * -1 = not Modbus TCP (close the connection), else the ADU length. */
int mb_adu_len(const uint8_t *buf, size_t len);

/* Answer one complete ADU (len from mb_adu_len) into resp (MB_ADU_MAX bytes).
 * writes: the command coils may be written (plc-modbus -W); if not, FC5 and
 * FC15 answer exception 01. Returns the response length; *cmds gets the
 * MB_CMD_* pressed. */
size_t mb_answer(const mb_image_t *img, int writes, const uint8_t *adu, size_t len, uint8_t *resp,
                 uint32_t *cmds);

/* An exception response to adu (e.g. MB_EX_DEVICE when a command failed). */
size_t mb_exception(const uint8_t *adu, uint8_t code, uint8_t *resp);

/* Why a client must be dropped now, or NULL: used bytes of a request begun
 * at frame_ms are still incomplete after MB_FRAME_MS (however many bytes
 * trickled in since), or nothing came since last_ms for MB_IDLE_MS. */
const char *mb_timed_out(size_t used, uint64_t frame_ms, uint64_t last_ms, uint64_t now_ms);

/* All n client slots are taken and a new client connects: the slot to give
 * up is the one idle longest (smallest last_ms), so idle sockets cannot lock
 * the SCADA out. -1 if n is 0. */
int mb_evict(const uint64_t *last_ms, int n);

/* Build the image from plc-iomgr's snapshot and plc-scan's shared memory
 * (only the fields before ring are used); each valid only if its ok is set. */
void mb_build_image(const plc_io_snapshot_t *io, int io_ok, const plc_scan_shm_t *scan, int scan_ok,
                    mb_image_t *img);

#endif
