# Outputs that fail safe: a QNX 8.0 resource manager with a watchdog

A codelab for QNX 8.0. About an hour, most of it the first time you set up
QNX.

A machine controller drives outputs: motors, valves, a conveyor. When the
controller program crashes or hangs, those outputs must go to a known safe
state (here: all off), and they must not come back on by themselves. On QNX
that takes one program of about 250 lines, because a device driver is just a
program, and the kernel tells that program when a client dies.

You will write three small programs and run them on QNX 8.0 in QEMU:

| Program | What it is |
|---|---|
| `tick` | a loop that wakes every 10 ms on a timer pulse and measures how late it was |
| `safeout` | a resource manager: it owns the path `/dev/safeout`, holds 8 outputs and turns them off when its controller dies or goes silent |
| `ctl` | a controller that drives `/dev/safeout` every 10 ms, and can be made to hang |

You will learn:

- how a QNX timer sends a pulse to a channel, and why a periodic
  task at a real-time priority keeps its timing under load;
- how a resource manager puts a name in the path space, so `cat`, `open`
  and `devctl` on that name become messages to your program;
- how `io_close_ocb` sees a client that crashed, because the kernel closes
  its connections for it;
- how a watchdog timer pulse into the resource manager's own message
  loop, at a priority above the controller's, catches a controller that
  hangs without dying.

The same pattern runs the I/O of [QNX-PLC](../README.md), a soft PLC for a
warehouse conveyor; this codelab is that idea cut down to one file.

## What you need

- A Linux PC or VM with KVM (tested on Ubuntu 24.04, 4 GB RAM is enough).
- QNX SDP 8.0. It is free for non-commercial use: get a QNX Everywhere
  licence at <https://qnx.software/en/developers/get-started/qnx-everywhere>
  and install SDP 8.0 with the QNX Software Center (it asks for your myQNX
  login). This codelab assumes it is in `~/qnx800`.
- This folder (`git clone` the repository, then `cd codelab`).

Tested with SDP 8.0.0 (`com.qnx.qnx800`), `qcc -Vgcc_ntox86_64` (GCC 12.2),
and QEMU 8.2.2 with KVM.

## Step 1: boot a QNX 8.0 target in QEMU

`mkqnximage` (part of the SDP) makes a bootable QNX image for QEMU. The
image takes its network from the `virbr0` bridge that libvirt sets up:

```sh
sudo apt install qemu-system-x86 libvirt-daemon-system
sudo mkdir -p /etc/qemu && echo "allow virbr0" | sudo tee /etc/qemu/bridge.conf
sudo chmod u+s /usr/lib/qemu/qemu-bridge-helper
sudo usermod -aG kvm,libvirt $USER       # then log out and in again
```

Make the image in an empty folder and start it in the background:

```sh
source ~/qnx800/qnxsdp-env.sh
mkdir ~/qnxvm && cd ~/qnxvm
mkqnximage --type=qemu --arch=x86_64 --hostname=codelab --cpu=2 --ram=1G \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub
setsid mkqnximage --run=-h </dev/null >/dev/null 2>&1 &
```

Use 2 CPUs: in Step 7 a controller spins forever at a real-time priority,
and the second CPU keeps your shell usable. (`setsid` keeps QEMU running
after your terminal closes; `mkqnximage --stop` in the same folder stops it.)

After about 15 seconds the target has an address. `mkqnximage --getip`
prints it if `arp` is installed (`sudo apt install net-tools`); libvirt
also lists it:

```sh
sudo virsh net-dhcp-leases default
ssh root@192.168.122.232 uname -a        # your address will differ
QNX codelab 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
```

The rest of this codelab calls that address `$QNX`: `export QNX=192.168.122.232`.

## Step 2: build and copy the programs

```sh
cd codelab
source ~/qnx800/qnxsdp-env.sh
make                                     # build/gcc_ntox86_64/tick, safeout, ctl
ssh root@$QNX mkdir -p /tmp/codelab
scp build/gcc_ntox86_64/* root@$QNX:/tmp/codelab/
```

