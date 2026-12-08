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
# - handoff parks every other core, each in its own slot of the park page, and the rehearsal
#   (--dry) brings them all back; a real run is refused without --pmic-wdogs-paused (the
#   operator's word that both PMIC watchdogs are paused), on four cores online or two, and with
#   it "jumps" with every other core parked in its slot (on two, CPU1 alone, through the same
#   code). The option is refused with --check, --dry and other commands. A core that does not
#   reach its stub or does not come back is named;
# - a kernel bundle (made here by make-atags.py, make-payload.py and pack-bundle.py with a stand-in
#   zImage) passes when its zImage has no breadcrumb block and its ATAG list no q20_ramcon=, and
#   goes as far as the jump; with either it is refused.
# The shim reserves the trace object and the park page first in the profile's free tail
# (0xd15000, 0xd95000), as `pmem-object reserve` does on the phone; check-msm8974.c covers the
# header and mapping checks with a Passport blob in more detail.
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
# handoff with four cores: --check and the rehearsal run, a real run is refused before anything is
# read or mapped
template=$root/bb10/payload/out/$device/payload.bin
[[ -f $template ]] || { echo "flow-msm8974: missing $template: run DEVICE=$device bb10/payload/build.sh first"; exit 1; }
B=$work/flow-hold.blob
DEVICE=$device python3 -I "$root/bb10/payload/make-payload.py" build --preset hold --pmem-base 0xd15000 \
    --template "$template" -o "$B" > "$work/flow-hold.build.txt" 2>&1 ||
    { echo "flow-msm8974: make-payload.py could not build the test blob"; exit 1; }
H="handoff --blob $B --pmem-base d15000 --park-base d95000"
t 3 REFUSED-REAL-RUN 'num_cpu=4: a real run needs both PMIC watchdogs paused first \(tools/pmic-wdpause off\) and --pmic-wdogs-paused' 'map-rw|ENTER|blob (pa|mem_size)' $F -- $H
t 1 USAGE - 'ENTER|map-rw' $F -- --check --pmic-wdogs-paused $H
t 1 USAGE - 'ENTER|map-rw' $F -- --dry --pmic-wdogs-paused $H
t 1 USAGE - 'ENTER' $F -- rally 10 --pmic-wdogs-paused
t 2 BLOB-READ-FAILED - 'REFUSED|ENTER' $F -- handoff --blob "$work/no-such.blob" --pmem-base d15000 --park-base d95000 --check
t 0 HANDOFF-CHECK-OK 'preservedmem object bb2droid_trace pa=0x00d15000 size=0x80000' 'ENTER|REFUSED' $F -- --check $H
t 0 HANDOFF-DRY-OK 'park page: the slots of cpu2..cpu3 from \+0x800 written, read back wrong_words=0$' - $F -- --dry $H
t 0 HANDOFF-DRY-OK 'BACK handoff rehearsal rc=0\(ok\)' 'FAIL|did not answer|did not come back' $F -- --dry $H
t 0 HANDOFF-DRY-OK "$M" - $F -- --dry $H
t 0 HANDOFF-DRY-OK 'cpu1 stub: t0 saw state=0x4b500001\(PARKED\) .*park page now state=0x4b500002\(RELEASED\) looks=1 .*mpidr=0x80000001; t0 saw t1=BACK' - $F -- --dry $H
for n in 2 3; do
    slot=$([[ $n == 2 ]] && echo 800 || echo c00)
    t 0 HANDOFF-DRY-OK "cpu$n stub: t0 saw state=0x4b500001\\(PARKED\\); slot \\+0x$slot now state=0x4b500002\\(RELEASED\\) looks=1 taken=0x909084f0 sctlr_in_stub=0x10c57878 mpidr=0x8000000$n; t0 saw t1=BACK after the release; crumb=0x1f$" - $F -- --dry $H
    t 0 HANDOFF-DRY-OK "t$n state=DONE result=0\\(ok\\) mpidr=0x8000000$n .*parked_exit=word-changed t0_saw=PARKED" - $F -- --dry $H
