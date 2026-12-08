<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# afp-timer: stop and restart the Passport's AFP watchdog timer from BB10

A developer tool for the BlackBerry Passport port (porting stage 3), published as it is and not
supported. It is not part of the boot chooser. It is built only for an MSM8974 device profile.

`afp-timer` is a BB10 (QNX armle-v7) command-line tool that, run as root, reads the timer
register of the PM8941 watchdog the stock watchdog program calls AFP (also TFT, "thermal"), and
clears or sets that timer's enable bit. It is the only tool in this repository that writes a
PMIC register itself rather than through a stock BB10 program.

## Why it exists

The stock watchdog program pets three watchdogs. The AFP one has two enables:

- `0x86B` bit 7, in the power-on block: the enable of the AFP reset. `watchdog -d 6`, which
  [`tools/pmic-wdpause`](../../tools/pmic-wdpause/README.md) runs, clears only this one.
- `0x1645` bit 7, in the charger's MISC block (peripheral `0x16` of slave 0, type `0x02`,
  subtype `0x07`): the enable of the timer itself. Bits 1:0 hold its bark code, bits 3:2 its
  bite code; BB10 leaves `0x87` (bark 120 s, bite 2 s later). It is written behind the unlock
  register `0x16D0`.

With only the first cleared, the timer keeps running. The stock daemon pets it every 50 s, so
72 to 122 s after a handoff it switches the phone off (two of the stage 3 runs ended that way,
recorded by BB10 as a "TFT watchdog" reset; see
[`devices/passport`](../../devices/passport/README.md)). No stock program clears `0x1645` bit 7:
the stock one writes that register only with the bit set, and the Linux charger driver never
touches it.

## Commands

```
afp-timer [-l logfile] status     read 0x1604, 0x1605 and 0x1645; write nothing
afp-timer [-l logfile] off        clear 0x1645 bit 7
afp-timer [-l logfile] on         set 0x1645 bit 7
```

`off` and `on` write what the stock program's configure step writes, in its order: `0xA5` to
`0x16D0`, the new value to `0x1645`, `0x00` to `0x16D0`. The new value differs from the one read
only in bit 7, so the timeouts stay as BB10 set them. Then `0x1645` is read back and must hold
the new value.

Output is one `AFPTIMER ...` line per step, the last `AFPTIMER RESULT rc=<n> <verdict>`:

| rc | Verdict | Meaning |
|---|---|---|
| 0 | `STATUS-OK`, `OFF`, `ON` | done |
| 0 | `ALREADY-OFF`, `ALREADY-ON` | the timer was already so; nothing written |
| 1 | `usage` | wrong arguments |
| 2 | `SPMI-FAILED`, `READ-FAILED`, `WRITE-FAILED` | a call failed (after a failed write to `0x1645` the block is relocked) |
| 3 | `NOT-CHANGED` | the read-back is not what was written |
| 6 | `REFUSED-NOT-SMBB-MISC`, `REFUSED-UNKNOWN-BITS` | refused before any write: peripheral `0x16` is not type `0x02` subtype `0x07`, or `0x1645` has a bit in 6:4 set (the stock program never writes one) |

BB10's start-up configure writes `0x87` again, so a reboot restores the timer whatever this tool
did. Use `on` after a run that returns to BB10 without a reboot.

## What it can write

Every write goes through `spmi_write()`, which allows exactly three, all to slave 0: `0xA5` and
`0x00` to `0x16D0`, and to `0x1645` a value whose bits 6:0 are those read in the same run. Any
other write relocks the block and ends the program with exit 6 before the devctl. The devctls are
the stock SPMI client's one-byte read (`0xC01C0502`) and write (`0x801C0501`), shaped as
`/proc/boot/watchdog` sends them; never its read-modify-write (`0xC01C050A`). There is no
mapping of physical memory, no `ThreadCtl` and no I/O privilege.

`build.sh` checks the linked image: the imports are on an allow list (no `mmap64`), no
privileged instruction, exactly one `devctlv` call in `spmi_read` and one in `spmi_write`, their
codes are the read and the write and nothing else, and the allow check (both register addresses)
is in `spmi_write`.

## Build and test

```sh
bash bb10/afp-timer/build.sh                       # out/afp-timer; DEVICE defaults to passport
bash bb10/afp-timer/hosttest/build-and-run.sh      # last line: HOSTTEST pass=19 fail=0
```

The build needs the inputs of the other BB10 tools (`docs/building.md`). The host test builds the
tool natively for Linux in the `bb2droid-bb10-build` image against a fake PM8941 (a state file;
the unlock lets one write through) and runs every command, every refusal and failed calls; a
second build whose `off` would write `0x00` to `0x1645` must be stopped by the write check with
the block relocked. It says nothing about QNX, the real SPMI server or the real PMIC.

## On the phone

Tried on the Passport (2026-12-08, build `f14f4ed0…`, BB10 running, no handoff): `status` read
`0x87`; `off` wrote `0xA5`, `0x07`, `0x00` (each status 1) and read back `0x07`; `physmem-read
pmicwd` then showed `0x1645` = `0x07` with `0x86B` untouched; `on` wrote `0xA5`, `0x87`, `0x00`
and read back `0x87`. BB10 kept running throughout.


As root, from a folder under `/var/rootdata` after `/proc/boot/pathtrust "!<file>"`, as for the
other tools. For a stage 3 handoff, after `pmic-wdpause off` returned `PAUSED`:

```sh
./afp-timer off && ./handoff-loader ... --pmic-wdogs-paused handoff ...
```

and, if the run comes back to BB10 without a reboot, `./afp-timer on` and `pmic-wdpause on`.
While the timer is off and BB10 is not running, nothing pets or watches the charger's watchdog;
keep the tests short and the phone in sight, as for any handoff.
