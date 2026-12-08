#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Read-only search for the controls of the LED flash and of the two cameras of a BlackBerry
# Classic running stock BB10. It samples every TLMM pin, every PM GPIO and MPP, the PMIC rails
# and flash current sinks the camera research names, the camera, CSI, VFE and GSBI4 clocks and
# the RPM's status, request and acknowledge words, in phases: phone quiet, BB10's torch on, torch
# off, rear viewfinder, front viewfinder, camera closed. camera-finder-diff.py compares the
# phases on the host. Runs on the phone as root.
#
# The guided run reads the operator's answers on standard input, so the script is copied to the
# phone and started from the file:
#
#   ssh <phone> 'mkdir -p /var/rootdata/bb2droid && cat > /var/rootdata/bb2droid/bb10-camera-finder.sh' < tools/camera-probe/bb10-camera-finder.sh
#   ssh <phone> "BB2DROID_CAMERA_PROBE_CKSUM=<sum> sh /var/rootdata/bb2droid/bb10-camera-finder.sh run" | tee camera-run.txt
#
# The other stages also run fed on standard input (options then go after --):
#
#   ssh <phone> "BB2DROID_CAMERA_PROBE_CKSUM=<sum> sh -s sample quiet" < tools/camera-probe/bb10-camera-finder.sh
#
# Options, before the stage:
#   -r <path>   the physmem-read to run. Default /var/addons/bb2droid/data/physmem-read, the boot
#               chooser's copy, which btool registers with PathTrust at every boot while the boot
#               chooser is on. On the phone, a reader run before its trust registration in the
#               same boot was refused ("Operation not permitted") while that copy worked; this
#               script never runs a reader PathTrust does not report as trusted
#   -l <path>   physmem-read's log, written by physmem-read with O_SYNC. Default
#               /var/rootdata/bb2droid/camera-finder.log; its folder must exist
# BB2DROID_CAMERA_PROBE_CKSUM is the checksum of that physmem-read, as printed by
#   cksum < bb10/physmem-read/out/physmem-read | awk '{print $1 ":" $2}'
# Nothing is executed unless the file on the phone has it.
#
# stage
#   check                                reader present, its checksum and trust state, the log
#                                        folder, awk self-test. Reads no hardware
#   run [count=4] [pause=2]              guided: for each phase (quiet, torch-on, torch-off, rear,
#                                        front, closed) prints what to do on the phone, waits for
#                                        Enter (q stops), then takes count samples, pause seconds
#                                        apart. Only from a file (see above)
#   sample <label> [count=4] [pause=2]   count samples (1-60), pause seconds apart (0-10). label
#                                        is one word of a-z, 0-9 and '-' and starts every line;
#                                        the diff knows quiet, torch-on, torch-off, rear, front,
#                                        closed and compares any other label with quiet
#   log                                  BB10's system log (slog2info, no option), only lines that
#                                        name a sensor part or a camera, flash or torch event,
#                                        runs of 8 or more hex digits, MAC-shaped and mail-shaped
#                                        text replaced by '#', the last 200 such lines
#   lastlog                              last 8 lines of the physmem-read log (where a hung run
#                                        stopped)
#
# Each sample is 28 physmem-read runs:
#   tlmm 0 151                 GPIO_CFGn and GPIO_IN_OUTn of every TLMM pin
#   ssbi 150 44, ssbi 050 12   PM GPIO 1-44, MPP 1-12
#   ssbi <a> 1, seven times    regulator controls L11 0x0C2, L12 0x0C4, L16 0x0CC, LVS4 0x066,
#                              LVS5 0x068; flash current sinks FLASH_DRV0 0x049, FLASH_DRV1 0x0FB
#   peek, twelve times         MMSS clock controller (0x04000000): camera clocks 0-2, CSI 0-2,
#                              CSIPHY timer, VFE, the camera AHB and AXI enables, MISC_CC 1-3,
#                              the VFE, VPE and JPEG footswitches, the halt vectors A-J
#   peek, three times          global clock controller (0x00900000): GSBI4 HCLK, GSBI4 QUP MD/NS,
#                              CLK_HALT_CFPB_STATEB
#   peek, three times          RPM status page words 0-31 (0x00108000); request page
#                              (0x00108600) and acknowledge page (0x00108A00) words of resources
#                              117-201, PM8921_S1_0 to PM8921_LVS7
# The list of addresses and where each comes from is in README.md.
#
# Rules
#   - Nothing is written to a register, to RAM or to the PMIC; no pin is driven. Every read goes
#     through the peek, tlmm and ssbi subcommands of physmem-read (read-only mappings; for the
#     PMIC the single "read byte" devctl). Nothing outside the list above is read: no block whose
#     clock may be off (CSIPHY, CSID, ISPIF, VFE, the camera SMMU, GSBI4 itself), no I2C device,
#     no boot area, no modem memory, nothing of the eMMC. TLMM 2 is read like every pin and, like
#     every pin, never written.
#   - A PM GPIO register shows the bank the last writer selected, and selecting another bank is
#     a write: only that bank is decoded. Regulator test registers are not read, so an LDO's
#     range and fine step are unknown: the voltage is given for both fine steps of the normal
#     range.
#   - Files: physmem-read appends to the log; nothing else is written on the phone.
#
# Output: one item per line, CAMFIND <label> sample=<i>/<n> <kind> <id>=<v> key=value ...:
#   tlmm    gpio func dir pull drv oe in out   (physmem-read's own decoded line)
#   pmgpio  gpio raw bank, then the fields of that bank (pm8xxx-gpio.c)
#   mpp     mpp raw type level control (pm8xxx-mpp.c)
#   reg     name type raw, the decoded control byte (pm8xxx-regulator.c)
#   led     name raw level ma control (leds-pm8xxx.c)
#   clk     name, CC/MD/NS values, branch and root enables, source, divider, M/N, halt bits,
#           khz_if_on (clock-8960.c)
#   gate    name raw, the decoded camera bits (clock-8960.c, footswitch-8x60.c)
#   rpm     word name value   (status page word n = MSM_RPM_8960_STATUS_ID n, rpm-8960.h)
#   rpmreq  resource name req ack, the request word decoded (rpm-regulator-8960.c)
# Item lines carry no addresses. Prompts and notes are CAMFIND prompt|note lines. After the last
# sample: CAMFIND VERDICT sample ok (and CAMFIND VERDICT run ok after the last phase). A failed
# read stops the run: the raw physmem-read lines of that run, CAMFIND <label> sample=<i>/<n> FAIL
# physmem-read rc=<rc>, CAMFIND VERDICT sample stopped. After a hang the last line of the log,
# ending in '=', names the address.

