#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host tests of the payload: the built machine code under the Unicorn CPU emulator.

    emu.py [<template> [<tz template>]]   (defaults ../out/payload.bin and
                                           ../out/payload-tz.bin; run through run.sh)

What runs is out/payload.bin itself, turned into blobs by make-payload.py (and, for the
refusal tests, edited by hand with a recomputed checksum). The machine: one Cortex-A15, MMU off,
only the pages a test needs are mapped, a model of the KPSS timer block (DGT counter and the
watchdog) behind memory hooks. Every write the payload makes is checked against the list of
places that test allows; anything else is a failure.

Limits, all of them: Unicorn is not a Krait and there is no TrustZone, no FIQ, no cache, no
second core and no real watchdog. The watchdog model bites `bite` after the last pet and nothing
else; what the device does at the bark (TrustZone) is not modelled. Time is the model's: every
read of the DGT count advances it by a fixed step. A pass says the logic of the code is what the
contract says. It says nothing about the phone.

The version 2 template (TrustZone pet, presets hold-tzpet and hold-tzpet-long) runs against a stand-in for TrustZone
behind the `smc` instruction: it looks at the registers and the buffer the way the stock manager
leaves them, checks the token against SHA-256(LE32(counter + 1) || H), answers in the buffer and
keeps a deadline that only an accepted pet moves. Every part of that stand-in is an assumption
about the real TrustZone except the buffer layout, which is the stock manager's. It shows that the payload sends what the stock software sends
and records what comes back; it cannot show what the device's TrustZone will answer.
"""
import hashlib
import os
import importlib.util
import random
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True      # no __pycache__ next to make-payload.py
_spec = importlib.util.spec_from_file_location("make_payload", os.path.join(os.path.dirname(HERE), "make-payload.py"))
mk = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mk)
from unicorn import (UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INTR, UC_HOOK_MEM_FETCH_UNMAPPED, UC_HOOK_MEM_READ,   # noqa: E402
                     UC_HOOK_MEM_READ_UNMAPPED, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_WRITE_UNMAPPED,
                     UC_MODE_ARM, UC_PROT_ALL, Uc, UcError)
from unicorn.arm_const import (UC_ARM_REG_CP_REG, UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC,  # noqa: E402
                               UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_SPSR, UC_CPU_ARM_CORTEX_A15)

D = mk.D
KPSS = D["KPSS_BASE"]
DGT_HZ = 6749799                    # rate of the KPSS DGT counter on the phone
MS = DGT_HZ / 1000.0
STOCK_MATCH = 0x2327E
STOCK_BARK, STOCK_BITE = 0x18FF38, 0x1B7F24
BASE_A, BASE_B = 0x90C40000, 0xC1235000
PMEM = 0xBFEFB000
WORDS, CRUMB, LOG, LOG_LEN, RAMCON = PMEM, PMEM + 0x1000, PMEM + 0x2000, 0x3E000, PMEM + 0x40000
RING = 0xBFFFB000
RUN_ID = 0x1203E601
CPSR_DEVICE = 0x6000019F            # SYS, A and I masked, F clear: what the device shows after cpsid aif
SCTLR_OFF = 0x10C56078              # the device's 0x10C5787D with M, C, I and Z cleared; V still set
TRAPS = [(0x2A03F000, 0x1000, "IMEM page"), (0xBFFFF000, 0x1000, "ramdump descriptor"),
         (0xBF1F6000, 0x2000, "reset_info + preservedmem TOC"), (CRUMB, 0x1000, "Linux breadcrumb page"),
         (RAMCON, 0x2000, "Linux ram_console (first pages)")]
STAGE = {value: name[3:] for name, value in D.items() if name.startswith("ST_")}
# TrustZone stand-in: example values of the shape the stock software produces
SCM_PA = 0x81ED0000
TZ_COUNTER = 0x023DF118             # bide's counter at the handoff: the next token is for counter + 1
TZ_H = hashlib.sha256(b"model of bide's H").digest()
# the buffer as the last stock command (id 0x3f802) left it: response header 0xc 0xc 1, status 0, a stale value
SCM_LEFTOVER = struct.pack("<8I", 0xC, 0xC, 1, 0x0003F802, 0, 1, 0, 0x81ED0114) + bytes(range(0x40, 0x64))
TZ_DEADLINE_MS = 595000             # assumed: TrustZone takes the CPU this long after the last accepted pet
TZ_SINCE_MS = 30000                 # assumed: the last stock pet was this long before the entry
EXCP_SMC = 13
LINE = re.compile(r"^B2DH s=([0-9a-f]{2}) n=([0-9a-f]{4}) t=([0-9a-f]{8}) v=([0-9a-f]{8})$")

passed, failures = 0, []


def check(condition, text):
    global passed
    if condition:
        passed += 1
    else:
        failures.append(text)
        print("  FAIL " + text)
    return condition


def config(preset, **changes):
    cfg = mk.base_config()
    cfg.update(mk.PRESETS[preset])
    cfg.update(pmem_base=PMEM, words_pa=WORDS, words_len=0x1000, log_pa=LOG, log_len=LOG_LEN)
    cfg.update(changes)
    return cfg


def make(template, cfg, runtime=True, seg_src=(), run_id=RUN_ID):
    blob, _, _ = mk.make_blob(template, cfg)
    if runtime:
        blob = mk.fill_runtime(blob, run_id, seg_src, {0: 0x11111111, 7: 0x77777777})
    return blob


def edit(blob, fields=None, raw=None, fix=True):
    """A blob changed by hand; with fix the checksum is recomputed (make-payload.py would refuse these)."""
    out = bytearray(blob)
    for name, value in (fields or {}).items():
        struct.pack_into("<I", out, D[name], value)
    for offset, value in (raw or {}).items():
        struct.pack_into("<I", out, offset, value)
    if fix:
        struct.pack_into("<I", out, D["H_CHECKSUM"], mk.blob_checksum(bytes(out)))
    return bytes(out)


class Machine:
    """The Classic: the KPSS block at KPSS, the trap pages of TRAPS, the trace at WORDS and LOG.
    A machine for another SoC (emu-msm8974.py) replaces the class values and the device methods."""
    traps = TRAPS                       # (address, size, name): pages that must stay unchanged
    words_at, log_at = WORDS, (LOG, LOG_LEN)
    deepest_stack = 0                   # over all machines: bytes of stack the payload used
    stack_top = 0                       # the template's H_MEM_SIZE (one test edits the header's copy)
    table_size = 0                      # the template's token table (version 2), 0 for version 1

    def __init__(self, blob, base, allow=None, step_ms=1.0, dgt_en=3, match=STOCK_MATCH, dgt_start=1234,
                 bark=STOCK_BARK, bite=STOCK_BITE, wdt_on=True, cpsr=CPSR_DEVICE, sctlr=SCTLR_OFF,
                 jitter=None, freeze_at_ms=None, stall=None, flutter=False, ring=None, sources=(),
                 table=None, scm=None, tz="accept", tz_interrupts=0, scm_rom=False):
        self.blob, self.base = blob, base
        self.file_size, self.mem_size = mk.get(blob, D["H_FILE_SIZE"]), mk.get(blob, D["H_MEM_SIZE"])
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A15)
        self.mapped = set()
        self.violations, self.error, self.stopped = [], None, None
        # model time, in DGT ticks
        self.t, self.step, self.jitter = 0.0, step_ms * MS, jitter
        self.dgt_en, self.match, self.dgt0 = dgt_en, match, dgt_start
        self.freeze_at, self.frozen_value, self.stall, self.flutter = freeze_at_ms, None, stall, flutter
        self.count_reads = self.kpss_reads = 0
        self.bark, self.bite, self.wdt_on = bark, bite, wdt_on
        self.last_pet, self.barked, self.events = 0.0, False, []
        self.wdt_writes = []            # (offset, value, model ms)
        self.pets = []                  # model ms of every RST <- 1
        self.own_writes = self.channel_writes = 0
        self.clock = []                 # (the payload's ms, model ms) at every trace
        self.t0 = 0.0
        self.stop_on_stage = None
        self.stop_on_beats = None       # stop when the payload reports this many heartbeats
        self.jump = None
        # memory
        self.map(base, self.mem_size, fill=0xA5)        # the loader does not clear anything
        uc.mem_write(base, blob)
        # version 2: the loader's token table sits right above the file image; the payload only reads it
        self.table_bytes = Machine.table_size
        self.state_top = self.file_size + self.table_bytes + 0x100
        if table is not None:
            uc.mem_write(base + self.file_size, table)
        self.table_before = bytes(uc.mem_read(base + self.file_size, self.table_bytes))
        # the stock SCM buffer page and the TrustZone stand-in behind `smc`
        self.scm, self.scm_writes, self.smc_calls, self.tz_events = scm, [], [], []
        self.tz_mode, self.tz_interrupts, self.tz_counter, self.tz_last_pet = tz, tz_interrupts, TZ_COUNTER, -TZ_SINCE_MS * MS
        self.tz_deadline = TZ_DEADLINE_MS if scm is not None or self.table_bytes else None
        if scm is not None:
            self.map(scm, 0x1000, fill=0x77)
            uc.mem_write(scm, SCM_LEFTOVER)
            self.scm_before = bytes(uc.mem_read(scm, 0x1000))
            if scm_rom:                 # a page that does not keep what is written to it
                uc.hook_add(UC_HOOK_MEM_READ, lambda uc, access, address, size, value, user:
                            uc.mem_write(scm + 0xC, struct.pack("<I", 0x0003F802)), begin=scm + 0xC, end=scm + 0xF)
        uc.hook_add(UC_HOOK_INTR, self.on_intr)
        self.snap = {}
        for address, size, name in self.traps:
            self.map(address, size, fill=0x5A)
            self.snap[name] = (address, bytes(uc.mem_read(address, size)))
        self.allow = []                 # (first, last, name)
        self.ring = None
        header = lambda name: mk.get(blob, D[name])
        if allow is None:
            if header("H_WORDS_PA"):
                self.permit(header("H_WORDS_PA"), 0x1000, "word page")
            if header("H_LOG_PA"):
                self.permit(header("H_LOG_PA"), header("H_LOG_LEN"), "text log")
            for i in range(header("H_NSEG")):
                at = D["H_SEG"] + i * D["SEG_SIZE"]
                self.permit(mk.get(blob, at), mk.get(blob, at + 4), "segment %d" % i)
        else:
            for first, size, name in allow:
                self.permit(first, size, name)
        if ring is not None:            # (address, magic, buf_size, buf_idx)
            address, magic, size, index = ring
            self.map(address, 0x4000, fill=0x6B)
            uc.mem_write(address, struct.pack("<III", magic, size, index) + bytes(range(0xE0, 0xF4)))
            self.ring = address
            self.ring_before = bytes(uc.mem_read(address, 0x4000))
            self.ring_size0 = size
        for address, data in sources:
            self.map(address, len(data))
            uc.mem_write(address, data)
        # CPU state at entry: everything else is garbage on purpose
        uc.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 0, sctlr))
        uc.reg_write(UC_ARM_REG_CPSR, cpsr)
        for i in range(13):
            uc.reg_write(UC_ARM_REG_R0 + i, 0xDEAD0000 + i)
        uc.reg_write(UC_ARM_REG_SP, 0x00000BAD)
        uc.reg_write(UC_ARM_REG_LR, 0x00000BAD)
        uc.hook_add(UC_HOOK_MEM_WRITE, self.on_write)
        self.add_devices()
        uc.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED | UC_HOOK_MEM_FETCH_UNMAPPED, self.on_unmapped)
        # every `b .` / `bne .` of the code is a place the payload may stop for good
        self.spin = None
        for offset in range(D["PAYLOAD_HDR_SIZE"], self.file_size, 4):
            if mk.get(blob, offset) in (0xEAFFFFFE, 0x1AFFFFFE):
                uc.hook_add(UC_HOOK_CODE, self.on_spin, begin=base + offset, end=base + offset)
        self.set_regs()

    # ---- memory helpers
    def map(self, address, size, fill=None):
        first, last = address & ~0xFFF, (address + size - 1) | 0xFFF
        for page in range(first, last + 1, 0x1000):
            if page not in self.mapped:
                self.uc.mem_map(page, 0x1000, UC_PROT_ALL)
                self.mapped.add(page)
                if fill is not None:
                    self.uc.mem_write(page, bytes([fill]) * 0x1000)

    def permit(self, first, size, name):
        self.map(first, size, fill=0x33)
        self.allow.append((first, first + size - 1, name))

    def r32(self, address):
        return struct.unpack("<I", self.uc.mem_read(address, 4))[0]

    def cp(self, crn, crm, op1, op2):
        return self.uc.reg_read(UC_ARM_REG_CP_REG, (15, 0, 0, crn, crm, op1, op2))

    def now_ms(self):
        return self.t / MS

    # ---- the KPSS model
    def add_devices(self):
        self.map(KPSS, 0x1000)
        self.uc.hook_add(UC_HOOK_MEM_READ, self.on_kpss_read, begin=KPSS, end=KPSS + 0xFFF)

    def set_regs(self):
        regs = {D["KPSS_DGT_MATCH"]: self.match, D["KPSS_DGT_EN"]: self.dgt_en, D["KPSS_WDT_EN"]: 0,   # EN reads 0 on the device
                D["KPSS_WDT_STS"]: 0x00012345, D["KPSS_WDT_BARK"]: self.bark, D["KPSS_WDT_BITE"]: self.bite,
                D["KPSS_UNK88"]: 0x01000303, D["KPSS_UNK00"]: 0, 0x48: 0x0A}
        for offset, value in regs.items():
            self.uc.mem_write(KPSS + offset, struct.pack("<I", value))

    def count(self):
        if self.frozen_value is not None:
            return self.frozen_value
        ticks = int(self.t) + self.dgt0
        if self.flutter:                # moves, but never adds up: A, A+1, A, A+1, ...
            return 0x1000 + (self.count_reads & 1)
        value = ticks % self.match if self.dgt_en & 2 else ticks & 0xFFFFFFFF
        if self.freeze_at is not None and self.now_ms() >= self.freeze_at:
            self.frozen_value = value
        return value

    def watchdog(self):
        if not self.wdt_on:
            return
        elapsed = self.t - self.last_pet
        if self.bark < self.bite and not self.barked and elapsed >= self.bark * DGT_HZ / 32768:
            self.barked = True
            self.events.append(("bark", self.now_ms()))
        if elapsed >= self.bite * DGT_HZ / 32768:
            self.events.append(("bite", self.now_ms()))
            self.stopped = "bite"
            self.uc.emu_stop()

    def tz_watchdog(self):
        """The stand-in's secure watchdog: nothing but an accepted pet moves its deadline."""
        if self.tz_deadline is not None and self.stopped is None and (self.t - self.tz_last_pet) / MS >= self.tz_deadline:
            self.tz_events.append(("tz-reset", self.now_ms()))
            self.stopped = "tz-reset"
            self.uc.emu_stop()

    def on_intr(self, uc, number, user):
        if number != EXCP_SMC:
            self.violations.append("CPU exception %d at pc 0x%08x" % (number, uc.reg_read(UC_ARM_REG_PC)))
            self.stopped = "exception"
            uc.emu_stop()
            return
        r = [uc.reg_read(UC_ARM_REG_R0 + i) for i in range(13)]
        call = dict(ms=self.now_ms(), r0=r[0], r1=r[1], r2=r[2], sp=uc.reg_read(UC_ARM_REG_SP), cpsr=uc.reg_read(UC_ARM_REG_CPSR),
                    last=self.word(D["W_LAST"]) if mk.get(self.blob, D["H_WORDS_PA"]) else None, last_pet=self.pets[-1] if self.pets else None,
                    buffer=bytes(uc.mem_read(r[2], D["TZ_BUF_BYTES"])) if (r[2] & ~0xFFF) in self.mapped else None, answer=None)
        self.smc_calls.append(call)
        self.t += 2 * MS                # a world switch and a SHA-256 take some time
        if self.tz_mode == "hang":      # TrustZone keeps the CPU
            self.stopped = "tz-hang"
            uc.emu_stop()
            return
        for i in (1, 2, 3):             # r1..r3 do not survive the call; r4..r12 do
            uc.reg_write(UC_ARM_REG_R0 + i, 0xBAD00000 + i)
        if self.tz_mode == "interrupted" or self.tz_interrupts > 0:
            self.tz_interrupts -= 1
            call["answer"] = "interrupted"
            uc.reg_write(UC_ARM_REG_R0, 1)
            uc.reg_write(UC_ARM_REG_R0 + 2, r[2])       # the resumed call finds its buffer again
            uc.reg_write(UC_ARM_REG_R0 + 1, r[1])
            return
        if self.tz_mode == "r0":
            call["answer"] = "r0"
            uc.reg_write(UC_ARM_REG_R0, 0xFFFFFFFC)
            return
        want = stock_buffer(r[2], hashlib.sha256(struct.pack("<I", (self.tz_counter + 1) & 0xFFFFFFFF) + TZ_H).digest())
        good = (r[0] == 1 and call["buffer"] is not None and call["buffer"][:0x18] == want[:0x18] and
                call["buffer"][0x20:] == want[0x20:] and self.tz_mode == "accept")
        if good:
            self.tz_counter += 1
            self.tz_last_pet = self.t
            self.tz_events.append(("accepted", self.now_ms()))
        call["answer"] = "accepted" if good else "rejected"
        if call["buffer"] is not None:
            uc.mem_write(r[2], struct.pack("<III", 0xC, 0xC, 1))                      # response header the stock software's pets get
            uc.mem_write(r[2] + D["TZ_BUF_STATUS"], struct.pack("<I", 0 if good else 0xFFFFFFF7))
        uc.reg_write(UC_ARM_REG_R0, 0)

    def on_kpss_read(self, uc, access, address, size, value, user):
        offset = address - KPSS
        self.kpss_reads += 1
        if size != 4 or offset not in (D["KPSS_DGT_MATCH"], D["KPSS_DGT_COUNT"], D["KPSS_DGT_EN"], D["KPSS_WDT_EN"],
                                       D["KPSS_WDT_STS"], D["KPSS_WDT_BARK"], D["KPSS_WDT_BITE"], D["KPSS_UNK88"]):
            self.violations.append("KPSS read at +0x%x size %d" % (offset, size))
        if offset == D["KPSS_DGT_COUNT"]:
            self.count_reads += 1
            step = self.step if self.jitter is None else self.jitter.uniform(0.05, 5.0) * MS
            if self.stall and self.stall[0] == self.count_reads:
                step += self.stall[1] * MS
            self.t += step
            if self.count_reads == 1:
                self.t0 = self.now_ms()     # the payload's clock starts at its first read
            uc.mem_write(address, struct.pack("<I", self.count()))
            self.watchdog()
            self.tz_watchdog()

    def on_write(self, uc, access, address, size, value, user):
        value &= (1 << (8 * size)) - 1
        base = self.base
        if self.scm is not None and self.scm <= address < self.scm + 0x1000:
            offset = address - self.scm     # the words the stock manager writes: +0x00..+0x17 and +0x20..+0x43
            if size != 4 or offset & 3 or not (offset < D["TZ_BUF_STATUS"] or D["TZ_BUF_TOKEN"] <= offset < D["TZ_BUF_BYTES"]):
                self.violations.append("SCM page write at +0x%x size %d" % (offset, size))
            self.scm_writes.append((offset, value, self.now_ms()))
            return
        if base <= address < base + self.mem_size:
            if base + self.file_size <= address < base + self.file_size + self.table_bytes:
                self.violations.append("write into the loader's token table at +0x%x" % (address - base))
            elif address >= base + self.file_size:
                self.own_writes += 1
                if base + self.state_top <= address < base + Machine.stack_top:   # above the state block: the stack
                    Machine.deepest_stack = max(Machine.deepest_stack, base + Machine.stack_top - address)
            else:
                self.violations.append("write into the blob's own image at +0x%x" % (address - base))
            return
        if self.device_write(address, size, value):
            return
        if self.ring is not None and self.ring <= address < self.ring + 0x4000:
            offset = address - self.ring
            data = D["RING_HDR"] <= offset < D["RING_HDR"] + self.ring_size0 and size == 1
            if not (data or (offset == D["RING_OFF_IDX"] and size == 4)):
                self.violations.append("ring write at +0x%x size %d" % (offset, size))
            self.channel_writes += 1
            return
        for first, last, name in self.allow:
            if first <= address and address + size - 1 <= last:
                self.channel_writes += 1
                if name == "word page" and address == first + 4 * D["W_MS"]:
                    self.clock.append((value, self.now_ms()))
                if name == "word page" and self.stop_on_beats and address == first + 4 * D["AUX_BEATS"] and value >= self.stop_on_beats:
                    self.stopped = "beats"
                    uc.emu_stop()
                if name == "word page" and self.stop_on_stage is not None and \
                        address == first + 4 * D["W_LAST"] and value == (D["PAYLOAD_CODE"] | self.stop_on_stage):
                    self.stopped = "stage"
                    uc.emu_stop()
                return
        self.violations.append("write to 0x%08x size %d (not allowed in this test)" % (address, size))

    def device_write(self, address, size, value):
        """A write to a device page: modelled and checked here (True), or not one (False)."""
        if not KPSS <= address < KPSS + 0x1000:
            return False
        offset = address - KPSS
        self.wdt_writes.append((offset, value, self.now_ms()))
        if size != 4:
            self.violations.append("KPSS write of size %d" % size)
        if offset == D["KPSS_WDT_RST"] and value == 1:
            self.last_pet, self.barked = self.t, False
            self.pets.append(self.now_ms())
        elif offset == D["KPSS_WDT_EN"] and value in (0, 1):
            self.wdt_on = bool(value)
            self.last_pet = self.t
        elif offset == D["KPSS_WDT_BARK"]:
            self.bark = value
        elif offset == D["KPSS_WDT_BITE"]:
            self.bite = value
        elif offset == D["KPSS_UNK00"] and value == 0x10:
            pass
        else:
            self.violations.append("KPSS write +0x%x <- 0x%x" % (offset, value))
        return True

    def on_unmapped(self, uc, access, address, size, value, user):
        self.violations.append("unmapped access at 0x%08x (pc 0x%08x)" % (address, uc.reg_read(UC_ARM_REG_PC)))
        return False

    def on_spin(self, uc, address, size, user):
        if self.r32(address) == 0x1AFFFFFE and uc.reg_read(UC_ARM_REG_CPSR) & 0x40000000:
            return                      # `bne .` with Z set: not taken
        self.spin = address - self.base
        self.stopped = "spin"
        uc.emu_stop()

    def on_entry(self, uc, address, size, user):
        self.jump = dict(pc=address, r=[uc.reg_read(UC_ARM_REG_R0 + i) for i in range(4)],
                         lr=uc.reg_read(UC_ARM_REG_LR), cpsr=uc.reg_read(UC_ARM_REG_CPSR),
                         sctlr=self.cp(1, 0, 0, 0), ms=self.now_ms())
        self.stopped = "jump"
        uc.emu_stop()

    def watch_entry(self, address):
        self.uc.hook_add(UC_HOOK_CODE, self.on_entry, begin=address, end=address)

    def run(self, pc=None, seconds=300):
        self.stopped = None
        try:
            self.uc.emu_start(self.base if pc is None else pc, 0xFFFFFFF0, timeout=seconds * 1000000)
        except UcError as error:
            self.error = str(error)
        if self.stopped is None and self.error is None:
            self.error = "host timeout after %d s" % seconds
        return self

    # ---- reading the results
    def word(self, index, page=None):
        return self.r32((self.words_at if page is None else page) + 4 * index)

    def aux(self, name):
        return self.word(D[name])

    def records(self):
        count = self.word(D["W_NREC"])
        out = []
        for i in range(min(count, D["NREC"])):
            code, seq, ms, value = struct.unpack("<IIII", self.uc.mem_read(self.words_at + 4 * (D["REC_BASE"] + 4 * i), 16))
            out.append((STAGE.get(code & 0xFF, hex(code)) if code >> 8 == D["PAYLOAD_CODE"] >> 8 else hex(code), seq, ms, value))
        return sorted(out, key=lambda record: record[1])

    def log(self, address=None, length=None):
        address, length = (self.log_at[0] if address is None else address), (self.log_at[1] if length is None else length)
        data = bytes(self.uc.mem_read(address, length))
        return data[:data.index(b"\0")].decode("ascii", "replace") if b"\0" in data else data.decode("ascii", "replace")

    def lines(self, text=None):
        """[(stage name, n, ms, value)] of every well-formed line; None for a malformed one."""
        out = []
        for line in (self.log() if text is None else text).split("\n"):
            if not line or line.startswith("B2DH id="):
                continue
            match = LINE.match(line)
            out.append((STAGE.get(int(match.group(1), 16), match.group(1)), int(match.group(2), 16),
                        int(match.group(3), 16), int(match.group(4), 16)) if match else None)
        return out

    def stages(self):
        return [line[0] if line else "?" for line in self.lines()]

    def traps_intact(self):
        return all(bytes(self.uc.mem_read(address, len(before))) == before for address, before in self.snap.values())

    def ring_appended(self):
        """(text appended, header and all other bytes unchanged?)"""
        after = bytes(self.uc.mem_read(self.ring, 0x4000))
        size = self.ring_size0
        idx0, idx1 = struct.unpack_from("<I", self.ring_before, 8)[0], struct.unpack_from("<I", after, 8)[0]
        length = (idx1 - idx0) % size if size else 0
        positions = [(idx0 + i) % size for i in range(length)] if size else []
        text = bytes(after[0x20 + p] for p in positions).decode("ascii", "replace")
        touched = set(0x20 + p for p in positions) | {8, 9, 10, 11}
        same = all(after[i] == self.ring_before[i] for i in range(0x4000) if i not in touched)
        return text, same, idx1


