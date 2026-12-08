#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of bb10-camera-finder.sh and camera-finder-diff.py. Does not contact a phone.
#
#   sh tools/camera-probe/hosttest/run.sh
#
#   1. Static checks of the finder: syntax (sh, ksh), no write of any kind (physmem-read only
#      peek/tlmm/ssbi with the log, no --risky, no redirection into a file, slog2info without an
#      option), no command the BB10 shell lacks, no awk extension, the exact read list, the boot
#      chooser's reader as the default. The diff must parse and use the standard library only.
#   2. A copy of the finder with only its paths changed, under ksh with fake-physmem-read.py:
#      refusals (no checksum, wrong checksum, untrusted, missing reader, bad label, bad option,
#      missing log folder: nothing read), the -r and -l options, decoding of planted values, the
#      access record (only the listed registers, 28 physmem-read runs per sample, in the listed
#      order), a read fault, replies short of a pin or a word, lastlog, the guided run (six
#      phases, stop on q, stop at the end of the answers, refused when fed on standard input),
#      the log stage (filter, masking, the 200-line cap).
#   3. End to end: the guided run against one map per phase with planted followers (TLMM 3 and
#      FLASH_DRV0 with the torch; TLMM 5, L12, camera clock 0, CSI 0 and the L12 RPM words with
#      the rear camera; TLMM 4, camera clock 1 and CSI 1 with the front camera; TLMM 22 and 78,
#      L16, the CSIPHY timer, the VFE, its footswitch, GSBI4 and the multimedia fabric word with
#      both) and planted noise (TLMM 33, the RPM sequence word), plus an extra phase. The diff
#      must list exactly those, set the cameras side by side, flag the noise and refuse input it
#      does not know without a traceback.
# Output goes to tools/camera-probe/out/work/hosttest/. Limit: the host's ksh and awk are not the
# phone's QNX sh and awk.

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
CF=$TOP/bb10-camera-finder.sh
DF=$TOP/camera-finder-diff.py
W=$TOP/out/work/hosttest
fails=0
passes=0

ok() { echo "ok   $1"; passes=$((passes + 1)); }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
has() { grep -qF -- "$2" "$1"; }

unset BB2DROID_CAMERA_PROBE_CKSUM CAMPROBE_FAKE_FAULT CAMPROBE_FAKE_PHASES CAMPROBE_FAKE_PER_PHASE
[ -n "$W" ] && rm -rf "$W"
mkdir -p "$W/phone/bin" "$W/phone/run" "$W/phone/addons" "$W/phone/other" "$W/phone/logs"

# ---------- 1. static checks ----------
check "finder: sh -n" "sh -n '$CF'"
check "finder: ksh -n" "ksh -n '$CF'"
check "finder: ends with main \"\$@\" 3<&0 < /dev/null" "[ \"\$(grep -v '^[[:space:]]*\$' '$CF' | tail -1)\" = 'main \"\$@\" 3<&0 < /dev/null' ]"
BODY=$W/finder.body
grep -v '^[[:space:]]*#' "$CF" > "$BODY"
missing=$(grep -nwE 'printf|head|tr|uniq|paste|id|strings|xargs|find|od|tee|diff|sed|cut|tail|grep|local|echo|seq|bc|expr|wc|sort|rmdir' "$BODY" | grep -v 'sprintf' || true)
check "finder: uses no command the BB10 shell lacks" "[ -z \"\$missing\" ]"
[ -n "$missing" ] && echo "$missing"
check "finder: sleep only as /usr/bin/sleep" "! grep -nE '(^|[^/])sleep ' '$BODY' | grep -q ."
check "finder: no awk extension (strtonum, gensub, tolower, ...)" "! grep -nE 'strtonum|gensub|systime|toupper|tolower|asort' '$BODY' | grep -q ."
writes=$(grep -nE '>' "$BODY" | awk '{
    line = $0
    gsub(/2>&1/, "", line); gsub(/2> ?\/dev\/null/, "", line); gsub(/> ?\/dev\/null/, "", line); gsub(/>=/, "", line)
    if (line ~ />/) print $0 }')
check "finder: no redirection into a file" "[ -z \"\$writes\" ]"
[ -n "$writes" ] && echo "$writes"
check "finder: no rm, mv, cp, dd, chmod, mkdir, touch, mount, kill, slay, reboot" \
    "! grep -nwE 'rm|mv|cp|dd|chmod|chown|mkdir|touch|mount|kill|slay|reboot|shutdown|i2cset|devmem' '$BODY' | grep -q ."
calls=$(grep -c '"\$Q" -l "\$LOG"' "$BODY")
good=$(grep -cE '\$\("\$Q" -l "\$LOG" (peek "\$1" "\$2"|tlmm "\$1" "\$2"|ssbi "\$1" "\$2") 2>&1\)' "$BODY")
check "finder: physmem-read runs in 3 places, peek, tlmm and ssbi only, always with the log" "[ \"\$calls\" = 3 ] && [ \"\$good\" = 3 ]"
other=$(grep -n '"\$Q"' "$BODY" | grep -vE '"\$Q" -l "\$LOG"|cksum < "\$Q"|-f "\$Q"|"\$PT" -t "\$Q"' || true)
check "finder: no other line executes physmem-read" "[ -z \"\$other\" ]"
check "finder: pathtrust is only queried" "[ \"\$(grep -c '\"\$PT\"' '$BODY')\" = \"\$(grep -c '\"\$PT\" -t \"\$Q\"' '$BODY')\" ]"
check "finder: no --risky" "! grep -n -- '--risky' '$BODY' | grep -q ."
check "finder: slog2info runs in one place, without an option" \
    "[ \"\$(grep -c '\"\$sl\"' '$BODY')\" = 2 ] && grep -qE '^[[:space:]]+\"\\\$sl\" 2>&1 \\| awk .\$' '$BODY' && grep -qx 'SLOG2=\"/bin/slog2info /usr/bin/slog2info /proc/boot/slog2info\"' '$BODY'"
