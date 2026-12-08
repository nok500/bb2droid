#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Makes a boot bundle: the payload blob, a Linux zImage, its boot parameters (ATAG list) and
# optionally a ramdisk in the one file `handoff-loader handoff` reads. Runs on the host, from anywhere; it
# does not connect to the phone.
#
#   sh bb10/loader/make-boot-bundle.sh <pmem-base> [run-id]
#     <pmem-base>  physical address (hex, e.g. 0xbfefb000) of the object this boot's
#                  `pmem-object reserve bb2droid_trace 80000` printed
#     [run-id]     a run id, new for every run. Default: the host time, 0x<month day hour minute>
#   Environment (all optional):
#     DEVICE=<name>              the device (default classic): devices/<name>. With an MSM8974 profile
#                                (the Passport) see "On an MSM8974" below
#     BB2DROID_BUNDLE_KERNEL=<folder>     kernel build output: zImage, build-info.txt, kernel.config
#                                (default kernel/msm8960/out/q20_android_defconfig, the configuration
#                                that runs Android: see kernel/msm8960/README.md)
#     BB2DROID_BUNDLE_CONFIG=<json>        boot configuration for make-atags.py
#                                (default devices/<name>/boot/default.json; for the Classic
#                                development.json next to it adds the unauthenticated USB root shell,
#                                see the README there)
#     BB2DROID_BUNDLE_WORK=<folder>       where everything is written (default bb10/loader/out/work/bundle)
#     BB2DROID_BUNDLE_RAMDISK=<file>       ramdisk (gzip cpio), carried as the third segment. make-atags.py
#                                gets --initrd <address> --initrd-file <file> and writes
#                                ATAG_INITRD2; the address given to make-payload.py --seg is read back
#                                from the segment line of that tool's dump, so it has one source.
#                                If the boot configuration already names an initrd_file, that file
#                                is carried without this variable. A kernel without a built-in
#                                initramfs (q20_android_defconfig) needs it: make-atags.py refuses
#                                the boot parameters otherwise
#     BB2DROID_BUNDLE_RAMDISK_ADDR=<hex>   where the ramdisk goes. Default: the start of `initrd` in the
#                                boot configuration, else 0x93000000
#     BB2DROID_BUNDLE_PARK=<hex>          address this boot's `pmem-object reserve bb2droid_park 1000` printed.
#                                Appends q20_park=0x<address> to the kernel command line (replacing
#                                any q20_park= already there). The loader compares it with
#                                --park-base and refuses a mismatch
#   Limit: the whole bundle (blob + zImage + ATAG list + ramdisk) is at most 12 MiB (0xC00000);
#   pack-bundle.py refuses a larger one.
# Steps (each calls an existing tool; the zImage of the kernel build is not modified):
#   1 patch-crumb-addr.py set  in a copy of the zImage, point the breadcrumb page at <pmem-base>+0x1000
#   2 make-atags.py build      ATAG list (q20_ramcon=0x40000@<pmem-base>+0x40000, placed at 0x90000100).
#                              It refuses a command line with a switch the kernel has no code for
#                              (q20_sd=rw without CONFIG_Q20_SD in kernel.config), naming the option
#   3 make-payload.py build --preset kernel --seg 0x92000000:zImage --seg 0x90000100:atags [--seg <address>:ramdisk]
#                              (the blob: the header lists the segments)
#   4 pack-bundle.py build       blob + segment bytes = the boot bundle
# On an MSM8974 (DEVICE=passport): the kernel is kernel/msm8974/out/passport_handoff_defconfig,
#   and the bundle carries its zImage-dtb unchanged (the copy is still named zImage.patched): that
#   kernel keeps no breadcrumb page and no RAM console, so step 1 is left out and make-atags.py gets
#   no --trace-object. The zImage goes to 0x80008000 and the ATAG list to 0x81E00000, where the
#   payload's kernel preset jumps and points r2; the boot configuration must say the same.
#   BB2DROID_BUNDLE_PARK and a ramdisk are refused: that kernel reads no q20_park= and carries its
#   /init built in.
# Output: $BB2DROID_BUNDLE_WORK/boot.bundle, and next to it zImage.patched, atags.bin, atags.txt,
#   boot.blob, boot.blob.txt. Success: the line "BUNDLE OK cksum=<sum>:<size> ...".
# Next: upload it (push-blob.sh, or the installer of the boot chooser).
set -eu

die() { echo "BUNDLE FAIL $*" >&2; exit 1; }