def stock_buffer(pa, token):
    """The 0x44 bytes the stock trustzone-msm8x60 manager has in its buffer when it executes smc
    for a pet. +0x18 and +0x1c are not its to write: zero here, ignored."""
    return struct.pack("<8I", D["TZ_SCM_LEN"], D["TZ_SCM_BUF_OFF"], D["TZ_SCM_RESP_OFF"], D["TZ_SCM_ID"], pa + D["TZ_BUF_STATUS"],
                       D["TZ_SCM_ARG_LEN"], 0, 0) + token + struct.pack("<I", D["TZ_TOKEN_BYTES"])


def clean(machine, text, traps=True):
    ok = check(not machine.violations, "%s: no write outside the allowed places, no unexpected register access %s"
               % (text, machine.violations[:3]))
    ok &= check(machine.error is None, "%s: emulator ran without error (%s)" % (text, machine.error))
    if traps:
        ok &= check(machine.traps_intact(), "%s: IMEM, ramdump descriptor, reset_info/TOC, Linux breadcrumb and ram_console pages unchanged" % text)
    if machine.table_bytes:
        ok &= check(bytes(machine.uc.mem_read(machine.base + machine.file_size, machine.table_bytes)) == machine.table_before,
                    "%s: the loader's token table unchanged" % text)
    return ok


