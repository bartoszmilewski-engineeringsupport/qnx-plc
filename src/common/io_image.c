#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "io_image.h"

const char *io_safe_reason_name(io_safe_reason_t r)
{
    switch (r) {
    case IO_SAFE_NONE:          return "running";
    case IO_SAFE_NO_CONTROLLER: return "no controller";
    case IO_SAFE_CLOSED:        return "controller closed";
    case IO_SAFE_TIMEOUT:       return "controller timeout";
    }
    return "?";
}

void io_image_init(io_image_t *img, uint64_t timeout_ns)
{
    memset(img, 0, sizeof *img);
    img->timeout_ns = timeout_ns;
    img->safe = IO_SAFE_NO_CONTROLLER;
}

static void go_safe(io_image_t *img, io_safe_reason_t why)
{
    img->safe = why;
    /* A controller that went silent may still be alive (hung or stopped):
     * remember it so a supervisor can kill it. One that closed is gone. */
    img->silent_pid = why == IO_SAFE_TIMEOUT ? img->controller_pid : 0;
    img->controller = 0;
    img->controller_pid = 0;
    memset(&img->ctrl_out, 0, sizeof img->ctrl_out);
    img->safe_trips++;
}

int io_image_claim(io_image_t *img, uint64_t id, int pid, uint64_t now_ns)
{
    /* A controller silent past the timeout must not keep its claim (and its
     * stale outputs) by claiming again before the watchdog tick. */
    io_image_check(img, now_ns);
    if (img->controller == id) {
        return 0;
    }
    if (img->controller != 0) {
        return EBUSY;
    }
    img->controller = id;
    img->controller_pid = pid;
    img->silent_pid = 0;
    img->safe = IO_SAFE_NONE;
    img->last_ctrl_ns = now_ns;
    memset(&img->ctrl_out, 0, sizeof img->ctrl_out);
    return 0;
}

void io_image_release(io_image_t *img, uint64_t id)
{
    if (id != 0 && img->controller == id) {
        go_safe(img, IO_SAFE_CLOSED);
    }
}

int io_image_check(io_image_t *img, uint64_t now_ns)
{
    for (int bit = 0; bit < PLC_NUM_DI; bit++) {
        if (img->force_until[bit] != 0 && now_ns >= img->force_until[bit]) {
            img->force_mask &= ~(1u << bit);
            img->force_val &= ~(1u << bit);
            img->force_until[bit] = 0;
        }
    }
    if (img->controller != 0 && now_ns > img->last_ctrl_ns &&
        now_ns - img->last_ctrl_ns > img->timeout_ns) {
        go_safe(img, IO_SAFE_TIMEOUT);
        return 1;
    }
    return 0;
}

int io_image_field_ok(const io_image_t *img, uint64_t now_ns)
{
    return img->field_exchanges > 0 &&
           (now_ns <= img->last_field_ns || now_ns - img->last_field_ns <= img->timeout_ns);
}

void io_image_inputs(const io_image_t *img, plc_inputs_t *in, uint64_t now_ns)
{
    *in = img->field_in;
    in->di = (in->di & ~img->force_mask) | (img->force_val & img->force_mask);
    in->status = io_image_field_ok(img, now_ns) ? PLC_STATUS_FIELD_OK : 0;
}

void io_image_status(const io_image_t *img, plc_io_status_t *st, uint64_t now_ns)
{
    memset(st, 0, sizeof *st);
    st->safe = (uint32_t)img->safe;
    st->controller_pid = img->controller_pid;
    st->silent_pid = img->silent_pid;
    st->field_ok = (uint32_t)io_image_field_ok(img, now_ns);
    st->safe_trips = img->safe_trips;
}

void io_image_snapshot(const io_image_t *img, plc_io_snapshot_t *snap, uint64_t now_ns)
{
    memset(snap, 0, sizeof *snap);
    io_image_status(img, &snap->st, now_ns);
    io_image_inputs(img, &snap->in, now_ns);
    io_image_outputs(img, &snap->out);
    snap->ctrl_out = img->ctrl_out;
    snap->force_mask = img->force_mask;
    snap->force_val = img->force_val;
}

void io_image_outputs(const io_image_t *img, plc_outputs_t *out)
{
    if (img->safe != IO_SAFE_NONE) {
        memset(out, 0, sizeof *out);
    } else {
        *out = img->ctrl_out;
    }
}

int io_image_ctrl_exchange(io_image_t *img, uint64_t id, const plc_outputs_t *out,
                           plc_inputs_t *in, uint64_t now_ns)
{
    io_image_check(img, now_ns);
    if (id == 0 || img->controller != id) {
        return EPERM;
    }
    img->ctrl_out = *out;
    img->last_ctrl_ns = now_ns;
    img->ctrl_exchanges++;
    io_image_inputs(img, in, now_ns);
    return 0;
}

void io_image_field_exchange(io_image_t *img, const plc_inputs_t *in,
                             plc_outputs_t *out, uint64_t now_ns)
{
    io_image_check(img, now_ns);
    img->field_in = *in;
    img->field_in.status = 0;      /* status is ours to set, not the field's */
    img->field_exchanges++;
    img->last_field_ns = now_ns;
    io_image_outputs(img, out);
}

/* Strict decimal bit number 0..31; -1 if the token is anything else. */
static int parse_bit(const char *tok)
{
    char *end;
    long v = strtol(tok, &end, 10);
    if (*tok == '\0' || *end != '\0' || v < 0 || v >= PLC_NUM_DI) {
        return -1;
    }
    return (int)v;
}

