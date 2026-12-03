#include <stdarg.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conveyor_prog.h"
#include "hmi_api.h"
#include "io_image.h"

/* The value of header name (case-insensitive), copied into val; 0 if absent. */
static int header(const char *req, const char *name, char *val, size_t len)
{
    size_t nlen = strlen(name);
    for (const char *p = strstr(req, "\r\n"); p != NULL; p = strstr(p, "\r\n")) {
        p += 2;
        if (strncmp(p, "\r\n", 2) == 0) {
            break;   /* end of headers */
        }
        if (strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            p += nlen + 1;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            size_t i = 0;
            while (p[i] != '\0' && p[i] != '\r' && p[i] != '\n' && i + 1 < len) {
                val[i] = p[i];
                i++;
            }
            val[i] = '\0';
            return 1;
        }
    }
    return 0;
}

/* Is the Host header an address, not a name? A page on another site can
 * point a name it owns at this HMI's address (DNS rebinding) and then read
 * and press as if it were the HMI's own page; it cannot make the browser
 * send an IP address or "localhost" as the Host. */
static int host_ok(const char *req)
{
    char host[128];
    if (!header(req, "Host", host, sizeof host)) {
        return 1;   /* HTTP/1.0 without Host: not a browser */
    }
    if (host[0] == '[') {
        return 1;   /* IPv6 literal */
    }
    char *colon = strchr(host, ':');
    if (colon != NULL) {
        *colon = '\0';
    }
    if (strcmp(host, "localhost") == 0) {
        return 1;
    }
    if (host[0] == '\0') {
        return 0;
    }
    for (const char *c = host; *c; c++) {
        if (!((*c >= '0' && *c <= '9') || *c == '.')) {
            return 0;
        }
    }
    return 1;
}

/* The only files served, each under the page directory (-d). A table, not
 * a path from the request, so no request can read anything else. */
static const struct {
    const char *url, *file, *type;
    int cacheable;
} g_files[] = {
    { "/",                 "hmi.html",          "text/html; charset=utf-8", 0 },
    { "/index.html",       "hmi.html",          "text/html; charset=utf-8", 0 },
    { "/hmi.html",         "hmi.html",          "text/html; charset=utf-8", 0 },
    { "/plant3d.html",     "plant3d.html",      "text/html; charset=utf-8", 0 },
    { "/hmi/plant3d.js",   "hmi/plant3d.js",    "text/javascript",          1 },
    { "/hmi/conveyor.glb", "hmi/conveyor.glb",  "model/gltf-binary",        1 },
};

void hmi_parse_request(const char *req, hmi_request_t *r)
{
    memset(r, 0, sizeof *r);
    r->route = HMI_BAD;

    char method[8], target[128];
    if (sscanf(req, "%7s %127s HTTP/1.%*d", method, target) != 2) {
        return;
    }
    if (!host_ok(req)) {
        r->route = HMI_FORBIDDEN;
        return;
    }
    int get = strcmp(method, "GET") == 0;
    int post = strcmp(method, "POST") == 0;

    char *query = strchr(target, '?');
    if (query != NULL) {
        *query++ = '\0';
    }

    for (size_t i = 0; i < sizeof g_files / sizeof g_files[0]; i++) {
        if (strcmp(target, g_files[i].url) == 0) {
            r->route = get ? HMI_PAGE : HMI_METHOD;
            r->file = g_files[i].file;
            r->type = g_files[i].type;
            r->cacheable = g_files[i].cacheable;
            return;
        }
    }
    if (strcmp(target, "/api/state") == 0) {
        r->route = get ? HMI_STATE : HMI_METHOD;
    } else if (strcmp(target, "/api/jitter") == 0) {
        r->route = get ? HMI_JITTER : HMI_METHOD;
        if (query != NULL && strncmp(query, "since=", 6) == 0) {
            r->since = strtoull(query + 6, NULL, 10);
        }
    } else if (strncmp(target, "/api/cmd/", 9) == 0) {
        const char *name = target + 9;
        size_t len = strlen(name);
        if (len >= sizeof r->cmd || hmi_button(name) == NULL) {
            r->route = HMI_NOT_FOUND;
        } else {
            /* A command changes the plant: only on POST, never on a GET
             * that a browser might prefetch, and only with the X-HMI
             * header. A page on another site can make the browser send a
             * plain POST here, but not one with a custom header (that
             * needs a CORS preflight this server never allows). */
            char xhmi[8];
            if (!post) {
                r->route = HMI_METHOD;
            } else if (!header(req, "X-HMI", xhmi, sizeof xhmi) || strcmp(xhmi, "1") != 0) {
                r->route = HMI_FORBIDDEN;
            } else {
                r->route = HMI_CMD;
            }
            memcpy(r->cmd, name, len + 1);
        }
    } else {
        r->route = HMI_NOT_FOUND;
    }
}

