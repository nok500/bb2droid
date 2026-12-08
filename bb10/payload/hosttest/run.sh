#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host tests of the payload. Run after build.sh and DEVICE=passport build.sh, from anywhere:
#
#   bb10/payload/hosttest/run.sh
#
# 1. make-payload.py --selftest   the header writer: checksum, deny table, every refusal
# 2. emu.py                    out/payload.bin and out/payload-tz.bin themselves under the
#                              Unicorn CPU emulator (MMU off, model of the KPSS timer and watchdog, a
#                              stand-in for TrustZone behind smc; see its header for limits)
# 3. emu-msm8974.py            out/passport/payload.bin and payload-tz.bin, the MSM8974 build, on
#                              the same machine with the Passport's watchdog page and MPM counter,
#                              and make-payload.py with the Passport's profile
# emu.py needs a Python with the Unicorn engine (tested with 2.1.4), for example:
#   python3 -m venv <folder> && <folder>/bin/pip install unicorn
#   BB2DROID_EMU_PYTHON=<folder>/bin/python bb10/payload/hosttest/run.sh
# BB2DROID_EMU_PYTHON defaults to python3. Output goes to stdout only; nothing is written to the
# source tree. A pass says the logic of the code is what the loader contract says; it says nothing
# about the phone.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
python=${BB2DROID_EMU_PYTHON:-python3}
for name in payload.bin payload-tz.bin passport/payload.bin passport/payload-tz.bin; do
    [[ -f $src/out/$name ]] || { echo "missing $src/out/$name: run build.sh (and DEVICE=passport build.sh) first" >&2; exit 1; }
done
echo "### payload host tests: template sha256 $(shasum -a 256 "$src/out/payload.bin" | awk '{print $1}') tz template sha256 $(shasum -a 256 "$src/out/payload-tz.bin" | awk '{print $1}')"
echo "### 1. make-payload.py --selftest"
python3 -I "$src/make-payload.py" --selftest
echo "### 2. emu.py (Unicorn $("$python" -I -c 'import unicorn; print(unicorn.__version__)' 2> /dev/null || echo missing))"
if ! "$python" -I -c 'import unicorn' 2> /dev/null; then
    echo "unicorn is not installed in $python (see the header of this script)" >&2
    exit 1
fi
"$python" -I "$here/emu.py" "$src/out/payload.bin" "$src/out/payload-tz.bin"
echo "### 3. emu-msm8974.py: template sha256 $(shasum -a 256 "$src/out/passport/payload.bin" | awk '{print $1}') tz template sha256 $(shasum -a 256 "$src/out/passport/payload-tz.bin" | awk '{print $1}')"
DEVICE=passport "$python" -I "$here/emu-msm8974.py" "$src/out/passport/payload.bin" "$src/out/passport/payload-tz.bin"
echo "### all host tests passed"
