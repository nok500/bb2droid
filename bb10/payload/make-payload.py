#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Fills the header of a payload template and writes the blob the loader copies.

    make-payload.py build --preset hold|hold-quick|hold-long|kernel|hold-tzpet|hold-tzpet-long -o <blob> [options]     (see `build -h`)
                                        hold, hold-quick, hold-long: hold, then let the watchdog reset the phone
                                        kernel: copy the boot images into place and jump to the kernel
                                        hold-tzpet, hold-tzpet-long: as hold-long, with TrustZone watchdog pets during the hold
    make-payload.py show <blob>            decode a blob's header, verify its checksum and the policy
    make-payload.py decode <dump> [...]    after the reset: decode the word page and the text log from
                                        saved `pmem-object read` output (or raw bytes of the object)
    make-payload.py rt <blob> -o <blob2> --run-id N [--seg-src PA,...] [--word I=V ...]
                                        what the loader does on the phone (runtime area only);
                                        for host tests and as a reference for the loader
    make-payload.py tztab --export <file> -o <table> [--count N] [--left-ms N]
                                        the token table of the TrustZone pet (presets hold-tzpet, hold-tzpet-long) from the
                                        text `tzwdt-state export` writes: what the loader does on the phone,
                                        for host tests and as a reference for the loader
    make-payload.py --selftest

Every address the payload may write comes from this tool, and this tool refuses the forbidden
ones. The payload checks again at run time against the deny table this tool writes into the
header. Host only: nothing here touches the phone.

Rules enforced (a refusal exits with status 2 and writes no file):
  - device registers: the only choice is H_KPSS_BASE = 0x0208A000 (timer + watchdog) or 0
  - word page and text log: inside the free tail of preservedmem, 0xBFEFB000..0xBFFF6FFF
    (normally derived from --pmem-base, the address `pmem-object reserve` printed for this boot)
  - ring: one of the two kernel ring halves, 0xBFFF7000 or 0xBFFFB000, length 0x4000
  - relocation destinations and the entry: inside the Linux banks 0x90000000..0xBF0FFFFF or
    0xC0000000..0xFFFFFFFF, no overlap with each other or with a trace channel
  - never: below 0x80000000 (all MMIO, the IMEM page 0x2A03F000), 0x80000000..0x8FDFFFFF (SMEM,
    boot data, QNX image, modem/LPASS/TZ/EFS RAM), 0xBF1F6000..0xBF1F7FFF (reset_info, preservedmem
    TOC), 0xBFFFF000..0xBFFFFFFF (ramdump descriptor), and with --pmem-base the kernel's two areas
    of the object (+0x1000 breadcrumb page, +0x40000.. ram_console)
  - watchdog reprogramming only bite-first (bark > bite), bite between 0.25 s and 300 s
  - a hold period above 40 s is refused when pets are on (the stock bark is 49.99 s)
  - TrustZone pet (F_TZ_PET, presets hold-tzpet and hold-tzpet-long, version 2 template only): the one exception to the
    0x80000000..0x8FDFFFFF rule. The payload writes 0x44 bytes at the start of one 4 KiB page, the
    stock SCM buffer, whose address the loader supplies at run time. That page must lie in the
    window this tool writes into the header, and the window must be a page-aligned part of one
    QNX sysram range below the Linux banks (0x81CC5000..0x86432FFF, 0x8EC00000..0x8F6FFFFF,
    0x8F800000..0x8FAFFFFF): never SMEM, boot data, the QNX image, modem, LPASS, TZ or EFS RAM

The addresses above are the Classic's (MSM8960). The device profile (DEVICE, default classic)
gives every memory range, and its DEV_SOC_* line the SoC. On an MSM8974 (the Passport):
  - device registers: H_KPSS_BASE = 0xF9017000 (the AP watchdog page) or 0; the payload's clock is
    the MPM sleep counter, 33 ticks per millisecond, and the timer period is always 0 (the
    counter wraps at 2^32)
  - no watchdog reprogramming (hold-quick, --bite-ms, --jump-bite-s, the fallback): the stock
    sequence of that SoC is not known, so the payload only pets
  - a hold period above 20 s is refused when pets are on (the stock bark is 25 s)
  - the templates are out/<device>/payload.bin and payload-tz.bin, and a template built for the
    other SoC is refused
  - no TrustZone pet while the profile has no SCM buffer windows