def near(value, target, tolerance):
    return abs(value - target) <= tolerance


def pets_ok(m, period, extra):
    """Every gap between two pets is the period plus at most `extra` ms (the reads between two waits:
    the model charges one step for every timer read, the device a few microseconds)."""
    return all(period - 0.5 <= b - a <= period + extra for a, b in zip(m.pets, m.pets[1:]))


def clock_ok(m, text, slack):
    worst = max((abs(model - m.t0 - ms) for ms, model in m.clock if model >= m.t0), default=1e9)
    check(worst <= slack, "%s: the payload's millisecond count follows model time (worst difference %.1f ms over %d traces)"
          % (text, worst, len(m.clock)))


# ------------------------------------------------------------------ tests

def test_hold(template):
    """Preset hold, default policy: three beats with pets, then the stock watchdog."""
    for label, base, with_ring in (("hold@0x%08x+ring" % BASE_A, BASE_A, True), ("hold@0x%08x" % BASE_B, BASE_B, False)):
        cfg = config("hold", ring_pa=RING if with_ring else 0, ring_len=0x4000 if with_ring else 0)
        blob = make(template, cfg)
        size, idx0 = 0x3FE0, 0x3FE0 - 100               # 100 bytes before the end: the lines must wrap
        m = Machine(blob, base, ring=(RING, 0xBEEFEEEE, size, idx0) if with_ring else None).run()
        clean(m, label)
        check(m.stopped == "bite", "%s: ends with the watchdog bite (%s)" % (label, m.stopped))
        stages = m.stages()
        head = ["ENTER", "PET0", "VECTORS", "HOLD", "BEAT", "BEAT", "BEAT", "HOLD_END", "FINAL"]
        ticks = stages[len(head):]
        check(stages[:len(head)] == head and ticks and set(ticks) == {"TICK"},
              "%s: stage order ENTER PET0 VECTORS HOLD BEATx3 HOLD_END FINAL TICK... (%s)" % (label, stages[:12]))
        lines = m.lines()
        check(None not in lines and [line[1] for line in lines] == list(range(1, len(lines) + 1)),
              "%s: %d text-log lines, well formed, sequence 1..n without a gap" % (label, len(lines)))
        check(all(lines[i][2] <= lines[i + 1][2] for i in range(len(lines) - 1)), "%s: time stamps never go back" % label)
        check(m.log().startswith("B2DH id=%08x\n" % RUN_ID), "%s: text log starts with the run id" % label)
        check(len(m.pets) == 4 and m.pets[0] < 1 and pets_ok(m, 1000, 12),
              "%s: 4 pets, the first at entry, then one per second of model time (%s)" % (label, ["%.1f" % p for p in m.pets]))
        clock_ok(m, label, 4)       # 1 ms of rounding + 0.003 % (6750 ticks/ms against 6749.799) of 58 s
        check([w[:2] for w in m.wdt_writes] == [(D["KPSS_WDT_RST"], 1)] * 4,
              "%s: the only register writes are 4 x RST<-1 (%s)" % (label, [(hex(o), v) for o, v, _ in m.wdt_writes]))
        events = dict(m.events)
        check(near(events.get("bark", 0) - m.pets[-1], 49990, 5) and near(events.get("bite", 0) - m.pets[-1], 54990, 5),
              "%s: stock bark %.2f s and bite %.2f s after the last pet" % (label, (events.get("bark", 0) - m.pets[-1]) / 1000,
                                                                              (events.get("bite", 0) - m.pets[-1]) / 1000))
        check(len(ticks) == 54 and m.word(D["W_LAST"]) == (D["PAYLOAD_CODE"] | D["ST_TICK"]) and m.word(D["W_VALUE"]) == 53 and
              m.aux("AUX_TICKS") == 54, "%s: 54 one-second ticks before the bite; the last trace names tick 53" % label)
        check(near(m.word(D["W_MS"]), m.now_ms(), 1010), "%s: last time stamp within one tick of the bite (%d ms vs %.0f)"
              % (label, m.word(D["W_MS"]), m.now_ms()))
        check(m.word(D["W_MAGIC"]) == D["PAYLOAD_WORDS_MAGIC"] and m.word(D["W_RUN_ID"]) == RUN_ID and
              m.word(D["W_SEQ"]) == len(lines), "%s: word page magic, run id, sequence = number of log lines" % label)
        check(all(m.word(D["ST_" + name]) == (D["PAYLOAD_CODE"] | D["ST_" + name]) for name in set(stages)) and
              m.word(D["ST_JUMP"]) == 0 and m.word(D["ST_NOBITE"]) == 0 and m.word(0x3FF) == 0 and
              all(m.word(i) == 0x33333333 for i in range(D["W_LOADER_FIRST"], D["W_LOADER_LAST"] + 1)) and
              m.word(D["W_LOADER_FIRST"] - 1) == 0 and m.word(D["W_LOADER_LAST"] + 1) == 0,
              "%s: one slot per reached stage; the rest of the page zeroed at entry, except the loader's words 0xC0..0xDF" % label)
        records = m.records()
        check([r[0] for r in records] == head and [r[3] for r in records[4:7]] == [0, 1, 2] and records[8][3] == D["FIN_NORMAL"],
              "%s: records ENTER..FINAL with beat indexes and FIN_NORMAL (%d records)" % (label, len(records)))
        check(m.aux("AUX_CPSR") == CPSR_DEVICE and m.aux("AUX_CPSR_NOW") & 0x1FF == 0x1D3 | (CPSR_DEVICE & 0x40) and
              m.aux("AUX_SCTLR") == m.cp(1, 0, 0, 0) | 0x2000 and m.aux("AUX_BASE") == base and
              m.aux("AUX_FLAGS") == cfg["flags"] and m.aux("AUX_MPIDR") == m.cp(0, 0, 0, 5),
              "%s: entry CPSR/SCTLR/MPIDR/base/flags recorded; now SVC with A and I set (0x%x)" % (label, m.aux("AUX_CPSR_NOW")))
        check(m.aux("AUX_WDT_BARK") == STOCK_BARK and m.aux("AUX_WDT_BITE") == STOCK_BITE and m.aux("AUX_WDT_EN") == 0 and
              m.aux("AUX_WDT_STS") == 0x12345 and m.aux("AUX_WDT_88") == 0x01000303 and m.aux("AUX_DGT_EN") == 3 and
              m.aux("AUX_DGT_MATCH") == STOCK_MATCH and m.aux("AUX_PERIOD") == STOCK_MATCH,
              "%s: watchdog and timer registers read back into the trace" % label)
        check(m.aux("AUX_PETS") == 4 and m.aux("AUX_BEATS") == 3 and 3000 <= m.aux("AUX_MS_FINAL") <= 3020 and
              m.aux("AUX_GLITCHES") == 0 and m.aux("AUX_CAPPED") == 0 and m.aux("AUX_TMR_STATE") == 0,
              "%s: pets 4, beats 3, pets stopped at %d ms, no timer glitch, no forced millisecond" % (label, m.aux("AUX_MS_FINAL")))
        check([m.aux("AUX_RT_WORDS") if i == 0 else m.word(D["AUX_RT_WORDS"] + i) for i in range(8)] ==
              [0x11111111, 0, 0, 0, 0, 0, 0, 0x77777777] and m.aux("AUX_RT_MAGIC") == D["PAYLOAD_RT_MAGIC"],
              "%s: the loader's 8 words copied to the trace" % label)
        vbar = m.cp(12, 0, 0, 0)
        check(vbar == lines[2][3] and vbar % 32 == 0 and base < vbar < base + m.file_size and not m.cp(1, 0, 0, 0) & 0x2000,
              "%s: VBAR 0x%08x inside the blob, SCTLR.V cleared" % (label, vbar))
        check(m.aux("AUX_LOG_STATE") == 1 and m.aux("AUX_LOG_AT") == len(m.log()) and
              m.aux("AUX_RING_STATE") == (1 if with_ring else 0), "%s: channel states" % label)
        memory = dict(enumerate(bytes(m.uc.mem_read(WORDS, 0x1000))))
        memory.update((0x2000 + i, byte) for i, byte in enumerate(bytes(m.uc.mem_read(LOG, 0x1000))))
        report = mk.decode_trace(memory)
        check("ok: the payload passed" in report and "traces 63, last stage TICK (0x8c) value 0x35" in report and
              "payload stages reached: ENTER PET0 VECTORS HOLD BEAT HOLD_END FINAL TICK" in report and
              "64 well-formed lines, 0 other (complete)" in report and "s after the pets stopped" in report,
              "%s: `make-payload.py decode` reads this run's word page and text log" % label)
        if os.environ.get("BB2DROID_PAYLOAD_SAVE") and with_ring:
            open(os.environ["BB2DROID_PAYLOAD_SAVE"], "w").write("# host, Unicorn model: `make-payload.py decode` of the hold run above\n" + report + "\n")
        if with_ring:
            text, same, idx1 = m.ring_appended()
            want = "\n" + "".join("B2DH s=%02x n=%04x t=%08x v=%08x\n" % (D["ST_" + s], n, t, v)
                                  for i, (s, n, t, v) in enumerate(lines) if s != "TICK" or v % 10 == 0)
            check(text == want, "%s: ring got the selected lines (%d bytes), every 10th tick" % (label, len(text)))
            check(same, "%s: ring magic, buf_size, header bytes 12..31 and all other data bytes unchanged" % label)
            check(idx1 == (idx0 + len(text)) % size and idx1 < idx0, "%s: buf_idx wrapped inside the buffer (0x%x -> 0x%x)" % (label, idx0, idx1))
            check("Shutdown[" not in text and max(len(l) for l in text.split("\n")) <= 200 and len(text) <= cfg["ring_budget"],
                  "%s: no 'Shutdown[', lines <= 200 characters, within the %d-byte budget" % (label, cfg["ring_budget"]))


def test_no_channels(template):
    """No trace channel at all: the payload writes its own memory and the watchdog pet, nothing else."""
    cfg = config("hold", words_pa=0, words_len=0, log_pa=0, log_len=0, pmem_base=0)
    m = Machine(make(template, cfg, runtime=False), BASE_A).run()
    clean(m, "no channels")
    check(m.stopped == "bite" and m.channel_writes == 0 and len(m.pets) == 4 and m.own_writes > 0,
          "no channels: 4 pets, bite, 0 writes outside the blob's own memory (%d own)" % m.own_writes)
    cfg = config("hold")
    cfg["flags"] &= ~D["F_WORDS_CLEAR"]
    m = Machine(make(template, cfg), BASE_A).run()
    check(m.stopped == "bite" and m.word(D["ST_JUMP"]) == 0x33333333 and m.word(0x3FF) == 0x33333333 and not m.violations,
          "no words-clear: without F_WORDS_CLEAR the payload writes only the words it uses")
    cfg = config("hold")
    cfg["flags"] &= ~D["F_VECTORS"]
    m = Machine(make(template, cfg), BASE_A).run()
    clean(m, "no vectors")
    check("VECTORS" not in m.stages() and m.cp(12, 0, 0, 0) == 0 and m.cp(1, 0, 0, 0) & 0x2000 and m.stopped == "bite",
          "no vectors: VBAR and SCTLR.V left alone when F_VECTORS is clear")
    m = Machine(make(template, config("hold")), BASE_A, sctlr=SCTLR_OFF | 4).run()
    check("E_STATE" in m.stages() and m.stopped == "bite", "SCTLR.C set at entry: recorded as E_STATE, run continues")


