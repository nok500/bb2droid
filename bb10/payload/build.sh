#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds the two payload templates (position-independent ARM flat binaries) and runs the static
# checks of static-checks.py on each. No Docker: NDK r23c clang, ld.lld and llvm-objcopy only.
#
#   bb10/payload/build.sh        (no arguments)
#
# Inputs (git-ignored, under local/ at the repository root), each overridable:
#   BB2DROID_NDK_BIN   Android NDK r23c clang bin folder   default local/android-ndk-r23c/toolchains/llvm/prebuilt/<host>/bin
#   BB2DROID_PAYLOAD_WORK     folder for intermediates, the disassembly and the check results   default out/work
# Output: out/payload.bin (+ .sha256), the version 1 template (presets hold, hold-quick, hold-long and
# kernel), and out/payload-tz.bin (+ .sha256), the same sources built with -DPAYLOAD_TZ: version 2,
# which adds the TrustZone watchdog pet (presets hold-tzpet and hold-tzpet-long). The PAYLOAD_TZ code is compiled out of
# the first one, so a change to the TrustZone code never changes the version 1 bytes.
# The work folder holds the first build, its tz/ sub-folder the second; payload.checks.txt there is
# the summary of the checks.
#
# The template is not runnable by itself: make-payload.py fills the header and writes the blob.
set -euo pipefail
[[ $# == 0 ]] || { echo "Usage: $0   (no arguments; see the header for overrides)" >&2; exit 2; }
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../.." && pwd)
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
ndk=${BB2DROID_NDK_BIN:-$root/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
# The SoC comes from the device profile (DEVICE, default classic): DEV_SOC_MSM8960 builds the
# Classic's template into out/, DEV_SOC_MSM8974 the Passport's into out/<device>/ with
# -DPAYLOAD_SOC_MSM8974. The template reads no other profile value.
device=${DEVICE:-classic}
profile=$root/devices/$device/bb10/device-profile.h
[[ -f $profile ]] || { echo "missing: $profile" >&2; exit 1; }
if grep -Eq '^#define DEV_SOC_MSM8960 1$' "$profile"; then
    soc=msm8960 soc_flags=()
elif grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile"; then
    soc=msm8974 soc_flags=(-DPAYLOAD_SOC_MSM8974)
else
    echo "$profile names no SoC the payload is written for (DEV_SOC_MSM8960, DEV_SOC_MSM8974)" >&2; exit 1
fi
out=$src/out
[[ $device == classic ]] || out=$src/out/$device
work=${BB2DROID_PAYLOAD_WORK:-$out/work}
for tool in clang ld.lld llvm-objcopy llvm-objdump; do
    [[ -x $ndk/$tool ]] || { echo "missing: $ndk/$tool" >&2; exit 1; }
done
mkdir -p "$work" "$out"
work=$(cd "$work" && pwd)
checks=$work/payload.checks.txt
: > "$checks"

# -mfpu=none + soft float: no VFP/NEON instruction (check 3 of static-checks.py looks at the image anyway).
# -fPIE + hidden visibility: every reference is pc-relative (checks 1 and 2).
# -fno-builtin: no call to memcpy/memset can be invented (the link has no library).
flags=(--target=armv7a-none-eabi -march=armv7-a -marm -mfloat-abi=soft -mfpu=none
    -ffreestanding -fno-builtin -nostdlib -nostdinc -fPIE -fvisibility=hidden -Os
    -fno-jump-tables -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables
    -fno-common -mno-unaligned-access -Wall -Wextra -Werror -I "$src/payload")
link() { # <work dir> <link base> <output stem>
    "$ndk/ld.lld" -static -nostdlib --build-id=none --no-undefined -z max-page-size=4096 \
        --defsym=PAYLOAD_LINK_BASE="$2" -T "$src/payload/payload.ld" \
        -o "$1/$3.elf" "$1/start.o" "$1/payload.o"
    "$ndk/llvm-objcopy" -O binary "$1/$3.elf" "$1/$3.bin"
}
variant() { # <work dir> <static-checks.py variant> [extra compiler flags]
    local dir=$1 kind=$2
    shift 2
    mkdir -p "$dir"
    "$ndk/clang" "${flags[@]}" ${soc_flags[@]+"${soc_flags[@]}"} "$@" -x c -std=gnu11 -c "$src/payload/payload.c" -o "$dir/payload.o"
    "$ndk/clang" "${flags[@]}" ${soc_flags[@]+"${soc_flags[@]}"} "$@" -x assembler-with-cpp -c "$src/payload/start.S" -o "$dir/start.o"
    link "$dir" 0 payload
    link "$dir" 0x93450000 payload-moved
    "$ndk/llvm-objdump" -d "$dir/payload.elf" > "$dir/payload.objdump.txt"
    "$ndk/llvm-readelf" -r "$dir/payload.o" "$dir/start.o" > "$dir/payload.relocs.txt"
    echo "### template $kind ($soc)" | tee -a "$checks"
    python3 -I "$src/static-checks.py" "$dir" "$src/payload/payload.h" "$kind" "$soc" | tee -a "$checks"
    [[ ${PIPESTATUS[0]} == 0 ]] || { echo "static checks failed for the $kind template (see $checks)" >&2; exit 1; }
}
variant "$work" v1
variant "$work/tz" tz -DPAYLOAD_TZ

cp "$work/payload.bin" "$out/payload.bin"
cp "$work/tz/payload.bin" "$out/payload-tz.bin"
(cd "$out" && shasum -a 256 payload.bin | tee payload.bin.sha256 && cksum payload.bin &&
    shasum -a 256 payload-tz.bin | tee payload-tz.bin.sha256 && cksum payload-tz.bin) | tee -a "$checks"