check "finder: the SLIMbus block 0x2808xxxx is not named" "! grep -niE '2808[0-9a-f]{4}' '$BODY' | grep -q ."
check "finder: the default reader is the boot chooser's copy" "grep -qx 'Q=/var/addons/bb2droid/data/physmem-read' '$BODY'"
reads=$(grep -E '^[[:space:]]+(tl|rs|rd) [0-9$]' "$BODY" | awk '{ printf "%s %s %s;", $1, $2, $3 }')
check "finder: reads are tlmm 0-151, ssbi 150x44, 050x12, REGS one by one, peeks of MMCC, GCC, RPM" \
    "[ \"\$reads\" = 'tl 0 151;rs 150 44;rs 050 12;rs \$a 1;rd \${x%:*} \${x#*:};' ]"
check "finder: REGS are L11, L12, L16, LVS4, LVS5, FLASH_DRV0, FLASH_DRV1" "grep -qx 'REGS=\"0c2 0c4 0cc 066 068 049 0fb\"' '$BODY'"
check "finder: MMCC words are the camera, CSI, VFE, gate, footswitch and halt registers" \
    "grep -qx 'MMCC=\"04000008:1 04000010:3 04000020:3 04000038:1 04000040:3 04000058:2 04000104:3 04000140:3 04000154:6 04000198:3 040001c8:9 04000220:9\"' '$BODY'"
check "finder: GCC words are GSBI4 HCLK, QUP MD/NS, CFPB halt B" "grep -qx 'GCC=\"00902a20:1 00902a28:2 00902fd0:1\"' '$BODY'"
check "finder: RPM words are status 0-31, request and acknowledge of resources 117-201" \
    "grep -qx 'RPM=\"00108000:32 001087d4:85 00108bd4:85\"' '$BODY'"
check "finder: the peeks loop over MMCC, GCC and RPM only" "grep -qE '^[[:space:]]+for x in \\\$MMCC \\\$GCC \\\$RPM; do\$' '$BODY'"
check "diff: parses as Python 3" "python3 -I -c 'import ast, sys; ast.parse(open(sys.argv[1]).read())' '$DF'"
imports=$(grep -E '^(import|from) ' "$DF" | awk '{ print $2 }' | sort -u | awk '{ printf "%s ", $0 }')
check "diff: standard library only (argparse collections json re sys)" "[ \"\$imports\" = 'argparse collections json re sys ' ]"

# ---------- 2. the finder against the fake ----------
FB=$W/phone
S=$FB/script.sh
sed -e "s#^D=/var/rootdata/bb2droid\$#D=$FB/run#" -e "s#^Q=/var/addons/bb2droid/data/physmem-read\$#Q=$FB/addons/physmem-read#" \
    -e "s#^PT=/proc/boot/pathtrust\$#PT=$FB/bin/pathtrust#" -e "s#^SLOG2=.*\$#SLOG2=\"$FB/bin/no-slog2info $FB/bin/slog2info\"#" \
    -e 's#/usr/bin/sleep#sleep#' "$CF" > "$S"
check "finder: test copy differs in the paths only" \
    "[ \"\$(diff '$CF' '$S' | grep -c '^>')\" = \"\$(grep -cE '^D=|^Q=|^PT=|^SLOG2=|/usr/bin/sleep' '$CF')\" ]"
cat > "$FB/addons/physmem-read" <<EOF
#!/bin/sh
exec python3 -I "$HERE/fake-physmem-read.py" "\$@"
EOF
cat > "$FB/other/reader" <<EOF
#!/bin/sh
echo run >> "$FB/other/used"
exec python3 -I "$HERE/fake-physmem-read.py" "\$@"
EOF
cat > "$FB/bin/pathtrust" <<EOF
#!/bin/sh
echo "\$*" >> "$FB/pt.log"
[ "\$1" = "-t" ] && [ -f "$FB/trusted" ] && exit 0
exit 1
EOF
chmod +x "$FB/addons/physmem-read" "$FB/other/reader" "$FB/bin/pathtrust"
FSUM=$(cksum < "$FB/addons/physmem-read" | awk '{print $1 ":" $2}')
OSUM=$(cksum < "$FB/other/reader" | awk '{print $1 ":" $2}')
MMCC=$(awk -F'"' '/^MMCC=/ { print $2 }' "$CF")
GCC=$(awk -F'"' '/^GCC=/ { print $2 }' "$CF")
RPM=$(awk -F'"' '/^RPM=/ { print $2 }' "$CF")