def test_quick_bite(template):
    sequence = [(D["KPSS_UNK00"], 0x10), (D["KPSS_WDT_EN"], 0), (D["KPSS_WDT_RST"], 1), (D["KPSS_WDT_BARK"], mk.BB_BARK),
                (D["KPSS_WDT_BITE"], mk.BB_BITE), (D["KPSS_WDT_EN"], 1)]
    m = Machine(make(template, config("hold-quick")), BASE_A, step_ms=0.25).run()
    clean(m, "hold-quick")
    stages = m.stages()
    check(stages[:10] == ["ENTER", "PET0", "VECTORS", "HOLD", "BEAT", "BEAT", "BEAT", "HOLD_END", "FINAL", "REPROG"],
          "hold-quick: REPROG follows FINAL (%s)" % stages[8:12])
    check([w[:2] for w in m.wdt_writes] == [(D["KPSS_WDT_RST"], 1)] * 4 + sequence,
          "hold-quick: 4 pets, then BlackBerry's order [+0]<-0x10, EN<-0, RST<-1, BARK, BITE, EN<-1")
    start = m.wdt_writes[-1][2]
    check(m.stopped == "bite" and near(m.now_ms() - start, 1000.0 * mk.BB_BITE / 32768, 2) and "bark" not in dict(m.events),
          "hold-quick: bite %.0f ms after the sequence, no bark first" % (m.now_ms() - start))
    # fallback: the stock watchdog never bites (model: off); NOBITE, then the sequence once
    m = Machine(make(template, config("hold", final_wait_ms=5000)), BASE_A, wdt_on=False).run()
    clean(m, "fallback")
    stages = m.stages()
    at = stages.index("NOBITE") if "NOBITE" in stages else -1
    check(at > 0 and stages[at + 1] == "FALLBACK" and stages[9:at] == ["TICK"] * 5 and stages.count("FALLBACK") == 1,
          "fallback: 5 ticks, NOBITE, FALLBACK once (%s)" % stages[9:at + 3])
    check([w[:2] for w in m.wdt_writes] == [(D["KPSS_WDT_RST"], 1)] * 4 + sequence and m.stopped == "bite" and
          near(m.now_ms() - m.wdt_writes[-1][2], 250, 3), "fallback: the sequence is written once and bites 250 ms later")
    check(5000 <= m.lines()[at][3] <= 5020, "fallback: NOBITE value = ms since FINAL (%d)" % m.lines()[at][3])
    # the preset default: NOBITE 90 s after the last pet
    m = Machine(make(template, config("hold")), BASE_A, wdt_on=False).run()
    stages = m.stages()
    check(stages.count("TICK") >= 90 and stages[9 + 90] == "NOBITE" and stages[9 + 91] == "FALLBACK" and m.stopped == "bite",
          "fallback (preset default): NOBITE after 90 ticks, then the quick bite")
    # without the fallback flag nothing but pets is ever written
    cfg = config("hold", final_wait_ms=5000)
    cfg["flags"] &= ~D["F_WDT_FALLBACK"]
    m = Machine(make(template, cfg), BASE_A, wdt_on=False)
    m.stop_on_stage = None
    m.uc.hook_add(UC_HOOK_MEM_READ, lambda uc, access, address, size, value, user: uc.emu_stop() if m.now_ms() > 30000 else None,
                  begin=KPSS, end=KPSS + 0xFFF)
    m.stopped = "limit"
    try:
        m.uc.emu_start(BASE_A, 0xFFFFFFF0, timeout=120 * 1000000)
    except UcError as error:
        m.error = str(error)
    clean(m, "no fallback")
    stages = m.stages()
    check(stages.count("NOBITE") == 1 and "FALLBACK" not in stages and len(m.wdt_writes) == 4 and stages.count("TICK") >= 25,
          "no fallback: NOBITE once, no reprogramming, ticks go on (%d in 30 s)" % stages.count("TICK"))


def spin_only(m, text, where=None):
    check(m.stopped == "spin" and (where is None or m.spin == where), "%s: ends in a silent spin (%s, +0x%x)"
          % (text, m.stopped, m.spin or 0))
    check(m.channel_writes == 0 and not m.wdt_writes and m.kpss_reads == 0 and not m.violations and m.error is None,
          "%s: no trace, no register read or write, nothing outside the blob (%s %s)" % (text, m.violations[:2], m.error))
    check(m.traps_intact(), "%s: forbidden pages unchanged" % text)


def test_refuse_to_start(template):
    good = make(template, config("hold"))
    hdr = D["PAYLOAD_HDR_SIZE"]
    cases = [
        ("checksum word wrong", edit(good, {"H_CHECKSUM": mk.get(good, D["H_CHECKSUM"]) ^ 1}, fix=False)),
        ("flags changed, checksum stale", edit(good, {"H_FLAGS": 0x21}, fix=False)),
        ("word page address changed, checksum stale", edit(good, {"H_WORDS_PA": 0x2A03F000}, fix=False)),
        ("deny table changed, checksum stale", edit(good, raw={D["H_DENY"] + 4: 0}, fix=False)),
        ("one code bit flipped", edit(good, raw={hdr + 0x100: mk.get(good, hdr + 0x100) ^ 0x100}, fix=False)),
        ("last code word changed", edit(good, raw={len(good) - 4: mk.get(good, len(good) - 4) ^ 1}, fix=False)),
        ("magic 0 wrong", edit(good, {"H_MAGIC0": 0})),
        ("magic 1 wrong", edit(good, {"H_MAGIC1": 0x12345678})),
        ("version 2", edit(good, {"H_VERSION": 2})),
        ("header size wrong", edit(good, {"H_HDR_SIZE": 0x100})),
        ("mem size differs from the build", edit(good, {"H_MEM_SIZE": mk.get(good, D["H_MEM_SIZE"]) + 0x1000})),
        ("unknown flag bit", edit(good, {"H_FLAGS": 0x80000021})),
        ("nine segments", edit(good, {"H_NSEG": 9})),
        ("nine deny ranges", edit(good, {"H_NDENY": 9})),
        ("table offset wrong", edit(good, {"H_DENY_OFF": 0x148})),
        ("another register block (TLMM)", edit(good, {"H_KPSS_BASE": 0x00800000})),
        ("another register block (IMEM)", edit(good, {"H_KPSS_BASE": 0x2A03F000})),
        ("another register block (KPSS + 0x1000)", edit(good, {"H_KPSS_BASE": 0x0208B000})),
        ("RAM window above the blob", edit(good, {"H_RAM_LO": 0xA0000000})),
        ("template without make-payload.py", template),
    ]
    for text, blob in cases:
        m = Machine(blob, BASE_A, allow=[]).run(seconds=30)
        spin_only(m, "refuse: " + text)
    for text, base in (("blob placed in a deny range (QNX image)", 0x80400000), ("blob placed over the ramdump descriptor", 0xBFFFE000),
                       ("blob placed below RAM", 0x40000000), ("blob at an address that is not page aligned", BASE_A + 0x100)):
        m = Machine(good, base, allow=[])
        m.map(base, m.mem_size + 0x1000, fill=0xA5)
        m.uc.mem_write(base, good)
        m.snap = {name: (address, bytes(m.uc.mem_read(address, len(before)))) for name, (address, before) in m.snap.items()
                  if not (base <= address < base + m.mem_size or address <= base < address + len(before))}
        m.run(seconds=30)
        spin_only(m, "refuse: " + text)
    # MMU on at entry: not the contract. Nothing at all is written, not even the payload's own memory.
    table = 0x90100000
    m = Machine(good, BASE_A, allow=[], sctlr=0x10C5787D & ~1)
    m.map(table, 0x4000)
    m.uc.mem_write(table, b"".join(struct.pack("<I", (i << 20) | 0xC02) for i in range(4096)))
    m.uc.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 2, 0, 0, 0, table))
    m.uc.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 2, 0, 0, 2, 0))
    m.uc.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 3, 0, 0, 0, 0xFFFFFFFF))
    m.uc.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 0, 0x10C5787D))
    m.run(seconds=30)
    spin_only(m, "refuse: MMU on at entry")
    check(m.own_writes == 0 and m.spin == hdr + 0x10 and m.cp(1, 0, 0, 0) == 0x10C5787D,
          "refuse: MMU on at entry: 0 writes even to its own memory, spin at +0x%x, SCTLR untouched" % (m.spin or 0))


def test_ring(template):
    cfg = config("hold", ring_pa=RING, ring_len=0x4000)
    for text, ring, why in (("inactive magic 0xDEADBEEF", (RING, 0xDEADBEEF, 0x3FE0, 16), "RING_E_MAGIC"),
                            ("buf_size 0", (RING, 0xBEEFEEEE, 0, 0), "RING_E_SIZE"),
                            ("buf_size larger than the half", (RING, 0xBEEFEEEE, 0x3FE4, 16), "RING_E_SIZE"),
                            ("buf_idx = buf_size", (RING, 0xBEEFEEEE, 0x3FE0, 0x3FE0), "RING_E_INDEX"),
                            ("buf_idx huge", (RING, 0xBEEFEEEE, 0x3FE0, 0xFFFFFFF0), "RING_E_INDEX")):
        m = Machine(make(template, cfg), BASE_A, ring=ring).run()
        clean(m, "ring " + text)
        after = bytes(m.uc.mem_read(RING, 0x4000))
        stages = m.stages()
        check(after == m.ring_before, "ring %s: not one byte of the ring changed" % text)
        check(m.aux("AUX_RING_STATE") == (0x100 | D[why]) and stages[1] == "E_RING" and m.lines()[1][3] == D[why] and
              m.stopped == "bite" and stages.count("BEAT") == 3, "ring %s: refused as %s, the run goes on" % (text, why))
    # budget: 100 bytes hold "\n" + 2 lines (79 bytes); the third line does not fit
    m = Machine(make(template, config("hold", ring_pa=RING, ring_len=0x4000, ring_budget=100)), BASE_A,
                ring=(RING, 0xBEEFEEEE, 0x3FE0, 5)).run()
    clean(m, "ring budget")
    text, same, idx1 = m.ring_appended()
    check(len(text) == 79 and text.count("\n") == 3 and same and idx1 == 5 + 79 and
          m.aux("AUX_RING_STATE") == (0x100 | D["RING_E_BUDGET"]), "ring budget 100: exactly 2 whole lines (79 bytes), then off")
    # the kernel's header changes under the payload (magic flips after the 3rd ring line): no more writes
    m = Machine(make(template, cfg), BASE_A, ring=(RING, 0xBEEFEEEE, 0x3FE0, 5))
    state = {"idx_writes": 0}

    def flip(uc, access, address, size, value, user):
        state["idx_writes"] += 1
        if state["idx_writes"] == 3:
            state["flip"] = True

    def apply(uc, address, size, user):
        pass
    m.uc.hook_add(UC_HOOK_MEM_WRITE, flip, begin=RING + 8, end=RING + 11)
    # apply the flip from the timer hook (a hook may not write the word being written)
    m.uc.hook_add(UC_HOOK_MEM_READ, lambda uc, access, address, size, value, user:
                  uc.mem_write(RING, struct.pack("<I", 0xDEADBEEF)) if state.get("flip") else None, begin=KPSS, end=KPSS + 0xFFF)
    m.run()
    after = bytes(m.uc.mem_read(RING, 0x4000))
    check(not m.violations and struct.unpack_from("<I", after, 8)[0] == 5 + 1 + 3 * 39 and
          m.aux("AUX_RING_STATE") == (0x100 | D["RING_E_CHANGED"]) and m.stopped == "bite",
          "ring header changed mid-run: 3 lines were in, nothing more is written (state 0x%x)" % m.aux("AUX_RING_STATE"))
    # a small ring (buf_size 0x100): lines wrap several times, never outside the data area
    m = Machine(make(template, cfg), BASE_A, ring=(RING, 0xBEEFEEEE, 0x100, 0xFF)).run()
    clean(m, "ring small")
    after = bytes(m.uc.mem_read(RING, 0x4000))
    check(after[:8] == m.ring_before[:8] and after[12:32] == m.ring_before[12:32] and after[0x120:] == m.ring_before[0x120:] and
          struct.unpack_from("<I", after, 8)[0] < 0x100, "ring with buf_size 0x100: writes stay in [0x20, 0x120), buf_idx < buf_size")


