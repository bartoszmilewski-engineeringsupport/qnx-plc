# Video script (under 3 minutes)

Devpost rules: under 3:00, public on YouTube, shows the project running on
the device. No third-party logos or trademarks, no copyrighted music, nothing
from a real site or employer. Target length 2:45, so there is room to breathe.

## Before recording

1. On the PC, in Git Bash in the qnx-plc checkout (not on the build VM: the
   script reaches the VM itself), power-cycle the image so the boot timing is
   fresh: `tools/build-image.sh boot`. Note the printed times and the `HMI:`
   address. The boot drops the tunnel: reopen it afterwards (the IP has
   stayed 192.168.122.120 so far, but use the printed one).
2. Open the tunnel and the pages on the PC: `http://localhost:8081/` (Operation)
   and `http://localhost:8081/plant3d.html` (3D view). Browser at 1920×1080,
   zoom 100 %, bookmarks bar hidden. In the 3D view keep **labels** ticked:
   the callouts name each part.
   Switching to the 3D tab after it was hidden makes the totes jump to where
   the line has them now: show the tab a few seconds before a 3D shot starts.
3. Two terminals, large font (18 pt):
   - **A**: `ssh root@<target ip>` on the QNX target (via the build VM).
   - **B**: Git Bash on the PC, in the qnx-plc checkout (`build-image.sh` and
     `load-test.sh` run from here).
4. The line is STOPPED after the boot. Leave it stopped: pressing START is a shot.
   These also leave the line STOPPED, so press START before the next shot:
   the kill and the watchdog tests (by design, the line waits for START),
   `attack.sh` (a Modbus server may press STOP, and the script does) and the
   Modbus `check`.
5. Record the screen at 1080p, 30 fps. Voice recorded separately, read slowly.

## Shots

| Time | Screen | Voice-over | Action |
|---|---|---|---|
| 0:00-0:12 | 3D view, line running (from a test take, cut in) | "This is QNX-PLC: a soft PLC for a conveyor, running on QNX 8.0. One computer, real-time scan, safe outputs." | Start on the whole line with the callouts showing (C1, C2, PE1, PE2, M1, M2, Y3, operator station), then a slow pan with the ◀ ▶ arrows. |
| 0:12-0:30 | Terminal B: `tools/build-image.sh boot` | "Power on. 4.2 seconds later the PLC is scanning and has the outputs. The line comes up stopped, on purpose: a machine must not start by itself." | Show the timing lines and the `plc-super` start log. |
| 0:30-0:50 | Operation page, STOPPED, then START | "The operator screen follows ISA-101: grey, colour only for alarms. The start conditions are listed. START." | Click START; the totes move; the stack light goes green. |
| 0:50-1:10 | 3D view | "The 3D view draws the same live data. Totes wait at the stopper; the PLC releases one at a time, measuring the belt's travel so every gap is the same. The totes ride the belts, the photo-eyes break, and the takeaway conveyor, with its own motor M2, carries them away." | Zoom in on the infeed (scroll on it): a new tote rolls in and closes up behind the queue, the yellow stopper drops, the front tote leaves, the stopper rises behind it. Then PE1, with the totes moving in step with the belt's splice marks at even gaps; pan to the C1/C2 junction, where the M1 and M2 callouts point at the two motors and their cables run in the tray, then to the end of C2 to show a tote fading out. |
| 1:10-1:30 | Terminal A: `slay -s KILL plc-scan`, then Operation page | "Now I kill the controller. The I/O manager is a QNX resource manager: when the scan's connection closes, the outputs go off at once. The supervisor restarts it in about a quarter of a second, and the line waits for START." | Show the alarm, the restart in the log, press START again. |
| 1:30-1:48 | Terminal A: `slay -s USR1 plc-scan` | "A hang is worse than a crash: the process is alive but stops scanning. A watchdog timer pulse above the scan's priority catches it within 100 ms, the outputs go safe, and the supervisor kills and restarts it." | Show `watchdog: controller silent` in `/data/plc/plc-iomgr.log`. |
| 1:48-2:05 | Operation page, Simulation and test panel, then 3D view | "Faults from the plant: the takeaway motor M2 fails. The belt C1 stops in the same scan, so no tote is pushed onto a belt that is not moving, and after one second without feedback the PLC latches a priority-2 alarm on M2. Repair, acknowledge, START." | Click "Break M2"; show C1 stopping, the alarm on M2 and its marker in the 3D view; click "Repair M2", START twice. ("Jam a tote" works the same way, if there is time.) |
| 2:05-2:25 | Terminal A: `sh /system/share/plc/attack.sh` | "Security: every process has its own QNX security type and user. Here a hacked network server tries ten attacks on the I/O. All are refused, and the PLC keeps control. The web HMI may only press the e-stop and START or STOP, nothing more." | Let the list scroll; pause on the "What an attacker wants" block (10 × `blocked`). The summary line reads "10 of 12 attempts refused, 0 unexpected": the other 2 are what a Modbus server may do (read, press STOP). |
| 2:25-2:38 | Terminal B: `docs/load-test.txt` (or a live `tools/load-test.sh 10`) | "Under load, eight CPU hogs plus hundreds of web and Modbus requests a second, the 10 ms scan is never late: QNX's priority scheduling." | Highlight the controller line, "late (> 1 ms): 0". If a live run shows a late scan, run it again or show the saved file. |
| 2:38-2:45 | 3D view, line running | "QNX-PLC. The code, a codelab on fail-safe resource managers, and the measurements are on GitHub." | Show the repository URL as text on screen. |