D=/var/rootdata/bb2droid
Q=/var/addons/bb2droid/data/physmem-read
LOG=$D/camera-finder.log
PT=/proc/boot/pathtrust
SLOG2="/bin/slog2info /usr/bin/slog2info /proc/boot/slog2info"
WANT_CKSUM=${BB2DROID_CAMERA_PROBE_CKSUM:-}
PHASES="quiet torch-on torch-off rear front closed"
# PMIC: l11 l12 l16 lvs4 lvs5, then flash_drv0 flash_drv1.
REGS="0c2 0c4 0cc 066 068 049 0fb"
# Physical words, <address>:<count>: MMSS clock controller, global clock controller, RPM.
MMCC="04000008:1 04000010:3 04000020:3 04000038:1 04000040:3 04000058:2 04000104:3 04000140:3 04000154:6 04000198:3 040001c8:9 04000220:9"
GCC="00902a20:1 00902a28:2 00902fd0:1"
RPM="00108000:32 001087d4:85 00108bd4:85"

# Hex strings are taken apart digit by digit (a 32-bit awk overflows in int()).
AWKLIB='
function okhex(s,   i, c) {
	if (substr(s, 1, 2) != "0x" || length(s) < 3) return 0
	for (i = 3; i <= length(s); i++) { c = substr(s, i, 1); if (index("0123456789abcdef", c) == 0) return 0 }
	return 1
}
function nib(s, k,   c) {
	s = substr(s, 3)
	if (k >= length(s)) return 0
	c = substr(s, length(s) - k, 1)
	return index("0123456789abcdef", c) - 1
}
function bit(s, b,   d, m) {
	d = nib(s, int(b / 4)); m = b % 4
	if (m == 1) d = int(d / 2)
	if (m == 2) d = int(d / 4)
	if (m == 3) d = int(d / 8)
	return d % 2
}
function bits(s, lo, n,   v, i) {
	v = 0
	for (i = n - 1; i >= 0; i--) v = v * 2 + bit(s, lo + i)
	return v
}
function hexval(s,   v, i) {
	v = 0
	for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1
	return v
}
'

say() { print -r - "$*"; }

# rd <physical address, hex without 0x> <word count>: one physmem-read peek, raw lines appended to RAW.
rd() {
	OUT=$("$Q" -l "$LOG" peek "$1" "$2" 2>&1)
	RC=$?
	RAW="$RAW
$OUT"
	return $RC
}