def test_runtime_refusals(template):
    """Blobs edited by hand with a valid checksum: the payload's own range checks."""
    good = make(template, config("hold"))
    log_allow = [(LOG, LOG_LEN, "text log")]
    for text, address in (("IMEM page", 0x2A03F000), ("ramdump descriptor page", 0xBFFFF000), ("reset_info page", 0xBF1F6000),
                          ("preservedmem TOC", 0xBF1F7000), ("Linux breadcrumb page", CRUMB), ("Linux ram_console", RAMCON),
                          ("the blob itself", BASE_A), ("the page before the ramdump descriptor, unaligned", 0xBFFFE002),
                          ("SMEM", 0x80000000), ("the KPSS block", KPSS)):
        m = Machine(edit(good, {"H_WORDS_PA": address}), BASE_A, allow=log_allow)
        if address == 0x80000000:
            m.map(address, 0x1000, fill=0x5A)
        m.run()
        clean(m, "word page on " + text)
        check(m.stopped == "bite" and m.stages()[:4] == ["ENTER", "PET0", "VECTORS", "HOLD"] and len(m.pets) == 4,
              "word page on %s: not written, the run goes on with the text log only" % text)
    words_allow = [(WORDS, 0x1000, "word page")]
    for text, address, length in (("IMEM page", 0x2A03F000, 0x1000), ("running into the ramdump descriptor", 0xBFFFE000, 0x2000),
                                  ("running into the ram_console", PMEM + 0x3F000, 0x2000), ("the word page", WORDS + 0x800, 0x1000),
                                  ("the blob", BASE_A + 0x2000, 0x2000), ("wrapping past 4 GiB", 0xFFFFF000, 0x2000),
                                  ("shorter than 256 bytes", LOG, 0x80)):
        m = Machine(edit(good, {"H_LOG_PA": address, "H_LOG_LEN": length}), BASE_A, allow=words_allow)
        m.run()
        clean(m, "text log on " + text)
        check(m.stopped == "bite" and m.aux("AUX_LOG_STATE") == 3 and len(m.pets) == 4 and m.word(D["W_SEQ"]) > 60,
              "text log %s: refused (state 3), not written, word page still works" % text)
    for text, address, length in (("overlapping the ramdump descriptor", 0xBFFFC000, 0x4000), ("the IMEM page", 0x2A03F000, 0x4000),
                                  ("the word page", WORDS, 0x4000), ("too short", RING, 0x40)):
        blob = edit(good, {"H_RING_PA": address, "H_RING_LEN": length})
        m = Machine(blob, BASE_A, ring=(0xBFFFB000, 0xBEEFEEEE, 0x3FE0, 0) if address >= 0xBFFFB000 else None)
        m.run()
        clean(m, "ring on " + text)
        check(m.stopped == "bite" and m.aux("AUX_RING_STATE") == (0x100 | D["RING_E_RANGE"]) and
              (m.ring is None or bytes(m.uc.mem_read(m.ring, 0x4000)) == m.ring_before),
              "ring %s: refused as RING_E_RANGE, not written" % text)
    # The limit of the payload's own checks: its deny table is header data. A blob whose table was emptied by
    # hand (checksum recomputed) does write where its header says. This also shows that the write check of
    # this harness sees such a write. make-payload.py's policy check is what refuses that blob.
    bad = edit(good, {"H_WORDS_PA": 0x2A03F000, "H_NDENY": 0, "H_RAM_LO": 0})
    m = Machine(bad, BASE_A, allow=log_allow).run()
    check(any("0x2a03f" in v for v in m.violations) and not m.traps_intact(),
          "harness check: a blob with an emptied deny table writes the IMEM page in the model, and the harness reports it (%d reports)"
          % len(m.violations))
    try:
        mk.describe(bad)
        check(False, "make-payload.py refuses the blob with the emptied deny table")
    except mk.Refused as error:
        check("policy" in str(error), "make-payload.py refuses the blob with the emptied deny table (%s)" % error)
    # a full text log stops, it does not wrap and does not run over its end
    m = Machine(edit(good, {"H_LOG_LEN": 0x200}), BASE_A, allow=words_allow + [(LOG, 0x200, "text log")]).run()
    clean(m, "text log full")
    text = m.log(LOG, 0x200)
    check(m.aux("AUX_LOG_STATE") == 2 and len(text) == 17 + 12 * 39 and text.endswith("\n") and None not in m.lines(text) and
          m.stopped == "bite", "text log of 0x200 bytes: 12 whole lines, then state 2 (full); no partial line")


def reloc_blob(template, segs, sources, entry, **changes):
    cfg = config("kernel", segs=[(dst, data) for dst, data in segs], entry_pa=entry, **changes)
    return make(template, cfg, seg_src=[address for address, _ in sources])


def test_relocation(template):
    rng = random.Random(8)
    zimage = bytes(rng.getrandbits(8) for _ in range(70003))        # a length that is not a multiple of 4
    atags = bytes(rng.getrandbits(8) for _ in range(148))
    for base in (BASE_A, BASE_B):
        label = "kernel@0x%08x" % base
        sources = [(0xA0000000, zimage), (0xA0100000, atags)]
        blob = reloc_blob(template, [(0x92000000, zimage), (0x90000100, atags)], sources, 0x92000000)
        m = Machine(blob, base, sources=sources)
        m.watch_entry(0x92000000)
        m.run()
        clean(m, label)
        stages = m.stages()
        check(stages == ["ENTER", "PET0", "VECTORS", "HOLD", "HOLD_END", "RELOC_CHECK", "RELOC_COPY", "RELOC_OK", "JUMP"],
              "%s: stage order ... RELOC_CHECK RELOC_COPY RELOC_OK JUMP (%s)" % (label, stages[4:]))
        check(bytes(m.uc.mem_read(0x92000000, len(zimage))) == zimage and bytes(m.uc.mem_read(0x90000100, len(atags))) == atags and
              bytes(m.uc.mem_read(0x92000000 + len(zimage), 13)) == b"\x33" * 13 and bytes(m.uc.mem_read(0x90000000, 0x100)) == b"\x33" * 0x100,
              "%s: both segments copied exactly, no byte beyond either end" % label)
        jump = m.jump or {}
        check(m.stopped == "jump" and jump.get("pc") == 0x92000000 and jump.get("r") == [0, 4960, 0x90000100, 0] and jump.get("lr") == 0,
              "%s: jump to 0x92000000 with r0=0 r1=4960 r2=0x90000100 (r3=0, lr=0)" % label)
        check(jump.get("cpsr", 0) & 0x1BF == 0x193 and not jump.get("sctlr", 1) & 5,
              "%s: at the entry: SVC mode, ARM state, A and I masked, MMU and D-cache off (cpsr 0x%x)" % (label, jump.get("cpsr", 0)))
        check([w[:2] for w in m.wdt_writes] == [(D["KPSS_WDT_RST"], 1)] * 3,
              "%s: pets at entry, after the copy and right before the jump; no other register write" % label)
        check(m.aux("AUX_SEG_SUM") == mk.segment_sum(zimage) and m.word(D["AUX_SEG_SUM"] + 1) == mk.segment_sum(atags) and
              m.lines()[6][3] == len(zimage) + len(atags), "%s: checksums of the copies and the byte count are in the trace" % label)
    # overlapping moves, both directions, with a tail
    body = bytes(rng.getrandbits(8) for _ in range(0x3001))
    for text, src in (("source above the destination (forward)", 0x92001000), ("source below the destination (backward)", 0x91FFF000),
                      ("source = destination", 0x92000000)):
        sources = [(src, body)]
        blob = reloc_blob(template, [(0x92000000, body)], sources, 0x92000000)
        m = Machine(blob, BASE_A, sources=sources)
        m.allow.append((src, src + len(body) - 1, "the overlapping source"))
        m.watch_entry(0x92000000)
        m.run()
        check(m.stopped == "jump" and bytes(m.uc.mem_read(0x92000000, len(body))) == body and not m.violations,
              "overlapping copy, %s: destination equals the original source" % text)
    # jump watchdog reprogramming
    sources = [(0xA0000000, atags)]
    cfg = config("kernel", segs=[(0x92000000, atags)], entry_pa=0x92000000, jump_wdt_bite=20 * 32768, jump_wdt_bark=80 * 32768)
    cfg["flags"] = (cfg["flags"] | D["F_WDT_JUMP_REPROGRAM"]) & ~D["F_WDT_JUMP_PET"]
    m = Machine(make(template, cfg, seg_src=[0xA0000000]), BASE_A, sources=sources)
    m.watch_entry(0x92000000)
    m.run()
    check(m.stopped == "jump" and [w[:2] for w in m.wdt_writes][2:] ==
          [(D["KPSS_UNK00"], 0x10), (D["KPSS_WDT_EN"], 0), (D["KPSS_WDT_RST"], 1), (D["KPSS_WDT_BARK"], 80 * 32768),
           (D["KPSS_WDT_BITE"], 20 * 32768), (D["KPSS_WDT_EN"], 1)] and not m.violations,
          "jump with F_WDT_JUMP_REPROGRAM: the bite-first sequence (20 s) is written before the jump")
    # refusals: nothing is copied, no jump, the watchdog ends it
    good_sources = [(0xA0000000, zimage)]

    def refused(text, blob, code, sources=good_sources, extra=()):
        m = Machine(blob, BASE_A, sources=sources, allow=[(WORDS, 0x1000, "word page"), (LOG, LOG_LEN, "text log")])
        for address, size in ((0x92000000, len(zimage)),) + tuple(extra):
            m.map(address, size, fill=0x33)
        m.watch_entry(0x92000000)
        m.run()
        stages = m.stages()
        clean(m, "relocation refused: " + text)
        check(m.stopped == "bite" and "E_RELOC" in stages and "JUMP" not in stages and "RELOC_COPY" not in stages and
              m.aux("AUX_ERR") >> 8 == D[code] and stages[stages.index("E_RELOC") + 1] == "FINAL" and
              m.lines()[stages.index("E_RELOC") + 1][3] == D["FIN_RELOC"] and
              bytes(m.uc.mem_read(0x92000000, 64)) == b"\x33" * 64,
              "relocation refused: %s -> %s, nothing copied, no jump, bite (%s)" % (text, code, stages[4:8]))

    ok = reloc_blob(template, [(0x92000000, zimage)], good_sources, 0x92000000)
    seg0 = D["H_SEG"]
    refused("runtime area not filled by the loader", edit(ok, {"H_RT_MAGIC": 0}, fix=False), "REL_E_RT")
    refused("source address not word aligned", edit(ok, raw={D["H_RT_SEG_SRC"]: 0xA0000002}, fix=False), "REL_E_ALIGN")
    refused("source below RAM", edit(ok, raw={D["H_RT_SEG_SRC"]: 0x2A03F000}, fix=False), "REL_E_SRC")
    refused("source over the blob", edit(ok, raw={D["H_RT_SEG_SRC"]: BASE_A - 0x1000}, fix=False), "REL_E_SRC")
    refused("destination on the IMEM page", edit(ok, raw={seg0: 0x2A03F000}), "REL_E_DST")
    refused("destination on the ramdump descriptor", edit(ok, raw={seg0: 0xBFFFF000}), "REL_E_DST")
    refused("destination ending in the ramdump descriptor", edit(ok, raw={seg0: 0xBFFFF000 - 0x10000}), "REL_E_DST")
    refused("destination in the QNX image", edit(ok, raw={seg0: 0x80400000}), "REL_E_DST")
    refused("destination over the blob", edit(ok, raw={seg0: BASE_A - 0x8000}), "REL_E_DST")
    refused("destination over the word page", edit(ok, raw={seg0: WORDS - 0x8000}), "REL_E_DST")
    refused("destination over the text log", edit(ok, raw={seg0: LOG + 0x1000}), "REL_E_DST")
    refused("destination wrapping past 4 GiB", edit(ok, raw={seg0: 0xFFFFF000}), "REL_E_DST")
    refused("length 0", edit(ok, raw={seg0 + 4: 0}), "REL_E_ALIGN")
    refused("entry outside every segment", edit(ok, {"H_ENTRY_PA": 0x93000000}), "REL_E_ENTRY")
    refused("entry not word aligned", edit(ok, {"H_ENTRY_PA": 0x92000002}), "REL_E_ENTRY")
    two = reloc_blob(template, [(0x92000000, zimage), (0x93000000, atags)], [(0xA0000000, zimage), (0xA0100000, atags)], 0x92000000)
    both = [(0xA0000000, zimage), (0xA0100000, atags)]
    refused("two destinations overlap", edit(two, raw={seg0 + 16: 0x92001000}), "REL_E_DSTDST", sources=both)
    refused("first copy would overwrite the second source", edit(two, raw={D["H_RT_SEG_SRC"] + 4: 0x92000100}, fix=False),
            "REL_E_ORDER", sources=both, extra=((0x93000000, 0x1000),))
    # a source that changed after make-payload.py computed the checksum: copied, detected, no jump
    damaged = bytearray(zimage)
    damaged[40000] ^= 0x04
    m = Machine(ok, BASE_A, sources=[(0xA0000000, bytes(damaged))])
    m.watch_entry(0x92000000)
    m.run()
    stages = m.stages()
    check(m.stopped == "bite" and not m.violations and stages[5:9] == ["RELOC_CHECK", "RELOC_COPY", "E_VERIFY", "FINAL"] and
          "JUMP" not in stages and m.lines()[8][3] == D["FIN_VERIFY"] and m.aux("AUX_SEG_SUM") != mk.segment_sum(zimage),
          "damaged source: copy, checksum mismatch (E_VERIFY), no jump, bite (%s)" % stages[5:9])
    # entry without segments (the loader placed the image itself)
    cfg = config("kernel", entry_pa=0x92000000)
    m = Machine(make(template, cfg, runtime=False), BASE_A)
    m.map(0x92000000, 0x1000, fill=0)
    m.watch_entry(0x92000000)
    m.run()
    check(m.stopped == "jump" and not m.violations and m.jump["r"][:3] == [0, 4960, 0x90000100] and
          m.stages()[4:] == ["HOLD_END", "RELOC_CHECK", "RELOC_COPY", "RELOC_OK", "JUMP"], "entry without segments: jump with the header's registers")


