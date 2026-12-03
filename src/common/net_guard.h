/* Guards for the two network servers, plc-hmi and plc-modbus: which client
 * addresses may connect (-A), how many connections one address may hold,
 * and a rate limit for connection log lines. Pure C with no OS calls, so it
 * is unit-tested on the host. Addresses are IPv4 in host byte order.
 */
#ifndef QNXPLC_NET_GUARD_H
#define QNXPLC_NET_GUARD_H

#include <stddef.h>
#include <stdint.h>

/* -A addr/prefix, repeatable. */
#define NG_ALLOW_MAX 8

typedef struct {
    uint32_t net;       /* host bits cleared */
    uint32_t mask;
    int      bits;      /* prefix length, 0..32 */
} ng_net_t;

typedef struct {
    int      n;
    ng_net_t net[NG_ALLOW_MAX];
} ng_allow_t;

/* Add "a.b.c.d/len" or "a.b.c.d" (one host). 0, or -1 if malformed or full. */
int ng_allow_add(ng_allow_t *a, const char *spec);

/* 1 if addr may connect. An empty list allows everyone (a development run). */
int ng_allowed(const ng_allow_t *a, uint32_t addr);

/* "a.b.c.d/len" and "a.b.c.d:port", for the log. */
void ng_format_net(char *buf, size_t len, const ng_net_t *n);
void ng_format_peer(char *buf, size_t len, uint32_t addr, uint16_t port);

/* Open connections, per client address. */
#define NG_CONN_MAX 64

typedef struct {
    int total;
    struct {
        uint32_t addr;
        int      n;       /* 0 = slot free */
    } slot[NG_CONN_MAX];
} ng_conns_t;

enum { NG_OK = 0, NG_FULL, NG_PER_IP };

/* Count one more connection from addr. NG_FULL if max_total are open
 * (max_total <= NG_CONN_MAX); NG_PER_IP if addr already holds max_per_ip and
 * at least half of max_total are taken. Below half, one address may hold
 * more: a browser opens up to 6 at once, and every browser behind a NAT
 * comes from one address. */
int ng_conn_take(ng_conns_t *c, uint32_t addr, int max_total, int max_per_ip);

/* The connection from addr has closed. */
void ng_conn_give(ng_conns_t *c, uint32_t addr);

/* At most NG_LOG_LINES connection log lines per NG_LOG_WINDOW_MS, so a
 * client that connects in a loop cannot flood the log. */
#define NG_LOG_LINES     20
#define NG_LOG_WINDOW_MS 10000

typedef struct {
    uint64_t start_ms;
    unsigned lines;
    unsigned held;     /* lines not printed in this window */
} ng_ratelimit_t;

/* 1 if one more line may be printed now. *held gets the number of lines
 * held back in the window that just ended (print that first), else 0. */
int ng_log_ok(ng_ratelimit_t *r, uint64_t now_ms, unsigned *held);

/* For a periodic check: the lines held back in a window that has ended, or
 * 0; each count is reported once. */
unsigned ng_log_held(ng_ratelimit_t *r, uint64_t now_ms);

#endif
