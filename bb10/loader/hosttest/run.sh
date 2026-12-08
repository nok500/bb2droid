#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host logic tests for handoff-loader, the handoff loader. Run after build.sh (and after
# bb10/payload/build.sh, whose templates the blobs are made from), from anywhere:
#
#   bb10/loader/hosttest/run.sh
#
# 1. tabletest.c  — native C: argument block offsets, level-1 table construction, attributes.
# 2. emu.py       — the masked sections of out/handoff-loader run under the Unicorn CPU emulator
#                   (SYS mode, emulated MMU, two cores for the rally). See its header for limits.
# 3. handofftest.py — the handoff chain under Unicorn: T1 parks for good, T0 switches the table and
#                   enters the second trampoline, SCTLR.C and .M go off, a payload blob
#                   (built here with bb10/payload/make-payload.py) is entered and writes its first
#                   stage word to the word page. Also the rehearsal and the back-out paths, and
#                   a blob with two segments laid out as the loader does: the payload
#                   copies them and enters the first with r0-r2 of the header.
# 4. flow.sh      — handoff-loader.c built natively against shim/ and run through every subcommand and
#                   failure path (verdicts and exit codes). Does not run the assembly. Also runs
#                   pack-bundle.py selftest and the segment bundles of mkfake.py.
# 5. bundle-test.sh — make-boot-bundle.sh with made-up kernel builds and the real boot
#                   configurations: the defaults, an explicit choice, and the refusal of a command
#                   line whose switches the kernel has no code for.
# 6. check-msm8974.c, flow-msm8974.sh, emu-rally-n.py and emu-handoff-n.py — the same checks
#                   and commands with the Passport's profile (MSM8974): the watchdog page and the
#                   MPM clock, the profile's memory layout, TrustZone pets refused without SCM
#                   windows, the rally and the handoff rehearsal on four cores, each other core
#                   parked in its own slot of the park page (natively against the shim, and the real
#                   rally_n and handoff_n of the Passport's image under Unicorn), a real run refused
#                   with more than two cores. Needs
#                   bb10/payload/out/passport/payload.bin and out/passport/handoff-loader
#                   (DEVICE=passport build.sh).
# Steps 2 and 3 need a Python with the Unicorn package (tested with 2.1.4), for example
#   python3 -m venv <dir> && <dir>/bin/pip install unicorn
# and BB2DROID_EMU_PYTHON=<dir>/bin/python (default: python3 on PATH).
# Intermediates and a copy of the output (hosttest-output.txt) go to BB2DROID_LOADER_WORK (default
# bb10/loader/out/work), never into the source tree. Says nothing about QNX or the device.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
root=$(cd "$src/../.." && pwd)
payload=$root/bb10/payload
work=${BB2DROID_LOADER_WORK:-$src/out/work}
profile=$root/devices/${DEVICE:-classic}/bb10
python=${BB2DROID_EMU_PYTHON:-python3}
[[ -f $src/out/handoff-loader ]] || { echo "missing $src/out/handoff-loader: run build.sh first" >&2; exit 1; }
[[ -f $src/out/passport/handoff-loader ]] ||
    { echo "missing $src/out/passport/handoff-loader: run DEVICE=passport build.sh first" >&2; exit 1; }
for name in payload.bin payload-tz.bin passport/payload.bin; do
    [[ -f $payload/out/$name ]] || { echo "missing $payload/out/$name: run bb10/payload/build.sh first" >&2; exit 1; }
done
mkdir -p "$work"
work=$(cd "$work" && pwd)
log=$work/hosttest-output.txt
{
    echo "### handoff-loader host tests $(date '+%Y-%m-%d %H:%M:%S %Z') image sha256 $(shasum -a 256 "$src/out/handoff-loader" | awk '{print $1}')"
    echo "### 1. tabletest (native C)"
    cc -std=c11 -O1 -Wall -Wextra -I "$profile" -o "$work/tabletest" "$here/tabletest.c"
    "$work/tabletest"
    echo "### 2. emu.py (Unicorn)"
    if "$python" -I -c 'import unicorn' 2> /dev/null; then
        "$python" -I "$here/emu.py" "$src/out/handoff-loader" "$src/loader-crit.h" "$work/tabletest" "${1:-150}"
    else
        echo "unicorn is not installed in $python (see the header of this script)"
        exit 1
    fi
    echo "### 3. handofftest.py (Unicorn: handoff sections chained into a payload blob)"
    python3 -I "$payload/make-payload.py" build --preset hold --pmem-base 0xbfefb000 \
        --run-id 0x12030001 -o "$work/ow-hold.blob" > "$work/ow-hold.build.txt"
    python3 -I "$here/mkfake.py" "$payload/make-payload.py" "$src/pack-bundle.py" "$work"
    "$python" -I "$here/handofftest.py" "$src/out/handoff-loader" "$src/loader-crit.h" "$src/loader-handoff.h" "$work/tabletest" \
        "$payload/payload/payload.h" "$work/ow-hold.blob" "$work/ow-seg-ok.bundle" \
        "$profile/device-profile.h"
    echo "### 4. flow.sh (handoff-loader.c natively, fake QNX, C models of the sections)"
    DEVICE=${DEVICE:-classic} "$here/flow.sh"
    echo "### 5. bundle-test.sh (make-boot-bundle.sh with made-up kernels)"
    BB2DROID_LOADER_WORK=$work "$here/bundle-test.sh"
    echo "### 6. MSM8974 (the Passport): check-msm8974.c, flow-msm8974.sh, emu-rally-n.py, emu-handoff-n.py"
    DEVICE=passport python3 -I "$payload/make-payload.py" build --preset hold --pmem-base 0xd15000 --ring-pa 0x9000 \
        --run-id 0x12030001 -o "$work/p-hold.blob" > "$work/p-hold.build.txt"
    cc -std=c11 -O1 -Wall -Wextra -Werror -I "$root/devices/passport/bb10" -o "$work/check-msm8974" "$here/check-msm8974.c"
    "$work/check-msm8974" "$work/p-hold.blob"
    DEVICE=passport "$here/flow-msm8974.sh"
    "$python" -I "$here/emu-rally-n.py" "$src/out/passport/handoff-loader" "$src/loader-crit.h" "${1:-150}"
    "$python" -I "$here/emu-handoff-n.py" "$src/out/passport/handoff-loader" "$src/loader-crit.h" "$work/tabletest" 20
    echo "### all host tests passed"
} 2>&1 | tee "$log"
exit "${PIPESTATUS[0]}"
