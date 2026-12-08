#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of pmic-wdpause.sh. Does not contact a phone.
#
#   sh tools/pmic-wdpause/hosttest/run.sh
#
# The script runs, unchanged, under every shell found of sh, dash, bash and ksh, against a fake
# physmem-read (which prints pmicwd's lines from a state file of three enable bits: the PMIC
# watchdog, the AFP reset, the AFP timer), a fake afp-timer next to it (which records its
# argument and sets or clears the timer bit, or with FAKE_AFP=dead changes nothing and fails)
# and a fake watchdog program (which records its arguments and changes the state file the way
# one of four phones would):
#   spmi  the SPMI path: -d clears both enable bits, -e sets them and returns
#   ssbi  the Classic's path on this phone: -d changes nothing, -e never returns but its
#         second daemon switches both on
#   half  -d clears only the PMIC watchdog
#   dead  neither -d nor -e changes anything
# Also checked: the script runs only "pmicwd", "-d 6" / "-e 6" and "afp-timer off" / "on", and
# never names the AP watchdog's mask bit. Limit: the host's shells, awk and grep are not the phone's.

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
SCRIPT=$TOP/pmic-wdpause.sh
W=$TOP/out/work/hosttest
fails=0
passes=0
ok() { echo "ok   $1"; passes=$((passes + 1)); }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

rm -rf "$W"
mkdir -p "$W"

# The fake physmem-read: the real pmicwd's two decoded lines and its RESULT line.
cat > "$W/physmem-read" <<'EOF'
#!/bin/sh
[ "$*" = pmicwd ] || { echo "fake physmem-read: unexpected arguments: $*"; exit 1; }
echo "pmicwd" >> "$FAKE_W/phys.log"
[ -f "$FAKE_W/readfail" ] && { echo "PHYSMEM spmi open failed errno=2(No such file or directory)"; echo "PHYSMEM RESULT rc=2 SPMI-FAILED"; exit 2; }
read p a t < "$FAKE_W/state"
echo "PHYSMEM pmicwd PON type=0x01 subtype=0x01 (0x01 = the power-on block)"
echo "PHYSMEM pmicwd PMIC 0x857=0x$( [ "$p" = 1 ] && echo 80 || echo 00 ) enable(b7)=$p; 0x854=0x64 0x855=0x01 0x856=0x08 reset-type(b3:0)=8 (stock: bark 100 s, bite 1 s)"
echo "PHYSMEM pmicwd AFP 0x86B=0x$( [ "$a" = 1 ] && echo 80 || echo 00 ) enable(b7)=$a; 0x1645=0x$( [ "$t" = 1 ] && echo 87 || echo 07 ) bark-code(b1:0)=3 bite-code(b3:2)=1 0x1646=0x00; block type=0x04 subtype=0x05 (stock: bark code 3, bite code 1)"
echo "PHYSMEM RESULT rc=0 PMICWD-OK"
EOF
# The fake watchdog program.
cat > "$W/watchdog" <<'EOF'
#!/bin/sh
echo "$*" >> "$FAKE_W/wd.log"
case "$FAKE_MODE $*" in
"spmi -d 6") read p a t < "$FAKE_W/state"; echo "0 0 $t" > "$FAKE_W/state" ;;
"spmi -e 6") read p a t < "$FAKE_W/state"; echo "1 1 $t" > "$FAKE_W/state" ;;
"ssbi -d 6") echo "Failed to disable PMIC wdog"; exit 1 ;;
"ssbi -e 6") read p a t < "$FAKE_W/state"; echo "1 1 $t" > "$FAKE_W/state"; sleep 30 ;;
"half -d 6") read p a t < "$FAKE_W/state"; echo "0 $a $t" > "$FAKE_W/state" ;;
"half -e 6") read p a t < "$FAKE_W/state"; echo "1 1 $t" > "$FAKE_W/state" ;;
"dead "*) ;;
esac
exit 0
EOF
# The fake afp-timer: what the real one prints last, and the timer bit.
cat > "$W/afp-timer" <<'EOF'
#!/bin/sh
echo "$*" >> "$FAKE_W/afp.log"
read p a t < "$FAKE_W/state"
[ "${FAKE_AFP:-}" = dead ] && { echo "AFPTIMER RESULT rc=2 WRITE-FAILED"; exit 2; }
case "$*" in
off) echo "$p $a 0" > "$FAKE_W/state"; echo "AFPTIMER RESULT rc=0 OFF" ;;
on) echo "$p $a 1" > "$FAKE_W/state"; echo "AFPTIMER RESULT rc=0 ON" ;;
*) echo "fake afp-timer: unexpected arguments: $*"; exit 1 ;;
esac
EOF
chmod 755 "$W/physmem-read" "$W/watchdog" "$W/afp-timer"
export FAKE_W="$W" BB2DROID_WDOG="$W/watchdog" BB2DROID_WDPAUSE_WAIT=2 TMPDIR="$W"

