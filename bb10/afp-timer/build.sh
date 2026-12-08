#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds afp-timer (QNX armle-v7 PIE executable) for an MSM8974 profile: NDK r23c clang against
# the BB10 headers, the Docker image's ARM ld links it with the project's own start-up code
# (bb10/common) against the BB10 sysroot's libc.so.3, which is referred to and not copied. Then
# checks the linked image (imports, privileged instructions, no mapping, the devctl call sites
# and codes).
#
#   bb10/afp-timer/build.sh        (no arguments)
#
# Inputs (git-ignored, under local/ at the repository root), each overridable:
#   DEVICE                         device profile: devices/<DEVICE>/bb10  default passport
#   BB2DROID_BB10_SYSROOT          BB10 NDK target sysroot            default local/bb10-sysroot
#   BB2DROID_NDK_BIN              Android NDK r23c clang bin folder  default local/android-ndk-r23c/toolchains/llvm/prebuilt/<host>/bin
#   BB2DROID_STOCK_LIBC          stock libc.so.3 for the import check (skipped with a notice if absent)
#                                                               default local/stock/libc.so.3
#   BB2DROID_BB10_IMAGE   Docker image with arm-linux-gnueabi binutils   default bb2droid-bb10-build
#   BB2DROID_AFPTIMER_WORK            folder for intermediates and listings      default out/work
# Output: out/afp-timer and out/afp-timer.sha256.
set -euo pipefail
[[ $# == 0 ]] || { echo "Usage: $0   (no arguments; see the header for overrides)" >&2; exit 2; }
name=afp-timer
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../.." && pwd)
qnx=${BB2DROID_BB10_SYSROOT:-$root/local/bb10-sysroot}
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
ndk=${BB2DROID_NDK_BIN:-$root/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
image=${BB2DROID_BB10_IMAGE:-bb2droid-bb10-build}
device_libc=${BB2DROID_STOCK_LIBC:-$root/local/stock/libc.so.3}
work=${BB2DROID_AFPTIMER_WORK:-$src/out/work}
profile=$root/devices/${DEVICE:-passport}/bb10
command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
for path in "$qnx/usr/include/sys/neutrino.h" "$qnx/armle-v7/lib/libc.so.3" "$ndk/clang" "$profile/device-profile.h"; do
    [[ -e $path ]] || { echo "missing: $path" >&2; exit 1; }
done
grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile/device-profile.h" ||
    { echo "$profile: not an MSM8974 profile; afp-timer is only for the PM8941" >&2; exit 1; }
qnx=$(cd "$qnx" && pwd); ndk=$(cd "$ndk" && pwd)
mkdir -p "$work" "$src/out"
work=$(cd "$work" && pwd)

"$ndk/clang" -x c --target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=softfp \
    -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99 \
    -std=gnu17 -O2 -Wall -Wextra -Wno-unused-function -fPIE -nostdlibinc -isystem "$qnx/usr/include" \
    -I "$profile" -c "$src/$name.c" -o "$work/$name.o"
"$root/bb10/common/build-start.sh" "$ndk" "$work"
docker run --rm --network none --entrypoint /bin/sh -v "$work:/build" \
    -v "$qnx/armle-v7/lib:/sdk:ro" "$image" -euc "
    cd /build
    arm-linux-gnueabi-ld.bfd -pie --no-undefined --hash-style=both --build-id=sha1 \
        -z relro -z now -z noexecstack -z max-page-size=4096 --dynamic-linker=/usr/lib/ldqnx.so.2 \
        -Map $name.map -o $name bb2droid-start.o bb2droid-start-libc.o $name.o /sdk/libc.so.3
    arm-linux-gnueabi-objdump -d $name > $name.objdump-bfd.txt"
cp "$work/$name" "$src/out/$name"
chmod 755 "$src/out/$name"
# Nothing from the BB10 SDK may be inside the output: the link map must name only objects built here
# and, from the SDK, the shared library the executable refers to.
python3 -I "$root/bb10/common/check-no-sdk-code.py" "$work/$name.map" /sdk "$qnx/armle-v7/lib"

"$ndk/llvm-readelf" -h -l -d "$src/out/$name" > "$work/$name.readelf.txt"
"$ndk/llvm-readelf" --dyn-syms "$src/out/$name" > "$work/$name.dynsyms.txt"
dis=$work/$name.objdump-bfd.txt
awk '$7 == "UND" && $8 != "" { print $8 }' "$work/$name.dynsyms.txt" | sort > "$work/$name.imports.txt"

# Check 1: imports. No mapping, no protection change, no privilege, no other way to send a
# message: a new import fails the build.
allowed="__get_errno_ptr __sigjmp_prolog _exit _init_libc
 _setjmp atexit clock_gettime close devctlv errno exit getpid getuid geteuid memset open
 sigaction sigemptyset siglongjmp snprintf strcmp strerror time vsnprintf write"
allowed=" $(echo $allowed) "
while read -r symbol; do
    [[ $allowed == *" $symbol "* ]] || { echo "import not on the allow list: $symbol" >&2; exit 1; }
done < "$work/$name.imports.txt"

# Check 2: no privileged or coprocessor instruction anywhere in the image.
if grep -Ew 'mcr|mcrr|mrc|mrs|msr|cpsid|cpsie|cps|svc|smc' "$dis"; then
    echo "privileged instruction found in the image" >&2; exit 1
fi

# Check 3: call sites. No mmap64 at all; devctlv twice, once in spmi_read and once in spmi_write.
calls() { grep -c "bl.*<$1@plt>" "$dis" || true; }
[[ $(calls mmap64) == 0 ]] || { echo "expected no mmap64 call site, found $(calls mmap64)" >&2; exit 1; }
[[ $(calls devctlv) == 2 ]] || { echo "expected 2 devctlv call sites, found $(calls devctlv)" >&2; exit 1; }
for f in spmi_read spmi_write; do
    awk "/<$f>:/{f=1} f&&/^\$/{f=0} f" "$dis" > "$work/$name.$f.txt"
    [[ $(grep -c 'bl.*<devctlv@plt>' "$work/$name.$f.txt") == 1 ]] || { echo "$f: not one devctlv call" >&2; exit 1; }
done
# The devctl code each call passes, from the movw/movt pair that loads r1: the stock SPMI read
# and write, nothing else (never the read-modify-write 0xC01C050A).
codes=$(awk '/movw\tr1, #/ { lo = $NF } /movt\tr1, #/ { hi = $NF } /bl.*<devctlv@plt>/ { print hi, lo; lo = hi = "#0" }' "$dis" |
    while read -r hi lo; do printf '0x%04x%04x\n' "$((${hi#\#}))" "$((${lo#\#}))"; done | sort -u | tr '\n' ' ')
[[ $codes == "0x801c0501 0xc01c0502 " ]] || { echo "devctlv codes in the image: ${codes:-none}, expected 0x801c0501 0xc01c0502" >&2; exit 1; }
# The write path checks before it sends: spmi_write calls write_allowed, or has it inlined (then
# both register addresses appear in it).
if ! grep -q 'bl.*<write_allowed>' "$work/$name.spmi_write.txt"; then
    grep -Eq '#5840\b|#0x16d0\b' "$work/$name.spmi_write.txt" && grep -Eq '#5701\b|#0x1645\b' "$work/$name.spmi_write.txt" ||
        { echo "spmi_write: the allow check (0x16D0, 0x1645) is not in it" >&2; exit 1; }
fi

# Check 4: every import exists in the stock device libc (a copy without section headers).
if [[ -f $device_libc ]]; then
    python3 -I "$root/bb10/common/qnxsyms.py" "$device_libc" |
        awk '$4 == "DEF" { print $6 }' | sort -u > "$work/device-libc.exports.txt"
    missing=$(comm -23 "$work/$name.imports.txt" "$work/device-libc.exports.txt")
    [[ -z $missing ]] || { echo "not exported by the device libc: $missing" >&2; exit 1; }
    echo "imports: $(wc -l < "$work/$name.imports.txt" | tr -d ' ') symbols, all in the device libc"
else
    echo "notice: $device_libc not found, import check against the stock libc skipped" >&2
fi
(cd "$src/out" && shasum -a 256 $name | tee $name.sha256 && cksum $name)
