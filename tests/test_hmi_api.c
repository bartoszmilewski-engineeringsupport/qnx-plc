/* Host unit tests for the web HMI's protocol. */
#include <string.h>

#include "check.h"
#include "conveyor_io.h"
#include "conveyor_prog.h"
#include "hmi_api.h"

static hmi_request_t parse(const char *req)
{
    hmi_request_t r;
    hmi_parse_request(req, &r);
    return r;
}

static void test_routes(void)
{
    CHECK(parse("GET / HTTP/1.1\r\nHost: 192.168.122.118:8080\r\n\r\n").route == HMI_PAGE);
    CHECK(parse("GET /index.html HTTP/1.0\r\n\r\n").route == HMI_PAGE);
    hmi_request_t f = parse("GET / HTTP/1.0\r\n\r\n");
    CHECK(f.file != NULL && strcmp(f.file, "hmi.html") == 0 && !f.cacheable);
    f = parse("GET /plant3d.html?x=1 HTTP/1.0\r\n\r\n");
    CHECK(f.route == HMI_PAGE && strcmp(f.file, "plant3d.html") == 0);
    f = parse("GET /hmi/conveyor.glb HTTP/1.1\r\n\r\n");
    CHECK(f.route == HMI_PAGE && strcmp(f.type, "model/gltf-binary") == 0 && f.cacheable);
    CHECK(parse("POST /hmi/plant3d.js HTTP/1.1\r\n\r\n").route == HMI_METHOD);
    CHECK(parse("GET /hmi/../hmi.html HTTP/1.1\r\n").route == HMI_NOT_FOUND);
    CHECK(parse("GET /hmi/ HTTP/1.1\r\n").route == HMI_NOT_FOUND);
    CHECK(parse("GET /hmi/three.js HTTP/1.1\r\n").route == HMI_NOT_FOUND);
    CHECK(parse("GET /api/state HTTP/1.1\r\n").file == NULL);
    CHECK(parse("GET /api/state HTTP/1.1\r\n").route == HMI_STATE);
    CHECK(parse("GET /favicon.ico HTTP/1.1\r\n").route == HMI_NOT_FOUND);
    CHECK(parse("GET /../etc/passwd HTTP/1.1\r\n").route == HMI_NOT_FOUND);
    CHECK(parse("garbage").route == HMI_BAD);
    CHECK(parse("").route == HMI_BAD);
    CHECK(parse("POST /api/state HTTP/1.1\r\n").route == HMI_METHOD);

    hmi_request_t r = parse("GET /api/jitter?since=12345 HTTP/1.1\r\n");
    CHECK(r.route == HMI_JITTER);
    CHECK(r.since == 12345);
    CHECK(parse("GET /api/jitter HTTP/1.1\r\n").since == 0);
}

static void test_commands_need_post_and_header(void)
{
    hmi_request_t r = parse("POST /api/cmd/start HTTP/1.1\r\nHost: 192.168.122.118:8080\r\n"
                            "x-hmi: 1\r\nContent-Length: 0\r\n\r\n");
    CHECK(r.route == HMI_CMD);
    CHECK(strcmp(r.cmd, "start") == 0);
    /* What a page on another site can make a browser send: no custom header. */
    CHECK(parse("POST /api/cmd/start HTTP/1.1\r\nHost: 10.0.0.5\r\nContent-Type: text/plain\r\n\r\n").route
          == HMI_FORBIDDEN);
    CHECK(parse("POST /api/cmd/start HTTP/1.1\r\nX-HMI: 0\r\n\r\n").route == HMI_FORBIDDEN);
    /* A header after the blank line is body, not a header. */
    CHECK(parse("POST /api/cmd/start HTTP/1.1\r\n\r\nX-HMI: 1\r\n").route == HMI_FORBIDDEN);
    CHECK(parse("GET /api/cmd/start HTTP/1.1\r\nX-HMI: 1\r\n\r\n").route == HMI_METHOD);
    CHECK(parse("POST /api/cmd/launch HTTP/1.1\r\nX-HMI: 1\r\n\r\n").route == HMI_NOT_FOUND);
}

static void test_host_must_be_an_address(void)
{
    CHECK(parse("GET /api/state HTTP/1.1\r\nHost: localhost:8080\r\n\r\n").route == HMI_STATE);
    CHECK(parse("GET /api/state HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").route == HMI_STATE);
    CHECK(parse("GET /api/state HTTP/1.1\r\nhost: [::1]:8080\r\n\r\n").route == HMI_STATE);
    CHECK(parse("GET /api/state HTTP/1.0\r\n\r\n").route == HMI_STATE);
    /* DNS rebinding: a name that an outside site controls. */
    CHECK(parse("GET /api/state HTTP/1.1\r\nHost: evil.example:8080\r\n\r\n").route == HMI_FORBIDDEN);
    CHECK(parse("GET / HTTP/1.1\r\nHost: 1.2.3.4.evil.example\r\n\r\n").route == HMI_FORBIDDEN);
    CHECK(parse("GET / HTTP/1.1\r\nHost: \r\n\r\n").route == HMI_FORBIDDEN);
}