# genmap <phase>: every register the finder reads, as the phone would show it in that phase.
# Torch: TLMM 3 driven high, FLASH_DRV0 at level 5. Rear: TLMM 5 in function 1, L12 on, camera
# clock 0 at 24 MHz, CSI 0, the L12 request words. Front: TLMM 4 in function 1, camera clock 1,
# CSI 1. Both: TLMM 22 and 78 high, L16 on, the CSIPHY timer, the VFE and its footswitch, the
# camera AHB and AXI gates, GSBI4 at 24 MHz, the L16 request words, the fabric clock word.
# The L12 current request is left set after the rear camera (it stays). Noise: TLMM 33 toggles,
# RPM word 7 counts. video-light: TLMM 3 high and FLASH_DRV0 at level 3.
genmap() {
    awk -v role="$1" -v words="$MMCC $GCC $RPM" '
    function hv(s,   v, i) { v = 0; for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1; return v }
    BEGIN {
        n = split(words, wl, " ")
        for (k = 1; k <= n; k++) { split(wl[k], ac, ":"); for (i = 0; i < ac[2] + 0; i++) m[sprintf("%08x", hv(ac[1]) + 4 * i)] = "00000000" }
        rear = role == "rear"; front = role == "front"; cam = rear || front
        for (w = 0; w < 32; w++) m[sprintf("%08x", 1081344 + 4 * w)] = sprintf("%08x", 4096 + w)
        m["0010801c"] = "00000010 00000012 00000014"
        m["00108034"] = cam ? "00025800" : "00012c00"
        if (rear) {
            m["04000140"] = "000000a5"; m["04000144"] = "000001fb"; m["04000148"] = "fc00c002"
            m["04000040"] = "000001a5"; m["04000044"] = "000002f6"; m["04000048"] = "f8000002"
            m["04000160"] = "000000a5"
        }
        if (front) {
            m["04000154"] = "000000a5"; m["04000158"] = "000001fb"; m["0400015c"] = "fc00c002"
            m["04000024"] = "000001a5"; m["04000028"] = "000002f6"; m["04000010"] = "f8000002"
            m["04000160"] = "000002a4"
        }
        if (cam) {
            m["04000164"] = "000002f6"; m["04000168"] = "f8000002"
            m["04000104"] = "000010a5"; m["04000108"] = "000001fa"; m["0400010c"] = "00fb0002"
            m["04000018"] = "00040000"; m["04000198"] = "00000100"; m["00902a20"] = "00000010"
        } else {
            m["04000198"] = "00000020"; m["00902a20"] = "00000040"
        }
        m["04000008"] = cam ? "0000a480" : "00000400"
        m["00902a28"] = "000100fb"; m["00902a2c"] = cam ? "00fc0b5b" : "00fc015b"
        m["040001e8"] = rear ? "00010000" : front ? "00008000" : "00018000"
        rq[155] = rear ? sprintf("%08x", 1250000) : "00000000"
        rq[156] = (cam || role == "closed") ? "00000096" : "00000000"
        rq[163] = cam ? sprintf("%08x", 2825000) : "00000000"
        rq[164] = cam ? "0000012c" : "00000000"
        rq[198] = "00000001"
        for (r in rq) { m[sprintf("%08x", 1082880 + 4 * r)] = rq[r]; m[sprintf("%08x", 1083904 + 4 * r)] = rq[r] }
        for (a in m) print "mmio " a " " m[a]
        for (g = 0; g < 152; g++) {
            cfg = "00000001"; io = "00000000"
            if (g == 2) { cfg = "00000200"; io = "00000003" }
            if (g == 20 || g == 21) cfg = "00000204"
            if (g == 3 && (role == "torch-on" || role == "video-light")) { cfg = "00000200"; io = "00000003" }
            if (g == 4 && front) cfg = "00000004"
            if (g == 5 && rear) cfg = "00000004"
            if (g == 22 || g == 78) { cfg = "00000200"; io = cam ? "00000003" : "00000000" }
            if (g == 33) io = "00000000 00000001"
            printf "mmio %08x %s\nmmio %08x %s\n", 8392704 + 16 * g, cfg, 8392708 + 16 * g, io
        }
        for (g = 1; g <= 44; g++) printf "ssbi %03x %s\n", 335 + g, (g == 10 ? "19" : "b4")
        for (g = 1; g <= 12; g++) printf "ssbi %03x 00\n", 79 + g
        printf "ssbi 0c2 5a\nssbi 0c4 %s\nssbi 0cc %s\nssbi 066 80\nssbi 068 00\nssbi 0fb 00\n", (rear ? "d4" : "54"), (cam ? "fa" : "7a")
        printf "ssbi 049 %s\n", (role == "torch-on" ? "50" : role == "video-light" ? "30" : "00")
    }'
}
for ph in quiet torch-on torch-off rear front closed video-light; do genmap $ph > "$W/map-$ph.txt"; done
MQ=$W/map-quiet.txt

runf() {    # runf <map> <access file> <output file> <args...>
    m=$1; a=$2; o=$3
    shift 3
    : > "$a"
    CAMPROBE_FAKE_MAP=$m CAMPROBE_FAKE_ACCESS=$a ksh "$S" "$@" > "$o" 2>&1 < /dev/null
}

runf "$MQ" "$W/nosum.acc" "$W/nosum.out" sample quiet 2 0
check "finder: refuses without a checksum and runs nothing" "has '$W/nosum.out' 'CAMFIND FAIL no checksum given' && [ ! -s '$W/nosum.acc' ]"
BB2DROID_CAMERA_PROBE_CKSUM=1:2 runf "$MQ" "$W/badsum.acc" "$W/badsum.out" sample quiet 2 0
check "finder: refuses a wrong checksum and runs nothing" "has '$W/badsum.out' 'Not the binary you expect' && [ ! -s '$W/badsum.acc' ]"
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/untrusted.acc" "$W/untrusted.out" sample quiet 2 0
check "finder: refuses an untrusted physmem-read and runs nothing" \
    "has '$W/untrusted.out' 'is not trusted' && [ ! -s '$W/untrusted.acc' ] && grep -qx -- '-t $FB/addons/physmem-read' '$FB/pt.log'"
: > "$FB/trusted"
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/noreader.acc" "$W/noreader.out" -r "$FB/none/physmem-read" sample quiet 2 0
check "finder: refuses a reader that is not there and runs nothing" "has '$W/noreader.out' 'none/physmem-read is missing' && [ ! -s '$W/noreader.acc' ]"
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/label.acc" "$W/label.out" sample 'Quiet;x' 2 0
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/nolabel.acc" "$W/nolabel.out" sample
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/loglabel.acc" "$W/loglabel.out" sample log 2 0
check "finder: refuses a bad, missing or reserved label and runs nothing" \
    "has '$W/label.out' \"label 'Quiet;x' refused\" && has '$W/nolabel.out' \"label '' refused\" && has '$W/loglabel.out' \"label 'log' refused\" && [ ! -s '$W/label.acc' ] && [ ! -s '$W/nolabel.acc' ] && [ ! -s '$W/loglabel.acc' ]"
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/relr.acc" "$W/relr.out" -r addons/physmem-read sample quiet 2 0
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/nor.acc" "$W/nor.out" -r
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/odd.acc" "$W/odd.out" -l "$FB/run/a b.log" sample quiet 2 0
check "finder: refuses a relative or odd path and a missing option value, prints the usage, runs nothing" \
    "has '$W/relr.out' 'refused: an absolute path' && has '$W/relr.out' 'usage:' && has '$W/nor.out' 'usage:' && has '$W/odd.out' 'refused: letters' && [ ! -s '$W/relr.acc' ] && [ ! -s '$W/nor.acc' ] && [ ! -s '$W/odd.acc' ]"
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/nolog.acc" "$W/nolog.out" -l "$FB/nofolder/x.log" sample quiet 2 0
check "finder: refuses a log whose folder is missing and runs nothing" "has '$W/nolog.out' 'nofolder is missing' && [ ! -s '$W/nolog.acc' ]"
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/check.acc" "$W/check.out" check
check "finder: check stage reads no hardware" \
    "has '$W/check.out' 'CAMFIND VERDICT check ok' && has '$W/check.out' 'trust query rc=0' && has '$W/check.out' '(folder present)' && has '$W/check.out' 'addons/physmem-read present' && [ ! -s '$W/check.acc' ]"