done
t 0 HANDOFF-DRY-OK 'cpu1 stub looks=[0-9]+ in mode=poll' 'FAIL' $F -- --dry $H --park poll
t 0 HANDOFF-DRY-OK 'BACK handoff rehearsal rc=0' 'slots of cpu2|cpu2 stub' BB2DROID_FAKE_NCPU=2 -- --dry $H
# a core that does not reach its stub, or does not come back, is named
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 'the core that did not answer: cpu3$' 'did not come back' $F BB2DROID_FAKE_T1_NOSTUB=3 -- --dry $H
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 't3 state=DONE result=0\(ok\)' - $F BB2DROID_FAKE_T1_NOSTUB=3 -- --dry $H
t 4 HANDOFF-CPU1-LOST 'the core that did not answer: cpu2$' - $F BB2DROID_FAKE_T1_NOBACK=2 -- --dry $H
t 4 HANDOFF-CPU1-LOST 'cpu2 did not come back \(state PARKED\)' 'cpu[13] did not' $F BB2DROID_FAKE_T1_NOBACK=2 -- --dry $H
t 4 HANDOFF-CPU1-LOST 'cpu3 did not come back \(state PARKED\)' - $F BB2DROID_FAKE_T1_NOSTUB=3 BB2DROID_FAKE_T1_NOBACK=3 -- --dry $H
t 3 CPU-UNAVAILABLE 't3 not READY' 'ENTER' $F BB2DROID_FAKE_OFFLINE_CPU=3 -- --dry $H
# the PMIC watchdogs run however many cores are online: with two the option is needed as well
t 3 REFUSED-REAL-RUN 'num_cpu=2: a real run needs both PMIC watchdogs paused first' 'map-rw|ENTER|blob (pa|mem_size)' BB2DROID_FAKE_NCPU=2 -- $H
# with two cores online and the option a real run goes through the same code with CPU1 alone,
# and "jumps"
env BB2DROID_FAKE_NCPU=2 "$bin" --pmic-wdogs-paused $H > "$out" 2>&1
if [[ $? == 0 ]] && ! grep -q '^LOADER RESULT' "$out" &&
    grep -Eq '^SHIM JUMP pc=0x90909000 cpu=0 sctlr=0x10c57878 cpsr=0x600001df t1=PARKED t0_cmd=4 wdt_rst_written=1$' "$out" &&
    grep -Eq '^SHIM JUMP cpu1 stub pa=0x00d95000 state=PARKED .*release=0x00000000 mode=wfe' "$out"; then
    pass=$((pass + 1))
    echo "ok   jump :: BB2DROID_FAKE_NCPU=2 handoff-loader --pmic-wdogs-paused $H"
else
    fail=$((fail + 1))
    echo "FAIL jump :: BB2DROID_FAKE_NCPU=2 handoff-loader --pmic-wdogs-paused $H"
    tail -5 "$out"
fi

# with four cores and --pmic-wdogs-paused a real run goes ahead: CPU1 in its slot at +0x000,
# CPU2 and CPU3 in theirs, all parked and not released, and CPU0 "jumps" to the blob
env $F "$bin" --pmic-wdogs-paused $H > "$out" 2>&1
if [[ $? == 0 ]] && ! grep -q '^LOADER RESULT' "$out" &&
    grep -q '^LOADER handoff num_cpu=4 --pmic-wdogs-paused: a real run' "$out" &&
    grep -Eq '^SHIM JUMP pc=0x90909000 cpu=0 sctlr=0x10c57878 cpsr=0x600001df t1=PARKED t0_cmd=4 wdt_rst_written=1$' "$out" &&
    grep -Eq '^SHIM JUMP cpu1 stub pa=0x00d95000 state=PARKED .*release=0x00000000 mode=wfe' "$out" &&
    grep -Eq '^SHIM JUMP cpu2 stub slot=\+0x800 state=PARKED mpidr=0x80000002 release=0x00000000$' "$out" &&
    grep -Eq '^SHIM JUMP cpu3 stub slot=\+0xc00 state=PARKED mpidr=0x80000003 release=0x00000000$' "$out"; then
    pass=$((pass + 1))
    echo "ok   jump :: handoff-loader --pmic-wdogs-paused $H"
else
    fail=$((fail + 1))
    echo "FAIL jump :: handoff-loader --pmic-wdogs-paused $H"
    grep '^SHIM JUMP\|^LOADER handoff num_cpu\|RESULT' "$out" | tail -8
fi