`qcc` is the QNX compiler driver; `-Vgcc_ntox86_64` picks GCC for QNX on
x86_64 (`make ARCH=gcc_ntoaarch64le` builds for a 64-bit Arm target such as
a Raspberry Pi 4).

Open a shell on the target and keep it open for the rest of the codelab:

```sh
ssh root@$QNX
cd /tmp/codelab
```

## Step 3: a loop that wakes on time (`tick.c`)

A controller does its work in fixed periods: read inputs, compute, write
outputs, every 10 ms. On QNX the usual way to wake every period is a timer
that sends a **pulse**: a small, fixed-size message that never blocks the
sender. Pulses arrive on a **channel**, and a thread waits on the channel.

[tick.c](tick.c) does it in four steps. First a real-time priority, so this
thread runs before every normal program (they run at priority 10):

```c
struct sched_param sp = { .sched_priority = prio };
int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
```

Then a channel, and a connection to it that the timer will send on:

```c
int chid = ChannelCreate(_NTO_CHF_PRIVATE);
int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
```

Then the timer. `SIGEV_PULSE_INIT` says "when the timer fires, send a pulse
on this connection". The pulse has its own priority, and the thread that
receives it runs at that priority:

```c
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, prio > 0 ? prio : SIGEV_PULSE_PRIO_INHERIT, PULSE_CODE_TICK, 0);
timer_t timer;
struct itimerspec its = { .it_value = { 0, PERIOD_NS }, .it_interval = { 0, PERIOD_NS } };
timer_create(CLOCK_MONOTONIC, &ev, &timer);
timer_settime(timer, 0, &its, NULL);
```

And the loop: block until the pulse, do the work. Here the work is
measuring how far each interval is from 10 ms:

```c
struct _pulse pulse;
MsgReceivePulse(chid, &pulse, sizeof pulse, NULL);
int64_t t = now_ns();
int64_t dev = t - last - PERIOD_NS;   /* + late, - early */
```

The first expiry is relative (`it_value`, 10 ms from now), and
`it_interval` makes the timer periodic: it fires every 10 ms counted from
when it was armed, not from when the loop last woke up. So an interval that
runs late is made up by the next one, and the loop does not drift, the way
`sleep(10ms)` in a loop would.

Run it:

```
# ./tick -n 3
tick: every 10 ms at SCHED_FIFO 50 for 3 s
  1 s: interval 10 ms  -102.5 ..  +504.5 us, 0 late
  2 s: interval 10 ms  -125.8 ..  +128.5 us, 0 late
  3 s: interval 10 ms  -111.0 ..  +110.3 us, 0 late
```

Each line is the earliest and latest interval of that second. (These are
from QEMU inside a VM, and most of the spread is the virtualisation.)

Now load the target. Start one endless loop per CPU, then run `tick` at the
normal priority and at its real-time one:

```
# (while :; do :; done) & (while :; do :; done) &
# ./tick -P 0 -n 3
tick: every 10 ms at normal priority 10 for 3 s
  1 s: interval 10 ms -2012.3 .. +2014.1 us, 0 late
  2 s: interval 10 ms -2011.5 .. +2005.5 us, 0 late
  3 s: interval 10 ms -2005.6 .. +2023.2 us, 0 late
# ./tick -n 3
tick: every 10 ms at SCHED_FIFO 50 for 3 s
  1 s: interval 10 ms   -19.3 ..  +936.6 us, 0 late
  2 s: interval 10 ms   -18.0 ..   +17.8 us, 0 late
  3 s: interval 10 ms   -18.0 ..   +17.3 us, 0 late
# kill %1 %2
```

At priority 10 the loop shares the CPUs with the two hogs and waits up to
2 ms for one of them to give the CPU up. At SCHED_FIFO 50 it takes the CPU
from a hog the moment its pulse arrives: ±18 µs. (The first second of each
run includes starting the program.) This is why a controller runs at a
real-time priority, and why, in Step 7, the watchdog runs at a higher one.

## Step 4: become a device (`safeout.c`)

