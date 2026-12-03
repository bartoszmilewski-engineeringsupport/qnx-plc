/* Host unit tests for the Modbus TCP server's protocol. */
#include <string.h>

#include "check.h"
#include "conveyor_io.h"
#include "conveyor_prog.h"
#include "io_image.h"
#include "modbus.h"

static uint8_t g_resp[MB_ADU_MAX];
static uint32_t g_cmds;
static int g_writes = 1;   /* plc-modbus -W: the command coils may be written */

/* Build an ADU: transaction 0x1234, unit 0x11, then the PDU bytes. */
static size_t adu(uint8_t *buf, const uint8_t *pdu, size_t n)
{
    buf[0] = 0x12;
    buf[1] = 0x34;
    buf[2] = 0;
    buf[3] = 0;
    buf[4] = (uint8_t)((n + 1) >> 8);
    buf[5] = (uint8_t)(n + 1);
    buf[6] = 0x11;
    memcpy(buf + 7, pdu, n);
    return 7 + n;
}

/* Send one request PDU; returns the response length (g_resp holds it). */
static size_t ask(const mb_image_t *img, const uint8_t *pdu, size_t n)
{
    uint8_t buf[MB_ADU_MAX];
    size_t len = adu(buf, pdu, n);
    return mb_answer(img, g_writes, buf, len, g_resp, &g_cmds);
}

/* The exception code of the response, or 0 if it is not an exception. */
static int exception(size_t len)
{
    return len == 9 && (g_resp[7] & 0x80) ? g_resp[8] : 0;
}

static uint16_t word(size_t i)
{
    return (uint16_t)((g_resp[9 + 2 * i] << 8) | g_resp[10 + 2 * i]);
}

static mb_image_t sample(void)
{
    mb_image_t img;
    memset(&img, 0, sizeof img);
    img.io_ok = 1;
    img.di = 0x0000004Du;   /* bits 0, 2, 3, 6 */
    img.dq = 0x00000005u;   /* bits 0, 2 */
    for (int i = 0; i < MB_NUM_IR; i++) {
        img.ir[i] = (uint16_t)(0x100 + i);
    }
    return img;
}

static void test_adu_len(void)
{
    uint8_t b[16] = { 0, 1, 0, 0, 0, 6, 1, 3, 0, 0, 0, 1 };
    CHECK(mb_adu_len(b, 0) == 0);
    CHECK(mb_adu_len(b, 5) == 0);
    CHECK(mb_adu_len(b, 11) == 0);          /* one byte short */
    CHECK(mb_adu_len(b, 12) == 12);
    CHECK(mb_adu_len(b, 16) == 12);         /* the next request follows */

    b[2] = 0x47;                            /* "GET " is not Modbus */
    CHECK(mb_adu_len(b, 4) == -1);
    b[2] = 0;
    b[5] = 1;                               /* no function code */
    CHECK(mb_adu_len(b, 12) == -1);
    b[4] = 0;
    b[5] = 255;                             /* longer than any ADU */
    CHECK(mb_adu_len(b, 12) == -1);
    b[5] = 254;
    CHECK(mb_adu_len(b, 12) == 0);          /* the longest: wait for 260 bytes */
}

static void test_read_bits(void)
{
    mb_image_t img = sample();

    /* Discrete inputs 0..9: 0x4D = 0100 1101, bits packed LSB first. */
    size_t n = ask(&img, (const uint8_t[]){ 0x02, 0, 0, 0, 10 }, 5);
    CHECK(n == 7 + 4);
    CHECK(g_resp[0] == 0x12 && g_resp[1] == 0x34);   /* transaction echoed */
    CHECK(g_resp[4] == 0 && g_resp[5] == 5);         /* unit + 4 bytes of PDU */
    CHECK(g_resp[6] == 0x11);                        /* unit echoed */
    CHECK(g_resp[7] == 0x02 && g_resp[8] == 2);
    CHECK(g_resp[9] == 0x4D && g_resp[10] == 0x00);

    /* From an offset: inputs 2..4 are 1, 1, 0. */
    ask(&img, (const uint8_t[]){ 0x02, 0, 2, 0, 3 }, 5);
    CHECK(g_resp[8] == 1 && g_resp[9] == 0x03);

    /* Coils 0..31 are the outputs. */
    ask(&img, (const uint8_t[]){ 0x01, 0, 0, 0, 32 }, 5);
    CHECK(g_resp[8] == 4 && g_resp[9] == 0x05 && g_resp[10] == 0 && g_resp[12] == 0);

    /* The command coils read back as 0. */
    ask(&img, (const uint8_t[]){ 0x01, 0, 100, 0, 2 }, 5);
    CHECK(g_resp[7] == 0x01 && g_resp[8] == 1 && g_resp[9] == 0);
}

