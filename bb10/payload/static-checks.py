#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Static checks of a built payload template, run by build.sh.

    static-checks.py <work dir> <payload/payload.h> [v1|tz] [msm8960|msm8974]

The SoC (default msm8960) decides the device pages the code may name and the forbidden pages.

`tz` is the template built with -DPAYLOAD_TZ: version 2, one `smc` and two more BPIALL in start.S,
the SCM command id and the table magic among the constants, the token table above the file image.

Reads payload.elf, payload.bin, payload-moved.bin and payload.relocs.txt from the work directory. Decides
from the raw ARM instruction words (code and data are told apart by the ELF mapping symbols),
not from a disassembler's spelling. Prints one PASS/FAIL line per check ("check: <name>: ..."),
writes the listings
payload.priv.txt (every privileged or coprocessor instruction) and payload.consts.txt (every constant
of 0x10000 or more), and exits 1 when a check fails.

Checks
  1  object relocations are pc-relative (absolute ones only against the two size symbols)
  2  the image linked at another base has the same bytes (position independence)
  3  privileged instructions are exactly the expected list; no svc/smc/bkpt/udf/wfi/wfe,
     no VFP/NEON, no other coprocessor access, no msr
  4  constants: every constant >= 0x10000 in the code (literal words, movw/movt pairs, rotated
     immediates) is on the allow list, so the only device addresses are the SoC's: the KPSS timer
     block on the MSM8960, the AP watchdog page and the MPM sleep counter page on the MSM8974.
     The compiler builds three constants in two steps; those steps are accepted only by value
     and position (the two halves of PAYLOAD_CODE next to each other; MAGIC0 plus the difference
     to another magic, applied to the register MAGIC0 was just loaded into).
     No 32-bit value at any byte offset of the file lies in a forbidden page
  5  template header: fixed words, the fill area is zero, sizes and alignments