def test_hold_long(template):
    """Preset hold-long: pet every 10 s for 30 min of model time, a record every minute, then the stock watchdog."""
    cfg = config("hold-long", ring_pa=RING, ring_len=0x4000)
    m = Machine(make(template, cfg), BASE_B, step_ms=7.0, ring=(RING, 0xBEEFEEEE, 0x3FE0, 0x1000)).run(seconds=900)
    clean(m, "hold-long")
    stages = m.stages()
    check(m.stopped == "bite" and stages.count("BEAT") == 180 and stages[:4] == ["ENTER", "PET0", "VECTORS", "HOLD"] and
          stages[184:186] == ["HOLD_END", "FINAL"] and set(stages[186:]) == {"TICK"}, "hold-long: 180 beats, HOLD_END, FINAL, ticks, bite")
    gaps = [m.pets[i + 1] - m.pets[i] for i in range(len(m.pets) - 1)]
    check(len(m.pets) == 181 and pets_ok(m, 10000, 80),
          "hold-long: 181 pets, every gap 10 s (min %.3f s, max %.3f s)" % (min(gaps) / 1000, max(gaps) / 1000))
    clock_ok(m, "hold-long", 80)              # 6750 ticks/ms against 6749.799: 0.003 %, 55 ms in 31 min
    check(1800000 <= m.pets[-1] <= 1800000 + 180 * 80 and near(m.now_ms() - m.pets[-1], 54990, 10),
          "hold-long: last pet at %.1f s of model time, bite %.2f s later" % (m.pets[-1] / 1000, (m.now_ms() - m.pets[-1]) / 1000))
    check([w[:2] for w in m.wdt_writes] == [(D["KPSS_WDT_RST"], 1)] * 181, "hold-long: the only register writes are 181 x RST<-1")
    records = m.records()
    beats = [r for r in records if r[0] == "BEAT"]
    check([r[3] for r in beats] == list(range(0, 180, 6)) and all(10000 * r[3] <= r[2] <= 10000 * r[3] + 80 * (r[3] + 1) for r in beats) and
          len(records) == 4 + 30 + 2, "hold-long: a record every minute (30 beat records, beats 0, 6, ... 174)")
    text, same, _ = m.ring_appended()
    check(same and text.count("s=84") == 6 and len(text) <= cfg["ring_budget"] and "Shutdown[" not in text,
          "hold-long: ring got every 30th beat (6 lines) within the budget (%d bytes)" % len(text))
    check(m.aux("AUX_PETS") == 181 and m.aux("AUX_GLITCHES") == 0 and m.aux("AUX_CAPPED") == 0 and
          1800000 <= m.aux("AUX_MS_FINAL") <= 1800000 + 180 * 80 and m.word(D["W_SEQ"]) == len(stages),
          "hold-long: counters (pets 181, no glitch, no forced ms, %d traces)" % len(stages))


def test_timer(template):
    # timer switched off: one pet at entry, then no clock, no pets, no reprogramming
    m = Machine(make(template, config("hold")), BASE_A, dgt_en=0).run()
    stages = m.stages()
    clean(m, "DGT disabled")
    check(m.stopped == "spin" and stages == ["ENTER", "PET0", "VECTORS", "E_TIMER", "HOLD", "BEAT", "HOLD_END", "FINAL", "E_TIMER"] and
          m.lines()[3][3] == D["TMR_DISABLED"] and m.lines()[7][3] == D["FIN_TIMER"] and len(m.wdt_writes) == 1,
          "DGT disabled: E_TIMER, FINAL(FIN_TIMER), spin; one pet, no reprogramming even with the fallback flag (%s)" % stages)
    # the count freezes 1.5 s in
    m = Machine(make(template, config("hold", stuck_limit=64)), BASE_A, freeze_at_ms=1500).run()
    stages = m.stages()
    clean(m, "DGT frozen")
    check(m.stopped == "spin" and stages == ["ENTER", "PET0", "VECTORS", "HOLD", "BEAT", "BEAT", "HOLD_END", "FINAL", "E_TIMER"] and
          m.lines()[-1][3] == D["TMR_STUCK"] and len(m.pets) == 2 and len(m.wdt_writes) == 2 and m.aux("AUX_TMR_STATE") == D["TMR_STUCK"],
          "DGT frozen at 1.5 s: TMR_STUCK after 64 equal reads, pets stop (2 so far), spin (%s)" % stages[4:])
    # quick-bite policy with a dead clock still writes the sequence (it needs no clock)
    m = Machine(make(template, config("hold-quick", stuck_limit=64)), BASE_A, freeze_at_ms=1500, step_ms=0.25)
    m.run()
    check(m.stopped == "spin" and m.stages()[-2:] == ["E_TIMER", "REPROG"] and len(m.wdt_writes) == 2 + 6 and not m.violations,
          "DGT frozen, quick-bite policy: the sequence is still written once")
    # no register block at all
    cfg = config("hold", kpss_base=0)
    cfg["flags"] = D["F_VECTORS"]
    m = Machine(make(template, cfg), BASE_A).run()
    check(m.stopped == "spin" and m.kpss_reads == 0 and not m.wdt_writes and not m.violations and
          m.stages() == ["ENTER", "VECTORS", "E_TIMER", "HOLD", "BEAT", "HOLD_END", "FINAL", "E_TIMER"] and m.lines()[2][3] == D["TMR_NONE"],
          "no KPSS block in the header: not one register access, trace only, spin")
    # the CPU is taken away for 500 ms once (TrustZone). A clear-on-match counter with a 21.3 ms period
    # cannot show that: the time is lost, the wait gets longer, never shorter.
    m = Machine(make(template, config("hold")), BASE_A, stall=(300, 500)).run()
    clean(m, "500 ms stall")
    gaps = [b - a for a, b in zip(m.pets, m.pets[1:])]
    check(m.stopped == "bite" and len(m.pets) == 4 and 1000 + 500 - 22 <= gaps[0] <= 1000 + 500 + 12 and min(gaps) >= 999.5 and
          m.aux("AUX_GLITCHES") == 0, "500 ms stall in beat 0, 21.3 ms counter: that wait takes %.0f ms, none is shorter than 1 s" % gaps[0])
    # the same with a free-running counter: the 500 ms step is seen, counted as a glitch and not trusted
    m = Machine(make(template, config("hold")), BASE_A, stall=(300, 500), dgt_en=1).run()
    gaps = [b - a for a, b in zip(m.pets, m.pets[1:])]
    check(m.stopped == "bite" and not m.violations and m.aux("AUX_GLITCHES") == 1 and near(gaps[0], 1500, 12) and min(gaps) >= 999.5,
          "500 ms stall, free-running counter: 1 glitch counted, that wait takes %.0f ms" % gaps[0])
    # free-running counter (no clear on match) that passes 2^32
    m = Machine(make(template, config("hold")), BASE_A, dgt_en=1, dgt_start=0xFFFFFFFF - 5000000).run()
    clean(m, "free-running DGT")
    clock_ok(m, "free-running DGT across the 32-bit wrap", 4)
    check(m.stopped == "bite" and len(m.pets) == 4 and pets_ok(m, 1000, 12) and
          m.aux("AUX_PERIOD") == 0 and m.aux("AUX_GLITCHES") == 0, "free-running DGT across the 32-bit wrap: pets on time")
    # irregular polling (0.05..5 ms per read)
    m = Machine(make(template, config("hold")), BASE_A, jitter=random.Random(6)).run()
    clean(m, "irregular polling")
    clock_ok(m, "irregular polling", 4)
    check(m.stopped == "bite" and len(m.pets) == 4 and pets_ok(m, 1000, 45),
          "irregular polling (0.05..5 ms per read): pets at %s ms" % ["%.1f" % p for p in m.pets])
    # a counter that moves but never adds up: the iteration cap ends each wait
    m = Machine(make(template, config("hold", iter_cap_per_ms=16, hold_period_ms=20)), BASE_A, flutter=True, dgt_en=1).run()
    check(m.stopped == "bite" and len(m.pets) == 4 and m.aux("AUX_CAPPED") >= 55 and not m.violations,
          "counter that never adds up: waits end through the iteration cap (%d forced ms)" % m.aux("AUX_CAPPED"))


def test_exception(template):
    blob = make(template, config("hold"))
    m = Machine(blob, BASE_A)
    m.stop_on_stage = D["ST_BEAT"]
    m.run()
    vbar = m.cp(12, 0, 0, 0)
    check(m.stopped == "stage" and base_ok(vbar, m), "exception: stopped at the first beat with the vectors installed")
    pets_before = len(m.pets)
    m.stop_on_stage = D["ST_TICK"]      # stops when the first tick reaches the word page (its log line comes after)
    m.uc.reg_write(UC_ARM_REG_CPSR, 0x600001D7)                 # abort mode, as the CPU would enter it
    m.uc.reg_write(UC_ARM_REG_LR, 0x90C41238)
    m.uc.reg_write(UC_ARM_REG_SPSR, 0x600001D3)
    m.uc.reg_write(UC_ARM_REG_SP, 0x00000BAD)
    m.run(pc=vbar + 0x10)
    check(m.stopped == "stage" and m.stages()[-2:] == ["E_EXC", "FINAL"] and m.lines()[-2][3] == 0x10 and
          m.lines()[-1][3] == D["FIN_EXC"] and m.aux("AUX_EXC_VEC") == 0x10 and m.aux("AUX_EXC_LR") == 0x90C41238 and
          m.aux("AUX_EXC_SPSR") == 0x600001D3, "exception: data abort vector -> E_EXC with vector, lr and spsr, then FINAL(FIN_EXC)")
    # a second exception while waiting: no trace, spin
    lines_before = len(m.lines())
    m.stop_on_stage = None
    m.uc.reg_write(UC_ARM_REG_CPSR, 0x600001DB)                 # undefined mode
    m.uc.reg_write(UC_ARM_REG_LR, 0x90C41000)
    m.uc.reg_write(UC_ARM_REG_SPSR, 0x600001D3)
    m.run(pc=vbar + 0x04)
    check(m.stopped == "spin" and len(m.lines()) == lines_before and len(m.pets) == pets_before and not m.violations,
          "exception inside the exception path: silent spin, no pet, no trace")
    # every vector, from every mode the CPU would use; the run then ends with the bite
    for vector, mode in ((0x00, 0x13), (0x04, 0x1B), (0x08, 0x13), (0x0C, 0x17), (0x10, 0x17), (0x14, 0x13), (0x18, 0x12), (0x1C, 0x11)):
        m = Machine(blob, BASE_A)
        m.stop_on_stage = D["ST_BEAT"]
        m.run()
        m.stop_on_stage = None
        pets = len(m.pets)
        m.uc.reg_write(UC_ARM_REG_CPSR, 0x600001C0 | mode)
        m.uc.reg_write(UC_ARM_REG_LR, 0x12345678)
        if mode != 0x13:
            m.uc.reg_write(UC_ARM_REG_SPSR, 0x200001D3)
        m.run(pc=m.cp(12, 0, 0, 0) + vector)
        check(m.stopped == "bite" and not m.violations and "E_EXC" in m.stages() and m.aux("AUX_EXC_VEC") == vector and
              len(m.pets) == pets and near(m.now_ms() - m.pets[-1], 54990, 5),
              "exception vector 0x%02x: recorded, no further pet, bite 54.99 s after the last pet" % vector)


# ------------------------------------------------------------------ TrustZone pet (version 2 template)

def tz_tokens(count, first=TZ_COUNTER + 1, h=TZ_H):
    return [hashlib.sha256(struct.pack("<I", (first + i) & 0xFFFFFFFF) + h).digest() for i in range(count)]


