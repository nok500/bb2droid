#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds handoff-loader, the handoff loader (a QNX armle-v7 PIE executable): NDK r23c clang against the
# BB10 qnx6 headers; the docker image's ARM ld links the objects with the project's own start-up
# code (bb10/common) against the BB10 sysroot's libc.so.3, which is referred to and not copied.
# Then runs the static checks on the linked image.
#
#   bb10/loader/build.sh        (no arguments, from anywhere)
#
# Inputs (git-ignored, under local/ at the repository root; each has an override):
#   DEVICE                         device profile (devices/<DEVICE>/bb10/device-profile.h); default classic
#   BB2DROID_BB10_SYSROOT          BB10 NDK target sysroot (usr/include, armle-v7/lib); default local/bb10-sysroot
#   BB2DROID_NDK_BIN              bin folder of the Android NDK r23c LLVM toolchain; default under local/android-ndk-r23c
#   BB2DROID_STOCK_LIBC          stock libc.so.3 of the phone for the optional import check;
#                            default local/stock/libc.so.3, the check is skipped with a notice if absent
#   BB2DROID_BB10_IMAGE   docker image with the ARM binutils; default bb2droid-bb10-build
#   BB2DROID_LOADER_WORK              folder for intermediates; default bb10/loader/out/work
# Output: out/handoff-loader(.sha256); intermediates, listings and the check results in out/work/.
# For another device than the Classic: out/<device>/ and out/<device>/work/.
# (handoff-loader.checks.txt is the summary).
set -euo pipefail
[[ $# == 0 ]] || { echo "Usage: $0   (paths are built in; see the header for overrides)" >&2; exit 2; }
name=handoff-loader
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../.." && pwd)
qnx=${BB2DROID_BB10_SYSROOT:-$root/local/bb10-sysroot}
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
ndk=${BB2DROID_NDK_BIN:-$root/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
image=${BB2DROID_BB10_IMAGE:-bb2droid-bb10-build}
device_libc=${BB2DROID_STOCK_LIBC:-$root/local/stock/libc.so.3}
device=${DEVICE:-classic}
out=$src/out
[[ $device == classic ]] || out=$src/out/$device
work=${BB2DROID_LOADER_WORK:-$out/work}
profile=$root/devices/$device/bb10
# Docker Desktop on macOS does not always put `docker` on a script's PATH.
if ! command -v docker > /dev/null 2>&1; then
    [[ -x /Applications/Docker.app/Contents/Resources/bin/docker ]] ||
        { echo "docker not found (PATH or /Applications/Docker.app)" >&2; exit 1; }
    PATH=/Applications/Docker.app/Contents/Resources/bin:$PATH
fi
for path in "$qnx/usr/include/sys/neutrino.h" "$qnx/armle-v7/lib/libc.so.3" "$ndk/clang" "$profile/device-profile.h"; do
    [[ -e $path ]] || { echo "missing: $path" >&2; exit 1; }
done
qnx=$(cd "$qnx" && pwd); ndk=$(cd "$ndk" && pwd)
mkdir -p "$work" "$out"
work=$(cd "$work" && pwd)

# -mfloat-abi=soft: no VFP/NEON instruction may be generated (the code runs in SYS mode; lazy FPU
# trapping from SYS mode is untested). soft and softfp use the same calling convention.
flags=(--target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=soft
    -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99)
"$ndk/clang" -x c "${flags[@]}" -std=gnu17 -O2 -Wall -Wextra -fPIE -fno-builtin -nostdlibinc \
    -isystem "$qnx/usr/include" -I "$profile" -c "$src/$name.c" -o "$work/$name.o"
"$ndk/clang" -x assembler-with-cpp "${flags[@]}" -I "$src" -I "$profile" -c "$src/loader-crit.S" -o "$work/loader-crit.o"
"$root/bb10/common/build-start.sh" "$ndk" "$work"
docker run --rm --network none --entrypoint /bin/sh -v "$work:/build" \
    -v "$qnx/armle-v7/lib:/sdk:ro" "$image" -euc "
    cd /build
    arm-linux-gnueabi-ld.bfd -pie --no-undefined --hash-style=both --build-id=sha1 \
        -z relro -z now -z noexecstack -z max-page-size=4096 --dynamic-linker=/usr/lib/ldqnx.so.2 \
        -Map $name.map -o $name bb2droid-start.o bb2droid-start-libc.o $name.o loader-crit.o /sdk/libc.so.3
    arm-linux-gnueabi-objdump -d $name > $name.objdump-bfd.txt
    arm-linux-gnueabi-nm -n -S $name > $name.nm.txt"
cp "$work/$name" "$out/$name"
chmod 755 "$out/$name"

"$ndk/llvm-readelf" -h -l -d "$out/$name" > "$work/$name.readelf.txt"
"$ndk/llvm-readelf" --dyn-syms "$out/$name" > "$work/$name.dynsyms.txt"
dis=$work/$name.objdump-bfd.txt
checks=$work/$name.checks.txt
awk '$7 == "UND" && $8 != "" { print $8 }' "$work/$name.dynsyms.txt" | sort > "$work/$name.imports.txt"
: > "$checks"
pass() { echo "PASS $*" | tee -a "$checks"; }
fail() { echo "FAIL $*" | tee -a "$checks" >&2; exit 1; }

# Check "imports". A new import fails the build. memcpy is deliberately absent (the device libc
# picks a NEON memcpy on Krait); open is used for the log file and, with read, for the blob of
# `handoff`; fsync flushes the last line of `handoff` before the point of no return. lseek64 has one
# use: the four bytes of the TrustZone watchdog counter in /proc/<pid>/as, opened read-only (check "other-process-read").
allowed="ClockCycles ThreadCtl __aeabi_uldivmod __get_errno_ptr __sigjmp_prolog _exit
 _init_libc _setjmp _syspage_ptr atexit clock_gettime close errno
 exit fsync getpid getuid geteuid lseek64 mem_offset64 memset mlockall mmap64 msync munmap nanosleep open
 pthread_create pthread_join read sched_yield sigaction sigemptyset siglongjmp snprintf strcmp strerror
 strtoull time vsnprintf write"
allowed=" $(echo $allowed) "
while read -r symbol; do
    [[ $allowed == *" $symbol "* ]] || fail "check: imports: import not on the allow list: $symbol"
done < "$work/$name.imports.txt"
pass "check: imports: $(wc -l < "$work/$name.imports.txt" | tr -d ' ') symbols, all on the allow list"

# Check "no-sdk-code". Nothing from the BB10 SDK may be inside the output: the link map must name only
# objects built here and, from the SDK, the shared library the executable refers to.
python3 -I "$root/bb10/common/check-no-sdk-code.py" "$work/$name.map" /sdk "$qnx/armle-v7/lib" | tee -a "$checks"
[[ ${PIPESTATUS[0]} == 0 ]] || { echo "the link took something from the BB10 SDK (see above)" >&2; exit 1; }

# The checks of static-checks.py read the bfd disassembly of the linked image: python3 does the address arithmetic.
soc=msm8960
grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile/device-profile.h" && soc=msm8974
cores=$(grep -E '^#define DEV_CPUS [0-9]+$' "$profile/device-profile.h" | awk '{print $3}')
python3 -I "$src/static-checks.py" "$dis" "$work/$name.nm.txt" "$work" "$name" "$soc" "$cores" | tee -a "$checks"
[[ ${PIPESTATUS[0]} == 0 ]] || { echo "static checks failed (see $checks)" >&2; exit 1; }

# The device constants of the checks below, from the profile: the high half of the AP watchdog's
# page and of the preserved-memory tail (what map_rw_page's policy compares with), and the offset
# of the watchdog's RST register (the one device store).
hex_of() { grep -E "^#define $1 0x" "$profile/device-profile.h" | awk '{print $3}' | tr -d u; }
if grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile/device-profile.h"; then
    wdt_page=$(hex_of DEV_WDT_BASE) rst=4
else
    wdt_page=$(hex_of DEV_KPSS_BASE) rst=56
fi
tail_first=$(hex_of DEV_PMEM_TAIL_FIRST)
wdt_high=$((wdt_page >> 16)) tail_high=$((tail_first >> 16))

# Check "physical-mappings": every physical mapping. mmap64 has exactly four call sites:
#   tio_map_ro      prot 0x900 (READ|NOCACHE)        arbitrary PA, read-only
#   map_ro_cached   prot 0x100 (READ)                arbitrary PA, read-only
#   alloc_anonymous flags 0x90002 (PRIVATE|PHYS|ANON) forced: the kernel chooses the memory
#   map_rw_page     prot 0xB00 (READ|WRITE|NOCACHE)  handoff only: one page, and only the AP watchdog's page
#                   (the KPSS block 0x0208A000 on the Classic) or a page of the preservedmem object (ow_rw_target_ok)
calls() { grep -c "bl.*<$1@plt>" "$dis" || true; }
sites() { grep -c "bl.*<$1>" "$dis" || true; }
[[ $(calls mmap64) == 4 ]] || fail "check: physical-mappings: expected 4 mmap64 call sites, found $(calls mmap64)"
body() { awk -v f="<$1>:" '$2 == f {on=1} on && /^$/ {on=0} on' "$dis" > "$work/$name.$1.txt"; }
body tio_map_ro; body map_ro_cached; body alloc_anonymous; body map_rw_page; body wdt_pet; body tz_counter_read
for f in tio_map_ro map_ro_cached alloc_anonymous map_rw_page; do
    grep -q 'bl.*<mmap64@plt>' "$work/$name.$f.txt" || fail "check: physical-mappings: $f does not call mmap64"
done
grep -Eq '#2304\b' "$work/$name.tio_map_ro.txt" || fail "check: physical-mappings: tio_map_ro: prot 0x900 not found"
grep -Eq '#256\b' "$work/$name.map_ro_cached.txt" || fail "check: physical-mappings: map_ro_cached: prot 0x100 not found"
if grep -Eq '#(512|768|1792|2816|3840)\b' "$work/$name.tio_map_ro.txt" "$work/$name.map_ro_cached.txt"; then
    fail "check: physical-mappings: a writable prot constant appears in a physical read-only mapper"
fi
grep -Eq 'movt.*#9\b' "$work/$name.alloc_anonymous.txt" && grep -Eq 'movw.*#2\b' "$work/$name.alloc_anonymous.txt" ||
    fail "check: physical-mappings: alloc_anonymous: MAP_PRIVATE|MAP_PHYS|MAP_ANON (0x90002) not forced"
grep -Eq '#2816\b' "$work/$name.map_rw_page.txt" || fail "check: physical-mappings: map_rw_page: prot 0xB00 not found"
if grep -Eq '#(1024|1280|1536|1792|3072|3328|3584|3840)\b' "$work/$name.map_rw_page.txt"; then
    fail "check: physical-mappings: map_rw_page: an executable prot constant appears"
fi
grep -Eq "movt.*#$wdt_high\b" "$work/$name.map_rw_page.txt" && grep -Eq "movt.*#$tail_high\b" "$work/$name.map_rw_page.txt" ||
    fail "check: physical-mappings: map_rw_page: the policy constants (watchdog page $(printf 0x%04xxxxx $wdt_high), preservedmem tail $(printf 0x%04xxxxx $tail_high)) are not in its body"
[[ $(sites map_rw_page) == 4 ]] || fail "check: physical-mappings: expected 4 calls of map_rw_page (word page, KPSS, kernel breadcrumb page, park page), found $(sites map_rw_page)"
pass "check: physical-mappings: mmap64: 4 call sites (2 read-only physical mappers, 1 anonymous allocator, 1 policy-checked writable page mapper called four times)"
# Check "device-register-write": the one device register write. wdt_pet is `mov r1, #1; str r1, [r0, #RST]; bx lr`
# (RST +0x38 in the KPSS block, +0x04 in the MSM8974's watchdog page) and is called from one place.
[[ $(grep -Ec '\bstr' "$work/$name.wdt_pet.txt") == 1 ]] && grep -Eq "str.*\[r0, #$rst\]" "$work/$name.wdt_pet.txt" &&
    [[ $(grep -Ec '^ *[0-9a-f]+:' "$work/$name.wdt_pet.txt") -le 4 ]] ||
    fail "check: device-register-write: wdt_pet is not a single store to [r0, #$rst]"
[[ $(sites wdt_pet) == 1 ]] || fail "check: device-register-write: expected 1 call of wdt_pet, found $(sites wdt_pet)"
pass "check: device-register-write: device register writes: one store (watchdog RST +$rst, the pet), one call site"
# Check "other-process-read": the one look into another process. tz_counter_read opens /proc/<pid>/as
# with flags 0 (O_RDONLY), seeks once, reads once (4 bytes) and closes; it calls nothing else, and
# lseek64 is called from nowhere else. It is called from two places (the first look and the last look before ENTER).
f="$work/$name.tz_counter_read.txt"
[[ $(calls lseek64) == 1 ]] && grep -q 'bl.*<lseek64@plt>' "$f" || fail "check: other-process-read: lseek64 is not called exactly once, from tz_counter_read"
[[ $(grep -c 'bl.*<open@plt>' "$f") == 1 && $(grep -c 'bl.*<read@plt>' "$f") == 1 ]] ||
    fail "check: other-process-read: tz_counter_read: expected one open and one read"
others=$(grep -E '\bblx?\b' "$f" | grep -Ev '<(open|lseek64|read|close)@plt>' || true)
[[ -z $others ]] || fail "check: other-process-read: tz_counter_read calls something else: $others"
awk '/bl.*<open@plt>/ { exit } { print }' "$f" | grep -Eq 'mov[s]?[[:space:]]+r1, #0\b' ||
    fail "check: other-process-read: tz_counter_read: open's flags are not the constant 0 (O_RDONLY)"
[[ $(sites tz_counter_read) == 2 ]] || fail "check: other-process-read: expected 2 calls of tz_counter_read (first look, last look before ENTER), found $(sites tz_counter_read)"
pass "check: other-process-read: other processes: one read-only open of /proc/<pid>/as, one lseek64, one 4-byte read (bide's counter), two call sites (first look, last look)"

# Check "stock-libc-imports" (optional): every import exists in the phone's stock libc (a copy taken from the boot
# image has no section headers, which is why qnxsyms.py reads the dynamic segment).
if [[ -f $device_libc ]]; then
    python3 -I "$root/bb10/common/qnxsyms.py" "$device_libc" |
        awk '$4 == "DEF" { print $6 }' | sort -u > "$work/device-libc.exports.txt"
    missing=$(comm -23 "$work/$name.imports.txt" "$work/device-libc.exports.txt")
    [[ -z $missing ]] || fail "check: stock-libc-imports: not exported by the device libc: $missing"
    pass "check: stock-libc-imports: every import is exported by the device libc"
else
    echo "NOTE check: stock-libc-imports skipped: no stock libc at $device_libc (set BB2DROID_STOCK_LIBC to check the imports against it)" | tee -a "$checks" >&2
fi
(cd "$out" && shasum -a 256 $name | tee $name.sha256 && cksum $name) | tee -a "$checks"
