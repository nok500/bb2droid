<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->
# Serial console watchers

Developer tools that watch the phone's USB CDC-ACM serial console from a Mac after the handoff.
The console is a root shell on the gadget serial port, which macOS shows as `/dev/cu.usbmodem*`.
Two things open it: Android in a `dev` image booted with `devices/classic/boot/development.json`
(`androidboot.q20.usb=acm`), with either Android kernel configuration (only the test kernel has
been used so far); and the built-in `/init` of the test kernel configuration
(`q20_android_test_defconfig`) when no Android ramdisk is passed. A `standard` image,
`default.json` and `q20_defconfig` open none, so these scripts are of no use there.

| Script | What it does |
|---|---|
| `usb-first-watch.py` | Checks that USB comes up at all. Records the USB devices and serial ports present at start, logs every change, sends `uname -a` and a few read-only commands to any new serial port, and prints `PASS` when a Linux 3.4 shell answers (exit code 0) or `FAIL` with the likely reason (exit code 1). It also follows the Mac kernel log and tells you when macOS is holding the device behind the "Allow accessory to connect" prompt. |
| `usb-long-watch.py` | Keeps the console open for a long run. Waits for the port, sends a status command at a fixed period (uptime, TrustZone watchdog statistics, recent watchdog lines of `dmesg`) and appends everything the shell prints to a log with Mac wall-clock time stamps. Commands written to the file named with `-c` are sent once and the file is removed. Reopens the port when the phone stops answering (`--stall`, see [`tools/host-run/README.md`](../host-run/README.md#a-stalled-port)), when the device node goes away or is replaced, and on a hang-up. |

## Running

Start the watcher on the Mac before starting the handoff on the phone, from the repository root:

```sh
python3 tools/serial/usb-first-watch.py -t 90 -o tools/serial/out/first.log
python3 tools/serial/usb-long-watch.py -o tools/serial/out/long.log -c tools/serial/out/cmd -t 1600 -p 30
```

Create `tools/serial/out/` first; it is git-ignored. `usb-long-watch.py` opens
`/dev/cu.usbmodemQ20TEST1` unless `--port` names another device, or `--glob` a pattern whose
first match it opens (looked up again at every open). `--stall S` sets the seconds of silence after
a send before it reopens the port (default 30, 0 switches this off); `--keepalive S` makes it send
`:` when nothing was sent for S seconds. It opens the port for exclusive use, so do not expect a
second program (another watcher, `screen`, `tools/modem-probe/serial-run.py`) to open the same
port while it runs: that program gets "Resource busy".

## Test

```sh
python3 -I tools/serial/hosttest/test_watch.py
```

Runs `usb-long-watch.py` and `tools/host-run/serial-cmd.sh` against a fake phone on a
pseudo-terminal pair (no serial device is opened): normal answers; a stall like the ones seen on
a phone, where input still arrives but nothing comes back until the port is reopened; a port that
takes no more input; a port that stays silent (the reopens are spaced out, and `serial-cmd.sh`
says the watcher reconnected); a command that outlasts the timeout without a reconnect; a
replaced and a vanished device node; and, where the system honours it for pseudo-terminals
(Linux, not macOS), the exclusive open. It takes about 40 seconds and writes to
`tools/serial/out/work/hosttest/`. It says nothing about the Mac's USB serial driver or the
phone's: the stall itself has not been reproduced on the host.

## Requirements

macOS and Python 3. Only the standard library is used (`termios`, `select`); pyserial is not needed.
`usb-first-watch.py` also calls `ioreg`, `/usr/bin/log` and `osascript`, which ship with macOS.

## Logs are private

The logs record everything the phone's shell prints, which can include what is typed on the phone
and names that identify the handset. Keep them out of commits, issues and any other shared place.