def tz_table(count=8, pa=SCM_PA, first=TZ_COUNTER + 1, left_ms=450000, **changes):
    table = bytearray(mk.make_tz_table(pa, first, tz_tokens(count, first), left_ms, (0x0600, 0x1234)))
    for offset, value in changes.items():
        struct.pack_into("<I", table, int(offset[1:], 16), value)
    return bytes(table)


def tz_pre(m):
    """Word-page code that must be the last stage when the smc is executed."""
    return D["PAYLOAD_CODE"] | D["ST_TZ_PRE"]


def smc_ok(m, call, token, text):
    """One smc of the payload against what the stock manager's stub and buffer look like."""
    want = stock_buffer(SCM_PA, token)
    stack = m.base + m.file_size + m.table_bytes < call["r1"] <= m.base + m.mem_size
    check(call["r0"] == 1 and call["r2"] == SCM_PA and call["r1"] == call["sp"] and stack,
          "%s: r0 = 1, r2 = the buffer, r1 = sp inside the blob's stack (r1 0x%08x)" % (text, call["r1"]))
    check(call["buffer"][:0x18] == want[:0x18] and call["buffer"][0x20:] == want[0x20:],
          "%s: buffer +0x00..+0x17 and +0x20..+0x43 are the stock bytes (len 0x18, buf_offset 0x10, resp 0, id 0x3f840, "
          "arg1 = buffer + 0x18, arg2 = 0x2c, the token, length 0x20)" % text)
    check(call["buffer"][0x18:0x20] in (SCM_LEFTOVER[0x18:0x20], struct.pack("<II", 0, 0x81ED0114)),
          "%s: +0x18 and +0x1c left as found" % text)
    check(call["cpsr"] & 0x1DF == 0x1D3, "%s: SVC mode with A and I masked at the smc (cpsr 0x%x)" % (text, call["cpsr"]))
    check(call["last"] == tz_pre(m) and call["last_pet"] is not None and 0 <= call["ms"] - call["last_pet"] < 30,
          "%s: TZ_PRE is the last stage in the word page and the AP watchdog was petted %.0f ms before the smc"
          % (text, call["ms"] - call["last_pet"]))


