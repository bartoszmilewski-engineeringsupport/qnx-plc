/* The PLC process image exchanged through /dev/plc/io. Plain C types, shared
 * by the resource manager, the scan cycle, the simulator and the host tests. */
#ifndef QNXPLC_PLC_TYPES_H
#define QNXPLC_PLC_TYPES_H

#include <stdint.h>

#define PLC_NUM_DI 32   /* digital inputs: bits of plc_inputs_t.di */
#define PLC_NUM_DQ 32   /* digital outputs: bits of plc_outputs_t.dq */
#define PLC_NUM_AI 8
#define PLC_NUM_AQ 8

typedef struct {
    uint32_t di;
    int16_t  ai[PLC_NUM_AI];
} plc_inputs_t;

typedef struct {
    uint32_t dq;
    int16_t  aq[PLC_NUM_AQ];
} plc_outputs_t;

#endif
