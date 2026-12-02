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
| Conveyor plant simulator | next |
| Process restart (high-availability manager) | planned |
| Web HMI / Modbus TCP, live jitter graph | planned |

## How it fits together

```
 plc-scan  ── devctl: outputs ⇄ inputs, once per scan ──▶  plc-iomgr  ◀── field side
 (SCHED_FIFO 50,                                          /dev/plc/io     (simulator,
  10 ms timer pulse)                                      watchdog 100 ms  later)
```

- **plc-scan** wakes on a QNX timer pulse every scan period. Each scan it
  sends one message to `/dev/plc/io` carrying the outputs of the last scan,
  and the reply carries fresh inputs, like a cyclic fieldbus exchange. Then
  it runs the PLC program.
- **plc-iomgr** is a QNX resource manager. It owns the process image and
  keeps the outputs at 0 (the safe state) until a controller claims the I/O.
  Only one controller may hold the claim.
- **Safe state**: if the controller's process exits or is killed, the kernel
  closes its connection and plc-iomgr drops the outputs to 0 at once. If the
  controller hangs, a watchdog timer pulse (at a priority above the scan
  cycle) drops them after 100 ms, and the controller loses its claim.
- From the QNX shell, the I/O is a file:

  ```
  # cat /dev/plc/io
  state: RUN  controller: pid 4104215
  safe trips: 0  watchdog: 100 ms
             bit 31                        bit 0
  DI         00000000 00000000 00000000 00100001
  DI forced  ........ ........ ........ ..1....1
  DQ         00000000 00000000 00000000 00100001
  ...
  # echo "force di 0 on" > /dev/plc/io     # also: release di 0, release all
  ```

## Build

Tested with:

- QNX SDP 8.0 (`com.qnx.qnx800` 8.0.0), toolchain `qcc -Vgcc_ntox86_64` (GCC 12.2)
- Build host: Ubuntu 24.04
- Target: QNX 8.0 x86_64 in QEMU 8.2 with KVM, image made with `mkqnximage`

```sh
source ~/qnx800/qnxsdp-env.sh
make test      # host unit tests (native cc)
make           # build/gcc_ntox86_64/plc-scan and plc-iomgr for QNX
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
./plc-iomgr &
./plc-scan -r 1              # Ctrl-C to stop; outputs go safe
sh demo-io.sh                # scripted tour: forcing, slay, SIGSTOP
```

`plc-scan` options: `-p` period in µs (default 10000), `-P` SCHED_FIFO
priority (default 50), `-n` number of scans (default 0, run until Ctrl-C),
`-r` report interval in seconds (default 1), `-i` I/O device (default
`/dev/plc/io`, or `none` to run without I/O).

`plc-iomgr` options: `-t` watchdog timeout in ms (default 100), `-P` priority
of the watchdog pulse (default 60).

From a workstation that reaches the build VM over SSH,
`tools/vm-build.sh sh 'sh demo-io.sh'` copies the tree to the VM, runs the
tests, builds, deploys to `/tmp/plc` on the target and runs the command.

## Measurements

10 ms period, QNX 8.0 in QEMU/KVM inside a Proxmox VM (so two layers of
virtualisation), one second of scans with the I/O exchange:

```
scans=100 min=-413.7us max=433.8us mean=-1.1us sd=87.5us late=0 missed=0 io_avg=11.3us io_max=35.4us
```

`late` counts wake-ups 2 or more periods after the previous one; `missed`
counts timer expiries that never became a scan (`timer_getoverrun()`);
`io_*` is the round trip of the exchange message to plc-iomgr.

## Licence

MIT, see [LICENSE](LICENSE).
