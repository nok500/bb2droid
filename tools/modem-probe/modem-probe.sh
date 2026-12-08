#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Read-only snapshot of the state the modem keeps in shared memory (SMEM), to check whether the
# modem is still alive after the handoff. Runs on the phone as root, under stock BB10 or under
# the Linux test shell, and prints the words it read in a compact form for decode.py on the host.
# The same file runs under the BB10 shell (ksh) and under busybox sh.
#
#   BB10, fed on standard input through your root SSH helper (see README.md):
#     "$BB2DROID_SSH" 'sh -s check' < tools/modem-probe/modem-probe.sh
#     "$BB2DROID_SSH" "BB2DROID_PHYSMEM_CKSUM=<sum> sh -s trust" < tools/modem-probe/modem-probe.sh
#     "$BB2DROID_SSH" "BB2DROID_PHYSMEM_CKSUM=<sum> sh -s read" < tools/modem-probe/modem-probe.sh \
#         | python3 -I tools/modem-probe/decode.py --label bb10 -o tools/modem-probe/out/bb10.json
#   Linux test shell (kernel q20_android_test_defconfig, no Android ramdisk): serial-run.py copies
#     this file to /tmp (RAM) and runs   sh /tmp/modem-probe.sh read [--at <s>] [--locks]
#
# BB2DROID_PHYSMEM_CKSUM is the checksum of the physmem-read binary you built and copied to
# /var/rootdata/bb2droid/physmem-read, as printed by
#     cksum < bb10/physmem-read/out/physmem-read | awk '{print $1 ":" $2}'
# On BB10 nothing is executed unless the file on the phone has that checksum and PathTrust
# reports it as trusted.
#
# stage
#   check                 what is there (reader, checksum, trust state); reads no hardware
#   trust                 BB10 only: registers physmem-read with PathTrust (once per boot,
#                         before its first execution)
#   read [--at S] [--locks]
#                         the snapshot. --at S (Linux only) first waits until the uptime is S
#                         seconds. --locks also reads the SFPB hardware mutex words (below)
#
# What is read. Layout of the msm-3.4 kernel: smd_private.h (struct smem_shared, smd_alloc_elm,
# smd_half_channel), msm_smsm.h (item numbers, SMSM bits), smd.c, smem_log.c.
#   SMEM 0x80000000-0x801FFFFF only, and in it:
#     version words and heap info (0x40-0xCF)
#     allocation-table entries (allocated, offset, size, base) of items 6, 13-79, 85, 338-401,
#       405, 407, 408, 419, 421, 423
#     item 13 the SMD channel table (name, id, type, reference count of 64 channels)
#     items 14+n the two half-channel headers of each channel the table lists (state, flags,
#       FIFO read and write index); only when they have the size of that header and the
#       channel has a FIFO item (338+n), so a FIFO is never read
#     item 85 the SMSM state words, item 419 the SMSM sizes
#     items 421 and 423 (failure reason of the modem and of the audio DSP): up to 80 bytes
#     items 6 and 408 (error message, crash log): the first word only
#     items 78 and 405 (smem log indexes) and, of the four newest entries of each log, only the
#       identifier and time-tick words (items 79 and 407); never the data words
#   Clock controller (always clocked), the modem's clock and reset words: 0x00902040,
#     0x00902044, 0x00902340, 0x00902C00, 0x00902C60, 0x00902C64, 0x00902C70
#   Interrupt distributor: enable, pending and configuration words of the modem's interrupt
#     lines (0x02000108, 0x02000208, 0x02000C10)
#   --locks: SFPB hardware mutex words 0x01200604-0x01200620 (0 = free, else the owner). The
#     SFPB is a peripheral bus with its own clock; reading it with the clock off could stall the
#     bus, so it is not read by default. On BB10 it is in use all the time.
#   Every address is checked against this list before it is read; anything else is refused.
# What it never does: write any memory or register (physmem-read is read-only by construction;
#   devmem is always called with an address and a width only), read a FIFO, an item outside
#   the list above or the data words of a log entry, send anything to the modem, or create a
#   file. Raw words go to standard output only.
#
# Output (read by decode.py; other lines are ignored)
#   MODEMPROBE begin version=1 platform=<bb10|linux> reader=<physmem-read|devmem> uptime=<s|-> locks=<0|1>
#   MODEMPROBE w <address> <word> [<word> ...]   up to eight consecutive 32-bit words
#   MODEMPROBE fail <address>                    a read that failed
#   MODEMPROBE note <text>                       a refusal or a skipped item
#   MODEMPROBE end rc=<0 ok, 2 a read failed>
#   MODEMPROBE FAIL <text>                       a precondition failed; nothing was read
#   The raw words are for decode.py only. Pipe them into it; do not store them (README.md).

