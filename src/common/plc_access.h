/* Who may do what to the PLC I/O.
 *
 * plc-iomgr checks every request against a permission of the security policy
 * class "plc_io" (secpol_check_permission), so each process gets only the
 * operations its job needs:
 *
 *   control  claim the outputs and exchange the image each scan   plc-scan
 *   field    write the field inputs, read the outputs             plc-sim
 *   force    force or release any input (maintenance)             none in the boot image
 *   operate  press START or STOP: a short timed force of DI0/DI1   plc-hmi, plc-modbus
 *   estop    press or reset the simulated e-stop: DI2 off, release plc-hmi
 *   read     read the image and its status                         plc-hmi, plc-modbus, plc-super
 *
 * plc-super starts each process as its own security type and user (table
 * below), so a compromised Modbus server can press STOP like any Modbus
 * master, but cannot force an input, take the outputs or kill the PLC; a
 * compromised HMI can press its buttons, but cannot hold an input on.
 *
 * Pure C with no OS calls: unit-tested on the host.
 */
#ifndef QNXPLC_PLC_ACCESS_H
#define QNXPLC_PLC_ACCESS_H

#include <stdint.h>

#define PLC_PERM_CLASS "plc_io"

typedef enum {
    PLC_PERM_CONTROL,
    PLC_PERM_FIELD,
    PLC_PERM_FORCE,
    PLC_PERM_OPERATE,
    PLC_PERM_READ,
    PLC_PERM_ESTOP,
    PLC_PERM_COUNT
} plc_perm_t;

/* The permission's name in the policy, e.g. "operate". */
const char *plc_perm_name(plc_perm_t p);

/* A START or STOP press may last at most this long. */
#define PLC_OPERATE_MAX_MS 1000u

/* The permission one command line written to /dev/plc/io needs: OPERATE for
 * "force di 0 on for MS" (START) or "force di 1 off for MS" (STOP) with
 * MS <= PLC_OPERATE_MAX_MS, ESTOP for "force di 2 off" (e-stop pressed) or
 * "release di 2" (e-stop reset), FORCE for anything else. */
plc_perm_t plc_cmd_perm(const char *line);

/* How plc-super starts a PLC process when it runs them separated (-S). */
typedef struct {
    const char *prog;   /* basename, e.g. "plc-scan" */
    const char *type;   /* security type, e.g. "plc_scan_t" */
    uint32_t    uid;    /* 0 = started as root; it binds or attaches, then drops itself (-U) */
    uint32_t    gid;
} plc_ident_t;

/* The identity for prog (a basename), or NULL if it has none. */
const plc_ident_t *plc_ident(const char *prog);

/* Parse "uid:gid" (the -U option of plc-iomgr and plc-modbus); both must be
 * 1..65534, so -U cannot mean root. 0 if valid, -1 if not. */
int plc_parse_ids(const char *s, uint32_t *uid, uint32_t *gid);

#endif
