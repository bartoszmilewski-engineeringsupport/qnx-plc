# QNX-PLC

A soft PLC for a warehouse conveyor, running on QNX 8.0. The scan cycle,
the I/O, the plant simulator and the watchdog are separate QNX processes that
talk by message passing, so any one of them can be killed and restarted
without taking the line down unsafely.

Entry for the QNX Global Hackathon 2026.

## Status

| Piece | State |
|---|---|
| Scan cycle: periodic timer pulse, SCHED_FIFO, jitter measurement | done |
| I/O resource manager `/dev/plc/io`: exchange, forcing, safe state on controller loss | done |
| Conveyor plant simulator on the field side | done |
| Conveyor PLC program: start/stop, e-stop, jam and motor faults, I/O-alive check | done |
| Process restart: plc-super restarts crashed or hung processes, gives up on a crash loop | done |
| Web HMI: live belt, pushbuttons, fault injection, scan jitter graph | done |
| Modbus TCP for an outside SCADA: I/O, state, scan timing, START/STOP | done |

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
  - the belt pauses while a tote waits at the outfeed eye for a busy
    downstream conveyor, and totes are released from the infeed only while
    the belt moves and the infeed eye is clear;
  - faults latch and stop the line: e-stop, no motor feedback within 1 s, a
    jam (an eye blocked for 8 s of belt running), and field I/O lost. A start
    press acknowledges, the next one starts;
  - the line never starts on its own: not at power-up, not after the PLC
    process is restarted, not when the I/O comes back with start held;
  - until plc-iomgr reports the field side alive, the inputs are ignored.
- **plc-iomgr** is a QNX resource manager. It owns the process image and
  keeps the outputs at 0 (the safe state) until a controller claims the I/O.
  Only one controller may hold the claim.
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
  - more than 5 deaths within 60 s is a crash loop: it leaves the process
    down, so the outputs stay safe until a person looks;
  - the commands after the first start once plc-iomgr answers, so after it
    dies everything comes back in order;
  - if plc-super itself dies, the PLC keeps running unsupervised; a new
    plc-super refuses to start while `/dev/plc/io` exists;
  - a restarted PLC comes back with the line stopped: about 220 ms after a
    crash it has the I/O again, and the line runs at the next start press.
- **plc-sim** is the conveyor: totes wait at the infeed, enter a 3 m belt
  when the PLC releases them, pass two photo-eyes and leave at the end when
  the downstream conveyor is ready; when it is busy they stop at the end
  stop and accumulate. It exchanges sensor values for outputs with
  plc-iomgr every 10 ms, and drives everything to 0 itself if plc-iomgr is
  gone. The I/O map is in `src/common/conveyor_io.h`.

  ```
  queue=0 >|###......####.....############|> busy   speed=500mm/s motor=on release=on on_belt=5 delivered=0 PE=01
  ```

  Faults can be injected for testing: `slay -s USR1 plc-sim` toggles a
  tote stuck at the outfeed eye, `slay -s USR2 plc-sim` a broken motor.
- **plc-hmi** is the web HMI (port 8080): the belt with its totes, eyes,
  lamps and motor, the PLC state and fault, every input and output (forced
  ones marked), START / STOP / E-STOP, buttons that inject a jam or a broken
  motor, and a live graph of every scan interval of the last 20 s:
  - I/O and PLC state come from plc-iomgr (`devctl PLC_DCMD_SNAPSHOT`); the
    PLC program reports its state and fault in two analog outputs;
  - plc-scan writes each interval's deviation into a ring in shared memory,
    and plc-sim a picture of the plant (where the totes are; a real plant
    would have a camera). Writers never wait for readers and make no system
    call to publish; readers copy under a sequence lock. The PLC never reads
    any of it: its inputs come only through `/dev/plc/io`;
  - the pushbuttons force the field inputs in plc-iomgr. START and STOP are
    timed forces (`force di 0 on for 500`): plc-iomgr ends them itself, so a
    button cannot stay pressed if the HMI dies. E-STOP is latched until
    released. A real e-stop is hard-wired, not an HMI button; this one is
    for the demo;
  - a command must be a POST with the header `X-HMI: 1`. A page on another
    site can make a browser send a plain POST, but not one with a custom
    header. The `Host` header must be an IP address or `localhost`, so a
    site cannot reach the HMI through a name it controls (DNS rebinding);
  - one request at a time, at a normal priority, and at most 1 s each: the
    PLC never waits for the HMI. There is no login, so keep it on a trusted
    network.