D=/var/rootdata/bb2droid
Q=$D/physmem-read
PT=/proc/boot/pathtrust
DEVMEM=devmem
WANT_CKSUM=${BB2DROID_PHYSMEM_CKSUM:-}

case $(uname -s 2>/dev/null) in
QNX) PLATFORM=bb10 ;;
Linux) PLATFORM=linux ;;
*) PLATFORM=unknown ;;
esac

# The BB10 shell has no printf and its echo interprets backslashes; busybox sh has no print.
# A shell without a built-in print may find a program of that name instead (mailcap's, on a
# Debian computer), which waits for input: given none, it fails at once.
if (print -r - x) < /dev/null > /dev/null 2>&1; then
	say() { print -r - "$*"; }
else
	say() { echo "$*"; }
fi

# One awk program for every step, chosen with -v mode=. Hex strings are converted digit by digit
# and formatted in two 16-bit halves, because the BB10 awk overflows in int() above 2^31.
AWKPROG='
function hexval(s,   i, c, v) {
	if (substr(s, 1, 2) == "0x" || substr(s, 1, 2) == "0X") s = substr(s, 3)
	if (length(s) < 1 || length(s) > 8) return -1
	v = 0
	for (i = 1; i <= length(s); i++) {
		c = index("0123456789abcdef", substr(s, i, 1))
		if (c == 0) c = index("0123456789ABCDEF", substr(s, i, 1))
		if (c == 0) return -1
		v = v * 16 + c - 1
	}
	return v
}
function hex8(n,   hi) { hi = int(n / 65536); return sprintf("%04x%04x", hi, n - hi * 65536) }
function norm8(s,   v) { v = hexval(s); return v < 0 ? "" : hex8(v) }
function minv(a, b) { return a < b ? a : b }
function req(off, n) { if (n >= 1) print "R " hex8(SMEM + off) " " n }
function tocreq(first, last) { req(TOC + 16 * first, 4 * (last - first + 1)) }
function word(off,   a) { a = hex8(SMEM + off); return (a in W) ? W[a] : "" }
# 1 when item i is allocated in the main SMEM area and lies inside it; sets IOFF and ISZ.
function item(i,   r) {
	IOFF = -1; ISZ = 0
	if (word(TOC + 16 * i) != "00000001") return 0
	r = word(TOC + 16 * i + 12)
	if (r == "" || hexval(r) > 3) return 0
	IOFF = hexval(word(TOC + 16 * i + 4)); ISZ = hexval(word(TOC + 16 * i + 8))
	if (IOFF < 0 || ISZ <= 0 || IOFF % 4 != 0 || IOFF + ISZ > SMEMSZ) return 0
	return 1
}
function plan1() {
	req(64, 36)
	tocreq(6, 6); tocreq(13, 79); tocreq(85, 85); tocreq(338, 401); tocreq(405, 405)
	tocreq(407, 408); tocreq(419, 419); tocreq(421, 421); tocreq(423, 423)
	print "R 00902040 2"; print "R 00902340 1"; print "R 00902c00 1"
	print "R 00902c60 2"; print "R 00902c70 1"
	print "R 02000108 1"; print "R 02000208 1"; print "R 02000c10 1"
	if (locks == 1) print "R 01200604 8"
}
function plan2() {
	if (word(HEAPINIT) != "00000001") { print "N smem heap not initialised, no item read"; return }
	if (item(13)) req(IOFF, int(minv(ISZ, 2048) / 4))
	if (item(85)) req(IOFF, int(minv(ISZ, 64) / 4))
	if (item(419)) req(IOFF, int(minv(ISZ, 16) / 4))
	if (item(421)) req(IOFF, int(minv(ISZ, 80) / 4))
	if (item(423)) req(IOFF, int(minv(ISZ, 80) / 4))
	if (item(6)) req(IOFF, 1)
	if (item(408)) req(IOFF, 1)
	if (item(78)) req(IOFF, 1)
	if (item(405)) req(IOFF, 1)
}
function logreq(ii, ei,   idx, num, k, eoff) {
	if (!item(ii)) return
	idx = hexval(word(IOFF))
	if (idx < 0 || !item(ei) || ISZ % 20 != 0) return
	num = ISZ / 20; eoff = IOFF
	if (idx >= num) { print "N smem log item " ii " index out of range"; return }
	for (k = 1; k <= 4 && k <= num; k++) req(eoff + 20 * ((idx - k + num) % num), 2)
}
function plan3(   t, nent, n, base, w0, w6, w7, edge, want) {
	if (word(HEAPINIT) != "00000001" || !item(13)) return
	t = IOFF; nent = int(minv(ISZ, 2048) / 32)
	for (n = 0; n < nent; n++) {
		base = t + 32 * n
		w0 = word(base); w6 = word(base + 24); w7 = word(base + 28)
		if (w0 == "" || w6 == "" || w7 == "" || substr(w0, 7, 2) == "00" || w7 == "00000000") continue
		edge = hexval(substr(w6, 7, 2))
		want = (edge >= 15 && edge <= 18) ? 88 : 40
		if (!item(338 + n)) { print "N channel " n " has no fifo item, not read"; continue }
		if (!item(14 + n)) { print "N channel " n " has no info item, not read"; continue }
		if (ISZ != want) { print "N channel " n " info item size " ISZ " not " want ", not read"; continue }
		req(IOFF, ISZ / 4)
	}
	logreq(78, 79); logreq(405, 407)
}
function guard(   a, n, v) {
	if ($1 == "N") { print; return }
	if ($1 != "R" || NF != 3) return
	a = $2; n = $3 + 0; v = hexval(a)
	if (length(a) != 8 || v < 0 || n < 1 || n > 512 || n != int(n) || index("048c", substr(a, 8, 1)) == 0) {
		print "N refused malformed request " a " " $3; return
	}
	if (v >= SMEM && v + 4 * n <= SMEM + SMEMSZ) { print "R " a " " n; return }
	if ((a in REG) && n <= REG[a]) { print "R " a " " n; return }
	print "N refused " a " " n " (not on the list)"
}
function norm_pm(   i, a, v) {
	if ($1 != "PHYSMEM" || $2 != "rd") return
	a = norm8($3)
	if (a == "") return
	v = ""
	for (i = 4; i < NF; i++) if ($i == "=") { v = $(i + 1); break }
	v = (substr(v, 1, 2) == "0x" && length(v) == 10) ? norm8(v) : ""
	if (v == "") print "F " a; else print "W " a " " v
}
function norm_dm(   v) {
	if ($1 != "W" || NF < 2) return
	v = (NF == 3 && (substr($3, 1, 2) == "0x" || substr($3, 1, 2) == "0X")) ? norm8($3) : ""
	if (v == "") print "F " $2; else print "W " $2 " " v
}
function flush() { if (CNT > 0) print LINE; CNT = 0 }
function compact(   v) {
	if ($1 == "F") { flush(); print "MODEMPROBE fail " $2; return }
	if ($1 != "W" || NF != 3) return
	v = hexval($2)
	if (CNT > 0 && (v != LAST + 4 || CNT == 8)) flush()
	if (CNT == 0) LINE = "MODEMPROBE w " $2
	LINE = LINE " " $3; CNT++; LAST = v
}
function selftest() {
	print hex8(SMEM + TOC + 16 * 423) ":" hex8(hexval("0xFFFFFFFF")) ":" norm8("0X0000000B") ":" (hexval("80000000") == SMEM) ":" hexval("zz")
}
BEGIN {
	SMEM = 2147483648; SMEMSZ = 2097152; TOC = 208; HEAPINIT = 192; CNT = 0
	REG["00902040"] = 2; REG["00902340"] = 1; REG["00902c00"] = 1; REG["00902c60"] = 2
	REG["00902c70"] = 1; REG["02000108"] = 1; REG["02000208"] = 1; REG["02000c10"] = 1
	if (locks == 1) REG["01200604"] = 8
	if (mode == "plan1") plan1()
	if (mode == "selftest") selftest()
}
mode == "plan2" || mode == "plan3" { if ($1 == "W" && NF == 3) W[$2] = $3; next }
mode == "guard" { guard(); next }
mode == "expand" { if ($1 == "R") for (i = 0; i < $3; i++) print hex8(hexval($2) + 4 * i); next }
mode == "norm_pm" { norm_pm(); next }
mode == "norm_dm" { norm_dm(); next }
mode == "compact" { compact(); next }
END {
	if (mode == "plan2") plan2()
	if (mode == "plan3") plan3()
	if (mode == "compact") flush()
}
'

