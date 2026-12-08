<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# jump-probe: does the payload enter the Passport's kernel?

The first handoff into `passport_handoff_defconfig` (2026-12-08) ended in a reset about 25 s
after entry: nothing petted the AP watchdog after the payload's last pet. Either the payload
never jumped, or the kernel stopped before its watchdog driver. This probe tells the two apart.

`jump-probe.S` is a stand-in for the kernel, entered exactly like it: the payload's `kernel`
preset copies it to `0x80008000` and an ATAG list to `0x81E00000`, and jumps to it. It pets the
AP watchdog every 5 s for 40 s (the last pet at 35 s) and then waits. It writes only the pet register (`0xF9017004`)
and reads only the MPM sleep counter (`0xFC4A3000`). It carries the zImage magic at `+0x24`,
which the loader asks of the segment it enters, and no breadcrumb block.

| Reset after entry | Meaning |
|---|---|
| about 60 s (35 s of pets + the 25 s bark) | the payload copied the probe, jumped to it, and it ran: the fault is in the kernel |
| about 25 s | the payload never got to `0x80008000`, or the probe could not run there |

## Build and test

```sh
kernel/msm8974/jump-probe/build.sh <pmem-base> <run id>    # out/boot.bundle
<python with unicorn> kernel/msm8974/jump-probe/emu-test.py kernel/msm8974/jump-probe/out/jump-probe.bin
```

`build.sh` needs the NDK r23c in `local/` and `bb10/payload/out/passport/payload.bin`. The
emulator test runs the probe with a model of the counter: the only write is the pet, eight pets
5 s apart, the last before 40 s, then the wait. Unicorn cannot run `wfe`, so the test allows a
stop right after it. The emulator is not the phone.

On the phone the bundle runs as the kernel's did (`devices/passport/README.md` and the "Lineage"
notes): `pmic-wdpause off`, then `handoff-loader --pmic-wdogs-paused handoff --blob boot.bundle`.

## On the phone

2026-12-08 23:22:49, run id `0x12080030`: the reset (the AP watchdog's bark, then BB10's hard
reset) came at 23:23:51, **62 s** after entry. The payload enters a kernel at `0x80008000`, and
code there runs; the first kernel's reset at 26 s is the kernel's own.
