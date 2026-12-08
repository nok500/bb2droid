#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds physmem-read (QNX armle-v7 PIE executable): NDK r23c clang against the BB10 headers, the
# Docker image's ARM ld links it with the project's own start-up code (bb10/common) against the BB10
# sysroot's libc.so.3, which is referred to and not copied. Then checks the linked image
# (imports, privileged instructions, mapping and devctl call sites).
#
#   bb10/physmem-read/build.sh        (no arguments)
#
# Inputs (git-ignored, under local/ at the repository root), each overridable:
#   DEVICE                         device profile: devices/<DEVICE>/bb10  default classic
#   BB2DROID_BB10_SYSROOT          BB10 NDK target sysroot            default local/bb10-sysroot
#   BB2DROID_NDK_BIN              Android NDK r23c clang bin folder  default local/android-ndk-r23c/toolchains/llvm/prebuilt/<host>/bin
#   BB2DROID_STOCK_LIBC          stock libc.so.3 for the import check (skipped with a notice if absent)
#                                                               default local/stock/libc.so.3
#   BB2DROID_BB10_IMAGE   Docker image with arm-linux-gnueabi binutils   default bb2droid-bb10-build
#   BB2DROID_PHYSMEM_WORK             folder for intermediates and listings      default out/work
# Output: out/physmem-read and out/physmem-read.sha256.
set -euo pipefail
[[ $# == 0 ]] || { echo "Usage: $0   (no arguments; see the header for overrides)" >&2; exit 2; }
name=physmem-read
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../.." && pwd)
qnx=${BB2DROID_BB10_SYSROOT:-$root/local/bb10-sysroot}
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
ndk=${BB2DROID_NDK_BIN:-$root/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
image=${BB2DROID_BB10_IMAGE:-bb2droid-bb10-build}
device_libc=${BB2DROID_STOCK_LIBC:-$root/local/stock/libc.so.3}
work=${BB2DROID_PHYSMEM_WORK:-$src/out/work}
profile=$root/devices/${DEVICE:-classic}/bb10
command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
for path in "$qnx/usr/include/sys/neutrino.h" "$qnx/armle-v7/lib/libc.so.3" "$ndk/clang" "$profile/device-profile.h"; do
    [[ -e $path ]] || { echo "missing: $path" >&2; exit 1; }
done
qnx=$(cd "$qnx" && pwd); ndk=$(cd "$ndk" && pwd)
mkdir -p "$work" "$src/out"
work=$(cd "$work" && pwd)

"$ndk/clang" -x c --target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=softfp \
    -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99 \
    -std=gnu17 -O2 -Wall -Wextra -fPIE -nostdlibinc -isystem "$qnx/usr/include" \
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

# Check 1: imports. Anything that could write memory it does not own, change protections, raise
# privilege or send another devctl is not on the list, so a new import fails the build.
allowed="__get_errno_ptr __sigjmp_prolog _exit _init_libc
 _setjmp atexit clock_gettime close devctlv errno exit getpid getuid geteuid mem_offset64 memset mmap64
 msync munmap open sigaction sigemptyset siglongjmp snprintf strcmp strerror strtoull time
 vsnprintf write"
allowed=" $(echo $allowed) "
while read -r symbol; do
    [[ $allowed == *" $symbol "* ]] || { echo "import not on the allow list: $symbol" >&2; exit 1; }
done < "$work/$name.imports.txt"

# Check 2: no privileged or coprocessor instruction anywhere in the image.
if grep -Ew 'mcr|mcrr|mrc|mrs|msr|cpsid|cpsie|cps|svc|smc' "$dis"; then
    echo "privileged instruction found in the image" >&2; exit 1
fi

# Check 3: call sites. mmap64 twice (the anonymous buffer in alloc_anonymous, the read-only mapping
# in tio_map_ro), devctlv once (PMIC read byte) for an MSM8960 profile, which builds the PM8922
# commands, and for an MSM8974 profile, which builds the PM8941 ones (SPMI read), and never for
# another SoC, which has only alloc and peek.
calls() { grep -c "bl.*<$1@plt>" "$dis" || true; }
devctl_sites=0
grep -Eq '^#define DEV_SOC_MSM8960 1$' "$profile/device-profile.h" && devctl_sites=1
grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile/device-profile.h" && devctl_sites=1
[[ $(calls mmap64) == 2 ]] || { echo "expected 2 mmap64 call sites, found $(calls mmap64)" >&2; exit 1; }
[[ $(calls devctlv) == "$devctl_sites" ]] || { echo "expected $devctl_sites devctlv call site(s), found $(calls devctlv)" >&2; exit 1; }
# The devctl code each devctlv call passes: the movw/movt pair that loads r1 before the call.
# It is the PMIC read of the profile's SoC at every call site, and nothing else (for an MSM8974
# profile that is the SPMI read 0xC01C0502, never the stock write 0x801C0501 or read-modify-write
# 0xC01C050A).
want_code=
grep -Eq '^#define DEV_SOC_MSM8960 1$' "$profile/device-profile.h" && want_code=0xc0040564
grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile/device-profile.h" && want_code=0xc01c0502
codes=$(awk '/movw\tr1, #/ { lo = $NF } /movt\tr1, #/ { hi = $NF } /bl.*<devctlv@plt>/ { print hi, lo; lo = hi = "#0" }' "$dis" |
    while read -r hi lo; do printf '0x%04x%04x\n' "$((${hi#\#}))" "$((${lo#\#}))"; done | sort -u)
[[ $codes == "$want_code" ]] || { echo "devctlv codes in the image: ${codes:-none}, expected ${want_code:-none}" >&2; exit 1; }
# The call inside tio_map_ro passes prot 0x900 (PROT_READ|PROT_NOCACHE) and nothing writable.
awk '/<tio_map_ro>:/{f=1} f&&/^$/{f=0} f' "$dis" > "$work/$name.tio_map_ro.txt"
grep -q 'bl.*<mmap64@plt>' "$work/$name.tio_map_ro.txt" || { echo "tio_map_ro does not call mmap64" >&2; exit 1; }
grep -Eq '#2304\b' "$work/$name.tio_map_ro.txt" || { echo "tio_map_ro: prot 0x900 not found" >&2; exit 1; }
if grep -Eq '#(512|768|2816)\b' "$work/$name.tio_map_ro.txt"; then
    echo "tio_map_ro: a writable prot constant appears" >&2; exit 1
fi

# The other call forces MAP_PHYS|MAP_ANON (0x90000): the kernel chooses the memory.
awk '/<alloc_anonymous>:/{f=1} f&&/^$/{f=0} f' "$dis" > "$work/$name.alloc_anonymous.txt"
grep -q 'bl.*<mmap64@plt>' "$work/$name.alloc_anonymous.txt" || { echo "alloc_anonymous does not call mmap64" >&2; exit 1; }
grep -Eq 'orr.*#589824\b' "$work/$name.alloc_anonymous.txt" || { echo "alloc_anonymous: MAP_PHYS|MAP_ANON not forced" >&2; exit 1; }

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