[ $# -ge 1 ] || die "usage: make-boot-bundle.sh <pmem-base hex> [run-id]"
case $1 in 0x*|0X*) PA=$1 ;; *) PA=0x$1 ;; esac
ID=${2:-0x$(date '+%m%d%H%M')}
C=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$C/../.." && pwd)
T=$ROOT/kernel/msm8960
H=$ROOT/bb10/payload
DEVICE=${DEVICE:-classic}
export DEVICE
P=$ROOT/devices/$DEVICE/bb10/device-profile.h
[ -f "$P" ] || die "$P does not exist (DEVICE=$DEVICE)"
if grep -q '^#define DEV_SOC_MSM8974 1$' "$P"; then
	SOC=msm8974
	K=${BB2DROID_BUNDLE_KERNEL:-$ROOT/kernel/msm8974/out/passport_handoff_defconfig}
	Z=zImage-dtb
	ZA=0x80008000
	AA=0x81E00000
	[ -z "${BB2DROID_BUNDLE_PARK:-}" ] || die "BB2DROID_BUNDLE_PARK: the kernel of kernel/msm8974 reads no q20_park= (DEVICE=$DEVICE)"
	[ -z "${BB2DROID_BUNDLE_RAMDISK:-}${BB2DROID_BUNDLE_RAMDISK_ADDR:-}" ] ||
		die "BB2DROID_BUNDLE_RAMDISK: the kernel of kernel/msm8974 carries its /init built in (DEVICE=$DEVICE)"
else
	SOC=msm8960
	K=${BB2DROID_BUNDLE_KERNEL:-$T/out/q20_android_defconfig}
	Z=zImage
	ZA=0x92000000
	AA=0x90000100
fi
A=${BB2DROID_BUNDLE_CONFIG:-$ROOT/devices/$DEVICE/boot/default.json}
W=${BB2DROID_BUNDLE_WORK:-$C/out/work/bundle}

for f in "$H/make-payload.py" "$T/patch-crumb-addr.py" "$T/make-atags.py" "$K/$Z" "$K/build-info.txt" "$K/kernel.config" "$A"; do
	[ -f "$f" ] || die "$f does not exist"
done
mkdir -p "$W"
echo "BUNDLE kernel $K/$Z sha256=$(shasum -a 256 "$K/$Z" | awk '{print $1}')"

if [ $SOC = msm8974 ]; then
	# The places the payload's kernel preset uses must be the boot configuration's
	python3 -I -c 'import json, sys
c = json.load(open(sys.argv[1], encoding="utf-8"))
ok = int(str(c.get("zimage", "0")).split(",")[0], 0) == int(sys.argv[2], 0) and int(str(c.get("load_addr", "0")), 0) == int(sys.argv[3], 0)
sys.exit(0 if ok else 1)' "$A" "$ZA" "$AA" || die "$A: zimage must be $ZA and load_addr $AA (the payload's kernel preset)"
	cp "$K/$Z" "$W/zImage.patched"
	set -- -c "$A" --build-info "$K/build-info.txt" --kernel-config "$K/kernel.config" \
		--zimage-file "$W/zImage.patched" -o "$W/atags.bin" --dump "$W/atags.txt"
else
	python3 -I "$T/patch-crumb-addr.py" set "$K/zImage" --object "$PA" -o "$W/zImage.patched" \
		--build-info "$K/build-info.txt" > "$W/patch-crumb.txt" || die "patch-crumb-addr.py failed ($W/patch-crumb.txt)"
	# The ramdisk and q20_park= go to make-atags.py as arguments (the boot configuration file is not edited)
	set -- -c "$A" --build-info "$K/build-info.txt" --kernel-config "$K/kernel.config" \
		--trace-object "$PA" --zimage-file "$W/zImage.patched" -o "$W/atags.bin" --dump "$W/atags.txt"
fi
if [ -n "${BB2DROID_BUNDLE_RAMDISK:-}" ]; then
	[ -f "$BB2DROID_BUNDLE_RAMDISK" ] || die "BB2DROID_BUNDLE_RAMDISK=$BB2DROID_BUNDLE_RAMDISK does not exist"
	IA=${BB2DROID_BUNDLE_RAMDISK_ADDR:-$(python3 -I -c 'import json, sys
v = json.load(open(sys.argv[1], encoding="utf-8")).get("initrd")
v = v.split(",")[0].strip() if isinstance(v, str) else v[0] if v else "0x93000000"
print(v if isinstance(v, str) else hex(v))' "$A")}
	case $IA in 0x*|0X*) ;; *) IA=0x$IA ;; esac
	set -- "$@" --initrd "$IA" --initrd-file "$BB2DROID_BUNDLE_RAMDISK"
