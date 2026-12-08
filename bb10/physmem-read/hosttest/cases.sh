#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Runs inside the container started by build-and-run.sh (native Linux build of physmem-read against
# shim/shim.h). Logic test only: "physical memory" is a sparse file and the PMIC is the shim.
T=/t/physmem-read-linuxtest
export BB2DROID_FAKEPHYS=/tmp/fakephys
rm -f $BB2DROID_FAKEPHYS /tmp/phys.log /tmp/out.txt
pass=0; fail=0
poke() { printf "$2" | dd of=$BB2DROID_FAKEPHYS bs=1 seek=$(($1)) conv=notrunc 2>/dev/null; }
# run <expected exit> <pattern that must appear> -- command...
run() {
    want=$1; pattern=$2; shift 3
    echo "### $*"
    "$@" > /tmp/out.txt 2>&1; got=$?
    cat /tmp/out.txt
    if [ "$got" = "$want" ] && grep -Eq -- "$pattern" /tmp/out.txt; then
        pass=$((pass + 1)); echo "### exit=$got PASS"
    else
        fail=$((fail + 1)); echo "### exit=$got FAIL (wanted exit=$want and /$pattern/)"
    fi
}
# also <pattern>: one more pattern the output of the last command must contain
also() {
    if grep -Eq -- "$1" /tmp/out.txt; then
        pass=$((pass + 1)); echo "### also /$1/ PASS"
    else
        fail=$((fail + 1)); echo "### also /$1/ FAIL"
    fi
}
# count <pattern> <number>: how many lines of the last output match
count() {
    got=$(grep -Ec -- "$1" /tmp/out.txt)
    if [ "$got" = "$2" ]; then
        pass=$((pass + 1)); echo "### count /$1/ = $got PASS"
    else
        fail=$((fail + 1)); echo "### count /$1/ = $got FAIL (wanted $2)"
    fi
}

echo "===== usage and alloc ====="
run 1 'RESULT rc=1 usage' -- $T
run 0 'ALLOC-OK no-mismatch-before-flush' -- $T alloc 1
also 'alloc pa=0x0000000090000000 len=0x100000 contig_len=0x100000'
also 'pages=256 discontinuities=0 contiguous=yes'
also 'compare after-flush: mismatch_words=0 of 262144'
run 1 'usage' -- $T alloc 0
run 1 'usage' -- $T alloc 65
run 0 'ALLOC-OK' -- env BB2DROID_FAKE_NOPRIVATE=1 $T alloc 1
also 'flags=PHYS\|ANON\|SHARED calling'
run 3 'NOT-CONTIGUOUS' -- env BB2DROID_FAKE_DISCONTIG=1 $T alloc 1
run 2 'ALLOC-FAILED' -- env BB2DROID_FAKE_MAPFAIL=1 $T alloc 1
count 'alloc mmap failed errno=1' 3

if [ "${DEVICE:-classic}" = passport ]; then
    echo "===== MSM8974: no MSM8960 sets; the PM8941 through /dev/spmi ====="
    for c in wdt smem imem rpm gic tlmm "ssbi 2b1"; do run 1 'usage' -- $T $c; done
    run 0 'spmi s0 0x0857 reg = 0x80 status=1' -- $T spmi 0 857
    also 'SPMI-OK'
    run 0 'read s0 0x0857' -- cat /tmp/spmi-reads.txt
    run 0 'spmi read=4 of 4' -- $T spmi 0 854 4
    also 'spmi s0 0x0856 reg = 0x08 status=1'
    run 0 'spmi s1 0x0100 reg = 0xff status=1' -- $T spmi 1 100
    run 0 'spmi read=64 of 64' -- $T spmi 0 ffc0 64
    run 1 'usage' -- $T spmi 0 ffc1 64
    run 1 'usage' -- $T spmi 16 857
    run 1 'usage' -- $T spmi 0 10000
    run 1 'usage' -- $T spmi 0 857 65
    run 1 'usage' -- $T spmi 0 857 0
    run 1 'usage' -- $T spmi 0
    rm -f /tmp/spmi-reads.txt
    run 0 'PMICWD-OK' -- $T pmicwd
    also 'pmicwd PON type=0x01 subtype=0x01'
    also 'pmicwd PMIC 0x857=0x80 enable\(b7\)=1; 0x854=0x1f 0x855=0x0a 0x856=0x08 reset-type\(b3:0\)=8'
    also 'pmicwd AFP 0x86B=0x80 enable\(b7\)=1; 0x1645=0x07 bark-code\(b1:0\)=3 bite-code\(b3:2\)=1 0x1646=0x46; block type=0x04 subtype=0x05'
    also 'spmi read=11 of 11'
    run 0 'read s0 0x0857' -- cat /tmp/spmi-reads.txt
    count 'read s0 0x0858' 0
    count 'read s0 0x1644' 0
    count 'read s0' 11
    run 0 'PMIC 0x857=0x00 enable\(b7\)=0' -- env BB2DROID_FAKE_WDOFF=1 $T pmicwd
    also 'AFP 0x86B=0x80 enable\(b7\)=1'
    run 0 'AFP 0x86B=0x00 enable\(b7\)=0' -- env BB2DROID_FAKE_AFPOFF=1 $T pmicwd
    also 'PMIC 0x857=0x80 enable\(b7\)=1'
    run 2 'SPMI-FAILED' -- env BB2DROID_FAKE_DEVCTLFAIL=1 $T pmicwd
    also 'DEVCTL-FAILED ret=1'
    run 2 'SPMI-FAILED' -- env BB2DROID_FAKE_SPMISTATUS=1 $T spmi 0 857
    also 'status=0 \(not 1 byte: error\)'
    run 2 'spmi open failed errno=2' -- env BB2DROID_FAKE_NOSPMI=1 $T pmicwd
    run 0 'PEEK-OK' -- $T peek 90000000 2
    run 1 'usage' -- $T bogus
    echo "HOSTTEST pass=$pass fail=$fail"
    [ "$fail" = 0 ]
    exit
