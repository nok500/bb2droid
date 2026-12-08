<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Boot configuration for the BlackBerry Passport

The input from which `kernel/msm8960/make-atags.py` (with `DEVICE=passport`) makes the boot
parameters the payload hands to the Passport's kernel. There is one, `default.json`, written for
the first kernel, `passport_handoff_defconfig` of [`kernel/msm8974`](../../../kernel/msm8974/README.md).
Nothing in it has run on a phone yet. It is JSON and so carries no licence header; the
repository's Apache-2.0 licence covers it.

That kernel boots from the device tree appended to its zImage (`zImage-dtb`). The decompressor
merges the ATAG list into that tree (`CONFIG_ARM_ATAG_DTB_COMPAT`): the memory bank and the
command line come from the list, everything else from the tree.

## Keys

| Key | Meaning |
|---|---|
| `load_addr` | Physical address of the ATAG list (`0x81E00000`): where the payload's `kernel` preset points r2. 30 MiB above the start of the bank, clear of the unpacked kernel (to about `0x81422000`) and of the copy of itself the decompressor makes after it (to about `0x819F3000`, with room for the device tree to grow) |
| `zimage` | Physical address of `zImage-dtb` (`0x80008000`), where the payload jumps. The decompressor unpacks the kernel to the same place, after moving itself out of the way |
| `cmdline` | Kernel command line, see below |

There is no `mem` key: `make-atags.py` gives the kernel the sysram of
`devices/passport/hardware/memory-map.csv` at and above `0x80000000`, which is the whole high
bank, `0x80000000..0xDFFFFFFF`, and refuses a bank outside `LINUX_BANKS` of
`bb10/payload-policy.py`. The low bank keeps BB10's preserved memory, the firmware of the other
processors and the parked cores' stub; a kernel loaded at `0x80008000` cannot use RAM below
that address anyway.

`make-boot-bundle.sh` (`DEVICE=passport`) checks that `zimage` and `load_addr` are the two
addresses above, which are those of the payload's `kernel` preset.

## Command line

| Switch | What it does |
|---|---|
| `ignore_loglevel` | Standard kernel switch: every message reaches the consoles. The kernel has none yet that can be read; kept so that the first one shows everything |
| `passport_handoff_wdog.period=5` | The AP watchdog is petted every 5 s (1..20; it barks 25 s after a pet) |
| `passport_handoff_wdog.kernel_s=120` | Without a word from `/init`, the pets stop 120 s after the driver started |
| `passport_handoff_wdog.init_s=60` | Once `/init` writes to `/proc/passport_handoff`, the pets stop 60 s after that |

The three are the driver's defaults, written out because the reading of a run depends on them:
a reset about 25 s after the handoff's entry means the kernel never reached the driver, about
145 s that it did and user space did not start, and about 85 s that `/init` ran. A reset between 85 s and 145 s may come from the TrustZone watchdog,
which nobody pets after the handoff; see "Reading a run" in `kernel/msm8974/README.md`.

Every switch of the Classic's kernels and Android image (`q20_*`, `board_q20_*`, `kgsl.*`,
`androidboot.q20.*`) is refused, `q20_ramcon=` and `q20_park=` among them: this kernel keeps
nothing in preserved memory, and the loader refuses an ATAG list with `q20_ramcon=`. The
command line contains nothing that identifies a phone.
