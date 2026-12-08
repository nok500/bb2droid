<!--
SPDX-License-Identifier: Apache-2.0
Copyright The bb2droid Authors
-->

# Handoff loader (`handoff-loader`)

`handoff-loader` is the BB10 program that performs the handoff: it runs as root under QNX, stops QNX on
both CPU cores and passes the CPU to the payload (`bb10/payload`), which then starts the Linux
kernel. It also contains the smaller tests that lead up to that step, each of which returns to
QNX.

## How it fits the handoff

1. BB10 boots normally. `pmem-object` (`bb10/preserved-memory`) reserves two objects in memory that
   survives the handoff: `bb2droid_trace` (trace words, text log, the kernel's breadcrumb page and
   `ram_console`) and `bb2droid_park` (one page for the parked core).
2. On the host, `make-boot-bundle.sh` builds a boot bundle: the payload blob, a zImage, the ATAG list
   and optionally a ramdisk in one file.
3. On the phone, `handoff-loader handoff --blob <bundle> --pmem-base <hex> --park-base <hex>`:
   - checks the blob header, the segments and every address against this boot's reservations
     (`loader-handoff.h`; the checks are pure functions shared with the host tests);
   - copies a trampoline, the blob and the segment sources into one contiguous buffer of its own
     and builds a full level-1 translation table with an identity section for the trampoline
     (`loader-table.h`);
   - with `--tzwdt-state <file>` (written by `tzwdt-state export`, `bb10/tz-watchdog-state`) places this
     boot's TrustZone watchdog state where the payload or the kernel needs it to keep petting the
     TrustZone watchdog;
   - pets the AP watchdog once, masks interrupts, sends CPU1 to the park stub in the park page
     (MMU and data cache off; the parked core stays there until the kernel writes an entry address
     into the stub's release word), and on CPU0 switches the table, turns the data cache and the
     MMU off and jumps to the payload.
4. The payload copies the segments to their destinations and enters the kernel.

`--check` runs every check and the copy without masking anything. `--dry` is a rehearsal: the real
masked code runs, including the park of CPU1 and MMU off on CPU0, but it turns everything back on
and returns to QNX.

The other commands (`info`, `irqoff`, `rally`, `cache`, `flush`, `ttbr`, `mmucycle`) exercise one
piece of that sequence each and return; `handoff-loader` without arguments prints the usage, and the
header of `handoff-loader.c` describes them. Exit codes: 0 pass, 1 usage, 2 preparation failed (nothing
masked), 3 refused by a check, 4 the section ran and a result is wrong, 5 fatal signal. The last
output line is always `LOADER RESULT rc=<n> <VERDICT>`. Before each masked section an `ENTER` line
is written to standard output and to the synchronous log (`-l <file>`); the `BACK` line after it
exists only if the section returned.

Every instruction that runs with interrupts masked is in `loader-crit.S` /
`loader-crit-body.inc`. The loader never writes flash, boot areas or calibration data; its
writable physical mappings are limited by one policy function (`ow_rw_target_ok`) to the AP
watchdog register block and pages of this boot's two preserved-memory objects.

## Files

| File | Purpose |
|---|---|
| `handoff-loader.c` | the program: argument parsing, preparation, checks, logging |
| `loader-crit.S`, `loader-crit-body.inc`, `loader-crit.h` | the masked sections and their argument block |
| `loader-handoff.h` | checks of blob, segments, ATAG list, park page, TrustZone state |
| `loader-table.h` | level-1 translation table helpers |
| `build.sh`, `static-checks.py` | build and static checks of the linked image |
| `pack-bundle.py` | joins a blob and its segment files into a boot bundle; `show`, `split`, `selftest` |
| `make-boot-bundle.sh` | makes a complete boot bundle from a kernel build and a boot configuration |
| `hosttest/` | host tests (no phone needed) |
| `push.sh`, `push-blob.sh` | developer tools: upload the loader / a bundle to a phone |
| `loader-stage.sh`, `loader-logs.sh` | developer tools that run on the phone: step runner with prerequisites, log collection |

`handoff-loader.c` includes `../common/toolio.h` (logging and read-only physical mapping helpers).

## Build

```
bb10/loader/build.sh
```

Inputs, all outside the repository under the git-ignored `local/` folder (override with the
variable in brackets):

- Android NDK r23c in `local/android-ndk-r23c` (`BB2DROID_NDK_BIN`: its LLVM `bin` folder)
- BB10 NDK target sysroot (`usr/include`, `armle-v7/lib`) in `local/bb10-sysroot` (`BB2DROID_BB10_SYSROOT`)
- Docker image `bb2droid-bb10-build` with the ARM binutils (`BB2DROID_BB10_IMAGE`) (built once with `docker build -t bb2droid-bb10-build bb10/common`)
- optional: the phone's stock `libc.so.3` in `local/stock/libc.so.3` (`BB2DROID_STOCK_LIBC`). When
  present, the build checks with `bb10/common/qnxsyms.py` that every imported symbol exists in
  it; when absent, that check is skipped with a notice.

Output: `out/handoff-loader` and `out/handoff-loader.sha256`. Intermediates, listings and the summary of the static checks
(`handoff-loader.checks.txt`) go to `out/work/` (`BB2DROID_LOADER_WORK`). With `DEVICE=<name>` for another
device than the Classic, the same under `out/<name>/`.

The device profile decides the SoC. On the MSM8960 (the Classic) the loader's clock and the AP
watchdog are one KPSS block. On the MSM8974 (`DEVICE=passport`) the clock is the MPM sleep
counter, a free-running 32768 Hz count in a page the loader only reads, and the watchdog has a
page of its own (pet at `+0x04`). The build checks use the profile's watchdog page and register
offset. A profile without SCM buffer windows (the Passport's, so far) builds a loader that
refuses every blob with TrustZone pets.

A profile with more than two cores (`DEV_CPUS`, the Passport's 4) adds T0's side of the rally for
N cores, `rally_n`: every other core gets an argument block of its own, the same struct, and runs
`rally_t1` on it unchanged, in a thread pinned to that core; T0 writes each command into every
block and waits for each core to park, one after the other. `rally` then masks every online core
at once. `handoff` does the same with `handoff_n`: each other core runs `handoff_t1`, trampoline 3
and the stub unchanged, on its own block, which names its own parameter block in the trampoline
page (`OW_PARAM_OFFSET + n * OW_PARAM_STRIDE`) and its own slot in the park page (`OWK_SLOT_1`
at `+0x000`, `OWK_SLOT_2` at `+0x800`, `OWK_SLOT_3` at `+0xC00`; the Q20Z block keeps `+0x400`),
where the loader writes a copy of the stub and its words. CPU0 sends `CMD_PARK` into every block,
waits for each slot's marker in turn, and in a rehearsal writes every release word before its one
`sev`, then waits for each core to come back. A core that does not answer ends the run as on the
Classic, every block gets `CMD_ABORT` and every release word is written, and the loader names it
(`the core that did not answer: cpuN`; the verdicts keep their Classic names). The Classic's
build has none of it, and its image is the one built before. On such a phone `handoff --check`
and the rehearsal (`--dry`) run. A real run is refused (`REFUSED-REAL-RUN`) unless it is given
`--pmic-wdogs-paused`, an option only such a build has: the operator's word that both PMIC
watchdogs are paused, which `tools/pmic-wdpause off` does and checks (with the AFP watchdog's
timer, through `bb10/afp-timer`). The loader cannot see the
PMIC, and the stock program runs those watchdogs however many cores are online, so the option is
asked for on every real run, and refused with `--check`, `--dry` and other commands (see
[`devices/passport`](../../devices/passport/README.md)). The other commands return to QNX and
run as on the Classic.

The executable is linked with the project's own start-up code ([`bb10/common`](../common/README.md)), and the build fails if its link map shows anything taken from the BB10 SDK other than the reference to `libc.so.3`.

The build fails unless the static checks of `build.sh` and `static-checks.py` pass. They read the disassembly of the linked image and
check, among other things: the import list against an allow list; that privileged writes exist
only inside the masked sections, and that those sections make no calls, hold no literal words and
use the stack only at entry and exit; that the `--dry` copy of the code differs from the real one
only in having every privileged write replaced by `nop`; that the image has no `smc`, no
floating-point instruction and no reference to the download-mode cookie; that physical memory is
mapped from exactly four call sites with the expected protection constants; and that there is one
device register write (the AP watchdog pet).

## Test

```
bb10/payload/build.sh        # the tests make blobs from the payload templates
bb10/loader/build.sh
BB2DROID_EMU_PYTHON=<python with the unicorn package> bb10/loader/hosttest/run.sh
```

1. `tabletest.c` — native unit tests of the table helpers and of every check in `loader-handoff.h`.
2. `emu.py` — the masked sections of the built image under the Unicorn CPU emulator.
3. `handofftest.py` — the handoff sequence under Unicorn, chained into a real payload blob.
4. `flow.sh` — `handoff-loader.c` compiled natively against `hosttest/shim` (a stand-in for QNX and for
   the masked sections) and run through every command and failure path; also `pack-bundle.py selftest`.
5. `bundle-test.sh` — `make-boot-bundle.sh` with made-up kernel builds and the real boot configurations:
   which kernel and configuration it takes by default, an explicit choice, and that it stops on a
   command line the kernel has no code for. It needs only `bb10/payload/out/payload.bin` and Python 3,
   and can be run on its own.
6. `check-msm8974.c`, `flow-msm8974.sh`, `emu-rally-n.py` and `emu-handoff-n.py` — the checks of
   `loader-handoff.h` with the Passport's profile and a blob built for it; `handoff-loader.c` against the
   shim with the Passport's clock and watchdog pages, preserved memory at the profile's addresses, the
   rally on four cores and the handoff rehearsal with three parked cores (and a core that does not reach
   its stub or does not come back); the real `rally_n` of the Passport's image under Unicorn with four
   cores, each other core on its own block: the ordinary run, a core that never runs, one on the wrong
   core, a T0 that never releases, and random schedules; and its real `handoff_n` on the machine of
   `handofftest.py` with four cores, each other core in its own slot: the rehearsal in both park modes,
   a real run up to the blob's entry with three cores asleep in their stubs (a release word frees only
   its own core), a core late to its stub, on the wrong core or not back, and random schedules. They need
   `bb10/payload/out/passport/payload.bin` (`DEVICE=passport bb10/payload/build.sh`) and
   `out/passport/handoff-loader` (`DEVICE=passport bb10/loader/build.sh`).

The tests need a C compiler, Python 3 and Unicorn (tested with 2.1.4). They say nothing about QNX
or the phone. A copy of the output goes to `out/work/hosttest-output.txt`.

## Making a boot bundle

```
sh bb10/loader/make-boot-bundle.sh <pmem-base> [run id]
```

Defaults: the kernel from `kernel/msm8960/out/q20_android_defconfig` (the configuration that runs
Android; `BB2DROID_BUNDLE_KERNEL=<build output folder>` names another, for example
`kernel/msm8960/out/q20_android_test_defconfig`), the boot configuration
`devices/classic/boot/default.json` (`BB2DROID_BUNDLE_CONFIG=devices/classic/boot/development.json` selects
the development configuration, which opens a root shell on USB without authentication). The script
passes the kernel's `kernel.config` to `make-atags.py`, which stops when the command line asks for
something the kernel has no code for and names the option, for example
`q20_sd=rw: the kernel has no CONFIG_Q20_SD`; the error lines are printed before `BUNDLE FAIL`.
A ramdisk is added with `BB2DROID_BUNDLE_RAMDISK=<file>` and the park page address with
`BB2DROID_BUNDLE_PARK=<hex>`; see the header of the script. The bundle depends on the
addresses `pmem-object reserve` printed in the current boot of the phone.

## Running on a phone by hand

The boot chooser (`bb10/boot-chooser`) does all of this on the phone. The scripts here are for
development. They need `BB2DROID_SSH`: your own command that runs its argument in a root shell on the
phone (there is no default).

```
BB2DROID_SSH=<command> sh bb10/loader/push.sh
$BB2DROID_SSH 'sh -s prep <sum:size>' < bb10/loader/loader-stage.sh
$BB2DROID_SSH 'sh -s list'            < bb10/loader/loader-stage.sh
```

`loader-stage.sh` runs one step per call, records each result on the phone and refuses a step whose
prerequisites have not passed with the same executable; the real handoff additionally requires a
rehearsal that passed in the same boot with the same files. Its header lists the steps and what to
do when one hangs.

A handoff that goes wrong can hang the phone until a watchdog resets it or the power key is held
for 15 seconds. The loader itself writes nothing to persistent storage except its log files.