On QNX, drivers are ordinary programs. A **resource manager** takes a name
in the path space, and from then on every `open`, `read`, `devctl` and
`close` on that name is a message to it. The C library builds those
messages; the client just calls `open()`.

[safeout.c](safeout.c) holds 8 outputs in a struct:

```c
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
```

Each `open()` of the device gets an **OCB** (open control block) in the
resource manager. The OCB is how `safeout` knows which client a message
comes from, so `owner` is an OCB, not a pid.

`main()` builds the resource manager in three calls. A dispatch structure
is the message loop. `iofunc_func_init` fills in default handlers for
every message (permissions, `stat`, `lseek` and the rest), and we replace
three of them:

```c
dispatch_t *dpp = dispatch_create();

iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
io_funcs.read = io_read;
io_funcs.devctl = io_devctl;
io_funcs.close_ocb = io_close_ocb;
iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

resmgr_attach(dpp, &rattr, SAFEOUT_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr);
```

and the loop at the end waits for a message and runs its handler:

```c
for (;;) {
    dispatch_context_t *got = dispatch_block(ctp);
    ...
    dispatch_handler(ctp);
}
```

The loop is single-threaded, so the handlers need no locks.

`io_read` answers `cat /dev/safeout` with one line of text, handing out the
part the reader has not read yet (`ocb->offset`). Start the resource manager
in the background and read it:

```
# ./safeout > safeout.log 2>&1 &
# cat /dev/safeout
outputs 00000000  SAFE: never claimed  safe trips 0
# ls -l /dev/safeout
crw-rw-rw-  1 root root 0,   1 2026-12-03 19:13 /dev/safeout
```

Mode 0666 lets any local user open the device and claim the outputs. That
is fine for a tutorial; a real driver would use 0660 and a group for its
controllers, or a security policy (see "Going further").

## Step 5: drive the outputs (`ctl.c`)

A controller sets the outputs with `devctl()`, a typed command to a device.
[safeout.h](safeout.h) defines one:

```c
#define SAFEOUT_DCMD_SET __DIOT(_DCMD_MISC, 0x01, uint8_t)
```

`__DIOT` means "data goes to the device", one `uint8_t`. The controller,
[ctl.c](ctl.c), opens the device once and sends the outputs on every 10 ms
pulse, the same loop as `tick`:

```c
int fd = open(SAFEOUT_PATH, O_RDWR | O_CLOEXEC);
...
uint8_t outputs = (uint8_t)(1u << (n / 25 % 8));   /* one step every 250 ms */
rc = devctl(fd, SAFEOUT_DCMD_SET, &outputs, sizeof outputs, NULL);
if (rc != EOK) {
    /* devctl() returns the error number; it does not set errno */
```

In `safeout`, `io_devctl` receives it. A program that opened the device
for reading only gets `EBADF`. The first controller to send it becomes the
owner; any other gets `EBUSY`:

```c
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
```

`ctp->info.pid` is the client's pid: the kernel puts it in every message.
`devctl` is a synchronous message, so `ctl` is blocked until `safeout`
replies, and `safeout` runs at `ctl`'s priority while it handles it (QNX
passes the client's priority to the server).

Run a controller and watch the light move along the outputs; then try a
second one:

```
# ./ctl > ctl.log 2>&1 &
# cat /dev/safeout
outputs 00001000  owner pid 4902935  safe trips 0
# cat /dev/safeout
outputs 00100000  owner pid 4902935  safe trips 0
# ./ctl
ctl: pid 4939800 drives /dev/safeout every 10 ms at SCHED_FIFO 50
ctl: devctl: Resource busy
```

## Step 6: the controller crashes

When a process dies, for any reason, the kernel closes everything it had
open. For a resource manager that means a close message for each of the
dead client's OCBs, and the last one runs `io_close_ocb`. So the crash
handler is the close handler:

```c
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
```

`go_safe()` turns the outputs off and forgets the owner first, and only
then writes its line to stdout: `printf()` can block (a full pipe, a slow
terminal), and the outputs must already be off if it does. Kill the
controller the hard way:

