/* plc-iomgr: the PLC I/O resource manager.
 *
 * Registers /dev/plc/io in the QNX pathname space and holds the process
 * image between the controller (plc-scan) and the field side (the plant
 * simulator). Every client request is a QNX message handled here; see
 * plc_io.h for the protocol and io_image.c for the rules.
 *
 * The manager is single-threaded, so the image needs no lock. A periodic
 * timer pulse at a priority above the scan cycle runs the watchdog, so a
 * controller that hangs (or spins at its own priority) still has its
 * outputs dropped to the safe state.
 *
 * Access control: every request is checked against a permission of the
 * security policy class "plc_io" (control, field, force, operate, read; see
 * plc_access.h) with secpol_check_permission(). Without a policy, libsecpol
 * allows only root clients. With -U the manager gives up root once
 * /dev/plc/io is attached.
 *
 * Usage: plc-iomgr [-t watchdog_ms] [-P watchdog_priority] [-U uid:gid]
 */

/* Handlers take the standard iofunc OCB, not the default void *. */
struct _iofunc_ocb;
#define RESMGR_OCB_T struct _iofunc_ocb

#include <errno.h>
#include <grp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <secpol/secpol.h>

#include "io_image.h"
#include "plc_access.h"
#include "plc_io.h"

#define TICK_NS (10 * 1000000L)   /* watchdog check period */

static io_image_t g_img;
static resmgr_connect_funcs_t g_connect_funcs;
static resmgr_io_funcs_t g_io_funcs;
static iofunc_attr_t g_attr;
static secpol_permission_t *g_perm[PLC_PERM_COUNT];
static uint32_t g_self_type;
static unsigned long g_denied;
static int g_no_policy;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void log_state(const char *event)
{
    printf("plc-iomgr: %s, outputs %s\n", event, g_img.safe == IO_SAFE_NONE ? "RUN" : "SAFE");
    fflush(stdout);
}

/* The connection's identity is its OCB: one per open(), closed by the
 * kernel on our behalf when the client process dies. */
static uint64_t conn_id(const iofunc_ocb_t *ocb)
{
    return (uint64_t)(uintptr_t)ocb;
}

/* Does the client of this request hold permission p of class plc_io? A
 * refusal is logged (the first 20, then every 100th, so a flood cannot fill
 * the log). */