static void test_read_registers(void)
{
    mb_image_t img = sample();

    size_t n = ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0, MB_NUM_IR }, 5);
    CHECK(n == 9 + 2 * MB_NUM_IR);
    CHECK(g_resp[7] == 0x04 && g_resp[8] == 2 * MB_NUM_IR);
    CHECK(g_resp[9] == 0x01 && g_resp[10] == 0x00);   /* big-endian */
    CHECK(word(MB_NUM_IR - 1) == 0x100 + MB_NUM_IR - 1);

    /* FC3 reads the same map. */
    ask(&img, (const uint8_t[]){ 0x03, 0, 5, 0, 2 }, 5);
    CHECK(g_resp[7] == 0x03 && g_resp[8] == 4 && word(0) == 0x105 && word(1) == 0x106);
}

static void test_exceptions(void)
{
    mb_image_t img = sample();

    CHECK(exception(ask(&img, (const uint8_t[]){ 0x06, 0, 0, 0, 1 }, 5)) == MB_EX_FUNCTION);
    CHECK(g_resp[7] == 0x86);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x10, 0, 0, 0, 1, 2, 0, 1 }, 8)) == MB_EX_FUNCTION);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x2B }, 1)) == MB_EX_FUNCTION);

    /* Quantity is checked before the address. */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0, 0 }, 5)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0, 126 }, 5)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0xFF, 0xFF, 0, 126 }, 5)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x02, 0, 0, 0x07, 0xD1 }, 5)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0 }, 4)) == MB_EX_VALUE);   /* short */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0, 1, 0 }, 6)) == MB_EX_VALUE);

    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, MB_NUM_IR - 1, 0, 2 }, 5)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, MB_NUM_IR - 1, 0, 1 }, 5)) == 0);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0xFF, 0xFF, 0, 125 }, 5)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x02, 0, 31, 0, 2 }, 5)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x01, 0, 31, 0, 2 }, 5)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x01, 0, 99, 0, 2 }, 5)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x01, 0, 101, 0, 2 }, 5)) == MB_EX_ADDRESS);

    /* No I/O manager: no bits to read, but the status register says so. */
    img.io_ok = 0;
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x02, 0, 0, 0, 1 }, 5)) == MB_EX_DEVICE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x01, 0, 0, 0, 1 }, 5)) == MB_EX_DEVICE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0, 1 }, 5)) == 0);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x01, 0, 40, 0, 1 }, 5)) == MB_EX_ADDRESS);

    uint8_t buf[16];
    size_t len = adu(buf, (const uint8_t[]){ 0x05, 0, 100, 0xFF, 0 }, 5);
    size_t n = mb_exception(buf, MB_EX_DEVICE, g_resp);
    CHECK(n == 9 && g_resp[0] == 0x12 && g_resp[5] == 3 && g_resp[6] == 0x11);
    CHECK(g_resp[7] == 0x85 && g_resp[8] == MB_EX_DEVICE);
    (void)len;
}

static void test_write_coil(void)
{
    mb_image_t img = sample();

    size_t n = ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0xFF, 0x00 }, 5);
    CHECK(n == 12 && g_cmds == MB_CMD_START);
    CHECK(memcmp(g_resp + 7, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0xFF, 0x00 }, 5) == 0);

    ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_STOP, 0xFF, 0x00 }, 5);
    CHECK(g_cmds == MB_CMD_STOP);

    n = ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0x00, 0x00 }, 5);
    CHECK(exception(n) == 0 && g_cmds == 0);   /* OFF: nothing to do */

    /* The value is checked before the address; outputs are the PLC's. */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0x00, 0x01 }, 5)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, 0, 0x12, 0x34 }, 5)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, 0, 0xFF, 0x00 }, 5)) == MB_EX_ADDRESS);
    CHECK(g_cmds == 0);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, 102, 0xFF, 0x00 }, 5)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0xFF }, 4)) == MB_EX_VALUE);
}