```
# slay -s KILL ctl
# cat /dev/safeout
outputs 00000000  SAFE: controller closed the device  safe trips 1
# cat safeout.log
safeout: /dev/safeout ready, watchdog 100 ms at priority 60, outputs OFF until claimed
safeout: outputs claimed by pid 4902935
safeout: controller closed the device (pid 4902935, last update 7.7 ms ago): outputs OFF
```

`SIGKILL` cannot be caught, so `ctl` ran no cleanup code. The outputs went
off anyway, within one period of its last update, because the kernel did
the closing.

## Step 7: the controller hangs

A hung controller is worse: it is still alive, its connection stays open,
and `io_close_ocb` never runs. It just stops updating. That needs a
watchdog, and the watchdog must run even when the hung controller is
spinning at its real-time priority.

`safeout` gets one with a timer that sends a pulse into its own message
loop. `pulse_attach` registers a handler for a pulse code, and
`message_connect` gives a connection to the loop's channel:

```c
int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);
...
timer_create(CLOCK_MONOTONIC, &ev, &timer);
timer_settime(timer, 0, &its, NULL);     /* every 10 ms */
```

Every 10 ms `on_tick` runs, between messages, in the same thread as the
other handlers (so still no locks):

```c
static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    if (dev.owner != NULL && now_ns() - dev.last_set > dev.watchdog) {
        dev.lost = dev.owner;
        go_safe("watchdog: controller silent");
    }
    return 0;
}
```

The pulse's priority is the important number: 60, above the controller's
50. When the pulse arrives, the thread that receives it runs at 60, so a
controller spinning at 50 cannot keep the watchdog off the CPU. The end
of this step shows what happens without that.

First, a controller that is stopped. Wait a second after starting it, so
that `ctl` has claimed the outputs first:

```
# ./ctl > ctl.log 2>&1 &
# sleep 1
# slay -s STOP ctl
# cat /dev/safeout
outputs 00000000  SAFE: watchdog: controller silent  safe trips 2
```

Now let it continue. It still has the device open, but it lost the outputs
while it was away, so `safeout` refuses it (`dev.lost`):

```
# slay -s CONT ctl
# cat ctl.log
ctl: pid 4984855 drives /dev/safeout every 10 ms at SCHED_FIFO 50
ctl: 0 s, outputs 0x01
ctl: devctl: Operation not permitted
```

This is on purpose. A controller that froze for a while has stale state; if
it could take the outputs back, a conveyor would restart by itself when the
program woke up. To drive the outputs again, a program must close the
device and open it again, which in practice means it was restarted.

Last, the real bug: `SIGUSR1` makes `ctl` spin forever inside its loop, at
SCHED_FIFO 50. Again, wait a second so that `ctl` has claimed the outputs:

```
# ./ctl > ctl.log 2>&1 &
# sleep 1
# slay -s USR1 ctl
# cat /dev/safeout
outputs 00000000  SAFE: watchdog: controller silent  safe trips 3
# pidin -p ctl -f anpJ
     pid name                                                                             prio STATE
 5050391 ./ctl                                                                             50f RUNNING
# slay -s KILL ctl
# cat safeout.log
...
safeout: outputs claimed by pid 4984855
safeout: watchdog: controller silent (pid 4984855, last update 105.0 ms ago): outputs OFF
safeout: outputs claimed by pid 5050391
safeout: watchdog: controller silent (pid 5050391, last update 110.0 ms ago): outputs OFF
```

`ctl` is still RUNNING, using a whole CPU, and the outputs went off 100 to
110 ms after its last update: the 100 ms watchdog plus at most one 10 ms
tick.

Now see why the watchdog's priority matters. `on -C 0` starts a program on
CPU 0 only, so both programs share one CPU while your shell keeps the
other. Give the watchdog priority 40, below the controller's 50, and read
the device in the background:

```
# slay safeout
# on -C 0 ./safeout -P 40 > safeout.log 2>&1 &
# on -C 0 ./ctl > ctl.log 2>&1 &
# sleep 1
# slay -s USR1 ctl
# cat /dev/safeout &
# cat safeout.log
safeout: /dev/safeout ready, watchdog 100 ms at priority 40, outputs OFF until claimed
safeout: outputs claimed by pid 5222423
```

