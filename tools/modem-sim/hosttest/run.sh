#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of tools/modem-sim. Does not contact a phone.
#
#   sh tools/modem-sim/hosttest/run.sh [--busybox]
#
#   1. Syntax: sh -n, ksh -n, dash -n (those found) of bb10-sim-status.sh and this script,
#      bash -n of build.sh, Python compile of the Python files.
#   2. test_modem_sim.py: qmi-query built for the computer (cc -DQMI_QUERY_HOST) against the
#      simulated modem of fake_modem.py (answers, order of requests, client IDs given back,
#      stale packets, FIFO wrap, failures, silence, closed channel, desync, refusal, usage, no
#      write outside the channel, no identifier in the output, the source rules); and
#      bb10-sim-status.sh against a made-up PPS tree under sh, ksh and dash (masking, stages,
#      refusals, nothing written, no forbidden command).
#   3. The ARM build: when the NDK is there, build.sh (two identical builds, static ELF checks).
#   4. --busybox, needs Docker and the kernel source volume (bb2droid-kernel-src, it holds the
#      phone's busybox package) and a built out/qmi-query.uue: in the bb2droid-kernel-build
#      image, the phone's busybox 1.22 decodes out/qmi-query.uue with uudecode, sha256sum
#      matches out/qmi-query.sha256, and the ARM program runs under emulation: no argument
#      gives rc 2, "channels" without /dev/mem gives rc 3.
# Output under tools/modem-sim/out/work/hosttest/. Last line HOSTTEST pass=<n> fail=<m>.

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$TOP/../.." && pwd)
W=$TOP/out/work/hosttest
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
NDK=${BB2DROID_NDK_BIN:-$ROOT/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
passes=0
fails=0

ok() { echo "ok   $1"; passes=$((passes + 1)); }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

[ -n "$W" ] && rm -rf "$W"
mkdir -p "$W"

# ---------- 1. syntax ----------
for s in sh ksh dash; do
	if command -v "$s" > /dev/null 2>&1; then
		check "$s -n bb10-sim-status.sh" "$s -n '$TOP/bb10-sim-status.sh'"
		check "$s -n hosttest/run.sh" "$s -n '$HERE/run.sh'"
	fi
done
if command -v bash > /dev/null 2>&1; then
	check "bash -n build.sh" "bash -n '$TOP/build.sh'"
fi
check "Python files compile" \
	"python3 -I -m py_compile '$HERE/fake_modem.py' '$HERE/test_modem_sim.py' '$TOP/serial-query.py'"

# ---------- 2. tests ----------
if python3 -I "$HERE/test_modem_sim.py" "$W" > "$W/tests.txt" 2>&1; then
	ok "test_modem_sim.py ($(grep -c ' \.\.\. ok$' "$W/tests.txt") tests)"
else
	bad "test_modem_sim.py (see $W/tests.txt)"
	tail -30 "$W/tests.txt"
fi

# ---------- 3. ARM build ----------
if [ -x "$NDK/clang" ]; then
	if bash "$TOP/build.sh" > "$W/build.txt" 2>&1; then
		ok "build.sh: two identical builds, static ARM checks"
	else
		bad "build.sh (see $W/build.txt)"
	fi
else
	echo "skip ARM build: no NDK at $NDK"
fi

# ---------- 4. the phone's busybox ----------
if [ "${1:-}" = --busybox ]; then
	if ! command -v docker > /dev/null 2>&1; then
		PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
	fi
	if [ ! -f "$TOP/out/qmi-query.uue" ]; then
		bad "busybox: no out/qmi-query.uue (run build.sh)"
	else
		want=$(awk '{print $1}' "$TOP/out/qmi-query.sha256")
		mkdir -p "$W/bb"
		cp "$TOP/out/qmi-query.uue" "$W/bb/qmi-query.uue"
		# shellcheck disable=SC2016
		if docker run --rm -v bb2droid-kernel-src:/src:ro -v "$W/bb:/x" bb2droid-kernel-build sh -c '
			set -e
			deb=$(ls /src/dl/busybox-static_*_armhf.deb | head -1)
			mkdir -p /tmp/p && cd /tmp/p && dpkg-deb -x "$deb" .
			bb=/tmp/p/bin/busybox
			cd /x && rm -f qmi-query
			$bb uudecode -o qmi-query qmi-query.uue
			$bb sha256sum qmi-query | $bb cut -d" " -f1 > sum.txt
			set +e
			./qmi-query > usage.txt; echo $? > usage.rc
			./qmi-query channels > channels.txt; echo $? > channels.rc
			true' > "$W/busybox.txt" 2>&1; then
			check "busybox uudecode gives the built program" "[ \"\$(cat '$W/bb/sum.txt')\" = '$want' ]"
			check "ARM program: no argument, rc 2" "[ \"\$(cat '$W/bb/usage.rc')\" = 2 ] && grep -q '^QMIQ RESULT rc=2 usage' '$W/bb/usage.txt'"
			check "ARM program: channels without /dev/mem, rc 3" "[ \"\$(cat '$W/bb/channels.rc')\" = 3 ] && grep -q '^QMIQ RESULT rc=3 open_failed' '$W/bb/channels.txt'"
		else
			bad "busybox run (see $W/busybox.txt)"
		fi
	fi
fi

echo "HOSTTEST pass=$passes fail=$fails"
[ "$fails" = 0 ]
