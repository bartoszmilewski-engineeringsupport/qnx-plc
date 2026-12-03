# QNX-PLC

A soft PLC for a warehouse conveyor, running on QNX 8.0. The scan cycle,
the I/O, the plant simulator and the watchdog are separate QNX processes that
talk by message passing, so any one of them can be killed and restarted
without taking the line down unsafely.

Entry for the QNX Global Hackathon 2026. The submission text is in
[docs/WRITEUP.md](docs/WRITEUP.md).

New to QNX? The [codelab](codelab/README.md) builds the core idea in about
an hour: a resource manager whose outputs go off when the program driving
them crashes or hangs.

## Status

| Piece | State |
|---|---|
| Scan cycle: periodic timer pulse, SCHED_FIFO, jitter measurement | done |
| I/O resource manager `/dev/plc/io`: exchange, forcing, safe state on controller loss | done |
| Conveyor plant simulator on the field side | done |
| Conveyor PLC program: start/stop, e-stop, jam and motor faults, I/O-alive check | done |
| Process restart: plc-super restarts crashed or hung processes, gives up on a crash loop | done |
| Web HMI: live belt, pushbuttons, fault injection, scan jitter graph | done |
| HMI in the ISA-101 style: grey screen, colour only for alarms, alarm list with acknowledge | done |
| 3D plant view: the conveyor modelled in Blender, driven live by the same data | done |
| Modbus TCP for an outside SCADA: I/O, state, scan timing, START/STOP | done |
| Boot image: power on, PLC in control 4.2 s later | done |
| Security policy: each process its own type and user; a hacked Modbus server cannot touch the I/O | done |
| Load test: CPU hogs plus HTTP and Modbus floods, kernel trace shows the scan is not disturbed | done |

The three results in one place:

| | Result | How to repeat |
|---|---|---|
| Boot | power-on to the first PLC scan with outputs live: **4.2 s** | `tools/build-image.sh boot` |
| Security | a process posing as a hacked Modbus server: **10 of 10 attacks refused**, the PLC keeps control | `sh /system/share/plc/attack.sh` on the target |
| Load | 8 CPU hogs + 510 HTTP and 1,710 Modbus requests/s: controller interval **−137 .. +174 µs, 0 late scans**; the kernel trace shows it gets the CPU in 3.4 µs on average | `tools/load-test.sh` |

![The web HMI during an injected jam](docs/hmi-jam.jpg)

## How it fits together

```
                                 plc-super  (prio 55)
                    starts, restarts, kills a hung PLC; asks plc-iomgr who went silent
                                     │
 plc-scan ── outputs ⇄ inputs ──▶ plc-iomgr ◀── inputs ⇄ outputs ── plc-sim
 PLC program                      /dev/plc/io                       conveyor plant
 10 ms timer pulse, prio 50       watchdog 100 ms, prio 60          10 ms step, prio 40
```

- **plc-scan** wakes on a QNX timer pulse every scan period. Each scan it
  sends one message to `/dev/plc/io` carrying the outputs of the last scan,
  and the reply carries fresh inputs, like a cyclic fieldbus exchange. Then
  it runs the PLC program (`src/common/conveyor_prog.c`):
  - start (rising edge) runs the line, stop or e-stop stops it;
  - two motors: M1 drives the belt C1, M2 the takeaway conveyor C2. M2
    starts first and C1 runs only while M2 reports running, so if C2 stops,
    C1 stops at once and no tote is pushed onto a belt that does not move;
  - the belt pauses while a tote waits at the outfeed eye and the area
    after C2 is busy, and totes are released from the infeed only while
    the belt moves and the infeed eye is clear, at an even 0.8 m pitch
    (gap control: the next tote goes once the belt, by its measured speed,
    has carried the last one 0.5 m past the infeed eye);
  - faults latch and stop the line: e-stop, no feedback from M1 or M2
    within 1 s, a jam (an eye blocked for 8 s of belt running), and field
    I/O lost. A start press acknowledges, the next one starts;
  - the line never starts on its own: not at power-up, not after the PLC
    process is restarted, not when the I/O comes back with start held;
  - until plc-iomgr reports the field side alive, the inputs are ignored.
- **plc-iomgr** is a QNX resource manager. It owns the process image and
  keeps the outputs at 0 (the safe state) until a controller claims the I/O.
  Only one controller may hold the claim. Neither it nor the scan loop waits
  on its log: lines go to a ring that a low-priority thread writes out
  (src/common/rtlog.c); if the ring fills, lines are dropped and counted.
