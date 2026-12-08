# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
# shellcheck shell=sh
#
# Shared settings for the host-side scripts in this folder. Source it, do not run it.
#
#   REPO   repository root (found from the calling script's place); the scripts change to it,
#          so relative paths given as arguments are taken from the repository root
#   HERE   this folder; SELF the calling script (absolute, for usage text)
#   RSSH   program that runs a command as root on the phone under BB10 and passes stdin through
#          (`$RSSH '<command>' < file`). There is no default: set BB2DROID_SSH to your own helper.
#          The scripts that need it call need_ssh first. The loader's upload scripts and the
#          boot chooser's installers read the same variable.
#   HOST   state folder for the serial watcher: cmd.txt, watch.out, raw captures.
#          Default tools/host-run/out/state (git-ignored). Override with BB2DROID_HOST_DIR.
#   K, D   kernel folder and loader folder; S is the serial watcher.
#
# Captures: everything the watcher reads from the phone is raw and stays inside $HOST. A file
# written anywhere else goes through filter_log first (see below), so that a log which is shared
# later cannot carry typed passwords or network identifiers.
#
# Wait helper: a plain `sleep` is not available in every host shell setup, so we sleep through
# python3. serial_send passes one line to the serial watcher (serial-cmd.sh, serial-push.sh).

REPO=$(cd "$(dirname "$0")/../.." && pwd)
HERE=$REPO/tools/host-run
SELF=$HERE/$(basename "$0")
cd "$REPO" || exit 1
# Docker Desktop on macOS keeps its command-line tools here; harmless elsewhere.
export PATH="/Applications/Docker.app/Contents/Resources/bin:$PATH"
RSSH=${BB2DROID_SSH:-}
K=kernel/msm8960
D=bb10/loader
S=tools/serial/usb-long-watch.py
HOST=${BB2DROID_HOST_DIR:-$REPO/tools/host-run/out/state}
mkdir -p "$HOST"

nap() { python3 -c "import time; time.sleep($1)"; }

# Hand one line to the serial watcher: serial_send <line> [limit s, default 120].
# Waits until the watcher has taken the previous line, then puts the new one in $HOST/cmd.txt in
# one step (written under another name, then hard-linked), so the watcher never reads it half
# written and no other writer replaces it. Returns 1 when the file was not free within the limit:
# the watcher is not running, or it is waiting for the port.
serial_send() {
	_ss_tmp=$HOST/cmd.txt.$$
	printf '%s\n' "$1" > "$_ss_tmp" || return 1
	_ss_end=$(($(date +%s) + ${2:-120}))
	until ln "$_ss_tmp" "$HOST/cmd.txt" 2>/dev/null; do
		if [ "$(date +%s)" -ge "$_ss_end" ]; then
			rm -f "$_ss_tmp"
			return 1
		fi
		nap 0.15
	done
	rm -f "$_ss_tmp"
	nap 0.9
}

need_ssh() {
	[ -n "$RSSH" ] && [ -x "$RSSH" ] && return 0
	echo "BB2DROID_SSH is not set or not executable. Point it at a program that runs" >&2
	echo "its first argument as a root shell command on the phone (BB10) and forwards stdin." >&2
	exit 1
}

# Wait for BB10's SSH (after a reboot the phone must be unlocked before root access works).
wait_ssh() {
	n=${1:-120}
	i=0
	while [ $i -lt "$n" ]; do
		"$RSSH" 'echo up' </dev/null 2>/dev/null | grep -q up && return 0
		nap 6; i=$((i + 1))
	done
	return 1
}

# Filter a captured log (file argument, or standard input) before it leaves $HOST: MAC and IP
# addresses are masked; lines naming Wi-Fi networks or accounts are dropped; every key, touch
# and trackpad event line is dropped (they can hold typed passwords), as are the base64 lines
# and keepalives the watcher itself sends.
filter_log() {
	if [ $# -gt 0 ]; then cat "$1"; else cat; fi |
	sed -E 's/([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}/<MAC>/g; s/([0-9]{1,3}\.){3}[0-9]{1,3}/<IP>/g' |
	grep -viE 'ssid|bssid|psk|@gmail|account \{name' |
	grep -vE "kbd:? key [0-9]+|kbd rows|special (key )?[a-z]+ (down|up)|touch: finger|touch report|touch: report|column 7|echo -n '" |
	grep -vE '^\[[0-9:]+\] (>>> )?:$|q20:/ # :$'
}

# Name of the raw capture kept in $HOST for a log the user asked for.
raw_for() { echo "$HOST/$(basename "$1").raw"; }

# Shell text, for a background `sh -c`, that turns the raw capture $1 into the filtered log $2
# and removes the raw file. Run after the watcher exits.
finish_capture() {
	echo "sh '$HERE/filter-log.sh' '$1' > '$2' && rm -f '$1'"
}
