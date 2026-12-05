# QNX-PLC: Devpost submission text

**Tagline:** A soft PLC for a warehouse conveyor on QNX 8.0: the controller, the I/O, the plant and the watchdog are separate processes, and any of them can crash or hang without the conveyor doing something unsafe.

**Category:** Robotics & Medical

**Repository:** <https://github.com/bartoszmilewski-engineeringsupport/qnx-plc> (MIT)
**Codelab (Best Codelab/Tutorial):** <https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/codelab/README.md>
**Video:** https://youtu.be/sKF0BcCgK0o

## Inspiration

I work with PLC-controlled conveyors in warehouse automation. On a site
like that, a PLC is a box in a cabinet that does one thing, and everything
around it (the operator screens, the link to the warehouse system, remote
access) runs on other boxes. Software PLCs, where the control program runs
on an ordinary industrial PC next to everything else, are cheaper and much
easier to update, but they raise the first question a maintenance engineer
asks: what happens to the conveyor when that software crashes or
hangs?

QNX answers that better than a general-purpose OS, because its drivers and
services are ordinary processes that talk by messages, and the kernel tells
a server when a client dies. I wanted to build a PLC that shows this on a
real (simulated) conveyor, with the failures you meet on site, and measure
it.

## What it does

QNX-PLC runs a 3 m belt conveyor with photo-eyes, a release gate, an
e-stop and two motors with feedback: M1 on the belt and M2 on the takeaway
conveyor, which hands totes to an area that is sometimes busy. The plant is
simulated, so anyone can run it in QEMU.

- The PLC program runs every 10 ms: start and stop, e-stop, tote
  release and accumulation, jam detection, feedback from both motors, the
  takeaway starting first and the belt stopping with it, latched faults
  that need an acknowledge, and no automatic start after power-up or a
  restart (IEC 60204-1).
- The I/O is a QNX resource manager, `/dev/plc/io`. If the
  controller process dies, the kernel closes its connection and the outputs
  drop to the safe state at once. If it hangs, a watchdog timer pulse at a
  higher priority drops them within 100 ms.
- A supervisor restarts any process that dies, kills and
  restarts a controller that hangs, and gives up on a crash loop, leaving
  the outputs safe until a person looks. A restarted PLC has the I/O back
  about 220 ms after a crash, with the line stopped.
- A custom QNX image boots to the first scan with live outputs in 4.2 s.
- Each process has its own QNX security type and user.
  A process posing as a hacked Modbus server tries 10 attacks (bypass the
  e-stop, take the outputs, kill the PLC, become root, ...): all 10 are
  refused, and the PLC keeps control.
- With 8 CPU hogs, 510 HTTP and 1,710 Modbus
  requests a second, the controller never misses a scan; a QNX kernel trace
  shows it gets the CPU 3.4 µs on average after its timer fires.
- The operator screen is a web HMI in the ISA-101 style: grey, colour only
  for alarms, an ISA-18.2 alarm list with acknowledge, and the start
  conditions the operator needs. Fault injection has its own simulation
  panel, a live graph shows every scan interval, and a 3D view shows the
  conveyor moving with the same live data. A Modbus TCP server connects
  the PLC to an outside SCADA.

![The operator screen during an injected jam](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/raw/main/docs/hmi-jam.jpg)

## How I built it

Six processes, each with one job, at priorities that match their
importance:

```
                               plc-super  (prio 55)
                  starts, restarts, kills a hung PLC; asks plc-iomgr who went silent
                                   │
plc-scan ── outputs ⇄ inputs ──▶ plc-iomgr ◀── inputs ⇄ outputs ── plc-sim
PLC program                      /dev/plc/io                       conveyor plant
10 ms timer pulse, prio 50       watchdog 100 ms, prio 60          10 ms step, prio 40

plc-hmi (web, port 8080) and plc-modbus (port 502) read through plc-iomgr, at normal priority
```

Every scan is one QNX message: `plc-scan` sends its outputs to
`/dev/plc/io` with `devctl()`, and the reply carries fresh inputs, like a
cyclic fieldbus exchange. The plant simulator does the same from the field
side. The HMI asks `plc-iomgr` for a snapshot of the I/O, and reads the
plant picture and the scan timings from shared memory under a sequence
lock, so the controller never waits for a screen.

All in C for QNX 8.0 (about 7,000 lines with the host unit tests), built
with `qcc` from the SDP and run on QNX 8.0 x86_64 in QEMU with KVM. The
logic (PLC program, I/O image rules, supervisor policy, Modbus and HTTP
parsing) is plain C with unit tests that run on the build host; the QNX
parts wrap it. The image is made with `mkqnximage` plus our own buildfile
snippets. The security policy started as `secpolgenerate` output and was
reviewed by hand. The 3D model is built by a Blender script at real size,
and the 3D page uses three.js, bundled so the target needs no internet.

### Evidence of QNX use