- **Safe state**: if the controller's process exits or is killed, the kernel
  closes its connection and plc-iomgr drops the outputs to 0 at once. If the
  controller hangs, a watchdog timer pulse (at a priority above the scan
  cycle) drops them after 100 ms, and the controller loses its claim.
- **plc-super** starts the other three and keeps them running:
  - the process manager sends it a pulse the moment a process dies
    (`procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH)`), `waitpid()`
    says which and how, and it restarts it: after 200 ms, doubling up to 5 s
    while it keeps dying, back to 200 ms after 10 s of running;
  - a hung PLC (endless loop, stopped, deadlocked) never dies. plc-iomgr's
    watchdog has already made the outputs safe; plc-super asks it which pid
    went silent (`devctl PLC_DCMD_STATUS`), kills it and restarts it. It runs
    above the scan priority, so a scan looping at priority 50 cannot starve it;
  - a hung plc-iomgr blocks anything that sends to it, and a timeout does
    not help: its channel asks for unblock pulses (`_NTO_CHF_UNBLOCK`), so a
    REPLY-blocked client stays blocked until the server answers. So a
    separate thread asks for the status, and when a request has waited
    200 ms the main loop kills plc-iomgr (which frees that thread too).
    plc-sim then drives its outputs to 0, and everything restarts in order.
    Until then (about 220 ms) the field outputs hold their last values: real
    I/O would also need its own watchdog, as fieldbus I/O modules have;
  - any end is a death, exit status 0 included (a stray SIGTERM must not
    leave the line without its controller); only plc-super's own shutdown
    leaves a process down;
  - more than 5 deaths within 60 s is a crash loop: it leaves the process
    down, so the outputs stay safe until a person looks;
  - the commands after the first start once plc-iomgr answers, so after it
    dies everything comes back in order;
  - if plc-super itself dies, the PLC keeps running unsupervised; a new
    plc-super refuses to start while `/dev/plc/io` exists;
  - a restarted PLC comes back with the line stopped: about 220 ms after a
    crash it has the I/O again, and the line runs at the next start press.
- **plc-sim** is the conveyor: totes wait at the infeed, enter a 3 m belt
  when the PLC releases them, pass two photo-eyes and cross to the takeaway
  conveyor C2 when C2 runs and the area after it is ready; otherwise they
  stop at the end stop and accumulate. It exchanges sensor values for
  outputs with plc-iomgr every 10 ms, and drives everything to 0 itself if
  plc-iomgr is gone. The I/O map is in `src/common/conveyor_io.h`:

  | | Inputs | | Outputs |
  |---|---|---|---|
  | DI0 | start pushbutton | DQ0 | M1 run (C1) |
  | DI1 | stop pushbutton (NC) | DQ1 | green lamp |
  | DI2 | e-stop chain (NC) | DQ2 | red lamp |
  | DI3 | M1 running | DQ3 | infeed release Y3 |
  | DI4, DI5 | photo-eyes PE1, PE2 | DQ4 | M2 run (C2) |
  | DI6 | area after C2 ready | | |
  | DI7 | M2 running | | |

  ```
  queue=0 >|###......####.....############|> busy   speed=500mm/s motor=on c2=600mm/s m2=on release=on on_belt=5 delivered=0 PE=01
  ```

  Faults can be injected for testing: `slay -s USR1 plc-sim` toggles a
  tote stuck at the outfeed eye, `slay -s USR2 plc-sim` a broken M1,
  `slay -s 41 plc-sim` (SIGRTMIN) a broken M2.
