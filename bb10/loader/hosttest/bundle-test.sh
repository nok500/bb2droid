#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of make-boot-bundle.sh: which kernel and boot configuration it takes, and that it
# refuses a command line whose switches the kernel has no code for. The kernels are made-up
# folders (a zImage that only looks like one to patch-crumb-addr.py and make-atags.py, a
# build-info.txt and a kernel.config); the boot configurations are the real
# devices/classic/boot/default.json and development.json. With DEVICE=passport the same for the
# Passport: a made-up kernel/msm8974 build (zImage-dtb without the breadcrumb block) and the real
# devices/passport/boot/default.json, and the refusals of that device (a park page, a ramdisk, a
# Classic kernel, a switch of the Classic's, addresses that are not the payload's). Needs
# bb10/payload/out/payload.bin and out/passport/payload.bin (bb10/payload/build.sh, also with
# DEVICE=passport) and python3; no phone, no Docker.
#
#   bb10/loader/hosttest/bundle-test.sh       (run.sh calls it)
#
# Intermediates go to BB2DROID_LOADER_WORK (default bb10/loader/out/work)/bundle-test.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
root=$(cd "$src/../.." && pwd)
work=${BB2DROID_LOADER_WORK:-$src/out/work}/bundle-test
boot=$root/devices/classic/boot
[[ -f $root/bb10/payload/out/payload.bin ]] || { echo "missing bb10/payload/out/payload.bin: run bb10/payload/build.sh first" >&2; exit 1; }
[[ -f $root/bb10/payload/out/passport/payload.bin ]] ||
    { echo "missing bb10/payload/out/passport/payload.bin: run DEVICE=passport bb10/payload/build.sh first" >&2; exit 1; }
rm -rf "$work"
mkdir -p "$work"

# The options of q20_android_defconfig that the boot configurations ask for (the Classic's drivers).
release_options="Q20_USB Q20_STAY_AWAKE Q20_TFT_WDT Q20_WIFI Q20_TZ_WDT Q20_SD Q20_FB Q20_INPUT Q20_SMP Q20_GPU
MSM_KGSL KGSL_PER_PROCESS_PAGE_TABLE Q20_CLK_MEASURE Q20_USB_WATCH Q20_BATT Q20_VIB Q20_SENSORS Q20_BT"
# What q20_android_defconfig had before it got the drivers: the watchdogs, USB and Wi-Fi only.
minimal_options="Q20_USB Q20_STAY_AWAKE Q20_TFT_WDT Q20_WIFI Q20_TZ_WDT"

