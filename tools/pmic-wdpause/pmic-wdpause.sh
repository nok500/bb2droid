#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# pmic-wdpause: pauses and restores the Passport's two PM8941 watchdogs from BB10, with the stock
# watchdog program and afp-timer, for the handoffs of porting stage 3. A developer tool, not part
# of the boot chooser. Run it as root on the phone, from a folder trusted with pathtrust, next to
# the Passport builds of physmem-read and afp-timer (looked for in physmem-read's folder).
#
#   pmic-wdpause.sh <physmem-read> status    the three enable bits, read-only
#   pmic-wdpause.sh <physmem-read> off       watchdog -d 6 and afp-timer off, then all three
#                                            must read 0; if they do not, all are switched on
#   pmic-wdpause.sh <physmem-read> on        afp-timer on and watchdog -e 6, then all three
#                                            must read 1
#
# Mask 6 is the PMIC watchdog (bit 1, enable 0x857 bit 7) and the thermal one the stock program
# calls AFP (bit 2, its reset's enable 0x86B bit 7); the AP watchdog (bit 0) is never named, and
# stays on. The AFP watchdog's timer has an enable of its own, 0x1645 bit 7 in the charger's
# block, which the stock program never clears: left running it switches the phone off 72 to 122 s
# after a handoff, so afp-timer clears it. The only commands run are "physmem-read pmicwd",
# "watchdog -d 6" / "-e 6" and "afp-timer off" / "on". It decides from the registers, never from
# an exit code: on a phone the watchdog program does not take its SPMI path on, -d tries the
# Classic's SSBI registers instead and changes nothing. "-e" there does not return either (it
# starts a second watchdog daemon), so it runs detached and is ended after 3 s, as the Classic's
# boot chooser does.
#
# Output: one "WDPAUSE ..." line per step, last "WDPAUSE RESULT rc=<n> <verdict>".
# Exit: 0 done, 1 usage, 2 the registers could not be read, 3 the watchdogs are not in the
#       state asked for (after off: switched back on; RESULT says whether that worked).
#
# Overrides, for the host test only: BB2DROID_WDOG (default /proc/boot/watchdog),
# BB2DROID_WDPAUSE_WAIT (seconds to wait for -e, default 3).

WDOG=${BB2DROID_WDOG:-/proc/boot/watchdog}
WAIT=${BB2DROID_WDPAUSE_WAIT:-3}
PHYS=${1:-}
case "$PHYS" in
*/*) AFPT=${PHYS%/*}/afp-timer ;;
*) AFPT=./afp-timer ;;
esac
CMD=${2:-}
OUT=${TMPDIR:-/tmp}/pmic-wdpause.$$

say() { echo "WDPAUSE $*"; }
end() { rm -f "$OUT"; say "RESULT rc=$1 $2"; exit "$1"; }

# PMIC_EN, AFP_EN (the AFP reset's enable) and TIMER_EN (the AFP timer's) from one pmicwd run, in
# STATE: three digits 0 or 1, empty when the read failed.
PMIC_EN=
AFP_EN=
TIMER_EN=
STATE=
read_state() {
	PMIC_EN=
	AFP_EN=
	TIMER_EN=
	STATE=
	"$PHYS" pmicwd > "$OUT" 2>&1 < /dev/null
	grep -q '^PHYSMEM RESULT rc=0 PMICWD-OK' "$OUT" || { say "pmicwd failed:"; cat "$OUT"; return 1; }
	PMIC_EN=$(awk '$1 == "PHYSMEM" && $2 == "pmicwd" && $3 == "PMIC" { v = $5 } END { sub(/^enable\(b7\)=/, "", v); sub(/;$/, "", v); print v }' "$OUT")
	AFP_EN=$(awk '$1 == "PHYSMEM" && $2 == "pmicwd" && $3 == "AFP" { v = $5 } END { sub(/^enable\(b7\)=/, "", v); sub(/;$/, "", v); print v }' "$OUT")
	TIMER_EN=$(awk '$1 == "PHYSMEM" && $2 == "pmicwd" && $3 == "AFP" { v = $6 } END { print v }' "$OUT")
	case "$TIMER_EN" in
	0x1645=0x[0-7][0-9a-fA-F]) TIMER_EN=0 ;;
	0x1645=0x[89a-fA-F][0-9a-fA-F]) TIMER_EN=1 ;;
	*) TIMER_EN= ;;
	esac
	grep -E '^PHYSMEM pmicwd (PMIC|AFP) ' "$OUT" | sed 's/^PHYSMEM pmicwd /WDPAUSE /'
	case "$PMIC_EN$AFP_EN$TIMER_EN" in
	[01][01][01]) STATE=$PMIC_EN$AFP_EN$TIMER_EN; return 0 ;;
	esac
	say "pmicwd output not understood"
	return 1
}

# afp-timer off or on; its RESULT line is shown, the registers decide.
afp() {
	"$AFPT" "$1" > "$OUT.afp" 2>&1 < /dev/null
	say "afp-timer $1 rc=$?: $(grep '^AFPTIMER RESULT ' "$OUT.afp")"
	rm -f "$OUT.afp"
}

# watchdog -e 6, detached; ended after WAIT seconds if it is still running.
wd_on() {
	"$WDOG" -e 6 > /dev/null 2>&1 < /dev/null &
	pid=$!
	n=0
	while [ "$n" -lt "$WAIT" ] && kill -0 "$pid" 2>/dev/null; do
		sleep 1
		n=$((n + 1))
	done
	if kill -0 "$pid" 2>/dev/null; then
		kill "$pid" 2>/dev/null
		say "watchdog -e 6 still running after ${WAIT} s, ended"
	else
		wait "$pid"
		say "watchdog -e 6 rc=$?"
	fi
}

[ -n "$PHYS" ] && [ -x "$PHYS" ] || { echo "usage: pmic-wdpause.sh <physmem-read> status|off|on"; end 1 usage; }
[ -x "$AFPT" ] || { echo "no afp-timer next to physmem-read ($AFPT)"; end 1 usage; }
case "$CMD" in
status)
	read_state || end 2 READ-FAILED
	end 0 STATUS-OK
	;;
off)
	read_state || end 2 READ-FAILED
	"$WDOG" -d 6 > "$OUT.wd" 2>&1 < /dev/null
	say "watchdog -d 6 rc=$?"
	rm -f "$OUT.wd"
	afp off
	read_state || { afp on; wd_on; end 2 READ-FAILED; }
	[ "$STATE" = 000 ] && end 0 PAUSED
	say "not paused (PMIC enable=$PMIC_EN, AFP enable=$AFP_EN, AFP timer=$TIMER_EN); switching all back on"
	afp on
	wd_on
	read_state && [ "$STATE" = 111 ] && end 3 NOT-PAUSED-RESTORED
	end 3 NOT-PAUSED-RESTORE-FAILED
	;;
on)
	afp on
	wd_on
	read_state || end 2 READ-FAILED
	[ "$STATE" = 111 ] && end 0 RESTORED
	end 3 NOT-RESTORED
	;;
esac
echo "usage: pmic-wdpause.sh <physmem-read> status|off|on"
end 1 usage