"""
import argparse
import hashlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
# The memory policy of the device: devices/$DEVICE/bb10/payload-policy.py (DEVICE defaults to classic).
DEVICE = os.environ.get("DEVICE", "classic")
PROFILE_DIR = os.path.join(os.path.dirname(os.path.dirname(HERE)), "devices", DEVICE, "bb10")
OUT = os.path.join(HERE, "out") if DEVICE == "classic" else os.path.join(HERE, "out", DEVICE)   # as build.sh writes them
DEFAULT_TEMPLATE = os.path.join(OUT, "payload.bin")        # version 1: hold, hold-quick, hold-long, kernel
TZ_TEMPLATE = os.path.join(OUT, "payload-tz.bin")          # version 2: hold-tzpet, hold-tzpet-long
HEADER = os.path.join(HERE, "payload", "payload.h")


def load_policy(path=os.path.join(PROFILE_DIR, "payload-policy.py")):
    names = {}
    exec(compile(open(path).read(), path, "exec"), names)
    return names


_policy = load_policy()
RAM_LO, RAM_LAST = _policy["RAM_LO"], _policy["RAM_LAST"]
HARD_DENY = _policy["HARD_DENY"]              # ranges a blob never writes
PMEM_TAIL = _policy["PMEM_TAIL"]              # where the trace object must lie
RING_HALVES, RING_LEN = _policy["RING_HALVES"], _policy["RING_LEN"]
RING_MAGIC_ACTIVE = 0xBEEFEEEE
SCM_WINDOWS, SCM_DENY = _policy["SCM_WINDOWS"], _policy["SCM_DENY"]    # SCM_WINDOWS empty: no TrustZone pet
LINUX_BANKS = _policy["LINUX_BANKS"]          # the memory banks the Linux kernel is given (ATAG_MEM)
TZ_PERIOD_MIN_MS = 10000
# layout of the preserved-memory object shared with the loader and the kernel: offsets from --pmem-base
PMEM_WORDS = (0x00000, 0x1000)
PMEM_KERNEL_CRUMB = (0x01000, 0x1000)         # Linux breadcrumb page: never written by the payload
PMEM_LOG = (0x02000, 0x3E000)
PMEM_RAMCON = (0x40000, 0x40000)              # Linux ram_console: never written by the payload
PMEM_SIZE = 0x80000
WDT_HZ = 32768
BITE_MIN, BITE_MAX = 0x1FFF, 300 * WDT_HZ     # 0.25 s (the value the stock software uses for a quick reset) .. 300 s
BB_BARK, BB_BITE = 0x4FFD8, 0x1FFF            # the stock quick-reset setting: bark 10 s, bite 0.25 s

# The SoC, from the device profile's DEV_SOC_* line (the one build.sh reads), and what follows from it.
_c_profile = open(os.path.join(PROFILE_DIR, "device-profile.h")).read()
_socs = [soc for soc in ("msm8960", "msm8974") if re.search(r"^#define DEV_SOC_%s 1$" % soc.upper(), _c_profile, re.M)]
if len(_socs) != 1:
    raise SystemExit("%s/device-profile.h must name one SoC the payload is written for (DEV_SOC_MSM8960, DEV_SOC_MSM8974)"
                     % PROFILE_DIR)
SOC = _socs[0]
if SOC == "msm8960":
    STOCK_BARK_S, STOCK_BITE_S = 49.99, 54.99
    TICKS_PER_MS = 6750                       # DGT, 6.75 MHz
    HOLD_PERIOD_MAX_MS = 40000
    WDT_NAME = "KPSS watchdog registers"
else:
    STOCK_BARK_S, STOCK_BITE_S = 25.0, 26.0   # measured on a Passport: bark 0xC8000, bite 0xD0000
    TICKS_PER_MS = 33                         # MPM sleep counter, 32768 Hz: waits are 0.7 % long
    HOLD_PERIOD_MAX_MS = 20000
    WDT_NAME = "the AP watchdog's RST register"
REPROGRAM_FLAGS = ("F_WDT_FINAL_REPROGRAM", "F_WDT_FALLBACK", "F_WDT_JUMP_REPROGRAM")


class Refused(Exception):
    pass


def load_defs(path=HEADER):
    defs = {}
    for line in open(path):
        match = re.match(r"#define\s+([A-Za-z][A-Za-z0-9_]*)\s+(0x[0-9A-Fa-f]+|\d+)\b", line)
        if match:
            defs[match.group(1)] = int(match.group(2), 0)
    return defs


D = load_defs()
# The one device page whose base the header names (H_KPSS_BASE), and the high halves of the device
# addresses a template of each SoC loads with movt; a template for the other SoC is refused.
DEVICE_BASE = D["KPSS_BASE"] if SOC == "msm8960" else D["M74_WDT_BASE"]
SOC_MOVT = {"msm8960": {D["KPSS_BASE"] >> 16}, "msm8974": {D["M74_WDT_BASE"] >> 16, D["M74_MPM_BASE"] >> 16}}


def rol1(value):
    return ((value << 1) | (value >> 31)) & 0xFFFFFFFF


def sum_words(h, data):
    for (word,) in struct.iter_unpack("<I", data):
        h = (rol1(h) + word) & 0xFFFFFFFF
    return h


def segment_sum(data):
    """Checksum of a relocation segment (payload.c sum_bytes): a 1..3 byte tail is zero padded."""
    return sum_words(0, data + bytes(-len(data) % 4))


def blob_checksum(blob):
    """Over [0, H_RT) with H_CHECKSUM as 0 and [PAYLOAD_HDR_SIZE, file_size)."""
    head = bytearray(blob[:D["H_RT"]])
    struct.pack_into("<I", head, D["H_CHECKSUM"], 0)
    return sum_words(sum_words(0, bytes(head)), blob[D["PAYLOAD_HDR_SIZE"]:])


def posix_cksum(data):
    """BB10's `cksum` (POSIX CRC), to compare a pushed blob where the phone has no sha256 tool."""
    crc = 0
    table = []
    for i in range(256):
        value = i << 24
        for _ in range(8):
            value = ((value << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if value & 0x80000000 else (value << 1) & 0xFFFFFFFF
        table.append(value)
    for byte in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[(crc >> 24) ^ byte]
    length = len(data)
    while length:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[(crc >> 24) ^ (length & 0xFF)]
        length >>= 8
    return crc ^ 0xFFFFFFFF


def get(blob, offset):
    return struct.unpack_from("<I", blob, offset)[0]


def put(blob, offset, value):
    if not 0 <= value <= 0xFFFFFFFF:
        raise Refused("value out of 32 bits at header offset 0x%x: %r" % (offset, value))
    struct.pack_into("<I", blob, offset, value)


def hits(a, b):
    return a[0] <= b[1] and b[0] <= a[1]


def span(first, length, what):
    if length <= 0 or first < 0 or first + length - 1 > 0xFFFFFFFF:
        raise Refused("%s: bad range 0x%x+0x%x" % (what, first, length))
    return (first, first + length - 1)


def inside(rng, windows):
    return any(low <= rng[0] and rng[1] <= high for low, high in windows)


VERSIONS = (D["PAYLOAD_VERSION"], D["PAYLOAD_VERSION_TZ"])


def check_template(template):
    hdr = D["PAYLOAD_HDR_SIZE"]
    if len(template) < hdr + 16 or len(template) % 4:
        raise Refused("template: bad size %d" % len(template))
    if get(template, D["H_MAGIC0"]) != D["PAYLOAD_MAGIC0"] or get(template, D["H_MAGIC1"]) != D["PAYLOAD_MAGIC1"]:
        raise Refused("template: magic missing (not a payload payload)")
    if get(template, D["H_VERSION"]) not in VERSIONS or get(template, D["H_HDR_SIZE"]) != hdr:
        raise Refused("template: version/header size differ from payload.h")
    if get(template, D["H_FILE_SIZE"]) != len(template):
        raise Refused("template: H_FILE_SIZE 0x%x != file length 0x%x" % (get(template, D["H_FILE_SIZE"]), len(template)))
    mem = get(template, D["H_MEM_SIZE"])
    if mem % 0x1000 or mem < len(template) or mem > 0x40000:
        raise Refused("template: bad H_MEM_SIZE 0x%x" % mem)
    if template[D["H_CHECKSUM"]:hdr] != bytes(hdr - D["H_CHECKSUM"]):
        raise Refused("template: the fill area is not zero (already a blob?)")
    if template_socs(template) != [SOC]:
        raise Refused("template: built for %s, the device profile (%s) is %s"
                      % (" and ".join(template_socs(template)) or "no known SoC", DEVICE, SOC))


def template_socs(template):
    """The SoCs whose device addresses the template's code loads (the high halves of its movt
    instructions). static-checks.py has made sure each template names exactly its SoC's pages."""
    halves = set()
    for offset in range(D["PAYLOAD_HDR_SIZE"], len(template) - 3, 4):
        word = get(template, offset)
        if (word >> 28) != 0xF and (word & 0x0FF00000) == 0x03400000:
            halves.add(((word >> 4) & 0xF000) | (word & 0xFFF))
    return [soc for soc in sorted(SOC_MOVT) if SOC_MOVT[soc] <= halves]


def deny_table(cfg):
    table = list(HARD_DENY)
    if cfg.get("pmem_base"):
        base = cfg["pmem_base"]
        table.append((base + PMEM_KERNEL_CRUMB[0], base + sum(PMEM_KERNEL_CRUMB) - 1, "Linux breadcrumb page of the pmem object"))
        table.append((base + PMEM_RAMCON[0], base + sum(PMEM_RAMCON) - 1, "Linux ram_console of the pmem object"))
    table += [(first, last, "extra deny") for first, last in cfg.get("extra_deny", [])]
    limit = D["MAX_DENY"] - (1 if cfg["flags"] & D["F_TZ_PET"] else 0)    # the last slot holds the SCM window
    if len(table) > limit:
        raise Refused("too many deny ranges (%d > %d)" % (len(table), limit))
    return table


def validate(cfg):
    """Raises Refused. Returns (deny table, list of (name, first, last) the payload may write)."""
    deny = deny_table(cfg)
    targets = []

    def target(name, first, length, windows, why):
        rng = span(first, length, name)
        if first & 3:
            raise Refused("%s: 0x%08x is not word aligned" % (name, first))
        for low, high, text in deny:
            if hits(rng, (low, high)):
                raise Refused("%s 0x%08x..0x%08x touches a forbidden range 0x%08x..0x%08x (%s)"
                              % (name, rng[0], rng[1], low, high, text))
        if not inside(rng, windows):
            raise Refused("%s 0x%08x..0x%08x is outside %s" % (name, rng[0], rng[1], why))
        for other, first2, last2 in targets:
            if hits(rng, (first2, last2)):
                raise Refused("%s 0x%08x..0x%08x overlaps %s" % (name, rng[0], rng[1], other))
        targets.append((name, rng[0], rng[1]))
        return rng

    if cfg["kpss_base"] not in (0, DEVICE_BASE):
        raise Refused("device register block 0x%08x: only 0x%08x (%s) or 0 is allowed"
                      % (cfg["kpss_base"], DEVICE_BASE, "KPSS timer/watchdog" if SOC == "msm8960" else "AP watchdog page"))
    if SOC == "msm8974":
        reprogram = [name for name in REPROGRAM_FLAGS if cfg["flags"] & D[name]]
        if reprogram:
            raise Refused("%s: no watchdog reprogramming on the MSM8974 (its stock sequence is not known)"
                          % " ".join(reprogram))
        if cfg["timer_period"]:
            raise Refused("timer period %d: the MPM counter wraps at 2^32 only (0)" % cfg["timer_period"])
    version = cfg.get("version", D["PAYLOAD_VERSION"])
    known = D["TZ_KNOWN_MASK"] if version == D["PAYLOAD_VERSION_TZ"] else D["F_KNOWN_MASK"]
    if cfg["flags"] & ~known:
        raise Refused("unknown flag bits 0x%x for a version %d template%s" % (cfg["flags"] & ~known, version,
                      " (F_TZ_PET needs out/payload-tz.bin)" if cfg["flags"] & ~known == D["F_TZ_PET"] else ""))
    pmem = cfg.get("pmem_base")
    if pmem:
        obj = span(pmem, PMEM_SIZE, "pmem object")
        if pmem & 0xFFF or not inside(obj, [PMEM_TAIL]):
            raise Refused("--pmem-base 0x%08x: the 0x%x-byte object must lie in the free preservedmem tail "
                          "0x%08x..0x%08x" % (pmem, PMEM_SIZE, PMEM_TAIL[0], PMEM_TAIL[1]))
    tail = "the free preservedmem tail 0x%08x..0x%08x" % PMEM_TAIL
    if cfg["words_pa"]:
        if cfg["words_len"] < D["WORDS_BYTES"]:
            raise Refused("word page: length 0x%x < 0x%x" % (cfg["words_len"], D["WORDS_BYTES"]))
        target("word page", cfg["words_pa"], D["WORDS_BYTES"], [PMEM_TAIL], tail)
    if cfg["log_pa"]:
        if cfg["log_len"] < D["LOG_MIN"]:
            raise Refused("text log: length 0x%x < 0x%x" % (cfg["log_len"], D["LOG_MIN"]))
        target("text log", cfg["log_pa"], cfg["log_len"], [PMEM_TAIL], tail)
    if cfg["ring_pa"]:
        if cfg["ring_pa"] not in RING_HALVES or cfg["ring_len"] != RING_LEN:
            raise Refused("ring 0x%08x+0x%x: must be a kernel ring half (0x%08x or 0x%08x, length 0x%x)"
                          % (cfg["ring_pa"], cfg["ring_len"], RING_HALVES[0], RING_HALVES[1], RING_LEN))
        if not 0 < cfg["ring_budget"] <= 4096:
            raise Refused("ring budget %d: 1..4096 bytes (the ring is the kernel's log)" % cfg["ring_budget"])
        target("ring half", cfg["ring_pa"], RING_LEN, [(RING_HALVES[0], RING_HALVES[1] + RING_LEN - 1)], "the kernel ring")
    if not 1 <= cfg["ticks_per_ms"] <= 1000000:
        raise Refused("ticks per ms %d out of range" % cfg["ticks_per_ms"])
    if cfg["stuck_limit"] < 16 or cfg["iter_cap_per_ms"] < 16:
        raise Refused("stuck limit and iteration cap must be at least 16")
    if cfg["flags"] & D["F_WDT_PET"] and cfg["hold_count"] and cfg["hold_period_ms"] > HOLD_PERIOD_MAX_MS:
        raise Refused("hold period %d ms: above %d s with pets on (the stock bark is %.2f s)"
                      % (cfg["hold_period_ms"], HOLD_PERIOD_MAX_MS // 1000, STOCK_BARK_S))
    if cfg["hold_count"] and not cfg["hold_period_ms"]:
        raise Refused("hold period 0 with a hold count")
    if not 1 <= cfg["final_tick_ms"] <= 10000:
        raise Refused("final tick %d ms: 1..10000" % cfg["final_tick_ms"])

    def wdt(name, bark, bite):
        if not (BITE_MIN <= bite <= BITE_MAX and bark > bite):
            raise Refused("%s: bark 0x%x / bite 0x%x refused (bite-first only: bark > bite, bite 0x%x..0x%x)"
                          % (name, bark, bite, BITE_MIN, BITE_MAX))
    if cfg["flags"] & (D["F_WDT_FINAL_REPROGRAM"] | D["F_WDT_FALLBACK"]):
        wdt("quick-bite values", cfg["wdt_bark"], cfg["wdt_bite"])
    if cfg["flags"] & D["F_WDT_JUMP_REPROGRAM"]:
        wdt("jump watchdog values", cfg["jump_wdt_bark"], cfg["jump_wdt_bite"])
    if cfg["flags"] & (D["F_WDT_PET"] | D["F_WDT_FINAL_REPROGRAM"] | D["F_WDT_FALLBACK"] |
                       D["F_WDT_JUMP_PET"] | D["F_WDT_JUMP_REPROGRAM"]) and not cfg["kpss_base"]:
        raise Refused("watchdog flags without the %s" % ("KPSS block" if SOC == "msm8960" else "watchdog page"))

    segs = cfg["segs"]
    if len(segs) > D["MAX_SEG"]:
        raise Refused("too many segments (%d > %d)" % (len(segs), D["MAX_SEG"]))
    banks = "the Linux banks " + ", ".join("0x%08x..0x%08x" % bank for bank in LINUX_BANKS)
    entry_ok = False
    for i, (dst, data) in enumerate(segs):
        rng = target("segment %d" % i, dst, data if isinstance(data, int) else len(data), LINUX_BANKS, banks)
        entry_ok = entry_ok or rng[0] <= cfg["entry_pa"] <= rng[1]
    if cfg["entry_pa"]:
        if cfg["entry_pa"] & 3:
            raise Refused("entry 0x%08x: not word aligned (ARM state only)" % cfg["entry_pa"])
        if segs and not entry_ok:
            raise Refused("entry 0x%08x is outside every segment" % cfg["entry_pa"])
        if not segs:
            target("entry (no segment)", cfg["entry_pa"], 4, LINUX_BANKS, banks)
            targets.pop()
    elif segs:
        raise Refused("segments without an entry address")
    if cfg["flags"] & (D["F_WDT_JUMP_PET"] | D["F_WDT_JUMP_REPROGRAM"]) and not cfg["entry_pa"]:
        raise Refused("jump watchdog flags without an entry address")

    schedule = (cfg["tz_first_ms"], cfg["tz_period_ms"], cfg["tz_count"], cfg["tz_tries"])
    if not cfg["flags"] & D["F_TZ_PET"]:
        if any(schedule) or cfg["tz_window"]:
            raise Refused("TrustZone pet schedule or window without F_TZ_PET")
        return deny, targets
    first_ms, period_ms, count, tries = schedule
    if not SCM_WINDOWS:
        raise Refused("TrustZone pets: the %s profile has no SCM buffer windows (not measured)" % DEVICE)
    if not cfg["kpss_base"] or not cfg["hold_count"]:
        raise Refused("TrustZone pets need the KPSS block (the clock) and a hold: they are sent between heartbeats")
    if not 1 <= count <= D["TZ_MAX_TOKENS"]:
        raise Refused("TrustZone pets: %d (1..%d)" % (count, D["TZ_MAX_TOKENS"]))
    if not 1 <= tries <= 0xFFFFFF:
        raise Refused("smc instructions per TrustZone pet: %d (1..0xffffff)" % tries)
    if count > 1 and period_ms < TZ_PERIOD_MIN_MS:
        raise Refused("TrustZone pet period %d ms: at least %d ms" % (period_ms, TZ_PERIOD_MIN_MS))
    last_ms = first_ms + (count - 1) * period_ms
    if last_ms > cfg["hold_count"] * cfg["hold_period_ms"]:
        raise Refused("the last TrustZone pet is due %d ms after entry, the hold ends at %d ms"
                      % (last_ms, cfg["hold_count"] * cfg["hold_period_ms"]))
    if not cfg["tz_window"]:
        raise Refused("TrustZone pets without a window for the SCM buffer page")
    low, high = cfg["tz_window"]
    if low & 0xFFF or (high + 1) & 0xFFF or high < low:
        raise Refused("SCM buffer window 0x%08x..0x%08x: not whole 4 KiB pages" % (low, high))
    if not inside((low, high), SCM_WINDOWS):
        raise Refused("SCM buffer window 0x%08x..0x%08x is outside the QNX sysram ranges %s"
                      % (low, high, ", ".join("0x%08x..0x%08x" % window for window in SCM_WINDOWS)))
    for index, (first, last, text) in enumerate(deny):
        if index != SCM_DENY and hits((low, high), (first, last)):
            raise Refused("SCM buffer window 0x%08x..0x%08x touches a forbidden range 0x%08x..0x%08x (%s)"
                          % (low, high, first, last, text))
    for other, first, last in targets:
        if hits((low, high), (first, last)):
            raise Refused("SCM buffer window 0x%08x..0x%08x overlaps %s" % (low, high, other))
    targets.append(("one SCM buffer page (address from the loader) inside", low, high))
    return deny, targets


FIELDS = [("H_FLAGS", "flags"), ("H_KPSS_BASE", "kpss_base"), ("H_TICKS_PER_MS", "ticks_per_ms"),
          ("H_TIMER_PERIOD", "timer_period"), ("H_ITER_CAP_PER_MS", "iter_cap_per_ms"),
          ("H_STUCK_LIMIT", "stuck_limit"), ("H_WORDS_PA", "words_pa"), ("H_WORDS_LEN", "words_len"),
          ("H_RING_PA", "ring_pa"), ("H_RING_LEN", "ring_len"), ("H_RING_MAGIC", "ring_magic"),
          ("H_RING_BUDGET", "ring_budget"), ("H_RING_EVERY", "ring_every"),
          ("H_HOLD_PERIOD_MS", "hold_period_ms"), ("H_HOLD_COUNT", "hold_count"),
          ("H_HOLD_RECORD_EVERY", "hold_record_every"), ("H_FINAL_TICK_MS", "final_tick_ms"),
          ("H_FINAL_WAIT_MS", "final_wait_ms"), ("H_FINAL_RING_EVERY", "final_ring_every"),
          ("H_WDT_BARK", "wdt_bark"), ("H_WDT_BITE", "wdt_bite"), ("H_ENTRY_PA", "entry_pa"),
          ("H_ENTRY_R0", "entry_r0"), ("H_ENTRY_R1", "entry_r1"), ("H_ENTRY_R2", "entry_r2"),
          ("H_JUMP_WDT_BARK", "jump_wdt_bark"), ("H_JUMP_WDT_BITE", "jump_wdt_bite"),
          ("H_LOG_PA", "log_pa"), ("H_LOG_LEN", "log_len"),
          ("H_TZ_FIRST_MS", "tz_first_ms"), ("H_TZ_PERIOD_MS", "tz_period_ms")]


def make_blob(template, cfg):
    template = bytes(template)
    check_template(template)
    cfg = dict(cfg, version=get(template, D["H_VERSION"]))
    deny, targets = validate(cfg)
    blob = bytearray(template)
    for name, key in FIELDS:
        put(blob, D[name], cfg[key])
    if cfg["flags"] & D["F_TZ_PET"]:
        put(blob, D["H_TZ_COUNT"], cfg["tz_count"] | cfg["tz_tries"] << 8)
        put(blob, D["H_TZ_WIN_LO"], cfg["tz_window"][0])
        put(blob, D["H_TZ_WIN_LAST"], cfg["tz_window"][1])
    put(blob, D["H_NSEG"], len(cfg["segs"]))
    put(blob, D["H_NDENY"], len(deny))
    put(blob, D["H_RAM_LO"], RAM_LO)
    put(blob, D["H_RAM_LAST"], RAM_LAST)
    put(blob, D["H_SEG_OFF"], D["H_SEG"])
    put(blob, D["H_DENY_OFF"], D["H_DENY"])
    put(blob, D["H_RT_OFF"], D["H_RT"])
    put(blob, D["H_RT_SIZE_F"], D["H_RT_SIZE"])
    for i, (dst, data) in enumerate(cfg["segs"]):
        at = D["H_SEG"] + i * D["SEG_SIZE"]
        put(blob, at + D["SEG_DST"], dst)
        put(blob, at + D["SEG_LEN"], len(data))
        put(blob, at + D["SEG_SUM"], segment_sum(data))
    for i, (first, last, _) in enumerate(deny):
        put(blob, D["H_DENY"] + i * D["DENY_SIZE"], first)
        put(blob, D["H_DENY"] + i * D["DENY_SIZE"] + 4, last)
    put(blob, D["H_CHECKSUM"], blob_checksum(bytes(blob)))
    return bytes(blob), deny, targets


def fill_runtime(blob, run_id, seg_src=(), words=None):
    """What the loader does on the phone: the runtime area only (not under the checksum)."""
    blob = bytearray(blob)
    if len(seg_src) > D["MAX_SEG"]:
        raise Refused("too many segment sources")
    put(blob, D["H_RT_MAGIC"], D["PAYLOAD_RT_MAGIC"])
    put(blob, D["H_RT_RUN_ID"], run_id)
    for i, src in enumerate(seg_src):
        put(blob, D["H_RT_SEG_SRC"] + 4 * i, src)
    for index, value in (words or {}).items():
        if not 0 <= index < D["RT_WORDS"]:
            raise Refused("runtime word index %d" % index)
        put(blob, D["H_RT_WORDS"] + 4 * index, value)
    return bytes(blob)


def check_policy(blob):
    """Validates a finished blob again from its header alone: the fixed deny ranges are there and
    every write target obeys the rules of validate(). A blob edited by hand with a recomputed
    checksum is caught here, not by the payload (its deny table is header data). The loader should
    repeat these checks on the phone (README, "What the loader checks again")."""
    g = lambda name: get(blob, D[name])
    ndeny, nseg = g("H_NDENY"), g("H_NSEG")
    if ndeny > D["MAX_DENY"] or nseg > D["MAX_SEG"]:
        raise Refused("policy: table sizes (%d deny, %d segments)" % (ndeny, nseg))
    deny = [(get(blob, D["H_DENY"] + D["DENY_SIZE"] * i), get(blob, D["H_DENY"] + D["DENY_SIZE"] * i + 4))
            for i in range(ndeny)]
    if deny[:len(HARD_DENY)] != [(first, last) for first, last, _ in HARD_DENY]:
        raise Refused("policy: the first %d deny ranges are not the fixed ones" % len(HARD_DENY))
    if g("H_RAM_LO") != RAM_LO or g("H_RAM_LAST") != RAM_LAST:
        raise Refused("policy: RAM window 0x%08x..0x%08x" % (g("H_RAM_LO"), g("H_RAM_LAST")))
    if (g("H_SEG_OFF"), g("H_DENY_OFF"), g("H_RT_OFF"), g("H_RT_SIZE_F")) != (D["H_SEG"], D["H_DENY"], D["H_RT"], D["H_RT_SIZE"]):
        raise Refused("policy: table offsets")
    cfg = base_config()
    for name, key in FIELDS:
        cfg[key] = g(name)
    cfg["segs"] = [(get(blob, D["H_SEG"] + D["SEG_SIZE"] * i), get(blob, D["H_SEG"] + D["SEG_SIZE"] * i + D["SEG_LEN"]))
                   for i in range(nseg)]
    cfg["extra_deny"] = deny[len(HARD_DENY):]
    cfg["version"] = g("H_VERSION")
    cfg["tz_count"], cfg["tz_tries"] = g("H_TZ_COUNT") & 0xFF, g("H_TZ_COUNT") >> 8
    if g("H_FLAGS") & D["F_TZ_PET"]:
        cfg["tz_window"] = (g("H_TZ_WIN_LO"), g("H_TZ_WIN_LAST"))
    try:
        validate(cfg)
    except Refused as error:
        raise Refused("policy: %s" % error)


def flag_names(flags):
    return [name for name, value in sorted(D.items()) if name.startswith("F_") and name != "F_KNOWN_MASK" and flags & value]


def describe(blob):
    """Text summary of a blob's header. Raises Refused when the blob is not usable."""
    hdr = D["PAYLOAD_HDR_SIZE"]
    if len(blob) < hdr or get(blob, D["H_MAGIC0"]) != D["PAYLOAD_MAGIC0"] or get(blob, D["H_MAGIC1"]) != D["PAYLOAD_MAGIC1"]:
        raise Refused("not a payload blob (magic)")
    if get(blob, D["H_VERSION"]) not in VERSIONS:
        raise Refused("header version %d, this tool knows %s" % (get(blob, D["H_VERSION"]), VERSIONS))
    if get(blob, D["H_FILE_SIZE"]) != len(blob):
        raise Refused("H_FILE_SIZE 0x%x != length 0x%x" % (get(blob, D["H_FILE_SIZE"]), len(blob)))
    stored, computed = get(blob, D["H_CHECKSUM"]), blob_checksum(blob)
    if stored != computed:
        raise Refused("checksum: header 0x%08x, computed 0x%08x" % (stored, computed))
    check_policy(blob)
    g = lambda name: get(blob, D[name])
    flags = g("H_FLAGS")
    lines = [
        "blob          %d bytes, mem_size 0x%x, header v%d, checksum 0x%08x ok" % (len(blob), g("H_MEM_SIZE"), g("H_VERSION"), stored),
        "policy        ok (deny table and every write target re-validated from the header)",
        "sha256        %s" % hashlib.sha256(blob).hexdigest(),
        "cksum         %d %d" % (posix_cksum(blob), len(blob)),
        "flags         0x%03x %s" % (flags, " ".join(flag_names(flags)) or "-"),
        "kpss          0x%08x  ticks/ms %d  period %s  iter cap/ms %d  stuck limit %d"
        % (g("H_KPSS_BASE"), g("H_TICKS_PER_MS"), g("H_TIMER_PERIOD") or "auto (MATCH)", g("H_ITER_CAP_PER_MS"), g("H_STUCK_LIMIT"))
        if SOC == "msm8960" else
        "watchdog      0x%08x  clock MPM counter 0x%08x  ticks/ms %d  iter cap/ms %d  stuck limit %d"
        % (g("H_KPSS_BASE"), D["M74_MPM_BASE"], g("H_TICKS_PER_MS"), g("H_ITER_CAP_PER_MS"), g("H_STUCK_LIMIT")),
        "word page     %s" % ("0x%08x (0x%x bytes used)" % (g("H_WORDS_PA"), D["WORDS_BYTES"]) if g("H_WORDS_PA") else "off"),
        "text log      %s" % ("0x%08x..0x%08x" % (g("H_LOG_PA"), g("H_LOG_PA") + g("H_LOG_LEN") - 1) if g("H_LOG_PA") else "off"),
        "ring          %s" % ("0x%08x len 0x%x magic 0x%08x budget %d bytes, every %d beat(s) / %d tick(s)"
                              % (g("H_RING_PA"), g("H_RING_LEN"), g("H_RING_MAGIC"), g("H_RING_BUDGET"),
                                 g("H_RING_EVERY"), g("H_FINAL_RING_EVERY")) if g("H_RING_PA") else "off"),
        "hold          %d x %d ms, record every %d" % (g("H_HOLD_COUNT"), g("H_HOLD_PERIOD_MS"), g("H_HOLD_RECORD_EVERY")),
        "final         tick %d ms, NOBITE after %d ms" % (g("H_FINAL_TICK_MS"), g("H_FINAL_WAIT_MS")),
        "quick bite    bark 0x%x (%.2f s) bite 0x%x (%.2f s)" % (g("H_WDT_BARK"), g("H_WDT_BARK") / WDT_HZ, g("H_WDT_BITE"), g("H_WDT_BITE") / WDT_HZ),
        "entry         %s" % ("0x%08x r0=0x%x r1=0x%x (%d) r2=0x%08x" % (g("H_ENTRY_PA"), g("H_ENTRY_R0"), g("H_ENTRY_R1"), g("H_ENTRY_R1"), g("H_ENTRY_R2"))
                              if g("H_ENTRY_PA") else "none (wait for the bite)"),
    ]
    if flags & D["F_TZ_PET"]:
        count, first_ms, period_ms = g("H_TZ_COUNT") & 0xFF, g("H_TZ_FIRST_MS"), g("H_TZ_PERIOD_MS")
        lines.append("trustzone pet %d pet(s): %s ms after entry%s; at most %d smc per pet"
                     % (count, ", ".join(str(first_ms + i * period_ms) for i in range(min(count, 4))),
                        ", ... %d" % (first_ms + (count - 1) * period_ms) if count > 4 else "", g("H_TZ_COUNT") >> 8))
        lines.append("scm buffer    one page inside 0x%08x..0x%08x; its address and %d token(s) come from the loader's "
                     "table (0x%x bytes at blob + 0x%x)" % (g("H_TZ_WIN_LO"), g("H_TZ_WIN_LAST"), count, D["TZ_TAB_BYTES"], len(blob)))
    for i in range(g("H_NSEG")):
        at = D["H_SEG"] + i * D["SEG_SIZE"]
        lines.append("segment %d     dst 0x%08x len 0x%x sum 0x%08x src(rt) 0x%08x"
                     % (i, get(blob, at), get(blob, at + 4), get(blob, at + 8), get(blob, D["H_RT_SEG_SRC"] + 4 * i)))
    for i in range(g("H_NDENY")):
        at = D["H_DENY"] + i * D["DENY_SIZE"]
        lines.append("deny %d        0x%08x..0x%08x" % (i, get(blob, at), get(blob, at + 4)))
    lines.append("runtime       magic 0x%08x (%s) run id 0x%08x" % (g("H_RT_MAGIC"),
                 "filled by the loader" if g("H_RT_MAGIC") == D["PAYLOAD_RT_MAGIC"] else "not filled", g("H_RT_RUN_ID")))
    pets = flags & D["F_WDT_PET"]
    hold_s = g("H_HOLD_COUNT") * g("H_HOLD_PERIOD_MS") / 1000.0
    if g("H_ENTRY_PA"):
        lines.append("timeline      hold %.1f s -> copy -> jump to 0x%08x" % (hold_s, g("H_ENTRY_PA")))
    elif flags & D["F_WDT_FINAL_REPROGRAM"]:
        lines.append("timeline      hold %.1f s -> quick bite %.2f s later" % (hold_s, g("H_WDT_BITE") / WDT_HZ))
    else:
        lines.append("timeline      hold %.1f s -> pets stop -> stock bark +%.2f s / bite +%.2f s after the last pet%s"
                     % (hold_s, STOCK_BARK_S, STOCK_BITE_S, "" if pets else " (no pets: counted from the daemon's last one)"))
    return "\n".join(lines)


# ------------------------------------------------------------------ reading the trace after the reset

def load_dump(paths, base=0):
    """{object offset: byte} from saved `pmem-object read` output ("PMEM read +0x000000: xx xx ...")
    or from raw bytes of the object starting at offset 0. Several files are merged. `base` is the
    offset of the object inside the source that was read (0xd04000 for the whole-area copy
    /var/log/preservedmem_reset_preserved.tmp.* when the object is at 0xBFEFB000)."""
    memory = {}
    for path in paths:
        data = open(path, "rb").read()
        lines = re.findall(rb"PMEM \w+ \+0x([0-9a-fA-F]+):((?: [0-9a-fA-F]{2}){1,16})", data)
        if lines:
            for offset, text in lines:
                for i, byte in enumerate(bytes.fromhex(text.decode().replace(" ", ""))):
                    memory[int(offset, 16) + i - base] = byte
        else:
            memory.update((i - base, byte) for i, byte in enumerate(data))
    return memory


def decode_trace(memory):
    """Text report of the word page (object offset PMEM_WORDS) and the text log (PMEM_LOG)."""
    stage = {value: name[3:] for name, value in D.items() if name.startswith("ST_")}
    fin = {value: name for name, value in D.items() if name.startswith("FIN_")}
    out = []

    def word(index):
        at = PMEM_WORDS[0] + 4 * index
        if any(at + i not in memory for i in range(4)):
            return None
        return sum(memory[at + i] << (8 * i) for i in range(4))

    def name(code):
        if code is not None and code >> 8 == D["PAYLOAD_CODE"] >> 8:
            number = code & 0xFF
            return "%s (0x%02x)" % (stage.get(number, "loader stage" if 0xC0 <= number <= 0xDF else "?"), number)
        return "none" if not code else "not a stage code"

    if word(0) is None:
        out.append("word page: not in the dump (read offset 0, length 1000)")
    else:
        magic = word(D["W_MAGIC"])
        out.append("word page: magic 0x%08x %s" % (magic, "ok: the payload passed its header check and wrote here"
                   if magic == D["PAYLOAD_WORDS_MAGIC"] else "MISSING: the payload did not write this page (never ran, "
                   "refused its header, or the page did not survive)"))
        out.append("  run id 0x%08x, traces %d, last stage %s value 0x%x at %d ms (raw count 0x%x)"
                   % (word(D["W_RUN_ID"]), word(D["W_SEQ"]), name(word(D["W_LAST"])), word(D["W_VALUE"]), word(D["W_MS"]), word(D["W_TRAW"])))
        reached = [stage[number] for number in sorted(stage) if word(number) == (D["PAYLOAD_CODE"] | number)]
        out.append("  payload stages reached: %s" % (" ".join(reached) or "none"))
        loader = ["0x%02x" % number for number in range(0xC0, 0xE0) if word(number) == (D["PAYLOAD_CODE"] | number)]
        out.append("  loader stages (0xC0..0xDF): %s" % (" ".join(loader) or "none"))
        if magic == D["PAYLOAD_WORDS_MAGIC"]:
            for key in sorted((k for k in D if k.startswith("AUX_")), key=lambda k: D[k]):
                count = {"AUX_RT_WORDS": 8, "AUX_SEG_SUM": 8, "AUX_TZ_PRE0": 8, "AUX_TZ_POST": 8, "AUX_TZ_INFO": 2}.get(key, 1)
                values = [word(D[key] + i) for i in range(count)]
                if any(values):
                    out.append("  %-16s %s" % (key[4:].lower(), " ".join("0x%08x" % value for value in values)))
            records = []
            for i in range(min(word(D["W_NREC"]), D["NREC"])):
                code, seq, ms, value = (word(D["REC_BASE"] + 4 * i + j) for j in range(4))
                records.append((seq, ms, code, value))
            out.append("  records (%d written, %d kept):" % (word(D["W_NREC"]), len(records)))
            for seq, ms, code, value in sorted(records):
                extra = " %s" % fin.get(value, "") if code == (D["PAYLOAD_CODE"] | D["ST_FINAL"]) else ""
                out.append("    n=%-5d t=%8d ms  %-20s v=0x%08x%s" % (seq, ms, name(code), value, extra))
            final_ms, last = word(D["AUX_MS_FINAL"]), word(D["W_LAST"])
            if last == (D["PAYLOAD_CODE"] | D["ST_TICK"]) and word(D["ST_FINAL"]):
                out.append("  the last tick was written %.1f s after the pets stopped; the reset came before the next "
                           "tick (stock: bark 49.99 s, bite 54.99 s after the last pet)"
                           % ((word(D["W_MS"]) - final_ms) / 1000.0))
            out += decode_tz(word)
    text = bytearray()
    at = PMEM_LOG[0]
    while at in memory and memory[at]:
        text.append(memory[at])
        at += 1
    if PMEM_LOG[0] not in memory:
        out.append("text log: not in the dump (read offset 2000)")
    else:
        lines = text.decode("ascii", "replace").split("\n")
        good = [line for line in lines if re.match(r"^B2DH (id=[0-9a-f]{8}|s=[0-9a-f]{2} n=[0-9a-f]{4} t=[0-9a-f]{8} v=[0-9a-f]{8})$", line)]
        ended = "the dump ends before the log does" if at not in memory else "complete"
        out.append("text log: %d bytes, %d well-formed lines, %d other (%s)" % (len(text), len(good), len([l for l in lines if l]) - len(good), ended))
        for line in (good if len(good) <= 24 else good[:12] + ["..."] + good[-10:]):
            match = re.match(r"^B2DH s=([0-9a-f]{2}) ", line)
            out.append("    %s%s" % (line, "   " + stage.get(int(match.group(1), 16), "?") if match else ""))
    return "\n".join(out)


def decode_tz(word):
    """Lines about the TrustZone pet of a decoded word page (presets hold-tzpet, hold-tzpet-long); [] when it was not asked for."""
    code = lambda name: D["PAYLOAD_CODE"] | D[name]
    state, last = word(D["AUX_TZ_STATE"]), word(D["W_LAST"])
    if not state and not any(word(D[name]) for name in ("ST_TZ_TABLE", "ST_TZ_PRE", "ST_E_TZ")):
        return []
    reason = {D[name]: name for name in D if name.startswith("TZ_E_")}
    out = []
    if state & 0x100:
        return ["  trustzone pet: NOT SENT, the token table was refused (%s). The run went on with the AP watchdog only"
                % reason.get(state & 0xFF, "?")]
    sent, good = word(D["AUX_TZ_SENT"]), word(D["AUX_TZ_OK"])
    post = [word(D["AUX_TZ_POST"] + i) for i in range(8)]
    out.append("  trustzone pet: table of %d token(s), buffer 0x%08x, first counter 0x%08x, loader saw %d ms to the next stock pet"
               % (word(D["AUX_TZ_NTOK"]), word(D["AUX_TZ_PA"]), word(D["AUX_TZ_COUNTER0"]), word(D["AUX_TZ_LEFT_MS"])))
    out.append("  trustzone pet: %d reached the smc, %d answered r0=0 status=0; the last one at %d ms (counter 0x%08x)"
               % (sent, good, word(D["AUX_TZ_LAST_MS"]), word(D["AUX_TZ_COUNTER"])))
    if last == code("ST_TZ_PRE"):
        out.append("  trustzone pet: THE LAST STAGE IS TZ_PRE: pet %d went into the smc and nothing was written after it "
                   "(TrustZone kept the CPU or reset the device inside the call)" % word(D["W_VALUE"]))
    elif sent:
        out.append("  trustzone pet: last smc returned r0=0x%x after %d smc instruction(s); buffer after it: w0=0x%x w1=0x%x "
                   "w2=0x%x id=0x%08x status=0x%x value=0x%08x (0x18 0x10 0x0 went in; the stock pets read back 0xc 0xc 0x1)"
                   % (word(D["AUX_TZ_R0"]), word(D["AUX_TZ_TRIES"]), post[0], post[1], post[2], post[3], post[6], post[7]))
        if word(D["ST_E_TZ"]):
            out.append("  trustzone pet: a pet FAILED (%s); see the E_TZ records (value = reason | pet index << 8)"
                       % reason.get(word(D["AUX_ERR"]), "reason 0x%x" % word(D["AUX_ERR"])))
        elif good == sent:
            out.append("  trustzone pet: every pet was answered as accepted. Whether TrustZone moved its deadline shows only "
                       "in how long the run lived after the last stock pet (README, \"Reading the trace\")")
    return out


def command_decode(args):
    print(decode_trace(load_dump(args.dump, args.base)))


# ------------------------------------------------------------------ presets and the command line

def base_config():
    return dict(flags=0, kpss_base=DEVICE_BASE, ticks_per_ms=TICKS_PER_MS, timer_period=0, iter_cap_per_ms=400000,
                stuck_limit=100000, words_pa=0, words_len=0, log_pa=0, log_len=0, ring_pa=0, ring_len=0,
                ring_magic=RING_MAGIC_ACTIVE, ring_budget=2048, ring_every=1, hold_period_ms=1000, hold_count=3,
                hold_record_every=1, final_tick_ms=1000, final_wait_ms=90000, final_ring_every=10,
                wdt_bark=BB_BARK, wdt_bite=BB_BITE, entry_pa=0, entry_r0=0, entry_r1=0, entry_r2=0,
                jump_wdt_bark=0, jump_wdt_bite=0, segs=[], pmem_base=0, extra_deny=[],
                tz_first_ms=0, tz_period_ms=0, tz_count=0, tz_tries=0, tz_window=None)


PRESETS = {
    # Watchdog reset test: three heartbeats with pets, then no pets: the stock AP watchdog setting
    # resets the phone about 50-55 s later.
    # Only RST <- 1 is written unless the device is still alive 90 s after the last pet.
    "hold": dict(flags=D["F_WDT_PET"] | D["F_WDT_FALLBACK"] | D["F_VECTORS"] | D["F_WORDS_CLEAR"]),
    # The same, but the payload reprograms the watchdog for a 0.25 s bite after the hold.
    "hold-quick": dict(flags=D["F_WDT_PET"] | D["F_WDT_FINAL_REPROGRAM"] | D["F_VECTORS"] | D["F_WORDS_CLEAR"]),
    # Long hold: pet every 10 s for 30 min, a record every minute, then as hold.
    "hold-long": dict(flags=D["F_WDT_PET"] | D["F_WDT_FALLBACK"] | D["F_VECTORS"] | D["F_WORDS_CLEAR"], hold_period_ms=10000, hold_count=180,
                hold_record_every=6, ring_every=30),
    # Boot: no hold; copy the segments, pet, jump to the kernel (the stock 55 s is the dead-man time).
    "kernel": dict(flags=D["F_WDT_PET"] | D["F_WDT_JUMP_PET"] | D["F_VECTORS"] | D["F_WORDS_CLEAR"], hold_count=0, entry_pa=0x92000000,
               entry_r1=4960, entry_r2=0x90000100),
    # Version 2 template: AP pets every 10 s for 900 s as in hold-long, and one TrustZone pet 60 s after
    # entry with the first token of the loader's table. Then as hold.
    "hold-tzpet": dict(flags=D["F_WDT_PET"] | D["F_WDT_FALLBACK"] | D["F_VECTORS"] | D["F_WORDS_CLEAR"] | D["F_TZ_PET"],
               hold_period_ms=10000, hold_count=90, hold_record_every=6, ring_every=30,
               tz_first_ms=60000, tz_period_ms=0, tz_count=1, tz_tries=4096, tz_window=SCM_WINDOWS[0] if SCM_WINDOWS else None),
    # The same for 30 min with a TrustZone pet every 240 s (8 tokens: 60 s, 300 s, ... 1740 s).
    "hold-tzpet-long": dict(flags=D["F_WDT_PET"] | D["F_WDT_FALLBACK"] | D["F_VECTORS"] | D["F_WORDS_CLEAR"] | D["F_TZ_PET"],
               hold_period_ms=10000, hold_count=180, hold_record_every=6, ring_every=30,
               tz_first_ms=60000, tz_period_ms=240000, tz_count=8, tz_tries=4096, tz_window=SCM_WINDOWS[0] if SCM_WINDOWS else None),
}
if SOC == "msm8974":
    # No reprogramming: hold-quick goes, and the others lose the fallback (after the hold the stock
    # watchdog bites 26 s after the last pet). The kernel is loaded at the start of the high bank,
    # r2 points at the ATAG list at +0x01E00000, which the decompressor merges into the device tree
    # appended to the zImage (kernel/msm8974), and r1 is ~0: a device-tree kernel ignores the
    # machine number.
    del PRESETS["hold-quick"]
    for _preset in PRESETS.values():
        _preset["flags"] &= ~D["F_WDT_FALLBACK"]
    PRESETS["kernel"].update(entry_pa=LINUX_BANKS[0][0] + 0x8000, entry_r1=0xFFFFFFFF, entry_r2=LINUX_BANKS[0][0] + 0x01E00000)


def number(text):
    return int(text, 0)


def build_config(args):
    cfg = base_config()
    cfg.update(PRESETS[args.preset])
    if args.pmem_base is not None:
        cfg["pmem_base"] = args.pmem_base
        cfg["words_pa"], cfg["words_len"] = args.pmem_base + PMEM_WORDS[0], PMEM_WORDS[1]
        cfg["log_pa"], cfg["log_len"] = args.pmem_base + PMEM_LOG[0], PMEM_LOG[1]
    for key in ("words_pa", "log_pa", "log_len", "ring_pa", "ring_budget", "ring_every", "ring_magic", "hold_period_ms",
                "hold_count", "hold_record_every", "final_tick_ms", "final_wait_ms", "final_ring_every",
                "ticks_per_ms", "timer_period", "iter_cap_per_ms", "stuck_limit", "entry_r0", "entry_r1", "entry_r2"):
        value = getattr(args, key)
        if value is not None:
            cfg[key] = value
    if args.words_pa is not None:
        cfg["words_len"] = D["WORDS_BYTES"] if args.words_pa else 0
    if cfg["ring_pa"]:
        cfg["ring_len"] = RING_LEN
    if args.entry is not None:
        cfg["entry_pa"] = args.entry
    if args.no_timer:
        cfg["kpss_base"] = 0
        cfg["flags"] &= ~(D["F_WDT_PET"] | D["F_WDT_FALLBACK"] | D["F_WDT_FINAL_REPROGRAM"] | D["F_WDT_JUMP_PET"])
    if args.no_vectors:
        cfg["flags"] &= ~D["F_VECTORS"]
    if args.no_fallback:
        cfg["flags"] &= ~D["F_WDT_FALLBACK"]
    if args.no_words_clear:
        cfg["flags"] &= ~D["F_WORDS_CLEAR"]
    if SOC == "msm8974" and (args.bite_ms is not None or args.jump_bite_s is not None):
        raise Refused("--bite-ms and --jump-bite-s: no watchdog reprogramming on the MSM8974")
    if args.bite_ms is not None:
        cfg["wdt_bite"] = args.bite_ms * WDT_HZ // 1000
        cfg["wdt_bark"] = max(BB_BARK, 2 * cfg["wdt_bite"])
    if args.jump_bite_s is not None:
        cfg["flags"] = (cfg["flags"] | D["F_WDT_JUMP_REPROGRAM"]) & ~D["F_WDT_JUMP_PET"]
        cfg["jump_wdt_bite"] = args.jump_bite_s * WDT_HZ
        cfg["jump_wdt_bark"] = cfg["jump_wdt_bite"] + 60 * WDT_HZ
    tz_options = (args.tz_first_s, args.tz_period_s, args.tz_count, args.tz_tries, args.tz_window)
    if any(value is not None for value in tz_options) and not cfg["flags"] & D["F_TZ_PET"]:
        raise Refused("--tz-* options need a preset with the TrustZone pet (hold-tzpet, hold-tzpet-long)")
    if args.tz_first_s is not None:
        cfg["tz_first_ms"] = args.tz_first_s * 1000
    if args.tz_period_s is not None:
        cfg["tz_period_ms"] = args.tz_period_s * 1000
    if args.tz_count is not None:
        cfg["tz_count"] = args.tz_count
    if args.tz_tries is not None:
        cfg["tz_tries"] = args.tz_tries
    if args.tz_window is not None:
        low, _, high = args.tz_window.partition(":")
        cfg["tz_window"] = (number(low), number(high))
    for text in args.seg or []:
        dst, _, path = text.partition(":")
        cfg["segs"].append((number(dst), open(path, "rb").read()))
    if args.preset == "kernel" and not cfg["segs"] and not args.entry_only:
        raise Refused("preset kernel needs --seg <dst>:<file> for the zImage and the ATAGs (or --entry-only)")
    return cfg


def command_build(args):
    cfg = build_config(args)
    if args.template is None:
        args.template = TZ_TEMPLATE if cfg["flags"] & D["F_TZ_PET"] else DEFAULT_TEMPLATE
    template = open(args.template, "rb").read()
    blob, deny, targets = make_blob(template, cfg)
    if args.run_id is not None:
        blob = fill_runtime(blob, args.run_id)
    with open(args.output, "wb") as handle:
        handle.write(blob)
    print("template      %s sha256 %s" % (args.template, hashlib.sha256(template).hexdigest()))
    print("output        %s" % args.output)
    print(describe(blob))
    print("the payload may write: its own memory; %s%s"
          % (WDT_NAME, "".join("; %s 0x%08x..0x%08x" % target for target in targets)))
    if cfg["flags"] & D["F_TZ_PET"]:
        print("the payload executes smc: %d TrustZone watchdog pet(s), command 0x%x, through that SCM buffer page"
              % (cfg["tz_count"], D["TZ_SCM_ID"]))


def command_show(args):
    print(describe(open(args.blob, "rb").read()))


def command_rt(args):
    blob = open(args.blob, "rb").read()
    describe(blob)
    words = {}
    for text in args.word or []:
        index, _, value = text.partition("=")
        words[number(index)] = number(value)
    seg_src = [number(part) for part in args.seg_src.split(",")] if args.seg_src else []
    out = fill_runtime(blob, args.run_id, seg_src, words)
    with open(args.output, "wb") as handle:
        handle.write(out)
    print(describe(out))


# ------------------------------------------------------------------ TrustZone pet: the loader's table

def parse_export(text):
    """What the loader takes from the file `tzwdt-state export` wrote: (buffer address, counter of the
    first token, [tokens], the other fields). Raises Refused for anything the loader must refuse."""
    fields = {}
    for line in text.splitlines():
        key, mark, value = line.partition("=")
        if not mark or key in fields:
            raise Refused("export: bad or repeated line %r" % line[:40])
        fields[key] = value
    if fields.get("tzwdt_export") != "1" or fields.get("end") != "1":
        raise Refused("export: not a complete tzwdt-state export (tzwdt_export=1 ... end=1)")
    if fields.get("tzbuf_check") not in ("MATCH", "UNAVAILABLE"):
        raise Refused("export: tzbuf_check=%s (MATCH or UNAVAILABLE only)" % fields.get("tzbuf_check"))
    try:
        counter, buf_pa, count = int(fields["counter"], 16), int(fields["tzbuf_pa"], 16), int(fields["tokens"])
        tokens = [bytes.fromhex(fields["token.0x%08x" % ((counter + 1 + i) & 0xFFFFFFFF)]) for i in range(count)]
    except (KeyError, ValueError) as error:
        raise Refused("export: missing or malformed field (%s)" % error)
    if any(len(token) != D["TZ_TOKEN_BYTES"] for token in tokens) or not tokens:
        raise Refused("export: a token is not 32 bytes, or there is none")
    if buf_pa & 0xFFF or not inside((buf_pa, buf_pa + 0xFFF), SCM_WINDOWS):
        raise Refused("export: tzbuf_pa 0x%08x is not a page of the QNX sysram ranges" % buf_pa)
    return buf_pa, (counter + 1) & 0xFFFFFFFF, tokens, fields


def make_tz_table(buf_pa, counter0, tokens, left_ms=0, info=(0, 0)):
    """The TZ_TAB_BYTES the loader writes at blob base + H_FILE_SIZE after copying the file."""
    if not 1 <= len(tokens) <= D["TZ_MAX_TOKENS"] or any(len(token) != D["TZ_TOKEN_BYTES"] for token in tokens):
        raise Refused("token table: 1..%d tokens of %d bytes" % (D["TZ_MAX_TOKENS"], D["TZ_TOKEN_BYTES"]))
    table = bytearray(D["TZ_TAB_BYTES"])
    for offset, value in ((D["TZ_TAB_MAGIC"], D["PAYLOAD_TZ_MAGIC"]), (D["TZ_TAB_COUNT"], len(tokens)), (D["TZ_TAB_BUF_PA"], buf_pa),
                          (D["TZ_TAB_COUNTER"], counter0), (D["TZ_TAB_LEFT_MS"], left_ms), (D["TZ_TAB_INFO"], info[0]),
                          (D["TZ_TAB_INFO"] + 4, info[1])):
        put(table, offset, value)
    table[D["TZ_TAB_TOKENS"]:D["TZ_TAB_TOKENS"] + 32 * len(tokens)] = b"".join(tokens)
    put(table, D["TZ_TAB_SUM"], sum_words(0, bytes(table[:D["TZ_TAB_TOKENS"] + 32 * len(tokens)])))
    return bytes(table)


def command_tztab(args):
    buf_pa, counter0, tokens, fields = parse_export(open(args.export).read())
    tokens = tokens[:args.count] if args.count else tokens[:D["TZ_MAX_TOKENS"]]
    table = make_tz_table(buf_pa, counter0, tokens, args.left_ms or 0)
    with open(args.output, "wb") as handle:
        handle.write(table)
    print("token table   %d bytes: %d token(s) from counter 0x%08x, buffer 0x%08x, checksum 0x%08x"
          % (len(table), len(tokens), counter0, buf_pa, get(table, D["TZ_TAB_SUM"])))


# ------------------------------------------------------------------ self test

def synthetic_template(version=None, soc=None):
    hdr = D["PAYLOAD_HDR_SIZE"]
    body = bytes((i * 7 + 3) & 0xFF for i in range(0x400))
    template = bytearray(hdr) + body
    for i, half in enumerate(sorted(SOC_MOVT[soc or SOC])):    # movt r0, #half: the code names the SoC's pages
        put(template, hdr + 4 * i, 0xE3400000 | (half >> 12) << 16 | (half & 0xFFF))
    put(template, 0, 0xEA00007E)
    for name, value in (("H_MAGIC0", D["PAYLOAD_MAGIC0"]), ("H_MAGIC1", D["PAYLOAD_MAGIC1"]), ("H_VERSION", version or D["PAYLOAD_VERSION"]),
                        ("H_HDR_SIZE", hdr), ("H_FILE_SIZE", len(template)), ("H_MEM_SIZE", 0x2000)):
        put(template, D[name], value)
    return bytes(template)


def selftest():
    passed, failed = 0, []

    def check(condition, text):
        nonlocal passed
        if condition:
            passed += 1
        else:
            failed.append(text)
            print("FAIL " + text)

    # the C tools take the same device values from device-profile.h
    c_profile = _c_profile

    def c_words(name):
        match = re.search(r"#define\s+%s\b((?:[^\n]*\\\n)*[^\n]*)" % name, c_profile)
        if not match:                   # not in this profile (the Passport's has no SCM windows yet)
            return []
        body = match.group(1)
        return [int(word, 16) for word in re.findall(r"0x([0-9A-Fa-f]+)u", body)]

    check(c_words("DEV_HARD_DENY") == [word for first, last, _ in HARD_DENY for word in (first, last)],
          "device profile: the C and Python deny ranges are the same")
    check(c_words("DEV_SCM_WINDOWS") == [word for pair in SCM_WINDOWS for word in pair],
          "device profile: the C and Python SCM buffer windows are the same")
    check((c_words("DEV_PMEM_TAIL_FIRST") + c_words("DEV_PMEM_TAIL_LAST")) == list(PMEM_TAIL) and
          c_words("DEV_BLOB_FLOOR") == [HARD_DENY[SCM_DENY][1] + 1] and
          c_words("DEV_KPSS_BASE") == ([D["KPSS_BASE"]] if SOC == "msm8960" else []),
          "device profile: preserved-memory tail, blob floor and timer block agree with the C header")
    check(c_words("DEV_RAM_LO") + c_words("DEV_RAM_LAST") == [RAM_LO, RAM_LAST],
          "device profile: the C and Python RAM windows are the same")

    def refused(change, text, needle=None, template=None):
        cfg = base_config()
        cfg.update(PRESETS["hold"])
        cfg.update(pmem_base=0xBFEFB000, words_pa=0xBFEFB000, words_len=0x1000, log_pa=0xBFEFD000, log_len=0x3E000)
        cfg.update(change)
        try:
            make_blob(template or synthetic_template(), cfg)
        except Refused as error:
            check(needle is None or needle in str(error), "%s: refused for the expected reason (%s)" % (text, error))
            return
        check(False, text + ": NOT refused")

    templates = [("synthetic", synthetic_template())]
    if os.path.exists(DEFAULT_TEMPLATE):
        templates.append(("built", open(DEFAULT_TEMPLATE, "rb").read()))
    for label, template in templates:
        for preset in ("hold", "hold-quick", "hold-long"):
            cfg = base_config()
            cfg.update(PRESETS[preset])
            cfg.update(pmem_base=0xBFEFB000, words_pa=0xBFEFB000, words_len=0x1000, log_pa=0xBFEFD000,
                       log_len=0x3E000, ring_pa=0xBFFFB000, ring_len=RING_LEN)
            blob, deny, targets = make_blob(template, cfg)
            check(len(blob) == len(template) and blob[D["PAYLOAD_HDR_SIZE"]:] == template[D["PAYLOAD_HDR_SIZE"]:],
                  "%s/%s: code bytes untouched" % (label, preset))
            check(blob[:D["H_CHECKSUM"]] == template[:D["H_CHECKSUM"]], "%s/%s: fixed header words untouched" % (label, preset))
            check(get(blob, D["H_CHECKSUM"]) == blob_checksum(blob), "%s/%s: checksum" % (label, preset))
            check(blob[D["H_RT"]:D["PAYLOAD_HDR_SIZE"]] == bytes(D["H_RT_SIZE"]), "%s/%s: runtime area left zero" % (label, preset))
            check("checksum" in describe(blob), "%s/%s: describe accepts it" % (label, preset))
            check(len(deny) == 6 and get(blob, D["H_NDENY"]) == 6, "%s/%s: 4 hard deny ranges + 2 pmem ranges" % (label, preset))
            check([get(blob, D["H_DENY"] + 8 * i) for i in range(6)] ==
                  [0, 0x80000000, 0xBF1F6000, 0xBFFFF000, 0xBFEFC000, 0xBFF3B000] and
                  [get(blob, D["H_DENY"] + 8 * i + 4) for i in range(6)] ==
                  [0x7FFFFFFF, 0x8FDFFFFF, 0xBF1F7FFF, 0xBFFFFFFF, 0xBFEFCFFF, 0xBFF7AFFF],
                  "%s/%s: deny table values" % (label, preset))
            # the loader's runtime fill does not disturb the checksum
            filled = fill_runtime(blob, 0x1203E601, [], {0: 0x11, 7: 0x77})
            check(blob_checksum(filled) == get(filled, D["H_CHECKSUM"]) and "filled by the loader" in describe(filled),
                  "%s/%s: runtime fill keeps the checksum valid" % (label, preset))
            # any other change is caught
            for offset in (D["H_FLAGS"], D["H_WORDS_PA"], D["H_DENY"] + 4, D["PAYLOAD_HDR_SIZE"] + 8, len(blob) - 4):
                broken = bytearray(blob)
                broken[offset] ^= 0x10
                try:
                    describe(bytes(broken))
                    check(False, "%s/%s: corruption at 0x%x not caught" % (label, preset, offset))
                except Refused:
                    check(True, "")
            swapped = bytearray(blob)
            at = D["PAYLOAD_HDR_SIZE"]
            if swapped[at:at + 4] != swapped[at + 4:at + 8]:
                swapped[at:at + 4], swapped[at + 4:at + 8] = swapped[at + 4:at + 8], swapped[at:at + 4]
                try:
                    describe(bytes(swapped))
                    check(False, "%s/%s: swapped words not caught" % (label, preset))
                except Refused:
                    check(True, "")
            # a blob edited by hand, checksum recomputed: the policy check catches it
            for name, value, text in ((D["H_WORDS_PA"], 0x2A03F000, "word page moved to IMEM"),
                                      (D["H_LOG_PA"], 0xBFFFE000, "text log moved onto the ramdump descriptor"),
                                      (D["H_DENY"] + 4, 0x0FFFFFFF, "first deny range shortened"),
                                      (D["H_NDENY"], 0, "deny table emptied"),
                                      (D["H_RAM_LO"], 0, "RAM window widened"),
                                      (D["H_KPSS_BASE"], 0x00800000, "register block changed"),
                                      (D["H_WDT_BARK"], 1, "bark-first quick bite")):
                edited = bytearray(blob)
                put(edited, name, value)
                put(edited, D["H_CHECKSUM"], blob_checksum(bytes(edited)))
                try:
                    describe(bytes(edited))
                    check(False, "%s/%s: %s not caught by the policy check" % (label, preset, text))
                except Refused as error:
                    check("policy" in str(error), "%s/%s: %s caught (%s)" % (label, preset, text, error))
        # the boot preset's shape: two segments and the entry
        cfg = base_config()
        cfg.update(PRESETS["kernel"])
        zimage, atags = bytes(range(256)) * 37 + b"\x01\x02\x03", bytes(64)
        cfg.update(pmem_base=0xBFEFB000, words_pa=0xBFEFB000, words_len=0x1000, log_pa=0xBFEFD000, log_len=0x3E000,
                   segs=[(0x92000000, zimage), (0x90000100, atags)])
        blob, deny, targets = make_blob(template, cfg)
        check(get(blob, D["H_NSEG"]) == 2 and get(blob, D["H_SEG"] + 4) == len(zimage) and
              get(blob, D["H_SEG"] + 8) == segment_sum(zimage) and get(blob, D["H_ENTRY_R1"]) == 4960 and
              get(blob, D["H_ENTRY_R2"]) == 0x90000100, "%s/kernel: segment table and registers" % label)
        check("policy        ok" in describe(blob), "%s/kernel: policy check accepts it" % label)
    check(segment_sum(b"\x01\x02\x03\x04\x05") == ((rol1(0x04030201) + 5) & 0xFFFFFFFF), "tail padding of the segment sum")

    # ---- TrustZone pet: presets hold-tzpet and hold-tzpet-long on a version 2 template
    place = dict(pmem_base=0xBFEFB000, words_pa=0xBFEFB000, words_len=0x1000, log_pa=0xBFEFD000, log_len=0x3E000)
    templates2 = [("synthetic v2", synthetic_template(D["PAYLOAD_VERSION_TZ"]))]
    if os.path.exists(TZ_TEMPLATE):
        templates2.append(("built v2", open(TZ_TEMPLATE, "rb").read()))
    for label, template in templates2:
        for preset, pets, hold in (("hold-tzpet", 1, 900), ("hold-tzpet-long", 8, 1800)):
            cfg = base_config()
            cfg.update(PRESETS[preset])
            cfg.update(place)
            blob, deny, targets = make_blob(template, cfg)
            text = describe(blob)
            check(blob[D["PAYLOAD_HDR_SIZE"]:] == template[D["PAYLOAD_HDR_SIZE"]:] and get(blob, D["H_VERSION"]) == 2 and
                  blob[D["H_RT"]:D["PAYLOAD_HDR_SIZE"]] == bytes(D["H_RT_SIZE"]), "%s/%s: code and runtime area untouched" % (label, preset))
            check(get(blob, D["H_FLAGS"]) == 0xE5 and get(blob, D["H_TZ_FIRST_MS"]) == 60000 and
                  get(blob, D["H_TZ_PERIOD_MS"]) == (240000 if pets > 1 else 0) and get(blob, D["H_TZ_COUNT"]) == pets | 4096 << 8 and
                  get(blob, D["H_HOLD_COUNT"]) * get(blob, D["H_HOLD_PERIOD_MS"]) == hold * 1000,
                  "%s/%s: flags 0xe5, first pet at 60 s, %d pet(s), 4096 smc at most, hold %d s" % (label, preset, pets, hold))
            check(get(blob, D["H_NDENY"]) == 6 and get(blob, D["H_TZ_WIN_LO"]) == 0x81CC5000 and get(blob, D["H_TZ_WIN_LAST"]) == 0x86432FFF and
                  D["H_TZ_WIN_LO"] == D["H_DENY"] + 8 * 7, "%s/%s: six deny ranges, the window in the last slot" % (label, preset))
            check("policy        ok" in text and "trustzone pet %d pet(s): 60000" % pets in text and "0x81cc5000..0x86432fff" in text and
                  "header v2" in text, "%s/%s: describe accepts it and shows the schedule and the window" % (label, preset))
            for name, value, what in ((D["H_TZ_WIN_LO"], 0x80000000, "window widened down to SMEM"),
                                      (D["H_TZ_WIN_LAST"], 0x8FDFFFFF, "window widened over modem, TZ and EFS RAM"),
                                      (D["H_TZ_WIN_LO"], 0x81CC5004, "window not on a page boundary"),
                                      (D["H_TZ_COUNT"], 0, "schedule emptied"),
                                      (D["H_TZ_COUNT"], 25 | 4096 << 8, "more pets than a table can hold"),
                                      (D["H_NDENY"], 8, "the window slot counted as a deny range"),
                                      (D["H_FLAGS"], 0x1E5, "an unknown flag")):
                edited = bytearray(blob)
                put(edited, name, value)
                put(edited, D["H_CHECKSUM"], blob_checksum(bytes(edited)))
                try:
                    describe(bytes(edited))
                    check(False, "%s/%s: %s not caught by the policy check" % (label, preset, what))
                except Refused as error:
                    check("policy" in str(error), "%s/%s: %s caught (%s)" % (label, preset, what, error))

    def refused_tz(change, text, needle, template=None, preset="hold-tzpet-long"):
        cfg = base_config()
        cfg.update(PRESETS[preset])
        cfg.update(place)
        cfg.update(change)
        try:
            make_blob(template or synthetic_template(D["PAYLOAD_VERSION_TZ"]), cfg)
        except Refused as error:
            check(needle in str(error), "%s: refused for the expected reason (%s)" % (text, error))
            return
        check(False, text + ": NOT refused")

    for change, text, needle in [
        ({}, "hold-tzpet-long on the version 1 template", "F_TZ_PET needs"),
        (dict(tz_count=0), "no TrustZone pet", "TrustZone pets: 0"),
        (dict(tz_count=25), "25 TrustZone pets", "TrustZone pets: 25"),
        (dict(tz_tries=0), "no smc allowed", "smc instructions"),
        (dict(tz_tries=1 << 24), "smc bound above 24 bits", "smc instructions"),
        (dict(tz_period_ms=5000), "TrustZone pet every 5 s", "at least"),
        (dict(tz_first_ms=120000, tz_period_ms=240000, hold_count=170), "last TrustZone pet after the hold", "the hold ends"),
        (dict(hold_count=0), "TrustZone pets without a hold", "need the KPSS"),
        (dict(kpss_base=0, flags=D["F_VECTORS"] | D["F_TZ_PET"]), "TrustZone pets without the clock", "need the KPSS"),
        (dict(tz_window=None), "no window", "without a window"),
        (dict(tz_window=(0x81CC5800, 0x86432FFF)), "window not page aligned", "whole 4 KiB pages"),
        (dict(tz_window=(0x80000000, 0x80000FFF)), "window on SMEM", "outside the QNX sysram"),
        (dict(tz_window=(0x80300000, 0x80300FFF)), "window on the QNX image", "outside the QNX sysram"),
        (dict(tz_window=(0x8F700000, 0x8F7FFFFF)), "window on TZ RAM", "outside the QNX sysram"),
        (dict(tz_window=(0x8FB00000, 0x8FB00FFF)), "window on the modem EFS RAM", "outside the QNX sysram"),
        (dict(tz_window=(0x86432000, 0x86433FFF)), "window running past the sysram range", "outside the QNX sysram"),
        (dict(tz_window=(0x81CC5000, 0x8F6FFFFF)), "window across two sysram ranges", "outside the QNX sysram"),
        (dict(tz_window=(0x2A03F000, 0x2A03FFFF)), "window on IMEM", "outside the QNX sysram"),
        (dict(tz_window=(0x90C00000, 0x90C00FFF)), "window in the Linux bank", "outside the QNX sysram"),
        (dict(tz_window=(0x82000000, 0x82000FFF), extra_deny=[(0x82000800, 0x820008FF)]), "window on an extra deny range", "forbidden"),
        (dict(extra_deny=[(1, 2), (3, 4)]), "eight deny ranges with the TrustZone pet", "too many deny"),
    ]:
        refused_tz(change, text, needle, template=synthetic_template() if "version 1" in text else None)
    refused(dict(tz_first_ms=60000), "a TrustZone schedule without the flag", "without F_TZ_PET")
    refused({}, "a template built for the MSM8974", "built for msm8974", template=synthetic_template(soc="msm8974"))
    refused(dict(tz_window=SCM_WINDOWS[0]), "a window without the flag", "without F_TZ_PET")
    # the loader's side: export text -> token table
    tokens = [hashlib.sha256(struct.pack("<I", 0x023DF119 + i) + bytes(range(32))).digest() for i in range(16)]
    export = "\n".join(["tzwdt_export=1", "time_epoch=1796304000", "bide_pid=1712169", "bide_base=0x78a40000", "counter=0x023df118",
                        "counter_va=0x78a58f74", "h=" + bytes(range(32)).hex(), "timer_left_ns=470000000000",
                        "timer_expiry_clock_ns=1446209000000", "tzbuf_check=MATCH", "tzbuf_pa=0x81ed0000", "tokens=16"] +
                       ["token.0x%08x=%s" % (0x023DF119 + i, token.hex()) for i, token in enumerate(tokens)] + ["end=1"]) + "\n"
    buf_pa, counter0, parsed, fields = parse_export(export)
    table = make_tz_table(buf_pa, counter0, parsed[:8], 470000)
    check((buf_pa, counter0, parsed) == (0x81ED0000, 0x023DF119, tokens) and fields["counter_va"] == "0x78a58f74",
          "export: buffer address, first counter = counter + 1, 16 tokens in order")
    check(len(table) == D["TZ_TAB_BYTES"] and get(table, 0) == D["PAYLOAD_TZ_MAGIC"] and get(table, D["TZ_TAB_COUNT"]) == 8 and
          get(table, D["TZ_TAB_BUF_PA"]) == 0x81ED0000 and get(table, D["TZ_TAB_COUNTER"]) == 0x023DF119 and
          get(table, D["TZ_TAB_LEFT_MS"]) == 470000 and table[0x20:0x40] == tokens[0] and table[0x100:0x120] == tokens[7] and
          table[0x120:] == bytes(0x400 - 0x120), "token table: fields, 8 tokens, zero behind them")
    cleared = bytearray(table[:0x120])
    put(cleared, D["TZ_TAB_SUM"], 0)
    check(get(table, D["TZ_TAB_SUM"]) == sum_words(0, bytes(cleared)), "token table: checksum over the used part with its own word as 0")
    for change, what, needle in [
        (lambda t: t.replace("end=1\n", ""), "export cut short", "complete"),
        (lambda t: t.replace("tzbuf_check=MATCH", "tzbuf_check=MISMATCH"), "export of a mismatching token", "tzbuf_check"),
        (lambda t: t.replace("token.0x023df11b=", "token.0x023df12b="), "export with a counter missing", "missing"),
        (lambda t: t.replace("tzbuf_pa=0x81ed0000", "tzbuf_pa=0x8f700000"), "export naming TZ RAM as the buffer", "sysram"),
        (lambda t: t.replace("tzbuf_pa=0x81ed0000", "tzbuf_pa=0x81ed0010"), "export with an unaligned buffer", "sysram"),
        (lambda t: t.replace(tokens[3].hex(), tokens[3].hex()[:60]), "export with a short token", "32 bytes"),
        (lambda t: t + "counter=0x1\n", "export with a repeated key", "repeated"),
    ]:
        try:
            parse_export(change(export))
            check(False, what + ": NOT refused")
        except Refused as error:
            check(needle in str(error), "%s: refused (%s)" % (what, error))
    try:
        make_tz_table(0x81ED0000, 1, tokens + tokens)
        check(False, "token table with 32 tokens: NOT refused")
    except Refused:
        check(True, "")

    seg = [(0x92000000, bytes(4096))]
    kernel = dict(PRESETS["kernel"])
    cases = [
        (dict(words_pa=0x2A03F000), "word page in IMEM", "forbidden"),
        (dict(words_pa=0x2A03F100 & ~3), "word page inside the IMEM page", "forbidden"),
        (dict(log_pa=0x2A03F000, log_len=0x1000), "text log in IMEM", "forbidden"),
        (dict(words_pa=0xBFFFF000), "word page on the ramdump descriptor", "forbidden"),
        (dict(log_pa=0xBFFFE000, log_len=0x2000), "text log running into the ramdump descriptor", "forbidden"),
        (dict(words_pa=0xBF1F6000), "word page on reset_info", "forbidden"),
        (dict(words_pa=0xBF1F7000), "word page on the preservedmem TOC", "forbidden"),
        (dict(words_pa=0x0208A000), "word page on the KPSS block", "forbidden"),
        (dict(words_pa=0x00800000), "word page on TLMM", "forbidden"),
        (dict(words_pa=0x80000000), "word page on SMEM", "forbidden"),
        (dict(words_pa=0x8FB00000), "word page on the modem EFS RAM", "forbidden"),
        (dict(words_pa=0x8F700000), "word page on TZ RAM", "forbidden"),
        (dict(words_pa=0x90C00000), "word page in ordinary RAM", "outside"),
        (dict(words_pa=0xBFCFB000), "word page inside the stock core_dump object", "outside"),
        (dict(words_pa=0xBFEFC000), "word page on the Linux breadcrumb page", "forbidden"),
        (dict(log_pa=0xBFF3B000, log_len=0x1000), "text log on the Linux ram_console", "forbidden"),
        (dict(log_pa=0xBFEFD000, log_len=0x40000), "text log running into the ram_console", "forbidden"),
        (dict(words_pa=0xBFEFB002), "unaligned word page", "aligned"),
        (dict(words_len=0x800), "short word page", "length"),
        (dict(log_len=0x80), "short text log", "length"),
        (dict(log_pa=0xBFEFB800, log_len=0x1000), "text log over the word page", None),
        (dict(pmem_base=0xBFFA0000), "pmem object past the preservedmem tail", "tail"),
        (dict(pmem_base=0xBFEFB100), "unaligned pmem base", "tail"),
        (dict(ring_pa=0xBFFF8000, ring_len=RING_LEN), "ring not at a half", "ring half"),
        (dict(ring_pa=0xBFFFF000, ring_len=RING_LEN), "ring on the ramdump page", "ring half"),
        (dict(ring_pa=0xBFFFB000, ring_len=0x8000), "ring with the wrong length", "ring half"),
        (dict(ring_pa=0xBFFFB000, ring_len=RING_LEN, ring_budget=8192), "ring budget too large", "budget"),
        (dict(kpss_base=0x0209A000), "another register block", "only"),
        (dict(kpss_base=0x00800000), "TLMM as the register block", "only"),
        (dict(kpss_base=0x2A03F000), "IMEM as the register block", "only"),
        (dict(flags=0x1000), "unknown flag", "unknown flag"),
        (dict(hold_period_ms=45000), "hold period above 40 s with pets", "40 s"),
        (dict(hold_period_ms=0), "hold period 0", "hold period 0"),
        (dict(final_tick_ms=0), "final tick 0", "final tick"),
        (dict(ticks_per_ms=0), "ticks per ms 0", "ticks per ms"),
        (dict(stuck_limit=1), "stuck limit 1", "at least 16"),
        (dict(wdt_bark=0x1FFF, wdt_bite=0x4FFD8), "bark-first quick bite", "bite-first"),
        (dict(wdt_bark=0x4FFD8, wdt_bite=0), "bite 0", "bite-first"),
        (dict(wdt_bark=0x4FFD8, wdt_bite=0x100), "bite below 0.25 s", "bite-first"),
        (dict(wdt_bark=0xFFFFFFFF, wdt_bite=301 * WDT_HZ), "bite above 300 s", "bite-first"),
        (dict(flags=D["F_WDT_PET"] | D["F_WDT_JUMP_REPROGRAM"], entry_pa=0x92000000, segs=seg,
              jump_wdt_bark=10, jump_wdt_bite=20 * WDT_HZ), "bark-first jump watchdog", "bite-first"),
        (dict(flags=D["F_WDT_PET"], kpss_base=0), "pets without the KPSS block", "without the KPSS"),
        (dict(flags=D["F_WDT_JUMP_PET"]), "jump pet without an entry", "without an entry"),
        (dict(segs=seg), "segments without an entry", "without an entry"),
        (dict(kernel, segs=[(0x2A03F000, bytes(16))]), "segment into IMEM", "forbidden"),
        (dict(kernel, segs=[(0xBFFFF000, bytes(16))], entry_pa=0xBFFFF000), "segment onto the ramdump descriptor", "forbidden"),
        (dict(kernel, segs=[(0xBFFFE000, bytes(0x1004))], entry_pa=0xBFFFE000), "segment ending in the ramdump descriptor", "forbidden"),
        (dict(kernel, segs=[(0x80300000, bytes(16))], entry_pa=0x80300000), "segment onto the QNX image", "forbidden"),
        (dict(kernel, segs=[(0x8FB00000, bytes(16))], entry_pa=0x8FB00000), "segment onto the modem EFS RAM", "forbidden"),
        (dict(kernel, segs=[(0x8FE00000, bytes(16))], entry_pa=0x8FE00000), "segment below the Linux bank", "outside"),
        (dict(kernel, segs=[(0xBF100000, bytes(16))], entry_pa=0xBF100000), "segment between the Linux banks", "outside"),
        (dict(kernel, segs=[(0xBFEFB000, bytes(16))], entry_pa=0xBFEFB000), "segment onto the word page", None),
        (dict(kernel, segs=[(0xBFEFC000, bytes(16))], entry_pa=0xBFEFC000), "segment onto the Linux breadcrumb page", "forbidden"),
        (dict(kernel, segs=[(0x0208A000, bytes(16))], entry_pa=0x0208A000), "segment onto the KPSS block", "forbidden"),
        (dict(kernel, segs=[(0x92000000, bytes(4096)), (0x92000800, bytes(16))]), "overlapping segments", "overlaps"),
        (dict(kernel, segs=[(0x92000002, bytes(16))]), "unaligned segment", "aligned"),
        (dict(kernel, segs=[(0x92000000, b"")]), "empty segment", "bad range"),
        (dict(kernel, segs=[(0xFFFFFFF0, bytes(0x20))], entry_pa=0xFFFFFFF0), "segment wrapping past 4 GiB", "bad range"),
        (dict(kernel, segs=seg, entry_pa=0x92002000), "entry outside the segments", "outside every segment"),
        (dict(kernel, segs=seg, entry_pa=0x92000002), "unaligned entry", "aligned"),
        (dict(kernel, segs=[], entry_pa=0x2A03F000), "bare entry in IMEM", "forbidden"),
        (dict(kernel, segs=[], entry_pa=0x80400000), "bare entry in the QNX image", "forbidden"),
        (dict(kernel, segs=[(0x92000000 + 0x1000 * i, bytes(16)) for i in range(9)]), "nine segments", "too many"),
        (dict(extra_deny=[(1, 2), (3, 4), (5, 6)]), "deny table overflow", "too many deny"),
        (dict(wdt_bark=1 << 32, wdt_bite=0x1FFF), "value above 32 bits", None),
    ]
    for change, text, needle in cases:
        refused(change, text, needle)
    good = synthetic_template()
    for change, text, needle in [
        (lambda t: t[:-2], "template with an odd size", "bad size"),
        (lambda t: b"\0" * 8 + t[8:], "template without magic", "magic"),
        (lambda t: t[:D["H_FLAGS"]] + b"\x01" + t[D["H_FLAGS"] + 1:], "template already filled", "fill area"),
        (lambda t: t + bytes(4), "template longer than H_FILE_SIZE", "H_FILE_SIZE"),
    ]:
        refused({}, text, needle, template=change(good))
    # the trace decoder, from raw bytes and from the text `pmem-object read` prints
    page = bytearray(0x1000)
    for index, value in ((D["W_MAGIC"], D["PAYLOAD_WORDS_MAGIC"]), (D["W_RUN_ID"], 0x1203E601), (D["W_SEQ"], 63),
                         (D["W_LAST"], D["PAYLOAD_CODE"] | D["ST_TICK"]), (D["W_MS"], 57000), (D["W_VALUE"], 53), (D["W_NREC"], 1),
                         (D["ST_ENTER"], D["PAYLOAD_CODE"] | D["ST_ENTER"]), (D["ST_FINAL"], D["PAYLOAD_CODE"] | D["ST_FINAL"]),
                         (D["ST_TICK"], D["PAYLOAD_CODE"] | D["ST_TICK"]), (0xC3, D["PAYLOAD_CODE"] | 0xC3), (D["AUX_MS_FINAL"], 3000),
                         (D["AUX_PETS"], 4), (D["REC_BASE"], D["PAYLOAD_CODE"] | D["ST_FINAL"]), (D["REC_BASE"] + 1, 9),
                         (D["REC_BASE"] + 2, 3000), (D["REC_BASE"] + 3, D["FIN_NORMAL"])):
        put(page, 4 * index, value)
    log = b"B2DH id=1203e601\nB2DH s=80 n=0001 t=00000000 v=90c40000\nB2DH s=8c n=003f t=0000dea8 v=00000035\n\0stale"

    def as_pmem_text(first, data):
        lines = []
        for at in range(0, len(data), 16):
            part = data[at:at + 16]
            lines.append("PMEM read +0x%06x:%s%s |%s|" % (first + at, "".join(" %02x" % b for b in part), "   " * (16 - len(part)),
                                                              "".join(chr(b) if 0x20 <= b < 0x7F else "." for b in part)))
        return "\n".join(lines) + "\nPMEM read src=shm:bb2droid_trace offset=0x%x length=0x%x crc32=0x00000000\n" % (first, len(data))

    import tempfile
    with tempfile.TemporaryDirectory() as folder:
        raw, text1, text2 = (os.path.join(folder, name) for name in ("raw.bin", "words.txt", "log.txt"))
        open(raw, "wb").write(bytes(page) + bytes(0x1000) + log)
        open(text1, "w").write(as_pmem_text(0, bytes(page)))
        open(text2, "w").write(as_pmem_text(0x2000, log + bytes(11)))
        from_raw, from_text = decode_trace(load_dump([raw])), decode_trace(load_dump([text1, text2]))
        words_only = decode_trace(load_dump([text1]))
        open(text1, "w").write(as_pmem_text(0xD04000, bytes(page)))
        open(text2, "w").write(as_pmem_text(0xD06000, log + bytes(11)))
        moved = decode_trace(load_dump([text1, text2], 0xD04000))
    check(moved == from_raw, "decode --base: a dump of the whole-area copy file gives the same report")
    check(from_raw == from_text, "decode: raw bytes and `pmem-object read` text give the same report")
    check("magic 0x57443242 ok" in from_raw and "run id 0x1203e601, traces 63, last stage TICK (0x8c) value 0x35 at 57000 ms" in from_raw and
          "payload stages reached: ENTER FINAL TICK" in from_raw and "loader stages (0xC0..0xDF): 0xc3" in from_raw and
          "FINAL (0x8a)" in from_raw and "FIN_NORMAL" in from_raw and "54.0 s after the pets stopped" in from_raw,
          "decode: word page fields, stages, loader stage, record, time since the pets stopped")
    check("text log: 95 bytes, 3 well-formed lines, 0 other (complete)" in from_raw and "stale" not in from_raw and
          "v=00000035   TICK" in from_raw, "decode: text log up to the NUL, stage names added")
    check("text log: not in the dump" in words_only, "decode: says so when the text log was not read")
    check("MISSING" in decode_trace({i: 0 for i in range(0x1000)}), "decode: a zeroed word page is reported as not written by the payload")
    check(posix_cksum(b"123456789") == 930766865, "posix cksum of '123456789' is 930766865")
    check(posix_cksum(b"") == 4294967295, "posix cksum of the empty string")
    print("make-payload selftest: %d checks passed, %d failed%s"
          % (passed, len(failed), "" if os.path.exists(DEFAULT_TEMPLATE) else " (built template missing: synthetic only)"))
    return 1 if failed else 0


def main():
    if sys.argv[1:] == ["--selftest"]:
        if DEVICE != "classic":
            raise SystemExit("the self-test is written for the Classic's profile; for an MSM8974 profile run "
                             "hosttest/emu-msm8974.py, which checks make-payload.py as well")
        sys.exit(selftest())
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("build", help="fill the header and write a blob")
    build.add_argument("--preset", required=True, choices=sorted(PRESETS))
    build.add_argument("-o", "--output", required=True)
    build.add_argument("--template", help="default out/payload.bin, for hold-tzpet and hold-tzpet-long out/payload-tz.bin")
    build.add_argument("--pmem-base", type=number, help="address `pmem-object reserve bb2droid_trace 80000` printed for this boot: "
                       "word page at +0, text log at +0x2000..+0x3ffff; +0x1000 and +0x40000.. are denied")
    build.add_argument("--words-pa", type=number)
    build.add_argument("--log-pa", type=number)
    build.add_argument("--log-len", type=number)
    build.add_argument("--ring-pa", type=number, help="active kernel ring half of this boot (auxiliary channel)")
    build.add_argument("--ring-magic", type=number)
    build.add_argument("--ring-budget", type=number)
    build.add_argument("--ring-every", type=number)
    build.add_argument("--hold-period-ms", type=number)
    build.add_argument("--hold-count", type=number)
    build.add_argument("--hold-record-every", type=number)
    build.add_argument("--final-tick-ms", type=number)
    build.add_argument("--final-wait-ms", type=number)
    build.add_argument("--final-ring-every", type=number)
    build.add_argument("--ticks-per-ms", type=number)
    build.add_argument("--timer-period", type=number)
    build.add_argument("--iter-cap-per-ms", type=number)
    build.add_argument("--stuck-limit", type=number)
    build.add_argument("--bite-ms", type=number, help="quick-bite time for hold-quick and the fallback (default 250)")
    build.add_argument("--no-fallback", action="store_true")
    build.add_argument("--no-vectors", action="store_true")
    build.add_argument("--no-timer", action="store_true", help="no device register access at all (no pets, no timed waits)")
    build.add_argument("--no-words-clear", action="store_true", help="the payload does not zero the word page at entry "
                       "(default: it zeroes everything but the loader's words 0xC0..0xDF)")
    build.add_argument("--run-id", type=number, help="also fill the runtime area with this run id (a new value "
                       "for every run); the loader then has nothing to write into the header unless there are segments")
    build.add_argument("--entry", type=number)
    build.add_argument("--entry-r0", type=number)
    build.add_argument("--entry-r1", type=number)
    build.add_argument("--entry-r2", type=number)
    build.add_argument("--entry-only", action="store_true", help="kernel without segments (the loader placed the image)")
    build.add_argument("--seg", action="append", metavar="DST:FILE")
    build.add_argument("--jump-bite-s", type=number, help="reprogram the watchdog to this bite before the jump")
    build.add_argument("--tz-first-s", type=number, help="hold-tzpet, hold-tzpet-long: first TrustZone pet this long after entry (60)")
    build.add_argument("--tz-period-s", type=number, help="hold-tzpet-long: then one every this long (240)")
    build.add_argument("--tz-count", type=number, help="TrustZone pets to send (hold-tzpet: 1, hold-tzpet-long: 8); the loader must supply as many tokens")
    build.add_argument("--tz-tries", type=number, help="most smc instructions for one pet when TrustZone answers 'interrupted' (4096)")
    build.add_argument("--tz-window", metavar="LO:LAST", help="pages the loader's SCM buffer may be in "
                       "(default 0x81cc5000:0x86432fff, the low QNX sysram range)")
    build.set_defaults(run=command_build)
    show = commands.add_parser("show", help="decode a blob")
    show.add_argument("blob")
    show.set_defaults(run=command_show)
    decode = commands.add_parser("decode", help="decode the trace from saved `pmem-object read` output or raw bytes")
    decode.add_argument("dump", nargs="+")
    decode.add_argument("--base", type=lambda text: int(text, 16), default=0,
                        help="hex offset of the object inside the source that was read (default 0)")
    decode.set_defaults(run=command_decode)
    runtime = commands.add_parser("rt", help="fill the runtime area like the loader does")
    runtime.add_argument("blob")
    runtime.add_argument("-o", "--output", required=True)
    runtime.add_argument("--run-id", type=number, required=True)
    runtime.add_argument("--seg-src")
    runtime.add_argument("--word", action="append", metavar="INDEX=VALUE")
    runtime.set_defaults(run=command_rt)
    table = commands.add_parser("tztab", help="token table of the TrustZone pet from a tzwdt-state export file")
    table.add_argument("--export", required=True)
    table.add_argument("-o", "--output", required=True)
    table.add_argument("--count", type=number, help="tokens to take (default: all, at most %d)" % D["TZ_MAX_TOKENS"])
    table.add_argument("--left-ms", type=number, help="milliseconds to the next stock pet (trace only)")
    table.set_defaults(run=command_tztab)
    args = parser.parse_args()
    try:
        args.run(args)
    except Refused as error:
        print("REFUSED: %s" % error, file=sys.stderr)
        sys.exit(2)


if __name__ == "__main__":
    main()
