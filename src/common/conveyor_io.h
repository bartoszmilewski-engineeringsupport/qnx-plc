/* I/O map of the demo conveyor: which bit and word of the process image is
 * which field device. Shared by the plant simulator (field side) and the PLC
 * program (controller side).
 *
 * The line: totes wait in an infeed queue, enter the belt when the PLC
 * releases them, ride a 3 m belt past two photo-eyes, and leave at the end
 * when the downstream conveyor is ready; otherwise they stop at the end stop
 * and the ones behind accumulate.
 */
#ifndef QNXPLC_CONVEYOR_IO_H
#define QNXPLC_CONVEYOR_IO_H

#define PLC_BIT(n) (1u << (n))

/* Digital inputs */
enum {
    DI_START_PB         = 0,   /* start push-button, momentary (1 = pressed) */
    DI_STOP_PB_NC       = 1,   /* stop push-button, normally closed (0 = pressed) */
    DI_ESTOP_NC         = 2,   /* emergency stop chain, normally closed (0 = tripped) */
    DI_MOTOR_FB         = 3,   /* belt motor running feedback */
    DI_PE_INFEED        = 4,   /* photo-eye near the infeed (1 = blocked by a tote) */
    DI_PE_OUTFEED       = 5,   /* photo-eye near the end (1 = blocked) */
    DI_DOWNSTREAM_READY = 6,   /* next conveyor can take a tote */
};

/* Digital outputs */
enum {
    DQ_MOTOR_RUN      = 0,     /* belt motor contactor */
    DQ_LAMP_RUN       = 1,     /* green lamp */
    DQ_LAMP_FAULT     = 2,     /* red lamp */
    DQ_INFEED_RELEASE = 3,     /* let the next waiting tote onto the belt */
};

/* Analog inputs (diagnostics from the plant) */
enum {
    AI_BELT_SPEED_MMS = 0,     /* measured belt speed, mm/s */
    AI_TOTES_ON_BELT  = 1,
    AI_INFEED_QUEUE   = 2,     /* totes waiting at the infeed */
    AI_DELIVERED      = 3,     /* totes passed downstream, modulo 32768 */
};

#endif
