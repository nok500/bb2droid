<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# BlackBerry Passport (not supported yet)

The device folder for the BlackBerry Passport (SQW100 series, MSM8974AA). Its memory layout is
measured (`hardware/memory-map.csv`, from `tools/ram-map`), and the memory values of the
profile in `bb10/` come from it, as do the watchdog and clock pages and the core count. The
TrustZone (SCM) windows are not measured yet: `device-profile.h` says so
(`DEV_PROFILE_COMPLETE 0`), which lets only the tools listed under "Files" be built for this
phone, and `tzwdt-firmware-profile.h` stops the build with an error that names what is missing.
Nothing in `devices/classic/` holds for this phone. Read [docs/porting.md](../../docs/porting.md)
first.

## Where it stands (2026-12-08)

Nothing here boots Android yet. Each step below ran on one retail Passport; none of it has been
tried on another one.

| Stage | What | State |
|---|---|---|
| 1 | Measure from BB10, read-only | Done: RAM map, preserved memory, the AP watchdog, the MPM clock, the PMIC watchdogs (below) |
| 2 | Loader and payload for the MSM8974 | Done: the handoff parks CPU1 to CPU3, each in its own slot of the park page, and the payload runs on CPU0 |
| 3 | Handoffs that only return to BB10 | Done, by timing: holds of 0, 3 and 6 pets reset at 25, 55 and 87 s. RAM does not survive (BB10's `reset-cause` follows every watchdog reset with a hard reset), so the reset time is the only result |
| 4 | A first kernel ([`kernel/msm8974`](../../kernel/msm8974/README.md)) | Runs, and stops early. A stand-in kernel ([`jump-probe`](../../kernel/msm8974/jump-probe/README.md)) showed that the payload enters a kernel at `0x80008000`. The kernel with timing checkpoints got past `time_init` and stopped before `calibrate_delay` returned: most likely the timer's interrupt never reaches the CPU. Next: a run whose reset time says whether the timer counts, whether its interrupt goes pending in the GIC, and whether it reaches the CPU |
| 5 | A USB shell, then Android to `adb` | Not started |
| 6 | Android on screen | Not started |

A handoff on this phone needs the PMIC watchdogs and the AFP timer paused first
(`tools/pmic-wdpause off`, which runs `bb10/afp-timer off`), and the loader's
`--pmic-wdogs-paused`; see items 7 to 9 below.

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
  Classic's deny ranges holds. The loader checks a blob's RAM window against the profile's
  `DEV_RAM_LO` and `DEV_RAM_LAST` (`0x00000000`–`0xDFFFFFFF` here).
- **Handoff.** The idea carries over. The payload and the loader have MSM8974 builds
  (`DEVICE=passport bb10/payload/build.sh`, `DEVICE=passport bb10/loader/build.sh`): both pet the
  AP watchdog page at `0xF9017000` and count time on the MPM sleep counter, and their host tests
  run them with models of those two pages. The loader parks each of the three other cores in a
  slot of its own in the park page; on this phone it runs `handoff --check` and the rehearsal,
  and asks for `--pmic-wdogs-paused` on a real run, after both PMIC watchdogs below, and the AFP
  one's timer, are paused with `tools/pmic-wdpause off`.
- **PMIC watchdogs.** `physmem-read ssbi` and `pmicwd`, and the kernel's TFT watchdog driver,
  talk to the PM8922 over SSBI. The Passport's PM8941 has two watchdogs on SPMI, the PMIC one
  and the thermal one (`AFP`, the Classic's TFT), and a handoff pauses both (stage 5 below);
  `physmem-read` reads them, and the kernel needs an SPMI driver of its own.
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
4. **AP watchdog and clock**: done, with `physmem-read peek` (the Passport build had then only
   `alloc` and `peek`). The watchdog is a block of its own at `0xF9017000`, laid out as in the kernel's
   `msm_watchdog_v2.c` (pet +0x04, enable +0x08, status +0x0C, bark +0x10, bite +0x14, at 32768
   Hz). BB10 runs it with a bark of 25 s and a bite of 26 s, about half the Classic's, and the
   status count stays under 2 s since the last pet. The 32768 Hz MPM sleep counter at
   `0xFC4A3000` (a plain 32-bit up-counter at offset 0, read-only) is the clock the payload can
   count in, at the Classic's rate. So the Classic's one timer and watchdog block
   (`DEV_KPSS_BASE`) becomes two pages here, which is a change to the payload and the loader
   before it is a profile value.
5. **Stock processes**: which ones service the watchdogs, and under which names; the SCM buffer
   windows (`DEV_SCM_WINDOWS`) belong to that study. The PMIC watchdog part is read, from the
   stock `/proc/boot/watchdog` (the same program as the Classic's, `watchdog-msm8960`, built
   2015-07-23) and its log, not yet from the PMIC itself:
   - One process, `/proc/boot/watchdog -U 64:64`, pets three watchdogs every 50 s, which it
     calls `Krait` (the AP watchdog), `PMIC` and `AFP`. There is no `/dev/pmic`; it reaches the
     PM8941 through `/dev/spmi`, with a devctl the tool sends itself: read `0xC01C0502`, write
     `0x801C0501`, read-modify-write `0xC01C050A`. Each sends a 28-byte header (slave id, a
     second word, 0 here, the register address and the length) and the data.
   - Its watchdogs are a list of descriptions in the program, with the times it sets:

     | Name | Mask bit | Registers (SPMI slave 0) | Bark | Bite |
     |---|---|---|---|---|
     | `Krait` | 1 | the AP watchdog, `0xF9017000` | 25 s | 26 s |
     | `PMIC` | 2 | power-on block: bark `0x854`, bite `0x855` (seconds), reset type `0x856`, enable `0x857` bit 7, pet `0x858` | 100 s | 1 s after the bark |
     | `AFP` | 4 | enable `0x86B` bit 7, bark and bite codes `0x1645` (behind the unlock register `0x16D0`), pet `0x1644` | 120 s | 2 s after the bark |

     `AFP` is the one the program calls TFT on the Classic, and it reports AFP's bark as the
     thermal watchdog's; the Classic's `0x2B1`, which its boot chooser pauses with `-d 4`, is the
     same watchdog on the PM8922. The PMIC watchdog is a second one, which the Classic's handoff
     does not pause.
   - `-d <mask>` and `-e <mask>` go, on this SoC, through the same loop as the normal start: for
     each watchdog whose bit is set it first configures it (the PMIC one: off, then `0x854` to
     `0x856` written; AFP: `0x1645` and `0x1646` written only if they differ from the times),
     then disables or enables it with one write of the enable register.
   - So a handoff on this phone pauses both PMIC watchdogs, `watchdog -d 6`, and checks that
     `0x857` and `0x86B` read with bit 7 clear; the AP watchdog stays on and the payload pets it.
     Read from the program only; nothing has been paused or written.
   - On the phone (2026-12-08, `physmem-read pmicwd`, read-only, as root after `pathtrust`):
     both watchdogs are on. PMIC: `0x857` = `0x80`, bark `0x854` = `0x64` (100 s), bite `0x855`
     = `0x01` (1 s), reset type `0x856` = `0x0E`. AFP: `0x86B` = `0x80`, `0x1645` = `0x87`
     (bark code 3 and bite code 1, as the program's times give, and bit 7 set), `0x1646` = 0;
     its block (peripheral `0x16`) has type `0x02` and subtype `0x07`. Every read answered with
     status 1, the number of bytes read, which is what the stock client takes for success.
   - `tools/pmic-wdpause` does the pause and the restore for the stage 3 handoffs (`off`:
     `-d 6`, then both enable bits must read 0, or both are switched back on; `on`: `-e 6`, then
     both must read 1). On the phone (2026-12-08, as root after `pathtrust`): `off` returned
     `PAUSED` with `0x857` and `0x86B` both `0x00`, and `on` returned `RESTORED` with both back
     at `0x80`; the timers stayed as they were. `-e 6` returned at once, so this phone takes
     the program's SPMI path, as read from the program. The stock daemon kept running.
     Since the stage 3 runs below, `off` also runs `bb10/afp-timer off` and `on` runs
     `afp-timer on`: `PAUSED` and `RESTORED` then need the AFP timer's enable (`0x1645` bit 7)
     to read 0 or 1 as well. On the phone that way: `off` gave `PAUSED` (`0x857` `0x00`,
     `0x86B` `0x00`, `0x1645` `0x07`), `on` gave `RESTORED` (`0x80`, `0x80`, `0x87`).
6. **The loader's clock and masked section**: done, with the Passport build of the loader
   (`DEVICE=passport bb10/loader/build.sh`), run as root from a folder under `/var/rootdata` after
   `pathtrust`. `handoff-loader info` sees four cores, measures the MPM counter from CPU0 and CPU1
   at about 32 760 Hz against `clock_gettime`, and chooses it; `irqoff 0 10` masks interrupts and
   asynchronous aborts on CPU0, holds 10 ms on the MPM count (327 ticks, 9.98 ms; the loop count
   agrees) and returns. As on the Classic, `cpsid` leaves CPSR.F clear. CPU1's TTBR1 differs from
   CPU0's (per-core kernel tables) and its VBAR reads 0. Neither matters for parking: the park
   path sets TTBCR to 0, so TTBR1 is not used while a core is out of QNX and is never written,
   and with SCTLR.V set on every core (high vectors) VBAR is not used.
7. **The rally on four cores**: done, with the Passport build of `2b35b48`. `handoff-loader rally
   10` and `rally 100` start a thread on each of CPU1, CPU2 and CPU3 (all READY within 5 ms),
   mask every core (CPSR `0x6000019f` on all four), hold 10 and 100 ms on the MPM count (327 and
   3276 ticks; the loop count agrees), release, and every core unmasks and returns; QNX goes on.
   Each other core parked within a few iterations of T0's GO.
8. **The handoff with three parked cores**: the rehearsal done, with the Passport build of
   `02f5565`. `pmem-object reserve` put the trace object at `0xD15000` and the park page at
   `0xD95000`, the start of the free tail. `handoff --check` passed, and `handoff --dry` with a
   hold blob returned `HANDOFF-DRY-OK`: the threads on CPU1, CPU2 and CPU3 were READY within
   5 ms; each core masked, switched to the loader's table, went into the stub of its own slot
   (`+0x000`, `+0x800`, `+0xC00`) with SCTLR `0x10c57878` (MMU and data cache off), slept, and
   came back on CPU0's one `sev` (two looks at its release word each); CPU0 turned its own MMU
   and data cache off and on, and the blob and table read back unchanged. The masked section took
   335 µs on the MPM count; QNX carried on. A real run was then refused on four cores until the
   PMIC watchdogs were understood; it now needs `--pmic-wdogs-paused` (stage 5 and "Decisions").
9. **The first real handoff** (stage 3): run, with the Passport build of `047947e` and a `hold`
   blob (three pets a second apart, then none), after `pmic-wdpause off` returned `PAUSED`. The
   loader parked CPU1, CPU2 and CPU3 and entered the blob; QNX stopped. The phone reset by
   itself and BB10 came back about two minutes later, with both PMIC watchdogs on again. BB10's
   reset history (`/dev/shmem/reset_info.txt`) shows two resets a second apart. The first,
   "trustzone initiated" by `err_fatal__krait_wd`, is the AP watchdog's bark, handled by
   TrustZone: a warm reset (`PON_WARM_RESET_REASON1` = 0x2) that keeps RAM. In the boot after
   it, BB10 saved its own preserved logs to `/var/log` (`slogger2_reset_persisted.tmp.*`
   holds the log of the boot before the handoff, up to 18:51), so preserved memory, and with
   it the trace, was still there. Then BB10's `reset-cause` asked for a second, hard reset
   ("hard reset following soft reset"), which loses RAM: after it the trace and BB10's own
   preserved objects were gone, and the word page read as decayed RAM.

   Why (read from `/proc/boot/reset-cause` and `reset-cause-msm8960.so`, not run): at every
   boot the library arms a flag in IMEM (`watchdog_flag` = `0xB2C6A98E` at `+0x14`,
   subreason `0xE5A80900`), and only BB10's clean shutdown changes it. A boot that finds it
   armed is taken for a kernel panic or watchdog reset: `reset-cause` saves its logs and
   initiates a hard reset. A handoff never shuts BB10 down, so every reset after one ends
   this way, whether the watchdog's or the payload's own. Changing the flag would mean
   writing to IMEM, which this project does not do. The reset came about 29 s after entry
   (the boot report's clock against the loader's start), which fits three pets and a 25 s
   bark better than none, but is a hint, not a proof that the payload ran.
   A second run (loader `047947e`, a `hold-long` blob cut to 12 pets 10 s apart, run id
   `0x12080003`) was meant to time the reset: about 145 s after entry if the payload pets, about
   25 s if it does not. The phone went dark, by the operator's watch, about 150 s after entry,
   which fits a payload that petted for two minutes. But it did not reset: it stayed off until
   it was switched on with the power key. BB10 recorded only that start ("power loss", PON
   reason `0x80`, the power key), no reset at the time it went dark, and the IMEM flags read as
   garbage, so IMEM had lost power too. What switched the phone off is not known: both PMIC
   watchdogs were paused, and the first run, which barked after 25 s, ended in a warm reset.
   Either the payload ran for two minutes, or something else on the phone acts after about two
   minutes without QNX. The procedure also needs `pathtrust` on `pmic-wdpause.sh`; without it
   `sh` refuses the script (the `&&` in the run command stops there).
   A third run (a `hold-long` blob cut to 3 pets 10 s apart, run id `0x12080004`) settles that
   the payload runs: it entered at 19:19:47 (the computer's clock, as the loader's last line
   arrived) and the first boot after the reset read the clock as 19:20:43, about a second into
   that boot. So the reset came about 55 s after entry: 30 s of pets and the 25 s bark, as the
   blob's timeline says, against about 25 s had the payload not run. The phone reset by itself,
   the same two resets as the first run (the watchdog's, handled by TrustZone, then the hard
   reset BB10's `reset-cause` asks for). The rehearsal before it was refused once,
   `REFUSED-TABLE-UNSTABLE` with a placement conflict (the process had mapped something at the
   identity slot by the time the section began), and passed when repeated.
   A fourth run (6 pets 10 s apart, run id `0x12080005`, entry 19:23:34, bark due at about
   19:24:59) went dark at about that time by the operator's account, but switched the phone off,
   as the two-minute run had. BB10 classed the start by the power key that followed as a "TFT
   watchdog" reset (cause `0x565`; PMIC reason `0x18800000`, the same as the two-minute run's
   "power loss"). TFT is the stock program's name for the thermal watchdog it calls AFP, which
   `pmic-wdpause off` had reported paused (`0x86B` = `0x00`). So: holds that end within about
   55 s reset the phone; holds of 85 s and 145 s switch it off, and BB10 at least once blames the
   thermal watchdog. Either clearing `0x86B` bit 7 does not stop that watchdog's bite, or
   something else powers the phone off between about 55 s and 85 s after entry. Not yet known.
   Why, read from the stock watchdog program (not tried on the phone): the watchdog it calls
   AFP, TFT or "thermal" has two separate enable bits. Its timer lives in the block at `0x1600`
   (type 2, subtype 7: by Qualcomm's numbering the MISC block of the switch-mode charger, and
   the program's library calls are `pm_smbc_*_tft_wdog`): `0x1645` holds the bark code in bits
   1:0 (30, 60, 90, 120 s), the bite code in bits 3:2 (+2, +4 s...) and **the timer's enable in
   bit 7**, written behind the unlock `0x16D0` = `0xA5`. `0x86B` bit 7, the bit `-d 6` clears,
   is in the power-on block, next to `0x86A` (`pon_afp_reset_ctl` = 4 in BB10's boot report); by
   the layout of the Linux `qpnp-power-on` driver that pair is the AFP reset's type and its
   enable, and type 4 is a shutdown. So the pause leaves the timer itself running (`0x1645`
   reads `0x87` after it), and the stock daemon, which pets every 50 s, last petted it 0 to 50 s
   before entry: it expires 72 to 122 s after entry. That fits every run: the resets at 25 s
   and 55 s came first; the hold that would bark at 85 s was cut off by it, and so was the
   two-minute one, each a power-off; BB10 named the cause "TFT watchdog". Why it still powers
   the phone off with `0x86B` bit 7 clear is not known (another path from the charger block,
   or the PMIC's own handling). For now a handoff has 72 s, counted from entry, before the
   phone switches off; stopping the timer needs a PMIC write (`0x1645` bit 7 behind
   `0x16D0`), which no tool here makes.
   Neither stock program nor the Linux driver stops that timer. The stock program's only write
   to `0x1645` (in its configure step, at start-up) always sets bit 7, and `-d`/`-e` touch only
   `0x86B`. The BBAndroids kernel's `qpnp-charger.c` names the block (`SMBB_MISC_SUBTYPE` 0x07)
   but defines nothing at `+0x44`/`+0x45` and never pets or stops the timer; its own boot chain
   presumably leaves it off, as BB10's does not. So a kernel started by the handoff would be
   switched off 72 to 122 s after entry too, unless something clears `0x1645` bit 7 (behind
   `0x16D0` = `0xA5`, the stock program's own sequence) or pets it. That is a PMIC write this
   project has not made so far; it is the owner's decision. BB10's start-up configure writes
   `0x87` again, so a reboot restores it.
   With the timer stopped the hold ends in a reset, as the AP watchdog says it should.
   `bb10/afp-timer` (decided by the owner) clears `0x1645` bit 7 that way. On 2026-12-08 19:41
   the 6-pet hold (run id `0x12080005`) was started after `pmic-wdpause off` returned `PAUSED`
   and `afp-timer off` read back `0x07`. Entry at 19:41:57; the screen went dark and the phone
   restarted by itself, with no key pressed. BB10 recorded reset 12 at 19:43:24, "trustzone
   initiated" by `err_fatal__krait_wd`, 87 s after entry (60 s of pets, then the 25 s bark),
   and `reset-cause`'s hard reset a second later; no "TFT watchdog", no power-off. Both PMIC
   watchdogs and `0x1645` (`0x87`) were back as stock after the boot. So the timer was what
   switched the phone off, and a handoff can now hold past 72 s.
10. **The memory banks given to Linux** (`LINUX_BANKS`): decided, not measured. The first
   kernels get the high bank, `0x80000000`–`0xDFFFFFFF` (see "Decisions").

Do not run a tool built for the Classic on a Passport. `physmem-read` and `register-dump` read
fixed Classic physical addresses, which on this SoC are other registers or no device at all,
and a Classic build of `pmem-object` expects the Classic's region; such a read can hang or reset
the phone. Build with `DEVICE=passport`, which allows only what the profile supports.

## Decisions

| Date | Decision | Why |
|---|---|---|
| 2026-12-08 | A kernel bundle on an MSM8974 build passes only if its zImage has **no** Q20 breadcrumb block and its ATAG list **no** `q20_ramcon=` (loader, `make-atags.py` with `DEVICE=passport`); every other check stays. `make-boot-bundle.sh` with `DEVICE=passport` carries `zImage-dtb` unchanged to `0x80008000` and the ATAGs to `0x81E00000` (`devices/passport/boot/default.json`) | The Passport kernel writes nothing into preserved memory, a stronger guarantee than "only into the object", and BB10's hard reset wipes RAM anyway. The owner chose this over porting the breadcrumbs |
| 2026-12-08 | Each other core parks in a slot of its own in the one park page (`+0x000`, `+0x800`, `+0xC00`), with its own parameter block in the trampoline page | The stub, trampoline 3 and `handoff_t1` stay unchanged, each core waking only on its own release word; one page keeps the reservation and the kernel's `q20_park=` as they are |
| 2026-12-08 | Stage 3 ends with the payload proven by timing alone; the trace is not read back | Every reset after a handoff is followed by BB10's `reset-cause` hard reset, which clears RAM, and the flag it reads is in IMEM, which the project does not write. The timings (25, 55 and 87 s for 0, 3 and 6 pets) show the payload running and petting; decided by the owner |
| 2026-12-08 | A tool of our own, `bb10/afp-timer`, clears the AFP timer's enable (`0x1645` bit 7) before a stage 3 handoff, with the stock program's unlock-write-relock sequence; it can make only those three writes | No stock program and no Linux driver stops that timer, and with it running the phone switches off 72 to 122 s after entry, a handoff or a kernel alike. The first PMIC write not made through a stock BB10 program; decided by the owner |
| 2026-12-08 | A real run on a build for more than two cores needs `--pmic-wdogs-paused`, the operator's word that `tools/pmic-wdpause off` returned `PAUSED`; without it, on any number of cores online, it is refused | The pause works on the phone, but the loader has no way to read the PMIC (no SPMI, no devctl, by its static checks); the stock program runs the two PMIC watchdogs whatever cores are online. Replaces the row below |
| 2026-12-08 | ~~On four cores the loader allows `handoff --check` and the rehearsal, and refuses a real run~~ (replaced by the row above) | The rehearsal proves the parking on the phone and comes back; a real run needs the PMIC watchdog and its pause, which are not known yet |
| 2026-12-08 | The payload counts time on the MPM sleep counter (`0xFC4A3000`, 32768 Hz), not the ARM generic timer | A plain memory read, so the payload's static checks allow no new instruction; 33 ticks per millisecond makes waits 0.7 % long, harmless against a 26 s bite |
| 2026-12-08 | The first kernels get the high bank only (`0x80000000`–`0xDFFFFFFF`), loaded at `0x80008000` | A 3.4 kernel cannot use RAM below where it is loaded, and the low bank starts with BB10's preserved memory, firmware and boot image; 1.5 GiB is enough for a first Android boot, and the free low RAM can be added later |
| 2026-12-08 | No AP watchdog reprogramming on the MSM8974 | The Classic's sequence is the stock BB10 one for its block; the Passport's stock sequence is not known, so the payload only pets |

## Files

| File | State |
|---|---|
| `hardware/memory-map.csv` | The BB10 RAM map, in the form of the Classic's; the `linux` column marks the high bank (bank 1) |
| `bb10/device-profile.h` | Memory values, the watchdog and clock pages and the core count filled in; the SCM windows missing; marked incomplete, so of the tools only `pmem-object`, `physmem-read` (alloc, peek, spmi and pmicwd) and the loader build |
| `bb10/payload-policy.py` | The same memory values and the Linux bank; no SCM windows yet, so `make-payload.py` refuses TrustZone pets |
| `bb10/tzwdt-firmware-profile.h` | Skeleton; stops the build |
| `boot/default.json` | The boot configuration of the first kernels: ATAGs at `0x81E00000` with the high bank, `zImage-dtb` at `0x80008000`, the command line of the kernel's watchdog driver ([`boot/README.md`](boot/README.md)) |

`android/` comes later, in the order of the porting checklist.
