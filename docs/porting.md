<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Porting checklist

A short list for bringing bb2droid up on another BB10 phone, or on a Classic with another
firmware version. Only one device has ever been tested, so the split between common and
device-specific code is a best guess and will be redrawn when a second device appears.

Read [architecture.md](architecture.md) first.

## Before you start

- [ ] The phone can be rooted, and you have a root shell under BB10.
- [ ] You can restore the phone if it stops booting.
- [ ] You accept that a wrong value below can hang or reset the phone, and that some of the
      addresses decide where privileged code writes memory.
- [ ] The SoC family. The kernel series in `kernel/msm8960` is for the MSM8960 family (in
      principle the Q10, Z10 and Z30 as well). Another SoC family, such as the Passport's, needs
      a separate kernel series and is a different project in scale.
      [`devices/passport`](../devices/passport/) holds the Passport's unmeasured profile and
      what is known of the distance from the Classic.

## What `devices/<name>/` must contain

Copy `devices/_template/` to `devices/<name>/`. Builds pick the profile with `DEVICE=<name>`.

| Path | Template | Contents |
|---|---|---|
| `bb10/device-profile.h` | yes | Physical addresses for the C tools: TrustZone RAM, the timer and watchdog block, the preserved-memory region and its unused tail, the ranges a payload must never write, the windows in which the stock SCM buffer can lie |
| `bb10/payload-policy.py` | yes | The same policy for the Python tools, plus the RAM bounds, the stock log ring and the memory ranges given to Linux |
| `bb10/tzwdt-firmware-profile.h` | yes | Identity (size, SHA-256) of the two stock executables involved in the TrustZone watchdog, and where the watchdog state lives inside them |
| `boot/*.json` | no | Boot configurations: load addresses, the preserved-memory object address, the kernel command line |
| `hardware/` | no | Reference tables: RAM map, keyboard matrix, serial engines, I2C parts, charger limits |
| `android/device/` | no | The Android device tree, including the key layouts and the key-mapping app |
| `android/graphics/` | no | GPU driver fetch scripts and file lists, if the GPU needs a proprietary driver |

The header skeletons stop the build with `#error` until they are filled in. Nothing under
`devices/classic/` may be assumed to hold for another model.

There is no install profile and no device identity file yet; they will come with the installer.

## Per device or per firmware?

| Value | Scope |
|---|---|
| RAM map: which ranges are BB10's ordinary RAM, which belong to other processors and TrustZone | Device. The exact end of the boot image range follows the OS version, but Linux uses nothing in that part |
| Preserved-memory region: address, size | Device (observed on one firmware version only) |
| Address of the first free preserved-memory object | Firmware and boot: it depends on what stock software reserved before. Always use the address `pmem-object reserve` prints |
| Timer and watchdog block address | SoC family |
| Stock AP watchdog timeouts | Firmware |
| PMIC watchdog register and its stock value | PMIC and board |
| TrustZone watchdog: executables' hashes, state offsets, pet period, command id, SCM buffer windows | **Firmware build.** A different OS version needs a new profile even on the same model |
| The stock process the autostart hook rides in, and the invocation it sends | Firmware (and the rooting tool) |
| Pins, regulators, clocks, buses, panel, keyboard matrix, sensors | Device, and possibly hardware revision |
| Kernel load address, ATAG address, ramdisk address | Device (follows the RAM map) |
| Wi-Fi and Bluetooth firmware and calibration | Device variant and firmware |

## What must be measured on the device

All of this can be done from BB10 with a root shell, reading only. The tools are in `bb10/` and
`tools/`.

- [ ] **RAM map** as BB10 reports it: `tools/ram-map`. Decide which ranges Linux may have.
- [ ] **Preserved memory**: `pmem-object list` and `toc` show the region, the stock objects and
      the free tail. Reserve an object, reset, and confirm its contents survive.
