#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# The loader built for an MSM8974 profile (DEVICE, default passport), run natively against the
# fake QNX of shim/ as flow.sh runs the Classic's: what changes on that SoC.
#
#   bb10/loader/hosttest/flow-msm8974.sh
#
# - the clock is the MPM sleep counter (free-running, 32768 Hz, no enable or match register),
#   picked by every command that measures time, and the masked waits run on it;
# - the commands that return to QNX (info, irqoff, rally, cache, flush, ttbr, mmucycle) work;
#   rally masks every core, each other core in a thread of its own on its own argument block;
# - handoff is refused with more than two cores online (it parks only CPU1 so far), except
#   --check, which masks nothing.
# The shim's preserved memory and blob layout are the Classic's, so a whole --check run is not
# covered here; check-msm8974.c covers the header and mapping checks with a Passport blob.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
root=$(cd "$src/../.." && pwd)
device=${DEVICE:-passport}
work=${BB2DROID_LOADER_WORK:-$src/out/$device/work}
profile=$root/devices/$device/bb10
bin=$work/handoff-loader-host
grep -Eq '^#define DEV_SOC_MSM8974 1$' "$profile/device-profile.h" ||
    { echo "flow-msm8974: $profile is not an MSM8974 profile"; exit 1; }
mkdir -p "$work"
# -no-pie: the argument blocks of the other cores are named by 32-bit addresses, as on the phone
cc -std=gnu17 -O1 -g -no-pie -Wall -Wextra -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast \
    -DLOADER_HOSTTEST -include "$here/shim/shim.h" -I "$here/shim" -I "$profile" \
    -o "$bin" "$src/handoff-loader.c" "$here/shim/shim.c" || { echo "flow-msm8974: host build failed"; exit 1; }

pass=0
fail=0
out=$work/flow-case.txt

t() { # <rc> <verdict> <must match> <must not match> [ENV=value ...] -- <arguments>
    local want_rc=$1 want_verdict=$2 must=$3 must_not=$4 rc problem=""
    shift 4
    local envs=()
    while [[ $1 != -- ]]; do envs+=("$1"); shift; done
    shift
    env ${envs[@]+"${envs[@]}"} "$bin" "$@" > "$out" 2>&1
    rc=$?
    [[ $rc == "$want_rc" ]] || problem+=" rc=$rc(want $want_rc)"
    grep -q "^LOADER RESULT rc=$want_rc $want_verdict\$" "$out" || problem+=" verdict($(grep '^LOADER RESULT' "$out"))"
    [[ $must == - ]] || grep -Eq "$must" "$out" || problem+=" missing[$must]"
    [[ $must_not == - ]] || ! grep -Eq "$must_not" "$out" || problem+=" unexpected[$must_not]"
    if [[ -z $problem ]]; then
        pass=$((pass + 1))
        echo "ok   rc=$rc $want_verdict :: ${envs[*]+${envs[*]} }handoff-loader $*"
    else
        fail=$((fail + 1))
        echo "FAIL$problem :: ${envs[*]+${envs[*]} }handoff-loader $*"
        tail -5 "$out"
    fi
}

M='masked=0x600001df'  # interrupts and asynchronous aborts were really masked
K='DGT|GPT|0x0208a000' # nothing of the MSM8960 timer block

# the clock: the MPM counter, measured against clock_gettime and chosen
t 0 INFO-OK 'timer block pa=0xfc4a3000 \(MPM sleep counter\) watchdog pa=0xf9017000' "$K" -- info
t 0 INFO-OK 'timer MPM count@\+0x00 .*mode=free-running period=0 .*usable=1 \(ok\)' "$K" -- info
t 0 INFO-OK 'info cpu1 clock MPM ticks=[0-9]+ wraps=0 maxstep=[0-9]+ hz=3[23][0-9]{3}' "$K" -- info
t 0 IRQOFF-OK 'timer chosen=MPM hz=3[23][0-9]{3} period=0' "$K" -- irqoff 0 10
t 0 IRQOFF-OK "$M.*" "$K" -- irqoff 1 100
t 0 IRQOFF-OK 'hold exit=timer' - -- irqoff 0 50
t 0 IRQOFF-OK 'timer chosen=none' - BB2DROID_FAKE_TIMER=dead -- irqoff 0 10
t 0 IRQOFF-OK 'hold exit=iteration-cap' - -- --notimer irqoff 0 10
# the other commands that return to QNX
# rally on every core: three threads, each on its own block, all masked together
F=BB2DROID_FAKE_NCPU=4
t 0 RALLY-OK 'ENTER rally variant=real cores=4' - $F -- rally 10
for n in 1 2 3; do
    t 0 RALLY-OK "t$n state=DONE result=0\\(ok\\) mpidr=0x8000000$n .*masked=0x600001df.*parked_exit=word-changed t0_saw=PARKED" - $F -- rally 10
done
t 0 RALLY-OK 'rally cores=4 not_parked=none rally_us' 'FAIL' $F -- rally 100
t 0 RALLY-OK 'rally cores=2 not_parked=none' 't2 ' BB2DROID_FAKE_NCPU=2 -- rally 10
t 0 RALLY-DRY-OK 't3 state=DONE.*t0_saw=PARKED' "$M" $F -- --dry rally 10
# a core that does not come: CPU3 never reaches its core, or its thread runs on another (the C side
# sees that before READY; a core that is READY but does not park is emu.py's case)
t 3 CPU-UNAVAILABLE 't3 not READY after [0-9]+ ms: state=IDLE.*Nothing was masked' 'ENTER' $F BB2DROID_FAKE_OFFLINE_CPU=3 -- rally 10
t 3 CPU-UNAVAILABLE 't3 not READY after [0-9]+ ms: state=WRONGCPU' 'ENTER' $F BB2DROID_FAKE_STUCK0_CPU=3 -- rally 10
t 3 CPU-UNAVAILABLE 't2 not READY .*state=WRONGCPU' 'ENTER|t1 not READY' $F BB2DROID_FAKE_STUCK0_CPU=2 -- rally 10
# T0 never releases: every other core leaves by its own cap
t 4 RALLY-FAIL 't2 .*parked_exit=iteration-cap' - $F BB2DROID_FAKE_T0_NORELEASE=1 -- rally 10
t 3 CPU-UNAVAILABLE 'num_cpu=5: this build is for 2 to 4 cores' 'ENTER' BB2DROID_FAKE_NCPU=5 -- rally 10
t 0 CACHE-OK 'mpidr=0x80000001' - -- cache 1
t 0 FLUSH-OK 'op=DCCISW' - -- flush 0
t 0 TTBR-OK 'probe=0x51c0ffee' - -- ttbr 0
t 0 MMUCYCLE-OK 'crumb=0xfffff' - -- mmucycle --stage 5
# handoff: refused with four cores online, before anything is read or mapped; --check is not
H="handoff --blob $work/no-such.blob --pmem-base d15000 --park-base d95000"
t 3 REFUSED-CORES 'num_cpu=4: the loader parks only CPU1 so far' 'map-rw|ENTER' BB2DROID_FAKE_NCPU=4 -- $H
t 3 REFUSED-CORES 'num_cpu=4' 'map-rw|ENTER' BB2DROID_FAKE_NCPU=4 -- --dry $H
t 2 BLOB-READ-FAILED - 'REFUSED-CORES|ENTER' BB2DROID_FAKE_NCPU=4 -- $H --check

echo "flow-msm8974: $pass passed, $fail failed"
[[ $fail == 0 ]]
