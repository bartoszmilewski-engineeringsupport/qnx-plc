#include <string.h>

#include "conveyor_prog.h"
#include "io_image.h"
#include "modbus.h"

#define MBAP_LEN 7

_Static_assert(PLC_NUM_DI <= 32 && PLC_NUM_DQ <= 32, "di and dq are 32-bit words");

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

int mb_adu_len(const uint8_t *buf, size_t len)
{
    if (len >= 4 && get16(buf + 2) != 0) {
        return -1;   /* protocol id: 0 is Modbus */
    }
    if (len < 6) {
        return 0;
    }
    uint16_t n = get16(buf + 4);   /* unit id + PDU */
    if (n < 2 || n > MB_ADU_MAX - 6) {
        return -1;
    }
    return len >= 6u + n ? 6 + n : 0;
}

/* The response header: transaction and unit id echoed, length set later. */
static void header(const uint8_t *adu, uint8_t *resp)
{
    resp[0] = adu[0];
    resp[1] = adu[1];
    resp[2] = 0;
    resp[3] = 0;
    resp[6] = adu[6];
}

static size_t finish(uint8_t *resp, size_t pdu_len)
{
    put16(resp + 4, (uint16_t)(1 + pdu_len));
    return MBAP_LEN + pdu_len;
}

size_t mb_exception(const uint8_t *adu, uint8_t code, uint8_t *resp)
{
    header(adu, resp);
    resp[7] = (uint8_t)(adu[7] | 0x80);
    resp[8] = code;
    return finish(resp, 2);
}

/* Coil addr: 1 if it exists, its value in *bit. */
static int coil(const mb_image_t *img, uint32_t addr, int *bit)
{
    if (addr < PLC_NUM_DQ) {
        *bit = (int)((img->dq >> addr) & 1u);
        return 1;
    }
    if (addr == MB_COIL_START || addr == MB_COIL_STOP) {
        *bit = 0;   /* a command, not a state */
        return 1;
    }
    return 0;
}

static int is_command(uint32_t addr)
{
    return addr == MB_COIL_START || addr == MB_COIL_STOP;
}

static uint32_t command(uint32_t addr)
{
    return addr == MB_COIL_START ? MB_CMD_START : MB_CMD_STOP;
}

size_t mb_answer(const mb_image_t *img, int writes, const uint8_t *adu, size_t len, uint8_t *resp,
                 uint32_t *cmds)
{
    *cmds = 0;
    const uint8_t *pdu = adu + MBAP_LEN;
    size_t plen = len - MBAP_LEN;   /* mb_adu_len guarantees >= 1 */
    uint8_t fc = pdu[0];
    uint8_t *out = resp + MBAP_LEN;
    header(adu, resp);

    /* Read-only unless started with -W: a write is then a function this
     * server does not have, whatever its address or value. */
    if (!writes && (fc == MB_FC_WRITE_COIL || fc == MB_FC_WRITE_COILS)) {
        return mb_exception(adu, MB_EX_FUNCTION, resp);
    }

    switch (fc) {
    case MB_FC_READ_COILS:
    case MB_FC_READ_DISCRETE: {
        if (plen != 5) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        uint32_t addr = get16(pdu + 1), qty = get16(pdu + 3);
        if (qty < 1 || qty > 2000) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        int bit = 0;
        for (uint32_t i = 0; i < qty; i++) {
            int ok = fc == MB_FC_READ_COILS ? coil(img, addr + i, &bit) : addr + i < PLC_NUM_DI;
            if (!ok) {
                return mb_exception(adu, MB_EX_ADDRESS, resp);
            }
        }
        if (!img->io_ok) {
            return mb_exception(adu, MB_EX_DEVICE, resp);
        }
        size_t nbytes = (qty + 7) / 8;
        out[0] = fc;
        out[1] = (uint8_t)nbytes;
        memset(out + 2, 0, nbytes);
        for (uint32_t i = 0; i < qty; i++) {
            if (fc == MB_FC_READ_COILS) {
                coil(img, addr + i, &bit);
            } else {
                bit = (int)((img->di >> (addr + i)) & 1u);
            }
            if (bit) {
                out[2 + i / 8] |= (uint8_t)(1u << (i % 8));
            }
        }
        return finish(resp, 2 + nbytes);
    }

    case MB_FC_READ_HOLDING:
    case MB_FC_READ_INPUT: {
        if (plen != 5) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        uint32_t addr = get16(pdu + 1), qty = get16(pdu + 3);
        if (qty < 1 || qty > 125) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        if (addr + qty > MB_NUM_IR) {
            return mb_exception(adu, MB_EX_ADDRESS, resp);
        }
        out[0] = fc;
        out[1] = (uint8_t)(2 * qty);
        for (uint32_t i = 0; i < qty; i++) {
            put16(out + 2 + 2 * i, img->ir[addr + i]);
        }
        return finish(resp, 2 + 2 * qty);
    }

    case MB_FC_WRITE_COIL: {
        if (plen != 5) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        uint32_t addr = get16(pdu + 1);
        uint16_t val = get16(pdu + 3);
        if (val != 0xFF00 && val != 0x0000) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        if (!is_command(addr)) {
            return mb_exception(adu, MB_EX_ADDRESS, resp);   /* outputs belong to the PLC */
        }
        if (val == 0xFF00) {
            *cmds |= command(addr);
        }
        memcpy(out, pdu, 5);   /* the reply echoes the request */
        return finish(resp, 5);
    }

    case MB_FC_WRITE_COILS: {
        if (plen < 6) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        uint32_t addr = get16(pdu + 1), qty = get16(pdu + 3);
        size_t nbytes = pdu[5];
        if (qty < 1 || qty > 0x7B0 || nbytes != (qty + 7) / 8 || plen != 6 + nbytes) {
            return mb_exception(adu, MB_EX_VALUE, resp);
        }
        for (uint32_t i = 0; i < qty; i++) {
            if (!is_command(addr + i)) {
                return mb_exception(adu, MB_EX_ADDRESS, resp);
            }
        }
        for (uint32_t i = 0; i < qty; i++) {
            if ((pdu[6 + i / 8] >> (i % 8)) & 1u) {
                *cmds |= command(addr + i);
            }
        }
        memcpy(out, pdu, 5);   /* function, address, quantity */
        return finish(resp, 5);
    }

    default:
        return mb_exception(adu, MB_EX_FUNCTION, resp);
    }
}

