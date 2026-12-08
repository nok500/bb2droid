#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host tests of the MSM8974 payload (the Passport): the built machine code under Unicorn.

    emu-msm8974.py [<template> [<tz template>]]   (defaults ../out/passport/payload.bin and
                                                    ../out/passport/payload-tz.bin; run through run.sh)

The machine of emu.py, with the Passport's devices in place of the KPSS block: the AP watchdog
page at 0xF9017000 (pet +0x04, enable +0x08, status +0x0C, bark +0x10, bite +0x14, the stock
bark 25 s and bite 26 s) and the 32768 Hz MPM sleep counter at 0xFC4A3000, which runs from model
time and wraps at 2^32. Every write to the watchdog page but RST <- 1 is a failure, and so is any
write to the counter page, any read of it but the count, and a read of the watchdog page outside
the five registers. Memory is the Passport's: the trace object in the free tail of preserved
memory, the stock ring halves at 0x5000 and 0x9000, and trap pages on the reset_info page, the
preserved-memory TOC, page zero, the ramdump page, the shared IMEM page, SMEM and TrustZone RAM.

It also checks what make-payload.py does with the Passport's profile: the presets, the header it
writes, and its MSM8974 refusals (watchdog reprogramming, a timer period, TrustZone pets without
SCM windows, a long hold, a template built for the Classic).

