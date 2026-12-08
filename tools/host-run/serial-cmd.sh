#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Run a shell script on the Android root shell through the watcher and print its output.
#
# usage: serial-cmd.sh <local script file> [timeout s, default 120]
#        serial-cmd.sh -c '<one short command>' [timeout]
#
# The phone's shell (mksh) truncates long input lines: 2000-character lines broke, 900 work.
# So the script is sent as base64 in 900-character pieces, decoded on the phone and run.
# Output between markers is printed without the prompt/echo noise and through filter_log
# (common.sh), because it is usually saved. BB2DROID_SERIAL_RAW=1 prints it unfiltered; use that
# only for output that is consumed at once and not stored (serial-push.sh does, for a checksum).
# Exit status 0 when the end marker came. Otherwise it says on standard error why no answer came,
# in particular whether the watcher reconnected meanwhile, and exits with 1. Nothing is sent
# twice. When the watcher reopens a stalled port while this waits, the timeout starts again once:
# what was sent before the reopen normally runs right after it.
. "$(dirname "$0")/common.sh"
if [ "$1" = "-c" ]; then
	F=$(mktemp); printf '%s\n' "$2" > "$F"; T=${3:-120}; TMPF=$F
else
	F=$1; T=${2:-120}; TMPF=
fi
[ -f "$F" ] || { sed -n '5,18p' "$SELF"; exit 2; }
W=$HOST/watch.out
# Only what the watcher writes after this point counts as news about this command.
L0=0
[ -f "$W" ] && L0=$(($(wc -l < "$W")))
since() { tail -n "+$((L0 + 1))" "$W" 2>/dev/null; }
stalls() { since | grep -c '^.\{11\}STALL: '; }
send() {
	serial_send "$1" "$T" && return 0
	echo "serial-cmd: the watcher did not take a line within $T s: it is not running, or it is waiting for the port (see $W)" >&2
	exit 1
}
TAG=Q$(date +%s)
B64=$(base64 < "$F" | tr -d '\n')
[ -n "$TMPF" ] && rm -f "$TMPF"
send "rm -f /data/local/tmp/$TAG.b64"
i=0
while [ $i -lt ${#B64} ]; do
	send "echo -n '$(printf '%s' "$B64" | cut -c$((i + 1))-$((i + 900)))' >> /data/local/tmp/$TAG.b64"
	i=$((i + 900))
done
send "echo ==$TAG; base64 -d /data/local/tmp/$TAG.b64 > /data/local/tmp/$TAG.sh; sh /data/local/tmp/$TAG.sh; rm -f /data/local/tmp/$TAG.b64 /data/local/tmp/$TAG.sh; echo ==${TAG}END"
end=$(($(date +%s) + T)); again=
until grep -qE "^.{11}==${TAG}END" "$W" 2>/dev/null; do
	now=$(date +%s)
	if [ -z "$again" ] && [ "$(stalls)" -gt 0 ]; then
		again=1; end=$((now + T))
	fi
	[ "$now" -lt "$end" ] || break
	nap 1
done
awk "/^.{11}==$TAG\$/{f=1} f; f && /^.{11}==${TAG}END/{exit}" "$W" | cut -c12- |
	grep -vE '^q20:/ #|^>>>|^:$|^(STALL: |PORT (OPEN|GONE|HANGUP|REPLACED)|port error|open failed)' |
	if [ -n "$BB2DROID_SERIAL_RAW" ]; then cat; else filter_log; fi
grep -qE "^.{11}==${TAG}END" "$W" && exit 0
# No answer: say why, from the watcher's own lines since this command started.
since | awk -v t="$T" -v w="$W" '
	{ ts = substr($0, 2, 8); body = substr($0, 12) }
	body ~ /^STALL: / { n++; stall = ts; isopen = 0; next }
	body ~ /^PORT OPEN / { if (n) { reopened++; open = ts }; isopen = 1; next }
	body ~ /^watch start/ { ended = ""; next }
	body ~ /^watch end/ { ended = ts; next }
	body ~ /^(>>> |PORT |port error|open failed|port did not)/ { next }
	{ last = ts }
	END {
		m = "serial-cmd: no answer within " t " s; "
		if (ended != "")
			m = m "the watcher has ended (at " ended "). Start it again with tools/host-run/watch.sh."
		else if (reopened)
			m = m "the watcher reconnected: nothing came back after a send, so it reopened the port (" reopened " time(s), last at " open (isopen ? "" : "; closed again at " stall) "). It sends nothing twice, so the command may have run in part or in full: check, for example with serial-cmd.sh -c \"echo ALIVE\", before you run it again."
		else if (n)
			m = m "the watcher found the port stalled at " stall " and closed it, and has not opened it again yet: no device node, or the port is busy (see " w ")."
		else if (last != "")
			m = m "the watcher did not reconnect, and the phone was answering (last line at " last "): the command may still be running, and its output will show in " w "."
		else
			m = m "the watcher did not reconnect, and nothing came from the phone since the command was sent. The watcher reopens the port after its stall time (30 s unless set otherwise) without input; is it running?"
		print m
	}' >&2
exit 1