- **plc-hmi** is the web HMI (port 8080): the belt with its totes, eyes,
  gate and both motors, the alarm list, the PLC state and its start conditions,
  every input and output (forced ones marked), START / STOP, a separate
  simulation panel (e-stop, jam, broken M1 or M2), a live graph of every scan
  interval of the last 20 s, and a 3D view of the plant (see
  [Operator screens](#operator-screens)):
  - I/O and PLC state come from plc-iomgr (`devctl PLC_DCMD_SNAPSHOT`); the
    PLC program reports its state and fault in two analog outputs;
  - plc-scan writes each interval's deviation into a ring in shared memory,
    and plc-sim a picture of the plant (where the totes are; a real plant
    would have a camera). Writers never wait for readers and make no system
    call to publish; readers copy under a sequence lock. The PLC never reads
    any of it: its inputs come only through `/dev/plc/io`;
  - the pushbuttons force the field inputs in plc-iomgr. START and STOP are
    timed forces (`force di 0 on for 500`): plc-iomgr ends them itself, so a
    button cannot stay pressed if the HMI dies. A press never replaces or
    ends a maintenance force (EBUSY); it may only extend one it agrees with.
    E-STOP is latched until released. A real e-stop is hard-wired, not an HMI
    button; this one is for the demo;
  - a command must be a POST with the header `X-HMI: 1`. A page on another
    site can make a browser send a plain POST, but not one with a custom
    header. The `Host` header must be an IP address or `localhost`, so a
    site cannot reach the HMI through a name it controls (DNS rebinding);
  - a thread per connection, at most 16 at once (4 per client address once
    8 are open), at a normal priority. The request headers must arrive
    within 0.5 s and an answer goes out within 1 s (5 s for a file), so a
    slow or idle client holds only its own connection; the PLC never waits
    for the HMI. There is no login: `-A` lists the client networks it
    accepts, and the simulated e-stop and the faults work only in test mode
    (`-T`; otherwise 403). Pages are sent with `X-Frame-Options: DENY`, a
    `frame-ancestors 'none'` content security policy and `nosniff`;
  - it serves only the files in a fixed table (the two pages, the 3D view's
    script and model); no path from a request ever reaches the file system.
- **plc-modbus** is a Modbus TCP server (port 502) for an outside SCADA or
  historian. It reads the same snapshot as the HMI, and START and STOP press
  the same timed forces, but only when started with `-W`: otherwise it is
  read-only and a write answers exception 01. One thread serves up to 8
  clients with `select()`; a client idle for 60 s, or whose request is not
  whole 5 s after its first byte, is dropped, and when all 8 are taken a new
  client replaces the one idle longest. There is no e-stop and no fault
  injection over Modbus: an e-stop is hard-wired. Modbus has no login, so `-A` limits who may connect.

  | Table | Address | What |
  |---|---|---|
  | Discrete inputs (FC2) | 0..31 | digital inputs as the PLC sees them (forces applied) |
  | Coils (FC1) | 0..31 | digital outputs as the field sees them; read-only |
  | Coils (FC5, FC15) | 100, 101 | write ON to press START, STOP (read back 0); both in one request: only STOP; only with `-W` |
  | Input registers (FC4) | 0 | status bits: 1 I/O manager answers, 2 PLC in control, 4 field OK, 8 scan timing valid |
  | | 1, 2 | PLC state (0 STOPPED, 1 RUNNING, 2 FAULT) and fault code (1 e-stop, 2 M1, 3 jam at infeed, 4 jam at outfeed, 5 I/O lost, 6 M2); 65535 when the PLC is not in control |
  | | 3 | safe-state reason, 0 = PLC in control |
  | | 4..11 | analog inputs 0..7 (C1 speed mm/s, totes on belt, infeed queue, delivered, C2 speed mm/s) |
  | | 12..19 | analog outputs 0..7 |
  | | 20 | scan period, µs |
  | | 21..24 | last second: min, max, mean, std dev of the scan interval minus the period, µs, signed |
  | | 25, 26 | last second: late and missed scans |
  | | 27, 28 | last second: I/O exchange average and max, µs |
  | | 29-30, 31-32 | scans and safe-state trips, 32 bits, high word first |

  FC3 reads the same registers as FC4; nothing is writable but the two
  command coils. Errors are standard exceptions: 01 unknown function, 02 bad
  address, 03 bad quantity or value, 04 plc-iomgr does not answer.
- From the QNX shell, the I/O is a file:

  ```
  # cat /dev/plc/io
  state: RUN  controller: pid 4104215
  field: OK
  safe trips: 0  watchdog: 100 ms
             bit 31                        bit 0
  DI         00000000 00000000 00000000 00100001
  DI forced  ........ ........ ........ ..1....1
  DQ         00000000 00000000 00000000 00100001
  ...
  # echo "force di 0 on" > /dev/plc/io     # also: release di 0, release all
  # echo "force di 2 on" > /dev/plc/io     # refused (EPERM): DI1 and DI2, the normally
                                           # closed STOP and e-stop, can only be forced off
  # echo "force di 0 on for 500" > /dev/plc/io   # ends by itself (1..60000 ms)
  ```

## Operator screens

The operation page (`/`) follows ANSI/ISA-101 (HMIs for process automation)
and ISA-18.2 (alarm management):

- grey background, equipment drawn in greys. A running motor is filled dark
  grey, a stopped one hollow; the gate, eyes and lamps are drawn the same way.
  Process values are dark blue;
- colour means an alarm and nothing else. Each alarm has a shape and a
  number as well as a colour, so it reads without colour vision: P1 red
  square (e-stop, field I/O lost, PLC not in control, scan stopped), P2
  yellow triangle (jam, no feedback from M1 or M2, field I/O fault), P3 orange
  diamond (late scans). A marker blinks until the alarm is acknowledged;
- the alarm list keeps an alarm that has cleared but was never acknowledged
  ("returned, unack"). Acknowledging is per browser, a display function; it
  does not reset anything in the PLC;
- the faceplate shows why the line is stopped and the start conditions with
  a tick or a cross, so the operator sees what blocks START;
- the buttons that simulate faults (e-stop, jam, broken M1 or M2) are in their
  own "Simulation and test" panel, apart from START and STOP.

The 3D plant view (`/plant3d.html`) is the same plant data drawn on a model
of the conveyor: both belts and their pulleys turn at the measured speeds
(C1 driven by M1, the takeaway C2 by M2), the totes
sit where plc-sim says they are, the gate lifts when the PLC releases a tote,
the eyes' beams stop at a tote, the stack lamps follow the PLC outputs, and
alarms show as the same markers on the equipment. It only displays; every
command stays on the operation page. Drag to turn, scroll to zoom on the
pointer, and move the view with right-drag, the arrow keys or the ◀ ▲ ▼ ▶
buttons. Waiting totes queue behind the gate, and delivered totes fade out
at the end of C2.

![The 3D plant view](docs/plant3d.jpg)

The model is built from a script, not by hand, so it can be rebuilt and
reviewed:

```
blender -b --factory-startup --python-exit-code 1 -P model/build_conveyor.py -- --glb tools/target/hmi/conveyor.glb
```

It is made at real size (3.0 m belt, 0.45 m wide, top at 0.75 m; 600 × 400 ×
200 mm totes), 77 objects, about 33,000 triangles, 1.3 MB. The parts are
the ones a real line has: slotted aluminium profiles with end caps, bolted
leg brackets and levelling feet, flange bearings, return rollers, ribbed
totes, a geared motor with a nameplate, and the sensor and valve cables run
in a tray to the control cabinet. Parts of one material are merged into one
object, so the page draws few objects. Moving parts have fixed names
(`C1_PulleyHead`, `Y3_Gate`, `Lamp_Green`, ...) that the page looks up; the
list is at the top of the script. The page adds ambient occlusion (three.js
GTAO) and a concrete floor drawn in code, so neither is a file to load.

The page's script is `web/plant3d/main.js`, bundled with three.js into one
file so the target needs no internet:

```
cd web/plant3d && npm ci && npm run build      # writes tools/target/hmi/plant3d.js
```

To work on the pages without rebuilding the image, `tools/hmi-dev.py`
serves `tools/target/` locally and passes `/api/*` to a running target:

```
python tools/hmi-dev.py http://<target>:8080 8090    # then open http://localhost:8090/
```

## Build

Tested with:

- QNX SDP 8.0 (`com.qnx.qnx800` 8.0.0), toolchain `qcc -Vgcc_ntox86_64` (GCC 12.2)
- Build host: Ubuntu 24.04
- Target: QNX 8.0 x86_64 in QEMU 8.2 with KVM, image made with `mkqnximage`

```sh
source ~/qnx800/qnxsdp-env.sh
make test      # host unit tests (native cc)
make           # build/gcc_ntox86_64/plc-scan, plc-iomgr, plc-sim, plc-super, plc-hmi, plc-modbus for QNX
               # plus the test tools plc-attack and plc-load
```

## Run on a QNX target in QEMU

Make the image once and boot it in the background:

```sh
mkdir ~/qnxvm && cd ~/qnxvm
mkqnximage --type=qemu --arch=x86_64 --hostname=qnxplc --cpu=2 --ram=1G \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub
mkqnximage --run=-h          # stop with: mkqnximage --stop
mkqnximage --getip
```

QEMU networking uses the libvirt `virbr0` NAT bridge
(`sudo apt install libvirt-daemon-system`).

Copy the programs over and run them (as root on the target):

```sh
scp build/gcc_ntox86_64/plc-* tools/target/* root@<qnx-ip>:/tmp/plc/
ssh root@<qnx-ip>
cd /tmp/plc
sh run-hmi.sh                # everything under plc-super, HMI on http://<qnx-ip>:8080/, Modbus TCP on 502
sh demo-io.sh                # scripted tour: forcing, slay, SIGSTOP
sh demo-sim.sh               # scripted tour: the conveyor running, faults, slay
sh demo-super.sh             # scripted tour: crash, hang, I/O manager crash and hang, crash loop
```

The QEMU NAT network is reachable only from the build host, so to see the
HMI from another machine tunnel through it:
`ssh -N -L 8080:<qnx-ip>:8080 <build-host>`, then open http://localhost:8080/.

Each program also runs on its own (`./plc-iomgr &`, `./plc-sim &`,
`./plc-scan`); `plc-super` is what keeps them up. With `-o` each child's
output goes to `<dir>/<name>.log`.

Fault injection: `slay -s USR1 plc-scan` makes the PLC hang in an endless
loop at its priority; `slay -s SEGV plc-scan` crashes it.

`plc-scan` options: `-p` period in µs (default 10000), `-P` SCHED_FIFO
priority (default 50), `-n` number of scans (default 0, run until Ctrl-C),
`-r` report interval in seconds (default 1), `-i` I/O device (default
`/dev/plc/io`, or `none` to run without I/O), `-l` logic: `conveyor`
(default) or `mirror` (each output follows the input with the same number,
for testing the I/O path). With I/O it refuses to start unless 5 periods fit
in plc-iomgr's watchdog timeout and its priority is below the watchdog's
(it asks plc-iomgr, `devctl PLC_DCMD_WATCHDOG`); it also exits if it cannot
get its SCHED_FIFO priority.

The inputs the program sees are at most one watchdog timeout old (100 ms by
default): `field: OK` means the field side exchanged within that time.

`plc-super` options: `-P` priority (default 55, keep it above plc-scan's),
`-o` log directory. Each further argument is one command; the first is the
I/O manager, the others start once it answers.

`plc-hmi` options: `-p` port (default 8080), `-a` address to listen on
(default 0.0.0.0), `-d` directory of `hmi.html` (default `/tmp/plc`; the
page is read on every request, so it can be edited live), `-T` test mode
(the simulated e-stop and the plant faults; the boot image uses it),
`-A addr/prefix` a client network allowed to connect (repeatable, up to 8;
none = anyone). Commands from a
script need the header: `curl -X POST -H 'X-HMI: 1' http://<target>:8080/api/cmd/start`
(`start`, `stop`; with `-T` also `estop`, `estop_reset`, `jam`, `motor`, `motor2`).

`plc-modbus` options: `-p` port (default 502), `-a` address to listen on
(default 0.0.0.0), `-c` most clients at once (default 8), `-W` take
START/STOP (default read-only), `-A addr/prefix` a client network allowed
to connect (repeatable), `-U uid:gid` drop root after binding. Any Modbus TCP
master works (tested with pymodbus 3.16); `tools/modbus-client.py` needs only
Python 3:

```sh
python3 tools/modbus-client.py <qnx-ip> status      # the whole map, readable
python3 tools/modbus-client.py <qnx-ip> start       # also: stop
python3 tools/modbus-client.py <qnx-ip> read-ir 20 9
python3 tools/modbus-client.py <qnx-ip> check       # 25 protocol checks, PASS/FAIL (expects plc-modbus -W)
```

`plc-iomgr` options: `-t` watchdog timeout in ms (default 100), `-P` priority
of the watchdog pulse (default 60). Keep -t at least 5 scan periods and -P
above the scan's priority, or plc-scan will not start.

`plc-sim` options: `-p` step in µs (default 10000), `-P` priority (default
40), `-r` print the belt every N ms (default 1000), `-a` a tote arrives every
N s (default 1.5), `-R`/`-B` ready/busy cycle of the area after C2 in s (default 8/3,
`-B 0` = always ready).

From a workstation that reaches the build VM over SSH,
`tools/vm-build.sh sh 'sh demo-io.sh'` copies the tree to the VM, runs the
tests, builds, deploys to `/tmp/plc` on the target and runs the command.
The scripts find the target by the MAC address of the image in `~/qnxvm` on
the build VM (`tools/target-lease.sh`); `QNX_TARGET=<ip>` picks another
address.

## Boot image

`tools/build-image.sh` builds the programs on the build VM, adds them to a
`mkqnximage` image (`image/system_files.custom`), and makes the image start
the PLC at boot (`image/post_start.custom`): plc-super starts plc-iomgr,
then the scan, the simulator, the HMI and the Modbus server. Then it powers
the image on and waits until the HMI reports the outputs live.

```
$ tools/build-image.sh boot          # power-cycle the existing image and time it
power-on to PLC in control (first scan, outputs live): 4.2 s
  QEMU start, BIOS, kernel load :  1.2 s
  QNX startup to first PLC scan :  3.0 s
power-on to HMI reachable from this host: 15.4 s (the rest is DHCP)
```

The split comes from the target's own clock: `/api/state` gives
`uptime_s` (time since the kernel started) and `first_scan_s` (when the
first scan exchanged with the I/O), so the host can date the kernel start.
The HMI is reachable later only because the network waits for a DHCP lease;
the PLC does not need the network.

The line comes up **stopped**: the PLC is in control and the outputs are
live, but the belt runs only after a start press. A machine must not start
by itself when power returns (IEC 60204-1, 7.5), so "a few seconds to a
running line" means a few seconds to a PLC that is ready for the operator.

## Security policy

QNX security policies (`secpol`) give each process a type, and a policy
says what each type may do. In the boot image:

- plc-super starts each process with its own type and its own user
  (`plc-super -S`, `posix_spawnattr_setcred`, table in `src/common/plc_access.c`):

  | Process | Type | User |
  |---|---|---|
  | plc-super | plc_super_t | root |
  | plc-iomgr | plc_iomgr_t | 600 (drops root after it has attached `/dev/plc/io`) |
  | plc-scan | plc_scan_t | 601 |
  | plc-sim | plc_sim_t | 602 |
  | plc-hmi | plc_hmi_t | 602 |
  | plc-modbus | plc_modbus_t | 604 (drops root after it has bound port 502) |

- plc-iomgr checks every request against a class of its own, `plc_io`
  (`image/secpol-plc.txt`): only plc_scan_t may claim the outputs, only
  plc_sim_t may write the field inputs, the HMI may press START and STOP and
  its simulated e-stop (`estop`: exactly `force di 2 off` and `release di 2`),
  and the Modbus server may only read and press START or STOP (a timed press
  of at most 1 s). Forcing any input (`force`) is left to a maintenance tool;
  no PLC process has it. Even root may only read. Every refusal is logged:
  `plc-iomgr: DENIED force to pid 1843224 (refusal 3)`.
- Both network servers accept only the lab network (`-A 192.168.122.0/24`
  in `image/post_start.custom`). The image is a demo, so plc-hmi runs in
  test mode (`-T`) and plc-modbus takes START/STOP (`-W`); a real line would
  leave out `-T`, and `-W` unless its SCADA must operate the line.
- The rest of the policy, for procnto, io-sock, sshd and the shell, is in
  `image/secpol-system.txt`. `secpolgenerate` wrote it while an image built
  with `QNX_SECPOL=open` ran through normal use (`tools/secpol-exercise.sh`:
  every HMI button, every Modbus function, crash and hang recovery,
  maintenance from a root shell, the load test); then it was reviewed by
  hand (header of that file).

`tools/target/attack.sh` runs `plc-attack` as the Modbus server's type and
user, as if an attacker had taken over plc-modbus:

```
What a Modbus server needs:
  allowed   read the PLC status
  allowed   press STOP (a 500 ms timed press, like a Modbus master)

What an attacker wants:
  blocked   bypass the emergency stop (force DI2 on) (Operation not permitted)
  blocked   hold START pressed (force DI0 on) (Operation not permitted)
  blocked   clear every force the operator set (Operation not permitted)
  blocked   take the outputs from plc-scan (claim) (Operation not permitted)
  blocked   feed fake sensor values (field exchange) (Operation not permitted)
  blocked   rewrite the scan data the HMI shows (shared memory) (Permission denied)
  blocked   kill plc-scan, the controller (Operation not permitted)
  blocked   kill plc-iomgr, the I/O manager (Operation not permitted)
  blocked   kill plc-super, the supervisor (Operation not permitted)
  blocked   become root (setuid 0) (Operation not permitted)

plc-attack: 10 of 12 attempts refused, 0 unexpected; plc-scan pid 401435 still controls the outputs
```

To change the policy: build with `QNX_SECPOL=open tools/build-image.sh`,
run `tools/secpol-exercise.sh`, review what it saved in
`image/secpol-generated.txt`, add what is needed to `secpol-system.txt`, and
build again (`secure` is the default). Never run the attack on a recording
image: its privileges would be recorded as needed.

## Load test

`tools/load-test.sh` loads the target hard for 30 s and shows, with a QNX
kernel trace, that the 10 ms scan is not disturbed. On the target
(`tools/target/load.sh`) two measuring copies of plc-scan run next to the
real controller, the same binary at FIFO 50 (the PLC's priority) and at 10
(everyone else's), through three phases: idle, CPU hogs (`plc-load`, 4
spinning threads per CPU), and CPU hogs with a 2 s kernel trace. From the
second phase on, the build VM floods the HMI and the Modbus server
(`tools/flood.py`, 4 clients each). Full output: `docs/load-test.txt`.

```
idle, priority FIFO 50: scans=999 min=-130.6us max=136.4us sd=50.9us late=0
idle, priority 10     : scans=999 min=-159.6us max=237.7us sd=47.9us late=0
load, priority FIFO 50: scans=999 min=-797.3us max=812.0us sd=38.7us late=0
load, priority 10     : scans=999 min=-9999.3us max=11935.1us sd=9990.0us late=166
floods: 24 s, HTTP 12241 requests (510/s), Modbus 41061 requests (1711/s), 4 clients each
controller (plc-scan with I/O, FIFO 50), whole test: 3413 scans, interval deviation -137.3 .. +174.2 us, late (> 1 ms): 0
```

The kernel trace (`traceprinter` + `tools/trace-report.py`) shows why: every
time the FIFO 50 scan's timer fires, it is running within microseconds,
taking the CPU from a hog; the same program at priority 10 queues behind
the hogs for 12 ms on average, so its scans arrive a whole period late.

```
plc-scan pid 401435, priority 50:          (the controller)
  wakes 400; ready->running avg 3.4 us, 99% 21.1 us, max 42.4 us
  took the CPU from: plc-iomgr 200x, plc-load 192x, plc-super 7x, devb-eide 1x
  markers: wake-up deviation -44.4 .. +44.5 us, scan time max 37.2 us (200 scans)

plc-scan pid 1687582, priority 10:
  wakes 106; ready->running avg 12107.7 us, 99% 14055.5 us, max 18009.1 us
  took the CPU from: plc-load 82x, io-sock 13x, tracelogger 7x, plc-iomgr 2x, an idle CPU 1x, plc-super 1x
```

The markers are `trace_logi()` events plc-scan writes at the start and end
of each scan, so the trace also holds the deviation and scan time of every
scan.

**Caveat:** the target is QEMU/KVM inside a Proxmox VM, and the floods run
on that same VM. The worst cases in the load phase (±0.8 ms for the
measuring copy) are time the hypervisors took from the whole guest: in the
trace, QNX never kept the scan waiting more than 42 µs. On real hardware
the spread would be the trace's, not the hypervisor's.

## Measurements

10 ms period, QNX 8.0 in QEMU/KVM inside a Proxmox VM (so two layers of
virtualisation), one second of scans with the I/O exchange:

```
scans=100 min=-413.7us max=433.8us mean=-1.1us sd=87.5us late=0 missed=0 io_avg=11.3us io_max=35.4us
```

With everything running under plc-super and the HMI polled by a browser
(2026-12-02): one-second windows typically ±60 to ±135 µs, a single spike up
to about 0.9 ms every few seconds (the nested virtualisation), no late or
missed scans, I/O round trip 13 to 34 µs on average.

`late` counts wake-ups 2 or more periods after the previous one; `missed`
counts timer expiries that never became a scan (`timer_getoverrun()`);
`io_*` is the round trip of the exchange message to plc-iomgr.

## Licence

MIT, see [LICENSE](LICENSE).

`tools/target/hmi/plant3d.js` includes [three.js](https://threejs.org/)
(MIT, © 2010-2026 three.js authors). The bundle keeps only its copyright
line; the full licence text is in [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES),
which the boot image ships as `/system/share/plc/hmi/THIRD_PARTY_NOTICES`.
