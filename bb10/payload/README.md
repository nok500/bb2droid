<!--
SPDX-License-Identifier: Apache-2.0
Copyright The bb2droid Authors
-->

# Payload

The payload is a small bare-metal program. The loader (`bb10/loader`) stops QNX, switches the MMU off on CPU0 and jumps to it; nothing of BB10 runs after that and nothing returns. The payload keeps the AP watchdog fed, leaves a trace in preserved memory, copies the kernel image and boot parameters to their final addresses, verifies the copies and jumps to the Linux kernel. Optionally it also pets the TrustZone watchdog with tokens the loader hands over.

It is built as a *template*: a position-independent flat binary with an empty header. `make-payload.py` fills the header (what to do, and every address the payload may write) and produces the *blob* the loader copies into RAM.

| Path | Contents |
|---|---|
| `payload/payload.h` | Header layout, flags, stage codes, trace layout. The one definition read by C, assembly and Python |
| `payload/start.S` | Entry, fixed header words, exception vectors, every privileged instruction |
| `payload/payload.c` | Address checks, trace, watchdog, timed waits, relocation, jump |
| `payload/payload.ld` | Linker script |
| `build.sh` | Builds both templates and runs the static checks |
| `static-checks.py` | The static checks on the linked image |
| `make-payload.py` | Header writer and trace decoder: `build`, `show`, `rt`, `decode`, `tztab`, `--selftest` |
| `hosttest/` | Host tests: the built machine code under the Unicorn CPU emulator |

## Build

```sh
bb10/payload/build.sh
```

Needs the Android NDK r23c (clang, ld.lld, llvm-objcopy) in `local/android-ndk-r23c`, or its `bin` folder in `BB2DROID_NDK_BIN`. No Docker.

Output:

- `out/payload.bin`: header version 1.
- `out/payload-tz.bin`: header version 2, the same sources built with `-DPAYLOAD_TZ`. Adds the TrustZone watchdog pet.

The SoC comes from the device profile (`DEVICE`, default `classic`). `DEV_SOC_MSM8960` builds the
Classic's templates into `out/`, as above. `DEV_SOC_MSM8974` (the Passport) builds them with
`-DPAYLOAD_SOC_MSM8974` into `out/<device>/`: there the payload pets the AP watchdog page at
`0xF9017000` (`RST` at +0x04) and counts time on the MPM sleep counter at `0xFC4A3000`, a 32768 Hz
free-running counter in a page it only reads, and it has no watchdog reprogramming sequence. The
MSM8960 build is byte for byte what it was before the switch existed.

Intermediates go to `out/work/` (`BB2DROID_PAYLOAD_WORK`). The build fails unless every static check passes:

1. Object relocations are pc-relative.
2. The image linked at another base has the same bytes.
3. The privileged instructions are exactly the expected list, all of them in `start.S`. No `svc`, no VFP/NEON, no other coprocessor access; `smc` only in the version 2 template, once.
4. Every constant of `0x10000` or more in the code is on an allow list, so the only device addresses in the code are the SoC's: the KPSS timer block on the MSM8960, the AP watchdog page and the MPM counter page on the MSM8974. No value that falls in a forbidden page appears anywhere in the file (on the MSM8974 the shared IMEM and ramdump pages; its reset_info and preserved-memory TOC pages lie too close to 0 for that scan, and the header's deny ranges keep the payload off them).
5. Header words, sizes, alignment and table layout.

## Test

```sh
BB2DROID_EMU_PYTHON=<python with unicorn> bb10/payload/hosttest/run.sh
```

Runs `make-payload.py --selftest` (checksum, deny table, every refusal, the decoder) and `hosttest/emu.py`, which executes the two built templates under Unicorn with a model of the KPSS timer and watchdog and a stand-in for TrustZone behind `smc`. Every write the payload makes is checked against the list of places the test allows.

Then `hosttest/emu-msm8974.py` runs the MSM8974 templates (`out/passport/`, built with `DEVICE=passport bb10/payload/build.sh`) on the same machine with the Passport's devices: the AP watchdog page and the MPM sleep counter, laid out as they were read on a Passport and written into the test rather than taken from `payload.h`, so that a wrong offset there fails it. Any write to the watchdog page but `RST <- 1`, and any write to the counter page, is a failure. The test also checks `make-payload.py` with the Passport's profile: the header it writes, and its refusals (watchdog reprogramming, a timer period, TrustZone pets while the profile has no SCM windows, a long hold, a template built for the Classic). The self-test of `make-payload.py` is written for the Classic's profile and refuses to run under another.