# kernel <folder> <options...>: a made-up build output of the kernel.
kernel() {
    local dir=$1
    shift
    mkdir -p "$dir"
    python3 -I - "$dir" "$@" <<'PY'
import hashlib, os, struct, sys
out, options = sys.argv[1], sys.argv[2:]
size, block, low, high = 0x1000, 0x220, 0xBFEFB000, 0xBFFF7000
image = bytearray(hashlib.sha256(b'zImage').digest() * (size // 32))
struct.pack_into('<5I', image, 0x24, 0x016F2818, 0, size, 0x42303251, block)
for at in range(0x1A0, 0x220, 4):
    struct.pack_into('<I', image, at, 0xE1A00000)
for index, value in enumerate((low & 0xFFFF, low >> 16, high & 0xFFFF, high >> 16)):
    struct.pack_into('<I', image, 0x1E4 + 4 * index,
                     (0xE3403000 if index % 2 else 0xE3003000) | ((value & 0xF000) << 4) | (value & 0xFFF))
struct.pack_into('<4I', image, block, 0x50303251, 0xBFEFC000, 0xBFEFC000 ^ 0xFFFFFFFF, 0xBFEFC000)
open(os.path.join(out, 'zImage'), 'wb').write(image)
open(os.path.join(out, 'build-info.txt'), 'w').write(
    'phys_offset=0x90000000\nzImage_size=%d\nzImage_sha256=%s\nsym__end=0xc0100000\nzsym__end=0x00001400\n'
    % (len(image), hashlib.sha256(image).hexdigest()))
open(os.path.join(out, 'kernel.config'), 'w').write(''.join(
    ['CONFIG_PHYS_OFFSET=0x90000000\n', 'CONFIG_Q20_RAM_CONSOLE_PHYS=0xBFF3B000\n', 'CONFIG_Q20_RAM_CONSOLE_SIZE=0x40000\n',
     'CONFIG_Q20_BREADCRUMB=y\n', 'CONFIG_Q20_BREADCRUMB_PHYS=0xBFEFC000\n', 'CONFIG_INITRAMFS_SOURCE=""\n']
    + ['CONFIG_%s=y\n' % o for o in options]))
PY
}

pass=0
fail=0
out=$work/case.txt
pmem=0xbfefb000   # the trace object: the Classic's first, the Passport's below
# t <name> <expected exit status: 0, 1 (any failure) or - (either)> <must contain (ERE) or -> <must not contain (ERE) or ->
#   [VAR=value ...]       (a ramdisk is given unless BB2DROID_BUNDLE_RAMDISK= is among them)
t() {
    local name=$1 want=$2 must=$3 must_not=$4 rc problem=""
    shift 4
    env BB2DROID_BUNDLE_WORK="$work/bundle" BB2DROID_BUNDLE_PARK=0xbff7b000 BB2DROID_BUNDLE_RAMDISK="$work/ramdisk.img" "$@" \
        sh "$src/make-boot-bundle.sh" "$pmem" 0x12080001 > "$out" 2>&1
    rc=$?
    if [[ $want == 0 && $rc != 0 ]] || [[ $want != 0 && $want != - && $rc == 0 ]]; then problem="exit status $rc"; fi
    if [[ $must != - ]] && ! grep -Eq -- "$must" "$out"; then problem="$problem, no /$must/"; fi
    if [[ $must_not != - ]] && grep -Eq -- "$must_not" "$out"; then problem="$problem, has /$must_not/"; fi
    if [[ -z $problem ]]; then
        pass=$((pass + 1))
        echo "ok   $name"
    else
        fail=$((fail + 1))
        echo "FAIL $name:$problem"
        sed 's/^/     | /' "$out"
    fi
}

# shellcheck disable=SC2086 # the option lists are split on purpose
kernel "$work/release" $release_options
# shellcheck disable=SC2086
kernel "$work/minimal" $minimal_options
# shellcheck disable=SC2086
kernel "$work/no-sd" $release_options
sed -i.orig '/^CONFIG_Q20_SD=y$/d' "$work/no-sd/kernel.config"
# Only its size and gzip header matter here; the bundle carries it as the third segment.
python3 -I -c 'import gzip, sys; open(sys.argv[1], "wb").write(gzip.compress(b"070701" + bytes(4090), mtime=0))' "$work/ramdisk.img"

t "default configuration, kernel with the Classic's drivers" 0 '^BUNDLE OK ' 'BUNDLE FAIL' \
    BB2DROID_BUNDLE_KERNEL="$work/release"
grep -q 'q20_park=0xbff7b000' "$work/bundle/atags.txt" && grep -q 'q20_sd=rw' "$work/bundle/atags.txt" &&
    ! grep -q 'androidboot.q20.usb=acm' "$work/bundle/atags.txt" && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL the command line of default.json and q20_park= are not in the ATAG list"; }
t "the BUNDLE cmdline line shows the whole q20_park= word" 0 '^BUNDLE cmdline q20_park=0xbff7b000$' - \
    BB2DROID_BUNDLE_KERNEL="$work/release"
t "development.json named explicitly" 0 '^BUNDLE OK ' - \
    BB2DROID_BUNDLE_KERNEL="$work/release" BB2DROID_BUNDLE_CONFIG="$boot/development.json"
grep -q 'androidboot.q20.usb=acm' "$work/bundle/atags.txt" && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL development.json: androidboot.q20.usb=acm is not in the ATAG list"; }
rm -f "$work/bundle/boot.bundle"
t "kernel without the drivers (watchdogs, USB, Wi-Fi only) is refused" 1 \
    'q20_sd=rw: the kernel has no CONFIG_Q20_SD' '^BUNDLE OK' BB2DROID_BUNDLE_KERNEL="$work/minimal"
grep -Eq 'q20_fb=takeover: the kernel has no CONFIG_Q20_FB' "$out" && grep -Eq 'q20_smp=boot: the kernel has no CONFIG_Q20_SMP' "$out" &&
    [[ ! -e $work/bundle/boot.bundle ]] && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL the refusal does not name every missing option, or a bundle was written"; }
t "one option missing is named" 1 '^error: q20_sd=rw: the kernel has no CONFIG_Q20_SD' 'CONFIG_Q20_FB' \
    BB2DROID_BUNDLE_KERNEL="$work/no-sd"
t "a kernel without a built-in initramfs needs the ramdisk" 1 '^error: the kernel has no built-in initramfs' '^BUNDLE OK' \
    BB2DROID_BUNDLE_KERNEL="$work/release" BB2DROID_BUNDLE_RAMDISK=
t "the ramdisk is carried as the third segment" 0 '^BUNDLE initrd .*ramdisk\.img -> 0x93000000' - \
    BB2DROID_BUNDLE_KERNEL="$work/release"
t "the default kernel folder is out/q20_android_defconfig" - 'kernel/msm8960/out/q20_android_defconfig/zImage' - \
    BB2DROID_BUNDLE_KERNEL=
t "the default boot configuration is default.json" 1 'make-atags.py refused the boot parameters for .* with .*/devices/classic/boot/default\.json' - \
    BB2DROID_BUNDLE_KERNEL="$work/minimal"

# The Passport. passport <folder>: a made-up kernel/msm8974 build output.
passport() {
    mkdir -p "$1"
    python3 -I - "$1" <<'PY'
import hashlib, os, struct, sys
out = sys.argv[1]
image = bytearray(hashlib.sha256(b'zImage-dtb').digest() * 128)
struct.pack_into('<3I', image, 0x24, 0x016F2818, 0, len(image))
open(os.path.join(out, 'zImage-dtb'), 'wb').write(image)
open(os.path.join(out, 'build-info.txt'), 'w').write(
    'phys_offset=0x00000000\nsym__end=0xc1421b98\nzsym__end=0x00001400\nzImage_dtb_size=%d\n' % len(image))
open(os.path.join(out, 'kernel.config'), 'w').write(''.join('CONFIG_%s=y\n' % o for o in (
    'ARM_PATCH_PHYS_VIRT', 'AUTO_ZRELADDR', 'ARM_APPENDED_DTB', 'ARM_ATAG_DTB_COMPAT', 'MACH_BB2DROID_PASSPORT'))
    + 'CONFIG_INITRAMFS_SOURCE="/src/q20-initramfs/initramfs.list"\n')
PY
}
passport "$work/passport"
pmem=0xd15000
rm -f "$work/bundle/patch-crumb.txt"   # left by the Classic's cases; the Passport's must not write one
P="DEVICE=passport BB2DROID_BUNDLE_KERNEL=$work/passport BB2DROID_BUNDLE_PARK= BB2DROID_BUNDLE_RAMDISK="
pboot=$root/devices/passport/boot
# shellcheck disable=SC2086 # P is split on purpose
t "passport: the default configuration" 0 '^BUNDLE OK ' 'BUNDLE FAIL|patch-crumb' $P
grep -q 'ATAG_MEM .*start 0x80000000 size 0x60000000' "$work/bundle/atags.txt" &&
    grep -q 'physical load address 0x81e00000' "$work/bundle/atags.txt" &&
    grep -q 'passport_handoff_wdog.init_s=60' "$work/bundle/atags.txt" && [[ ! -e $work/bundle/patch-crumb.txt ]] &&
    cmp -s "$work/passport/zImage-dtb" "$work/bundle/zImage.patched" && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL passport: the ATAG list or the carried zImage-dtb are not what the configuration says"; }
python3 -I "$src/pack-bundle.py" show "$work/bundle/boot.bundle" > "$work/show.txt" 2>&1 &&
    grep -q 'segment 0 .*0x80008000.* entry: zImage without the Q20 breadcrumb address block' "$work/show.txt" &&
    grep -q 'segment 1 .*0x81e00000.* r2: cmdline "ignore_loglevel' "$work/show.txt" &&
    grep -q 'entry         0x80008000 r0=0x0 r1=4294967295 r2=0x81e00000, 2 segments' "$work/show.txt" && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL passport: pack-bundle.py show does not find the segments at 0x80008000 and 0x81e00000"; cat "$work/show.txt"; }
# shellcheck disable=SC2086
t "passport: the BUNDLE cmdline line shows the command line" 0 '^BUNDLE cmdline "ignore_loglevel passport_handoff_wdog' - $P
# shellcheck disable=SC2086
t "passport: the default kernel folder is kernel/msm8974/out/passport_handoff_defconfig" - \
    'kernel/msm8974/out/passport_handoff_defconfig/zImage-dtb' - $P BB2DROID_BUNDLE_KERNEL=
# shellcheck disable=SC2086
t "passport: a park page is refused" 1 'BUNDLE FAIL BB2DROID_BUNDLE_PARK: the kernel of kernel/msm8974 reads no q20_park=' '^BUNDLE OK' \
    $P BB2DROID_BUNDLE_PARK=0xd95000
# shellcheck disable=SC2086
t "passport: a ramdisk is refused" 1 'BUNDLE FAIL BB2DROID_BUNDLE_RAMDISK: .* carries its /init built in' '^BUNDLE OK' \
    $P BB2DROID_BUNDLE_RAMDISK="$work/ramdisk.img"
cp -R "$work/release" "$work/release-dtb" && cp "$work/release/zImage" "$work/release-dtb/zImage-dtb"
# shellcheck disable=SC2086
t "passport: a Classic kernel is refused" 1 'a kernel with the Q20 breadcrumb page or RAM console' '^BUNDLE OK' \
    $P BB2DROID_BUNDLE_KERNEL="$work/release-dtb"
sed 's/"ignore_loglevel /"ignore_loglevel q20_ramcon=0x40000@0xd55000 /' "$pboot/default.json" > "$work/p-ramcon.json"
# shellcheck disable=SC2086
t "passport: q20_ramcon= is refused" 1 '^error: q20_ramcon=0x40000@0xd55000: a switch of the Classic' '^BUNDLE OK' \
    $P BB2DROID_BUNDLE_CONFIG="$work/p-ramcon.json"
sed 's/"0x81E00000"/"0x81F00000"/' "$pboot/default.json" > "$work/p-place.json"
# shellcheck disable=SC2086
t "passport: an ATAG place other than the payload's is refused" 1 'load_addr 0x81E00000 \(the payload.s kernel preset\)' '^BUNDLE OK' \
    $P BB2DROID_BUNDLE_CONFIG="$work/p-place.json"

echo "bundle-test: $pass passed, $fail failed"
[[ $fail -eq 0 ]]