static void test_buttons(void)
{
    const hmi_button_t *start = hmi_button("start");
    CHECK(start != NULL);
    /* Momentary: plc-iomgr ends it, even if the HMI dies. */
    CHECK(start != NULL && strcmp(start->press, "force di 0 on for 500") == 0);

    const hmi_button_t *stop = hmi_button("stop");
    CHECK(stop != NULL && strcmp(stop->press, "force di 1 off for 500") == 0);   /* NC contact opens */

    const hmi_button_t *estop = hmi_button("estop");
    CHECK(estop != NULL && strcmp(estop->press, "force di 2 off") == 0);         /* latched */
    CHECK(hmi_button("jam") != NULL && hmi_button("jam")->signal == HMI_SIG_JAM);
    CHECK(hmi_button("motor") != NULL && hmi_button("motor")->signal == HMI_SIG_MOTOR);
    CHECK(hmi_button("") == NULL);
}

static void test_state_json(void)
{
    hmi_view_t v;
    memset(&v, 0, sizeof v);
    char buf[4096];

    int n = hmi_state_json(&v, buf, sizeof buf);
    CHECK(n > 0);
    CHECK(strstr(buf, "\"io\":{\"ok\":false}") != NULL);
    CHECK(strstr(buf, "\"sim\":{\"ok\":false}") != NULL);
    CHECK(strstr(buf, "\"scan\":{\"ok\":false}") != NULL);
    CHECK(strstr(buf, "\"uptime_s\":0.000}") != NULL);

    v.io_ok = 1;
    v.io.st.safe = 0;
    v.io.st.controller_pid = 77;
    v.io.st.field_ok = 1;
    v.io.in.di = PLC_BIT(DI_STOP_PB_NC) | PLC_BIT(DI_ESTOP_NC);
    v.io.out.dq = PLC_BIT(DQ_MOTOR_RUN);
    v.io.ctrl_out.aq[AQ_STATE] = CONV_FAULT;
    v.io.ctrl_out.aq[AQ_FAULT] = CONV_FAULT_JAM_OUT;
    v.sim_ok = 1;
    v.sim.ntotes = 2;
    v.sim.tote_m[0] = 2.5f;
    v.sim.tote_m[1] = 1.25f;
    v.sim.delivered = 9;
    v.scan_ok = 1;
    v.scan.period_us = 10000;
    v.scan.window.max_ns = 123400;

    n = hmi_state_json(&v, buf, sizeof buf);
    CHECK(n > 0 && (size_t)n == strlen(buf));
    CHECK(strstr(buf, "\"state\":\"RUN\"") != NULL);
    CHECK(strstr(buf, "\"controller_pid\":77") != NULL);
    CHECK(strstr(buf, "\"di\":6") != NULL);
    CHECK(strstr(buf, "\"dq\":1") != NULL);
    CHECK(strstr(buf, "\"plc\":{\"ok\":true,\"state\":\"FAULT\",\"fault\":\"jam at outfeed\"}") != NULL);
    CHECK(strstr(buf, "\"totes\":[2.500,1.250]") != NULL);
    CHECK(strstr(buf, "\"delivered\":9") != NULL);
    CHECK(strstr(buf, "\"max_us\":123.4") != NULL);

    /* Safe: the PLC's analog outputs mean nothing. */
    v.io.st.safe = 2;
    hmi_state_json(&v, buf, sizeof buf);
    CHECK(strstr(buf, "\"state\":\"SAFE\"") != NULL);
    CHECK(strstr(buf, "\"plc\":{\"ok\":false}") != NULL);

    /* Garbage counts cannot run past the array. */
    v.sim.ntotes = 1000;
    CHECK(hmi_state_json(&v, buf, sizeof buf) > 0);
    v.sim.ntotes = -5;
    CHECK(hmi_state_json(&v, buf, sizeof buf) > 0);

    CHECK(hmi_state_json(&v, buf, 20) == -1);
    CHECK(hmi_state_json(&v, buf, 0) == -1);
}

static void test_jitter_json(void)
{
    char buf[256];
    int32_t dev[3] = { 1500, -250, 0 };
    int n = hmi_jitter_json(42, 10000, 7, dev, 3, buf, sizeof buf);
    CHECK(n > 0);
    CHECK(strcmp(buf, "{\"next\":42,\"period_us\":10000,\"pid\":7,\"us\":[1.5,-0.2,0.0]}") == 0 ||
          strcmp(buf, "{\"next\":42,\"period_us\":10000,\"pid\":7,\"us\":[1.5,-0.3,0.0]}") == 0);
    CHECK(hmi_jitter_json(0, 10000, 7, dev, 0, buf, sizeof buf) > 0);
    CHECK(strcmp(buf, "{\"next\":0,\"period_us\":10000,\"pid\":7,\"us\":[]}") == 0);
    CHECK(hmi_jitter_json(0, 10000, 7, dev, 3, buf, 10) == -1);
}

int main(void)
{
    test_routes();
    test_commands_need_post_and_header();
    test_host_must_be_an_address();
    test_buttons();
    test_state_json();
    test_jitter_json();
    return check_summary("hmi_api");
}
