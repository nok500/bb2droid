#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Runs inside the container started by build-and-run.sh (native Linux build of afp-timer against
# shim/shim.h, and a second build with a deliberately wrong write). Logic test only: the PM8941
# is the shim's state file.
T=/t/afp-timer-linuxtest
BAD=/t/afp-timer-badwrite
W=/tmp/spmi-writes.txt
pass=0; fail=0
# state <0x1604> <0x1605> <0x1645>: the fake PMIC before the runs that follow
state() { printf '0x1604 %s\n0x1605 %s\n0x1645 %s\n0x16d0 0x00\n' "$1" "$2" "$3" > /tmp/afp-state.txt; rm -f $W; touch $W; }
# run <expected exit> <expected verdict> <expected writes, comma-separated, or -> <expected 0x1645 after> -- command...
run() {
    want=$1; verdict=$2; writes=$3; after=$4; shift 5
    echo "### $*"
    rm -f $W; touch $W
    "$@" > /tmp/out.txt 2>&1; got=$?
    cat /tmp/out.txt
    w=$(tr '\n' ',' < $W | sed 's/,$//'); [ -n "$w" ] || w=-
    a=$(awk '$1 == "0x1645" { print $2 }' /tmp/afp-state.txt)
    if [ "$got" = "$want" ] && tail -n 1 /tmp/out.txt | grep -q "^AFPTIMER RESULT rc=$want $verdict\$" &&
       [ "$w" = "$writes" ] && [ "$a" = "$after" ]; then
        pass=$((pass + 1)); echo "### PASS"
    else
        fail=$((fail + 1)); echo "### FAIL (exit=$got writes=$w 0x1645=$a; wanted exit=$want $verdict writes=$writes 0x1645=$after)"
    fi
}

state 0x02 0x07 0x87
run 0 STATUS-OK - 0x87 -- $T status
run 0 OFF 0x16d0=0xa5,0x1645=0x07,0x16d0=0x00 0x07 -- $T off
state 0x02 0x07 0x07
run 0 ALREADY-OFF - 0x07 -- $T off
run 0 ON 0x16d0=0xa5,0x1645=0x87,0x16d0=0x00 0x87 -- $T on
state 0x02 0x07 0x87
run 0 ALREADY-ON - 0x87 -- $T on
# the other timeouts stay as they were
state 0x02 0x07 0x8a
run 0 OFF 0x16d0=0xa5,0x1645=0x0a,0x16d0=0x00 0x0a -- $T off
# guards: not the charger MISC block, bits 6:4 set
state 0x02 0x01 0x87
run 6 REFUSED-NOT-SMBB-MISC - 0x87 -- $T off
state 0x04 0x07 0x87
run 6 REFUSED-NOT-SMBB-MISC - 0x87 -- $T status
state 0x02 0x07 0xc7
run 0 STATUS-OK - 0xc7 -- $T status
run 6 REFUSED-UNKNOWN-BITS - 0xc7 -- $T off
run 6 REFUSED-UNKNOWN-BITS - 0xc7 -- $T on
# the server takes the writes but nothing changes; every write fails; no /dev/spmi
state 0x02 0x07 0x87
run 3 NOT-CHANGED 0x16d0=0xa5,0x1645=0x07,0x16d0=0x00 0x87 -- env BB2DROID_FAKE_IGNORE=1 $T off
run 2 WRITE-FAILED 0x16d0=0xa5 0x87 -- env BB2DROID_FAKE_WRITEFAIL=1 $T off
run 2 SPMI-FAILED - 0x87 -- env BB2DROID_FAKE_NOSPMI=1 $T off
# usage
run 1 usage - 0x87 -- $T
run 1 usage - 0x87 -- $T toggle
run 1 usage - 0x87 -- $T off on
run 1 usage - 0x87 -- $T 0x1645
# the guard: a build that would write 0x00 to the timer register stops before the devctl
state 0x02 0x07 0x87
echo "### $BAD off (a build whose off writes 0x00 to 0x1645)"
$BAD off > /tmp/out.txt 2>&1; got=$?
cat /tmp/out.txt
if [ "$got" = 6 ] && grep -q 'write s0 0x1645 = 0x00 is not one this program makes: stopped' /tmp/out.txt &&
   [ "$(tr '\n' ',' < $W)" = "0x16d0=0xa5,0x16d0=0x00," ] && [ "$(awk '$1 == "0x1645" { print $2 }' /tmp/afp-state.txt)" = 0x87 ]; then
    pass=$((pass + 1)); echo "### PASS"
else
    fail=$((fail + 1)); echo "### FAIL (exit=$got writes=$(tr '\n' ',' < $W))"
fi

echo "HOSTTEST pass=$pass fail=$fail"
[ "$fail" = 0 ]