runf "$MQ" "$W/usage.acc" "$W/usage.out" frobnicate
check "finder: unknown stage prints the usage" "has '$W/usage.out' 'usage:' && [ ! -s '$W/usage.acc' ]"

BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/quiet.acc" "$W/quiet.txt" sample quiet 3 0
O=$W/quiet.txt
check "finder: three samples and the verdict" "has '$O' 'CAMFIND VERDICT sample ok' && has '$O' 'CAMFIND note label=quiet samples=3 pause=0' && [ \"\$(grep -c ' rpmreq resource=201 ' '$O')\" = 3 ]"
per=$(awk '$3 == "sample=2/3" { n[$4]++ } END { printf "tlmm=%d pmgpio=%d mpp=%d reg=%d led=%d clk=%d gate=%d rpm=%d rpmreq=%d", n["tlmm"], n["pmgpio"], n["mpp"], n["reg"], n["led"], n["clk"], n["gate"], n["rpm"], n["rpmreq"] }' "$O")
check "finder: per sample 152 TLMM, 44 PM GPIO, 12 MPP, 5 rails, 2 flash sinks, 9 clocks, 13 gates, 32 RPM status, 85 RPM request lines" \
    "[ \"\$per\" = 'tlmm=152 pmgpio=44 mpp=12 reg=5 led=2 clk=9 gate=13 rpm=32 rpmreq=85' ]"
check "finder: every line is CAMFIND" "! grep -v '^CAMFIND ' '$O' | grep -q ."
hexes=$(grep ' sample=' "$O" | awk '{ for (i = 4; i <= NF; i++) if (index($i, "0x") && $i !~ /^(raw|value|cc|md|ns|req|ack)=0x[0-9a-f]+$/) print $i }')
check "finder: no address in the item lines (hex only as a register value)" "[ -z \"\$hexes\" ]"
check "finder: quiet rails, flash sinks, TLMM decoded" \
    "has '$O' 'quiet sample=1/3 reg name=l12 type=nldo raw=0x54 enable=0 pull_down=1 lpm=0 vprog=20 uv=1250000|1262500' && has '$O' 'quiet sample=1/3 reg name=l16 type=pldo raw=0x7a enable=0 pull_down=1 lpm=1 vprog=26 uv_if_normal_range=2800000|2825000' && has '$O' 'quiet sample=1/3 reg name=lvs4 type=vs raw=0x80 enable=1 pull_down=1 mode=0 pin_ctrl=0' && has '$O' 'quiet sample=1/3 led name=flash_drv0 raw=0x00 level=0 ma=0 control=manual' && has '$O' 'quiet sample=1/3 tlmm gpio=3 func=0 dir=in pull=down drv=2mA oe=0 in=0 out=0'"
check "finder: RPM status words named, request words decoded" \
    "has '$O' 'quiet sample=1/3 rpm word=13 name=mm_fabric_clk value=0x00012c00' && has '$O' 'quiet sample=2/3 rpm word=7 name=sequence value=0x00000012' && has '$O' 'quiet sample=1/3 rpmreq resource=198 name=lvs4 req=0x00000001 ack=0x00000001 enable_state=1 pd=0 pc=0 pf=0 hpm=0' && has '$O' 'quiet sample=1/3 rpmreq resource=117 name=s1_0 req=0x00000000' && has '$O' 'quiet sample=1/3 rpmreq resource=191 name=clk1_0 req=0x00000000 ack=0x00000000' && has '$O' 'quiet sample=1/3 rpmreq resource=190 name=l29_1 req='"
A=$W/quiet.acc
check "finder: physmem-read only with -l and peek, tlmm or ssbi" "! grep '^CALL' '$A' | grep -vE '^CALL -l (peek|tlmm|ssbi) ' | grep -q ."
check "finder: 28 physmem-read runs per sample" "[ \"\$(grep -c '^CALL' '$A')\" = 84 ]"
order=$(grep '^CALL' "$A" | awk 'NR <= 28 { sub(/^CALL -l /, ""); printf "%s;", $0 }')
check "finder: one sample reads TLMM, PM GPIO, MPP, the PMIC rails and sinks, MMCC, GCC and RPM in that order" \
    "[ \"\$order\" = 'tlmm 0 151;ssbi 150 44;ssbi 050 12;ssbi 0c2 1;ssbi 0c4 1;ssbi 0cc 1;ssbi 066 1;ssbi 068 1;ssbi 049 1;ssbi 0fb 1;peek 04000008 1;peek 04000010 3;peek 04000020 3;peek 04000038 1;peek 04000040 3;peek 04000058 2;peek 04000104 3;peek 04000140 3;peek 04000154 6;peek 04000198 3;peek 040001c8 9;peek 04000220 9;peek 00902a20 1;peek 00902a28 2;peek 00902fd0 1;peek 00108000 32;peek 001087d4 85;peek 00108bd4 85;' ]"
check "finder: nothing outside the map, nothing refused, nothing in 0x2808xxxx" "! grep -qE '^UNLISTED|^OTHER|^REFUSED|^BADCOUNT|^MMIO 0x2808' '$A'"
awk -v words="$MMCC $GCC $RPM" '
    function hv(s,   v, i) { v = 0; for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1; return v }
    BEGIN { for (g = 0; g < 152; g++) printf "0x%08x\n0x%08x\n", 8392704 + 16 * g, 8392708 + 16 * g
        n = split(words, wl, " ")
        for (k = 1; k <= n; k++) { split(wl[k], ac, ":"); for (i = 0; i < ac[2] + 0; i++) printf "0x%08x\n", hv(ac[1]) + 4 * i } }' | sort > "$W/want-mmio.txt"
awk 'BEGIN { for (n = 0; n < 44; n++) printf "0x%03x\n", 336 + n; for (n = 0; n < 12; n++) printf "0x%03x\n", 80 + n
    print "0x0c2"; print "0x0c4"; print "0x0cc"; print "0x066"; print "0x068"; print "0x049"; print "0x0fb" }' | sort > "$W/want-ssbi.txt"