- [ ] **AP watchdog**: `physmem-read wdt` shows whether it runs and with which timeouts.
- [ ] **PMIC watchdog**: `physmem-read pmicwd`. Find out how long the phone lives without pets
      and which stock command pauses it.
- [ ] **TrustZone watchdog**: whether the firmware has one, which processes service it, how
      often. Without the right profile `tzwdt-state` refuses to run. This is the hardest part
      of a port and needs your own study of the stock software on your own phone.
- [ ] **Register state BB10 leaves behind**: `tools/register-dump` reads pin, regulator, serial
      engine and display registers and compares them with expected values.
- [ ] **The second core**: that it can be parked and released. The loader's self-tests and the
      dry run exercise this and return to QNX.
- [ ] **The loader's self-tests, one at a time**, with `bb10/loader/loader-stage.sh`, before any
      real handoff. Then payloads that do not start a kernel (`hold`, `hold-quick` presets of
      `make-payload.py`): they prove the handoff, the AP watchdog behaviour and the trace.
- [ ] **A minimal kernel** (`q20_defconfig` is the model): it only proves that Linux starts,
      reaches user space, logs to the RAM console and returns to BB10.
- [ ] **Which rails stay on.** For example, the Classic's microSD supply is on only while BB10
      uses the card.

## What is Classic-specific today

Honestly: a good deal of the common code still carries Classic values.

**`bb10/`**

- `payload/payload/payload.h`: the timer block base address and register offsets. The payload's
  static checks expect exactly that address in the machine code.
- `payload/static-checks.py`, `payload/build.sh`, `loader/build.sh`: address patterns their
  static checks search for.
- `loader/make-boot-bundle.sh`, `loader/pack-bundle.py`: kernel, ATAG and default ramdisk load
  addresses; the default boot configuration path.
- `physmem-read`: the register addresses behind its subcommands.
- `boot-chooser`: default reservation addresses in `settings.example`, the panel and PMIC steps
  of the handoff procedure, the stock command names it calls, the add-on mechanism of the
  rooting tool.
- `autostart-hook`: the stock app and process it is written for.
- `tz-watchdog-state`: the method itself assumes the stock design found on this firmware.
- Host tests: fake memory maps and expected addresses.

**`kernel/msm8960/`**

- The board files (`board-q20*.c` and related), all three defconfigs (`q20_*_defconfig`) and the
  machine id are created by the patch series and are Classic-only. The series is not split into
  common and Classic patches.
- `make-atags.py` has the Classic RAM map built in (its self-test compares it with
  `devices/classic/hardware/memory-map.csv`).
- `check-image.py` and `check-android-config.py` encode Classic addresses and the Classic
  configurations.
- The command-line switches are all named `q20_*`.

**`android/`**

- `install-device-tree.sh` copies `devices/classic/android/…` to `device/blackberry/classic`.
- `build/build.sh` defaults to the lunch target `lineage_classic-userdebug`.
- `manifests/q20.xml`, `ramdisk/mk-q20-ramdisk.py`, the `q20-gapps` glue and three of the carried
  patches are named for the Classic; most of their content is not device-specific.

**`installer/sdcard/`**

- The partition layout must agree with the Classic's `fstab`, and the image folder defaults to
  the Classic's product name.

## Suggested order

1. Root shell, restore path, read-only measurements.
2. Fill in `devices/<name>/bb10/`; build the BB10 tools with `DEVICE=<name>`; run the host
   tests.
3. Loader self-tests on the phone, then the dry run.
4. Payload-only runs that reset back into BB10; read the trace.
5. A minimal kernel that reaches user space and returns.
6. Watchdogs under Linux, then USB or another console, then storage, display, input.
7. The Android device tree.

## Contributing a port

Open an issue first. A port can only be merged if someone can test it on the hardware; see
[CONTRIBUTING.md](../CONTRIBUTING.md). Never commit stock firmware, values read from one
particular unit (serial numbers, addresses, calibration data), or disassembly of stock software.
