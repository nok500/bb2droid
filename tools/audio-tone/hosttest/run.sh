#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of audio-tone. Does not contact a phone and does not use Docker.
#
#   sh tools/audio-tone/hosttest/run.sh
#
#   1. Syntax of the scripts (sh -n, bash -n for build.sh).
#   2. Builds audio-tone.c with the host C compiler (CC, default cc) in host mode
#      (-DAUDIO_TONE_HOST): once plain, with its device folder pointed at a scratch folder, and
#      once with the simulated sound card of fake-alsa.c.
#   3. check.py: the samples of gen (count, interleaving, every sample against the ideal tone,
#      level, frequency, fades, determinism, a pinned sha256), refusals, and play, record, info
#      and ctl against the simulated card and against plain files (record: the WAV file and
#      every level against the samples the card delivered). See check.py for the list.
#   4. The ARM build: when the NDK is there, build.sh runs first (it builds twice and compares);
#      otherwise an existing out/audio-tone is checked as it is. ELF checks: 32-bit ARM, static,
#      no interpreter, no dynamic section.
# Output goes to tools/audio-tone/out/work/hosttest/. Last line HOSTTEST pass=<n> fail=<m>.
# Limit: the host build runs the same generator and parser as the phone build, but the ALSA
# ioctls are exercised only against the simulated card, not against the phone's driver.

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$TOP/../.." && pwd)
W=$TOP/out/work/hosttest
CC=${CC:-cc}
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
check "sh -n hosttest/run.sh" "sh -n '$HERE/run.sh'"
if command -v bash > /dev/null 2>&1; then
    check "bash -n build.sh" "bash -n '$TOP/build.sh'"
fi

# ---------- 2. host builds ----------
CFLAGS="-std=c11 -O2 -Wall -Wextra -Werror"
check "host build (plain)" \
    "$CC $CFLAGS -DAUDIO_TONE_HOST '-DAUDIO_TONE_SND_DIR=\"$W/snd\"' -o '$W/audio-tone-host' '$TOP/audio-tone.c' 2> '$W/cc-host.txt'"
check "host build (simulated card)" \
    "$CC $CFLAGS -o '$W/audio-tone-fake' '$HERE/fake-alsa.c' 2> '$W/cc-fake.txt'"

# ---------- 4 (first). ARM build ----------
ARM=-
if [ -x "$NDK/clang" ]; then
    if bash "$TOP/build.sh" > "$W/build.txt" 2>&1; then
        ok "build.sh: two identical builds, static ARM checks"
    else
        bad "build.sh (see $W/build.txt)"
    fi
fi
[ -f "$TOP/out/audio-tone" ] && ARM=$TOP/out/audio-tone
[ -x "$NDK/llvm-readelf" ] || NDK=-

# ---------- 3. check.py ----------
if [ -x "$W/audio-tone-host" ] && [ -x "$W/audio-tone-fake" ]; then
    python3 -I "$HERE/check.py" "$W/audio-tone-host" "$W/audio-tone-fake" "$W" "$ARM" "$NDK" > "$W/check.txt" 2>&1
    grep -E '^(ok |FAIL|skip)' "$W/check.txt"
    passes=$((passes + $(grep -c '^ok ' "$W/check.txt")))
    fails=$((fails + $(grep -c '^FAIL' "$W/check.txt")))
    grep -q '^CHECKS ' "$W/check.txt" || bad "check.py did not finish (see $W/check.txt)"
fi

# The host executables are rebuilt on every run; they stay only when something failed.
[ "$fails" = 0 ] && rm -f "$W/audio-tone-host" "$W/audio-tone-fake"
echo "HOSTTEST pass=$passes fail=$fails"
[ "$fails" = 0 ]
