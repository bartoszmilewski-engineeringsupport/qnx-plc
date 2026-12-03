/* Who may do what to the PLC I/O: see plc_access.h. */
#include "plc_access.h"

#include <stdlib.h>
#include <string.h>

#include "conveyor_io.h"

const char *plc_perm_name(plc_perm_t p)
{
    static const char *const names[PLC_PERM_COUNT] = { "control", "field", "force", "operate", "read", "estop" };
    return (unsigned)p < PLC_PERM_COUNT ? names[p] : "?";
}

plc_perm_t plc_cmd_perm(const char *line)
{
    char copy[128];
    char *tok[7];
    int n = 0;

    if (strlen(line) >= sizeof copy) {
        return PLC_PERM_FORCE;
    }
    strcpy(copy, line);
    char *hash = strchr(copy, '#');
    if (hash) {
        *hash = '\0';
    }
    char *save = NULL;
    for (char *t = strtok_r(copy, " \t\r\n", &save); t && n < 7; t = strtok_r(NULL, " \t\r\n", &save)) {
        tok[n++] = t;
    }
    /* The simulated e-stop, exactly as the HMI sends it: pressed (the
     * normally closed DI2 forced off, latched) and reset (released). Only
     * the safe direction: DI2 on, the bypass, needs FORCE. */
    _Static_assert(DI_ESTOP_NC == 2, "update the e-stop bit below");
    if (n == 4 && strcmp(tok[0], "force") == 0 && strcmp(tok[1], "di") == 0 &&
        strcmp(tok[2], "2") == 0 && strcmp(tok[3], "off") == 0) {
        return PLC_PERM_ESTOP;
    }
    if (n == 3 && strcmp(tok[0], "release") == 0 && strcmp(tok[1], "di") == 0 && strcmp(tok[2], "2") == 0) {
        return PLC_PERM_ESTOP;
    }
    if (n != 6 || strcmp(tok[0], "force") != 0 || strcmp(tok[1], "di") != 0 || strcmp(tok[4], "for") != 0) {
        return PLC_PERM_FORCE;
    }
    char *end = NULL;
    unsigned long ms = strtoul(tok[5], &end, 10);
    if (end == tok[5] || *end != '\0' || ms < 1 || ms > PLC_OPERATE_MAX_MS) {
        return PLC_PERM_FORCE;
    }
    /* Exactly the buttons, spelled the way the HMI and Modbus send them:
     * START pressed (DI0 on), STOP pressed (normally closed DI1 off). Any
     * other spelling ("00", "1") needs FORCE. */
    _Static_assert(DI_START_PB == 0 && DI_STOP_PB_NC == 1, "update the button bits below");
    if (strcmp(tok[2], "0") == 0 && strcmp(tok[3], "on") == 0) {
        return PLC_PERM_OPERATE;
    }
    if (strcmp(tok[2], "1") == 0 && strcmp(tok[3], "off") == 0) {
        return PLC_PERM_OPERATE;
    }
    return PLC_PERM_FORCE;
}

/* uids 600..604 are kept for the PLC. plc-hmi shares plc-sim's user so its
 * fault-injection buttons (jam, motor) can signal the simulator; it has its
 * own group and type. */
static const plc_ident_t g_idents[] = {
    { "plc-iomgr",  "plc_iomgr_t",  0,   0   },   /* attaches /dev/plc/io, then -U 600:600 */
    { "plc-scan",   "plc_scan_t",   601, 601 },
    { "plc-sim",    "plc_sim_t",    602, 602 },
    { "plc-hmi",    "plc_hmi_t",    602, 603 },
    { "plc-modbus", "plc_modbus_t", 0,   0   },   /* binds port 502, then -U 604:604 */
};

static int parse_id(const char *s, char stop, const char **rest, uint32_t *id)
{
    char *end = NULL;
    if (*s < '0' || *s > '9') {
        return -1;
    }
    unsigned long v = strtoul(s, &end, 10);
    if (*end != stop || v < 1 || v > 65534) {
        return -1;
    }
    *id = (uint32_t)v;
    *rest = end;
    return 0;
}

int plc_parse_ids(const char *s, uint32_t *uid, uint32_t *gid)
{
    const char *rest = NULL;
    uint32_t u, g;
    if (parse_id(s, ':', &rest, &u) != 0 || parse_id(rest + 1, '\0', &rest, &g) != 0) {
        return -1;
    }
    *uid = u;
    *gid = g;
    return 0;
}

const plc_ident_t *plc_ident(const char *prog)
{
    for (size_t i = 0; i < sizeof g_idents / sizeof g_idents[0]; i++) {
        if (strcmp(g_idents[i].prog, prog) == 0) {
            return &g_idents[i];
        }
    }
    return NULL;
}