"""
import re
import struct
import sys

# Per SoC: the device pages the code may name (each by its base address, offsets added at run
# time), and the pages no 32-bit value at any byte offset may fall in. On the MSM8974 the
# reset_info page (0x4000) and the preservedmem TOC (0xD000) lie so close to 0 that ordinary small
# numbers would match; the header's deny ranges keep the payload off them at run time.
SOCS = {
    "msm8960": dict(
        devices=[(0x0208A000, 0x0208AFFF, "KPSS timer block")],
        forbidden=[                      # no 32-bit value at any byte offset may fall in these
            (0x2A03F000, 0x2A03FFFF, "IMEM page (reset cause, download-mode cookie)"),
            (0xBFFFF000, 0xBFFFFFFF, "ramdump descriptor page"),
            (0xBF1F6000, 0xBF1F7FFF, "reset_info page and preservedmem TOC"),
        ]),
    "msm8974": dict(
        devices=[(0xF9017000, 0xF9017FFF, "AP watchdog page"), (0xFC4A3000, 0xFC4A3FFF, "MPM sleep counter page")],
        forbidden=[
            (0xFE805000, 0xFE805FFF, "shared IMEM page (reset cause, ramdump info)"),
            (0x013FC000, 0x013FFFFF, "ramdump page"),
        ]),
}
FORBIDDEN_PAGES = SOCS["msm8960"]["forbidden"]
DEVICES = SOCS["msm8960"]["devices"]
PCREL = {"R_ARM_CALL", "R_ARM_JUMP24", "R_ARM_REL32", "R_ARM_PREL31", "R_ARM_NONE"}
ABS_OK = {"R_ARM_ABS32", "R_ARM_MOVW_ABS_NC", "R_ARM_MOVT_ABS"}
SIZE_SYMBOLS = {"__payload_file_size", "__payload_mem_size"}
CPSID_SVC = 0xF10E01D3                   # cpsid aif, #0x13

results = []


def check(ok, text):
    results.append(ok)
    print(("PASS " if ok else "FAIL ") + text)


def load_defs(path):
    defs = {}
    for line in open(path):
        match = re.match(r"#define\s+([A-Za-z][A-Za-z0-9_]*)\s+(0x[0-9A-Fa-f]+|\d+)\b", line)
        if match:
            defs[match.group(1)] = int(match.group(2), 0)
    return defs


class Elf:
    def __init__(self, path):
        data = self.data = open(path, "rb").read()
        assert data[:4] == b"\x7fELF" and data[4] == 1 and data[5] == 1, "not a 32-bit LE ELF"
        shoff = struct.unpack_from("<I", data, 0x20)[0]
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
        raw = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
        names = raw[shstrndx]
        self.sections = {}
        self.index = {}
        for i, section in enumerate(raw):
            end = data.index(b"\0", names[4] + section[0])
            name = data[names[4] + section[0]:end].decode()
            self.sections[name] = dict(type=section[1], addr=section[3], offset=section[4], size=section[5],
                                       link=section[6], index=i)
            self.index[i] = name
        self.symbols = []                # (name, value, shndx)
        symtab = self.sections[".symtab"]
        strtab = raw[symtab["link"]]
        for at in range(symtab["offset"], symtab["offset"] + symtab["size"], 16):
            name, value, _, _, _, shndx = struct.unpack_from("<IIIBBH", data, at)
            end = data.index(b"\0", strtab[4] + name)
            self.symbols.append((data[strtab[4] + name:end].decode(), value, shndx))

    def symbol(self, name):
        return next(value for text, value, _ in self.symbols if text == name)


def classify(word):
    """Classes of one ARM instruction word (same decoding as the loader's static-checks.py)."""
    kinds = set()
    cond = word >> 28
    coproc = (word >> 8) & 0xF
    if (word & 0x0F000010) == 0x0E000010:
        kinds.add("vfp" if coproc in (10, 11) else ("mrc" if word & (1 << 20) else "mcr"))
    if (word & 0x0F000010) == 0x0E000000 and cond != 0xF:
        kinds.add("vfp" if coproc in (10, 11) else "cdp")
    if (word & 0x0E000000) == 0x0C000000 and cond != 0xF:
        kinds.add("vfp" if coproc in (10, 11) else "ldc")
    if (word & 0xFE000000) == 0xF2000000 or (word & 0xFF100000) == 0xF4000000:
        kinds.add("vfp")
    if cond != 0xF and (word & 0x000F0000) and ((word & 0x0FB0FFF0) == 0x0120F000 or
                                                 (word & 0x0FB0F000) == 0x0320F000):
        kinds.add("msr")
    if cond != 0xF and (word & 0x0FBF0FFF) == 0x010F0000:
        kinds.add("mrs")
    if (word & 0xFFF1FE20) == 0xF1000000:
        kinds.add("cps")
    if cond != 0xF and (word & 0x0F000000) == 0x0F000000:
        kinds.add("svc")
    if cond != 0xF and (word & 0x0FF000F0) == 0x01600070:
        kinds.add("smc")
    if (word & 0xFFF000F0) == 0xE1200070 or (word & 0xFFF000F0) == 0xE7F000F0:
        kinds.add("trap")
    if cond != 0xF and (word & 0x0FFFFF00) == 0x0320F000 and (word & 0xFF) in (1, 2, 3, 4):
        kinds.add("hint")                # yield, wfe, wfi, sev
    if (word & 0xFD70F000) == 0xF550F000 or (word & 0xFFFFFFF0) in (0xF57FF040, 0xF57FF050, 0xF57FF060):
        pass                             # pld / dsb / dmb / isb: allowed
    return kinds


def cp15_name(word):
    key = ((word >> 16) & 0xF, word & 0xF, (word >> 21) & 7, (word >> 5) & 7, (word >> 8) & 0xF)
    names = {(1, 0, 0, 0, 15): "SCTLR", (12, 0, 0, 0, 15): "VBAR", (0, 0, 0, 5, 15): "MPIDR",
             (7, 5, 0, 0, 15): "ICIALLU", (7, 5, 0, 6, 15): "BPIALL"}
    return names.get(key, "p%d c%d,c%d,%d,%d" % (key[4], key[0], key[1], key[2], key[3]))


def rotated_immediate(word):
    """Value of a data-processing rotated immediate, or None."""
    if (word >> 28) == 0xF or (word & 0x0E000000) != 0x02000000:
        return None
    if (word & 0x0FB00000) in (0x03000000, 0x03200000):   # movw/movt, msr-immediate/hints
        return None
    imm, rot = word & 0xFF, 2 * ((word >> 8) & 0xF)
    return ((imm >> rot) | (imm << (32 - rot))) & 0xFFFFFFFF if rot else imm


def main():
    work, header = sys.argv[1:3]
    global FORBIDDEN_PAGES, DEVICES
    tz = sys.argv[3:4] == ["tz"]
    soc = sys.argv[4] if len(sys.argv) > 4 else "msm8960"
    FORBIDDEN_PAGES, DEVICES = SOCS[soc]["forbidden"], SOCS[soc]["devices"]
    defs = load_defs(header)
    elf = Elf(work + "/payload.elf")
    image = open(work + "/payload.bin", "rb").read()
    moved = open(work + "/payload-moved.bin", "rb").read()
    text, rodata = elf.sections[".text"], elf.sections[".rodata"]
    hdr = defs["PAYLOAD_HDR_SIZE"]

    # ---- check group 1: relocations of the objects
    kinds, bad = {}, []
    for line in open(work + "/payload.relocs.txt"):
        parts = line.split()
        if len(parts) >= 3 and parts[2].startswith("R_ARM_"):
            kind, symbol = parts[2], parts[4] if len(parts) > 4 else ""
            kinds[kind] = kinds.get(kind, 0) + 1
            if kind in PCREL or (kind in ABS_OK and symbol in SIZE_SYMBOLS):
                continue
            bad.append("%s %s" % (kind, symbol))
    check(not bad and kinds, "check: relocations: object relocations pc-relative: %s%s"
         % (", ".join("%s x%d" % item for item in sorted(kinds.items())),
            "; NOT ALLOWED: " + "; ".join(bad[:5]) if bad else ""))

    # ---- check group 2: position independence
    check(image == moved and len(image) > hdr,
         "check: position-independence: linked at 0 and at 0x93450000: %s (%d bytes)"
         % ("identical bytes" if image == moved else "DIFFERENT", len(image)))

    # ---- code/data map of .text from the mapping symbols
    marks = sorted((value, name[1]) for name, value, shndx in elf.symbols
                   if shndx == text["index"] and re.match(r"^\$[adt](\.\d+)?$", name))
    words = []                           # (address, word, is_code)
    state, mark = "d", 0
    for address in range(text["addr"], text["addr"] + text["size"], 4):
        while mark < len(marks) and marks[mark][0] <= address:
            state = marks[mark][1]
            mark += 1
        word = struct.unpack_from("<I", image, address)[0]
        words.append((address, word, state == "a"))
    check(not any(kind == "t" for _, kind in marks) and text["size"] % 4 == 0,
         "check: arm-state-only: ARM state only (no Thumb mapping symbol), %d code words, %d data words in .text"
         % (sum(1 for w in words if w[2]), sum(1 for w in words if not w[2])))

    # ---- check group 3: privileged and coprocessor instructions
    listing, found = [], {}
    forbidden_kinds = {"svc", "smc", "trap", "vfp", "cdp", "ldc", "msr", "hint"} - ({"smc"} if tz else set())
    violations = []
    for address, word, is_code in words:
        if not is_code:
            continue
        for kind in sorted(classify(word)):
            label = kind
            if kind in ("mcr", "mrc"):
                label = "%s %s" % (kind, cp15_name(word))
            elif kind == "mrs":
                label = "mrs spsr" if word & (1 << 22) else "mrs cpsr"
            elif kind == "cps":
                label = "cpsid aif,#0x13" if word == CPSID_SVC else "cps 0x%08x" % word
            listing.append("0x%05x  %08x  %s" % (address, word, label))
            found[label] = found.get(label, 0) + 1
            if kind in forbidden_kinds:
                violations.append("0x%x %s" % (address, label))
    open(work + "/payload.priv.txt", "w").write("\n".join(listing) + "\n")
    expected = {"cpsid aif,#0x13": 2, "mrs cpsr": 2, "mrs spsr": 1, "mrc SCTLR": 2, "mcr SCTLR": 1,
                "mcr VBAR": 1, "mrc VBAR": 1, "mrc MPIDR": 1, "mcr ICIALLU": 1, "mcr BPIALL": 1}
    if tz:
        expected.update({"smc": 1, "mcr BPIALL": 3})
        smc = [word for _, word, is_code in words if is_code and "smc" in classify(word)]
        check(smc == [0xE1600070], "check: smc: the one smc is `smc #0`, unconditional (%s)" % [hex(word) for word in smc])
    check(found == expected and not violations,
         "check: privileged-list: privileged instructions are the expected list (%s)%s"
         % (", ".join("%s x%d" % item for item in sorted(found.items())),
            "" if found == expected else " EXPECTED %s" % sorted(expected.items())))
    check(not violations, "check: no-forbidden-instructions: no svc/%sbkpt/udf/wfi/wfe/msr/VFP/NEON/other coprocessor: %d found %s"
         % ("" if tz else "smc/", len(violations), violations[:5]))
    start = elf.symbol("_start")
    in_start = [line for line in listing if int(line.split()[0], 16) < elf.symbol("payload_exception")]
    check(len(in_start) == len(listing), "check: privileged-in-start: every one of them is in start.S (below 0x%x), none in the C code"
         % elf.symbol("payload_exception"))

    # ---- check group 4: constants
    def allowed(value):
        if value < 0x10000 or value >= 0xFFFF0000:           # small numbers and pc-relative offsets
            return "small"
        for first, last, name in DEVICES:
            if first <= value <= last:
                return name
        if value & 0xFFFFFF00 == defs["PAYLOAD_CODE"]:
            return "trace code"
        if value in (defs["PAYLOAD_MAGIC0"], defs["PAYLOAD_MAGIC1"], defs["PAYLOAD_RT_MAGIC"], defs["PAYLOAD_WORDS_MAGIC"]):
            return "magic"
        if value == 0x40000:
            return "largest mem_size accepted"
        if tz and value == defs["PAYLOAD_TZ_MAGIC"]:
            return "token table magic"
        if tz and value == defs["TZ_SCM_ID"]:
            return "SCM command id"
        if value in (elf.symbol("__payload_file_size"), elf.symbol("__payload_mem_size")):
            return "blob size"
        return None

    constants = []                       # (address, value, how)
    low = {}                             # register -> (address, movw immediate)
    loaded = {}                          # register -> (address, full movw/movt value)
    code_low, code_high = defs["PAYLOAD_CODE"] & 0x00FF0000, defs["PAYLOAD_CODE"] & 0xFF000000
    deltas = {(defs["PAYLOAD_WORDS_MAGIC"] - defs["PAYLOAD_MAGIC0"]) & 0xFFFFFFFF: "MAGIC0 -> words magic",
              (defs["PAYLOAD_RT_MAGIC"] - defs["PAYLOAD_MAGIC0"]) & 0xFFFFFFFF: "MAGIC0 -> runtime magic"}
    halves = {}                          # address -> value, for the PAYLOAD_CODE pair check
    for address, word, is_code in words:
        if address < hdr and address >= 4:
            continue                     # header words: checked by the header-layout check
        if not is_code:
            constants.append((address, word, "literal"))
            continue
        if (word >> 28) != 0xF and (word & 0x0FF00000) == 0x03000000:
            low[(word >> 12) & 0xF] = (address, ((word >> 4) & 0xF000) | (word & 0xFFF))
            constants.append((address, ((word >> 4) & 0xF000) | (word & 0xFFF), "movw"))
        elif (word >> 28) != 0xF and (word & 0x0FF00000) == 0x03400000:
            register, high = (word >> 12) & 0xF, ((word >> 4) & 0xF000) | (word & 0xFFF)
            near = low.get(register)
            value = (high << 16) | (near[1] if near and address - near[0] <= 32 else 0)
            loaded[register] = (address, value)
            constants.append((address, value, "movw/movt" if near else "movt"))
        else:
            value = rotated_immediate(word)
            if value is None:
                continue
            opcode, source = (word >> 21) & 0xF, (word >> 16) & 0xF
            before = loaded.get(source)
            if value in deltas and opcode == 4 and before and before[1] == defs["PAYLOAD_MAGIC0"] and \
                    address - before[0] <= 16:
                constants.append((address, (before[1] + value) & 0xFFFFFFFF, "add-magic"))
            elif value in (code_low, code_high) and opcode in (4, 12):   # add / orr
                halves[address] = value
                constants.append((address, value, "code-half"))
            else:
                constants.append((address, value, "immediate"))
    for address, value in halves.items():    # each half needs the other one within 4 instructions
        other = code_high if value == code_low else code_low
        if not any(halves.get(address + step) == other for step in range(-16, 20, 4)):
            constants.append((address, value, "lone-half"))
    big = [(a, v, how, "half of PAYLOAD_CODE, paired" if how == "code-half" else
            None if how == "lone-half" else allowed(v))
           for a, v, how in constants if not (v < 0x10000 or v >= 0xFFFF0000)]
    open(work + "/payload.consts.txt", "w").write(
        "\n".join("0x%05x  0x%08x  %-10s %s" % (a, v, how, why or "NOT ALLOWED") for a, v, how, why in big) + "\n")
    refused = [(a, v) for a, v, how, why in big if why is None]
    names = [name for *_, name in DEVICES]
    kpss = sorted(set(v for a, v, how, why in big if why in names))
    check(not refused, "check: constants: constants >= 0x10000 in the code: %d, all on the allow list (%s)%s"
         % (len(big), ", ".join(sorted(set(why for *_, why in big if why))),
            "" if not refused else "; NOT ALLOWED: " + ", ".join("0x%08x@0x%x" % (v, a) for a, v in refused[:6])))
    bases = sorted(first for first, *_ in DEVICES)
    check(kpss == bases, "check: device-address: the device address constants are exactly %s (found %s); offsets are added at run time"
         % ([hex(v) for v in bases], [hex(v) for v in kpss]))
    hits = []
    for offset in range(0, len(image) - 3):
        value = struct.unpack_from("<I", image, offset)[0]
        for first, last, name in FORBIDDEN_PAGES:
            if first <= value <= last:
                hits.append("0x%08x at 0x%x (%s)" % (value, offset, name))
    for address, word, is_code in words:  # halves of a movw/movt pair that would start such an address
        if is_code and (word >> 28) != 0xF and (word & 0x0FF00000) == 0x03400000:
            high = ((word >> 4) & 0xF000) | (word & 0xFFF)
            if high in {first >> 16 for first, *_ in FORBIDDEN_PAGES}:
                hits.append("movt #0x%04x at 0x%x" % (high, address))
    check(not hits, "check: forbidden-pages: no forbidden-page value at any byte offset of the %d-byte file, no movt half of one: %s"
         % (len(image), hits[:4] if hits else "0 hits"))

    # ---- check group 5: template header and layout
    def word_at(offset):
        return struct.unpack_from("<I", image, offset)[0]
    file_size, mem_size = elf.symbol("__payload_file_size"), elf.symbol("__payload_mem_size")
    branch = word_at(0)
    target = 8 + 4 * (branch & 0xFFFFFF)
    checks = [
        ((branch & 0xFF000000) == 0xEA000000 and target == hdr == start, "entry branch goes to _start at 0x%x" % hdr),
        (word_at(defs["H_MAGIC0"]) == defs["PAYLOAD_MAGIC0"] and word_at(defs["H_MAGIC1"]) == defs["PAYLOAD_MAGIC1"], "magic"),
        (word_at(defs["H_VERSION"]) == defs["PAYLOAD_VERSION_TZ" if tz else "PAYLOAD_VERSION"] and
         word_at(defs["H_HDR_SIZE"]) == hdr, "version %d, header size" % word_at(defs["H_VERSION"])),
        (word_at(defs["H_FILE_SIZE"]) == file_size == len(image) and file_size % 4 == 0, "file size 0x%x" % file_size),
        (word_at(defs["H_MEM_SIZE"]) == mem_size and mem_size % 0x1000 == 0 and mem_size <= 0x40000, "mem size 0x%x" % mem_size),
        (image[defs["H_CHECKSUM"]:hdr] == bytes(hdr - defs["H_CHECKSUM"]), "fill area 0x%x..0x%x is zero" % (defs["H_CHECKSUM"], hdr)),
        (elf.symbol("payload_vectors") % 32 == 0, "vectors 32-byte aligned"),
        (elf.sections[".stack"]["size"] >= 0x1000 and
         elf.sections[".stack"]["addr"] + elf.sections[".stack"]["size"] == mem_size, "stack %d bytes at the top"
         % elf.sections[".stack"]["size"]),
        (elf.sections[".bss"]["addr"] >= file_size and rodata["addr"] + rodata["size"] == file_size, "state above the file image"),
        (defs["H_SEG"] + defs["MAX_SEG"] * defs["SEG_SIZE"] == defs["H_DENY"] and
         defs["H_DENY"] + defs["MAX_DENY"] * defs["DENY_SIZE"] == defs["H_RT"] and
         defs["H_RT"] + defs["H_RT_SIZE"] == hdr and
         defs["H_RT_WORDS"] + 4 * defs["RT_WORDS"] <= hdr, "header tables fit"),
    ]
    if tz:
        table, state = elf.sections.get(".tztab"), elf.sections[".bss"]
        checks += [
            (table is not None and table["addr"] == file_size and table["size"] == defs["TZ_TAB_BYTES"] and
             state["addr"] == file_size + defs["TZ_TAB_BYTES"], "token table 0x%x bytes at the file size, state right above it"
             % defs["TZ_TAB_BYTES"]),
            (state["size"] <= 0x100, "state block %d bytes" % state["size"]),
            (defs["TZ_TAB_TOKENS"] + defs["TZ_MAX_TOKENS"] * defs["TZ_TOKEN_BYTES"] <= defs["TZ_TAB_BYTES"] and
             defs["H_TZ_WIN_LO"] == defs["H_DENY"] + (defs["MAX_DENY"] - 1) * defs["DENY_SIZE"] and
             defs["H_TZ_COUNT"] + 4 <= defs["H_SEG"] and defs["TZ_KNOWN_MASK"] == defs["F_KNOWN_MASK"] | defs["F_TZ_PET"],
             "table, window slot and schedule words fit"),
        ]
    else:
        checks.append((".tztab" not in elf.sections, "no token table section"))
    failed = [name for ok, name in checks if not ok]
    check(not failed, "check: header-layout: template header and layout: %s"
         % ("; ".join(name for _, name in checks) if not failed else "FAILED: " + "; ".join(failed)))

    sys.exit(0 if all(results) else 1)


main()