The background `cat` prints nothing, and the watchdog says nothing: the
spinning controller has CPU 0, and `safeout` never gets it. The outputs
stay as the hung program left them. Only when the controller is killed
does `safeout` run again, and its overdue watchdog tick comes first:

```
# slay -s KILL ctl
outputs 00000000  SAFE: watchdog: controller silent  safe trips 1
# cat safeout.log
safeout: /dev/safeout ready, watchdog 100 ms at priority 40, outputs OFF until claimed
safeout: outputs claimed by pid 5222423
safeout: watchdog: controller silent (pid 5222423, last update 2517.9 ms ago): outputs OFF
```

2.5 s instead of 100 ms, and only because someone killed the controller by
hand. The same with the watchdog at 60:

```
# slay safeout
# on -C 0 ./safeout -P 60 > safeout.log 2>&1 &
# on -C 0 ./ctl > ctl.log 2>&1 &
# sleep 1
# slay -s USR1 ctl
# cat /dev/safeout
outputs 00000000  SAFE: watchdog: controller silent  safe trips 1
# cat safeout.log
safeout: /dev/safeout ready, watchdog 100 ms at priority 60, outputs OFF until claimed
safeout: outputs claimed by pid 5345303
safeout: watchdog: controller silent (pid 5345303, last update 106.0 ms ago): outputs OFF
# slay -s KILL ctl
```

On one CPU, priority decides who runs. A watchdog has to be above
everything it watches.

## What you built

- A periodic task on a timer pulse, at a real-time priority, that keeps its
  period while the CPUs are full.
- A device driver that is an ordinary program: `/dev/safeout`, with `cat`,
  `devctl` and access rules, in about 250 lines.
- Outputs that go to the safe state when the controller crashes (the
  kernel's close) or hangs (a watchdog pulse at a higher priority), and stay
  there until a restarted controller claims them.

None of this needed kernel code. If `safeout` itself crashes, it takes
`/dev/safeout` with it, and the controller's next `devctl` fails with
`Bad file descriptor`, so the controller knows too. Nothing else on the
system is affected. (Real output hardware should then switch itself off as
well; fieldbus I/O modules have their own watchdog for this.)

## Going further

- Restart the controller. A supervisor can ask the process manager for
  a pulse whenever a process dies (`procmgr_event_notify_add` with
  `PROCMGR_EVENT_PROCESS_DEATH`) and start it again. QNX-PLC's `plc-super`
  does this, with a back-off for a crash loop: [src/super/main.c](../src/super/main.c).
- Limit who may drive the outputs. Under a QNX security policy every
  process has a type, and a resource manager can check each request with
  `secpol_check_permission()`. QNX-PLC's I/O manager does:
  [src/iomgr/main.c](../src/iomgr/main.c), policy in
  [image/secpol-plc.txt](../image/secpol-plc.txt).
- Start at boot: add the programs to the image and start them from
  `post_start`: [image/](../image/) and [tools/build-image.sh](../tools/build-image.sh)
  in QNX-PLC bring a PLC into control 4.2 s after power-on.

## If something does not work

| What you see | Why, and what to do |
|---|---|
| `mkqnximage: The current directory is neither ...` | `mkqnximage` wants an empty folder (or `--force`) |
| `mkqnximage --getip` says `Cannot find arp command` | `sudo apt install net-tools`, or read the lease with `sudo virsh net-dhcp-leases default` |
| `failed to create tun device: Operation not permitted` and `bridge helper failed` | the bridge helper is not setuid: `sudo chmod u+s /usr/lib/qemu/qemu-bridge-helper` (Step 1) |
| `resmgr_attach /dev/safeout: Operation not permitted` | `safeout` is not running as root |
| `/dev/safeout: No such file or directory` from `ctl` | `safeout` is not running |
| the shell freezes after `slay -s USR1 ctl` | a 1-CPU image: the spinning controller has the only CPU. Use `--cpu=2` |

## Licence

MIT, like the rest of the repository.