awk '$1 == "MMIO" { print $2 }' "$A" | sort -u > "$W/got-mmio.txt"
awk '$1 == "SSBI" { print $2 }' "$A" | sort -u > "$W/got-ssbi.txt"
check "finder: memory read is exactly TLMM 0-151 and the listed MMCC, GCC and RPM words (556 words)" \
    "cmp -s '$W/want-mmio.txt' '$W/got-mmio.txt' && [ \"\$(wc -l < '$W/got-mmio.txt' | awk '{print \$1}')\" = 556 ]"
check "finder: PMIC read is exactly PM GPIO 1-44, MPP 1-12, the five rails and the two flash sinks" "cmp -s '$W/want-ssbi.txt' '$W/got-ssbi.txt'"
check "finder: the RPM words lie in the RPM page and the clock words in MMCC and GCC" \
    "! awk '{ a = \$1 } a !~ /^0x00801/ && a !~ /^0x04000[0-2]/ && a !~ /^0x00902[af]/ && a !~ /^0x00108[0-9a-f]/ { print }' '$W/got-mmio.txt' | grep -q ."
check "finder: physmem-read logged to the default log" "grep -q '^PHYSMEM rd 0x00108bd4 peek =' '$FB/run/camera-finder.log'"

CAMPROBE_FAKE_FAULT=04000148 BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$MQ" "$W/fault.acc" "$W/fault.txt" sample closed 3 0
check "finder: a read fault stops the run at sample 1 with the raw lines" \
    "has '$W/fault.txt' 'CAMFIND closed sample=1/3 FAIL physmem-read rc=4' && has '$W/fault.txt' 'CAMFIND closed sample=1/3 raw PHYSMEM FAULT' && has '$W/fault.txt' 'CAMFIND VERDICT sample stopped at sample 1' && ! has '$W/fault.txt' 'sample=2/3' && ! has '$W/fault.txt' 'sample=1/3 tlmm '"
check "finder: a fault in a camera clock word runs nothing after it" "[ \"\$(grep -c '^CALL' '$W/fault.acc')\" = 18 ] && [ \"\$(grep '^CALL' '$W/fault.acc' | tail -1)\" = 'CALL -l peek 04000140 3' ]"
# A shell may keep a variable set for one function call (VAR=x f) after the call returns.
unset CAMPROBE_FAKE_FAULT
runf "$MQ" "$W/lastlog.acc" "$W/lastlog.out" lastlog
check "finder: lastlog shows the end of the log" \
    "[ \"\$(grep -c '^CAMFIND lastlog ' '$W/lastlog.out')\" = 8 ] && [ \"\$(tail -1 '$W/lastlog.out')\" = 'CAMFIND lastlog PHYSMEM RESULT rc=4 READ-FAULT' ] && [ ! -s '$W/lastlog.acc' ]"
# Readers that succeed but leave out a pin or a word: the sample must stop instead of printing a gap.
mv "$FB/addons/physmem-read" "$W/physmem-read.good"
for drop in 'PHYSMEM tlmm gpio=151 ' 'PHYSMEM rd 0x00108d24 '; do
    cat > "$FB/addons/physmem-read" <<EOF
#!/bin/sh
python3 -I "$HERE/fake-physmem-read.py" "\$@" | awk '!index(\$0, "$drop")'
EOF
    chmod +x "$FB/addons/physmem-read"
    SUM2=$(cksum < "$FB/addons/physmem-read" | awk '{print $1 ":" $2}')
    BB2DROID_CAMERA_PROBE_CKSUM=$SUM2 runf "$MQ" "$W/short.acc" "$W/short-$(echo "$drop" | awk '{print $2}').txt" sample quiet 2 0
done
mv "$W/physmem-read.good" "$FB/addons/physmem-read"
check "finder: a reply short of a pin stops the run without item lines" \
    "has '$W/short-tlmm.txt' 'CAMFIND quiet sample=1/2 FAIL not read or not understood: tlmm=151/152' && has '$W/short-tlmm.txt' 'VERDICT sample stopped at sample 1' && ! grep -q 'sample=1/2 tlmm ' '$W/short-tlmm.txt'"
check "finder: a reply short of an RPM word stops the run without item lines" \
    "has '$W/short-rd.txt' 'not read or not understood: word=00108bd4+84' && ! grep -q 'sample=1/2 rpmreq ' '$W/short-rd.txt'"

# Options: another reader (queried and run by its own path) and another log.
: > "$FB/pt.log"
BB2DROID_CAMERA_PROBE_CKSUM=$OSUM runf "$MQ" "$W/opt.acc" "$W/opt.txt" -r "$FB/other/reader" -l "$FB/logs/cam.log" sample quiet 1 0
check "finder: -r runs the named reader after its own trust query, -l names the log" \
    "has '$W/opt.txt' 'CAMFIND VERDICT sample ok' && [ \"\$(wc -l < '$FB/other/used' | awk '{print \$1}')\" = 28 ] && grep -qx -- '-t $FB/other/reader' '$FB/pt.log' && grep -q '^PHYSMEM rd 0x00108bd4 peek =' '$FB/logs/cam.log'"

# The guided run: one map per phase, three samples each, answers on standard input.
CAMPROBE_FAKE_PHASES="$W/map-quiet.txt $W/map-torch-on.txt $W/map-torch-off.txt $W/map-rear.txt $W/map-front.txt $W/map-closed.txt"
CAMPROBE_FAKE_PER_PHASE=3
export CAMPROBE_FAKE_PHASES CAMPROBE_FAKE_PER_PHASE
runr() {    # runr <answers> <access file> <output file>
    : > "$2"
    printf "$1" > "$W/answers"
    CAMPROBE_FAKE_ACCESS=$2 BB2DROID_CAMERA_PROBE_CKSUM=$FSUM ksh "$S" run 3 0 < "$W/answers" > "$3" 2>&1
}
runr '\n\n\n\n\n\n' "$W/run.acc" "$W/run.txt"
R=$W/run.txt
check "run: six phases, three samples each, the verdict" \
    "has '$R' 'CAMFIND VERDICT run ok' && [ \"\$(grep -c 'CAMFIND VERDICT sample ok' '$R')\" = 6 ] && [ \"\$(grep -c '^CALL' '$W/run.acc')\" = 504 ]"
