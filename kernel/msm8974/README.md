<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->
# Kernel (MSM8974, Linux 3.4) for the BlackBerry Passport

The kernel the Passport's handoff will start (porting stage 4). Like
[`kernel/msm8960`](../msm8960/README.md) it is a recipe, not a fork:

- **Base**: `BBAndroids/android_kernel_blackberry_msm8974`, commit
  `211f5a6b9687784f452f783bed1b982a930d197a` (branch `lineage-18.1`, Linux 3.4.113), the
  LineageOS kernel for the Passport, which carries its hardware support. It is GPL-2.0.
- **Series**: `patches/*.patch`, applied in order with `git am`. Each file a patch creates is
  GPL-2.0-only.

On the phone (2026-12-08): the first kernel's run reset 26 s after the handoff's entry, and
[`jump-probe/`](jump-probe/README.md), a stand-in entered the same way, showed that the payload
enters a kernel at `0x80008000`. So the kernel stops before its watchdog driver; the timing
checkpoints below find where.

## The first kernel: `passport_handoff_defconfig`

A kernel whose only job is to show that it started, how far it got, and that the handoff can
start a kernel at all. The base kernel expects a Qualcomm boot loader that has prepared the
other processors, the RPM and TrustZone for Linux; after the handoff, BB10 was stopped with all
of these as they were. So the series adds a machine of its own:

| File (in the series) | What it is |
|---|---|
| `arch/arm/boot/dts/msm8974-passport-handoff.dts` | The device tree: the interrupt controller, the ARM generic timer and the AP watchdog's pet, nothing else. Its root compatible is `bb2droid,passport-handoff` and names no Qualcomm board, so the SoC code that keys on `qcom,msm8974` (RPM, SMD, clocks, TrustZone calls) stays out of the way |
| `arch/arm/mach-msm/board-passport-handoff.c` | The machine: interrupt controller and timer from that tree. No SMEM, SMD or RPM, no clock tables, no MPM, no TrustZone call, no SMP operations (so only CPU0 runs; the other three stay in the handoff's stub) |
| `arch/arm/mach-msm/passport-handoff-wdog.c` | Pets the AP watchdog BB10 left running (bark 25 s), writing only its pet register, for `passport_handoff_wdog.kernel_s` seconds (default 120), or for `passport_handoff_wdog.init_s` seconds (default 60) after `/init` writes to `/proc/passport_handoff`. Then it stops |
| `arch/arm/configs/passport_handoff_defconfig` | The vendor configuration (`lineageos_wseries_defconfig`) with the settings at its end changed: see below |

The configuration differs from the vendor's in what the handoff needs and what would be
dangerous after it:

- the kernel runs in the high bank, at `0x80008000`: the physical offset is patched at run
  time (`ARM_PATCH_PHYS_VIRT`) and the decompressor picks the address it unpacks to
  (`AUTO_ZRELADDR`);
- the device tree is appended to the zImage (`zImage-dtb`) and takes memory and command line
  from the ATAGs the payload passes (`ARM_ATAG_DTB_COMPAT`), so the payload and `make-atags.py`
  hand over as they do on the Classic;
- the built-in `/init` is [`initramfs/passport-init.c`](initramfs/passport-init.c);
- no low-level debug UART (`DEBUG_LL`, `EARLY_PRINTK`): nothing has set one up, and a write to a
  block whose clock is off can hang the bus;
- no restart on panic (`PANIC_TIMEOUT=0`): the machine has no restart, the AP watchdog ends
  the run;
- no vendor AP watchdog driver (`MSM_WATCHDOG_V2`), which makes a TrustZone call at probe.

SMP stays on: the vendor tree does not build without it. With no SMP operations only CPU0 is
possible.

The patch also gives the decompressor's `libfdt_env.h` the `fdt16_t`, `fdt32_t` and `fdt64_t`
types the newer libfdt of this tree uses, without which the ATAG compatibility code does not
build.

### Reading a run

RAM does not survive the end of a run (BB10's `reset-cause` follows the watchdog's reset with a
hard reset), so the kernel leaves nothing to read. The time from the handoff's entry to the
reset, from BB10's reset history afterwards, says how far it got:

| Reset after entry | Meaning |
|---|---|
| about 25 s | the kernel never reached the watchdog driver (jump-probe showed that the payload jumps) |
| about `kernel_s` + 25 s (145 s) | the kernel started and petted, but `/init` never wrote |
| about `init_s` + 25 s (85 s) | user space ran |

A panic stops the petting too, so a reset between these is a kernel that got that far and
then stopped.

One more thing can end a run early: TrustZone. Nobody pets the TrustZone watchdog after the
handoff (the kernel makes no TrustZone call, and the loader, without `--tzwdt-state`, hands it
no state to do so). On the Classic that watchdog resets the phone about 590 s after the last
stock pet, and stock BB10 pets it every 480 s, so the reset can come as little as about 110 s
after the handoff's entry. Whether the Passport has such a watchdog, and on what period, is not
known yet (`devices/passport/README.md`, "Still open"). Until it is, a reset after 85 s and
before about 145 s may be TrustZone's rather than the kernel's; BB10's reset history
afterwards names the cause (`err_fatal__krait_wd` is the AP watchdog's bark).

### Timing checkpoints: `checkpoints.config`

Patch 0002 adds `CONFIG_BB2DROID_PASSPORT_CHECKPOINTS`, off unless the configuration fragment
`checkpoints.config` sets it. At seven points of the early start the kernel pets the AP watchdog
every 2 s for 10 s and goes on, so a kernel that stops after checkpoint k and before k + 1
resets about 25 + 10 × k seconds after the handoff's entry:

| k | Where | Reset after entry if it stops there |
|---|---|---|
| 1 | the decompressor's start (`arch/arm/boot/compressed/head.S`) | about 35 s |
| 2 | the decompressor, after unpacking, before it enters the kernel | about 45 s |
| 3 | the kernel's entry (`stext`) | about 55 s |
| 4 | `setup_arch`, after `paging_init` | about 65 s |
| 5 | `start_kernel`, after `time_init` | about 75 s |
| 6 | `start_kernel`, after `calibrate_delay` (the timer's interrupt works) | about 85 s |
| 7 | `kernel_init`, before the initcalls | about 95 s |

After checkpoint 7 the watchdog driver takes over as above, 70 s later than without the
checkpoints: about 95 s + `kernel_s` without `/init`, and about 95 s + `init_s` with it (later
than TrustZone's possible reset, which the reset history names). Checkpoints 1 to 3 run with the
MMU off on physical addresses, built with `movw`/`movt` (no literal pool); 4 to 7 use a static
mapping of the watchdog's and the MPM counter's pages at `0xFA0E0000` and `0xFA0E1000`, added
by the board's `map_io`. Time comes from the MPM sleep counter, only read; the pet register is
the only address written.

```sh
CONFIG_FRAGMENT=checkpoints.config OUT_NAME=passport_handoff_checkpoints kernel/msm8974/build.sh
DEVICE=passport BB2DROID_BUNDLE_KERNEL=kernel/msm8974/out/passport_handoff_checkpoints \
    sh bb10/loader/make-boot-bundle.sh <pmem-base> <run id>
```

## Build

```sh
kernel/msm8974/build.sh                  # passport_handoff_defconfig -> out/passport_handoff_defconfig/zImage-dtb
```

It runs in the Classic's image (`bb2droid-kernel-build`, GCC 4.9) with the Classic's
`container-build.sh`, with this folder as its `/tool`, and keeps its tree in a Docker volume of
its own (`bb2droid-kernel8974-src`). It needs the network the first time, for the base commit.
`build-info.txt` records the base, the series and the sizes and hashes of `zImage` and
`zImage-dtb`.

The unpatched base also builds with its own configuration
(`PATCHES=0 kernel/msm8960/build.sh lineageos_wseries_defconfig` with the base's
`KERNEL_REPO`, `KERNEL_COMMIT` and another volume); that is how the toolchain was checked.