- **plc-modbus** is a Modbus TCP server (port 502) for an outside SCADA or
  historian. It reads the same snapshot as the HMI, and START and STOP press
  the same timed forces. One thread serves up to 8 clients with `select()`;
  a client idle for 60 s is dropped. There is no e-stop and no fault
  injection over Modbus: an e-stop is hard-wired. Modbus has no login, so
  keep it on a trusted network.

  | Table | Address | What |
  |---|---|---|
  | Discrete inputs (FC2) | 0..31 | digital inputs as the PLC sees them (forces applied) |
  | Coils (FC1) | 0..31 | digital outputs as the field sees them; read-only |
  | Coils (FC5, FC15) | 100, 101 | write ON to press START, STOP (read back 0); both in one request: only STOP |
  | Input registers (FC4) | 0 | status bits: 1 I/O manager answers, 2 PLC in control, 4 field OK, 8 scan timing valid |
  | | 1, 2 | PLC state (0 STOPPED, 1 RUNNING, 2 FAULT) and fault code; 65535 when the PLC is not in control |
  | | 3 | safe-state reason, 0 = PLC in control |
  | | 4..11 | analog inputs 0..7 (belt speed mm/s, totes on belt, infeed queue, delivered) |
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
  # echo "force di 0 on for 500" > /dev/plc/io   # ends by itself (1..60000 ms)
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
for testing the I/O path).

The inputs the program sees are at most one watchdog timeout old (100 ms by
default): `field: OK` means the field side exchanged within that time.

`plc-super` options: `-P` priority (default 55, keep it above plc-scan's),
`-o` log directory. Each further argument is one command; the first is the
I/O manager, the others start once it answers.

`plc-hmi` options: `-p` port (default 8080), `-a` address to listen on
(default 0.0.0.0), `-d` directory of `hmi.html` (default `/tmp/plc`; the
page is read on every request, so it can be edited live). Commands from a
script need the header: `curl -X POST -H 'X-HMI: 1' http://<target>:8080/api/cmd/start`
(`start`, `stop`, `estop`, `estop_reset`, `jam`, `motor`).

`plc-modbus` options: `-p` port (default 502), `-a` address to listen on
(default 0.0.0.0), `-c` most clients at once (default 8). Any Modbus TCP
master works (tested with pymodbus 3.16); `tools/modbus-client.py` needs only
Python 3:

```sh
python3 tools/modbus-client.py <qnx-ip> status      # the whole map, readable
python3 tools/modbus-client.py <qnx-ip> start       # also: stop
python3 tools/modbus-client.py <qnx-ip> read-ir 20 9
python3 tools/modbus-client.py <qnx-ip> check       # 20 protocol checks, PASS/FAIL
```

`plc-iomgr` options: `-t` watchdog timeout in ms (default 100), `-P` priority
of the watchdog pulse (default 60).

`plc-sim` options: `-p` step in µs (default 10000), `-P` priority (default
40), `-r` print the belt every N ms (default 1000), `-a` a tote arrives every
N s (default 2), `-R`/`-B` downstream ready/busy cycle in s (default 8/3,
`-B 0` = always ready).

From a workstation that reaches the build VM over SSH,
`tools/vm-build.sh sh 'sh demo-io.sh'` copies the tree to the VM, runs the
tests, builds, deploys to `/tmp/plc` on the target and runs the command.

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
