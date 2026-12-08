#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Static checks for handoff-loader, run by build.sh on the linked image.

    static-checks.py <objdump -d output (bfd)> <nm -n -S output> <work dir> <name>

Decides from the raw instruction words (ARM encoding), not from mnemonic spelling.
Prints one PASS/FAIL line per check and writes the listings next to the intermediates:
    <name>.crit-priv.txt   every cps/msr/mcr/mrc/mrs between __crit_begin and __crit_end
    <name>.crit-mem.txt    every load/store/push/pop between __crit_begin and __crit_end
    <name>.image-priv.txt  every privileged or coprocessor instruction in the whole image
Exit status 1 when a check fails.
"""
import re
import sys

NOP = 0xE320F000
PUSH = 0xE92D4FF0  # push {r4-r11, lr}
POP = 0xE8BD8FF0   # pop {r4-r11, pc}
FUNCTIONS = ["irqoff", "rally_t1", "rally_t0", "cache", "flush", "ttbr", "mmucycle", "handoff_t1", "handoff"]
SELF_BRANCH = 0xEAFFFFFE  # b .
# Upper half of the IMEM page with the reset cause and download-mode cookie, per SoC: no constant
# may name it. MSM8960 0x2A03F000, MSM8974 0xFE805000 (shared IMEM).
IMEM_HIGHS = {"msm8960": 0x2A03, "msm8974": 0xFE80}
IMEM_HIGH = IMEM_HIGHS["msm8960"]


def classify(word):
    """Set of classes for one ARM instruction word."""
    kinds = set()
    cond = word >> 28
    coproc = (word >> 8) & 0xF
    if (word & 0x0F000010) == 0x0E000010:  # MCR/MRC (and the unconditional mcr2/mrc2)
        if coproc in (10, 11):
            kinds.add("vfp")
        else:
            kinds.add("mrc" if word & (1 << 20) else "mcr")
    if (word & 0x0F000010) == 0x0E000000 and cond != 0xF:  # CDP
        kinds.add("vfp" if coproc in (10, 11) else "cdp")
    if (word & 0x0E000000) == 0x0C000000 and cond != 0xF:  # LDC/STC/MCRR/MRRC
        if coproc in (10, 11):
            kinds.add("vfp")
        elif (word & 0x0FE00000) == 0x0C400000:
            kinds.add("mrc" if word & (1 << 20) else "mcr")  # mrrc / mcrr
        else:
            kinds.add("ldc")
    if (word & 0xFE000000) == 0xF2000000 or (word & 0xFF100000) == 0xF4000000:
        kinds.add("vfp")  # Advanced SIMD data processing / element load-store
    if cond != 0xF and (word & 0x000F0000) and ((word & 0x0FB0FFF0) == 0x0120F000 or
                                                 (word & 0x0FB0F000) == 0x0320F000):
        kinds.add("msr")  # mask 0000 is the hint space (nop, yield, wfe, wfi), not msr
    if cond != 0xF and (word & 0x0FBF0FFF) == 0x010F0000:
        kinds.add("mrs")
    if (word & 0xFFF1FE20) == 0xF1000000:
        kinds.add("cps")
    if cond != 0xF and (word & 0x0F000000) == 0x0F000000:
        kinds.add("svc")
    if cond != 0xF and (word & 0x0FF000F0) == 0x01600070:
        kinds.add("smc")
    if cond != 0xF and (word & 0x0F000000) == 0x0B000000:
        kinds.add("bl")
    if (word & 0xFE000000) == 0xFA000000 or (cond != 0xF and (word & 0x0FFFFFF0) == 0x012FFF30):
        kinds.add("blx")
    if cond != 0xF and (word & 0x0FFFFFF0) == 0x012FFF10:
        kinds.add("bx")
    if (word & 0xFFF000F0) == 0xE1200070 or (word & 0xFFF000F0) == 0xE7F000F0:
        kinds.add("trap")  # bkpt / udf
    return kinds


def main():
    global IMEM_HIGH
    dis_path, nm_path, work, name = sys.argv[1:5]
    IMEM_HIGH = IMEM_HIGHS[sys.argv[5] if len(sys.argv) > 5 else "msm8960"]
    # A build for more than two cores has two more masked functions, T0's side of the rally and of
    # the handoff for N cores; a build for two has none of it.
    cores = int(sys.argv[6]) if len(sys.argv) > 6 else 2
    if cores > 2:
        FUNCTIONS.extend(["rally_n", "handoff_n"])
    symbols, sizes = {}, {}
    for line in open(nm_path):
        parts = line.split()
        if len(parts) == 4:
            symbols[parts[3]] = int(parts[0], 16)
            sizes[parts[3]] = int(parts[1], 16)
        elif len(parts) == 3:
            symbols[parts[2]] = int(parts[0], 16)
    extra = sorted(s for s in symbols if s.startswith("crit_") and s.endswith("_real") and s[5:-5] in ("rally_n", "handoff_n")
                   and s[5:-5] not in FUNCTIONS)
    insn = re.compile(r"^\s*([0-9a-f]+):\t([0-9a-f]+)\s*\t(\S+)(?:\t(.*))?$")
    rows, short = [], 0
    for line in open(dis_path):
        match = insn.match(line.rstrip("\n"))
        if not match:
            continue
        address, raw, mnemonic, operands = match.groups()
        if len(raw) != 8:
            short += 1  # Thumb or data rendering: judged by mnemonic only
        rows.append((int(address, 16), int(raw, 16) if len(raw) == 8 else None, mnemonic,
                     operands or ""))
    by_address = {row[0]: row for row in rows}

    failures = []

    def check(label, ok, text):
        print(("PASS " if ok else "FAIL ") + label + ": " + text)
        if not ok:
            failures.append(label)
    check("check: masked-functions", not extra, "masked functions for %d cores: %s; not expected: %s"
         % (cores, " ".join(FUNCTIONS), " ".join(extra) or "none"))

    def need(symbol):
        if symbol not in symbols:
            print("FAIL symbol missing: " + symbol)
            sys.exit(1)
        return symbols[symbol]

    crit_begin, crit_end = need("__crit_begin"), need("__crit_end")
    dry_begin, dry_end = need("__dry_begin"), need("__dry_end")
    tramp, tramp_end = need("crit_tramp_real"), need("crit_tramp_end_real")
    tramp2, tramp2_end = need("crit_tramp2_real"), need("crit_tramp2_end_real")
    tramp3, tramp3_end = need("crit_tramp3_real"), need("crit_tramp3_end_real")
    tramp3_ret = need("crit_tramp3_ret_real")
    park, park_end = need("crit_park_real"), need("crit_park_end_real")

    def where(address):
        best = None
        for symbol, value in symbols.items():
            if value <= address and not symbol.startswith("$") and (best is None or value > symbols[best]):
                best = symbol
        return "%s+0x%x" % (best, address - symbols[best]) if best else "?"

    def kinds_of(row):
        if row[2] == ".word" or row[1] is None:
            return set()
        return classify(row[1])

    crit = [row for row in rows if crit_begin <= row[0] < crit_end]
    dry = [row for row in rows if dry_begin <= row[0] < dry_end]
    writes = {"mcr", "msr", "cps"}

    # Listings.
    with open("%s/%s.crit-priv.txt" % (work, name), "w") as out:
        for row in crit:
            if kinds_of(row) & {"mcr", "mrc", "msr", "mrs", "cps"}:
                out.write("%08x %-28s %-6s %s\n" % (row[0], where(row[0]), row[2], row[3]))
    with open("%s/%s.crit-mem.txt" % (work, name), "w") as out:
        for row in crit:
            if re.match(r"^(ldr|str|ldm|stm|push|pop)", row[2]):
                out.write("%08x %-28s %-6s %s\n" % (row[0], where(row[0]), row[2], row[3]))
    with open("%s/%s.image-priv.txt" % (work, name), "w") as out:
        for row in rows:
            found = kinds_of(row) & {"mcr", "mrc", "msr", "mrs", "cps", "svc", "smc", "cdp", "ldc", "vfp"}
            if found:
                out.write("%08x %-28s %-6s %s  [%s]\n" % (row[0], where(row[0]), row[2], row[3],
                                                         ",".join(sorted(found))))

    # Privileged writes: privileged writes only between __crit_begin and __crit_end.
    outside = [row for row in rows if kinds_of(row) & writes and not crit_begin <= row[0] < crit_end]
    outside += [row for row in rows if re.match(r"^(mcr|msr|cps)", row[2]) and
                not crit_begin <= row[0] < crit_end and row not in outside]
    inside = [row for row in crit if kinds_of(row) & writes]
    check("check: privileged-writes", not outside and inside,
         "privileged writes (mcr/msr/cps): %d inside __crit_begin..__crit_end (0x%x..0x%x), %d outside"
         % (len(inside), crit_begin, crit_end, len(outside)))
    for row in outside:
        print("     outside: %08x %s %s %s" % (row[0], where(row[0]), row[2], row[3]))
    anywhere = [row for row in rows if kinds_of(row) & {"smc", "cdp", "ldc"}]
    check("check: no-smc-or-coprocessor", not anywhere, "no smc and no other coprocessor instruction in the image (%d)"
         % len(anywhere))

    # Masked code is closed: nothing in the masked code can leave it or trap.
    bad = [row for row in crit + dry if kinds_of(row) & {"bl", "blx", "svc", "smc", "trap"}]
    words = [row for row in crit + dry if row[2] == ".word" or row[1] is None]
    check("check: masked-code-closed", not bad and not words and len(crit) * 4 == crit_end - crit_begin,
         "masked code: %d bl/blx/svc/smc/trap, %d literal or non-ARM words, %d instructions"
         % (len(bad), len(words), len(crit)))
    def function_of(address):
        for function in FUNCTIONS:
            start = symbols.get("crit_%s_real" % function)
            if start is not None and start <= address < start + sizes.get("crit_%s_real" % function, 0):
                return function
        return ("tramp" if tramp <= address < tramp_end else "tramp2" if tramp2 <= address < tramp2_end else
                "tramp3" if tramp3 <= address < tramp3_end else "park" if park <= address < park_end else "?")

    bx = sorted((function_of(row[0]), row[3].strip()) for row in crit if "bx" in kinds_of(row))
    want = [("handoff", "r1"), ("handoff_t1", "r1"), ("mmucycle", "r1"), ("park", "r0"), ("tramp", "lr"),
            ("tramp2", "lr"), ("tramp2", "r2"), ("tramp3", "lr"), ("tramp3", "r7")]
    if cores > 2:
        want = sorted(want + [("handoff_n", "r1")])
    check("check: masked-code-bx", bx == want, "bx in the masked code: %s (expected: r1 into a trampoline from mmucycle, "
         "handoff and handoff_t1, lr out of each trampoline, r2 from trampoline 2 to the payload, r7 from "
         "trampoline 3 to the park stub, r0 from the stub to the release address)"
         % " ".join("%s:%s" % pair for pair in bx))
    bx_lr = sorted(row[0] for row in crit if "bx" in kinds_of(row) and row[3].strip() == "lr")
    check("check: trampoline-return", bx_lr == [tramp_end - 4, tramp2_end - 4, tramp3_end - 4], "each trampoline ends with bx lr")
    # Trampoline 2: from the first SCTLR write (data cache off) to the last one (everything back
    # on) loads come only from the parameter block (ip) and stores go only to the trace page
    # (r3 = its uncached mapping, r7 = its physical address), each guarded by `ne`.
    t2 = [row for row in crit if tramp2 <= row[0] < tramp2_end]
    sctlr = [i for i, row in enumerate(t2) if row[1] is not None and (row[1] & 0x0FFF0FFF) == 0x0E010F10]
    window = t2[sctlr[0] + 1:sctlr[-1]] if len(sctlr) == 3 else []
    wrong = [row for row in window if re.match(r"^(ldr|str|ldm|stm|push|pop)", row[2]) and not
             (re.match(r"^ldr$", row[2]) and re.search(r"\[ip[,\]]", row[3])) and not
             (row[2] == "strne" and re.search(r"\[r[37], #\d+\]", row[3]))]
    stores = [row for row in window if row[2].startswith("str")]
    check("check: trampoline2-sctlr-window", len(sctlr) == 3 and window and not wrong and len(stores) == 2,
         "trampoline 2: %d SCTLR writes; between the first and the last %d instructions, %d conditional "
         "stores to the trace page, %d other memory accesses that are not loads from the parameter block"
         % (len(sctlr), len(window), len(stores), len(wrong)))
    for row in wrong:
        print("     trampoline 2: %08x %s %s" % (row[0], row[2], row[3]))
    # Trampoline 3 (CPU1): three SCTLR writes (C off, M off, both on). Between the first and the
    # last the one memory access is the load of the park page's address from the parameter block;
    # the return entry is the last SCTLR write.
    t3 = [row for row in crit if tramp3 <= row[0] < tramp3_end]
    sctlr3 = [i for i, row in enumerate(t3) if row[1] is not None and (row[1] & 0x0FFF0FFF) == 0x0E010F10]
    window3 = t3[sctlr3[0] + 1:sctlr3[-1]] if len(sctlr3) == 3 else []
    mem3 = [row for row in window3 if re.match(r"^(ldr|str|ldm|stm|push|pop)", row[2])]
    ok3 = (len(sctlr3) == 3 and len(mem3) == 1 and mem3[0][2] == "ldr" and
           re.search(r"\[ip, #16\]", mem3[0][3]) is not None and t3[sctlr3[-1]][0] == tramp3_ret)
    check("check: trampoline3-sctlr-window", ok3, "trampoline 3: %d SCTLR writes; between the first and the last %d instructions "
         "and %d memory accesses (expected: one load from the parameter block); the return entry is the "
         "last SCTLR write: %s" % (len(sctlr3), len(window3), len(mem3),
                                   "yes" if sctlr3 and t3[sctlr3[-1]][0] == tramp3_ret else "no"))
    # The park stub: every load and store goes through r7 (its own page), except the one
    # conditional stage word through r1; one wfe; no SCTLR/TTBR write; it ends with bx r0.
    pk = [row for row in crit if park <= row[0] < park_end]
    pk_mem = [row for row in pk if re.match(r"^(ldr|str|ldm|stm|push|pop)", row[2])]
    pk_other = [row for row in pk_mem if not re.search(r"\[r7, #\d+\]", row[3]) and not
                (row[2] == "strne" and re.search(r"\[r1, #\d+\]", row[3]))]
    pk_wfe = [row for row in pk if row[1] == 0xE320F002]
    pk_writes = [row for row in pk if kinds_of(row) & writes]
    pk_cache = [row for row in pk_writes if row[1] is not None and (row[1] & 0x0FFF0F1F) == 0x0E070F15]
    check("check: park-stub", pk and not pk_other and len(pk_wfe) == 1 and len(pk_writes) == 2 and len(pk_cache) == 2 and
         pk[-1][0] == park_end - 4 and "bx" in kinds_of(pk[-1]) and park_end - park <= 0x200,
         "park stub: %d bytes (limit 512), %d loads/stores, %d of them not through its own page or the "
         "trace page, %d wfe, %d privileged writes (expected: ICIALLU and BPIALL before the branch), ends "
         "with bx r0" % (park_end - park, len(pk_mem), len(pk_other), len(pk_wfe), len(pk_writes)))
    sev = [row for row in crit if row[1] == 0xE320F004]
    sev_in = sorted(function_of(row[0]) for row in sev)
    sev_want = ["handoff", "handoff"] + (["handoff_n", "handoff_n"] if cores > 2 else [])
    check("check: sev-wfe", sev_in == sev_want and len([row for row in crit if row[1] == 0xE320F002]) == 1,
         "sev in the masked code: %s (expected: two in handoff, the release and the back-out, and the same "
         "two in handoff_n of a build for more than two cores); wfe only in the park stub" % " ".join(sev_in))
    # The park that never ends: one branch-to-self in the masked code, in handoff_t1.
    forever = [row for row in crit if row[1] == SELF_BRANCH]
    check("check: park-loop", len(forever) == 1 and function_of(forever[0][0]) == "handoff_t1",
         "branch-to-self in the masked code: %d (expected: one, in handoff_t1)" % len(forever))

    # Stack use: the stack is used only by the first push and the last pop of each function.
    stack_ok, uses = True, 0
    edges = set()
    for function in FUNCTIONS:
        for suffix, begin in (("_real", crit_begin), ("_dry", dry_begin)):
            symbol = "crit_%s%s" % (function, suffix)
            start, size = need(symbol), sizes.get(symbol, 0)
            first, last = by_address.get(start), by_address.get(start + size - 4)
            if not size or not first or not last or first[1] != PUSH or last[1] != POP:
                stack_ok = False
                print("     %s: first/last instruction is not the expected push/pop" % symbol)
            edges.update((start, start + size - 4))
    for row in crit + dry:
        if re.search(r"\bsp\b", row[3]) or re.match(r"^(push|pop)", row[2]):
            uses += 1
            if row[0] not in edges:
                stack_ok = False
                print("     stack use inside a section: %08x %s %s" % (row[0], row[2], row[3]))
    check("check: stack-use", stack_ok and uses == 4 * len(FUNCTIONS),
         "stack: %d uses, all of them the entry push / exit pop of %d functions x 2 variants"
         % (uses, len(FUNCTIONS)))
    tramp_mem = [row for row in crit if (tramp <= row[0] < tramp_end or tramp2 <= row[0] < tramp2_end or
                                         tramp3 <= row[0] < tramp3_end or park <= row[0] < park_end) and
                 (re.search(r"\b(sp|pc)\b", row[3]) or re.match(r"^(ldm|stm|push|pop)", row[2]))]
    check("check: trampoline-operands", not tramp_mem, "trampoline 0x%x..0x%x (%d bytes), trampoline 2 0x%x..0x%x (%d "
         "bytes), trampoline 3 0x%x..0x%x (%d bytes) and the park stub 0x%x..0x%x (%d bytes): no "
         "sp/pc-relative operand"
         % (tramp, tramp_end, tramp_end - tramp, tramp2, tramp2_end, tramp2_end - tramp2,
            tramp3, tramp3_end, tramp3_end - tramp3, park, park_end, park_end - park))

    # Dry copy: the dry copy is the real copy with every privileged write replaced by nop.
    same = len(crit) == len(dry)
    replaced = differing = 0
    if same:
        for real, twin in zip(crit, dry):
            if kinds_of(real) & writes:
                replaced += 1
                if twin[1] != NOP:
                    differing += 1
            elif real[1] != twin[1]:
                differing += 1
    dry_writes = [row for row in dry if kinds_of(row) & writes]
    dry_reads = [row for row in dry if kinds_of(row) & {"mrc", "mrs"}]
    check("check: dry-copy", same and not differing and not dry_writes and replaced == len(inside) and dry_reads,
         "dry copy: %d instructions, %d privileged writes replaced by nop, %d other differences, "
         "%d cps/msr/mcr left, %d mrc/mrs kept" % (len(dry), replaced, differing, len(dry_writes),
                                                    len(dry_reads)))

    # No VFP/NEON: no VFP/NEON instruction anywhere in the image.
    vfp = [row for row in rows if "vfp" in kinds_of(row) or
           re.match(r"^(v[a-z]|f(ld|st|mrx|mxr|cpy|add|sub|mul|div|to|si|ui))", row[2])]
    check("check: no-vfp-neon", not vfp, "VFP/NEON instructions in the image: %d (of %d instructions, %d non-ARM "
         "renderings)" % (len(vfp), len(rows), short))
    for row in vfp[:8]:
        print("     vfp: %08x %s %s %s" % (row[0], where(row[0]), row[2], row[3]))

    # No IMEM constant: the IMEM download-mode cookie address is not materialised anywhere.
    imem = [row for row in rows if (row[2] == ".word" and row[3].lower().startswith("0x%04x" % IMEM_HIGH)) or
            (row[1] is not None and row[2] != ".word" and (row[1] & 0x0FF00000) == 0x03400000 and
             (((row[1] >> 4) & 0xF000) | (row[1] & 0xFFF)) == IMEM_HIGH)]
    check("check: no-imem-constant", not imem, "no 0x%04Xxxxx constant (IMEM) in the image (%d)" % (IMEM_HIGH, len(imem)))

    # Information: reads of CP15 outside the masked code (allowed).
    reads = [row for row in rows if "mrc" in kinds_of(row) and not crit_begin <= row[0] < crit_end
             and not dry_begin <= row[0] < dry_end]
    print("INFO mrc outside the masked code (reads in C): %d; svc in the image: %d"
          % (len(reads), len([row for row in rows if "svc" in kinds_of(row)])))
    sys.exit(1 if failures else 0)


main()