elif [ -n "${BB2DROID_BUNDLE_RAMDISK_ADDR:-}" ]; then
	die "BB2DROID_BUNDLE_RAMDISK_ADDR is set but BB2DROID_BUNDLE_RAMDISK (the file) is not"
fi
if [ -n "${BB2DROID_BUNDLE_PARK:-}" ]; then
	case $BB2DROID_BUNDLE_PARK in 0x*|0X*) PK=$BB2DROID_BUNDLE_PARK ;; *) PK=0x$BB2DROID_BUNDLE_PARK ;; esac
	case ${PK#0[xX]} in ""|*[!0-9a-fA-F]*) die "BB2DROID_BUNDLE_PARK=$BB2DROID_BUNDLE_PARK is not a hex number" ;; esac
	CMD=$(python3 -I -c 'import json, sys
words = json.load(open(sys.argv[1], encoding="utf-8")).get("cmdline", "").split()
print(" ".join([w for w in words if not w.startswith("q20_park=")] + ["q20_park=" + sys.argv[2]]))' "$A" "$PK") \
		|| die "could not read the command line from $A"
	set -- "$@" --cmdline "$CMD"
fi
if ! python3 -I "$T/make-atags.py" build "$@" > "$W/make-atags.txt"; then
	grep '^error: ' "$W/make-atags.txt" >&2 || true
	die "make-atags.py refused the boot parameters for $K with $A ($W/make-atags.txt)"
fi
# The address and file of the ramdisk segment are read from the line make-atags.py wrote into the
# dump (the same values as ATAG_INITRD2)
IADDR=
IFILE=
if grep -q 'ATAG_INITRD2' "$W/atags.txt"; then
	line=$(grep -- '--seg 0x' "$W/atags.txt" || true)
	[ -n "$line" ] || die "the ATAG list has ATAG_INITRD2 but no file to carry ($W/atags.txt). Set BB2DROID_BUNDLE_RAMDISK or initrd_file in the boot configuration"
	line=${line#*--seg }
	IADDR=${line%%:*}
	IFILE=${line#*:}
	IFILE=${IFILE%%  (*}
	[ -f "$IFILE" ] || die "the ramdisk $IFILE does not exist"
fi
set -- --seg "$ZA:$W/zImage.patched" --seg "$AA:$W/atags.bin"
[ -z "$IADDR" ] || set -- "$@" --seg "$IADDR:$IFILE"
python3 -I "$H/make-payload.py" build --preset kernel --pmem-base "$PA" --run-id "$ID" "$@" \
	-o "$W/boot.blob" > "$W/boot.blob.txt" \
	|| die "make-payload.py build failed ($W/boot.blob.txt)"
set -- "$W/boot.blob" "$W/zImage.patched" "$W/atags.bin"
[ -z "$IADDR" ] || set -- "$@" "$IFILE"
python3 -I "$C/pack-bundle.py" build -o "$W/boot.bundle" "$@" > "$W/pack-bundle.txt" \
	|| die "pack-bundle.py failed ($W/pack-bundle.txt: check the 12 MiB limit and that ATAG_INITRD2 matches a segment)"
cat "$W/pack-bundle.txt"
if [ -n "$IADDR" ]; then
	echo "BUNDLE initrd $IFILE -> $IADDR ($(wc -c < "$IFILE" | awk '{print $1}') bytes, sha256=$(shasum -a 256 "$IFILE" | awk '{print $1}'))"
else
	echo "BUNDLE initrd none (two segments)"
fi
# from the ATAG_CMDLINE line of the dump (its hex lines cut words at 16 bytes)
if [ $SOC = msm8974 ]; then
	echo "BUNDLE cmdline $(grep 'ATAG_CMDLINE' "$W/atags.txt" | sed 's/.*words  //')"
else
	pw=$(grep 'ATAG_CMDLINE' "$W/atags.txt" | grep -o 'q20_park=[^ "]*' | tail -1 || true)
	echo "BUNDLE cmdline ${pw:-no q20_park= (the kernel is not told where the park page and the Q20Z block are; set BB2DROID_BUNDLE_PARK)}"
fi
grep -E '^(flags|hold|final|timeline)' "$W/boot.blob.txt" || true
sum=$(cksum < "$W/boot.bundle" | awk '{print $1 ":" $2}')
echo "BUNDLE OK cksum=$sum pmem-base=$PA run-id=$ID sha256=$(shasum -a 256 "$W/boot.bundle" | awk '{print $1}') $W/boot.bundle ($(date '+%Y-%m-%d %H:%M:%S %Z'))"
echo "Next: sh $C/push-blob.sh $W/boot.bundle"