| QNX area | Where | What |
|---|---|---|
| Real-time services | [src/scan/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/scan/main.c) | `ChannelCreate`, `timer_create` with `SIGEV_PULSE_INIT`, `MsgReceivePulse` at `SCHED_FIFO` 50; `timer_getoverrun` counts missed periods; `trace_logi` marks each scan in the kernel trace |
| Message passing | [src/common/plc_io.h](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/common/plc_io.h), [src/scan/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/scan/main.c), [src/sim/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/sim/main.c) | the I/O exchange is one `devctl` message per scan; priority inheritance lets the I/O manager run at the caller's priority |
| Resource managers | [src/iomgr/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/iomgr/main.c) | `resmgr_attach` for `/dev/plc/io`; `iofunc` handlers for read, write and `devctl`; `io_close_ocb` drops the outputs when the controller's connection closes; `pulse_attach` + a timer pulse at priority 60 run the watchdog in the same dispatch loop |
| Microkernel isolation | [src/super/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/super/main.c), [src/common/supervise.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/common/supervise.c) | `procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH)` reports deaths; restart with back-off; a status request on a separate thread because a REPLY-blocked client of a channel with `_NTO_CHF_UNBLOCK` cannot be timed out |
| Security policies | [src/iomgr/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/iomgr/main.c), [src/super/main.c](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/src/super/main.c), [image/secpol-plc.txt](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/image/secpol-plc.txt), [image/secpol-system.txt](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/image/secpol-system.txt) | `secpol_check_permission` on every I/O request (class `plc_io`); `secpol_posix_spawnattr_settypeid` and `posix_spawnattr_setcred` start each process with its own type and user; `src/attack/main.c` tries the attacks |
| Boot customisation | [image/system_files.custom](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/image/system_files.custom), [image/post_start.custom](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/image/post_start.custom), [tools/build-image.sh](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/tools/build-image.sh) | `mkqnximage` image with the PLC started at boot; power-on to first scan 4.2 s, measured from the target's own clock |
| Tracing | [tools/load-test.sh](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/tools/load-test.sh), [tools/trace-report.py](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/tools/trace-report.py), [docs/load-test.txt](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/docs/load-test.txt) | `tracelogger` during the load test, decoded with `traceprinter`: scheduling latency of the scan thread under load |

Build and run instructions (QNX SDP 8.0, `qcc -Vgcc_ntox86_64`, QEMU x86_64)
are in the [README](https://github.com/bartoszmilewski-engineeringsupport/qnx-plc/blob/main/README.md#build).

## Challenges I ran into

- A hung I/O manager hangs its clients too. The supervisor asks
  `plc-iomgr` for its status with a message. If `plc-iomgr` hangs, that
  message never returns, and a kernel timeout does not help: a resource
  manager's channel asks for unblock pulses, so the client stays
  REPLY-blocked until the server answers. The fix is to ask from a separate
  thread and kill `plc-iomgr` when an answer is 200 ms late.
- A false alarm on 2 CPUs: the supervisor killed a healthy I/O manager
  every 10 to 60 seconds. The status thread could record its start time a
  moment after the main loop read the clock on the other CPU, so `now -
  start` wrapped around to a huge number. One comparison, rewritten as
  `now > start + timeout`, fixed it.
- One slow web client could stall the HMI. The HMI serves one request
  at a time, which keeps it simple and keeps it off the controller's back.
  But a client reading a few bytes at a time kept restarting the send
  timeout. Now each whole reply has a deadline (1 s for the API, 5 s for
  files), tested with a client reading at 10 KB/s.
- Writing a security policy for the whole system. The PLC's own rules
  are short, but procnto, the network stack, sshd and the shell need rules
  too. I built an image that records what every process uses
  (`secpolgenerate`), ran every function of the system through it (every
  HMI button, every Modbus function, crash and hang recovery, the load
  test), then reviewed the result line by line.
- Measuring inside two hypervisors. The target runs in QEMU
  inside a Proxmox VM, and the worst scan intervals (±0.8 ms) looked bad.
  The kernel trace showed QNX itself never kept the scan waiting more than
  42 µs; the rest was the hypervisors taking the whole guest away.

## Accomplishments I'm proud of

- Power-on to a PLC in control in 4.2 s.
- 0 late scans in a load test with 8 CPU hogs and network floods.
- 10 of 10 attacks from a compromised network service refused.
- Every failure I could think of (crash, hang, endless loop at real-time
  priority, I/O manager crash or hang, crash loop) ends with the outputs
  safe, and the line never restarts by itself.
- Operator screens that follow ISA-101 and ISA-18.2: grey, with colour kept
  for alarms, as a plant's HMI standard would ask.

## What I learned

On QNX, a driver is just a server process, and that changes how you design
for failure: the kernel already knows when a client is gone, so the safe
state is a close handler instead of a heartbeat protocol. I learned how
much pulse priorities matter (a watchdog must sit above everything it
watches), what REPLY-blocked really means for timeouts, and how QNX 8.0
security policies give each process a type that a resource manager can
check on every request.

## What's next

- A real fieldbus driver as the field side of `/dev/plc/io`, in place of
  the simulator, on real hardware such as a Raspberry Pi 4.
- Retained data (counters, settings) that survive a restart of the PLC.
- Loading the PLC program at run time instead of compiling it in.

## How AI was used

I designed the system: the process split, the safety behaviour, the conveyor
logic and the tests. Much of the code, the web pages and the Blender script
were written with Claude Code (an AI coding assistant) working under my
direction. Every result in this write-up was run and measured on the QNX
target. The codelab was written the same way, and every command and output
in it comes from a real run on a fresh QNX 8.0 image.

The demo video was made the same way: Claude Code drove the screen
recordings and the edit, and helped write the narration. The voice-over is
AI text-to-speech (Runway, with the ElevenLabs eleven_v4 model). Everything
on screen is the real system running on QNX 8.0 in QEMU, recorded live.

## Built with

`c` `qnx` `qnx-sdp-8.0` `qemu` `kvm` `mkqnximage` `secpol` `modbus-tcp`
`python` `three.js` `blender` `esbuild`
