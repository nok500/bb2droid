<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Architecture

How a BlackBerry Classic gets from power-on to Android, for a reader who knows kernels and boot
loaders. Terms in *italics* at first use are defined in the [glossary](#glossary).

## The idea

The Classic's boot chain is signed and is left alone. BB10 boots normally from internal storage.
Then a program running as root under BB10, the *loader*, stops QNX on both CPU cores and jumps to
a small bare-metal *payload*, which places a Linux kernel and its boot parameters in RAM and
enters the kernel the way a boot loader would. This is the *handoff*. Linux never returns to QNX;
a restart resets the SoC and the stock boot chain brings BB10 up again.

Linux therefore starts on hardware that no boot loader prepared for it. Clocks, power rails and
pins are in whatever state BB10 left them, and the kernel's board code is written for that: it
takes over what is running and avoids re-initialising what it cannot set up itself. Android runs
entirely from a microSD card. The internal eMMC is never registered under Linux.

## Boot sequence

```mermaid
flowchart TD
    A["Power on: stock boot chain, BB10 boots from eMMC"] --> B["Autostart hook starts the root boot chain"]
    B --> C["Boot chooser: stay on BB10 or start Android?"]
    C -- "BB10" --> D["BB10 keeps running"]
    C -- "Android" --> E["Checks: tool and bundle hashes, card, battery, lock state"]
    E --> F["Reserve preserved memory, export TrustZone watchdog state, dry run"]
    F --> G["Pause PMIC watchdog, start a card read, run the loader"]
    G --> H["Loader: park CPU1, mask interrupts, MMU and caches off on CPU0"]
    H --> I["Payload: pet AP watchdog, copy kernel, ATAGs, ramdisk, verify, jump"]
    I --> J["Linux 3.4: take over the three watchdogs, release CPU1"]
    J --> K["Android init: mount system, vendor, data from the microSD card"]
    K --> L["Restart, hang or watchdog reset"]
    L --> A
```

### 1. BB10 boots, and the autostart hook

On a phone rooted with AutoRoot, a root boot chain runs the start script of every installed
add-on. On a stock rooted phone that chain starts only after BlackBerry World's service has been
started, which normally needs a tap from the user after each boot. The *autostart hook*
(`bb10/autostart-hook`) removes that step. It is a small shared library placed in the library
folder of one stock app whose headless process BB10 starts at every boot. The process loads the
hook in place of the system logging library; the hook forwards every logging call to the real
library and, once per boot, sends the invocation that starts BlackBerry World's service. It runs
as that app's unprivileged user and decides nothing.

The root chain starts roughly three minutes after BB10 begins to boot, and later if the phone is
left locked.

### 2. The boot chooser

The *boot chooser* (`bb10/boot-chooser`) is a shell script installed as an add-on under
`/var/addons/bb2droid`. At every boot it:

1. refuses to do anything unless its folders are owned by root with mode `0700`, or if its off
   file exists;
2. judges the previous attempt from its own record and from marker files on the card's first
   partition;
3. waits while the phone is locked, and never proceeds automatically if the lock state is unknown;
4. checks the SHA-256 of every tool and of the *boot bundle* against the list the installer
   wrote, checks that the card carries the expected disk signature, and checks the battery level;
5. shows a system dialog: stay on BB10, or start Android, with an optional countdown and a key
   that keeps BB10.

A resident instance of the same script serves the *boot chooser app* (`bb10/boot-chooser-app`),
an unprivileged full-screen BB10 app. The app talks to the chooser through two PPS objects, shows
progress, and can request a start, a rehearsal, a cancel or a settings change. Every request is
checked against allow-lists by the chooser.

Until the setting `armed=1` is made, every run is a rehearsal: all steps up to the launch, then
everything is undone and BB10 stays up. After repeated attempts without a success marker,
automatic start stops and the chooser only asks.

### 3. Preparing the handoff

When Android is chosen, the chooser:

1. runs the loader's self-tests (once per loader build): each exercises one part of the masked
   sequence, such as an MMU off/on cycle, and returns to QNX;
2. reserves two objects in *preserved memory* with `pmem-object` and checks that their addresses
   are the ones the boot bundle was built for;
3. runs the loader's full set of checks without masking anything;
4. waits for the stock software's next TrustZone watchdog pet, so that a full period lies ahead,
   then reads the watchdog state with `tzwdt-state` (see [Watchdogs](#watchdogs));
5. does a dry run: the real masked code runs, including parking CPU1 and switching the MMU off on
   CPU0, then turns everything back on and returns to QNX;
6. wakes the screen, pauses the PMIC watchdog with the stock command, and starts a read of the
   card so that the card's supply rails are on;
7. verifies the hashes of the loader and the bundle once more and starts the loader.

Any failure or cancellation undoes the watchdog and state changes and leaves BB10 running.

### 4. The loader

`handoff-loader` (`bb10/loader`) runs as root under QNX. It:

1. validates the bundle: header, checksum, every segment and every address against this boot's
   preserved-memory reservations and a fixed deny list;
2. copies a trampoline, the payload and the segments into one physically contiguous buffer and
   builds a level-1 translation table with an identity mapping for the trampoline;
3. places the exported TrustZone watchdog state where the kernel will find it;
4. pets the AP watchdog, masks interrupts, sends CPU1 to a stub in the park page (see
   [Parked core and SMP](#parked-core-and-smp)), and on CPU0 switches to its own table, flushes
   and disables the data cache, turns the MMU off and jumps to the payload.

Every instruction that runs with interrupts masked is in one assembly file. The build disassembles
the linked image and fails unless a list of properties holds, among them that privileged writes
exist only in the masked sections and that the dry-run copy of the code differs from the real one
only by having each privileged write replaced by a no-op. The loader maps physical memory
writable only for the AP watchdog registers and its own preserved-memory objects. It never writes
flash.

### 5. The payload

The payload (`bb10/payload`) is a position-independent flat binary of a few kilobytes that runs
with the MMU off. It keeps petting the AP watchdog, records its progress in preserved memory,
copies the kernel image, the ATAG list and the ramdisk to their final addresses, verifies the
copies, and jumps to the kernel with `r0 = 0`, the machine id in `r1` and the ATAG address in
`r2`.

Every address the payload may write is decided on the host when the payload header is filled in,
is checked again by the loader on the phone, and is checked a third time by the payload against a
deny table in its own header. Addresses below the start of RAM (all device registers except the
timer and watchdog block), the memory shared with the modem and other processors, TrustZone's
memory and BB10's reset records are refused.

If the payload stops for any reason it stops petting, and the AP watchdog resets the phone into
BB10.

### 6. The kernel

The kernel (`kernel/msm8960`) is Linux 3.4.113 from a LineageOS tree for another MSM8960 phone,
plus a patch series that adds the Classic as a board. The board code:

- uses only the two RAM ranges named in the ATAG list (753 MiB at `0x90000000` and 1024 MiB at
  `0xC0000000`), so nothing below BB10's ordinary RAM is overwritten;
- takes over the three watchdogs;
- releases the parked core;
- keeps a persistent kernel log (RAM console) and an early-boot breadcrumb page in preserved
  memory;
- takes over the display as BB10 left it, without a panel reset, and draws a boot picture;
- reads the microSD card on the supply rails BB10 left on, without writing to the PMIC regulators;
- holds a wakelock so that the system never suspends: the suspend path of this SoC goes through
  firmware interfaces the board has not set up.

Each driver is enabled by a switch on the kernel command line and is off without it. The boot
configurations in `devices/classic/boot` hold the command line;
[its README](../devices/classic/boot/README.md) documents every switch.

### 7. Android

The ramdisk comes from the boot bundle as `ATAG_INITRD2`. First-stage init mounts `system` and
`vendor` from the card, then `/data`. The device tree is `devices/classic/android/device`. There
is no recovery, no verified boot and no A/B scheme.

## Watchdogs

Three independent watchdogs run under BB10 and keep running after QNX stops. Each resets the
phone if nobody services it.

| Watchdog | Under BB10 | During the handoff | Under Linux |
|---|---|---|---|
| *AP watchdog* (SoC timer block) | Petted by BB10; resets about 55 s after the last pet | The loader pets once before masking interrupts; the payload pets while it copies | The kernel reprograms it and pets from a timer (`q20_wdt=takeover`). `q20_wdt_max=N` stops the pets after N seconds |
| *PMIC watchdog* (in the PM8922) | Petted every 40 s by BB10 | The boot chooser pauses it with the stock command just before the launch, and turns it back on if the launch is aborted | The kernel arms it again and pets every 20 s (`q20_tft=pet`). Unserviced, it reset the phone under a minute after the handoff |
| *TrustZone watchdog* | A stock daemon sends a pet every 480 s. Each pet carries a token derived from a counter and from a hash over the daemon's own memory. It cannot be switched off | `tzwdt-state` reads the counter and recomputes the hash, read-only, and checks the result against the token the daemon last sent. The loader passes that state on | The kernel computes the tokens and sends the pets every 240 s with the stock command (`q20_tz=pet`). Without them TrustZone resets the phone about ten minutes after the last pet |

The TrustZone part depends on the exact firmware build: `tzwdt-state` identifies the two stock
executables by size and SHA-256 and refuses to interpret anything else. The values are in
`devices/classic/bb10/tzwdt-firmware-profile.h`.

A restart under Linux is a watchdog reset: the kernel has no other reset path on this board.

## Parked core and SMP

The Classic has two CPU cores. QNX cannot be asked to switch the second one off, so the loader
moves it, before CPU0 leaves QNX, into a stub that lives in one page of preserved memory. There
the *parked core* waits with its MMU and data cache off and looks at a release word each time it
wakes.

With `q20_smp=boot` the kernel checks that the stub is alive, writes the address of its secondary
entry code into the release word and sends an event. The entry code records the core's state;
CPU0 inspects that record before it lets the core continue into the kernel. A failure at any step
leaves Linux running on one core. The second core cannot be taken offline again, and neither core
is frequency-scaled: both stay on the clock and rail BB10 left.

The address of the park page changes with the reservation, so it is appended to the kernel
command line (`q20_park=`) when the boot bundle is made.

On a phone with more cores (the Passport has four) every other core is parked the same way, each
in a slot of its own in the park page with its own copy of the stub and its own release word;
CPU0 leaves QNX only when every slot shows its marker. What the kernel does with more than one
parked core is not decided yet.

## Preserved memory

BB10 keeps a 14 MiB region of RAM whose contents survive a warm reset; a stock daemon hands out
named objects inside it. bb2droid reserves two objects there at every boot:

| Object | Size | Use |
|---|---|---|
| `bb2droid_trace` | 512 KiB | Stage words and a text log from the loader and the payload, the kernel's breadcrumb page, and the kernel's RAM console |
| `bb2droid_park` | 4 KiB | The parked core's stub, and the block through which the TrustZone watchdog state reaches the kernel |

After a reset back into BB10, the trace and the kernel log of the failed or finished run can be
read from these objects. Reservations do not outlive a boot, and the address of an object depends
on what was reserved before it, which is why the chooser compares the addresses with the ones the
bundle was made for and stops if they differ.

Preserved memory lies outside the RAM given to Linux.

## The boot bundle

One file, made on the host by `bb10/loader/make-boot-bundle.sh`, at most 12 MiB:

| Part | Loaded at | Source |
|---|---|---|
| Payload with its filled-in header | chosen by the loader | `bb10/payload` |
| Kernel `zImage` | `0x92000000` | `kernel/msm8960` |
| Boot parameters (ATAG list: memory ranges, command line, ramdisk position) | `0x90000100` | `kernel/msm8960/make-atags.py` from `devices/classic/boot/*.json` |
| Android ramdisk (optional) | `0x93000000` by default | `android/ramdisk` |

A bundle is tied to the preserved-memory addresses it was built for.

## microSD card layout

MBR partition table with a fixed disk signature that the boot chooser checks.

| Partition | Size | Contents |
|---|---|---|
| 1 | 256 MiB, FAT32 | The partition BB10 sees. It must exist: BB10 reading the card is what keeps the card powered at the moment of the handoff. Also carries the chooser's marker files |
| 2 | 3 GiB, ext4 | `system` |
| 3 | 256 MiB, ext4 | `vendor` |
| 4 | the rest, ext4 | `/data`, formatted by Android on first boot. Not encrypted |

## Returning to BB10

- **Restart from Android.** The kernel programs a short AP watchdog timeout and lets it bite.
  The SoC resets and the stock boot chain boots BB10.
- **Hang.** If the kernel stops, a watchdog resets the phone into BB10. A hang in Android
  user space with a live kernel is not caught when `q20_wdt_max=0`, which both shipped boot
  configurations set.
- **By hand.** Holding the power key for about 15 seconds forces a reset.

On the next BB10 boot the chooser runs again. The marker files on the card's first partition
connect the two systems: the chooser writes a nonce before each launch; Android is meant to
answer with a keyed token after a successful boot, and can request the system for the next boot.
The Android side of this is not implemented yet, so the chooser currently counts every launch as
unconfirmed.

## Glossary

| Term | Meaning |
|---|---|
| handoff | BB10 stops QNX and passes the CPU to Linux. One-way: nothing returns to QNX |
| loader | `handoff-loader`, the BB10 program that performs the handoff |
| payload | The bare-metal code that runs after QNX has stopped, places the kernel and jumps to it |
| blob | The payload with its header filled in for one run |
| boot bundle | Payload, kernel, boot parameters and ramdisk in one file |
| boot configuration | A JSON file from which the boot parameters are made (`devices/classic/boot`) |
| boot parameters | The ATAG list given to the kernel: memory ranges, command line, ramdisk position |
| boot chooser | The BB10-side service that decides, at each boot, between BB10 and Android and runs the handoff procedure |
| boot chooser app | The BB10 app through which the user talks to the boot chooser |
| autostart hook | The library that starts the root boot chain, and with it the boot chooser, without user action |
| add-on | A folder under `/var/addons` whose start script the rooting tool's boot chain runs as root |
| parked core | The second CPU core, held in a stub during the handoff until the kernel releases it |
| park page | The page of preserved memory that holds the parked core's stub |
| AP watchdog | The watchdog in the SoC's timer block |
| PMIC watchdog | The watchdog inside the PM8922 power-management chip |
| TrustZone watchdog | The watchdog enforced by the secure world, serviced with tokens |
| pet | One servicing of a watchdog |
| preserved memory | A RAM region whose contents survive a warm reset; shared ground between BB10, the payload and Linux |
| trace | The stage words and text log the loader and payload leave in preserved memory |
| breadcrumb page | A page of preserved memory in which the kernel's earliest code records how far it got |
| RAM console | The kernel log kept in preserved memory, readable from BB10 after a reset |
| card markers | Small files on the card's first partition through which the boot chooser and Android exchange attempt and success information |
| rehearsal | A run of the whole procedure that stops before the launch and undoes its changes |
| dry run | The loader's masked sequence executed for real, then reversed, returning to QNX |
| armed | The setting that allows a real handoff instead of a rehearsal |
| device profile | The per-device values under `devices/<name>/` |
| root boot chain | What the rooting tool runs as root after BB10 has booted |
