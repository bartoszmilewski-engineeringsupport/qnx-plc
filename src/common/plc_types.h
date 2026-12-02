/* The PLC process image exchanged through /dev/plc/io. Plain C types, shared
 * by the resource manager, the scan cycle, the simulator and the host tests. */
#ifndef QNXPLC_PLC_TYPES_H
#define QNXPLC_PLC_TYPES_H

#include <stdint.h>

#define PLC_NUM_DI 32   /* digital inputs: bits of plc_inputs_t.di */
#define PLC_NUM_DQ 32   /* digital outputs: bits of plc_outputs_t.dq */
#define PLC_NUM_AI 8
#define PLC_NUM_AQ 8

/* plc_inputs_t.status, set by plc-iomgr (the field side leaves it 0) */
#define PLC_STATUS_FIELD_OK 0x1u   /* the field side exchanged within the watchdog time */

typedef struct {
    uint32_t di;
    uint32_t status;
    int16_t  ai[PLC_NUM_AI];
} plc_inputs_t;

typedef struct {
    uint32_t dq;
    int16_t  aq[PLC_NUM_AQ];
} plc_outputs_t;

/* State of plc-iomgr, for a supervisor (PLC_DCMD_STATUS). */
typedef struct {
    uint32_t safe;            /* io_safe_reason_t: 0 = running, outputs live */
    int32_t  controller_pid;  /* 0 = no controller */
    int32_t  silent_pid;      /* controller that lost its claim to the watchdog
                                 (still alive, maybe hung); 0 = none */
    uint32_t field_ok;        /* the field side exchanged within the watchdog time */
    uint64_t safe_trips;
} plc_io_status_t;

/* Everything an HMI shows (PLC_DCMD_SNAPSHOT). */
typedef struct {
    plc_io_status_t st;
    plc_inputs_t    in;         /* as the controller sees them: forces applied */
    plc_outputs_t   out;        /* as the field sees them: 0 when safe */
    plc_outputs_t   ctrl_out;   /* as the controller last wrote them */
    uint32_t        force_mask;
    uint32_t        force_val;
} plc_io_snapshot_t;

#endif
