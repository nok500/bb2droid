<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# physmem-read: read physical memory and PMIC registers from BB10

`physmem-read` is a BB10 (QNX armle-v7) command-line tool that, run as root, reads physical memory,
memory-mapped registers and PM8922 PMIC registers. It cannot write any of them.

It uses [`bb10/common/toolio.h`](../common/toolio.h), the small header shared by the BB10-side command-line tools:
unbuffered line output with an optional synchronous log, a signal guard around risky reads, argument
parsing, and `tio_map_ro()`, the only way those tools map a caller-chosen physical address.

## How it fits the handoff

Before BB10 gives up the CPU, the state of the hardware that will outlive QNX has to be known: is
the AP watchdog running and with what timeouts, is the PMIC watchdog armed, which GPIOs are driven.
The boot chooser carries this tool so that state can be read on the phone, and it is the tool to
reach for when checking a register while bringing up something new. It takes no part in the handoff
itself.

## Commands

The predefined sets, `tlmm`, `ssbi` and `pmicwd` read MSM8960 and PM8922 addresses, so they are
built only for a device profile that says `DEV_SOC_MSM8960` (the Classic's). For another SoC the
tool has `alloc` and `peek` only, and it needs only TrustZone RAM from the profile, so it can be
built while the rest of a new phone's profile is still being measured.

```
physmem-read [-l logfile] [--risky] <command>
```

Every line is written unbuffered, and each read prints the address first and the value after it, so
if the phone hangs on a read, the last line (ending in `=`) names the address. The last line is
otherwise always `PHYSMEM RESULT rc=<exit code> <verdict>`. With `-l` every line also goes to the log
file, opened `O_APPEND|O_SYNC`.

| Command | What it reads |
|---|---|
| `alloc [MiB=4]` | Allocates 1 to 64 MiB of contiguous anonymous memory, checks the physical address of every page, writes a pattern through the cached mapping and compares it through an uncached read-only mapping before and after a cache flush |
| `peek <pa hex> <count> [4\|1]` | Any physical address, up to 4096 items of 4 or 1 bytes, one per line |
| `wdt` | AP watchdog at 0x0208A000: enable, status, bark time, bite time. The pet register (0x38) is never read |
| `smem` | First 0xD0 bytes of shared memory at 0x80000000 |
| `imem` | 32 bytes at 0x2A03F000 (download-mode cookies, reset cause) |
| `rpm` | 16 bytes at 0x00108000 |
| `gic` | Interrupt controller: distributor control, type and enable registers, CPU interface control and priority mask. The acknowledge register is never read (reading it acknowledges an interrupt) |
| `tlmm [first last]` | GPIO configuration and level for GPIO 0 to 151, with a decoded line per GPIO |
| `ssbi <reg hex> [count]` | PM8922 registers 0x000 to 0x3FF through `/dev/pmic`, up to 64 |
| `pmicwd` | The PMIC watchdog and related registers (0x2B1, 0x002, 0x0E8, 0x019, 0x01A, 0x01C, 0x218), decoded |

The commands above from `wdt` on hold MSM8960 and PM8922 addresses and are built only for an
MSM8960 profile. An MSM8974 profile (`DEVICE=passport`) gets two of its own, for the PM8941 on
SPMI; they send the stock SPMI client's read (`0xC01C0502`) to `/dev/spmi`, and the build checks
that it is the only devctl code in the image:

| Command | What it reads |
|---|---|
| `spmi <slave> <reg hex> [count]` | PMIC registers of slave 0 to 15, address 0x0000 to 0xFFFF, up to 64 |
| `pmicwd` | The two PM8941 watchdogs, decoded: the PMIC watchdog of the power-on block (type and subtype 0x804, 0x805; bark, bite, reset type, enable 0x854 to 0x857) and the thermal one the stock program calls AFP (enable 0x86B; 0x1604, 0x1605; bark and bite codes 0x1645, 0x1646). The pet registers 0x858 and 0x1644 are never read |

`DEVICE=passport bb10/physmem-read/hosttest/build-and-run.sh` runs the MSM8974 build's host test.

| Exit code | Meaning |
|---|---|
| 0 | success |
| 1 | usage error |
| 2 | a call failed (mapping, `mem_offset64`, opening `/dev/pmic`, devctl); errno is in the output |
| 3 | negative result (`alloc`: not contiguous, or mismatch after the flush) |
| 4 | a read raised a signal that was caught |
| 5 | a signal outside a guarded access |
| 6 | refused by a guard |

Guards:

- TrustZone RAM (0x8F700000–0x8F7FFFFF) is refused unless `--risky` is given: a non-secure read there
  may abort.
- PMIC addresses 0x330, 0x339 and any address ending in 0xFC are refused: the stock PMIC server
  writes a page-select register before reading them, so that "read" would not be read-only.

## Why it is read-only

- The only mapping of a caller-chosen physical address is `tio_map_ro()`, with the protection fixed
  to `PROT_READ|PROT_NOCACHE`.
- The only writable mapping is the anonymous buffer `alloc` asks the kernel for (`MAP_PHYS|MAP_ANON`
  forced, offset 0). The kernel picks the memory, so it cannot be aimed at an address.
- The only devctl is the PMIC "read byte" command (0xC0040564). No `ThreadCtl`, no I/O privilege.

`build.sh` re-checks this on the linked image at every build: an allow list of imported symbols, no
privileged or coprocessor instruction anywhere, exactly two `mmap64` call sites (one with the
read-only protection constant and no writable one, one that forces `MAP_PHYS|MAP_ANON`), and exactly
one `devctlv` call site.

The executable is linked with the project's own start-up code ([`bb10/common`](../common/README.md)), and the build
fails if its link map shows anything taken from the BB10 SDK other than the reference to `libc.so.3`.

## Build

```
bb10/physmem-read/build.sh
```

Inputs, all git-ignored under `local/` at the repository root (each can be overridden, see the header
of `build.sh`):

- `local/android-ndk-r23c`: Android NDK r23c (its clang is the compiler)
- `local/bb10-sysroot`: BB10 NDK target sysroot (`usr/include`, `armle-v7/lib`)
- `local/stock/libc.so.3`: optional; if present, the build checks that every imported symbol exists
  in the phone's libc (uses `../common/qnxsyms.py`)
- Docker image `bb2droid-bb10-build` (GNU ld and objdump for ARM) (built once with `docker build -t bb2droid-bb10-build bb10/common`)

Output: `out/physmem-read` and `out/physmem-read.sha256`. Intermediates and listings go to `out/work/`. The build
is reproducible: the same inputs give the same file.

## Test

```
bb10/physmem-read/hosttest/build-and-run.sh
```

Builds the same source natively for Linux against `hosttest/shim/shim.h` inside a container (image
`bb2droid-bb10-build`, any Linux image with gcc will do) and runs `hosttest/cases.sh`: 69 checks, last line
`HOSTTEST pass=69 fail=0`. In the shim, physical memory is a sparse file into which the test pokes
register values, and the PMIC is a stub. The test covers argument handling, guards, decoding and
failure paths. It is not evidence of how the phone behaves.