static const hmi_button_t g_buttons[] = {
    /* Pushbuttons act like the ones in the field, through input forcing.
     * plc-iomgr ends a momentary press itself after 500 ms, so it cannot
     * stay pressed if the HMI dies or stalls. */
    { "start",       "force di 0 on for 500",  HMI_SIG_NONE,  0 },
    { "stop",        "force di 1 off for 500", HMI_SIG_NONE,  0 },
    /* Latched until reset. A real e-stop is hard-wired, never only an HMI
     * button; this one is for the demo, so it is a test tool like the
     * faults: anyone who can reach the page must not trip or reset it. */
    { "estop",       "force di 2 off",         HMI_SIG_NONE,  1 },
    { "estop_reset", "release di 2",           HMI_SIG_NONE,  1 },
    { "jam",         NULL,                     HMI_SIG_JAM,   1 },
    { "motor",       NULL,                     HMI_SIG_MOTOR, 1 },
    { "motor2",      NULL,                     HMI_SIG_MOTOR2, 1 },
};

const hmi_button_t *hmi_button(const char *name)
{
    for (size_t i = 0; i < sizeof g_buttons / sizeof g_buttons[0]; i++) {
        if (strcmp(g_buttons[i].name, name) == 0) {
            return &g_buttons[i];
        }
    }
    return NULL;
}

const char *hmi_cmd_refusal(const hmi_button_t *b, int test_mode)
{
    if (b->test_only && !test_mode) {
        return "{\"ok\":false,\"error\":\"a simulation and test function: plc-hmi runs without -T\"}";
    }
    return NULL;
}

/* Appending writer that remembers if it ran out of room. */
typedef struct {
    char  *buf;
    size_t len;
    size_t used;
    int    full;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    if (o->full) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->buf + o->used, o->len - o->used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->len - o->used) {
        o->full = 1;
        return;
    }
    o->used += (size_t)n;
}

static const char *b(uint32_t v)
{
    return v ? "true" : "false";
}

/* prefix, then v with prec decimals, or null: JSON has no NaN or Infinity,
 * and the page's JSON.parse would fail on the whole answer. */
static void put_num(out_t *o, const char *prefix, double v, int prec)
{
    if (__builtin_isfinite(v)) {
        put(o, "%s%.*f", prefix, prec, v);
    } else {
        put(o, "%snull", prefix);
    }
}

static void put_io(out_t *o, const hmi_view_t *v)
{
    if (!v->io_ok) {
        put(o, "\"io\":{\"ok\":false}");
        return;
    }
    const plc_io_snapshot_t *s = &v->io;
    put(o, "\"io\":{\"ok\":true,\"state\":\"%s\",\"safe_reason\":\"%s\",\"controller_pid\":%d,"
           "\"field_ok\":%s,\"safe_trips\":%llu,\"di\":%u,\"dq\":%u,\"force_mask\":%u,\"force_val\":%u,\"ai\":[",
        s->st.safe == IO_SAFE_NONE ? "RUN" : "SAFE", io_safe_reason_name((io_safe_reason_t)s->st.safe),
        (int)s->st.controller_pid, b(s->st.field_ok), (unsigned long long)s->st.safe_trips,
        (unsigned)s->in.di, (unsigned)s->out.dq, (unsigned)s->force_mask, (unsigned)s->force_val);
    for (int i = 0; i < PLC_NUM_AI; i++) {
        put(o, "%s%d", i ? "," : "", s->in.ai[i]);
    }
    put(o, "]}");

    /* The PLC program reports its state in the analog outputs. */
    if (s->st.safe == IO_SAFE_NONE) {
        put(o, ",\"plc\":{\"ok\":true,\"state\":\"%s\",\"fault\":\"%s\"}",
            conv_state_name((conv_state_t)s->ctrl_out.aq[AQ_STATE]),
            conv_fault_name((conv_fault_t)s->ctrl_out.aq[AQ_FAULT]));
    } else {
        put(o, ",\"plc\":{\"ok\":false}");
    }
}