The limits of emu.py hold here too, and one more: the register layout of the watchdog page and
the counter's rate were read on a Passport, but what the hardware does at a bite is the model's.
A pass says nothing about the phone.
"""
import importlib.util
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("DEVICE", "passport")
sys.dont_write_bytecode = True
_spec = importlib.util.spec_from_file_location("emu", os.path.join(HERE, "emu.py"))
emu = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(emu)
from unicorn import UC_HOOK_MEM_READ   # noqa: E402

mk, D, check, near = emu.mk, emu.D, emu.check, emu.near
if mk.SOC != "msm8974":
    raise SystemExit("emu-msm8974.py needs an MSM8974 device profile (DEVICE=%s is %s)" % (mk.DEVICE, mk.SOC))

# The layout as read on a Passport (devices/passport/README.md), written here rather than taken
# from payload.h: a wrong offset there must fail these tests, not move the model with it.
WDT, MPM = 0xF9017000, 0xFC4A3000
RST, EN, STS, BARK, BITE = 0x04, 0x08, 0x0C, 0x10, 0x14
COUNT = 0x00
STOCK_BARK, STOCK_BITE = 0xC8000, 0xD0000      # read on a Passport: 25 s and 26 s
MPM_HZ = 32768
RATE = MPM_HZ / 1000.0 / mk.TICKS_PER_MS       # payload milliseconds per model millisecond (32.768 / 33)
PMEM = mk.PMEM_TAIL[0]
WORDS, CRUMB, LOG, LOG_LEN, RAMCON = PMEM, PMEM + 0x1000, PMEM + 0x2000, 0x3E000, PMEM + 0x40000
RING = mk.RING_HALVES[1]
BASE_A, BASE_B = 0x20000000, 0xC1235000         # low bank above the blob floor, and the high bank
KERNEL, DTB = mk.PRESETS["kernel"]["entry_pa"], mk.PRESETS["kernel"]["entry_r2"]
TRAPS = [(0x00000000, 0x1000, "page zero"), (0x00004000, 0x1000, "reset_info page"),
         (0x0000D000, 0x1000, "preserved-memory TOC"), (0x013FC000, 0x4000, "ramdump page"),
         (0x0FA00000, 0x1000, "SMEM (first page)"), (0x0FC00000, 0x1000, "TrustZone RAM (first page)"),
         (0xFE805000, 0x1000, "shared IMEM page"), (CRUMB, 0x1000, "Linux breadcrumb page"),
         (RAMCON, 0x2000, "Linux ram_console (first pages)")]
WDT_READS = {EN, STS, BARK, BITE}


class Passport(emu.Machine):
    traps = TRAPS
    words_at, log_at = WORDS, (LOG, LOG_LEN)

    def __init__(self, blob, base, mpm_start=0x00C0FFEE, **kwargs):
        self.mpm0 = mpm_start
        kwargs.setdefault("bark", STOCK_BARK)
        kwargs.setdefault("bite", STOCK_BITE)
        super().__init__(blob, base, **kwargs)

    def add_devices(self):
        self.map(WDT, 0x1000)
        self.map(MPM, 0x1000)
        self.uc.hook_add(UC_HOOK_MEM_READ, self.on_wdt_read, begin=WDT, end=WDT + 0xFFF)
        self.uc.hook_add(UC_HOOK_MEM_READ, self.on_mpm_read, begin=MPM, end=MPM + 0xFFF)

    def set_regs(self):
        for offset, value in ((EN, 1), (STS, 0x0000F00D), (BARK, self.bark), (BITE, self.bite)):
            self.uc.mem_write(WDT + offset, struct.pack("<I", value))

    def count(self):
        if self.frozen_value is not None:
            return self.frozen_value
        if self.flutter:
            return 0x1000 + (self.count_reads & 1)
        value = (int(self.t * MPM_HZ / emu.DGT_HZ) + self.mpm0) & 0xFFFFFFFF
        if self.freeze_at is not None and self.now_ms() >= self.freeze_at:
            self.frozen_value = value
        return value

    def on_wdt_read(self, uc, access, address, size, value, user):
        self.kpss_reads += 1
        if size != 4 or address - WDT not in WDT_READS:
            self.violations.append("watchdog page read at +0x%x size %d" % (address - WDT, size))

    def on_mpm_read(self, uc, access, address, size, value, user):
        self.kpss_reads += 1
        if size != 4 or address != MPM + COUNT:
            self.violations.append("MPM page read at +0x%x size %d" % (address - MPM, size))
            return
        self.count_reads += 1
        step = self.step if self.jitter is None else self.jitter.uniform(0.05, 5.0) * emu.MS
        if self.stall and self.stall[0] == self.count_reads:
            step += self.stall[1] * emu.MS
        self.t += step
        if self.count_reads == 1:
            self.t0 = self.now_ms()
        uc.mem_write(address, struct.pack("<I", self.count()))
        self.watchdog()
        self.tz_watchdog()

    def device_write(self, address, size, value):
        if MPM <= address < MPM + 0x1000:
            self.violations.append("MPM page write +0x%x <- 0x%x" % (address - MPM, value))
            return True
        if not WDT <= address < WDT + 0x1000:
            return False
        offset = address - WDT
        self.wdt_writes.append((offset, value, self.now_ms()))
        if size == 4 and offset == RST and value == 1:
            self.last_pet, self.barked = self.t, False
            self.pets.append(self.now_ms())
        else:
            self.violations.append("watchdog page write +0x%x <- 0x%x size %d" % (offset, value, size))
        return True


def config(preset, **changes):
    cfg = mk.base_config()
    cfg.update(mk.PRESETS[preset])
    cfg.update(pmem_base=PMEM, words_pa=WORDS, words_len=0x1000, log_pa=LOG, log_len=LOG_LEN)
    cfg.update(changes)
    return cfg


def make(template, cfg, seg_src=()):
    return emu.make(template, cfg, seg_src=seg_src)


def clock_ok(m, text, slack):
    """The payload counts 33 ticks a millisecond of a 32.768-tick one: its milliseconds are 0.7 % long."""
    worst = max((abs((model - m.t0) * RATE - ms) for ms, model in m.clock if model >= m.t0), default=1e9)
    check(worst <= slack, "%s: the payload's millisecond count follows model time x %.5f (worst difference %.1f ms over %d traces)"
          % (text, RATE, worst, len(m.clock)))


def pets_ok(m, period, extra):
    model = period / RATE
    return all(model - 0.5 <= b - a <= model + extra for a, b in zip(m.pets, m.pets[1:]))


def only_pets(m, count, text):
    check([w[:2] for w in m.wdt_writes] == [(RST, 1)] * count,
          "%s: the only register writes are %d x RST<-1 (%s)" % (text, count, [(hex(o), v) for o, v, _ in m.wdt_writes]))


# ------------------------------------------------------------------ tests

def test_hold(template):
    """Preset hold: three beats with pets, then the stock watchdog bites 26 s after the last pet."""
    for label, base, with_ring in (("hold@0x%08x+ring" % BASE_A, BASE_A, True), ("hold@0x%08x" % BASE_B, BASE_B, False)):
        cfg = config("hold", ring_pa=RING if with_ring else 0, ring_len=mk.RING_LEN if with_ring else 0)
        blob = make(template, cfg)
        size, idx0 = 0x3FE0, 0x3FE0 - 100
        m = Passport(blob, base, ring=(RING, 0xBEEFEEEE, size, idx0) if with_ring else None).run()
        emu.clean(m, label)
        check(m.stopped == "bite", "%s: ends with the watchdog bite (%s)" % (label, m.stopped))
        stages = m.stages()
        head = ["ENTER", "PET0", "VECTORS", "HOLD", "BEAT", "BEAT", "BEAT", "HOLD_END", "FINAL"]
        ticks = stages[len(head):]
        check(stages[:len(head)] == head and ticks and set(ticks) == {"TICK"},
              "%s: stage order ENTER PET0 VECTORS HOLD BEATx3 HOLD_END FINAL TICK... (%s)" % (label, stages[:12]))
        lines = m.lines()
        check(None not in lines and [line[1] for line in lines] == list(range(1, len(lines) + 1)),
              "%s: %d text-log lines, well formed, sequence 1..n" % (label, len(lines)))
        check(len(m.pets) == 4 and m.pets[0] < 1 and pets_ok(m, 1000, 12),
              "%s: 4 pets, the first at entry, then one per payload second (%s)" % (label, ["%.1f" % p for p in m.pets]))
        clock_ok(m, label, 2)
        only_pets(m, 4, label)
        events, last = dict(m.events), m.pets[-1] if m.pets else 0.0
        check(near(events.get("bark", 0) - last, 25000, 5) and near(events.get("bite", 0) - last, 26000, 5),
              "%s: stock bark %.2f s and bite %.2f s after the last pet" % (label, (events.get("bark", 0) - last) / 1000,
                                                                              (events.get("bite", 0) - last) / 1000))
        expected = int((events.get("bite", 0) - m.word(D["AUX_MS_FINAL"]) / RATE) * RATE // 1000)
        check(abs(len(ticks) - expected) <= 1 and m.aux("AUX_TICKS") == len(ticks),
              "%s: %d one-second ticks before the bite (about %d expected)" % (label, len(ticks), expected))
        check(m.word(D["W_MAGIC"]) == D["PAYLOAD_WORDS_MAGIC"] and m.word(D["W_RUN_ID"]) == emu.RUN_ID and
              m.word(D["W_SEQ"]) == len(lines), "%s: word page magic, run id, sequence = number of log lines" % label)
        check(m.aux("AUX_WDT_BARK") == STOCK_BARK and m.aux("AUX_WDT_BITE") == STOCK_BITE and m.aux("AUX_WDT_EN") == 1 and
              m.aux("AUX_WDT_STS") == 0xF00D and m.aux("AUX_WDT_88") == 0 and m.aux("AUX_DGT_EN") == 0 and
              m.aux("AUX_DGT_MATCH") == 0 and m.aux("AUX_PERIOD") == 0,
              "%s: the watchdog's registers read back into the trace; no MSM8960 register, period 0" % label)
        check(m.aux("AUX_PETS") == 4 and m.aux("AUX_BEATS") == 3 and m.aux("AUX_GLITCHES") == 0 and m.aux("AUX_CAPPED") == 0 and
              m.aux("AUX_TMR_STATE") == 0, "%s: pets 4, beats 3, no timer glitch, no forced millisecond" % label)
        memory = dict(enumerate(bytes(m.uc.mem_read(WORDS, 0x1000))))
        memory.update((0x2000 + i, byte) for i, byte in enumerate(bytes(m.uc.mem_read(LOG, 0x1000))))
        report = mk.decode_trace(memory)
        check("ok: the payload passed" in report and "payload stages reached: ENTER PET0 VECTORS HOLD BEAT HOLD_END FINAL TICK" in report,
              "%s: `make-payload.py decode` reads this run's word page and text log" % label)
        if with_ring:
            text, same, idx1 = m.ring_appended()
            check(text.startswith("\nB2DH s=") and same and idx1 == (idx0 + len(text)) % size,
                  "%s: the ring half at 0x%x got lines (%d bytes), wrapped, nothing else changed" % (label, RING, len(text)))


def test_timer(template):
    # the counter passes 2^32 during the hold
    m = Passport(make(template, config("hold")), BASE_A, mpm_start=0xFFFFFFFF - 40000).run()
    emu.clean(m, "MPM wrap")
    clock_ok(m, "MPM counter across the 32-bit wrap", 2)
    check(m.stopped == "bite" and len(m.pets) == 4 and pets_ok(m, 1000, 12) and m.aux("AUX_GLITCHES") == 0,
          "MPM counter across the 32-bit wrap: pets on time, no glitch")
    # the count freezes 1.5 s in
    m = Passport(make(template, config("hold", stuck_limit=64)), BASE_A, freeze_at_ms=1500).run()
    stages = m.stages()
    emu.clean(m, "MPM frozen")
    check(m.stopped == "spin" and stages == ["ENTER", "PET0", "VECTORS", "HOLD", "BEAT", "BEAT", "HOLD_END", "FINAL", "E_TIMER"] and
          m.lines()[-1][3] == D["TMR_STUCK"] and len(m.pets) == 2 and m.aux("AUX_TMR_STATE") == D["TMR_STUCK"],
          "MPM frozen at 1.5 s: TMR_STUCK, pets stop (2 so far), spin (%s)" % stages[4:])
    only_pets(m, 2, "MPM frozen")
    # the CPU is taken away for 500 ms once: a free-running counter sees the step, counts a glitch
    m = Passport(make(template, config("hold")), BASE_A, stall=(300, 500)).run()
    gaps = [b - a for a, b in zip(m.pets, m.pets[1:])]
    check(m.stopped == "bite" and not m.violations and m.aux("AUX_GLITCHES") == 1 and min(gaps) >= 999.5,
          "500 ms stall: 1 glitch counted, no wait shorter than 1 s (%s)" % ["%.0f" % g for g in gaps])
    # irregular polling (0.05..5 ms per read)
    m = Passport(make(template, config("hold")), BASE_A, jitter=random.Random(6)).run()
    emu.clean(m, "irregular polling")
    clock_ok(m, "irregular polling", 2)
    check(m.stopped == "bite" and len(m.pets) == 4 and pets_ok(m, 1000, 45),
          "irregular polling: pets at %s ms" % ["%.1f" % p for p in m.pets])
    # no device page in the header: not one register access
    cfg = config("hold", kpss_base=0)
    cfg["flags"] = D["F_VECTORS"]
    m = Passport(make(template, cfg), BASE_A).run()
    check(m.stopped == "spin" and m.kpss_reads == 0 and not m.wdt_writes and not m.violations and
          m.stages() == ["ENTER", "VECTORS", "E_TIMER", "HOLD", "BEAT", "HOLD_END", "FINAL", "E_TIMER"],
          "no watchdog page in the header: not one register access, trace only, spin")


def test_refuse_to_start(template):
    """A blob edited by hand (checksum recomputed) that names the Classic's KPSS block: the header
    check refuses it before any device access."""
    blob = make(template, config("hold"))
    for text, case in (("H_KPSS_BASE = the Classic's 0x0208A000", emu.edit(blob, {"H_KPSS_BASE": D["KPSS_BASE"]})),
                       ("H_KPSS_BASE = the MPM page", emu.edit(blob, {"H_KPSS_BASE": MPM}))):
        m = Passport(case, BASE_A).run()
        emu.spin_only(m, text)


def test_kernel(template):
    rng = random.Random(8)
    zimage = bytes(rng.getrandbits(8) for _ in range(70003))
    dtb = bytes(rng.getrandbits(8) for _ in range(1500))
    for base in (BASE_A, BASE_B):
        label = "kernel@0x%08x" % base
        sources = [(0x30000000, zimage), (0x30100000, dtb)]
        cfg = config("kernel", segs=[(KERNEL, zimage), (DTB, dtb)])
        m = Passport(make(template, cfg, seg_src=[a for a, _ in sources]), base, sources=sources)
        m.watch_entry(KERNEL)
        m.run()
        emu.clean(m, label)
        check(m.stages() == ["ENTER", "PET0", "VECTORS", "HOLD", "HOLD_END", "RELOC_CHECK", "RELOC_COPY", "RELOC_OK", "JUMP"],
              "%s: stage order ... RELOC_CHECK RELOC_COPY RELOC_OK JUMP (%s)" % (label, m.stages()[4:]))
        check(bytes(m.uc.mem_read(KERNEL, len(zimage))) == zimage and bytes(m.uc.mem_read(DTB, len(dtb))) == dtb,
              "%s: kernel and device tree copied exactly" % label)
        jump = m.jump or {}
        check(m.stopped == "jump" and jump.get("pc") == KERNEL and jump.get("r") == [0, 0xFFFFFFFF, DTB, 0],
              "%s: jump to 0x%08x with r0=0 r1=~0 r2=0x%08x (the device tree)" % (label, KERNEL, DTB))
        check(jump.get("cpsr", 0) & 0x1BF == 0x193 and not jump.get("sctlr", 1) & 5,
              "%s: at the entry: SVC, ARM state, A and I masked, MMU and D-cache off" % label)
        only_pets(m, 3, label)


def test_v2_template(tz_template):
    """The version 2 build for this SoC, without F_TZ_PET: the same hold, and no smc."""
    m = Passport(make(tz_template, config("hold")), BASE_A, scm=None).run()
    emu.clean(m, "hold, version 2 template")
    check(m.stopped == "bite" and len(m.pets) == 4 and not m.smc_calls,
          "hold, version 2 template: 4 pets, the bite, not one smc")
    only_pets(m, 4, "hold, version 2 template")


def test_make_payload(template, tz_template):
    """make-payload.py with the Passport's profile."""
    def refused(cfg, text, needle, tpl=template):
        try:
            mk.make_blob(tpl, cfg)
        except mk.Refused as error:
            check(needle in str(error), "make-payload refuses %s (%s)" % (text, error))
            return
        check(False, "make-payload refuses %s" % text)

    check("hold-quick" not in mk.PRESETS and not any(p["flags"] & D["F_WDT_FALLBACK"] for p in mk.PRESETS.values()),
          "make-payload: no hold-quick preset and no fallback flag in any preset")
    blob, _, _ = mk.make_blob(template, config("hold"))
    check(mk.get(blob, D["H_KPSS_BASE"]) == WDT and mk.get(blob, D["H_TICKS_PER_MS"]) == 33 and
          mk.get(blob, D["H_TIMER_PERIOD"]) == 0 and mk.get(blob, D["H_RAM_LO"]) == 0 and mk.get(blob, D["H_RAM_LAST"]) == 0xDFFFFFFF,
          "make-payload: header names the watchdog page, 33 ticks/ms, period 0, RAM 0x0..0xDFFFFFFF")
    check("watchdog      0xf9017000" in mk.describe(blob) and "MPM counter 0xfc4a3000" in mk.describe(blob),
          "make-payload show: names the watchdog page and the MPM clock")
    for name in mk.REPROGRAM_FLAGS:
        cfg = config("hold")
        cfg["flags"] |= D[name]
        refused(cfg, name, "no watchdog reprogramming")
    refused(config("hold", timer_period=1000), "a timer period", "wraps at 2^32")
    refused(config("hold", hold_period_ms=20001), "a 20.001 s hold period with pets", "above 20 s")
    mk.make_blob(template, config("hold", hold_period_ms=20000))
    check(True, "make-payload accepts a 20 s hold period")
    refused(config("hold", kpss_base=D["KPSS_BASE"]), "the Classic's KPSS block", "only 0xf9017000")
    refused(config("hold-tzpet", tz_window=(0x20000000, 0x20000FFF)), "TrustZone pets", "no SCM buffer windows", tz_template)
    refused(config("hold"), "a synthetic Classic template", "built for msm8960", mk.synthetic_template(soc="msm8960"))
    classic = os.path.join(os.path.dirname(HERE), "out", "payload.bin")
    if os.path.exists(classic):
        refused(config("hold"), "the Classic's built template", "built for msm8960", open(classic, "rb").read())
    refused(config("hold", pmem_base=0xBFEFB000, words_pa=0xBFEFB000, log_pa=0xBFEFD000), "the Classic's preserved memory",
            "free preservedmem tail")
    refused(config("kernel", segs=[(0x30000000, b"1234")], entry_pa=0x30000000), "a segment in the free low RAM", "outside the Linux banks")


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else mk.DEFAULT_TEMPLATE
    tz_path = sys.argv[2] if len(sys.argv) > 2 else mk.TZ_TEMPLATE
    template, tz_template = open(path, "rb").read(), open(tz_path, "rb").read()
    for name, data in ((path, template), (tz_path, tz_template)):
        mk.check_template(data)
    runs = [(template, [test_hold, test_timer, test_refuse_to_start, test_kernel]), (tz_template, [test_v2_template])]
    for data, tests in runs:
        version = mk.get(data, D["H_VERSION"])
        emu.Machine.stack_top, emu.Machine.deepest_stack = mk.get(data, D["H_MEM_SIZE"]), 0
        emu.Machine.table_size = D["TZ_TAB_BYTES"] if version == D["PAYLOAD_VERSION_TZ"] else 0
        print("--- MSM8974 template version %d, %d bytes" % (version, len(data)))
        for test in tests:
            before, failed_before = emu.passed, len(emu.failures)
            test(data)
            print("%-24s %3d checks passed, %d failed" % (test.__name__, emu.passed - before, len(emu.failures) - failed_before))
    before, failed_before = emu.passed, len(emu.failures)
    test_make_payload(template, tz_template)
    print("%-24s %3d checks passed, %d failed" % ("test_make_payload", emu.passed - before, len(emu.failures) - failed_before))
    print("emu-msm8974: %d checks passed, %d failed" % (emu.passed, len(emu.failures)))
    sys.exit(1 if emu.failures else 0)


if __name__ == "__main__":
    main()
