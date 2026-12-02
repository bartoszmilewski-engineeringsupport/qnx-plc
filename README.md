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
| I/O resource manager `/dev/plc/...` | next |
| Conveyor plant simulator | planned |
| Watchdog with safe stop and restart | planned |
| Web HMI / Modbus TCP, live jitter graph | planned |

## Build

Tested with:

- QNX SDP 8.0 (`com.qnx.qnx800` 8.0.0), toolchain `qcc -Vgcc_ntox86_64` (GCC 12.2)
- Build host: Ubuntu 24.04
- Target: QNX 8.0 x86_64 in QEMU 8.2 with KVM, image made with `mkqnximage`

```sh
source ~/qnx800/qnxsdp-env.sh
make test      # host unit tests (native cc)
make           # build/gcc_ntox86_64/plc-scan for QNX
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

Copy the program over and run it:

```sh
scp build/gcc_ntox86_64/plc-scan root@<qnx-ip>:/tmp/
ssh root@<qnx-ip> /tmp/plc-scan -n 1000 -r 2
```

`plc-scan` options: `-p` period in µs (default 10000), `-P` SCHED_FIFO
priority (default 50), `-n` number of scans (default 0, run until Ctrl-C),
`-r` report interval in seconds (default 1).

`tools/vm-build.sh run plc-scan -n 1000` does the copy, build and run in one
step from a workstation that reaches the build VM over SSH.

## First measurement

10 ms period, 1000 scans, QNX 8.0 in QEMU/KVM inside a Proxmox VM (so two
layers of virtualisation):

```
total: scans=999 min=-238.0us max=187.0us mean=0.1us sd=46.3us late=0 missed=0
```

`late` counts wake-ups 2 or more periods after the previous one; `missed`
counts timer expiries that never became a scan (`timer_getoverrun()`).

## Licence

MIT, see [LICENSE](LICENSE).