static void put_sim(out_t *o, const hmi_view_t *v)
{
    if (!v->sim_ok) {
        put(o, ",\"sim\":{\"ok\":false}");
        return;
    }
    const plc_sim_shm_t *s = &v->sim;
    put(o, ",\"sim\":{\"ok\":true,\"pid\":%d", (int)s->pid);
    put_num(o, ",\"t\":", s->t_s, 2);
    put_num(o, ",\"belt\":", s->belt_len_m, 3);
    put_num(o, ",\"tote\":", s->tote_len_m, 3);
    put_num(o, ",\"pe_in\":", s->pe_in_m, 3);
    put_num(o, ",\"pe_out\":", s->pe_out_m, 3);
    put_num(o, ",\"speed\":", s->speed_mps, 3);
    put(o, ",\"totes\":[");
    int n = s->ntotes < 0 ? 0 : s->ntotes > PLC_SHM_TOTES ? PLC_SHM_TOTES : s->ntotes;
    for (int i = 0; i < n; i++) {
        put_num(o, i ? "," : "", s->tote_m[i], 3);
    }
    put(o, "],\"queue\":%d,\"delivered\":%u,\"motor\":%s,\"release\":%s,\"ds_ready\":%s,"
           "\"jammed\":%s,\"motor_broken\":%s,\"io\":%s",
        (int)s->queue, (unsigned)s->delivered, b(s->motor_on), b(s->release_on), b(s->ds_ready),
        b(s->jammed), b(s->motor_broken), b(s->io_connected));
    put_num(o, ",\"speed2\":", s->speed2_mps, 3);
    put(o, ",\"motor2\":%s,\"motor2_broken\":%s}", b(s->motor2_on), b(s->motor2_broken));
}

static void put_scan(out_t *o, const hmi_view_t *v)
{
    if (!v->scan_ok) {
        put(o, ",\"scan\":{\"ok\":false}");
        return;
    }
    const plc_scan_shm_t *s = &v->scan;
    const plc_jitter_summary_t *w = &s->window;
    put(o, ",\"scan\":{\"ok\":true,\"pid\":%d,\"period_us\":%u,\"priority\":%d,\"first_scan_s\":%.3f,\"scans\":%llu,"
           "\"window\":{\"s\":%u,\"scans\":%u,\"min_us\":%.1f,\"max_us\":%.1f,\"mean_us\":%.1f,"
           "\"sd_us\":%.1f,\"late\":%u,\"missed\":%u,\"io_avg_us\":%.1f,\"io_max_us\":%.1f}}",
        (int)s->pid, (unsigned)s->period_us, (int)s->priority, s->first_scan_ms / 1000.0,
        (unsigned long long)s->scans,
        (unsigned)s->report_s, (unsigned)w->scans, w->min_ns / 1000.0, w->max_ns / 1000.0,
        w->mean_ns / 1000.0, w->sd_ns / 1000.0, (unsigned)w->late, (unsigned)w->missed,
        w->io_avg_ns / 1000.0, w->io_max_ns / 1000.0);
}

int hmi_state_json(const hmi_view_t *v, char *buf, size_t len)
{
    out_t o = { buf, len, 0, len == 0 };
    put(&o, "{");
    put_io(&o, v);
    put_sim(&o, v);
    put_scan(&o, v);
    put(&o, ",\"uptime_s\":%.3f,\"test_mode\":%s}", v->uptime_ms / 1000.0, b((uint32_t)v->test_mode));
    return o.full ? -1 : (int)o.used;
}

int hmi_jitter_json(uint64_t next, uint32_t period_us, int32_t pid, const int32_t *dev_ns, size_t n,
                    char *buf, size_t len)
{
    out_t o = { buf, len, 0, len == 0 };
    put(&o, "{\"next\":%llu,\"period_us\":%u,\"pid\":%d,\"us\":[", (unsigned long long)next,
        (unsigned)period_us, (int)pid);
    for (size_t i = 0; i < n; i++) {
        put(&o, "%s%.1f", i ? "," : "", dev_ns[i] / 1000.0);
    }
    put(&o, "]}");
    return o.full ? -1 : (int)o.used;
}