def test_tz_single_pet(template):
    """Preset hold-tzpet: AP pets every 10 s, one TrustZone pet 60 s after entry with the first token of the table."""
    for label, mode, base in (("hold-tzpet accepted", "accept", BASE_A), ("hold-tzpet rejected", "reject", BASE_B)):
        cfg = config("hold-tzpet", ring_pa=RING, ring_len=0x4000)
        m = Machine(make(template, cfg), base, step_ms=7.0, ring=(RING, 0xBEEFEEEE, 0x3FE0, 0x1000),
                    table=tz_table(), scm=SCM_PA, tz=mode).run(seconds=900)
        clean(m, label)
        stages = m.stages()
        good = mode == "accept"
        check(stages[:5] == ["ENTER", "PET0", "VECTORS", "TZ_TABLE", "HOLD"] and m.lines()[3][3] == 8,
              "%s: TZ_TABLE (8 tokens) right after the vectors, before the hold" % label)
        at = stages.index("TZ_PRE")
        tail = ["TZ_PRE", "TZ_RET", "TZ_STATUS", "TZ_HDR"] + ([] if good else ["E_TZ"]) + ["BEAT"]
        check(stages[at - 1] == "BEAT" and m.lines()[at - 1][3] == 5 and stages[at:at + len(tail)] == tail and stages.count("TZ_PRE") == 1,
              "%s: one pet between beat 5 and beat 6: %s" % (label, " ".join(tail[:-1])))
        check(len(m.smc_calls) == 1 and 60000 <= m.smc_calls[0]["ms"] - m.t0 <= 60000 + 6 * 80,
              "%s: exactly one smc, %.1f s after entry" % (label, (m.smc_calls[0]["ms"] - m.t0) / 1000))
        smc_ok(m, m.smc_calls[0], tz_tokens(1)[0], label)
        check([w[0] for w in m.scm_writes] == [0x20 + 4 * i for i in range(8)] + [0x40, 0, 4, 8, 0xC, 0x10, 0x14],
              "%s: 15 word writes to the buffer in the manager's order (token, length, header, id, arguments), nothing else" % label)
        after = bytes(m.uc.mem_read(SCM_PA, 0x1000))
        check(after[0x44:] == m.scm_before[0x44:], "%s: the rest of the SCM page unchanged" % label)
        post = [m.word(D["AUX_TZ_POST"] + i) for i in range(8)]
        status = 0 if good else 0xFFFFFFF7
        check(post == [0xC, 0xC, 1, D["TZ_SCM_ID"], SCM_PA + 0x18, 0x2C, status, 0x81ED0114] and
              [m.word(D["AUX_TZ_PRE0"] + i) for i in range(8)] == list(struct.unpack("<8I", SCM_LEFTOVER[:32])),
              "%s: buffer words before the first write and after the smc are in the trace (status 0x%x)" % (label, status))
        lines = m.lines()
        check(lines[at][3] == 0 and lines[at + 1][3] == 0 and lines[at + 2][3] == status and lines[at + 3][3] == 0x010C0C and
              (good or lines[at + 4][3] == D["TZ_E_STATUS"]),
              "%s: values: pet index 0, r0 0, status 0x%x, header 0x010c0c%s" % (label, status, "" if good else ", E_TZ = TZ_E_STATUS"))
        check(m.aux("AUX_TZ_STATE") == 1 and m.aux("AUX_TZ_PA") == SCM_PA and m.aux("AUX_TZ_NTOK") == 8 and
              m.aux("AUX_TZ_COUNTER0") == TZ_COUNTER + 1 and m.aux("AUX_TZ_LEFT_MS") == 450000 and m.aux("AUX_TZ_SENT") == 1 and
              m.aux("AUX_TZ_OK") == (1 if good else 0) and m.aux("AUX_TZ_R0") == 0 and m.aux("AUX_TZ_TRIES") == 1 and
              m.aux("AUX_TZ_COUNTER") == TZ_COUNTER + 1 and 60000 <= m.aux("AUX_TZ_LAST_MS") <= 60500 and
              m.word(D["AUX_TZ_INFO"]) == 0x0600 and m.word(D["AUX_TZ_INFO"] + 1) == 0x1234,
              "%s: table fields, sent 1, accepted %d, r0, smc count 1, counter and time in the aux words" % (label, good))
        gaps = [b - a for a, b in zip(m.pets, m.pets[1:])]
        check(max(gaps) <= 10000 + 80 and sum(1 for gap in gaps if gap < 9000) == 2,
              "%s: AP pets every 10 s, plus one before and one after the smc (largest gap %.2f s)" % (label, max(gaps) / 1000))
        # the stand-in's deadline: only an accepted pet moves it
        end = (m.now_ms() - m.t0) / 1000
        want = (60 + TZ_DEADLINE_MS / 1000) if good else (TZ_DEADLINE_MS - TZ_SINCE_MS) / 1000
        check(m.stopped == "tz-reset" and abs(end - want) < 1.0 and abs(m.word(D["W_MS"]) / 1000 - want) <= 10.5,
              "%s: [stand-in] the run ends %.0f s after entry (%s); the last trace is at %d s"
              % (label, end, "pet at 60 s + deadline" if good else "deadline counted from the last stock pet", m.word(D["W_MS"]) // 1000))
        memory = dict(enumerate(bytes(m.uc.mem_read(WORDS, 0x1000))))
        memory.update((0x2000 + i, byte) for i, byte in enumerate(bytes(m.uc.mem_read(LOG, 0x2000))))
        report = mk.decode_trace(memory)
        check("trustzone pet: 1 reached the smc, %d answered r0=0 status=0" % good in report and
              ("every pet was answered as accepted" in report if good else "a pet FAILED (TZ_E_STATUS)" in report) and
              "w0=0xc w1=0xc w2=0x1 id=0x0003f840 status=0x%x value=0x81ed0114" % status in report,
              "%s: `make-payload.py decode` reports it" % label)
        if os.environ.get("BB2DROID_PAYLOAD_SAVE_TZ"):
            open(os.environ["BB2DROID_PAYLOAD_SAVE_TZ"] + ("-accepted.txt" if good else "-rejected.txt"), "w").write(
                "# host, Unicorn model with a TrustZone stand-in: `make-payload.py decode` of the %s run\n%s\n" % (label, report))
        text, same, _ = m.ring_appended()
        check(same and "s=97" in text and "s=98" in text and len(text) <= cfg["ring_budget"], "%s: TZ_PRE and TZ_RET are in the ring too" % label)


def test_tz_pet_series(template):
    """Preset hold-tzpet-long: a TrustZone pet every 240 s for 30 min, tokens in table order."""
    cfg = config("hold-tzpet-long")
    m = Machine(make(template, cfg), BASE_A, step_ms=7.0, table=tz_table(16), scm=SCM_PA).run(seconds=1500)
    clean(m, "hold-tzpet-long")
    stages = m.stages()
    tokens = tz_tokens(8)
    times = [(call["ms"] - m.t0) / 1000 for call in m.smc_calls]
    # the pet goes out at the end of the first 10 s wait that reaches its time; the model charges 7 ms per timer read
    check(len(m.smc_calls) == 8 and all(60 + 240 * i <= t <= 60 + 240 * i + 0.085 * (6 + 24 * i) + 0.2 for i, t in enumerate(times)),
          "hold-tzpet-long: 8 smc at 60 s + 240 s x i (%s)" % " ".join("%.1f" % t for t in times))
    for i, call in enumerate(m.smc_calls):
        if i in (0, 7):
            smc_ok(m, call, tokens[i], "hold-tzpet-long pet %d" % i)
    check([call["buffer"][0x20:0x40] for call in m.smc_calls] == tokens and [call["answer"] for call in m.smc_calls] == ["accepted"] * 8,
          "hold-tzpet-long: token i of the table goes out with pet i, each one the next counter; the stand-in accepts all 8")
    check(m.aux("AUX_TZ_SENT") == 8 and m.aux("AUX_TZ_OK") == 8 and m.aux("AUX_TZ_COUNTER") == TZ_COUNTER + 8 and
          stages.count("TZ_PRE") == 8 and stages.count("TZ_RET") == 8 and "E_TZ" not in stages and m.word(D["ST_E_TZ"]) == 0,
          "hold-tzpet-long: sent 8, accepted 8, last counter = first + 7, no E_TZ")
    records = m.records()
    check([r[3] for r in records if r[0] == "TZ_PRE"] == list(range(8)) and len([r for r in records if r[0] == "BEAT"]) == 30 and
          len(records) == 5 + 30 + 32 + 2, "hold-tzpet-long: records: 8 x (TZ_PRE, TZ_RET, TZ_STATUS, TZ_HDR) and a beat every minute (%d)" % len(records))
    check(m.stopped == "bite" and stages.count("BEAT") == 180 and 1800000 <= m.aux("AUX_MS_FINAL") <= 1800000 + 180 * 80 + 500 and
          near(m.now_ms() - m.pets[-1], 54990, 10),
          "hold-tzpet-long: [stand-in] kept alive past 30 min; the hold ends, the pets stop and the AP watchdog bites 54.99 s later")
    gaps = [b - a for a, b in zip(m.pets, m.pets[1:])]
    check(max(gaps) <= 10000 + 80 and len(m.pets) == 181 + 16, "hold-tzpet-long: 181 AP pets of the hold and two around each smc")
    # the same blob with tokens that start one counter late (bide petted once more after the export)
    m = Machine(make(template, cfg), BASE_B, step_ms=7.0, table=tz_table(16, first=TZ_COUNTER + 2), scm=SCM_PA).run(seconds=900)
    clean(m, "hold-tzpet-long one counter late")
    check([call["answer"] for call in m.smc_calls] == ["rejected"] * 3 and m.aux("AUX_TZ_SENT") == 3 and m.aux("AUX_TZ_OK") == 0 and
          m.stages().count("E_TZ") == 3 and m.stopped == "tz-reset" and
          [r[3] for r in m.records() if r[0] == "E_TZ"] == [D["TZ_E_STATUS"] | i << 8 for i in range(3)],
          "hold-tzpet-long with tokens one counter late: every pet is sent on schedule and recorded as refused (E_TZ = TZ_E_STATUS | index << 8); "
          "[stand-in] reset at the unmoved deadline after 3 pets")


def test_tz_answers(template):
    """What comes back from the smc, other than a plain answer."""
    cfg = config("hold-tzpet-long")
    blob = make(template, cfg)
    # interrupted three times, then done
    m = Machine(blob, BASE_A, step_ms=7.0, table=tz_table(), scm=SCM_PA, tz_interrupts=3)
    m.stop_on_beats = 8
    m.run()
    check(len(m.smc_calls) == 4 and [c["answer"] for c in m.smc_calls] == ["interrupted"] * 3 + ["accepted"] and
          len({(c["r1"], c["r2"], c["sp"]) for c in m.smc_calls}) == 1 and m.aux("AUX_TZ_TRIES") == 4 and m.aux("AUX_TZ_OK") == 1 and
          m.aux("AUX_TZ_R0") == 0 and len(m.scm_writes) == 15 and not m.violations,
          "r0 = 1 three times: smc again with the same r1, r2 and stack, 4 smc in all, then accepted")
    # interrupted for ever: the bound ends it, no further pets, the AP pets go on
    m = Machine(blob, BASE_A, step_ms=7.0, table=tz_table(), scm=SCM_PA, tz="interrupted").run(seconds=900)
    clean(m, "interrupted for ever")
    records = m.records()
    check(len(m.smc_calls) == 4096 and m.aux("AUX_TZ_TRIES") == 4096 and m.aux("AUX_TZ_R0") == 1 and m.aux("AUX_TZ_STATE") == 2 and
          m.aux("AUX_TZ_SENT") == 1 and m.aux("AUX_TZ_OK") == 0 and [r[3] for r in records if r[0] == "E_TZ"] == [D["TZ_E_TRIES"]] and
          m.stages().count("TZ_PRE") == 1 and m.stopped == "tz-reset" and max(b - a for a, b in zip(m.pets, m.pets[1:])) <= 10000 + 80,
          "r0 = 1 every time: 4096 smc, E_TZ = TZ_E_TRIES, no second pet, the AP pets go on until [stand-in] the deadline")
    # r0 is an error code
    m = Machine(blob, BASE_A, step_ms=7.0, table=tz_table(), scm=SCM_PA, tz="r0")
    m.stop_on_beats = 8
    m.run()
    check(m.aux("AUX_TZ_R0") == 0xFFFFFFFC and m.aux("AUX_TZ_OK") == 0 and m.aux("AUX_TZ_STATE") == 1 and
          [r[3] for r in m.records() if r[0] == "E_TZ"] == [D["TZ_E_R0"]] and [r[3] for r in m.records() if r[0] == "TZ_RET"] == [0xFFFFFFFC] and
          not m.violations, "r0 = 0xfffffffc: recorded as TZ_RET and E_TZ = TZ_E_R0; the schedule stays on (bide also keeps trying)")
    # the smc does not come back
    m = Machine(blob, BASE_A, step_ms=7.0, table=tz_table(), scm=SCM_PA, tz="hang").run()
    lines = m.lines()
    memory = dict(enumerate(bytes(m.uc.mem_read(WORDS, 0x1000))))
    check(m.stopped == "tz-hang" and m.word(D["W_LAST"]) == tz_pre(m) and m.word(D["W_VALUE"]) == 0 and lines[-1][0] == "TZ_PRE" and
          m.word(D["ST_TZ_RET"]) == 0 and m.aux("AUX_TZ_SENT") == 1 and 60000 <= m.word(D["W_MS"]) <= 60500 and
          "THE LAST STAGE IS TZ_PRE" in mk.decode_trace(memory) and not m.violations,
          "smc that never returns: TZ_PRE is the last stage in the word page and the last log line, no TZ_RET; decode says so")
    # a page that does not keep the writes: no smc
    m = Machine(blob, BASE_A, step_ms=7.0, table=tz_table(), scm=SCM_PA, scm_rom=True)
    m.stop_on_beats = 8
    m.run()
    check(not m.smc_calls and [r[3] for r in m.records() if r[0] == "E_TZ"] == [D["TZ_E_READBACK"]] and m.aux("AUX_TZ_STATE") == 2 and
          m.aux("AUX_TZ_SENT") == 0 and "TZ_PRE" not in m.stages(), "buffer that reads back differently: E_TZ = TZ_E_READBACK, no smc")


def test_tz_refusals(template):
    """Tables and addresses the payload must not use: no smc, not one write to the page, AP pets go on."""
    cfg = config("hold-tzpet")
    blob = make(template, cfg)
    flip = bytearray(tz_table())
    flip[0x47] ^= 0x04
    cases = [
        ("no table (the loader wrote nothing)", blob, None, SCM_PA, "TZ_E_MAGIC"),
        ("table with 0 tokens", blob, tz_table(o04=0), SCM_PA, "TZ_E_COUNT"),
        ("table with 25 tokens", blob, tz_table(o04=25), SCM_PA, "TZ_E_COUNT"),
        ("table with one token bit flipped", blob, bytes(flip), SCM_PA, "TZ_E_SUM"),
        ("table with the buffer address changed after the checksum", blob, tz_table(o08=SCM_PA + 0x1000), SCM_PA + 0x1000, "TZ_E_SUM"),
        ("buffer not page aligned", blob, tz_table(pa=SCM_PA + 0x40), SCM_PA, "TZ_E_BUF"),
        ("buffer below the window (SMEM)", blob, tz_table(pa=0x80000000), 0x80000000, "TZ_E_BUF"),
        ("buffer on the QNX image", blob, tz_table(pa=0x80300000), 0x80300000, "TZ_E_BUF"),
        ("buffer above the window (TZ RAM)", blob, tz_table(pa=0x8F700000), 0x8F700000, "TZ_E_BUF"),
        ("buffer on the last page before the window", blob, tz_table(pa=0x81CC4000), 0x81CC4000, "TZ_E_BUF"),
        ("buffer on the first page after the window", blob, tz_table(pa=0x86433000), 0x86433000, "TZ_E_BUF"),
        ("buffer on IMEM", blob, tz_table(pa=0x2A03F000), None, "TZ_E_BUF"),
        ("buffer on the ramdump descriptor", blob, tz_table(pa=0xBFFFF000), None, "TZ_E_BUF"),
        ("buffer on the KPSS block", blob, tz_table(pa=KPSS), None, "TZ_E_BUF"),
        # headers make-payload.py refuses to write (edited by hand, checksum recomputed): the run-time checks alone
        ("window widened by hand over the word page, buffer = word page",
         edit(blob, {"H_TZ_WIN_LO": 0x80000000, "H_TZ_WIN_LAST": 0xFFFFFFFF}), tz_table(pa=WORDS), None, "TZ_E_BUF"),
        ("window widened by hand, buffer = first page of the text log",
         edit(blob, {"H_TZ_WIN_LO": 0x80000000, "H_TZ_WIN_LAST": 0xFFFFFFFF}), tz_table(pa=LOG), None, "TZ_E_BUF"),
        ("window widened by hand, buffer = the blob's own page",
         edit(blob, {"H_TZ_WIN_LO": 0x80000000, "H_TZ_WIN_LAST": 0xFFFFFFFF}), tz_table(pa=BASE_A), None, "TZ_E_BUF"),
        ("window widened by hand, buffer = the Linux breadcrumb page (a deny range the window does not lie in)",
         edit(blob, {"H_TZ_WIN_LO": 0x80000000, "H_TZ_WIN_LAST": 0xFFFFFFFF}), tz_table(pa=CRUMB), None, "TZ_E_BUF"),
        ("window widened by hand, buffer = reset_info", edit(blob, {"H_TZ_WIN_LO": 0x80000000, "H_TZ_WIN_LAST": 0xFFFFFFFF}),
         tz_table(pa=0xBF1F6000), None, "TZ_E_BUF"),
        ("window moved by hand below RAM, buffer on TLMM", edit(blob, {"H_TZ_WIN_LO": 0x00800000, "H_TZ_WIN_LAST": 0x00800FFF}),
         tz_table(pa=0x00800000), None, "TZ_E_BUF"),
        ("header asks for 3 pets, table has 2 tokens", edit(blob, {"H_TZ_COUNT": 3 | 4096 << 8}), tz_table(2), SCM_PA, "TZ_E_SCHEDULE"),
        ("header asks for 0 pets", edit(blob, {"H_TZ_COUNT": 4096 << 8}), tz_table(), SCM_PA, "TZ_E_SCHEDULE"),
        ("header allows 0 smc", edit(blob, {"H_TZ_COUNT": 1}), tz_table(), SCM_PA, "TZ_E_SCHEDULE"),
    ]
    for text, case, table, page, reason in cases:
        m = Machine(case, BASE_A, step_ms=7.0, table=table, scm=page)
        m.stop_on_beats = 8
        m.run()
        stages = m.stages()
        check(not m.smc_calls and not m.scm_writes and not m.violations and m.error is None and
              stages[:5] == ["ENTER", "PET0", "VECTORS", "E_TZ", "HOLD"] and m.lines()[3][3] == D[reason] and
              m.aux("AUX_TZ_STATE") == 0x100 | D[reason] and "TZ_PRE" not in stages and len(m.pets) >= 8 and
              (page is None or bytes(m.uc.mem_read(page, 0x1000)) == m.scm_before),
              "%s: %s, no smc, the page untouched, the AP pets go on" % (text, reason))
    memory = dict(enumerate(bytes(m.uc.mem_read(WORDS, 0x1000))))
    check("NOT SENT, the token table was refused (TZ_E_SCHEDULE)" in mk.decode_trace(memory), "decode names the refusal")
    # a header that makes the window slot a deny range as well, or carries the flag in a version 1 header: nothing runs
    for text, case in (("F_TZ_PET with 8 deny ranges", edit(blob, {"H_NDENY": 8})),
                       ("version 2 code, header says version 1", edit(blob, {"H_VERSION": 1})),
                       ("unknown flag 0x100", edit(blob, {"H_FLAGS": cfg["flags"] | 0x100}))):
        m = Machine(case, BASE_A, table=tz_table(), scm=SCM_PA).run()
        check(m.stopped == "spin" and not m.smc_calls and not m.scm_writes and not m.pets and m.word(0) == 0x33333333,
              "%s: refused at the header check, nothing written, no smc" % text)
    # the version 2 template without the flag is the version 1 payload: an hold run, the table and the page are never read
    cfg = config("hold")
    m = Machine(make(template, cfg), BASE_A, table=tz_table(), scm=SCM_PA).run()
    clean(m, "hold on the version 2 template")
    check(m.stopped == "bite" and m.stages()[:9] == ["ENTER", "PET0", "VECTORS", "HOLD", "BEAT", "BEAT", "BEAT", "HOLD_END", "FINAL"] and
          not m.smc_calls and not m.scm_writes and m.aux("AUX_TZ_STATE") == 0 and len(m.pets) == 4,
          "preset hold on the version 2 template: the hold stages, no smc, no SCM page access")


def test_tz_v1(template):
    """The version 1 template knows nothing of this: the flag or the version number stops it at the header check."""
    blob = make(template, config("hold"))
    for text, case in (("F_TZ_PET set by hand in a version 1 blob", edit(blob, {"H_FLAGS": 0xE5})),
                       ("version 1 code, header says version 2", edit(blob, {"H_VERSION": 2}))):
        m = Machine(case, BASE_A, scm=SCM_PA).run()
        check(m.stopped == "spin" and not m.smc_calls and not m.scm_writes and not m.pets and m.word(0) == 0x33333333,
              "%s: refused at the header check, nothing written" % text)
    check(not any(mk.get(template, offset) == 0xE1600070 for offset in range(0x200, len(template), 4)),
          "version 1 template: no smc #0 word at any instruction offset")


def base_ok(vbar, m):
    return m.base < vbar < m.base + m.file_size


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else mk.DEFAULT_TEMPLATE
    tz_path = sys.argv[2] if len(sys.argv) > 2 else mk.TZ_TEMPLATE
    runs = [(path, [test_hold, test_no_channels, test_quick_bite, test_refuse_to_start, test_ring, test_runtime_refusals,
                    test_relocation, test_hold_long, test_timer, test_exception, test_tz_v1]),
            (tz_path, [test_tz_single_pet, test_tz_pet_series, test_tz_answers, test_tz_refusals])]
    for path, tests in runs:
        template = open(path, "rb").read()
        mk.check_template(template)
        version = mk.get(template, D["H_VERSION"])
        Machine.stack_top, Machine.deepest_stack = mk.get(template, D["H_MEM_SIZE"]), 0
        Machine.table_size = D["TZ_TAB_BYTES"] if version == D["PAYLOAD_VERSION_TZ"] else 0
        print("--- %s (version %d, %d bytes)" % (os.path.basename(path), version, len(template)))
        for test in tests:
            before, failed_before = passed, len(failures)
            test(template)
            print("%-24s %3d checks passed, %d failed" % (test.__name__, passed - before, len(failures) - failed_before))
        stack = mk.get(template, D["H_MEM_SIZE"]) - mk.get(template, D["H_FILE_SIZE"]) - 0x100 - \
            (D["TZ_TAB_BYTES"] if version == D["PAYLOAD_VERSION_TZ"] else 0)
        check(0 < Machine.deepest_stack <= stack // 4, "deepest stack use over all runs: %d of %d bytes" % (Machine.deepest_stack, stack))
        print("deepest stack use over all runs: %d of %d bytes" % (Machine.deepest_stack, stack))
    print("emu: %d checks passed, %d failed" % (passed, len(failures)))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