awk_run() { awk -v mode="$1" -v locks="$LOCKS" "$AWKPROG"; }

awk_selftest() {
	t=$(awk_run selftest < /dev/null)
	if [ "$t" != "80001b40:ffffffff:0000000b:1:-1" ]; then
		say "MODEMPROBE FAIL awk self-test gave '$t' (expected '80001b40:ffffffff:0000000b:1:-1'); addresses cannot be trusted with this awk, nothing read"
		return 1
	fi
	return 0
}

file_cksum() { cksum < "$Q" 2>/dev/null | awk '{print $1 ":" $2}'; }

# BB10: the binary on the phone must be the one the caller built, and PathTrust must know it.
bb10_pre() {
	if [ ! -f "$Q" ]; then
		say "MODEMPROBE FAIL $Q is missing; copy physmem-read there and run the trust stage"
		return 1
	fi
	if [ -z "$WANT_CKSUM" ]; then
		say "MODEMPROBE FAIL no checksum given; pass BB2DROID_PHYSMEM_CKSUM (see the top of this script)"
		return 1
	fi
	ck=$(file_cksum)
	if [ "$ck" != "$WANT_CKSUM" ]; then
		say "MODEMPROBE FAIL physmem-read cksum=$ck, expected $WANT_CKSUM; not executed, not registered"
		return 1
	fi
	return 0
}

