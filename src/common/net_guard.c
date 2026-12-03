#include <stdio.h>
#include <string.h>

#include "net_guard.h"

/* Up to 3 decimal digits, 0..255; no sign, no leading zeros that might be
 * read as octal elsewhere. Advances *p past it. */
static int octet(const char **p, uint32_t *v)
{
    const char *s = *p;
    if (*s < '0' || *s > '9' || (s[0] == '0' && s[1] >= '0' && s[1] <= '9')) {
        return -1;
    }
    uint32_t n = 0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') {
        if (++digits > 3) {
            return -1;
        }
        n = n * 10 + (uint32_t)(*s++ - '0');
    }
    if (n > 255) {
        return -1;
    }
    *v = n;
    *p = s;
    return 0;
}

static uint32_t prefix_mask(int bits)
{
    return bits == 0 ? 0 : 0xFFFFFFFFu << (32 - bits);   /* a shift by 32 is undefined */
}

int ng_allow_add(ng_allow_t *a, const char *spec)
{
    if (a->n >= NG_ALLOW_MAX) {
        return -1;
    }
    const char *p = spec;
    uint32_t addr = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t o;
        if (octet(&p, &o) != 0 || (i < 3 && *p++ != '.')) {
            return -1;
        }
        addr = addr << 8 | o;
    }
    int bits = 32;
    if (*p == '/') {
        p++;
        if (*p < '0' || *p > '9') {
            return -1;
        }
        bits = 0;
        for (int digits = 0; *p >= '0' && *p <= '9'; digits++) {
            if (digits == 2) {
                return -1;
            }
            bits = bits * 10 + (*p++ - '0');
        }
        if (bits > 32) {
            return -1;
        }
    }
    if (*p != '\0') {
        return -1;
    }
    ng_net_t *n = &a->net[a->n++];
    n->mask = prefix_mask(bits);
    n->net = addr & n->mask;
    n->bits = bits;
    return 0;
}

int ng_allowed(const ng_allow_t *a, uint32_t addr)
{
    if (a->n == 0) {
        return 1;
    }
    for (int i = 0; i < a->n; i++) {
        if ((addr & a->net[i].mask) == a->net[i].net) {
            return 1;
        }
    }
    return 0;
}

void ng_format_net(char *buf, size_t len, const ng_net_t *n)
{
    snprintf(buf, len, "%u.%u.%u.%u/%d", (unsigned)(n->net >> 24), (unsigned)(n->net >> 16) & 255u,
             (unsigned)(n->net >> 8) & 255u, (unsigned)n->net & 255u, n->bits);
}

void ng_format_peer(char *buf, size_t len, uint32_t addr, uint16_t port)
{
    snprintf(buf, len, "%u.%u.%u.%u:%u", (unsigned)(addr >> 24), (unsigned)(addr >> 16) & 255u,
             (unsigned)(addr >> 8) & 255u, (unsigned)addr & 255u, (unsigned)port);
}

int ng_conn_take(ng_conns_t *c, uint32_t addr, int max_total, int max_per_ip)
{
    if (max_total > NG_CONN_MAX) {
        max_total = NG_CONN_MAX;
    }
    if (c->total >= max_total) {
        return NG_FULL;
    }
    int found = -1, free_slot = -1;
    for (int i = 0; i < NG_CONN_MAX; i++) {
        if (c->slot[i].n > 0 && c->slot[i].addr == addr) {
            found = i;
            break;
        }
        if (c->slot[i].n == 0 && free_slot == -1) {
            free_slot = i;
        }
    }
    if (found != -1 && c->slot[found].n >= max_per_ip && 2 * c->total >= max_total) {
        return NG_PER_IP;
    }
    if (found == -1) {
        /* total < NG_CONN_MAX, so there is a free slot */
        found = free_slot;
        c->slot[found].addr = addr;
        c->slot[found].n = 0;
    }
    c->slot[found].n++;
    c->total++;
    return NG_OK;
}

void ng_conn_give(ng_conns_t *c, uint32_t addr)
{
    for (int i = 0; i < NG_CONN_MAX; i++) {
        if (c->slot[i].n > 0 && c->slot[i].addr == addr) {
            c->slot[i].n--;
            c->total--;
            return;
        }
    }
}

/* Start a new window if this one is over; the count it held back, once. */
static unsigned roll(ng_ratelimit_t *r, uint64_t now_ms)
{
    if (now_ms - r->start_ms < NG_LOG_WINDOW_MS) {
        return 0;
    }
    unsigned held = r->held;
    r->start_ms = now_ms;
    r->lines = 0;
    r->held = 0;
    return held;
}

int ng_log_ok(ng_ratelimit_t *r, uint64_t now_ms, unsigned *held)
{
    *held = roll(r, now_ms);
    if (r->lines < NG_LOG_LINES) {
        r->lines++;
        return 1;
    }
    r->held++;
    return 0;
}

unsigned ng_log_held(ng_ratelimit_t *r, uint64_t now_ms)
{
    return r->held > 0 ? roll(r, now_ms) : 0;
}
