<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->
# camera-probe

Developer tool for issue #43 (camera and torch), published as it is. A read-only script for a
BlackBerry Classic running stock BB10, the flash and camera finder, samples every pin, PMIC
control, clock and RPM word that could take part in BB10's torch or camera, in phases: phone
quiet, torch on, torch off, rear viewfinder, front viewfinder, camera closed. A host tool
compares the phases. It answers the questions the torch driver and the camera power-up depend
on: which control BB10's torch switches and to what level, which rails, pins and clocks each
camera's viewfinder turns on, the exact RPM request words BB10 sends for the camera rails, and
the camera clock rate. Nothing in the handoff or in Android depends on it.

| File | Purpose |
|---|---|
| `bb10-camera-finder.sh` | Runs on BB10 as root. Samples TLMM 0-151, PM GPIO 1-44, MPP 1-12, five PMIC rails, the two PMIC flash current sinks, the camera, CSI, VFE and GSBI4 clocks and gates, and 202 RPM words through `physmem-read`; guided run with prompts, or one phase at a time |
| `camera-finder-diff.py` | Host side, Python 3 standard library. Lists what follows the torch, what follows each viewfinder, sets the two cameras side by side, flags noise, and names the candidates for the torch control |
| `hosttest/run.sh` | Host test of both with a fake reader |
| `hosttest/fake-physmem-read.py` | Fake `physmem-read` for the host test. Never copied to a phone |

## What it will not do

- It writes no register, no RAM, no PMIC register and no I2C device, and it drives no pin. Every
  read goes through the `peek`, `tlmm` and `ssbi` subcommands of `physmem-read`
  ([`bb10/physmem-read`](../../bb10/physmem-read/README.md)): read-only mappings, and for the
  PMIC the single "read byte" request. Nothing outside the lists below is read.
- It reads no register block whose clock may be off: not the CSIPHY, CSID, ISPIF, VFE or camera
  SMMU registers, not GSBI4 itself. Reading such a block stalls the bus and the watchdog resets
  the phone. Only the clock controllers (always clocked), the TLMM, the PMIC and the RPM's message
  RAM are read.