bb10_trusted() {
	"$PT" -t "$Q" > /dev/null 2>&1
	tr_rc=$?
	if [ "$tr_rc" != 0 ]; then
		say "MODEMPROBE FAIL physmem-read is not trusted (query rc=$tr_rc); not executed. Run the trust stage first"
		return 1
	fi
	return 0
}

st_check() {
	say "MODEMPROBE check platform=$PLATFORM"
	awk_selftest && say "MODEMPROBE check awk self-test ok"
	case $PLATFORM in
	bb10)
		if [ -f "$Q" ]; then
			say "MODEMPROBE check $Q present cksum=$(file_cksum)"
			"$PT" -t "$Q" > /dev/null 2>&1
			say "MODEMPROBE check trust query rc=$? (0 = trusted)"
		else
			say "MODEMPROBE check $Q missing"
		fi
		;;
	linux)
		if command -v devmem > /dev/null 2>&1; then
			say "MODEMPROBE check devmem present"
		else
			say "MODEMPROBE check devmem missing"
		fi
		[ -c /dev/mem ] && say "MODEMPROBE check /dev/mem present" || say "MODEMPROBE check /dev/mem missing"
		say "MODEMPROBE check uptime=$(cut -d' ' -f1 /proc/uptime)"
		;;
	*)
		say "MODEMPROBE check unknown system; nothing can be read here"
		return 1
		;;
	esac
	return 0
}

