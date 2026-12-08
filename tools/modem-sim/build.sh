#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds qmi-query, a static executable for 32-bit ARM Linux (ARMv7-A, Thumb-2, soft float, no C
# library), from qmi-query.c alone. No Docker: NDK r23c clang and ld.lld only.
#
#   tools/modem-sim/build.sh        (no arguments)
#
# Input (git-ignored, under local/ at the repository root), overridable:
#   BB2DROID_NDK_BIN   Android NDK r23c clang bin folder   default local/android-ndk-r23c/toolchains/llvm/prebuilt/<host>/bin
# Output: out/qmi-query, out/qmi-query.sha256 and out/qmi-query.uue (the program as uuencode
# base64 text, for the busybox root shell of the test kernel, which has uudecode but no base64).
#
# The program is built twice: in out/work/build-a from the source where it is, and in
# out/work/build-b from a copy under another name of folder. The build fails unless both are the
# same bytes, and also if the result is not a static 32-bit ARM executable, has a program
# interpreter or a dynamic section, contains a floating-point or divide instruction, or contains
# a path of the build machine.
set -euo pipefail
[[ $# == 0 ]] || { echo "Usage: $0   (no arguments; see the header for overrides)" >&2; exit 2; }
name=qmi-query
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../.." && pwd)
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
ndk=${BB2DROID_NDK_BIN:-$root/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
work=$src/out/work
for tool in clang ld.lld llvm-readelf llvm-objdump; do
    [[ -x $ndk/$tool ]] || { echo "missing: $ndk/$tool" >&2; exit 1; }
done

cflags=(--target=armv7a-none-linux-gnueabi -march=armv7-a -mthumb -mfloat-abi=soft -mfpu=none
    -std=c11 -Oz -ffreestanding -fno-builtin -nostdlib -nostdinc -fno-pic -fno-pie
    -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-common
    -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-ident -g0
    -Wall -Wextra -Werror)
ldflags=(-static -nostdlib --build-id=none --no-undefined --gc-sections -e _start
    -z max-page-size=4096 -z noexecstack --strip-all)

build() { # <folder> <source, relative to the folder>
    mkdir -p "$1"
    (cd "$1" && "$ndk/clang" "${cflags[@]}" -c "$2" -o $name.o && "$ndk/ld.lld" "${ldflags[@]}" -o $name $name.o)
}
rm -rf "$work/build-a" "$work/build-b"
mkdir -p "$work/build-b/source-copy"
cp "$src/$name.c" "$work/build-b/source-copy/$name.c"
build "$work/build-a" "$src/$name.c"
build "$work/build-b" "source-copy/$name.c"
bin=$work/build-a/$name
cmp "$bin" "$work/build-b/$name" || { echo "the two builds differ" >&2; exit 1; }

fail() { echo "check failed: $*" >&2; exit 1; }
"$ndk/llvm-readelf" -h -l -S "$bin" > "$work/$name.readelf.txt"
grep -Eq 'Class:[[:space:]]+ELF32' "$work/$name.readelf.txt" || fail "not ELF32"
grep -Eq 'Machine:[[:space:]]+ARM' "$work/$name.readelf.txt" || fail "not ARM"
grep -Eq 'Type:[[:space:]]+EXEC' "$work/$name.readelf.txt" || fail "not a fixed-address executable"
if grep -Eq '^[[:space:]]+(INTERP|DYNAMIC)[[:space:]]' "$work/$name.readelf.txt"; then fail "has a program interpreter or a dynamic segment"; fi
if grep -Eq '\.(interp|dynamic|dynsym|dynstr|rel\.dyn|got)[[:space:]]' "$work/$name.readelf.txt"; then fail "has dynamic linking sections"; fi
"$ndk/llvm-objdump" -d "$work/build-a/$name.o" > "$work/$name.objdump.txt"
if grep -Eq $'\t(v[a-z]|sdiv|udiv)' "$work/$name.objdump.txt"; then fail "floating-point, NEON or divide instruction (see $work/$name.objdump.txt)"; fi
if LC_ALL=C grep -aqF "$root" "$bin" || LC_ALL=C grep -aqE '/(Users|home|private|tmp)/' "$bin"; then fail "a path of the build machine is inside the binary"; fi

mkdir -p "$src/out"
cp "$bin" "$src/out/$name"
chmod 755 "$src/out/$name"
# uuencode -m writes "begin-base64 <mode> <name>", the base64 lines and "====".
(cd "$src/out" && uuencode -m $name $name > $name.uue)
echo "$name: $(wc -c < "$src/out/$name" | tr -d ' ') bytes, two builds identical"
(cd "$src/out" && shasum -a 256 $name | tee $name.sha256)