- It touches no boot area, no modem memory, no modem calibration data and nothing of the eMMC.
  TLMM 2 (`SPARK_RST_N`, the headset chip's reset) is read like every pin and, like every pin,
  never written.
- A PM GPIO register shows the bank its last writer selected, and selecting another bank is a
  write, so only the bank it shows is decoded. Regulator test registers are not read for the
  same reason, so an LDO's range and fine step are unknown (see the table below).
- On the phone, only `physmem-read` writes a file: its log (default
  `/var/rootdata/bb2droid/camera-finder.log`), so that after a hang its last line names the
  address.
- `physmem-read` is executed only when its checksum equals `BB2DROID_CAMERA_PROBE_CKSUM` and
  PathTrust reports it as trusted. The script registers nothing.
- The `log` stage runs `slog2info` without an option (no `-c`, which would clear the buffers).

## The reader and PathTrust

The default reader is the boot chooser's copy, `/var/addons/bb2droid/data/physmem-read`, which
`btool` registers with PathTrust at every boot while the boot chooser is on
([`bb10/boot-chooser`](../../bb10/boot-chooser/README.md); `boot-chooser.sh disable` takes it off
the list from the next boot). `-r <path>` names another reader. Use the trusted copy: on the
phone, a reader that had been run before its trust registration in the same boot got
"Operation not permitted", while the boot chooser's copy worked. So the script queries
PathTrust first (`pathtrust -t`) and does not start a reader it does not report as trusted.
The `check` stage shows the reader, its checksum and the trust state.

## What it reads, and why

"Research" is the camera research for issue #43 (sections 1.1, 2.4, 3.5 and step 0 of its plan).
"Assumption" marks what neither a phone reading nor a source confirms.

Per sample, 28 `physmem-read` runs, in this order:

| Run | What | Why, and source |
|---|---|---|
| `tlmm 0 151` | Every TLMM pin: function, direction, pull, drive, input and output level | The flash line, the camera power switches, the MCLK pins, reset lines. Research: flash on TLMM 3 (assumption), CAM_1V8_EN TLMM 22, CAM_PWR_EN TLMM 78 (both seen out-low on BB10), MCLK TLMM 5 (rear, assumption) and 4 (front, assumption), reset candidate TLMM 54, GSBI4 I2C on TLMM 20/21 |
| `ssbi 150 44`, `ssbi 050 12` | PM GPIO 1-44, MPP 1-12 | A flash or camera control on the PMIC. Addresses and fields as in the amplifier finder ([`tools/audio-probe`](../audio-probe/README.md)): `pm8xxx-gpio.c`, `pm8xxx-mpp.c`, `pm8921-core.c` |
| `ssbi 0c2 1`, `0c4`, `0cc`, `066`, `068` | Control registers of L11, L12, L16, LVS4, LVS5 | Research: L12 (1.25 V, rear sensor core) and L16 (2.825 V, analogue of both) are the two rails the issue names, off at BB10 idle; LVS4 (1.8 V, consumers NFC and camera flash) on at idle. L11 and LVS5 are the reference board's `cam_vana` and `cam_vio` (`board-8960-regulator.c`), read to rule them out (assumption: the Classic does not use them). Addresses: `regulator_data` of `pm8921-core.c`; fields: `pm8xxx-regulator.c` |
| `ssbi 049 1`, `0fb 1` | `FLASH_DRV0`, `FLASH_DRV1` | The PM8922's two flash current sinks (`leds-pm8xxx.c`; its LED map gives the PM8922 both). Never read on this phone before; research: not ruled out as the flash driver |
| `peek` x12 at `0x04000000` + | MMSS clock controller | Camera clocks 0-2, CSI 0-2, the CSIPHY timer, the VFE, the camera AHB and AXI gates, the footswitches, the halt vectors (below) |
| `peek 00902a20 1`, `00902a28 2`, `00902fd0 1` | Global clock controller | GSBI4 (the camera I2C bus): HCLK control, QUP MD and NS, `CLK_HALT_CFPB_STATEB` |
| `peek 00108000 32` | RPM status page, words 0-31 | Versions, sequence, the clock words (fabric and memory clocks), as in the amplifier finder. `rpm-8960.h` status ids |
| `peek 001087d4 85`, `peek 00108bd4 85` | RPM request and acknowledge pages, resources 117-201 (`PM8921_S1_0` to `PM8921_LVS7`) | What BB10 last asked the RPM for each regulator, and the RPM's answer: the words a later kernel step would copy for L12 and L16 (research 3.3). Pages at `MSM_RPM_BASE` + 0x600 and + 0xA00 (`devices-8960.c`), word = 4 x resource id (`rpm-8960.h`); kernel patch 0052 found that this RPM firmware leaves the status page's regulator words at 0 while the request and acknowledge pages are filled |

The MMSS clock controller words (`clock-8960.c`, `REG_MM()`, base `0x04000000`; footswitches
from `footswitch-8x60.c`). Each run covers only registers that source defines; the block is
always clocked, and `tools/register-dump` reads it on BB10:

| Offset, count | Registers | Decoded |
|---|---|---|
| `0x008` 1 | `AHB_EN` | `csi_p` b7, `vfe_p` b13, `smmu_p` b15 |
| `0x010` 3 | `CSI1_NS`, `AXI_NS`, `MAXI_EN` | `vfe_axi` b18 of `MAXI_EN` |
| `0x020` 3 | `MAXI_EN2`, `CSI1_CC`, `CSI1_MD` | |
| `0x038` 1 | `AHB_EN2` | raw |
| `0x040` 3 | `CSI0_CC`, `_MD`, `_NS` | |
| `0x058` 2 | `MISC_CC`, `MISC_CC2` | `csi_pix` b26 (source b25), `csi_rdi` b13 (source b12) |
| `0x104` 3 | `VFE_CC`, `_MD`, `_NS` | `vfe` b0, `csi_vfe` b12 |
| `0x140` 3 | `CAMCLK0_CC`, `_MD`, `_NS` | |
| `0x154` 6 | `CAMCLK1_CC`, `_MD`, `_NS`, `CSIPHYTIMER_CC`, `_MD`, `_NS` | timers 0, 1, 2 at b0, b9, b11 |
| `0x198` 3 | `VFE_GFS_CTL`, `VPE_GFS_CTL`, `GEMINI_GFS_CTL` (JPEG) | enable b8, clamp b5, retention b9 |
| `0x1C8` 9 | `DBG_BUS_VEC_A` to `_I` | halt bits (1 = stopped) of the branches above, as `clock-8960.c` names them |
| `0x220` 9 | `CAMCLK2_CC`, `_MD`, `_NS`, `CSI2_CC`, `_MD`, `_NS`, `MISC_CC3`, `VFE_CC2`, `DBG_BUS_VEC_J` | `MISC_CC3`: `csi_pix1` b10, `csi_rdi1` b2, `csi_rdi2` b6 |

Decoding, from `clock-8960.c` and `clock-local.h`:

- Camera, CSI and CSIPHY timer clocks: branch enable CC b0 (CSI PHY CC b8), root enable CC b2,
  M/N enable CC b5; NS b31:24 is N-M inverted, b15:14 the pre-divider, b2:0 the source; MD
  b15:8 is M. VFE: the same with N-M in NS b23:16 and the pre-divider in b11:10. GSBI4 QUP:
  branch NS b9, root NS b11, M/N enable NS b8, N-M in NS b23:16, pre-divider b4:3, source b2:0,
  M in MD b23:16; HCLK branch b4, hardware gating b6.
- Sources: multimedia mux 0 PXO 27 MHz, 1 PLL2 800 MHz, 2 PLL8 384 MHz, 4 ground; GSBI mux 0
  PXO, 3 PLL8. Other selections print as `sel<n>` with the rate `unknown`. `khz_if_on` is the
  rate the settings give, whether or not the branch runs; the table's 24 MHz camera clock is
  PLL8 / 4 x 1/4.
- LDO control byte: enable b7, pull-down b6, low-power mode b5, `vprog` b4:0. The fine step and
  the range are in test registers, not read, so the voltage is given for both fine steps of the
  normal range: NLDO 750 mV + 25 mV x `vprog` (+12.5 mV), PLDO 1.5 V + 50 mV x `vprog` (+25 mV).
  The research's idle readings fit: L12 0x54 is 1.25 V, L16 0x7A is 2.8 or 2.825 V. Switch
  (LVS): enable b7, pull-down b6 inverted, mode b5:4, pin control b3:0.
- Flash sinks: level b7:4 at 20 mA per step (15 = 300 mA), control b3:0 (0 manual, 1 and 2 the
  test buses, 3 PWM).
- RPM request words (`rpm-regulator-8960.c`): LDO and SMPS word 0 `uv` b22:0, `pd` b23, `pc`
  b27:24, `pf` b31:28; word 1 `ip` b9:0, `ia` b19:10, `fm` b22:20; switch `enable_state` b0,
  `pd` b1, `pc` b5:2, `pf` b9:6, `hpm` b11:10. PMIC clock buffer words are raw.

## Running it

You need a root shell on the phone that takes a script on standard input (`ssh` below stands for
it), the boot chooser installed and on at the last boot (for the trusted reader), the checksum
of that reader, and a second person to work the phone, or a hand free. The guided run reads the
answers on standard input, so the script is copied to the phone first:

```sh
SUM=$(cksum < bb10/physmem-read/out/physmem-read | awk '{print $1 ":" $2}')   # the build that was installed
F=tools/camera-probe/bb10-camera-finder.sh
P=/var/rootdata/bb2droid/bb10-camera-finder.sh
ssh <phone> "mkdir -p /var/rootdata/bb2droid && cat > $P" < $F
ssh <phone> "sh $P check"                                           # no hardware; reader, checksum, trust, log folder
ssh <phone> "BB2DROID_CAMERA_PROBE_CKSUM=$SUM sh $P run" | tee camera-run.txt
```

Start `ssh` without `-t`: the answers then go to the script and the output, prompts included,
to `tee`. `run [count] [pause]` takes 4 samples per phase, 2 seconds apart, by default. Each
sample is 28 `physmem-read` runs; expect some seconds per sample and keep each phase as it is
until the next prompt appears.

Before the run, on the phone: unlock it, set the screen timeout to its longest value, close the
Camera app, and make sure Quick Settings (swipe down from the top of the home screen) shows
Flashlight; add it under Settings > Quick Settings if not. That path is from the manuals of
other BB10 phones and not confirmed on the Classic.

| Prompt | On the phone | Then |
|---|---|---|
| `quiet` | Screen on, nothing open, torch off. Put the phone down | Enter |
| `torch-on` | Open Quick Settings and tap Flashlight; check that the LED is lit | Enter; leave the torch on until the next prompt |
| `torch-off` | Tap Flashlight again; check that the LED is dark | Enter |
| `rear` | Open the Camera app (rear camera, photo mode); set its flash to off; wait for a moving picture; hold the phone still | Enter; keep the viewfinder open |
| `front` | Switch the Camera app to the front camera; wait for the picture | Enter |
| `closed` | Close the Camera app; wait five seconds | Enter |

`q` and Enter at a prompt stops the run. Other phases, one at a time, any label of a-z, 0-9 and
`-` (the diff compares each with quiet), for example the video light or a flash photo if the
torch result is unclear:

```sh
ssh <phone> "BB2DROID_CAMERA_PROBE_CKSUM=$SUM sh $P sample video-light 4 1" > video-light.txt
ssh <phone> "BB2DROID_CAMERA_PROBE_CKSUM=$SUM sh $P -r /some/other/physmem-read sample quiet" > quiet.txt
```

The stages that ask nothing also run fed on standard input (`ssh <phone> "... sh -s sample
quiet" < $F`; options then go after `--`). After the camera has run, the `log` stage shows
BB10's log lines that may name the fitted rear sensor:

```sh
ssh <phone> "sh $P log" > camera-log.txt
ssh <phone> "sh $P lastlog"                                         # after a hang: where the reads stopped
```

`log` keeps only lines that name a sensor part (`3H7`, `8835`, `A2030`, `S5K`, `OV88`), camera
lines about the flash, the torch, a sensor or a detection, and flashlight or torch lines; it
replaces MAC-shaped and mail-shaped text and runs of eight or more hexadecimal digits with `#`
and keeps the last 200. That is a filter, not a guarantee: read the file before you share it.
Item lines carry pins, names and values, no address and no identifier. Keep raw runs out of the
repository; only derived constants go into board code and tables.

## Reading the result

```sh
python3 -I tools/camera-probe/camera-finder-diff.py camera-run.txt [video-light.txt ...] --json camera-diff.json
```

Samples are grouped by label, so any number of files may be given; a quiet phase is required.
Every field of every item is judged on its own. A field follows a phase when it has one value
in every quiet sample and another in every sample of that phase.

- (a) follows the torch: quiet against `torch-on`; `torch-off` shows `back to quiet`, `stays` or
  `mixed`. (b) and (c) follow the rear and the front viewfinder; `closed` shows. (d) other
  labels against quiet.
- (e) the items of (b) and (c) side by side, grouped as rails, pins, clocks, gates and power,
  PMIC GPIO and MPP, RPM status: each moved field as quiet/rear/front/closed and a tag, `rear
  only`, `front only`, `both`, `both, different values`.
- (f) noisy: more than one value within a phase; `NOISE IN QUIET` when that phase is quiet.
  Input pins, the RPM sequence word and anything a background task touches end up here; a field
  is not judged in a phase where it varies. With fewer than three samples in a phase, noise
  cannot be told from a change, and the diff warns.
- (g) candidates for the torch control: TLMM pins in GPIO function 0 driven while on, TLMM pins
  whose function changes, PM8922 flash sinks (with the current), PM GPIOs, MPPs, regulator
  enables, RPM words, and GSBI4 clocks that follow the torch.

What the outcomes mean, from the research's plan:

- One TLMM pin follows the torch and is back after: a GPIO-driven flash. A flash sink follows:
  its level is BB10's torch current. Two lines, or roles unclear: take more phases (video light,
  flash photo) before any write on Linux. A GSBI4 clock or the camera switches follow the
  torch: the flash driver may be an I2C chip on the camera bus. Nothing follows: possibly a
  pulse-coded line (samples are seconds apart and cannot see pulses) or an I2C chip; no torch
  write until the camera bus has been brought up.