const char *mb_timed_out(size_t used, uint64_t frame_ms, uint64_t last_ms, uint64_t now_ms)
{
    if (used > 0 && now_ms > frame_ms + MB_FRAME_MS) {
        return "incomplete request";
    }
    if (now_ms > last_ms + MB_IDLE_MS) {
        return "idle";
    }
    return NULL;
}

int mb_evict(const uint64_t *last_ms, int n)
{
    int oldest = n > 0 ? 0 : -1;
    for (int i = 1; i < n; i++) {
        if (last_ms[i] < last_ms[oldest]) {
            oldest = i;
        }
    }
    return oldest;
}

static uint16_t s16(int64_t v)
{
    if (v > 32767) {
        v = 32767;
    } else if (v < -32768) {
        v = -32768;
    }
    return (uint16_t)(int16_t)v;
}

static uint16_t u16(uint64_t v)
{
    return v > 65535 ? 65535 : (uint16_t)v;
}

/* Nanoseconds to whole microseconds, rounded to nearest. */
static int64_t us(int64_t ns)
{
    return ns >= 0 ? (ns + 500) / 1000 : -((-ns + 500) / 1000);
}

void mb_build_image(const plc_io_snapshot_t *io, int io_ok, const plc_scan_shm_t *scan, int scan_ok,
                    mb_image_t *img)
{
    memset(img, 0, sizeof *img);
    uint16_t *r = img->ir;
    r[MB_IR_PLC_STATE] = MB_NONE;
    r[MB_IR_FAULT] = MB_NONE;
    r[MB_IR_SAFE_REASON] = MB_NONE;

    if (io_ok) {
        img->io_ok = 1;
        img->di = io->in.di;
        img->dq = io->out.dq;
        r[MB_IR_STATUS] |= MB_ST_IO;
        r[MB_IR_SAFE_REASON] = (uint16_t)io->st.safe;
        if (io->st.safe == IO_SAFE_NONE) {
            /* The PLC program reports its state in two analog outputs. */
            r[MB_IR_STATUS] |= MB_ST_PLC;
            r[MB_IR_PLC_STATE] = (uint16_t)io->ctrl_out.aq[AQ_STATE];
            r[MB_IR_FAULT] = (uint16_t)io->ctrl_out.aq[AQ_FAULT];
        }
        if (io->st.field_ok) {
            r[MB_IR_STATUS] |= MB_ST_FIELD;
        }
        for (int i = 0; i < PLC_NUM_AI; i++) {
            r[MB_IR_AI0 + i] = (uint16_t)io->in.ai[i];
        }
        for (int i = 0; i < PLC_NUM_AQ; i++) {
            r[MB_IR_AQ0 + i] = (uint16_t)io->out.aq[i];
        }
        uint32_t trips = (uint32_t)io->st.safe_trips;   /* counters wrap, as in any PLC */
        r[MB_IR_TRIPS_HI] = (uint16_t)(trips >> 16);
        r[MB_IR_TRIPS_LO] = (uint16_t)trips;
    }

    if (scan_ok) {
        const plc_jitter_summary_t *w = &scan->window;
        r[MB_IR_STATUS] |= MB_ST_SCAN;
        r[MB_IR_PERIOD_US] = u16(scan->period_us);
        r[MB_IR_MIN_US] = s16(us(w->min_ns));
        r[MB_IR_MAX_US] = s16(us(w->max_ns));
        r[MB_IR_MEAN_US] = s16(us(w->mean_ns));
        r[MB_IR_SD_US] = s16(us(w->sd_ns));
        r[MB_IR_LATE] = u16(w->late);
        r[MB_IR_MISSED] = u16(w->missed);
        r[MB_IR_IO_AVG_US] = u16((uint64_t)us(w->io_avg_ns));
        r[MB_IR_IO_MAX_US] = u16((uint64_t)us(w->io_max_ns));
        uint32_t scans = (uint32_t)scan->scans;
        r[MB_IR_SCANS_HI] = (uint16_t)(scans >> 16);
        r[MB_IR_SCANS_LO] = (uint16_t)scans;
    }
}