The emulator is not the phone's CPU, and there is no real TrustZone, FIQ, cache, second core or watchdog in it. A pass says the logic of the code is what this document says. It says nothing about the phone.

## Making a blob

```sh
python3 bb10/payload/make-payload.py build --preset kernel \
    --pmem-base <address of the preserved-memory object> \
    --seg 0x92000000:zImage --seg 0x90000100:atags.bin -o payload.blob
python3 bb10/payload/make-payload.py show payload.blob
```

| Preset | What the blob does |
|---|---|
| `kernel` | No hold. Copy the segments, verify them, pet the AP watchdog, jump (`r0 = 0`, `r1 = 4960`, `r2 = 0x90000100`, entry `0x92000000`) |
| `hold` | Pet, three heartbeats one second apart, then stop petting and wait for the stock AP watchdog setting to reset the phone (bark 49.99 s, bite 54.99 s). A test of the watchdog and of the trace |
| `hold-quick` | As `hold`, but reprograms the watchdog for a reset 0.25 s after the heartbeats |
| `hold-long` | Pet every 10 s for 30 minutes, then as `hold` |
| `hold-tzpet` | Version 2. Pet every 10 s for 900 s, with one TrustZone pet 60 s after entry |
| `hold-tzpet-long` | Version 2. Pet every 10 s for 30 minutes, with a TrustZone pet every 240 s from 60 s on |

The table is the Classic's. With `DEVICE=passport` (an MSM8974 profile) the templates come from
`out/passport/`, and the presets change: `hold-quick` is gone and no preset has the fallback, since
the payload does not reprogram that SoC's watchdog; after the hold, the stock watchdog bites 26 s
after the last pet (bark 25 s). `kernel` jumps to `0x80008000` with `r1 = ~0` and the ATAG list
at `r2 = 0x81E00000`, which the decompressor merges into the device tree appended to the zImage. The TrustZone presets are refused until the profile has SCM buffer windows.

`build -h` lists the options. `--pmem-base` places the word page at `+0` and the text log at `+0x2000..+0x3ffff` of the preserved-memory object, and denies the two parts of that object that belong to the Linux kernel (`+0x1000`, `+0x40000..`).

`make-payload.py` decides every address the payload may write and refuses, without writing a file, anything that touches:

- any address below `0x80000000` (all device registers; the only register block the payload uses is the KPSS timer and watchdog at `0x0208A000`, and the header can only switch it off);
- `0x80000000..0x8FDFFFFF` (shared memory with the modem, boot data, the QNX image, modem, audio DSP, TrustZone and modem file-system RAM);
- the pages BB10 uses for its reset information and the table of contents of preserved memory, and the RAM-dump descriptor page;
- a relocation destination or entry outside the two Linux memory banks, or overlapping another destination or a trace channel;
- a trace channel outside the unused tail of the BB10 preserved-memory area;
- a watchdog setting whose bark comes before its bite, or a bite outside 0.25 s to 300 s.

The payload checks every write again at run time against the deny table in its header.

The one exception is the TrustZone pet: a version 2 blob writes 0x44 bytes at the start of one page inside the denied range, the stock software's SCM buffer, whose address the loader supplies. That page must lie in a window written into the header, and the window must be part of the QNX system RAM.

## Loader contract

### Where the blob goes

`H_MEM_SIZE` bytes of physically contiguous RAM at a 4 KiB aligned address at or above `0x8FE00000`, clear of the deny ranges, the trace channels and the relocation sources and destinations. The loader copies `H_FILE_SIZE` bytes; the rest (state and stack) need not be cleared.

### What the loader may write

In the header, only the runtime area `[0x180, 0x200)`, which is outside the checksum:

| Offset | Contents |
|---|---|
| `0x180` | `0x4C443242`: the loader filled this area |
| `0x184 + 4·i` | Physical source address of segment i |
| `0x1A4 + 4·i`, i = 0..7 | Eight words for the loader; copied to the trace unchanged |
| `0x1C4` | Run id: a value chosen anew for every run, copied to `word[1]` of the word page and the first line of the text log |

In the word page, the loader may write `word[0xC0..0xDF]` (its own stage codes, `0x513200ss`). The payload clears the rest of the page at entry with the caches off.

