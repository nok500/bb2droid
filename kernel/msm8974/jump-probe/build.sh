#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds jump-probe (see jump-probe.S) and a boot bundle that enters it as the Passport's kernel,
# made the way make-boot-bundle.sh makes one: an ATAG list from make-atags.py (DEVICE=passport),
# a blob from make-payload.py's kernel preset, both segments joined by pack-bundle.py.
#
#   kernel/msm8974/jump-probe/build.sh <pmem-base> <run id>
#
# Needs the NDK r23c clang in local/ (as bb10/payload/build.sh) and bb10/payload/out/passport/payload.bin.
# Output in out/: jump-probe.bin, atags.bin, boot.blob, boot.bundle and the tools' reports.
set -euo pipefail
[[ $# == 2 ]] || { echo "usage: $0 <pmem-base> <run id>" >&2; exit 2; }
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../.." && pwd)
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
ndk=${BB2DROID_NDK_BIN:-$root/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
out=$src/out
mkdir -p "$out"
export DEVICE=passport
"$ndk/clang" --target=armv7a-none-eabi -march=armv7-a -marm -nostdlib -c "$src/jump-probe.S" -o "$out/jump-probe.o"
"$ndk/ld.lld" -static -nostdlib --build-id=none -Ttext=0x80008000 -e _start -o "$out/jump-probe.elf" "$out/jump-probe.o"
"$ndk/llvm-objcopy" -O binary "$out/jump-probe.elf" "$out/jump-probe.bin"
"$ndk/llvm-objdump" -d "$out/jump-probe.elf" > "$out/jump-probe.lst"
python3 -I "$root/kernel/msm8960/make-atags.py" build --cmdline "jump-probe" --kernel-end 0x80100000 \
    --zimage 0x80008000 --zimage-file "$out/jump-probe.bin" -o "$out/atags.bin" --dump "$out/atags.txt" -q
python3 -I "$root/bb10/payload/make-payload.py" build --preset kernel --pmem-base "$1" --run-id "$2" \
    --seg "0x80008000:$out/jump-probe.bin" --seg "0x81E00000:$out/atags.bin" -o "$out/boot.blob" > "$out/boot.blob.txt"
python3 -I "$root/bb10/loader/pack-bundle.py" build -o "$out/boot.bundle" "$out/boot.blob" "$out/jump-probe.bin" \
    "$out/atags.bin" | tee "$out/pack-bundle.txt"
echo "JUMP-PROBE OK $(cksum < "$out/boot.bundle" | awk '{print $1 ":" $2}') sha256=$(sha256sum "$out/boot.bundle" | cut -c1-64) $out/boot.bundle"