prompts=$(awk '$2 == "prompt" && /press Enter/ { sub(/:$/, "", $3); printf "%s;", $3 }' "$R")
check "run: prompts in the order quiet, torch-on, torch-off, rear, front, closed" "[ \"\$prompts\" = 'quiet;torch-on;torch-off;rear;front;closed;' ]"
check "run: each phase is told what to do on the phone" \
    "has '$R' 'CAMFIND prompt torch-on: turn BB10' && has '$R' 'CAMFIND prompt rear: open the Camera app on the rear camera' && has '$R' 'CAMFIND prompt front: switch the Camera app to the front camera'"
check "run: rear camera clocks and rails decoded" \
    "has '$R' 'rear sample=1/3 clk name=cam0 cc=0x000000a5 md=0x000001fb ns=0xfc00c002 branch=1 root=1 mnd=1 src=pll8 div=4 m=1 n=4 khz_if_on=24000 halted=0' && has '$R' 'rear sample=1/3 clk name=csi0 cc=0x000001a5 md=0x000002f6 ns=0xf8000002 branch=1 phy=1 root=1 mnd=1 src=pll8 div=1 m=2 n=9 khz_if_on=85333 halted=0 phy_halted=0' && has '$R' 'rear sample=1/3 reg name=l12 type=nldo raw=0xd4 enable=1 pull_down=1 lpm=0 vprog=20 uv=1250000|1262500'"
check "run: VFE, GSBI4, gates and request words decoded" \
    "has '$R' 'rear sample=2/3 clk name=vfe cc=0x000010a5 md=0x000001fa ns=0x00fb0002 branch=1 csi_vfe=1 root=1 mnd=1 src=pll8 div=1 m=1 n=5 khz_if_on=76800 halted=0 csi_vfe_halted=0' && has '$R' 'front sample=1/3 clk name=gsbi4_qup md=0x000100fb ns=0x00fc0b5b branch=1 root=1 mnd=1 src=pll8 div=4 m=1 n=4 khz_if_on=24000 halted=0' && has '$R' 'rear sample=1/3 gate name=mmcc_ahb_en raw=0x0000a480 csi_p=1 vfe_p=1 smmu_p=1' && has '$R' 'front sample=3/3 gate name=vfe_gfs raw=0x00000100 enable=1 clamp=0 retention=0' && has '$R' 'quiet sample=1/3 gate name=gsbi4_hclk raw=0x00000040 branch=0 hw_gating=1 halted=0' && has '$R' 'rear sample=1/3 rpmreq resource=155 name=l12_0 req=0x001312d0 ack=0x001312d0 uv=1250000 pd=0 pc=0 pf=0' && has '$R' 'front sample=1/3 rpmreq resource=164 name=l16_1 req=0x0000012c ack=0x0000012c ip=300 ia=0 fm=0'"
check "run: torch phase decoded" \
    "has '$R' 'torch-on sample=1/3 tlmm gpio=3 func=0 dir=out pull=none drv=2mA oe=1 in=1 out=1' && has '$R' 'torch-on sample=2/3 led name=flash_drv0 raw=0x50 level=5 ma=100 control=manual' && has '$R' 'quiet sample=1/3 clk name=cam0 cc=0x00000000 md=0x00000000 ns=0x00000000 branch=0 root=0' && has '$R' 'rear sample=1/3 clk name=cam1 cc=0x00000000' && grep -q 'quiet sample=1/3 clk name=cam1 .* halted=1\$' '$R' && grep -q 'front sample=1/3 clk name=cam1 .* halted=0\$' '$R'"
runr '\n\nq\n' "$W/runq.acc" "$W/runq.txt"
check "run: q stops before the next phase" \
    "has '$W/runq.txt' 'CAMFIND VERDICT run stopped by the operator before torch-off' && ! has '$W/runq.txt' 'torch-off sample=' && [ \"\$(grep -c '^CALL' '$W/runq.acc')\" = 168 ]"
runr '\n' "$W/rune.acc" "$W/rune.txt"
check "run: the end of the answers stops the run" "has '$W/rune.txt' 'CAMFIND VERDICT run stopped: no answer before torch-on' && [ \"\$(grep -c '^CALL' '$W/rune.acc')\" = 84 ]"
: > "$W/runs.acc"
CAMPROBE_FAKE_ACCESS=$W/runs.acc BB2DROID_CAMERA_PROBE_CKSUM=$FSUM ksh -s run 3 0 < "$S" > "$W/runs.txt" 2>&1
check "run: refused when the script is fed on standard input, nothing read" \
    "has '$W/runs.txt' 'CAMFIND FAIL run reads the answers on standard input' && [ ! -s '$W/runs.acc' ]"
unset CAMPROBE_FAKE_PHASES CAMPROBE_FAKE_PER_PHASE
BB2DROID_CAMERA_PROBE_CKSUM=$FSUM runf "$W/map-video-light.txt" "$W/video.acc" "$W/video.txt" sample video-light 3 0

# The log stage: a fake slog2info. Identifier-shaped text is built here from pieces so that this
# file holds none.
awk 'BEGIN { p = "0a"; mac = p ":" p ":" p ":" p ":" p ":" p; mail = "someone" "@" "example.org"; pin = "PI" "N 2a3b" "4c5d"
    print "Dec 08 12:00:00.000 camera.1234 main 0 Detected rear sensor S5K3H7 chip id 0x3087"
    print "Dec 08 12:00:00.100 camera.1234 main 0 OV8835 probe skipped"
    print "Dec 08 12:00:01.000 camera.1234 flash 0 camera flash torch mode on link " mac
    print "Dec 08 12:00:01.200 navigator.99 main 0 Flashlight toggled by " mail
    print "Dec 08 12:00:02.000 wifi.88 main 0 connected to network"
    print "Dec 08 12:00:03.000 keyboard.77 main 0 key event 0x41"
    print "Dec 08 12:00:04.000 camera.1234 main 0 sensor serial 0123456789abcdef detected"
    print "Dec 08 12:00:05.000 sys.1 main 0 " pin }' > "$W/slog.txt"
