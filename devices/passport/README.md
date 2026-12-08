<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# BlackBerry Passport (not supported yet)

The device folder for the BlackBerry Passport (SQW100 series). It holds no measured values yet:
the three files in `bb10/` are the skeletons of [`devices/_template`](../_template/), and each
stops the build with an error until it is filled in from a Passport. Nothing in
`devices/classic/` holds for this phone. Read [docs/porting.md](../../docs/porting.md) first.

## How far this phone is from the Classic

| | Classic (supported) | Passport |
|---|---|---|
| SoC | MSM8960, 2 Krait cores | MSM8974 (Snapdragon 800), 4 Krait 400 cores, 32-bit ARMv7 |
| PMIC | PM8922, reached over SSBI | PM8941 and PM8841, reached over SPMI |
| GPU | Adreno 225 | Adreno 330 |
| Display | 720 × 720 | 1440 × 1440 |
| RAM | 2 GiB, from `0x80000000` | 3 GiB, map not measured |

What that means for the rest of the repository:

- **Kernel.** `kernel/msm8960` cannot be used. The Passport needs a series of its own on an
  MSM8974 Linux 3.4 base, with a board that starts from the state BB10 leaves the hardware in.
- **Handoff.** The idea carries over, but the loader parks exactly one other core, and the
  payload has the MSM8960 timer block address and register offsets built in
  (`bb10/payload/payload/payload.h`; the static checks expect them). The Passport has three
  other cores, and public MSM8974 kernel sources put its watchdog in a block of its own, with a
  different register layout. Both must become device values before a Passport payload can be
  built.
- **PMIC watchdog.** `physmem-read ssbi` and `pmicwd`, and the kernel's PMIC watchdog driver,
  talk to the PM8922 over SSBI. The Passport needs an SPMI version of both.
- **TrustZone watchdog.** Not studied. Whether the Passport firmware has one of the same design,
  and which stock processes service it, is the first open question (see
  `bb10/tzwdt-firmware-profile.h`).
- **Android.** The device tree is LineageOS 19.1 on 32-bit ARM, which suits this phone, and much
  of the Classic's tree was modelled on MSM8974 trees. GPU, display, keyboard, touch and
  sensors are new work.

## What to measure first

All read-only, from BB10 with a root shell. Keep the raw output on the computer, out of the
repository: it describes one handset. Publish only the layout facts that hold for the model.

1. **Firmware version**, for the header of every file in `bb10/`.
2. **RAM map**: `tools/ram-map`. It reads only the QNX system page and uses no device profile,
   so it is the one tool that runs on a Passport as it is. Its output gives TrustZone RAM, the
   RAM ranges, and the reserved ranges that become `HARD_DENY` and `LINUX_BANKS`. Record the
   model-level result in `hardware/memory-map.csv`, in the form of the Classic's.
3. **Preserved memory**: the region the stock startup reserves (its `-p ...,preservedmem`
   argument). `pmem-object` needs `DEV_PMEM_BASE` and `DEV_PMEM_SIZE` before it can be built for
   this phone.
4. **Stock processes**: which ones service the watchdogs, and under which names.

Do not run a tool built for the Classic on a Passport. `physmem-read`, `register-dump` and
`pmem-object` read fixed Classic physical addresses, which on this SoC are other registers or no
device at all; such a read can hang or reset the phone.

## Files

| File | State |
|---|---|
| `bb10/device-profile.h` | Skeleton; stops the build |
| `bb10/payload-policy.py` | Skeleton; raises when loaded |
| `bb10/tzwdt-firmware-profile.h` | Skeleton; stops the build |

`boot/`, `hardware/` and `android/` come later, in the order of the porting checklist.