## Lines to keep exact

- 4.2 s boot to PLC in control; crash restart about a quarter of a second
  (222, 257 and 234 ms measured); watchdog catches a hang within 100 ms and
  the controller is back 220 ms after the trip; all 10 attacks blocked;
  0 late scans under load. The supervisor log prints the restart time
  ("controller back ... ms"). Re-read the numbers from the run you record
  and change the voice-over if they differ.
- The load test runs on a QEMU guest inside a VM, so the host can take time
  from it: on 2026-12-04 one run had 1 late controller scan (1.4 ms), the
  rerun straight after had 0. Check the controller line before you use a
  run. The committed `docs/load-test.txt` is the 0-late rerun.

## Checks after the current fixes, before recording

These features changed on 2026-12-03. All were confirmed on the target the
same day, last on the image built from commit 004aa2c: boot 4.2 s, Modbus
`check` 25 of 25, all 10 attacks blocked, pitch 0.81 to 0.82 m with the
infeed queue never below 4, KILL restart 257 ms, watchdog restart 420 ms.

Every shot was run again on 2026-12-04 on the same image, after a fresh
boot: boot 4.2 s (HMI reachable after 14.6 s, the rest is DHCP); totes leave
0.815 m apart with 4 to 5 waiting; all 8 callouts on screen at 1920×1080;
KILL restart 234 ms; watchdog `controller silent, outputs SAFE`, back 220 ms
after the trip; Break M2 stops C1 in the same scan and latches the alarm
after about a second, Repair and START twice runs again; `attack.sh` 10 of 12
refused, 0 unexpected; load test 0 late controller scans (3436 scans within
±0.41 ms, HTTP 717/s and Modbus 862/s, 0 errors).

Repeat them after any rebuild:

- The Simulation and test panel shows only because the image starts plc-hmi
  with `-T` (test mode). Without it the jam, M1, M2 and e-stop buttons are off.
- plc-hmi and plc-modbus accept clients only from `192.168.122.0/24`.
  The tunnel from the PC arrives from the build VM, so it is allowed.
- Modbus START/STOP coils need `-W`; the image passes it.
- `attack.sh` still blocks all 10 attacks with the narrower HMI permission.
- The 3D view: totes no longer overlap at the infeed, the operator station
  faces the aisle, totes fade out at the end of C2, and the view moves with
  the ◀ ▲ ▼ ▶ buttons, the arrow keys or a right-drag.
- The second motor M2 drives C2: after START, C2 starts first and C1 a
  moment later; "Break M2" stops C1 at once and latches "no C2 motor
  feedback"; the 3D view shows M2 at the C1/C2 junction and C2's totes stop
  with it.
- The infeed in the 3D view: new totes roll in from the upstream end and
  close up nose to tail (nothing pops in or jumps), the front one rests
  against the yellow Y3 stopper, the stopper is down while a tote passes
  over it and never cuts through one, and M2's cable runs in the cable
  tray under M2. Watch the infeed for a minute before the take.
- Gap control: totes leave the infeed 0.8 m apart (front to front), the
  same after every pause, and in the 3D view they ride the belt with its
  splice marks instead of sliding over it.
- Callouts in the 3D view: every label sits off the line on a thin grey
  leader with a dot on its part (C2, PE2, C1, PE1 and the operator station
  above; M1, M2 and Y3 below), none covers a tote, and the **labels** box
  hides the leaders too. At 1920×1080 the operator station callout rises to
  the left over the stack light and stays on screen.
- After the 3D tab has been in the background, all totes, the infeed queue
  and the stopper show at once where the line has them (no empty belt, no
  tote under a raised stopper), and no tote rolls in while the tab is
  hidden.
