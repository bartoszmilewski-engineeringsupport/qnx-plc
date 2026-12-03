/* Host unit tests for the network guards of plc-hmi and plc-modbus. */
#include <string.h>

#include "check.h"
#include "net_guard.h"

#define IP(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static void test_allow_parse(void)
{
    ng_allow_t a;
    memset(&a, 0, sizeof a);
    CHECK(ng_allow_add(&a, "192.168.122.0/24") == 0);
    CHECK(a.n == 1 && a.net[0].net == IP(192, 168, 122, 0) && a.net[0].bits == 24);
    CHECK(ng_allow_add(&a, "10.1.2.3") == 0);                 /* one host */
    CHECK(a.n == 2 && a.net[1].bits == 32);
    CHECK(ng_allow_add(&a, "172.16.5.9/12") == 0);            /* host bits are dropped */
    CHECK(a.net[2].net == IP(172, 16, 0, 0));
    CHECK(ng_allow_add(&a, "0.0.0.0/0") == 0);
    CHECK(a.n == 4);

    /* Malformed: nothing is added. */
    const char *bad[] = { "", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1.2.3.4/33", "1.2.3.4/", "1.2.3.4/-1",
                          "a.b.c.d", "1.2.3.4 ", " 1.2.3.4", "1..3.4", "1.2.3.4/24x", "01234.1.1.1",
                          "1.2.3.4/1000", "+1.2.3.4", "1.2.3.-4" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(ng_allow_add(&a, bad[i]) == -1);
    }
    CHECK(a.n == 4);

    /* Full. */
    for (int i = a.n; i < NG_ALLOW_MAX; i++) {
        CHECK(ng_allow_add(&a, "10.0.0.1") == 0);
    }
    CHECK(ng_allow_add(&a, "10.0.0.2") == -1);
    CHECK(a.n == NG_ALLOW_MAX);
}

static void test_allow_match(void)
{
    ng_allow_t a;
    memset(&a, 0, sizeof a);
    /* No list: a development run, everyone may connect. */
    CHECK(ng_allowed(&a, IP(8, 8, 8, 8)));

    ng_allow_add(&a, "192.168.122.0/24");
    CHECK(ng_allowed(&a, IP(192, 168, 122, 1)));
    CHECK(ng_allowed(&a, IP(192, 168, 122, 255)));
    CHECK(!ng_allowed(&a, IP(192, 168, 123, 1)));
    CHECK(!ng_allowed(&a, IP(127, 0, 0, 1)));                /* loopback only if listed */
    CHECK(!ng_allowed(&a, IP(10, 0, 0, 1)));

    ng_allow_add(&a, "10.9.8.7");
    CHECK(ng_allowed(&a, IP(10, 9, 8, 7)));
    CHECK(!ng_allowed(&a, IP(10, 9, 8, 6)));

    ng_allow_t all;
    memset(&all, 0, sizeof all);
    ng_allow_add(&all, "0.0.0.0/0");
    CHECK(ng_allowed(&all, IP(1, 2, 3, 4)) && ng_allowed(&all, 0xFFFFFFFFu));

    char buf[24];
    ng_format_net(buf, sizeof buf, &a.net[0]);
    CHECK(strcmp(buf, "192.168.122.0/24") == 0);
    ng_format_peer(buf, sizeof buf, IP(192, 168, 122, 1), 51234);
    CHECK(strcmp(buf, "192.168.122.1:51234") == 0);
}

static void test_conn_caps(void)
{
    ng_conns_t c;
    memset(&c, 0, sizeof c);
    uint32_t x = IP(10, 0, 0, 1), y = IP(10, 0, 0, 2);

    /* While the server is less than half full, one address may use more
     * than its share: a browser opens up to 6 connections at once. */
    for (int i = 0; i < 8; i++) {
        CHECK(ng_conn_take(&c, x, 16, 4) == NG_OK);
    }
    CHECK(c.total == 8);
    /* From half full on, an address holding 4 or more gets no more... */
    CHECK(ng_conn_take(&c, x, 16, 4) == NG_PER_IP);
    /* ...but the others still get in, up to the total. */
    for (int i = 0; i < 4; i++) {
        CHECK(ng_conn_take(&c, y, 16, 4) == NG_OK);
    }
    CHECK(ng_conn_take(&c, y, 16, 4) == NG_PER_IP);
    for (int i = 0; i < 4; i++) {
        CHECK(ng_conn_take(&c, IP(10, 0, 1, i), 16, 4) == NG_OK);
    }
    CHECK(c.total == 16);
    CHECK(ng_conn_take(&c, IP(10, 0, 2, 1), 16, 4) == NG_FULL);

    /* Giving back frees the slot. */
    ng_conn_give(&c, IP(10, 0, 1, 0));
    CHECK(c.total == 15);
    CHECK(ng_conn_take(&c, IP(10, 0, 2, 1), 16, 4) == NG_OK);
    for (int i = 0; i < 8; i++) {
        ng_conn_give(&c, x);
    }
    CHECK(ng_conn_take(&c, x, 16, 4) == NG_OK);
    ng_conn_give(&c, IP(99, 0, 0, 1));                          /* unknown: ignored */
    CHECK(c.total == 9);

    /* Empty again: every slot is reusable. */
    memset(&c, 0, sizeof c);
    for (int i = 0; i < NG_CONN_MAX; i++) {
        CHECK(ng_conn_take(&c, IP(10, 1, 0, i), NG_CONN_MAX, 1) == NG_OK);
    }
    CHECK(ng_conn_take(&c, IP(10, 1, 1, 0), NG_CONN_MAX, 1) == NG_FULL);
    for (int i = 0; i < NG_CONN_MAX; i++) {
        ng_conn_give(&c, IP(10, 1, 0, i));
    }
    CHECK(c.total == 0);
    CHECK(ng_conn_take(&c, IP(10, 1, 1, 0), NG_CONN_MAX, 1) == NG_OK);
}

static void test_log_rate_limit(void)
{
    ng_ratelimit_t r;
    memset(&r, 0, sizeof r);
    unsigned held = 99;
    uint64_t t = 1000000;
    int printed = 0;
    for (int i = 0; i < NG_LOG_LINES + 15; i++) {
        printed += ng_log_ok(&r, t + (uint64_t)i, &held);
        CHECK(held == 0);
    }
    CHECK(printed == NG_LOG_LINES);
    CHECK(ng_log_held(&r, t + NG_LOG_WINDOW_MS - 1) == 0);    /* window not over yet */

    /* The next window: the count held back comes out once, first. */
    CHECK(ng_log_ok(&r, t + NG_LOG_WINDOW_MS, &held) == 1);
    CHECK(held == 15);
    CHECK(ng_log_ok(&r, t + NG_LOG_WINDOW_MS + 1, &held) == 1 && held == 0);

    /* Or from the periodic check, when no new line comes. */
    for (int i = 0; i < NG_LOG_LINES + 3; i++) {   /* 2 lines already in this window */
        ng_log_ok(&r, t + NG_LOG_WINDOW_MS + 2, &held);
    }
    CHECK(ng_log_held(&r, t + 3 * NG_LOG_WINDOW_MS) == 5);
    CHECK(ng_log_held(&r, t + 5 * NG_LOG_WINDOW_MS) == 0);
}

int main(void)
{
    test_allow_parse();
    test_allow_match();
    test_conn_caps();
    test_log_rate_limit();
    return check_summary("net_guard");
}
