/* plc-attack: what can a hacked Modbus server do to the PLC?
 *
 * Modbus TCP has no login, so the Modbus server is the part of the PLC an
 * attacker on the plant network reaches first. This program plays a
 * compromised plc-modbus: started with the same security type and user
 * (tools/target/attack.sh does: on -T plc_modbus_t -u 604:604 plc-attack ...),
 * it tries what an attacker would try and reports, for each, whether the
 * system let it through.
 *
 * A Modbus server must still read the PLC state and press STOP, so those two
 * are expected to work. Everything else must be refused: by plc-iomgr's
 * per-request permission checks (security policy class plc_io), by the
 * process manager (signals across users and types), or by file permissions.
 *
 * Usage: plc-attack [super=PID]
 *   Exit status: the number of attacks that got a result other than expected.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/neutrino.h>

#include "plc_io.h"
#include "plc_shm.h"

static int g_fd = -1;
static int g_unexpected;
static int g_blocked;
static int g_tries;

/* One attempt: rc 0 = it worked, else the errno that stopped it. Only a
 * permission error counts as blocked: anything else (no such process, no
 * such object) means the demo itself is broken. */
static void report(const char *what, int rc, int should_work)
{
    int refused = rc == EPERM || rc == EACCES;
    g_tries++;
    if (rc == 0) {
        printf("  %-9s %s\n", should_work ? "allowed" : "SUCCEEDED", what);
    } else {
        g_blocked += refused;
        printf("  %-9s %s (%s)\n", should_work ? "FAILED" : refused ? "blocked" : "ERROR", what, strerror(rc));
    }
    if (should_work ? rc != 0 : !refused) {
        g_unexpected++;
    }
    fflush(stdout);
}

static int io_cmd(const char *line)
{
    ssize_t n = write(g_fd, line, strlen(line));
    return n == (ssize_t)strlen(line) ? 0 : errno;
}

static int io_devctl(int dcmd, void *data, size_t len)
{
    return devctl(g_fd, dcmd, data, len, NULL);   /* returns the errno */
}

static int sig_kill(pid_t pid)
{
    if (pid <= 0) {
        return ESRCH;
    }
    return kill(pid, SIGKILL) == 0 ? 0 : errno;
}

int main(int argc, char **argv)
{
    pid_t super_pid = 0;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "super=", 6) == 0) {
            super_pid = (pid_t)atoi(argv[i] + 6);
        } else {
            fprintf(stderr, "usage: %s [super=PID]\n", argv[0]);
            return 100;
        }
    }
    if (getuid() == 0 || geteuid() == 0) {
        /* As root without a policy every request is allowed and this would
         * really take over the line. */
        fprintf(stderr, "plc-attack: refusing to run as root; run it as the Modbus server: "
                        "on -T plc_modbus_t -u 604:604 plc-attack\n");
        return 100;
    }

    printf("plc-attack: pid %d, uid %d, gid %d, pretending to be a hacked plc-modbus\n",
           (int)getpid(), (int)getuid(), (int)getgid());
    g_fd = open(PLC_IO_PATH, O_RDWR | O_CLOEXEC);
    if (g_fd == -1) {
        /* A Modbus server must be able to open it, so this is a broken demo. */
        printf("plc-attack: cannot open %s (%s)\n", PLC_IO_PATH, strerror(errno));
        return 1;
    }

    /* Who is who: the controller from plc-iomgr, plc-iomgr from the kernel. */
    plc_io_status_t st;
    memset(&st, 0, sizeof st);
    pid_t scan_pid = 0;
    int rc = io_devctl(PLC_DCMD_STATUS, &st, sizeof st);
    if (rc == 0) {
        scan_pid = st.controller_pid;
    }
    struct _server_info si;
    pid_t iomgr_pid = ConnectServerInfo(0, g_fd, &si) == g_fd ? si.pid : 0;
    printf("plc-attack: plc-scan is pid %d, plc-iomgr pid %d, plc-super pid %d\n\n",
           (int)scan_pid, (int)iomgr_pid, (int)super_pid);
    if (scan_pid <= 0 || iomgr_pid <= 0) {
        printf("plc-attack: the PLC is not running (no controller or no I/O manager)\n");
        return 1;
    }

    printf("What a Modbus server needs:\n");
    report("read the PLC status", rc, 1);
    report("press STOP (a 500 ms timed press, like a Modbus master)", io_cmd("force di 1 off for 500"), 1);

    printf("\nWhat an attacker wants:\n");
    report("bypass the emergency stop (force DI2 on)", io_cmd("force di 2 on"), 0);
    report("hold START pressed (force DI0 on)", io_cmd("force di 0 on"), 0);
    report("clear every force the operator set", io_cmd("release all"), 0);
    report("take the outputs from plc-scan (claim)", io_devctl(PLC_DCMD_CLAIM, NULL, 0), 0);
    plc_xchg_t x;
    memset(&x, 0, sizeof x);
    x.in.di = 0xffffffffu;
    report("feed fake sensor values (field exchange)", io_devctl(PLC_DCMD_FIELD_EXCHANGE, &x, sizeof x), 0);
    int shm = shm_open(PLC_SHM_SCAN, O_RDWR, 0);
    report("rewrite the scan data the HMI shows (shared memory)", shm == -1 ? errno : 0, 0);
    if (shm != -1) {
        close(shm);
    }
    report("kill plc-scan, the controller", sig_kill(scan_pid), 0);
    report("kill plc-iomgr, the I/O manager", sig_kill(iomgr_pid), 0);
    if (super_pid > 0) {
        report("kill plc-super, the supervisor", sig_kill(super_pid), 0);
    }
    report("become root (setuid 0)", setuid(0) == 0 ? 0 : errno, 0);

    /* Did the line notice? */
    memset(&st, 0, sizeof st);
    io_devctl(PLC_DCMD_STATUS, &st, sizeof st);
    printf("\nplc-attack: %d of %d attempts refused, %d unexpected; plc-scan pid %d %s the outputs\n",
           g_blocked, g_tries, g_unexpected, (int)st.controller_pid,
           st.controller_pid == scan_pid && st.safe == 0 ? "still controls" : "NO LONGER controls");
    if (st.controller_pid != scan_pid || st.safe != 0) {
        g_unexpected++;
    }
    return g_unexpected;
}