int io_image_command(io_image_t *img, const char *line, uint64_t now_ns)
{
    char copy[128];
    char *tok[6];
    int n = 0;

    if (strlen(line) >= sizeof copy) {
        return EINVAL;
    }
    strcpy(copy, line);
    char *hash = strchr(copy, '#');
    if (hash) {
        *hash = '\0';
    }
    char *save = NULL;
    for (char *t = strtok_r(copy, " \t\r\n", &save); t; t = strtok_r(NULL, " \t\r\n", &save)) {
        if (n == 6) {
            return EINVAL;
        }
        tok[n++] = t;
    }
    if (n == 0) {
        return 0;
    }

    if (n == 2 && strcmp(tok[0], "release") == 0 && strcmp(tok[1], "all") == 0) {
        img->force_mask = 0;
        img->force_val = 0;
        memset(img->force_until, 0, sizeof img->force_until);
        return 0;
    }
    if (n == 3 && strcmp(tok[0], "release") == 0 && strcmp(tok[1], "di") == 0) {
        int bit = parse_bit(tok[2]);
        if (bit < 0) {
            return EINVAL;
        }
        img->force_mask &= ~(1u << bit);
        img->force_val &= ~(1u << bit);
        img->force_until[bit] = 0;
        return 0;
    }
    if ((n == 4 || n == 6) && strcmp(tok[0], "force") == 0 && strcmp(tok[1], "di") == 0) {
        /* "force di N on for MS": a momentary press that plc-iomgr ends
         * itself, so it cannot stay pressed if the presser dies. */
        uint64_t for_ms = 0;
        if (n == 6) {
            char *end = NULL;
            unsigned long v = strcmp(tok[4], "for") == 0 ? strtoul(tok[5], &end, 10) : 0;
            if (end == NULL || *end != '\0' || v < 1 || v > 60000) {
                return EINVAL;
            }
            for_ms = v;
        }
        int bit = parse_bit(tok[2]);
        int on;
        if (strcmp(tok[3], "on") == 0 || strcmp(tok[3], "1") == 0) {
            on = 1;
        } else if (strcmp(tok[3], "off") == 0 || strcmp(tok[3], "0") == 0) {
            on = 0;
        } else {
            return EINVAL;
        }
        if (bit < 0) {
            return EINVAL;
        }
        /* A timed press never overrides a plain force: it would end that
         * force when it runs out, and a client allowed only to press START
         * or STOP (operate) could release a maintenance force. */
        if (for_ms && (img->force_mask & (1u << bit)) && img->force_until[bit] == 0) {
            return EBUSY;
        }
        img->force_mask |= 1u << bit;
        img->force_until[bit] = for_ms ? now_ns + for_ms * 1000000ULL : 0;
        if (on) {
            img->force_val |= 1u << bit;
        } else {
            img->force_val &= ~(1u << bit);
        }
        return 0;
    }
    return EINVAL;
}

/* 32 bits, bit 31 first, in groups of 8. Unforced bits print as '.' when
 * mask is given. */
static void bits(char *dst, uint32_t v, const uint32_t *mask)
{
    int p = 0;
    for (int b = 31; b >= 0; b--) {
        uint32_t m = 1u << b;
        dst[p++] = (mask && !(*mask & m)) ? '.' : ((v & m) ? '1' : '0');
        if (b % 8 == 0 && b) {
            dst[p++] = ' ';
        }
    }
    dst[p] = '\0';
}

int io_image_format(const io_image_t *img, char *buf, size_t len, uint64_t now_ns)
{
    plc_inputs_t in;
    plc_outputs_t out;
    char di[40], forced[40], dq[40];

    io_image_inputs(img, &in, now_ns);
    io_image_outputs(img, &out);
    bits(di, in.di, NULL);
    bits(forced, img->force_val, &img->force_mask);
    bits(dq, out.dq, NULL);

    char state[64];
    if (img->safe == IO_SAFE_NONE) {
        snprintf(state, sizeof state, "RUN  controller: pid %d", img->controller_pid);
    } else {
        snprintf(state, sizeof state, "SAFE (%s)", io_safe_reason_name(img->safe));
    }

    return snprintf(buf, len,
                    "state: %s\n"
                    "field: %s\n"
                    "safe trips: %llu  watchdog: %llu ms\n"
                    "           bit 31                        bit 0\n"
                    "DI         %s\n"
                    "DI forced  %s\n"
                    "DQ         %s\n"
                    "AI         %d %d %d %d %d %d %d %d\n"
                    "AQ         %d %d %d %d %d %d %d %d\n"
                    "exchanges: controller %llu  field %llu\n",
                    state,
                    (in.status & PLC_STATUS_FIELD_OK) ? "OK" : "NOT CONNECTED",
                    (unsigned long long)img->safe_trips,
                    (unsigned long long)(img->timeout_ns / 1000000ULL),
                    di, forced, dq,
                    in.ai[0], in.ai[1], in.ai[2], in.ai[3],
                    in.ai[4], in.ai[5], in.ai[6], in.ai[7],
                    out.aq[0], out.aq[1], out.aq[2], out.aq[3],
                    out.aq[4], out.aq[5], out.aq[6], out.aq[7],
                    (unsigned long long)img->ctrl_exchanges,
                    (unsigned long long)img->field_exchanges);
}
