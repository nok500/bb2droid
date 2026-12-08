#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# pmic-wdpause: pauses and restores the Passport's two PM8941 watchdogs from BB10, with the stock
# watchdog program, for the handoffs of porting stage 3. A developer tool, not part of the boot
# chooser. Run it as root on the phone, from a folder trusted with pathtrust, next to the
# Passport build of physmem-read.
#
#   pmic-wdpause.sh <physmem-read> status    both watchdogs' registers, read-only
#   pmic-wdpause.sh <physmem-read> off       watchdog -d 6, then both enable bits must read 0;
#                                            if they do not, both are switched back on
#   pmic-wdpause.sh <physmem-read> on        watchdog -e 6, then both enable bits must read 1
#
# Mask 6 is the PMIC watchdog (bit 1, enable 0x857 bit 7) and the thermal one the stock program
# calls AFP (bit 2, enable 0x86B bit 7); the AP watchdog (bit 0) is never named, and stays on.
# The only commands it runs are "physmem-read pmicwd" and "watchdog -d 6" / "-e 6". It decides
# from the registers, never from the watchdog program's exit code: on a phone the program does
# not take its SPMI path on, -d tries the Classic's SSBI registers instead and changes nothing.
# "-e" there does not return either (it starts a second watchdog daemon), so it runs detached
# and is ended after 3 s, as the Classic's boot chooser does.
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
CMD=${2:-}
OUT=${TMPDIR:-/tmp}/pmic-wdpause.$$

say() { echo "WDPAUSE $*"; }
end() { rm -f "$OUT"; say "RESULT rc=$1 $2"; exit "$1"; }

# PMIC_EN and AFP_EN from one pmicwd run: 0 or 1, empty when the read failed.
PMIC_EN=
AFP_EN=
read_state() {
	PMIC_EN=
	AFP_EN=
	"$PHYS" pmicwd > "$OUT" 2>&1 < /dev/null
	grep -q '^PHYSMEM RESULT rc=0 PMICWD-OK' "$OUT" || { say "pmicwd failed:"; cat "$OUT"; return 1; }
	PMIC_EN=$(awk '$1 == "PHYSMEM" && $2 == "pmicwd" && $3 == "PMIC" { v = $5 } END { sub(/^enable\(b7\)=/, "", v); sub(/;$/, "", v); print v }' "$OUT")
	AFP_EN=$(awk '$1 == "PHYSMEM" && $2 == "pmicwd" && $3 == "AFP" { v = $5 } END { sub(/^enable\(b7\)=/, "", v); sub(/;$/, "", v); print v }' "$OUT")
	grep -E '^PHYSMEM pmicwd (PMIC|AFP) ' "$OUT" | sed 's/^PHYSMEM pmicwd /WDPAUSE /'
	case "$PMIC_EN$AFP_EN" in
	00|01|10|11) return 0 ;;
	esac
	say "pmicwd output not understood"
	return 1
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
	read_state || { wd_on; end 2 READ-FAILED; }
	[ "$PMIC_EN$AFP_EN" = 00 ] && end 0 PAUSED
	say "not paused (PMIC enable=$PMIC_EN, AFP enable=$AFP_EN); switching both back on"
	wd_on
	read_state && [ "$PMIC_EN$AFP_EN" = 11 ] && end 3 NOT-PAUSED-RESTORED
	end 3 NOT-PAUSED-RESTORE-FAILED
	;;
on)
	wd_on
	read_state || end 2 READ-FAILED
	[ "$PMIC_EN$AFP_EN" = 11 ] && end 0 RESTORED
	end 3 NOT-RESTORED
	;;
esac
echo "usage: pmic-wdpause.sh <physmem-read> status|off|on"
end 1 usage