echo "== static checks"
check "runs physmem-read only as pmicwd" "[ \"\$(grep -c -E '^[[:space:]]*\"\\\$PHYS\" ' \"$SCRIPT\")\" = 1 ] && grep -q -E '^[[:space:]]*\"\\\$PHYS\" pmicwd ' \"$SCRIPT\""
check "runs the watchdog program only with -d 6 or -e 6" "[ -z \"\$(grep -o '\"\$WDOG\" [^>]*' \"$SCRIPT\" | grep -v -x -e '\"\$WDOG\" -d 6 ' -e '\"\$WDOG\" -e 6 ')\" ]"
check "two watchdog calls, one of each" "[ \"\$(grep -c '\"\$WDOG\" -d 6 ' \"$SCRIPT\")\" = 1 ] && [ \"\$(grep -c '\"\$WDOG\" -e 6 ' \"$SCRIPT\")\" = 1 ]"
check "runs afp-timer at one place, only as off or on" "[ \"\$(grep -c -E '^[[:space:]]*\"\\\$AFPT\" ' \"$SCRIPT\")\" = 1 ] && grep -q '^[[:space:]]*\"\$AFPT\" \"\$1\" ' \"$SCRIPT\" && [ -z \"\$(grep -o -E '^[[:space:]]*afp [^;]*' \"$SCRIPT\" | sed 's/^[[:space:]]*//' | grep -v -x -e 'afp off' -e 'afp on')\" ]"
check "no print, printf or [[, which one of the shells lacks" "! grep -v \"awk '\" \"$SCRIPT\" | grep -n -E '(^|[;&|[:space:]])(print|printf)[[:space:]]|\\[\\['"

# run <shell> <name> <mode> <state before> <command> <want rc> <want verdict> <want state after> <want wd calls> <want afp-timer calls>
run() {
	sh_=$1; name=$2; mode=$3; before=$4; cmd=$5; want_rc=$6; want_v=$7; want_after=$8; want_wd=$9; want_afp=${10}
	echo "$before" > "$W/state"
	rm -f "$W/wd.log" "$W/phys.log" "$W/afp.log"
	touch "$W/wd.log" "$W/afp.log"
	FAKE_MODE=$mode "$sh_" "$SCRIPT" "$W/physmem-read" $cmd > "$W/out.txt" 2>&1
	rc=$?
	sleep 0
	after=$(cat "$W/state")
	wd=$(tr '\n' ',' < "$W/wd.log")
	afp=$(tr '\n' ',' < "$W/afp.log")
	if [ "$rc" = "$want_rc" ] && tail -n 1 "$W/out.txt" | grep -q "^WDPAUSE RESULT rc=$want_rc $want_v\$" &&
	   [ "$after" = "$want_after" ] && [ "$wd" = "$want_wd" ] && [ "$afp" = "$want_afp" ] &&
	   ! ls "$W"/pmic-wdpause.* > /dev/null 2>&1; then
		ok "$sh_: $name"
	else
		bad "$sh_: $name (rc=$rc state=$after watchdog=$wd afp-timer=$afp)"
		sed 's/^/     | /' "$W/out.txt"
	fi
}

for s in sh dash bash ksh; do
	command -v "$s" > /dev/null 2>&1 || { echo "notice: $s not found, skipped"; continue; }
	echo "== $s"
	run "$s" "status reads and changes nothing" spmi "1 1 1" status 0 STATUS-OK "1 1 1" "" ""
	check "$s: status prints both watchdogs and the timer" "grep -q '^WDPAUSE PMIC 0x857=0x80 enable(b7)=1;' '$W/out.txt' && grep -q '^WDPAUSE AFP 0x86B=0x80 enable(b7)=1; 0x1645=0x87 ' '$W/out.txt'"
	run "$s" "off on the SPMI path pauses all three" spmi "1 1 1" off 0 PAUSED "0 0 0" "-d 6," "off,"
	check "$s: off shows afp-timer's result" "grep -q '^WDPAUSE afp-timer off rc=0: AFPTIMER RESULT rc=0 OFF\$' '$W/out.txt'"
	run "$s" "on on the SPMI path restores all three" spmi "0 0 0" on 0 RESTORED "1 1 1" "-e 6," "on,"
	run "$s" "off on the SSBI path: not paused, restored" ssbi "1 1 1" off 3 NOT-PAUSED-RESTORED "1 1 1" "-d 6,-e 6," "off,on,"
	check "$s: the -e that does not return is ended" "grep -q 'still running after 2 s, ended' '$W/out.txt'"
	run "$s" "off pausing only one watchdog: all restored" half "1 1 1" off 3 NOT-PAUSED-RESTORED "1 1 1" "-d 6,-e 6," "off,on,"
	FAKE_AFP=dead; export FAKE_AFP
	run "$s" "off when afp-timer fails: the timer runs, all restored" spmi "1 1 1" off 3 NOT-PAUSED-RESTORED "1 1 1" "-d 6,-e 6," "off,on,"
	check "$s: says the timer is still on" "grep -q 'AFP timer=1); switching all back on' '$W/out.txt'"
	run "$s" "on when afp-timer fails: not restored" spmi "0 0 0" on 3 NOT-RESTORED "1 1 0" "-e 6," "on,"
	unset FAKE_AFP
	run "$s" "on when -e leaves them off" dead "0 0 0" on 3 NOT-RESTORED "0 0 1" "-e 6," "on,"
	run "$s" "off when nothing works: says the restore failed" dead "1 0 1" off 3 NOT-PAUSED-RESTORE-FAILED "1 0 1" "-d 6,-e 6," "off,on,"
	touch "$W/readfail"
	run "$s" "off refused when the registers cannot be read" spmi "1 1 1" off 2 READ-FAILED "1 1 1" "" ""
	run "$s" "status when the registers cannot be read" spmi "1 1 1" status 2 READ-FAILED "1 1 1" "" ""
	rm -f "$W/readfail"
	run "$s" "no command" spmi "1 1 1" "" 1 usage "1 1 1" "" ""
	run "$s" "unknown command" spmi "1 1 1" "-d" 1 usage "1 1 1" "" ""
	mv "$W/afp-timer" "$W/afp-timer.away"
	run "$s" "refused without afp-timer next to physmem-read" spmi "1 1 1" off 1 usage "1 1 1" "" ""
	mv "$W/afp-timer.away" "$W/afp-timer"
done
pkill -f "$W/watchdog" 2>/dev/null

echo "HOSTTEST pass=$passes fail=$fails"
[ "$fails" = 0 ]
