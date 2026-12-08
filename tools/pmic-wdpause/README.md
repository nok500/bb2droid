<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# pmic-wdpause

A developer tool for the BlackBerry Passport port, published as it is and not supported. It is
not part of the boot chooser.

`pmic-wdpause.sh` pauses and restores the Passport's two PM8941 watchdogs from BB10 with the
stock watchdog program, for the handoffs of porting stage 3 (`devices/passport/README.md`). The
stock program pets three watchdogs: the AP watchdog (its mask bit 1), the PMIC watchdog of the
power-on block (bit 2, enable `0x857` bit 7) and the thermal one it calls AFP (bit 4, enable
`0x86B` bit 7). The Classic's boot chooser pauses only the thermal one (`watchdog -d 4`); the
Passport has the PMIC watchdog on as well, so this tool pauses both, mask 6. The AP watchdog
stays on: the payload pets it.

The AFP watchdog's timer has an enable of its own, `0x1645` bit 7 in the charger's block, which
`-d 6` leaves on and no stock program clears. Left running, it switched the phone off 72 to 122 s
after a handoff (`devices/passport/README.md`). So `off` and `on` also run
[`afp-timer`](../../bb10/afp-timer/README.md), which must be next to `physmem-read`, and
`physmem-read pmicwd` reads that bit too: three enable bits in all.

| Command | What it does |
|---|---|
| `status` | Reads the three enable bits with `physmem-read pmicwd` |
| `off` | Reads them, runs `watchdog -d 6` and `afp-timer off`, reads them again: `PAUSED` only if all three are 0. Otherwise it runs `afp-timer on` and `watchdog -e 6` and says whether all three came back on |
| `on` | Runs `afp-timer on` and `watchdog -e 6` (detached, ended after 3 s if it has not returned) and reads them: `RESTORED` only if all three are 1 |

The registers decide, never an exit code. On a phone that the program does
not treat as its SPMI family, `-d` writes the Classic's SSBI registers instead and leaves these
two on, and `-e` starts a second watchdog daemon that does not return; the tool handles both.
On the Passport `off` and `on` were run on the phone on 2026-12-08: both watchdogs paused and
came back, and `-e 6` returned at once, so it is in the SPMI family. With `afp-timer` (the same
day, later): `off` returned `PAUSED` with `0x857` and `0x86B` at `0x00` and `0x1645` at `0x07`,
and `on` returned `RESTORED` with them back at `0x80`, `0x80` and `0x87`.

The only commands it runs are `physmem-read pmicwd`, `watchdog -d 6` / `-e 6` and
`afp-timer off` / `on`. It writes
only a temporary file under `$TMPDIR` (default `/tmp`), removed before it ends.

## Run

As root on the phone, from a folder under `/var/rootdata`, next to the Passport builds of
`physmem-read` (`DEVICE=passport bash bb10/physmem-read/build.sh`) and `afp-timer`
(`bash bb10/afp-timer/build.sh`), all three trusted with `/proc/boot/pathtrust`:

    sh pmic-wdpause.sh ./physmem-read status

The last line is `WDPAUSE RESULT rc=<exit code> <verdict>`. Exit codes: 0 done, 1 usage, 2 the
registers could not be read, 3 not in the state asked for. Run `on` after every `off`: a paused
watchdog stays paused until BB10 restarts.

## Test

    sh tools/pmic-wdpause/hosttest/run.sh

It runs the script under every shell it finds of sh, dash, bash and ksh, against a fake
`physmem-read`, a fake `afp-timer` that works or fails, and fake watchdog programs that behave
as the SPMI path, as the SSBI path, as one that pauses only one watchdog and as one that
changes nothing. It also checks that the script runs no other command of any of them. The host's shells and tools are not the
phone's; the phone's shell is ksh, which is not on every development machine.