# tl <first> <last>: physmem-read tlmm.
tl() {
	OUT=$("$Q" -l "$LOG" tlmm "$1" "$2" 2>&1)
	RC=$?
	RAW="$RAW
$OUT"
	return $RC
}

# rs <SSBI address, hex> <count>: PMIC bytes.
rs() {
	OUT=$("$Q" -l "$LOG" ssbi "$1" "$2" 2>&1)
	RC=$?
	RAW="$RAW
$OUT"
	return $RC
}

awk_selftest() {
	t=$(print -r - "PHYSMEM rd 0x04000148 peek = 0xfc00c002" | awk "$AWKLIB"'
		{ v = $6; print okhex(v) bits(v, 24, 8) "/" bits(v, 14, 2) "/" bits(v, 0, 3) ":" hexval("001087d4") ":" bit("0x80000000", 31) }')
	if [ "$t" != "1252/3/2:1083348:1" ]; then
		say "CAMFIND FAIL awk self-test failed: '$t' (expected '1252/3/2:1083348:1'); stopping"
		return 1
	fi
	return 0
}

file_cksum() { cksum < "$Q" 2>/dev/null | awk '{print $1 ":" $2}'; }

# okpath <what> <path>: an absolute path of plain characters.
okpath() {
	case $2 in
	/*) ;;
	*) say "CAMFIND FAIL $1 '$2' refused: an absolute path"; return 1 ;;
	esac
	case $2 in
	*[!A-Za-z0-9/._-]*) say "CAMFIND FAIL $1 '$2' refused: letters, digits, '/', '.', '_' and '-' only"; return 1 ;;
	esac
	return 0
}

pre() {
	awk_selftest || return 1
	if [ ! -f "$Q" ]; then
		say "CAMFIND FAIL $Q is missing. Is the boot chooser installed? Or name the reader with -r"
		return 1
	fi
	if [ ! -d "${LOG%/*}" ]; then
		say "CAMFIND FAIL the log folder ${LOG%/*} is missing. Create it or name another log with -l"
		return 1
	fi
	if [ -z "$WANT_CKSUM" ]; then
		say "CAMFIND FAIL no checksum given. Pass BB2DROID_CAMERA_PROBE_CKSUM with the cksum of the physmem-read on the phone"
		return 1
	fi
	ck=$(file_cksum)
	if [ "$ck" != "$WANT_CKSUM" ]; then
		say "CAMFIND FAIL physmem-read cksum=$ck (expected $WANT_CKSUM). Not the binary you expect; not executed"
		return 1
	fi
	"$PT" -t "$Q" > /dev/null 2>&1
	tr_rc=$?
	if [ $tr_rc != 0 ]; then
		say "CAMFIND FAIL physmem-read is not trusted (query rc=$tr_rc). Not executed. The boot chooser's copy is registered at boot while the boot chooser is on"
		return 1
	fi
	return 0
}

# The label starts every line: one word, so that the host can tell the phases apart.
oklabel() {
	case $1 in
	'' | *[!a-z0-9-]*)
		say "CAMFIND FAIL label '$1' refused: one word of a-z, 0-9 and '-', such as quiet, torch-on or rear"
		return 1 ;;
	esac
	case $1 in
	check | log | lastlog | note | prompt | raw)
		say "CAMFIND FAIL label '$1' refused: the output uses that word for other lines"
		return 1 ;;
	esac
	if [ ${#1} -gt 32 ]; then
		say "CAMFIND FAIL label '$1' refused: 32 characters at most"
		return 1
	fi
	return 0
}

# The output of the physmem-read run that failed, and why the sample stops.
failed() {
	print -r - "$OUT" | awk -v tag="$1" '{ print "CAMFIND " tag " raw " $0 }'
	say "CAMFIND $1 FAIL physmem-read rc=$RC (4 read fault, 2 mapping or /dev/pmic failed, 6 refused)"
	return 1
}

# One sample: every read, then one awk run that prints the decoded lines. Runs in a subshell.
sample_one() {
	RAW=""
	tl 0 151 || { failed "$1"; return 1; }
	rs 150 44 || { failed "$1"; return 1; }
	rs 050 12 || { failed "$1"; return 1; }
	for a in $REGS; do
		rs $a 1 || { failed "$1"; return 1; }
	done
	for x in $MMCC $GCC $RPM; do
		rd ${x%:*} ${x#*:} || { failed "$1"; return 1; }
	done
	print -r - "$RAW" | awk -v tag="$1" -v words="$MMCC $GCC $RPM" "$AWKLIB"'
		$1 == "PHYSMEM" && $2 == "rd" {
			v = "NOVALUE"
			for (i = 4; i < NF; i++) if ($i == "=") { v = $(i + 1); break }
			r[$3] = v
			next
		}
		$1 == "PHYSMEM" && $2 == "tlmm" { t[++nt] = $0; next }
		$1 == "PHYSMEM" && $2 == "ssbi" && substr($3, 1, 2) == "0x" {
			v = "NOVALUE"
			for (i = 4; i < NF; i++) if ($i == "=") { v = $(i + 1); break }
			if (v != "NOVALUE" && $NF != "status=0") v = "SERVER-ERROR"
			p[$3] = v
			next
		}
		function w(a) { return r["0x" a] }
		function pmgpio(n, v,   b, s, x) {
			b = bits(v, 4, 3)
			if (b == 0) { split("vph bb s4 l15 l4 l3 l17 7", x, " "); s = "vin=" x[bits(v, 1, 3) + 1] " mode_enable=" bit(v, 0) }
			else if (b == 1) { split("in in/out out off", x, " "); s = "mode=" x[bits(v, 2, 2) + 1] " buffer=" (bit(v, 1) ? "open-drain" : "cmos") " value=" bit(v, 0) }
			else if (b == 2) { split("up-30uA up-1.5uA up-31.5uA up-1.5uA-30uA down none 6 7", x, " "); s = "pull=" x[bits(v, 1, 3) + 1] }
			else if (b == 3) { split("none high medium low", x, " "); s = "strength=" x[bits(v, 2, 2) + 1] " pin=" (bit(v, 0) ? "disabled" : "enabled") }
			else if (b == 4) { split("normal paired func1 func2 dtest1 dtest2 dtest3 dtest4", x, " "); s = "function=" x[bits(v, 1, 3) + 1] }
			else if (b == 5) s = "int_polarity_not_inverted=" bit(v, 3)
			else s = "fields=undefined"
			print "CAMFIND " tag " pmgpio gpio=" n " raw=" v " bank=" b " " s
		}
		function mpp(n, v,   ty, lv, ct, s, x) {
			ty = bits(v, 5, 3); lv = bits(v, 2, 3); ct = bits(v, 0, 2)
			split("d_input d_output d_bidir a_input a_output sink dtest_sink dtest_output", x, " ")
			s = "type=" x[ty + 1] " level=" lv
			if (ty <= 2 || ty == 7) { split("0 s4 2 l15 l17 5 6 vph", x, " "); s = s " supply=" x[lv + 1] }
			s = s " control=" ct
			if (ty == 0) { split("int dbus1 dbus2 dbus3", x, " "); s = s " input_to=" x[ct + 1] }
			else if (ty == 1) { split("low high mpp inverted-mpp", x, " "); s = s " output=" x[ct + 1] }
			else if (ty == 2) { split("1k open 10k 30k", x, " "); s = s " pullup=" x[ct + 1] }
			else if (ty == 4 || ty == 5) { split("off on mpp-high mpp-low", x, " "); s = s " switch=" x[ct + 1] }
			print "CAMFIND " tag " mpp mpp=" n " raw=" v " " s
		}
		# LDO voltage: vprog is bits 4:0; the fine-step bit is in a test register (not read).
		function reg(name, type, v,   s, vp) {
			vp = bits(v, 0, 5)
			if (type == "vs") s = "enable=" bit(v, 7) " pull_down=" (1 - bit(v, 6)) " mode=" bits(v, 4, 2) " pin_ctrl=" bits(v, 0, 4)
			else {
				s = "enable=" bit(v, 7) " pull_down=" bit(v, 6) " lpm=" bit(v, 5) " vprog=" vp
				if (type == "nldo") s = s " uv=" (750000 + 25000 * vp) "|" (762500 + 25000 * vp)
				else s = s " uv_if_normal_range=" (1500000 + 50000 * vp) "|" (1525000 + 50000 * vp)
			}
			print "CAMFIND " tag " reg name=" name " type=" type " raw=" v " " s
		}
		function led(name, v,   c, x) {
			c = bits(v, 0, 4)
			split("manual dbus1 dbus2 pwm", x, " ")
			print "CAMFIND " tag " led name=" name " raw=" v " level=" bits(v, 4, 4) " ma=" (20 * bits(v, 4, 4)) " control=" (c < 4 ? x[c + 1] : c)
		}
		function src_mm(s) { return s == 0 ? "pxo" : s == 1 ? "pll2" : s == 2 ? "pll8" : s == 4 ? "gnd" : "sel" s }
		function khz_mm(s) { return s == 0 ? 27000 : s == 1 ? 800000 : s == 2 ? 384000 : s == 4 ? 0 : -1 }
		function src_bb(s) { return s == 0 ? "pxo" : s == 3 ? "pll8" : "sel" s }
		function khz_bb(s) { return s == 0 ? 27000 : s == 3 ? 384000 : -1 }
		function rate(k, d, mnd, m, n) {
			if (k < 0) return "unknown"
			k = k / d
			if (mnd) { if (n <= 0) return "unknown"; k = k * m / n }
			return int(k + 0.5)
		}
		# An MMCC clock with an 8-bit M/N counter: M in MD 15:8, N-M inverted in NS n_lsb+7:n_lsb,
		# pre-divider in NS d_lsb+1:d_lsb, source in NS 2:0, M/N enable CC 5, root enable CC 2.
		function mm(cc, md, ns, nlsb, dlsb,   s, d, m, n, e) {
			s = bits(ns, 0, 3); d = bits(ns, dlsb, 2) + 1; m = bits(md, 8, 8); n = m + 255 - bits(ns, nlsb, 8); e = bit(cc, 5)
			return "root=" bit(cc, 2) " mnd=" e " src=" src_mm(s) " div=" d " m=" m " n=" n " khz_if_on=" rate(khz_mm(s), d, e, m, n)
		}
		function clk(name, cc, md, ns, s) {
			print "CAMFIND " tag " clk name=" name " cc=" cc " md=" md " ns=" ns " " s
		}
		END {
			miss = ""
			if (nt != 152) miss = miss " tlmm=" nt "/152"
			for (n = 1; n <= 44; n++) if (!okhex(p[sprintf("0x%03x", 335 + n)])) miss = miss " pmgpio=" n
			for (n = 1; n <= 12; n++) if (!okhex(p[sprintf("0x%03x", 79 + n)])) miss = miss " mpp=" n
			split("0x0c2 0x0c4 0x0cc 0x066 0x068 0x049 0x0fb", ra, " ")
			split("l11 l12 l16 lvs4 lvs5 flash_drv0 flash_drv1", rn, " ")
			split("pldo nldo pldo vs vs led led", rt, " ")
			for (k = 1; k <= 7; k++) if (!okhex(p[ra[k]])) miss = miss " pmic=" rn[k]
			nw = split(words, wl, " ")
			for (k = 1; k <= nw; k++) {
				split(wl[k], ac, ":")
				for (i = 0; i < ac[2] + 0; i++) if (!okhex(r[sprintf("0x%08x", hexval(ac[1]) + 4 * i)])) { miss = miss " word=" ac[1] "+" i; break }
			}
			if (miss != "") { print "CAMFIND " tag " FAIL not read or not understood:" miss; exit 1 }
			for (k = 1; k <= nt; k++) { x = t[k]; sub(/^PHYSMEM tlmm /, "", x); print "CAMFIND " tag " tlmm " x }
			for (n = 1; n <= 44; n++) pmgpio(n, p[sprintf("0x%03x", 335 + n)])
			for (n = 1; n <= 12; n++) mpp(n, p[sprintf("0x%03x", 79 + n)])
			for (k = 1; k <= 5; k++) reg(rn[k], rt[k], p[ra[k]])
			for (k = 6; k <= 7; k++) led(rn[k], p[ra[k]])
			# Halt vectors (1 = the branch is stopped): B 0x1CC, E 0x1D8, F 0x1DC, I 0x1E8.
			hb = w("040001cc"); he = w("040001d8"); hf = w("040001dc"); hi = w("040001e8"); hq = w("00902fd0")
			c = w("04000140"); clk("cam0", c, w("04000144"), w("04000148"), "branch=" bit(c, 0) " " mm(c, w("04000144"), w("04000148"), 24, 14) " halted=" bit(hi, 15))
			c = w("04000154"); clk("cam1", c, w("04000158"), w("0400015c"), "branch=" bit(c, 0) " " mm(c, w("04000158"), w("0400015c"), 24, 14) " halted=" bit(hi, 16))
			c = w("04000220"); clk("cam2", c, w("04000224"), w("04000228"), "branch=" bit(c, 0) " " mm(c, w("04000224"), w("04000228"), 24, 14) " halted=" bit(hi, 31))
			c = w("04000040"); clk("csi0", c, w("04000044"), w("04000048"), "branch=" bit(c, 0) " phy=" bit(c, 8) " " mm(c, w("04000044"), w("04000048"), 24, 14) " halted=" bit(hb, 13) " phy_halted=" bit(hi, 9))
			c = w("04000024"); clk("csi1", c, w("04000028"), w("04000010"), "branch=" bit(c, 0) " phy=" bit(c, 8) " " mm(c, w("04000028"), w("04000010"), 24, 14) " halted=" bit(hb, 14) " phy_halted=" bit(hi, 10))
			c = w("0400022c"); clk("csi2", c, w("04000230"), w("04000234"), "branch=" bit(c, 0) " phy=" bit(c, 8) " " mm(c, w("04000230"), w("04000234"), 24, 14) " halted=" bit(hb, 29) " phy_halted=" bit(hi, 29))
			c = w("04000160"); clk("csiphy_timer", c, w("04000164"), w("04000168"), "timer0=" bit(c, 0) " timer1=" bit(c, 9) " timer2=" bit(c, 11) " " mm(c, w("04000164"), w("04000168"), 24, 14) \
				" timer0_halted=" bit(hi, 17) " timer1_halted=" bit(hi, 18) " timer2_halted=" bit(hi, 30))
			c = w("04000104"); clk("vfe", c, w("04000108"), w("0400010c"), "branch=" bit(c, 0) " csi_vfe=" bit(c, 12) " " mm(c, w("04000108"), w("0400010c"), 16, 10) " halted=" bit(hb, 6) " csi_vfe_halted=" bit(hb, 8))
			# GSBI4 QUP (global clock controller): branch NS 9, root NS 11, M/N enable NS 8, N-M
			# inverted NS 23:16, pre-divider NS 4:3, source NS 2:0, M in MD 23:16.
			md = w("00902a28"); ns = w("00902a2c"); s = bits(ns, 0, 3); d = bits(ns, 3, 2) + 1; m = bits(md, 16, 8); n = m + 255 - bits(ns, 16, 8); e = bit(ns, 8)
			print "CAMFIND " tag " clk name=gsbi4_qup md=" md " ns=" ns " branch=" bit(ns, 9) " root=" bit(ns, 11) " mnd=" e " src=" src_bb(s) " div=" d " m=" m " n=" n \
				" khz_if_on=" rate(khz_bb(s), d, e, m, n) " halted=" bit(hq, 24)
			g = w("04000008"); print "CAMFIND " tag " gate name=mmcc_ahb_en raw=" g " csi_p=" bit(g, 7) " vfe_p=" bit(g, 13) " smmu_p=" bit(g, 15) \
				" csi_p_halted=" bit(hf, 16) " vfe_p_halted=" bit(hf, 14) " smmu_p_halted=" bit(hf, 22)
			print "CAMFIND " tag " gate name=mmcc_ahb_en2 raw=" w("04000038")
			print "CAMFIND " tag " gate name=mmcc_axi_ns raw=" w("04000014")
			g = w("04000018"); print "CAMFIND " tag " gate name=mmcc_maxi_en raw=" g " vfe_axi=" bit(g, 18) " vfe_axi_halted=" bit(he, 0)
			print "CAMFIND " tag " gate name=mmcc_maxi_en2 raw=" w("04000020")
			g = w("04000058"); print "CAMFIND " tag " gate name=misc_cc raw=" g " csi_pix=" bit(g, 26) " csi_pix_sel=" bit(g, 25) " csi_rdi=" bit(g, 13) " csi_rdi_sel=" bit(g, 12)
			print "CAMFIND " tag " gate name=misc_cc2 raw=" w("0400005c")
			g = w("04000238"); print "CAMFIND " tag " gate name=misc_cc3 raw=" g " csi_pix1=" bit(g, 10) " csi_rdi1=" bit(g, 2) " csi_rdi2=" bit(g, 6)
			print "CAMFIND " tag " gate name=vfe_cc2 raw=" w("0400023c")
			split("vfe vpe ijpeg", fn, " "); split("04000198 0400019c 040001a0", fa, " ")
			for (k = 1; k <= 3; k++) { g = w(fa[k]); print "CAMFIND " tag " gate name=" fn[k] "_gfs raw=" g " enable=" bit(g, 8) " clamp=" bit(g, 5) " retention=" bit(g, 9) }
			g = w("00902a20"); print "CAMFIND " tag " gate name=gsbi4_hclk raw=" g " branch=" bit(g, 4) " hw_gating=" bit(g, 6) " halted=" bit(hq, 27)
			split("version_major version_minor version_build supported_resources_0 supported_resources_1 " \
				"supported_resources_2 reserved_supported_resources_0 sequence rpm_ctl cxo_clk pxo_clk " \
				"apps_fabric_clk system_fabric_clk mm_fabric_clk daytona_fabric_clk sfpb_clk cfpb_clk " \
				"mmfpb_clk ebi1_clk apps_fabric_cfg_halt apps_fabric_cfg_clkmod apps_fabric_cfg_ioctl " \
				"apps_fabric_arb sys_fabric_cfg_halt sys_fabric_cfg_clkmod sys_fabric_cfg_ioctl " \
				"system_fabric_arb mmss_fabric_cfg_halt mmss_fabric_cfg_clkmod mmss_fabric_cfg_ioctl " \
				"mm_fabric_arb pm8921_s1_0", wn, " ")
			for (k = 0; k < 32; k++) print "CAMFIND " tag " rpm word=" k " name=" wn[k + 1] " value=" r[sprintf("0x%08x", 1081344 + 4 * k)]
			# Request word = 0x00108600 + 4 * id, acknowledge word = 0x00108A00 + 4 * id.
			for (res = 117; res <= 201; res++) {
				q = r[sprintf("0x%08x", 1082880 + 4 * res)]; a = r[sprintf("0x%08x", 1083904 + 4 * res)]
				if (res <= 132) { k = res - 117; nm = "s" (int(k / 2) + 1) "_" (k % 2) }
				else if (res <= 190) { k = res - 133; nm = "l" (int(k / 2) + 1) "_" (k % 2) }
				else if (res <= 194) { k = res - 191; nm = "clk" (int(k / 2) + 1) "_" (k % 2) }
				else { k = -1; nm = "lvs" (res - 194) }
				s = ""
				if (res <= 190 && k % 2 == 0) s = " uv=" bits(q, 0, 23) " pd=" bit(q, 23) " pc=" bits(q, 24, 4) " pf=" bits(q, 28, 4)
				else if (res <= 190) s = " ip=" bits(q, 0, 10) " ia=" bits(q, 10, 10) " fm=" bits(q, 20, 3)
				else if (194 < res) s = " enable_state=" bit(q, 0) " pd=" bit(q, 1) " pc=" bits(q, 2, 4) " pf=" bits(q, 6, 4) " hpm=" bits(q, 10, 2)
				print "CAMFIND " tag " rpmreq resource=" res " name=" nm " req=" q " ack=" a s
			}
		}'
}

st_sample() {
	L=$1
	K=${2:-4}
	P=${3:-2}
	case $K in '' | *[!0-9]*) K=4 ;; esac
	case $P in '' | *[!0-9]*) P=2 ;; esac
	[ "$K" -ge 1 ] && [ "$K" -le 60 ] || K=4
	[ "$P" -le 10 ] || P=2
	say "CAMFIND note label=$L samples=$K pause=$P: keep the phone as the phase asks while it is sampled"
	i=1
	while [ $i -le $K ]; do
		LINES=$(sample_one "$L sample=$i/$K")
		r=$?
		[ -n "$LINES" ] && print -r - "$LINES"
		if [ $r != 0 ]; then
			say "CAMFIND VERDICT sample stopped at sample $i"
			return 1
		fi
		[ $i -lt $K ] && [ "$P" -gt 0 ] && /usr/bin/sleep "$P"
		i=$((i + 1))
	done
	say "CAMFIND VERDICT sample ok"
	return 0
}

instruct() {
	case $1 in
	quiet) say "CAMFIND prompt quiet: screen on, camera app closed, torch off. Touch nothing while it is sampled" ;;
	torch-on) say "CAMFIND prompt torch-on: turn BB10's torch on (Quick Settings, Flashlight) and leave it on" ;;
	torch-off) say "CAMFIND prompt torch-off: turn the torch off again" ;;
	rear) say "CAMFIND prompt rear: open the Camera app on the rear camera, photo mode, flash off; wait for a moving picture and hold the phone still" ;;
	front) say "CAMFIND prompt front: switch the Camera app to the front camera; wait for a moving picture" ;;
	closed) say "CAMFIND prompt closed: close the Camera app and wait five seconds" ;;
	esac
	say "CAMFIND prompt $1: press Enter when that is done (q and Enter stops the run)"
}

# The answers come on the standard input the script was started with (descriptor 3): only when
# the script itself was read from a file.
st_run() {
	case $0 in
	*/*) [ -f "$0" ] && fromfile=1 ;;
	esac
	if [ "${fromfile:-}" != 1 ]; then
		say "CAMFIND FAIL run reads the answers on standard input: copy the script to the phone and start it from that file, for example sh /var/rootdata/bb2droid/bb10-camera-finder.sh run"
		return 1
	fi
	pre || return 1
	for ph in $PHASES; do
		instruct "$ph"
		if ! read -r ans <&3; then
			say "CAMFIND VERDICT run stopped: no answer before $ph"
			return 1
		fi
		case $ans in
		q | Q) say "CAMFIND VERDICT run stopped by the operator before $ph"; return 1 ;;
		esac
		st_sample "$ph" "${1:-}" "${2:-}" || { say "CAMFIND VERDICT run stopped in $ph"; return 1; }
	done
	say "CAMFIND VERDICT run ok"
	return 0
}