static void test_write_coils(void)
{
    mb_image_t img = sample();

    size_t n = ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 2, 1, 0x02 }, 7);
    CHECK(n == 12 && g_cmds == MB_CMD_STOP);
    CHECK(memcmp(g_resp + 7, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 2 }, 5) == 0);

    ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 2, 1, 0x03 }, 7);
    CHECK(g_cmds == (MB_CMD_START | MB_CMD_STOP));
    ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_STOP, 0, 1, 1, 0x01 }, 7);
    CHECK(g_cmds == MB_CMD_STOP);

    /* Byte count must match the quantity; the data must be all there. */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 2, 2, 0x01, 0 }, 8)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 2, 1 }, 6)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 0, 0 }, 6)) == MB_EX_VALUE);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0 }, 4)) == MB_EX_VALUE);
    /* Only the command coils. */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, 0, 0, 1, 1, 0x01 }, 7)) == MB_EX_ADDRESS);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_STOP, 0, 2, 1, 0x01 }, 7)) == MB_EX_ADDRESS);
    CHECK(g_cmds == 0);
}

static void test_read_only_by_default(void)
{
    mb_image_t img = sample();
    g_writes = 0;
    /* Without -W a write is an unknown function: nothing is pressed, and
     * the master learns the server takes no commands. */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0xFF, 0x00 }, 5)) == MB_EX_FUNCTION);
    CHECK(g_resp[7] == 0x85 && g_cmds == 0);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_STOP, 0xFF, 0x00 }, 5)) == MB_EX_FUNCTION);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, 0, 0xFF, 0x00 }, 5)) == MB_EX_FUNCTION);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0, 2, 1, 0x03 }, 7)) == MB_EX_FUNCTION);
    CHECK(g_resp[7] == 0x8F && g_cmds == 0);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x0F, 0, MB_COIL_START, 0 }, 4)) == MB_EX_FUNCTION);
    /* Reads are unchanged. */
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x04, 0, 0, 0, 1 }, 5)) == 0);
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x01, 0, MB_COIL_START, 0, 2 }, 5)) == 0);
    g_writes = 1;
    CHECK(exception(ask(&img, (const uint8_t[]){ 0x05, 0, MB_COIL_START, 0xFF, 0x00 }, 5)) == 0);
    CHECK(g_cmds == MB_CMD_START);
}

static void test_timeouts(void)
{
    uint64_t t = 1000000;
    CHECK(mb_timed_out(0, 0, t, t) == NULL);
    CHECK(mb_timed_out(0, 0, t, t + MB_IDLE_MS) == NULL);
    CHECK(mb_timed_out(0, 0, t, t + MB_IDLE_MS + 1) != NULL);
    /* A request begun, then trickled a byte at a time: each byte is
     * activity, but the request must still be whole within MB_FRAME_MS. */
    CHECK(mb_timed_out(3, t, t + MB_FRAME_MS, t + MB_FRAME_MS) == NULL);
    const char *why = mb_timed_out(5, t, t + MB_FRAME_MS + 1, t + MB_FRAME_MS + 1);
    CHECK(why != NULL && strcmp(why, "incomplete request") == 0);
    why = mb_timed_out(0, 0, t, t + MB_IDLE_MS + 1);
    CHECK(why != NULL && strcmp(why, "idle") == 0);
}

static void test_evict_idle_longest(void)
{
    uint64_t last[4] = { 500, 200, 900, 300 };
    CHECK(mb_evict(last, 4) == 1);
    last[1] = 1000;
    CHECK(mb_evict(last, 4) == 3);
    CHECK(mb_evict(last, 1) == 0);
    CHECK(mb_evict(last, 0) == -1);
    uint64_t same[3] = { 7, 7, 7 };
    CHECK(mb_evict(same, 3) == 0);   /* a tie: the first */
}