static int allowed(resmgr_context_t *ctp, plc_perm_t p)
{
    if (g_perm[p] != NULL) {
        if (secpol_check_permission(&ctp->info, g_self_type, g_perm[p]) == 0) {
            return 1;
        }
    } else if (g_no_policy) {
        /* No policy and so no permission object: root clients only, as
         * secpol_check_permission() does without a policy. */
        struct _client_info cinfo;
        if (ConnectClientInfo(ctp->info.scoid, &cinfo, 0) != -1 && cinfo.cred.euid == 0) {
            return 1;
        }
    }
    g_denied++;
    if (g_denied <= 20 || g_denied % 100 == 0) {
        printf("plc-iomgr: DENIED %s to pid %d (refusal %lu)\n", plc_perm_name(p), ctp->info.pid, g_denied);
        fflush(stdout);
    }
    return 0;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if (!allowed(ctp, PLC_PERM_READ)) {
        return EPERM;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    char text[1024];
    uint64_t now = now_ns();
    if (io_image_check(&g_img, now)) {
        log_state("watchdog: controller silent");
    }
    int len = io_image_format(&g_img, text, sizeof text, now);
    if (len < 0) {
        return EIO;
    }
    if ((size_t)len >= sizeof text) {
        len = sizeof text - 1;
    }

    size_t nbytes = 0;
    const char *from = text;
    if (ocb->offset < len) {
        nbytes = (size_t)(len - ocb->offset);
        if (nbytes > _IO_READ_GET_NBYTES(msg)) {
            nbytes = _IO_READ_GET_NBYTES(msg);
        }
        from = text + ocb->offset;
    }
    /* Reply now: the text lives on this stack frame. */
    MsgReply(ctp->rcvid, (long)nbytes, from, nbytes);
    ocb->offset += nbytes;
    if (nbytes) {
        ocb->attr->flags |= IOFUNC_ATTR_ATIME;
    }
    return _RESMGR_NOREPLY;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char text[512];
    if (nbytes >= sizeof text) {
        return E2BIG;
    }
    if (resmgr_msgget(ctp, text, nbytes, sizeof msg->i) != (ssize_t)nbytes) {
        return EFAULT;
    }
    text[nbytes] = '\0';

    /* One command per line. Try them all on a copy first, so a write with a
     * bad or forbidden line changes nothing. */
    char check[sizeof text];
    uint64_t now = now_ns();
    io_image_t trial = g_img;
    char *save = NULL;
    memcpy(check, text, nbytes + 1);
    for (char *line = strtok_r(check, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (!allowed(ctp, plc_cmd_perm(line))) {
            return EPERM;
        }
        status = io_image_command(&trial, line, now);
        if (status != EOK) {
            return status;
        }
    }
    save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        io_image_command(&g_img, line, now);
        printf("plc-iomgr: command \"%s\"\n", line);
        fflush(stdout);
    }

    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    ocb->attr->flags |= IOFUNC_ATTR_MTIME | IOFUNC_ATTR_CTIME;
    return EOK;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    plc_xchg_t x;
    plc_io_status_t st;
    plc_io_snapshot_t snap;
    const void *reply = &x;
    size_t reply_bytes = 0;
    uint64_t now = now_ns();
    unsigned dcmd = (unsigned)msg->i.dcmd;

    plc_perm_t need;
    if (dcmd == (unsigned)PLC_DCMD_CLAIM || dcmd == (unsigned)PLC_DCMD_CTRL_EXCHANGE) {
        need = PLC_PERM_CONTROL;
    } else if (dcmd == (unsigned)PLC_DCMD_FIELD_EXCHANGE) {
        need = PLC_PERM_FIELD;
    } else if (dcmd == (unsigned)PLC_DCMD_STATUS || dcmd == (unsigned)PLC_DCMD_SNAPSHOT) {
        need = PLC_PERM_READ;
    } else {
        return ENOSYS;
    }
    if (!allowed(ctp, need)) {
        return EPERM;
    }

    if (dcmd == (unsigned)PLC_DCMD_CTRL_EXCHANGE || dcmd == (unsigned)PLC_DCMD_FIELD_EXCHANGE) {
        if (msg->i.nbytes < sizeof x ||
            resmgr_msgget(ctp, &x, sizeof x, sizeof msg->i) != (ssize_t)sizeof x) {
            return EINVAL;
        }
    }

    if (dcmd == (unsigned)PLC_DCMD_CLAIM) {
        int was_running = g_img.safe == IO_SAFE_NONE;
        status = io_image_claim(&g_img, conn_id(ocb), ctp->info.pid, now);
        if (status != EOK) {
            return status;
        }
        if (!was_running) {
            char ev[48];
            snprintf(ev, sizeof ev, "claimed by pid %d", ctp->info.pid);
            log_state(ev);
        }
    } else if (dcmd == (unsigned)PLC_DCMD_CTRL_EXCHANGE) {
        plc_outputs_t out = x.out;
        int was_running = g_img.safe == IO_SAFE_NONE;
        status = io_image_ctrl_exchange(&g_img, conn_id(ocb), &out, &x.in, now);
        if (was_running && g_img.safe != IO_SAFE_NONE) {
            log_state("watchdog: controller silent");
        }
        if (status != EOK) {
            return status;
        }
        reply_bytes = sizeof x.in;
    } else if (dcmd == (unsigned)PLC_DCMD_FIELD_EXCHANGE) {
        plc_inputs_t in = x.in;
        int was_running = g_img.safe == IO_SAFE_NONE;
        io_image_field_exchange(&g_img, &in, &x.out, now);
        if (was_running && g_img.safe != IO_SAFE_NONE) {
            log_state("watchdog: controller silent");
        }
        reply_bytes = sizeof x.out;
    } else if (dcmd == (unsigned)PLC_DCMD_STATUS) {
        if (msg->i.nbytes < sizeof st) {
            return EINVAL;
        }
        io_image_status(&g_img, &st, now);   /* the watchdog tick trips, not this */
        reply = &st;
        reply_bytes = sizeof st;
    } else if (dcmd == (unsigned)PLC_DCMD_SNAPSHOT) {
        if (msg->i.nbytes < sizeof snap) {
            return EINVAL;
        }
        io_image_snapshot(&g_img, &snap, now);
        reply = &snap;
        reply_bytes = sizeof snap;
    } else {
        return ENOSYS;
    }

    memset(&msg->o, 0, sizeof msg->o);
    msg->o.ret_val = EOK;
    msg->o.nbytes = reply_bytes;
    if (reply_bytes == 0) {
        return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
    }
    /* Reply header + data straight from this frame. */
    iov_t iov[2];
    SETIOV(&iov[0], &msg->o, sizeof msg->o);
    SETIOV(&iov[1], (void *)reply, reply_bytes);
    MsgReplyv(ctp->rcvid, EOK, iov, 2);
    return _RESMGR_NOREPLY;
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    int was_running = g_img.safe == IO_SAFE_NONE;
    io_image_release(&g_img, conn_id(ocb));
    if (was_running && g_img.safe != IO_SAFE_NONE) {
        log_state("controller closed");
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    if (io_image_check(&g_img, now_ns())) {
        log_state("watchdog: controller silent");
    }
    return 0;
}

int main(int argc, char **argv)
{
    unsigned long timeout_ms = 100;
    int wd_priority = 60;
    const char *drop_to = NULL;
    int c;
    while ((c = getopt(argc, argv, "t:P:U:")) != -1) {
        switch (c) {
        case 't': timeout_ms = strtoul(optarg, NULL, 10); break;
        case 'P': wd_priority = atoi(optarg); break;
        case 'U': drop_to = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-t watchdog_ms] [-P watchdog_priority] [-U uid:gid]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    uint32_t uid = 0, gid = 0;
    if (drop_to != NULL && plc_parse_ids(drop_to, &uid, &gid) != 0) {
        fprintf(stderr, "-U wants uid:gid, not root\n");
        return EXIT_FAILURE;
    }
    if (timeout_ms < 20 || timeout_ms > 60000 || wd_priority < 1 || wd_priority > 254) {
        fprintf(stderr, "watchdog must be 20..60000 ms, priority 1..254\n");
        return EXIT_FAILURE;
    }
    io_image_init(&g_img, (uint64_t)timeout_ms * 1000000ULL);

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("dispatch_create");
        return EXIT_FAILURE;
    }

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 2;
    rattr.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &g_connect_funcs, _RESMGR_IO_NFUNCS, &g_io_funcs);
    g_io_funcs.read = io_read;
    g_io_funcs.write = io_write;
    g_io_funcs.devctl = io_devctl;
    g_io_funcs.close_ocb = io_close_ocb;
    iofunc_attr_init(&g_attr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, PLC_IO_PATH, _FTYPE_ANY, 0,
                      &g_connect_funcs, &g_io_funcs, &g_attr) == -1) {
        perror("resmgr_attach " PLC_IO_PATH);
        return EXIT_FAILURE;
    }

    /* Watchdog tick: a timer pulse into our own dispatch loop. */
    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (code == -1 || coid == -1) {
        perror("pulse_attach/message_connect");
        return EXIT_FAILURE;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, wd_priority, code, 0);
    timer_t timer;
    struct itimerspec its = { .it_value = { 0, TICK_NS }, .it_interval = { 0, TICK_NS } };
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 ||
        timer_settime(timer, 0, &its, NULL) == -1) {
        perror("watchdog timer");
        return EXIT_FAILURE;
    }

    /* Access control. Look the permissions up while still root, then drop
     * root: /dev/plc/io is attached and the timer exists. */
    g_self_type = secpol_type_id();
    for (int p = 0; p < PLC_PERM_COUNT; p++) {
        g_perm[p] = secpol_get_permission(NULL, PLC_PERM_CLASS, plc_perm_name((plc_perm_t)p), 0);
    }
    uint32_t policy = SECPOL_POLICY_ID_NO_POLICY;
    if (secpol_get_policy_id(&policy) == -1) {
        policy = SECPOL_POLICY_ID_NO_POLICY;
    }
    g_no_policy = policy == SECPOL_POLICY_ID_NO_POLICY;
    if (drop_to != NULL && (setgroups(0, NULL) == -1 || setgid((gid_t)gid) == -1 || setuid((uid_t)uid) == -1)) {
        perror("plc-iomgr: dropping root");
        return EXIT_FAILURE;
    }

    printf("plc-iomgr: %s ready, watchdog %lu ms at priority %d, outputs SAFE until claimed\n",
           PLC_IO_PATH, timeout_ms, wd_priority);
    if (policy == SECPOL_POLICY_ID_NO_POLICY) {
        printf("plc-iomgr: no security policy: only root clients are allowed\n");
    } else {
        printf("plc-iomgr: security policy 0x%08x, uid %d: each request is checked against class "
               PLC_PERM_CLASS "\n", (unsigned)policy, (int)getuid());
    }
    fflush(stdout);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        perror("dispatch_context_alloc");
        return EXIT_FAILURE;
    }
    for (;;) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (got == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("dispatch_block");
            return EXIT_FAILURE;
        }
        ctp = got;
        dispatch_handler(ctp);
    }
}