fi

echo "===== AP watchdog registers ====="
poke 0x0208A040 '\001\000\000\000'
poke 0x0208A04C '\070\377\030\000'
poke 0x0208A05C '\044\177\033\000'
poke 0x0208A088 '\000\000\000\001'
run 0 'WDT-OK' -- $T -l /tmp/phys.log wdt
also 'wdt EN=1'
also 'BARK \(stock 0x18FF38\) ticks=1638200 = 49.993 s'
also 'BITE \(stock 0x1B7F24\) ticks=1802020 = 54.993 s'
also 'wdt \+0x88 bit24=1'
count 'rd 0x0208a038' 0

echo "===== peek ====="
poke 0x80000000 'SMEMTEST'
run 0 'PEEK-OK' -- $T peek 80000000 4
also 'rd 0x80000000 peek = 0x4d454d53'
also 'rd 0x80000004 peek = 0x54534554'
run 0 'PEEK-OK' -- $T peek 0x80000000 8 1
also 'rd 0x80000007 peek = 0x54'
run 1 'usage' -- $T peek 80000001 4
run 0 'rd 0x80000003 peek = 0x4d' -- $T peek 80000001 3 1
run 6 'rejected: overlaps TrustZone RAM 0x8f700000-0x8f7fffff' -- $T peek 8f700000 1
run 0 'PEEK-OK' -- $T --risky peek 8f700000 1
run 1 'usage' -- $T peek fffffffc 2
run 0 'rd 0xfffffffc peek = 0x00000000' -- $T peek fffffffc 1
run 1 'usage' -- $T peek zz 1
run 1 'usage' -- $T peek 80000000 4097
run 1 'usage' -- $T peek 80000000 4 2

echo "===== predefined read-only sets ====="
run 0 'SMEM-OK' -- $T smem
count 'rd 0x' 52
also 'rd 0x80000000 proc_comm\[0\].command = 0x4d454d53'
run 0 'IMEM-OK' -- $T imem
also 'dload cookies both zero'
run 0 'RPM-OK' -- $T rpm
poke 0x02000004 '\107\000\000\000'
run 0 'GIC-OK' -- $T gic
also 'gic TYPER lines=256 cpus=3'
count 'rd 0x0200200c' 0
poke 0x00801610 '\305\002\000\000'
poke 0x00801614 '\003\000\000\000'
run 0 'TLMM-OK' -- $T tlmm 97 98
also 'tlmm gpio=97 func=1 dir=out pull=down drv=8mA oe=1 in=1 out=1'
also 'tlmm gpio=98 func=0 dir=in pull=none drv=2mA oe=0 in=0 out=0'
run 1 'usage' -- $T tlmm 0 152
run 1 'usage' -- $T tlmm 5
run 0 'TLMM-OK' -- $T tlmm
count 'tlmm gpio=' 152

echo "===== PMIC registers through the shim ====="
run 0 'ssbi 0x2b1 reg = 0xc6 status=0' -- $T ssbi 2b1
run 0 'ssbi read=3 of 3' -- $T ssbi 2b0 3
run 6 'ssbi 0x330 refused' -- $T ssbi 330
run 6 'ssbi 0x330 refused' -- $T ssbi 32f 2
count 'ssbi open' 0
run 6 'ssbi 0x1fc refused' -- $T ssbi 1fc
run 6 'ssbi 0x339 refused' -- $T ssbi 339
run 1 'usage' -- $T ssbi 400
run 1 'usage' -- $T ssbi 10 65
run 0 'PMICWD-OK' -- $T pmicwd
also 'pmicwd 0x2B1=0xc6 enable\(b7\)=1 mode\(b6\)=1 b5=0 force\(b4\)=0 delay\(b3:2\)=1 pet\(b1:0\)=2'
also 'revision=0x2 model=0x0a'
also 'ssbi read=7 of 7'
run 2 'SSBI-FAILED' -- env BB2DROID_FAKE_DEVCTLFAIL=1 $T pmicwd
also 'DEVCTL-FAILED ret=1'

echo "===== failure injection ====="
run 4 'READ-FAULT' -- env BB2DROID_FAKE_SHORT=1 $T peek 90000000 2
also 'rd 0x90000000 peek = FAULT sig=7\(SIGBUS\)'
run 2 'RESULT rc=2 MAP-FAILED' -- env BB2DROID_FAKE_MAPFAIL=1 $T wdt
run 1 'usage' -- $T bogus
run 0 'PHYSMEM RESULT rc=0 WDT-OK' -- cat /tmp/phys.log
count 'shim mmap64' 0

echo "HOSTTEST pass=$pass fail=$fail"
[ "$fail" = 0 ]