static void test_build_image(void)
{
    plc_io_snapshot_t io;
    plc_scan_shm_t scan;
    memset(&io, 0, sizeof io);
    memset(&scan, 0, sizeof scan);
    mb_image_t img;

    mb_build_image(&io, 0, &scan, 0, &img);
    CHECK(img.io_ok == 0 && img.ir[MB_IR_STATUS] == 0);
    CHECK(img.ir[MB_IR_PLC_STATE] == MB_NONE && img.ir[MB_IR_FAULT] == MB_NONE);
    CHECK(img.ir[MB_IR_SAFE_REASON] == MB_NONE);

    io.st.safe = IO_SAFE_NONE;
    io.st.field_ok = 1;
    io.st.safe_trips = 0x100000003ULL;
    io.in.di = 0x41;
    io.in.ai[AI_BELT_SPEED_MMS] = 500;
    io.in.ai[7] = -2;
    io.out.dq = 0x3;
    io.out.aq[1] = 7;
    io.ctrl_out.aq[AQ_STATE] = CONV_RUNNING;
    io.ctrl_out.aq[AQ_FAULT] = CONV_FAULT_NONE;
    scan.period_us = 10000;
    scan.scans = 0x123456789ULL;
    scan.window.min_ns = -44100;
    scan.window.max_ns = 68900;
    scan.window.mean_ns = -499;
    scan.window.sd_ns = 11200;
    scan.window.late = 70000;
    scan.window.missed = 2;
    scan.window.io_avg_ns = 29400;
    scan.window.io_max_ns = 53700;
    mb_build_image(&io, 1, &scan, 1, &img);

    CHECK(img.io_ok == 1 && img.di == 0x41 && img.dq == 0x3);
    CHECK(img.ir[MB_IR_STATUS] == (MB_ST_IO | MB_ST_PLC | MB_ST_FIELD | MB_ST_SCAN));
    CHECK(img.ir[MB_IR_PLC_STATE] == CONV_RUNNING && img.ir[MB_IR_FAULT] == CONV_FAULT_NONE);
    CHECK(img.ir[MB_IR_SAFE_REASON] == 0);
    CHECK(img.ir[MB_IR_AI0 + AI_BELT_SPEED_MMS] == 500);
    CHECK(img.ir[MB_IR_AI0 + 7] == 0xFFFE);           /* signed, two's complement */
    CHECK(img.ir[MB_IR_AQ0 + 1] == 7);
    CHECK(img.ir[MB_IR_PERIOD_US] == 10000);
    CHECK((int16_t)img.ir[MB_IR_MIN_US] == -44);
    CHECK(img.ir[MB_IR_MAX_US] == 69);               /* rounded */
    CHECK(img.ir[MB_IR_MEAN_US] == 0);               /* -0.499 us */
    CHECK(img.ir[MB_IR_SD_US] == 11);
    CHECK(img.ir[MB_IR_LATE] == 65535);              /* clamped */
    CHECK(img.ir[MB_IR_MISSED] == 2);
    CHECK(img.ir[MB_IR_IO_AVG_US] == 29 && img.ir[MB_IR_IO_MAX_US] == 54);
    CHECK(img.ir[MB_IR_SCANS_HI] == 0x2345 && img.ir[MB_IR_SCANS_LO] == 0x6789);   /* low 32 bits */
    CHECK(img.ir[MB_IR_TRIPS_HI] == 0 && img.ir[MB_IR_TRIPS_LO] == 3);

    /* Jitter beyond what 16 bits hold is clamped, not wrapped. */
    scan.window.max_ns = 40000000;
    scan.window.min_ns = -40000000;
    mb_build_image(&io, 1, &scan, 1, &img);
    CHECK(img.ir[MB_IR_MAX_US] == 32767 && (int16_t)img.ir[MB_IR_MIN_US] == -32768);

    /* Safe state: the PLC's analog outputs mean nothing. */
    io.st.safe = IO_SAFE_TIMEOUT;
    io.st.field_ok = 0;
    mb_build_image(&io, 1, &scan, 0, &img);
    CHECK(img.ir[MB_IR_STATUS] == MB_ST_IO);
    CHECK(img.ir[MB_IR_PLC_STATE] == MB_NONE && img.ir[MB_IR_FAULT] == MB_NONE);
    CHECK(img.ir[MB_IR_SAFE_REASON] == IO_SAFE_TIMEOUT);
    CHECK(img.ir[MB_IR_PERIOD_US] == 0 && img.ir[MB_IR_SCANS_LO] == 0);
}

int main(void)
{
    test_adu_len();
    test_read_bits();
    test_read_registers();
    test_exceptions();
    test_write_coil();
    test_write_coils();
    test_read_only_by_default();
    test_timeouts();
    test_evict_idle_longest();
    test_build_image();
    return check_summary("modbus");
}
