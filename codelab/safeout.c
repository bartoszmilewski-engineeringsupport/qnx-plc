/* safeout: a QNX resource manager for 8 digital outputs that go to a safe
 * state (all off) when the program driving them crashes or hangs.
 *
 *   safeout [-t watchdog_ms] [-P watchdog_priority]
 *
 *   cat /dev/safeout                 the outputs, who owns them, and why
 *                                    they are off
 *   devctl SAFEOUT_DCMD_SET          set them (see safeout.h); the first
 *                                    program to do so owns them
 *
 * Two ways a controller can fail, two ways back to the safe state:
 *   - it dies (crash, kill -9): the kernel closes its connection, and
 *     io_close_ocb() below turns the outputs off;
 *   - it hangs (endless loop, deadlock, stopped): it stays connected but
 *     stops updating, and the watchdog, a timer pulse into this program's
 *     own message loop, turns them off.
 * A controller that lost the outputs cannot take them back: it must close
 * and open the device again, so a hung program that wakes up does not
 * silently restart the machine.
 */

/* Our handlers take the standard iofunc OCB (one per open()). */
struct _iofunc_ocb;
#define RESMGR_OCB_T struct _iofunc_ocb

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>

#include "safeout.h"

#define TICK_MS 10   /* how often the watchdog looks */

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

static struct {
    uint8_t outputs;        /* what the field sees */
    iofunc_ocb_t *owner;    /* the open() of the controller, or NULL */
    pid_t owner_pid;
    iofunc_ocb_t *lost;     /* an open() that lost the outputs to the watchdog */
    int64_t last_set;       /* ns, the owner's last update */
    int64_t watchdog;       /* ns */
    unsigned trips;
    const char *why;        /* why there is no owner */
} dev = { .why = "never claimed" };

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Outputs off, owner gone. Called from the message loop only, so no lock.
 * The outputs go off first and the message comes after: printf() can block
 * (a full pipe, a slow terminal), and that must not keep them on. */
static void go_safe(const char *why)
{
    pid_t pid = dev.owner_pid;
    double silent_ms = (now_ns() - dev.last_set) / 1e6;
    dev.outputs = 0;
    dev.owner = NULL;
    dev.owner_pid = 0;
    dev.trips++;
    dev.why = why;

    printf("safeout: %s (pid %d, last update %.1f ms ago): outputs OFF\n", why, pid, silent_ms);
    fflush(stdout);
}

/* cat /dev/safeout */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    char text[160], bits[9];
    for (int i = 0; i < 8; i++) {
        bits[i] = (dev.outputs >> (7 - i)) & 1 ? '1' : '0';
    }
    bits[8] = '\0';
    int len;
    if (dev.owner != NULL) {
        len = snprintf(text, sizeof text, "outputs %s  owner pid %d  safe trips %u\n",
                       bits, dev.owner_pid, dev.trips);
    } else {
        len = snprintf(text, sizeof text, "outputs %s  SAFE: %s  safe trips %u\n", bits, dev.why, dev.trips);
    }

    /* Hand out the rest of the text from where this reader got to. */
    size_t nbytes = 0;
    if (ocb->offset < len) {
        nbytes = (size_t)(len - ocb->offset);
        if (nbytes > _IO_READ_GET_NBYTES(msg)) {
            nbytes = _IO_READ_GET_NBYTES(msg);
        }
    }
    MsgReply(ctp->rcvid, (long)nbytes, text + ocb->offset, nbytes);   /* text is on this stack */
    ocb->offset += nbytes;
    return _RESMGR_NOREPLY;
}

/* devctl(fd, SAFEOUT_DCMD_SET, &outputs, 1, NULL) */
static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }
    if ((unsigned)msg->i.dcmd != (unsigned)SAFEOUT_DCMD_SET) {
        return ENOSYS;
    }
    if (msg->i.nbytes < sizeof(uint8_t)) {
        return EINVAL;
    }
    if (!(ocb->ioflag & _IO_FLAG_WR)) {
        return EBADF;                 /* opened for reading only */
    }
    if (dev.owner != NULL && dev.owner != ocb) {
        return EBUSY;                 /* someone else drives the outputs */
    }
    if (ocb == dev.lost) {
        return EPERM;                 /* went silent once: close and open again */
    }
    if (dev.owner == NULL) {
        dev.owner = ocb;
        dev.owner_pid = ctp->info.pid;
        printf("safeout: outputs claimed by pid %d\n", dev.owner_pid);
        fflush(stdout);
    }
    dev.outputs = *(uint8_t *)_DEVCTL_DATA(msg->i);
    dev.last_set = now_ns();

    memset(&msg->o, 0, sizeof msg->o);
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
}

/* The last close of one open(). The kernel sends it for a process that
 * dies, so a crash ends up here too. */
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    if (ocb == dev.owner) {
        go_safe("controller closed the device");
    }
    if (ocb == dev.lost) {
        dev.lost = NULL;
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

/* The watchdog: a timer pulse every TICK_MS. */
static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    if (dev.owner != NULL && now_ns() - dev.last_set > dev.watchdog) {
        dev.lost = dev.owner;
        go_safe("watchdog: controller silent");
    }
    return 0;
}

int main(int argc, char **argv)
{
    int watchdog_ms = 100, prio = 60, c;
    while ((c = getopt(argc, argv, "t:P:")) != -1) {
        switch (c) {
        case 't': watchdog_ms = atoi(optarg); break;
        case 'P': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-t watchdog_ms] [-P watchdog_priority]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (watchdog_ms < 2 * TICK_MS || prio < 1 || prio > 254) {
        fprintf(stderr, "watchdog at least %d ms, priority 1..254\n", 2 * TICK_MS);
        return EXIT_FAILURE;
    }
    dev.watchdog = (int64_t)watchdog_ms * 1000000LL;

    /* 1. A dispatch structure: the message loop of this program. */
    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("dispatch_create");
        return EXIT_FAILURE;
    }

    /* 2. The default handlers for everything, then our own for read,
     * devctl and the last close. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.devctl = io_devctl;
    io_funcs.close_ocb = io_close_ocb;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    /* 3. Take the name /dev/safeout in the path space. From now on, every
     * open, read, devctl and close on it is a message to this program. */
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    if (resmgr_attach(dpp, &rattr, SAFEOUT_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " SAFEOUT_PATH);
        return EXIT_FAILURE;
    }

    /* 4. The watchdog: a timer that sends a pulse into the same loop, at a
     * priority above the controller's, so a controller spinning at its own
     * priority cannot keep the watchdog from running. */
    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (code == -1 || coid == -1) {
        perror("pulse_attach/message_connect");
        return EXIT_FAILURE;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);
    timer_t timer;
    struct itimerspec its = { .it_value = { 0, TICK_MS * 1000000L }, .it_interval = { 0, TICK_MS * 1000000L } };
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 || timer_settime(timer, 0, &its, NULL) == -1) {
        perror("watchdog timer");
        return EXIT_FAILURE;
    }

    printf("safeout: %s ready, watchdog %d ms at priority %d, outputs OFF until claimed\n",
           SAFEOUT_PATH, watchdog_ms, prio);
    fflush(stdout);

    /* 5. The loop: wait for a message or pulse, run its handler. */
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