st_check() {
	awk_selftest || return 1
	if [ -f "$Q" ]; then
		say "CAMFIND check physmem-read $Q present cksum=$(file_cksum) expected=${WANT_CKSUM:-none}"
		"$PT" -t "$Q" > /dev/null 2>&1
		say "CAMFIND check trust query rc=$? (0 = trusted)"
	else
		say "CAMFIND check physmem-read missing at $Q"
	fi
	if [ -d "${LOG%/*}" ]; then
		say "CAMFIND check log $LOG (folder present)"
	else
		say "CAMFIND check log folder ${LOG%/*} missing"
	fi
	say "CAMFIND VERDICT check ok"
	return 0
}

# BB10's log, filtered: lines that name a sensor part, or a camera line about the flash, the
# torch, a sensor or a detection, or a flashlight or torch line. Identifier-shaped text is masked.
st_log() {
	sl=""
	for f in $SLOG2; do
		[ -x "$f" ] && { sl=$f; break; }
	done
	if [ -z "$sl" ]; then
		say "CAMFIND FAIL no slog2info in $SLOG2"
		return 1
	fi
	"$sl" 2>&1 | awk '
		{
			part = $0 ~ /3[Hh]7|8835|[Aa]-?2030|[Ss]5[Kk]|[Oo][Vv]88/
			cam = $0 ~ /[Cc][Aa][Mm]/ && $0 ~ /[Ff][Ll][Aa][Ss][Hh]|[Tt][Oo][Rr][Cc][Hh]|[Ss][Ee][Nn][Ss][Oo][Rr]|[Dd][Ee][Tt][Ee][Cc][Tt]/
			lamp = $0 ~ /[Ff][Ll][Aa][Ss][Hh][Ll][Ii][Gg][Hh][Tt]|[Tt][Oo][Rr][Cc][Hh]/
			if (!(part || cam || lamp)) next
			n++; np += part; nc += cam; nl += lamp
			s = $0
			gsub(/[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]/, "#", s)
			gsub(/[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+/, "#", s)
			gsub(/[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]+/, "#", s)
			l[n % 200] = s
		}
		END {
			for (i = n - 199; i <= n; i++) if (0 < i) print "CAMFIND log " l[i % 200]
			print "CAMFIND note log lines=" n + 0 " part=" np + 0 " camera=" nc + 0 " flashlight=" nl + 0 " shown=" (n < 200 ? n + 0 : 200)
		}'
	say "CAMFIND VERDICT log ok"
	return 0
}

st_lastlog() {
	if [ -f "$LOG" ]; then
		awk '{ l[NR % 8] = $0 } END { for (i = NR - 7; i <= NR; i++) if (0 < i) print "CAMFIND lastlog " l[i % 8] }' "$LOG"
	else
		say "CAMFIND lastlog no $LOG"
	fi
	return 0
}

usage() {
	say "usage: sh bb10-camera-finder.sh [-r reader] [-l log] check|run [count] [pause]|sample LABEL [count] [pause]|log|lastlog"
}

main() {
	while :; do
		case ${1:-} in
		-r) [ $# -ge 2 ] && okpath reader "$2" || { usage; return 2; }; Q=$2; shift 2 ;;
		-l) [ $# -ge 2 ] && okpath log "$2" || { usage; return 2; }; LOG=$2; shift 2 ;;
		*) break ;;
		esac
	done
	case ${1:-} in
	check) st_check ;;
	run) st_run "${2:-}" "${3:-}" ;;
	sample) oklabel "${2:-}" && pre && st_sample "$2" "${3:-}" "${4:-}" ;;
	log) st_log ;;
	lastlog) st_lastlog ;;
	*) usage; return 2 ;;
	esac
}

main "$@" 3<&0 < /dev/null