- Viewfinders: which rails each camera needs (L12 expected for the rear only, L16 for both), the
  RPM request words to copy (`uv`, `ip`, `ia`, `fm` of `rpmreq`), the MCLK pin (function 1) and
  the camera clock rate (`khz_if_on` with `branch=1`), the switch polarity of TLMM 22 and 78, and
  which CSI, CSIPHY timer and VFE clocks run. A request word that `stays` after closing is the
  last vote BB10 sent, not proof the rail is still on.
- It cannot see the sensor's I2C traffic or ID, the CSIPHY, CSID and VFE settings (lane count,
  settle count), a PM GPIO's level while its register shows another bank, or the LDO range.

Input lines it does not recognise (an ssh banner saved into the file, for example) are refused
with the file and line number and exit code 2; a failed or cut-short run is reported as a
warning and its incomplete sample left out. `--json` writes the same result as JSON.

## Testing

```sh
sh tools/camera-probe/hosttest/run.sh
```

Needs `sh`, `ksh`, `awk` and Python 3 on the host; no phone and no Docker. Last line
`HOSTTEST pass=90 fail=0`. It checks the script statically (no write of any kind, the commands
the BB10 shell has, the exact read list, the boot chooser's reader as the default), runs a copy
with only its paths changed against the fake reader (refusals, both options, decoding of planted
values, the exact set of addresses read, faults and short replies, the guided run with its
answers, the log filter), and runs the diff end to end on a guided run whose phases have planted
followers (TLMM 3 and `FLASH_DRV0` with the torch; TLMM 5, L12 and camera clock 0 with the rear
camera; TLMM 4 and camera clock 1 with the front camera; the switches, L16, the VFE and GSBI4
with both) and planted noise: the diff must list exactly those. The host's `ksh` and `awk` are
not the phone's. Test output goes to `out/work/hosttest/`. The finder has not been run on a
phone.