st_trust() {
	[ "$PLATFORM" = bb10 ] || { say "MODEMPROBE FAIL trust is a BB10 stage"; return 1; }
	bb10_pre || return 1
	"$PT" -t "$Q" > /dev/null 2>&1
	if [ $? = 0 ]; then
		say "MODEMPROBE note already trusted, nothing done"
		return 0
	fi
	"$PT" "!$Q" 2>&1 | awk '{ print "MODEMPROBE note pathtrust: " $0 }'
	"$PT" -t "$Q" > /dev/null 2>&1
	r=$?
	say "MODEMPROBE note trust query after registering rc=$r (must be 0)"
	return $r
}

# Reads the requests in PLAN ("R <address> <words>") and prints "W <address> <word>" or
# "F <address>" lines.
read_bb10() {
	say "$PLAN" | awk '$1 == "R" { print $2, $3 }' | while read -r a n; do
		OUT=$("$Q" peek "$a" "$n" < /dev/null 2>&1)
		rc=$?
		say "$OUT" | awk_run norm_pm
		[ "$rc" = 0 ] || say "F $a"
	done
}

read_linux() {
	for a in $(say "$PLAN" | awk_run expand); do
		v=$($DEVMEM "0x$a" 32 2>/dev/null) || v=FAIL
		say "W $a $v"
	done | awk_run norm_dm
}

# round <plan>: checks the plan against the address list, reads it, adds the words to ACC and
# prints them.
round() {
	PLAN=$(say "$1" | awk_run guard)
	say "$PLAN" | awk '$1 == "N" { print "MODEMPROBE note " substr($0, 3) }'
	if [ "$PLATFORM" = bb10 ]; then
		NEW=$(read_bb10)
	else
		NEW=$(read_linux)
	fi
	[ -n "$NEW" ] || return 0
	ACC="$ACC
$NEW"
	say "$NEW" | awk_run compact
}

wait_uptime() {
	say "MODEMPROBE note waiting until uptime $AT s"
	while :; do
		u=$(cut -d. -f1 /proc/uptime)
		[ "$u" -ge "$AT" ] && return 0
		s=$((AT - u))
		[ "$s" -gt 30 ] && s=30
		sleep "$s"
	done
}

st_read() {
	AT=
	LOCKS=0
	while [ $# -gt 0 ]; do
		case $1 in
		--at)
			[ $# -ge 2 ] || { usage; return 1; }
			AT=$2
			shift 2
			;;
		--locks)
			LOCKS=1
			shift
			;;
		*)
			usage
			return 1
			;;
		esac
	done
	case $AT in
	'') ;;
	*[!0-9]*) usage; return 1 ;;
	esac
	awk_selftest || return 1
	case $PLATFORM in
	bb10)
		[ -z "$AT" ] || { say "MODEMPROBE FAIL --at is for the Linux test shell"; return 1; }
		bb10_pre && bb10_trusted || return 1
		READER=physmem-read
		UP=-
		;;
	linux)
		if [ ! -c /dev/mem ]; then
			say "MODEMPROBE FAIL no /dev/mem: this needs the test kernel (q20_android_test_defconfig)"
			return 1
		fi
		command -v devmem > /dev/null 2>&1 || DEVMEM="busybox devmem"
		[ -z "$AT" ] || wait_uptime
		READER=devmem
		UP=$(cut -d' ' -f1 /proc/uptime)
		;;
	*)
		say "MODEMPROBE FAIL unknown system"
		return 1
		;;
	esac
	say "MODEMPROBE begin version=1 platform=$PLATFORM reader=$READER uptime=$UP locks=$LOCKS"
	ACC=
	round "$(awk_run plan1 < /dev/null)"
	round "$(say "$ACC" | awk_run plan2)"
	round "$(say "$ACC" | awk_run plan3)"
	rc=0
	say "$ACC" | awk '$1 == "F" { f = 1 } END { exit f }' || rc=2
	say "MODEMPROBE end rc=$rc"
	return $rc
}

usage() {
	say "usage: sh -s check | trust | read [--at <uptime s>] [--locks]"
}

main() {
	PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/base/bin:$PATH
	export PATH
	LOCKS=0
	stage=${1:-}
	[ $# -gt 0 ] && shift
	case $stage in
	check) st_check ;;
	trust) st_trust ;;
	read) st_read "$@" ;;
	*) usage; return 1 ;;
	esac
}

main "$@" < /dev/null
