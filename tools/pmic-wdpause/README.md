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

| Command | What it does |
|---|---|
| `status` | Reads both watchdogs with `physmem-read pmicwd` |
| `off` | Reads them, runs `watchdog -d 6`, reads them again: `PAUSED` only if both enable bits are 0. Otherwise it runs `watchdog -e 6` and says whether both came back on |
| `on` | Runs `watchdog -e 6` (detached, ended after 3 s if it has not returned) and reads them: `RESTORED` only if both enable bits are 1 |

The registers decide, never the watchdog program's exit code. On a phone that the program does
not treat as its SPMI family, `-d` writes the Classic's SSBI registers instead and leaves these
two on, and `-e` starts a second watchdog daemon that does not return; the tool handles both.
On the Passport `off` and `on` were run on the phone on 2026-12-08: both watchdogs paused and
came back, and `-e 6` returned at once, so it is in the SPMI family.

The only commands it runs are `physmem-read pmicwd` and `watchdog -d 6` / `-e 6`. It writes
only a temporary file under `$TMPDIR` (default `/tmp`), removed before it ends.

## Run

As root on the phone, from a folder under `/var/rootdata`, next to the Passport build of
`physmem-read` (`DEVICE=passport bash bb10/physmem-read/build.sh`), both trusted with
`/proc/boot/pathtrust`:

    sh pmic-wdpause.sh ./physmem-read status

The last line is `WDPAUSE RESULT rc=<exit code> <verdict>`. Exit codes: 0 done, 1 usage, 2 the
registers could not be read, 3 not in the state asked for. Run `on` after every `off`: a paused
watchdog stays paused until BB10 restarts.

## Test

    sh tools/pmic-wdpause/hosttest/run.sh

It runs the script under every shell it finds of sh, dash, bash and ksh, against a fake
`physmem-read` and fake watchdog programs that behave as the SPMI path, as the SSBI path, as
one that pauses only one watchdog and as one that changes nothing. It also checks that the
script runs no other command of either program. The host's shells and tools are not the
phone's; the phone's shell is ksh, which is not on every development machine.
