#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Start the serial watcher for the Android root shell (the first /dev/cu.usbmodem* port, normally
# /dev/cu.usbmodemQ20LINEAGE1). It runs in the background and waits for the port, so you can start
# this before the handoff (also for handoffs started from the boot chooser app). It sends ":" when
# nothing was sent for 20 s, and reopens the port when the phone stops answering (README.md).
#
# usage: watch.sh <log> [lifetime s, default 10900]   (a relative <log> is taken from the repository root)
# Commands: write one line to $HOST/cmd.txt (serial-cmd.sh does it and waits for the answer).
# Output:   $HOST/watch.out (live, raw) and a raw capture in $HOST. When the watcher ends, the
#           capture is filtered (common.sh filter_log) into <log> and the raw file is removed.
# Stop:     pkill -f usb-long-watch.py   (the filtered log is still written)
# env:      BB2DROID_SERIAL_STALL  seconds without input after a send before the watcher reopens
#           the port (default 30; 0 switches this off)
. "$(dirname "$0")/common.sh"
LOG=$1; T=${2:-10900}
[ -n "$LOG" ] || { sed -n '5,16p' "$SELF"; exit 2; }
RAW=$(raw_for "$LOG")
STALL=${BB2DROID_SERIAL_STALL:-30}
case $STALL in ''|*[!0-9]*) echo "BB2DROID_SERIAL_STALL must be a whole number of seconds: $STALL"; exit 2 ;; esac
rm -f "$HOST/cmd.txt"
# The lifetime counts from the moment a port first shows; the watcher finds it again by the same
# pattern at every open.
nohup sh -c 'i=0; while [ $i -lt 3600 ]; do ls /dev/cu.usbmodem* >/dev/null 2>&1 && break; i=$((i+1)); python3 -c "import time; time.sleep(1)"; done; python3 '"'$REPO/$S'"' --glob "/dev/cu.usbmodem*" -o '"'$RAW'"' -c '"'$HOST'"'/cmd.txt -t '"$T"' -p 300 --keepalive 20 --stall '"$STALL"'; '"$(finish_capture "$RAW" "$LOG")" > "$HOST/watch.out" 2>&1 &
echo "watcher: $HOST/watch.out, log $LOG (written when the watcher ends)"