cat > "$FB/bin/slog2info" <<EOF
#!/bin/sh
[ \$# = 0 ] || { echo "slog2info called with \$*" >> "$W/slog.args"; exit 1; }
cat "$W/slog.txt"
EOF
chmod +x "$FB/bin/slog2info"
runf "$MQ" "$W/log.acc" "$W/log.out" log
L=$W/log.out
check "log: keeps the sensor, camera and flashlight lines only, reads no hardware" \
    "[ \"\$(grep -c '^CAMFIND log ' '$L')\" = 5 ] && has '$L' 'CAMFIND note log lines=5 part=2 camera=3 flashlight=2 shown=5' && has '$L' 'CAMFIND VERDICT log ok' && ! has '$L' 'wifi' && ! has '$L' 'key event' && ! has '$L' 'sys.1' && [ ! -s '$W/log.acc' ] && [ ! -f '$W/slog.args' ]"
check "log: masks MAC-shaped, mail-shaped and long hex text, keeps short values" \
    "has '$L' 'chip id 0x3087' && has '$L' 'torch mode on link #' && has '$L' 'Flashlight toggled by #' && has '$L' 'sensor serial # detected' && ! grep -q '0a:0a' '$L' && ! grep -q 'example' '$L' && ! grep -q '0123456789' '$L'"
awk 'BEGIN { for (i = 1; i <= 250; i++) print "camera flash line " i }' > "$W/slog.txt"
runf "$MQ" "$W/log2.acc" "$W/log2.out" log
check "log: at most the last 200 lines" \
    "[ \"\$(grep -c '^CAMFIND log ' '$W/log2.out')\" = 200 ] && has '$W/log2.out' 'lines=250 part=0 camera=250 flashlight=0 shown=200' && [ \"\$(grep '^CAMFIND log ' '$W/log2.out' | head -1)\" = 'CAMFIND log camera flash line 51' ]"
mv "$FB/bin/slog2info" "$W/slog2info.off"
runf "$MQ" "$W/log3.acc" "$W/log3.out" log
mv "$W/slog2info.off" "$FB/bin/slog2info"
check "log: without slog2info says so" "has '$W/log3.out' 'CAMFIND FAIL no slog2info in'"

# ---------- 3. the diff, end to end ----------
jget() {    # jget <json file> <Python expression over d>
    python3 -I -c 'import json, sys; d = json.load(open(sys.argv[1])); print(eval(sys.argv[2], {"d": d}))' "$1" "$2"
}
items() { jget "$1" "';'.join(e['item'] for e in $2)"; }
J=$W/diff.json
python3 -I "$DF" "$R" "$W/video.txt" --json "$J" > "$W/diff.txt" 2> "$W/diff.err"
rc=$?
check "diff: runs, exit 0, nothing on stderr" "[ $rc = 0 ] && [ ! -s '$W/diff.err' ] && [ -s '$J' ]"
check "diff: phases counted, no warning" \
    "[ \"\$(jget '$J' \"list(d['phases'].items())\")\" = \"[('quiet', 3), ('torch-on', 3), ('torch-off', 3), ('rear', 3), ('front', 3), ('closed', 3), ('video-light', 3)]\" ] && [ \"\$(jget '$J' \"d['warnings']\")\" = '[]' ]"
check "diff: the torch moves exactly TLMM 3 and FLASH_DRV0, back to quiet after" \
    "[ \"\$(items '$J' \"d['contrasts'][0]['follows']\")\" = 'tlmm gpio=3;led name=flash_drv0' ] && [ \"\$(jget '$J' \"[e['after'] for e in d['contrasts'][0]['follows']]\")\" = \"['back to quiet', 'back to quiet']\" ]"
check "diff: TLMM 3 fields with the torch" \
    "[ \"\$(jget '$J' \"[(m['field'], m['quiet'], m['torch-on']) for m in d['contrasts'][0]['follows'][0]['fields']]\")\" = \"[('dir', 'in', 'out'), ('pull', 'down', 'none'), ('oe', '0', '1'), ('in', '0', '1'), ('out', '0', '1')]\" ]"
check "diff: the rear viewfinder moves exactly the planted items" \
    "[ \"\$(items '$J' \"d['contrasts'][1]['follows']\")\" = 'tlmm gpio=5;tlmm gpio=22;tlmm gpio=78;reg name=l12;reg name=l16;clk name=cam0;clk name=csi0;clk name=csiphy_timer;clk name=vfe;clk name=gsbi4_qup;gate name=mmcc_ahb_en;gate name=mmcc_maxi_en;gate name=vfe_gfs;gate name=gsbi4_hclk;rpm word=13 name=mm_fabric_clk;rpmreq resource=155 name=l12_0;rpmreq resource=156 name=l12_1;rpmreq resource=163 name=l16_0;rpmreq resource=164 name=l16_1' ]"
check "diff: the front viewfinder moves exactly the planted items" \
    "[ \"\$(items '$J' \"d['contrasts'][2]['follows']\")\" = 'tlmm gpio=4;tlmm gpio=22;tlmm gpio=78;reg name=l16;clk name=cam1;clk name=csi1;clk name=csiphy_timer;clk name=vfe;clk name=gsbi4_qup;gate name=mmcc_ahb_en;gate name=mmcc_maxi_en;gate name=vfe_gfs;gate name=gsbi4_hclk;rpm word=13 name=mm_fabric_clk;rpmreq resource=156 name=l12_1;rpmreq resource=163 name=l16_0;rpmreq resource=164 name=l16_1' ]"
check "diff: after closing, all back to quiet but the L12 current request, which stays" \
    "[ \"\$(jget '$J' \"sorted(set((e['item'], e['after']) for e in d['contrasts'][1]['follows'] if e['after'] != 'back to quiet'))\")\" = \"[('rpmreq resource=156 name=l12_1', 'stays')]\" ]"
check "diff: rear clock rates" \
    "[ \"\$(jget '$J' \"[[m['rear'] for m in e['fields'] if m['field'] == 'khz_if_on'] for e in d['contrasts'][1]['follows'] if e['kind'] == 'clk']\")\" = \"[['24000'], ['85333'], ['85333'], ['76800'], []]\" ]"
check "diff: the cameras side by side" \
    "[ \"\$(jget '$J' \"';'.join(r['item'] + '=' + r['tag'] for r in d['cameras'] if r['kind'] in ('tlmm', 'reg', 'clk') or r['id'] in ('155', '156'))\")\" = 'tlmm gpio=4=front only;tlmm gpio=5=rear only;tlmm gpio=22=both;tlmm gpio=78=both;reg name=l12=rear only;reg name=l16=both;clk name=cam0=rear only;clk name=cam1=front only;clk name=csi0=rear only;clk name=csi1=front only;clk name=csiphy_timer=mixed;clk name=vfe=both;clk name=gsbi4_qup=both;rpmreq resource=155 name=l12_0=rear only;rpmreq resource=156 name=l12_1=both' ]"
check "diff: the CSIPHY timer: timer 0 rear only, timer 1 front only, the value of CC differs" \
    "[ \"\$(jget '$J' \"[(f['field'], f['tag']) for r in d['cameras'] if r['id'] == 'csiphy_timer' for f in r['fields'] if f['field'] in ('cc', 'timer0', 'timer1')]\")\" = \"[('cc', 'both, different values'), ('timer0', 'rear only'), ('timer1', 'front only')]\" ]"
check "diff: noise in quiet flagged: the toggling input and the counter, nothing else" \
    "[ \"\$(items '$J' \"d['noisy']\")\" = 'tlmm gpio=33;rpm word=7 name=sequence' ] && [ \"\$(jget '$J' \"[e['in_quiet'] for e in d['noisy']]\")\" = '[True, True]' ]"
check "diff: torch candidates: TLMM 3 driven in GPIO function 0, FLASH_DRV0 at 100 mA, nothing else" \
    "[ \"\$(jget '$J' \"';'.join(k + '=' + ','.join(e['item'] for e in v) for k, v in d['torch_candidates'].items() if k != 'pmgpio_never_bank1' and v)\")\" = 'tlmm=tlmm gpio=3;flash_sink=led name=flash_drv0' ] && jget '$J' \"d['torch_candidates']['flash_sink'][0]['why']\" | grep -q '(level 5 = 100 mA while on)'"
check "diff: PM GPIO never in bank 1: all but 10" \
    "[ \"\$(jget '$J' \"d['torch_candidates']['pmgpio_never_bank1'] == [n for n in range(1, 45) if n != 10]\")\" = True ]"
check "diff: an extra phase is compared with quiet" \
    "[ \"\$(jget '$J' \"d['contrasts'][3]['name'] + ':' + ';'.join(e['item'] for e in d['contrasts'][3]['follows'])\")\" = 'video-light:tlmm gpio=3;led name=flash_drv0' ]"
T=$W/diff.txt
check "diff: text report" \
    "has '$T' '(a) follows the torch: quiet against torch-on; torch-off shows: 2' && has '$T' 'dir in to out; pull down to none; oe 0 to 1; in 0 to 1; out 0 to 1 | torch-off: back to quiet' && has '$T' '(e) the two viewfinders side by side' && grep -q 'reg name=l12 *rear only *raw 0x54/0xd4/0x54/0x54; enable 0/1/0/0' '$T' && grep -q 'tlmm gpio=33 *NOISE IN QUIET in: quiet 0 (2), 1 (1)' '$T' && has '$T' 'flash current sink that follows the torch' && has '$T' 'video-light: quiet against video-light: 2'"
python3 -I "$DF" "$W/quiet.txt" "$W/fault.txt" > "$W/diff2.txt" 2>&1
rc=$?
check "diff: quiet alone runs; a failed run is reported, other phases not sampled" \
    "[ $rc = 0 ] && has '$W/diff2.txt' 'closed sample=1/3 failed: physmem-read rc=4' && has '$W/diff2.txt' 'VERDICT sample stopped at sample 1' && has '$W/diff2.txt' 'torch-on not sampled'"
python3 -I "$DF" "$W/video.txt" > /dev/null 2> "$W/noquiet.err"
rc=$?
check "diff: refuses runs without a quiet phase" "[ $rc = 2 ] && has '$W/noquiet.err' 'no quiet sample'"
{ echo "Warning: Permanently added 'phone' to the list of known hosts."; cat "$W/quiet.txt"; } > "$W/junk.txt"
python3 -I "$DF" "$W/junk.txt" > "$W/junk.out" 2> "$W/junk.err"
rc=$?
check "diff: refuses a line it does not know, naming file and line" \
    "[ $rc = 2 ] && has '$W/junk.err' 'junk.txt:1: not a line of bb10-camera-finder.sh: Warning:' && [ ! -s '$W/junk.out' ]"
{ cat "$W/quiet.txt"; echo "CAMFIND quiet sample=3/3 lens focus=1"; } > "$W/kind.txt"
python3 -I "$DF" "$W/kind.txt" > /dev/null 2> "$W/kind.err"
rc=$?
check "diff: refuses an unknown item kind" "[ $rc = 2 ] && has '$W/kind.err' \"unknown item kind 'lens'\""
{ cat "$W/quiet.txt"; echo "CAMFIND quiet sample=3/3 clk branch=1"; } > "$W/noid.txt"
python3 -I "$DF" "$W/noid.txt" > /dev/null 2> "$W/noid.err"
rc=$?
check "diff: refuses an item without its name" "[ $rc = 2 ] && has '$W/noid.err' 'clk item without name='"
{ cat "$W/quiet.txt"; echo "CAMFIND quiet sample=3/3 rpm word=3 junk"; } > "$W/nokv.txt"
python3 -I "$DF" "$W/nokv.txt" > /dev/null 2> "$W/nokv.err"
rc=$?
check "diff: refuses a token that is not key=value" "[ $rc = 2 ] && has '$W/nokv.err' \"'junk' is not key=value\""
python3 -I "$DF" "$W/no-such-file.txt" > /dev/null 2> "$W/nofile.err"
rc=$?
check "diff: a missing file is a message" "[ $rc = 2 ] && has '$W/nofile.err' 'no-such-file.txt: cannot read'"
python3 -I "$DF" "$R" --json "$W/no-such-dir/x.json" > /dev/null 2> "$W/nojson.err"
rc=$?
check "diff: an unwritable JSON file is a message" "[ $rc = 1 ] && has '$W/nojson.err' 'cannot write'"
check "diff: no traceback anywhere" "! cat '$W'/*.err '$W'/diff*.txt | grep -q Traceback"

echo "HOSTTEST pass=$passes fail=$fails"
[ "$fails" = 0 ]