For a version 2 blob with `F_TZ_PET` the loader also writes the token table: `0x400` bytes at blob base + `H_FILE_SIZE` (inside the blob's memory, outside the checksum). Layout: `TZ_TAB_*` in `payload.h`; reference implementation: `parse_export()` and `make_tz_table()` in `make-payload.py`.

### What the loader checks again

The deny table is header data, so a blob edited by hand with a recomputed checksum is not stopped by the payload. `make-payload.py show` validates the policy again from the header alone (`check_policy()`), and the loader repeats the same checks on the phone before it jumps:

1. Magic words, version, header size, file size, memory size.
2. Checksum: `h = rol32(h, 1) + word` over `[0, 0x180)` with the checksum word taken as 0, and over `[0x200, file size)`.
3. The first four deny ranges are the fixed ones, the RAM window is `0x80000000..0xFFFFFFFF`, the register block is 0 or `0x0208A000`.
4. The trace channels lie in the preserved-memory object reserved for this boot.
5. The place chosen for the blob is clear of all of the above.
6. The checksum read back after the copy matches.

For `F_TZ_PET`: version 2, at most seven deny ranges, a valid window, a pet count of 1..24, and a state file from `tzwdt-state export` (`bb10/tz-watchdog-state`) whose counter is still current and whose next stock pet is far enough away.

### Entry contract

| Item | Required | Otherwise |
|---|---|---|
| Entry address | Blob base (physical), ARM state | |
| `SCTLR.M` | 0 | The payload touches nothing and spins |
| `SCTLR.C` | 0 | Recorded as `E_STATE`; the run goes on |
| CPSR | A privileged mode, IRQ and asynchronous aborts masked | The entry CPSR is recorded |
| CPU | CPU0, with the second core parked where it never returns to QNX | MPIDR is recorded |
| Registers, stack | Anything | |

Before the jump the loader has flushed the data caches to RAM. Everything it wrote for the payload was written from CPU0.

### What the payload writes

- Its own memory above the file image (state block and stack).
- The word page, the text log and, when asked, a bounded number of lines into the BB10 kernel's ring buffer.
- The relocation destinations.
- The KPSS watchdog: `RST ← 1`; the reprogramming sequence only when a flag asks for it. No other device register.
- CP15: `VBAR` and `SCTLR.V` with `F_VECTORS`; `ICIALLU` and `BPIALL` before the jump.
- With `F_TZ_PET` only: fifteen words of the SCM buffer page, then `smc #0`.

## Watchdogs

The stock AP watchdog setting stays in force: the payload only pets. If the payload stops for any reason (a refused relocation, a failed verification, an exception, a dead timer) it stops petting, keeps writing a tick every second to the trace while it has a clock, and lets the watchdog reset the phone. A hold period above 40 s is refused while pets are on.

The TrustZone watchdog is separate. Stock BB10 pets it every 480 s; without pets TrustZone takes the CPU and resets the phone some minutes after the pet that was due. The `kernel` blob sends no TrustZone pet: whatever runs after the jump has to continue them. The version 2 template can send the stock command itself, with the tokens of the loader's table, for a run that stays in the payload longer.

## Reading the trace

After a reset back into BB10, read the word page and the text log from the preserved-memory object (`bb10/preserved-memory`) and decode them:

```sh
python3 bb10/payload/make-payload.py decode words.txt log.txt
```

`decode` accepts saved `pmem-object read` output or raw bytes. It prints the run id, the last stage reached, every stage reached, the auxiliary values, the records and the text log.

- `word[0]` is `0x57443242` once the payload has accepted its header. If it is not, the payload never ran, refused its header, or the page did not survive the reset.
- `word[1]` is the run id. A value other than the one given to this run means the page is left over from an earlier one.
- `word[3]` is the last stage, written last. Stage codes are `ST_*` in `payload.h`; `0x80..0x9F` are the payload's, `0xC0..0xDF` the loader's, `0x01..0x7E` the Linux kernel's (in its own page).
- After the pets stop, the time of the last tick tells whether the reset came at the bark or at the bite.
- For a TrustZone pet: a last stage of `TZ_PRE` means the `smc` never returned; `TZ_RET` holds `r0`; `TZ_STATUS` holds the status word TrustZone left. Whether an accepted pet really moved TrustZone's deadline shows only in how long the run lived after the last stock pet.
