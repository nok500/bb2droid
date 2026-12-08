<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Device profile template

A starting point for a phone other than the BlackBerry Classic. Copy this folder to
`devices/<name>/` and fill the files in. Builds pick a profile with `DEVICE=<name>` (default
`classic`).

The files here hold no values. A value must come from the phone it describes: nothing in
`devices/classic/` can be assumed to hold for another model or another firmware version, and
several of these values decide where a tool reads memory or where the handoff writes it.

| File | Read by | What it must hold |
|---|---|---|
| `bb10/device-profile.h` | C tools under `bb10/` (`-I devices/<name>/bb10`) | Physical addresses: TrustZone RAM, the timer and watchdog block, the preserved-memory region and its unused tail, the ranges a handoff blob must never write, the windows in which the stock SCM buffer can lie |
| `bb10/payload-policy.py` | `bb10/payload/make-payload.py` | The same memory policy for the Python tools, plus the RAM bounds, the stock log ring and the memory banks given to Linux. The self-test of `make-payload.py` compares it with `device-profile.h` |
| `bb10/tzwdt-firmware-profile.h` | `bb10/tz-watchdog-state` | Identity (size, SHA-256) of the two stock executables that tool reads and the offsets of the watchdog state inside them, for one firmware build |

Only the BB10-side profile has a template so far. The other parts of a device folder
(`android/`, `boot/`, `hardware/`) have no skeleton here; `devices/classic/` is the only example.

The header skeletons stop the build with `#error` until they are filled in, and the Python
skeleton raises an error when it is loaded.

A profile can be filled in step by step. `device-profile.h` defines `DEV_PROFILE_COMPLETE`: 1
once every value is in, 0 while some are missing. With 0, `bb10/common/toolio.h` and
`bb10/loader/loader-handoff.h` stop the build of every tool except `pmem-object`, which needs
only TrustZone RAM and the preserved-memory region, and which measures the rest of preserved
memory on the phone. A tool with device registers built into its code, such as `physmem-read`,
never builds against an incomplete profile.
