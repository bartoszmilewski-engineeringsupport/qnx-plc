/* The web HMI's protocol: request parsing, the JSON it serves and the
 * pushbuttons. Pure C with no OS calls, so it is unit-tested on the host;
 * plc-hmi adds the sockets, /dev/plc/io and the shared memory.
 *
 *   GET  /                 the operator page (hmi.html)
 *   GET  /plant3d.html     the 3D plant view, with /hmi/plant3d.js and
 *                          /hmi/conveyor.glb (only the files in the table
 *                          in hmi_api.c are served, so no path can escape)
 *   GET  /api/state       I/O, PLC state, the plant picture, scan timing
 *   GET  /api/jitter?since=N   scan intervals from index N on
 *   POST /api/cmd/<name>   a pushbutton: start, stop, estop, estop_reset,
 *                          jam, motor (the last two inject plant faults);
 *                          needs the header "X-HMI: 1". The simulated
 *                          e-stop and the faults are test tools: they answer
 *                          403 unless plc-hmi runs with -T
 * Any request whose Host is a name, not an address, is refused.
 */
#ifndef QNXPLC_HMI_API_H
#define QNXPLC_HMI_API_H

#include <stddef.h>
#include <stdint.h>

#include "plc_shm.h"
#include "plc_types.h"

typedef enum {
    HMI_BAD = 0,       /* malformed request */
    HMI_PAGE,          /* a static file: file, type */
    HMI_STATE,
    HMI_JITTER,
    HMI_CMD,
    HMI_NOT_FOUND,
    HMI_METHOD,        /* right path, wrong method */
    HMI_FORBIDDEN,     /* Host is a name, or a command without X-HMI */
} hmi_route_t;

typedef struct {
    hmi_route_t route;
    uint64_t    since;      /* HMI_JITTER */
    char        cmd[24];    /* HMI_CMD */
    const char *file;       /* HMI_PAGE: path below the page directory */
    const char *type;       /* HMI_PAGE: Content-Type */
    int         cacheable;  /* HMI_PAGE: may be cached (not the live-edited pages) */
} hmi_request_t;

/* Parse the request line of an HTTP request. */
void hmi_parse_request(const char *req, hmi_request_t *r);

typedef enum {
    HMI_SIG_NONE = 0,
    HMI_SIG_JAM,       /* plc-sim: toggle a jammed tote */
    HMI_SIG_MOTOR,     /* plc-sim: toggle a broken M1 */
    HMI_SIG_MOTOR2,    /* plc-sim: toggle a broken M2 */
} hmi_signal_t;

/* What a pushbutton does: a text command to /dev/plc/io (a momentary
 * press is a force "for" some ms, ended by plc-iomgr), or a signal to plc-sim. */
typedef struct {
    const char  *name;
    const char  *press;       /* written to /dev/plc/io, or NULL */
    hmi_signal_t signal;
    int          test_only;   /* acts on the simulated field: only in test mode */
} hmi_button_t;

/* NULL if there is no such button. */
const hmi_button_t *hmi_button(const char *name);

/* NULL if the button may be pressed now, else the JSON body of the 403. */
const char *hmi_cmd_refusal(const hmi_button_t *b, int test_mode);

/* What the HMI knows, each part valid only if its ok flag is set. */
typedef struct {
    int               io_ok;
    plc_io_snapshot_t io;
    int               sim_ok;
    plc_sim_shm_t     sim;
    int               scan_ok;
    plc_scan_shm_t    scan;    /* only the fields before ring are used */
    uint64_t          uptime_ms; /* CLOCK_MONOTONIC when gathered: time since boot */
    int               test_mode; /* plc-hmi -T: the simulation buttons work */
} hmi_view_t;

/* The /api/state body. Returns the length, or -1 if buf is too small. */
int hmi_state_json(const hmi_view_t *v, char *buf, size_t len);

/* The /api/jitter body: intervals in microseconds, next = index to ask for,
 * pid = the plc-scan they come from (a new pid starts a new series). */
int hmi_jitter_json(uint64_t next, uint32_t period_us, int32_t pid, const int32_t *dev_ns, size_t n,
                    char *buf, size_t len);

#endif