# kernel bundles: a stand-in zImage (the magic, nothing else) and an ATAG list for the Passport
mkbundle() { # <name> <zImage: plain|crumb> <command line>; make-atags.py --force lets the wrong ones through
    local name=$1 kind=$2 cmd=$3
    python3 -I - "$work/$name.zimage" "$kind" <<'PY' || return 1
import struct, sys
z = bytearray(0x400)
struct.pack_into("<I", z, 0x24, 0x016F2818)
if sys.argv[2] == "crumb":                      # the Q20 breadcrumb block, pointing at the object + 0x1000
    struct.pack_into("<4I", z, 0x30, 0x42303251, 0x200, 0, 0)
    struct.pack_into("<3I", z, 0x200, 0x50303251, 0xD16000, ~0xD16000 & 0xFFFFFFFF)
open(sys.argv[1], "wb").write(z)
PY
    DEVICE=$device python3 -I "$root/kernel/msm8960/make-atags.py" build --cmdline "$cmd" --kernel-end 0x81421b98 \
        --zimage 0x80008000 --zimage-file "$work/$name.zimage" -o "$work/$name.atags" -q --force > /dev/null 2>&1 &&
    DEVICE=$device python3 -I "$root/bb10/payload/make-payload.py" build --preset kernel --pmem-base 0xd15000 \
        --template "$template" --seg "0x80008000:$work/$name.zimage" --seg "0x81E00000:$work/$name.atags" \
        -o "$work/$name.blob" > /dev/null 2>&1 &&
    python3 -I "$src/pack-bundle.py" build -o "$work/$name.bundle" "$work/$name.blob" "$work/$name.zimage" \
        "$work/$name.atags" > /dev/null 2>&1
}
mkbundle k-good plain "ignore_loglevel passport_handoff_wdog.init_s=60" &&
    mkbundle k-crumb crumb "ignore_loglevel" &&
    mkbundle k-ramcon plain "ignore_loglevel q20_ramcon=0x40000@0xd55000" ||
    { echo "flow-msm8974: could not make the kernel bundles"; exit 1; }
KH="handoff --pmem-base d15000 --park-base d95000 --blob"
t 0 HANDOFF-CHECK-OK 'handoff linux zImage=segment 0 \(rc -2, want -2: no breadcrumb block\); atags=segment 1 \(rc -3, want -3: a command line without q20_ramcon=\): OK' 'REFUSED' $F -- --check $KH "$work/k-good.bundle"
t 0 HANDOFF-CHECK-OK 'payload then copies 2 segments and enters 0x80008000' - $F -- --check $KH "$work/k-good.bundle"
t 3 REFUSED-KERNEL-ADDRESSES 'zImage=segment 0 \(rc 0, want -2.*: BREADCRUMB-ADDRESS' 'ENTER|map-rw' $F -- --check $KH "$work/k-crumb.bundle"
t 3 REFUSED-KERNEL-ADDRESSES 'atags=segment 1 \(rc 0, want -3.*: RAMCON-ADDRESS' 'ENTER|map-rw' $F -- --check $KH "$work/k-ramcon.bundle"
t 3 REFUSED-KERNEL-ADDRESSES 'BREADCRUMB-ADDRESS' 'ENTER' $F -- --pmic-wdogs-paused $KH "$work/k-crumb.bundle"
t 0 HANDOFF-DRY-OK 'BACK handoff rehearsal rc=0' 'FAIL|REFUSED' $F -- --dry $KH "$work/k-good.bundle"
# a real run with the good bundle goes as far as the jump, every other core parked
env $F "$bin" --pmic-wdogs-paused $KH "$work/k-good.bundle" > "$out" 2>&1
if [[ $? == 0 ]] && ! grep -q '^LOADER RESULT' "$out" &&
    grep -Eq '^SHIM JUMP pc=0x[0-9a-f]+ cpu=0 sctlr=0x10c57878 cpsr=0x600001df t1=PARKED t0_cmd=4 wdt_rst_written=1$' "$out" &&
    grep -Eq '^SHIM JUMP cpu3 stub slot=\+0xc00 state=PARKED mpidr=0x80000003 release=0x00000000$' "$out"; then
    pass=$((pass + 1))
    echo "ok   jump :: handoff-loader --pmic-wdogs-paused $KH k-good.bundle"
else
    fail=$((fail + 1))
    echo "FAIL jump :: handoff-loader --pmic-wdogs-paused $KH k-good.bundle"
    grep '^SHIM JUMP\|linux\|RESULT' "$out" | tail -8
fi

echo "flow-msm8974: $pass passed, $fail failed"
[[ $fail == 0 ]]
