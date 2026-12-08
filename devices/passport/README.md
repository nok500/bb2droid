<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# BlackBerry Passport (not supported yet)

The device folder for the BlackBerry Passport (SQW100 series, MSM8974AA). Its memory layout is
measured (`hardware/memory-map.csv`, from `tools/ram-map`), and the memory values of the
profile in `bb10/` come from it. The rest is not measured yet: `device-profile.h` says so
(`DEV_PROFILE_COMPLETE 0`), which lets only `pmem-object` be built for this phone, and the other
two files stop the build with an error that names what is missing. Nothing in
`devices/classic/` holds for this phone. Read [docs/porting.md](../../docs/porting.md) first.

## How far this phone is from the Classic

| | Classic (supported) | Passport |
|---|---|---|
| SoC | MSM8960, 2 Krait cores | MSM8974 (Snapdragon 800), 4 Krait 400 cores, 32-bit ARMv7 |
| PMIC | PM8922, reached over SSBI | PM8941 and PM8841, reached over SPMI |
| GPU | Adreno 225 | Adreno 330 |
| Display | 720 × 720 | 1440 × 1440 |
| RAM | 2 GiB, from `0x80000000` | 3 GiB in two banks, `0x00000000`–`0x5FFFFFFF` and `0x80000000`–`0xDFFFFFFF` |

What that means for the rest of the repository:

- **Kernel.** `kernel/msm8960` cannot be used. The Passport needs a series of its own on an
  MSM8974 Linux 3.4 base, with a board that starts from the state BB10 leaves the hardware in.
- **Memory.** RAM starts at address 0, and preserved memory, the stock log ring and the
  reset_info page lie at the very bottom of it; the other processors' firmware, SMEM and
  TrustZone follow below the BB10 boot image (`hardware/memory-map.csv`). So none of the
  Classic's deny ranges holds. The loader also checks a blob's RAM window against the Classic's
  `0x80000000`–`0xFFFFFFFF` in code (`ow_check_header` in `bb10/loader/loader-handoff.h`), not
  through the profile; that must change before a Passport blob can pass.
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

## What is measured, and what comes next

All read-only, from BB10 with a root shell. Keep the raw output on the computer, out of the
repository: it describes one handset. Publish only the layout facts that hold for the model.

1. **RAM map**: done, with `tools/ram-map`, which reads only the QNX system page and uses no
   device profile. On the phone a program runs only from `/dev/shmem`, started as devuser
   (`on -u devuser /dev/shmem/ram-map`); started there by root, even after `pathtrust`, it is
   refused with "Operation not permitted". The result is `hardware/memory-map.csv`, and from it
   TrustZone RAM, preserved memory, the stock log ring, the four deny ranges and the blob floor.
2. **Firmware version**, for the header of every file in `bb10/`.
3. **Preserved memory**: done, with `pmem-object list` and `toc` (read-only;
   `DEVICE=passport bash bb10/preserved-memory/build.sh` builds it for this phone, the one tool
   the incomplete profile allows). It needs root: as devuser, `/dev/preservedmem` and the
   physical mapping are refused. Root runs it only from a trusted path outside `/dev/shmem`,
   such as a folder under `/var/rootdata` after `/proc/boot/pathtrust "!<file>"`; remove the
   folder afterwards (the phone has no `rmdir`; `rm -r` does it). The table of contents is the
   region's first page, as on the Classic, and after the stock objects 992 KiB at its end are
   free (`DEV_PMEM_TAIL_*`, `PMEM_TAIL`).
4. **AP watchdog and clock**: done, with `physmem-read peek` (the Passport build has only `alloc`
   and `peek`). The watchdog is a block of its own at `0xF9017000`, laid out as in the kernel's
   `msm_watchdog_v2.c` (pet +0x04, enable +0x08, status +0x0C, bark +0x10, bite +0x14, at 32768
   Hz). BB10 runs it with a bark of 25 s and a bite of 26 s, about half the Classic's, and the
   status count stays under 2 s since the last pet. The 32768 Hz MPM sleep counter at
   `0xFC4A3000` (a plain 32-bit up-counter at offset 0, read-only) is the clock the payload can
   count in, at the Classic's rate. So the Classic's one timer and watchdog block
   (`DEV_KPSS_BASE`) becomes two pages here, which is a change to the payload and the loader
   before it is a profile value.
5. **Stock processes**: which ones service the watchdogs, and under which names; the SCM buffer
   windows (`DEV_SCM_WINDOWS`) belong to that study.
6. **The memory banks given to Linux** (`LINUX_BANKS`) are a decision of the kernel series, not
   a measurement: the free RAM is `0x11850200`–`0x5FFFFFFF` and the whole high bank.

Do not run a tool built for the Classic on a Passport. `physmem-read` and `register-dump` read
fixed Classic physical addresses, which on this SoC are other registers or no device at all,
and a Classic build of `pmem-object` expects the Classic's region; such a read can hang or reset
the phone. Build with `DEVICE=passport`, which allows only what the profile supports.

## Files

| File | State |
|---|---|
| `hardware/memory-map.csv` | The BB10 RAM map, in the form of the Classic's; the `linux` column is not decided |
| `bb10/device-profile.h` | Memory values filled in; the timer block and the SCM windows missing; marked incomplete, so only `pmem-object` builds |
| `bb10/payload-policy.py` | The same memory values; the SCM windows and the Linux banks missing; raises when loaded |
| `bb10/tzwdt-firmware-profile.h` | Skeleton; stops the build |

`boot/` and `android/` come later, in the order of the porting checklist.
