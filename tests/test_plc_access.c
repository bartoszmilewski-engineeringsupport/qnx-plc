/* Host tests for plc_access.c: which permission each I/O command needs. */
#include <string.h>

#include "check.h"
#include "hmi_api.h"
#include "plc_access.h"

static void test_names(void)
{
    CHECK(strcmp(plc_perm_name(PLC_PERM_CONTROL), "control") == 0);
    CHECK(strcmp(plc_perm_name(PLC_PERM_FIELD), "field") == 0);
    CHECK(strcmp(plc_perm_name(PLC_PERM_FORCE), "force") == 0);
    CHECK(strcmp(plc_perm_name(PLC_PERM_OPERATE), "operate") == 0);
    CHECK(strcmp(plc_perm_name(PLC_PERM_READ), "read") == 0);
    CHECK(strcmp(plc_perm_name(PLC_PERM_ESTOP), "estop") == 0);
    CHECK(strcmp(plc_perm_name(PLC_PERM_COUNT), "?") == 0);
}

static void test_operate(void)
{
    /* The START and STOP presses the HMI and Modbus send. */
    CHECK(plc_cmd_perm(hmi_button("start")->press) == PLC_PERM_OPERATE);
    CHECK(plc_cmd_perm(hmi_button("stop")->press) == PLC_PERM_OPERATE);
    CHECK(plc_cmd_perm("force di 0 on for 1") == PLC_PERM_OPERATE);
    CHECK(plc_cmd_perm("force di 1 off for 1000") == PLC_PERM_OPERATE);
    CHECK(plc_cmd_perm("  force\tdi 0 on for 500 # comment\n") == PLC_PERM_OPERATE);
}

static void test_force(void)
{
    /* Held, too long, or another input: a real force. */
    CHECK(plc_cmd_perm("force di 0 on") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 on for 1001") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 on for 0") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 on for 5x") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 on for") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 off for 500") == PLC_PERM_FORCE);   /* holds START released */
    CHECK(plc_cmd_perm("force di 1 on for 500") == PLC_PERM_FORCE);    /* holds STOP not pressed */
    CHECK(plc_cmd_perm("force di 2 on for 500") == PLC_PERM_FORCE);    /* e-stop bypass */
    CHECK(plc_cmd_perm("force di 00 on for 500") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 1 for 500") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 on for 500 extra") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("release all") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("release di 3") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("") == PLC_PERM_FORCE);
    char longline[300];
    memset(longline, 'x', sizeof longline - 1);
    longline[sizeof longline - 1] = '\0';
    CHECK(plc_cmd_perm(longline) == PLC_PERM_FORCE);
}

static void test_estop(void)
{
    /* The HMI's simulated e-stop: press (DI2 off, latched) and reset
     * (release DI2), exactly as the HMI spells them. */
    CHECK(plc_cmd_perm(hmi_button("estop")->press) == PLC_PERM_ESTOP);
    CHECK(plc_cmd_perm(hmi_button("estop_reset")->press) == PLC_PERM_ESTOP);
    CHECK(plc_cmd_perm("force di 2 off") == PLC_PERM_ESTOP);
    CHECK(plc_cmd_perm("release di 2") == PLC_PERM_ESTOP);
    CHECK(plc_cmd_perm(" release\tdi 2 # reset\n") == PLC_PERM_ESTOP);

    /* Anything else on DI2 is a real force: the e-stop bypass above all. */
    CHECK(plc_cmd_perm("force di 2 on") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 2 1") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 2 0") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 02 off") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 2 off for 500") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 2 off extra") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("release di 02") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("release di 2 extra") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 3 off") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("release all") == PLC_PERM_FORCE);
}

static void test_attack_lines_need_force(void)
{
    /* What plc-attack (a hacked plc-modbus, operate + read) tries must need
     * force, which only a maintenance tool holds. */
    CHECK(plc_cmd_perm("force di 2 on") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("force di 0 on") == PLC_PERM_FORCE);
    CHECK(plc_cmd_perm("release all") == PLC_PERM_FORCE);
}

static void test_idents(void)
{
    const plc_ident_t *scan = plc_ident("plc-scan");
    const plc_ident_t *sim = plc_ident("plc-sim");
    const plc_ident_t *hmi = plc_ident("plc-hmi");
    CHECK(scan && strcmp(scan->type, "plc_scan_t") == 0 && scan->uid != 0);
    CHECK(sim && hmi && sim->uid == hmi->uid && sim->gid != hmi->gid);
    CHECK(scan && sim && scan->uid != sim->uid);
    CHECK(plc_ident("plc-iomgr") && plc_ident("plc-iomgr")->uid == 0);
    CHECK(plc_ident("plc-modbus") && plc_ident("plc-modbus")->uid == 0);
    CHECK(plc_ident("plc-super") == NULL);
    CHECK(plc_ident("sh") == NULL);
}

static void test_parse_ids(void)
{
    uint32_t u = 7, g = 7;
    CHECK(plc_parse_ids("600:601", &u, &g) == 0 && u == 600 && g == 601);
    CHECK(plc_parse_ids("1:65534", &u, &g) == 0 && u == 1 && g == 65534);
    u = g = 7;
    CHECK(plc_parse_ids("0:0", &u, &g) == -1 && u == 7 && g == 7);
    CHECK(plc_parse_ids("600:0", &u, &g) == -1);
    CHECK(plc_parse_ids("600", &u, &g) == -1);
    CHECK(plc_parse_ids("600:", &u, &g) == -1);
    CHECK(plc_parse_ids(":600", &u, &g) == -1);
    CHECK(plc_parse_ids("600:601x", &u, &g) == -1);
    CHECK(plc_parse_ids("-1:600", &u, &g) == -1);
    CHECK(plc_parse_ids("65535:600", &u, &g) == -1);
    CHECK(plc_parse_ids("", &u, &g) == -1);
}

int main(void)
{
    test_parse_ids();
    test_names();
    test_operate();
    test_force();
    test_estop();
    test_attack_lines_need_force();
    test_idents();
    return check_summary("plc_access");
}
