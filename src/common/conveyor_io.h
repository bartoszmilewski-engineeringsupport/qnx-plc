/* I/O map of the demo conveyor: which bit and word of the process image is
 * which field device. Shared by the plant simulator (field side) and the PLC
 * program (controller side).
 *
 * The line: totes wait in an infeed queue, enter the belt C1 (motor M1)
 * when the PLC releases them, ride the 3 m belt past two photo-eyes, and
 * cross to the short takeaway conveyor C2 (motor M2) when C2 runs and the
 * area after it is ready; otherwise they stop at the end stop and the ones
 * behind accumulate. C2 carries them out of the cell.
 */
#ifndef QNXPLC_CONVEYOR_IO_H
#define QNXPLC_CONVEYOR_IO_H

#define PLC_BIT(n) (1u << (n))

/* Digital inputs */
enum {
    DI_START_PB         = 0,   /* start push-button, momentary (1 = pressed) */
    DI_STOP_PB_NC       = 1,   /* stop push-button, normally closed (0 = pressed) */
    DI_ESTOP_NC         = 2,   /* emergency stop chain, normally closed (0 = tripped) */
    DI_MOTOR_FB         = 3,   /* M1 (C1 belt) running feedback */
    DI_PE_INFEED        = 4,   /* photo-eye near the infeed (1 = blocked by a tote) */
    DI_PE_OUTFEED       = 5,   /* photo-eye near the end (1 = blocked) */
    DI_DOWNSTREAM_READY = 6,   /* the area after C2 can take a tote */
    DI_MOTOR2_FB        = 7,   /* M2 (C2 takeaway) running feedback */
};

/* Digital outputs */
enum {
    DQ_MOTOR_RUN      = 0,     /* M1 contactor, C1 belt */
    DQ_LAMP_RUN       = 1,     /* green lamp */
    DQ_LAMP_FAULT     = 2,     /* red lamp */
    DQ_INFEED_RELEASE = 3,     /* let the next waiting tote onto the belt */
    DQ_MOTOR2_RUN     = 4,     /* M2 contactor, C2 takeaway */
};

/* Analog inputs (diagnostics from the plant) */
enum {
    AI_BELT_SPEED_MMS = 0,     /* measured C1 belt speed, mm/s */
    AI_TOTES_ON_BELT  = 1,
    AI_INFEED_QUEUE   = 2,     /* totes waiting at the infeed */
    AI_DELIVERED      = 3,     /* totes passed to C2, modulo 32768 */
    AI_C2_SPEED_MMS   = 4,     /* measured C2 belt speed, mm/s */
};

#endif
