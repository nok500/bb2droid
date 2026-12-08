#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""`handoff-loader handoff` under the Unicorn CPU emulator: the real machine code, chained to the payload.

    handofftest.py <out/handoff-loader> <loader-crit.h> <loader-handoff.h> <tabletest binary>
                  <bb10/payload/payload/payload.h> <blob made by make-payload.py>
                  [<segment bundle made by hosttest/mkfake.py>]

What runs: crit_handoff_t1 on a second emulated core, crit_handoff on the first, the copy of the
second trampoline through the identity section of the table built by the tool's own tbl_build(),
and, in the real run, the first instructions of the payload blob (bb10/payload) at its
physical address with the MMU off, until the payload has written its first stage word to the
trace word page and petted the watchdog. The second core goes through the copy of
trampoline 3 to the park stub in the park page (MMU and data cache off) before the first core
commits, and comes back through the stub's release word in a rehearsal. `wfe` is modelled here:
the core stops at it until some core has executed `sev` since its last `wfe`.

What it checks: the order of the system register writes (SCTLR.C off, set/way walk, ICIALLU,
BPIALL, SCTLR.M off, TLBIALL, jump), that no data is touched while memory may be older than the
caches, which memory each phase touches, the state at the payload's entry, the loader's stage
words, the two-core protocol (the park without a cap, CMD_COMMIT, release, abort), and that the
numbers in loader-handoff.h are those of the payload's header file.

The emulator reports physical addresses to memory hooks, so "which address was used" is taken
from the base register of the conditional stores (stage words) when they execute.

What it cannot check: caches (set/way and invalidate operations are no-ops in the emulator, so
"the blob is in RAM when the cache goes off" is not tested), Krait, QNX, the real watchdog,
TrustZone. Both emulated cores report MPIDR 0x80000000. See emu.py for the common limits.
"""
import ctypes
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import emu  # noqa: E402
from emu import check  # noqa: E402
from unicorn import UC_MEM_READ, UC_PROT_ALL  # noqa: E402
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_PC, UC_ARM_REG_R0  # noqa: E402

HIGH_PA, HIGH_LEN = 0x9E000000, 0x00100000   # where the device put the 16 MiB buffer (third run)
PMEM_PA, PMEM_LEN = 0xBFEFB000, 0x00080000   # the bb2droid_trace object
KPSS_PA = 0x0208A000
HIGH_VA, WORDS_VA = 0x00800000, 0x00A00000
PARK_PA, PARK_VA = 0xBFF7B000, 0x00A01000    # the bb2droid_park object's page and its uncached mapping
WFE, SEV = 0xE320F002, 0xE320F004
DST_REGIONS = [(0x92000000, 0x1000), (0x90000000, 0x1000)]  # where the test bundle's segments go
KERNEL_MARK = 0x92000380                                    # the fake kernel stores r0, r1, r2, 0xF000 here
TABLE_PA = HIGH_PA
TRAMP_PA = HIGH_PA + 0x4000
BLOB_PA = HIGH_PA + 0x5000
DGT_MATCH = 0x2327E


def parse(path, known=None):
    """Numeric #defines of a header. A define whose value is a name in `known` (the device profile) takes that value."""
    defs = {}
    for line in open(path):
        match = re.match(r"#define\s+([A-Za-z][A-Za-z0-9_]*)\s+(0x[0-9A-Fa-f]+|\d+)u?\b", line)
        if match:
            defs[match.group(1)] = int(match.group(2), 0)
            continue
        match = re.match(r"#define\s+([A-Za-z][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)\b", line)
        if match and known and match.group(2) in known:
            defs[match.group(1)] = known[match.group(2)]
    return defs


class World(emu.World):
    """emu.World plus the three regions outside its 16 MiB of RAM."""

    cores = 2

    def __init__(self, elf, defs):
        self.extra = [(HIGH_PA, HIGH_LEN, (ctypes.c_ubyte * HIGH_LEN)()),
                      (PMEM_PA, PMEM_LEN, (ctypes.c_ubyte * PMEM_LEN)()),
                      (KPSS_PA, 0x1000, (ctypes.c_ubyte * 0x1000)()),
                      (PARK_PA, 0x1000, (ctypes.c_ubyte * 0x1000)())]
        self.extra += [(base, size, (ctypes.c_ubyte * size)()) for base, size in DST_REGIONS]
        super().__init__(elf, defs)
        for page in range(0, 0x10000, 0x1000):
            self.map_page(HIGH_VA + page, HIGH_PA + page)
        self.map_page(WORDS_VA, PMEM_PA)
        self.map_page(PARK_VA, PARK_PA)
        self.event = [False] * self.cores  # the event register of each core (set by any core's sev)
        self.sevs = 0
        self.dgt = 5
        self.kpss_writes = []
        self.w32(KPSS_PA + 0x24, DGT_MATCH)
        self.w32(KPSS_PA + 0x2C, 3)
        self.w32(KPSS_PA + 0x40, 1)
        self.w32(KPSS_PA + 0x4C, 0x18FF38)
        self.w32(KPSS_PA + 0x5C, 0x1B7F24)

    def region(self, pa):
        for base, size, memory in self.extra:
            if base <= pa < base + size:
                return memory, pa - base
        return self.ram, pa - emu.RAM

    def write(self, pa, blob):
        memory, offset = self.region(pa)
        ctypes.memmove(ctypes.addressof(memory) + offset, bytes(blob), len(blob))

    def read(self, pa, size):
        memory, offset = self.region(pa)
        return bytes(memory[offset:offset + size])

    def w32(self, pa, value):
        memory, offset = self.region(pa)
        struct.pack_into("<I", memory, offset, value & 0xFFFFFFFF)

    def r32(self, pa):
        memory, offset = self.region(pa)
        return struct.unpack_from("<I", memory, offset)[0]

    def known(self, pa):
        return emu.RAM <= pa < emu.RAM + emu.RAM_SIZE or any(b <= pa < b + s for b, s, _ in self.extra)


class Cpu(emu.Cpu):
    """One core with the access rules of `handoff` (emu.Cpu has those of the returning tests)."""

    def __init__(self, world, index, tramp_len, blob_mem):
        super().__init__(world, index, False)
        for base, size, memory in world.extra:
            self.uc.mem_map_ptr(base, size, UC_PROT_ALL, memory)
        self.tramp = (TRAMP_PA, TRAMP_PA + world.defs["OW_PARAM_OFFSET"])  # trampoline 2 and trampoline 3
        # What this core may touch. The defaults are the Classic's: one park page, one parameter
        # block, one argument block; emu-handoff-n.py gives each core of four its own.
        self.slot_pa = PARK_PA                       # the start of this core's stub and its words
        self.park = (PARK_PA, PARK_PA + world.defs["OWK_CODE_MAX"])
        self.t0_slots = [PARK_PA]                    # the stubs whose marker and release word T0 uses
        self.params = [TRAMP_PA + world.defs["OW_PARAM_OFFSET"]]
        self.arg_blocks = [(emu.ARGS_PA, emu.ARGS_PA + world.defs["A_SIZE"])]
        self.stacks = (emu.STACK_PA, emu.STACK_PA + 0x2000)
        self.sleeping = False     # stopped at a wfe, waiting for an event
        self.wfes = 0             # times a wfe was reached
        self.wakes = 0            # times an event ended (or skipped) the sleep
        self.stub_accesses = []   # (kind, pa, phase) of every data access made from the park stub
        self.stub_insns = 0
        self.blob = (BLOB_PA, BLOB_PA + blob_mem)
        self.events = []          # ("mcr", name, value) and ("mem", "r"/"w", pa, phase)
        self.stores = []          # (effective address, phase) of every executed `strne rX, [rN, #imm]`
        self.walk = False         # between SCTLR.C <- 0 and the ICIALLU after the set/way walk
        self.entry = None         # state at the first instruction of the blob
        self.blob_insns = 0
        self.parked_accesses = [] # T1: accesses after it wrote PARKED
        self.parked = False
        self.allow = []           # (first, end): more memory the payload may touch (segment sources, destinations)
        self.kernel = (0, 0)      # where the payload jumps to (segment test)
        self.kernel_entry = None  # state at the first instruction there

    def phase(self):
        sctlr = self.cp(1, 0, 0, 0)
        return ("M" if sctlr & 1 else "m") + ("C" if sctlr & 4 else "c")

    def on_code(self, uc, address, size, user):
        if address == emu.SENTINEL_VA:
            uc.emu_stop()
            return
        self.count += 1
        world = self.world
        in_blob = self.blob[0] <= address < self.blob[1]
        if in_blob:
            if self.entry is None:
                self.entry = dict(pc=address, sctlr=self.cp(1, 0, 0, 0), cpsr=uc.reg_read(UC_ARM_REG_CPSR),
                                  ttbr0=self.cp(2, 0, 0, 0), ttbcr=self.cp(2, 0, 0, 2))
            self.blob_insns += 1
            return                 # the payload is bb10/payload's code: its own tests judge it
        if self.kernel[0] <= address < self.kernel[1]:
            if self.kernel_entry is None:
                self.kernel_entry = dict(pc=address, sctlr=self.cp(1, 0, 0, 0), cpsr=uc.reg_read(UC_ARM_REG_CPSR),
                                         r=[uc.reg_read(UC_ARM_REG_R0 + i) for i in range(3)])
            return
        in_stub = self.park[0] <= address < self.park[1]
        if not (self.code[0] <= address < self.code[1] or self.tramp[0] <= address < self.tramp[1] or in_stub):
            self.violations.append("executed outside the section, the trampolines and the stub: pc=0x%08x" % address)
            uc.emu_stop()
            return
        if self.masked():
            self.ever_masked = True
        pa = world.to_pa(address)
        word = world.r32(pa) if world.known(pa) else 0
        if in_stub:
            self.stub_insns += 1
            if self.phase() != "mc":
                self.violations.append("the stub ran with the MMU or the data cache on: pc=0x%08x" % address)
        if word == SEV:
            world.sevs += 1
            world.event = [True] * len(world.event)
        if word == WFE:
            if not in_stub:
                self.violations.append("wfe outside the park stub: pc=0x%08x" % address)
            self.wfes += 1
            self.sleeping = True  # step() skips the instruction once the event register is set
            uc.emu_stop()
            return
        if (word & 0x0F100F10) == 0x0E000F10 and (word >> 28) != 0xF:
            key = ((word >> 16) & 0xF, word & 0xF, (word >> 21) & 7, (word >> 5) & 7)
            value = uc.reg_read(UC_ARM_REG_R0 + ((word >> 12) & 0xF))
            name = self.MCR_NAMES.get(key, "c%d,c%d,%d,%d" % key)
            self.events.append(("mcr", name, value))
            if name == "SCTLR" and not value & 4 and value & 1:
                self.walk = True
            if name == "ICIALLU":
                self.walk = False
        if (word & 0xFF700000) == 0x15000000 and not uc.reg_read(UC_ARM_REG_CPSR) & 0x40000000:
            base = uc.reg_read(UC_ARM_REG_R0 + ((word >> 16) & 0xF))  # strne, immediate offset, Z clear
            offset = word & 0xFFF
            self.stores.append(((base + offset if word & 0x00800000 else base - offset) & 0xFFFFFFFF, self.phase()))
        if (word & 0x0F000000) == 0x0F000000 and (word >> 28) != 0xF:
            self.violations.append("svc executed at 0x%08x" % address)

    def step(self, instructions):
        if self.done:
            return True
        if self.sleeping:
            if not self.world.event[self.index]:
                return False
            self.world.event[self.index] = False
            self.sleeping = False
            self.wakes += 1
            self.pc += 4
        return super().step(instructions)

    def on_mem(self, uc, access, address, size, value, user):
        world, D = self.world, self.world.defs
        pa = world.to_pa(address)          # this Unicorn passes the physical address already
        pc = uc.reg_read(UC_ARM_REG_PC)
        phase = self.phase()
        kind = "r" if access == UC_MEM_READ else "w"
        in_park = PARK_PA <= pa < PARK_PA + 0x1000
        if self.park[0] <= pc < self.park[1]:  # the stub: its own words and one stage word, physical
            self.stub_accesses.append((kind, pa, phase))
            if not (in_park and size == 4 and D["OWK_MAGIC"] <= pa - self.slot_pa < D["OWK_SIZE"]) and not \
                    (kind == "w" and pa == PMEM_PA + 4 * D["OWS_T1_STUB"]):
                self.violations.append("stub access outside its words and its stage word: %s 0x%08x" % (kind, pa))
            return
        if KPSS_PA <= pa < KPSS_PA + 0x1000 and kind == "r" and pa == KPSS_PA + 0x28:
            world.dgt = (world.dgt + 700) % DGT_MATCH
            world.w32(KPSS_PA + 0x28, world.dgt)
        if self.kernel[0] <= pc < self.kernel[1]:
            return
        if self.blob[0] <= pc < self.blob[1]:  # the payload: only where it goes
            if KPSS_PA <= pa < KPSS_PA + 0x1000:
                if kind == "w":
                    world.kpss_writes.append((pa - KPSS_PA, value))
            elif not (self.blob[0] <= pa < self.blob[1] or PMEM_PA <= pa < PMEM_PA + 0x40000 or
                      any(first <= pa < end for first, end in self.allow)):
                self.violations.append("payload access outside its memory, the object and KPSS: 0x%08x" % pa)
            return
        self.events.append(("mem", kind, pa, phase))
        if self.parked:
            self.parked_accesses.append((kind, pa))
        if self.walk:
            self.violations.append("data access during the set/way walk with the cache off: 0x%08x" % address)
        in_param = any(param <= pa < param + D["OWP_SIZE"] for param in self.params)
        words = PMEM_PA <= pa < PMEM_PA + 0x1000 and kind == "w" and size == 4 and \
            0xC0 * 4 <= pa - PMEM_PA <= 0xDF * 4
        if phase == "mc":      # MMU off: one stage word through the physical address, nothing else
            if not words:
                self.violations.append("data access with the MMU off: %s 0x%08x" % (kind, pa))
        elif phase == "Mc":    # cache off, MMU on: parameter block reads, stage words
            if not words and not (kind == "r" and in_param):
                self.violations.append("data access with the cache off: %s 0x%08x" % (kind, pa))
        elif emu.TIMER_PA <= pa < emu.TIMER_PA + 0x1000:
            if kind != "r":
                self.violations.append("write to the timer page")
            world.timer = (world.timer + world.timer_step) & 0xFFFFFFFF
            world.w32(emu.TIMER_PA + 0x28, world.timer)
        elif any(first <= pa < end for first, end in self.arg_blocks):
            pass
        elif self.stacks[0] <= pa < self.stacks[1]:
            if self.masked():
                self.violations.append("stack access while masked: 0x%08x" % address)
        elif words:
            pass
        elif kind == "r" and size == 4 and (pa in (TRAMP_PA, TRAMP_PA + D["OW_TRAMP3_OFFSET"]) or in_param):
            pass               # the identity reads and the parameter block
        elif in_park and size == 4 and ((kind == "r" and pa in [s + D["OWK_STATE"] for s in self.t0_slots]) or
                                        (kind == "w" and pa in [s + D["OWK_RELEASE"] for s in self.t0_slots])):
            pass               # T0, through the uncached mapping: the stub's marker and its release word
        else:
            self.violations.append("access outside the argument block/timer/stack/trace: %s 0x%08x" % (kind, address))


def setup(elf, defs, tablegen, blob, go, t1_jump, park_mode=None, park_cap=0, **override):
    """A world laid out as cmd_handoff leaves it right before the masked section."""
    D = defs
    world = World(elf, defs)
    start3, end3 = elf.symbols["crit_tramp3_real"][0], elf.symbols["crit_tramp3_end_real"][0]
    code3 = world.read(emu.IMAGE_PA + start3, end3 - start3)
    world.write(TRAMP_PA + D["OW_TRAMP3_OFFSET"], code3)
    park_ret = TRAMP_PA + D["OW_TRAMP3_OFFSET"] + elf.symbols["crit_tramp3_ret_real"][0] - start3
    stub_at, stub_end = elf.symbols["crit_park_real"][0], elf.symbols["crit_park_end_real"][0]
    stub = world.read(emu.IMAGE_PA + stub_at, stub_end - stub_at)
    world.write(PARK_PA, stub)
    world.w32(PARK_PA + D["OWK_MAGIC"], D["OWK_MAGIC_VALUE"])
    world.w32(PARK_PA + D["OWK_MODE"], D["OWK_MODE_WFE"] if park_mode is None else park_mode)
    world.w32(PARK_PA + D["OWK_DELAY"], 3)
    world.w32(PARK_PA + D["OWK_CAP"], park_cap)
    world.w32(PARK_PA + D["OWK_CAP_ADDR"], park_ret if park_cap else 0)
    world.w32(PARK_PA + D["OWK_WORDS_PA"], PMEM_PA)
    world.park_ret, world.code3, world.stub = park_ret, code3, stub
    table, place, section, verify = emu.build_full_table(world, tablegen, TRAMP_PA)
    world.write(TABLE_PA, table)
    start, end = elf.symbols["crit_tramp2_real"][0], elf.symbols["crit_tramp2_end_real"][0]
    code = world.read(emu.IMAGE_PA + start, end - start)
    world.write(TRAMP_PA, code)
    world.write(BLOB_PA, blob)
    param = TRAMP_PA + D["OW_PARAM_OFFSET"]
    world.w32(param + D["OWP_WORDS_VA"], WORDS_VA)
    world.w32(param + D["OWP_WORDS_PA"], PMEM_PA)
    world.w32(param + D["OWP_BLOB"], BLOB_PA)
    world.w32(param + D["OWP_GO"], D["OWP_GO_MAGIC"] if go else 0)
    world.w32(param + D["OWP_PARK_PA"], PARK_PA)
    for stage in ("OWS_CHECKED", "OWS_COPIED", "OWS_T1_READY", "OWS_LAST_C"):  # what C wrote before
        world.w32(PMEM_PA + 4 * D[stage], D["OWS_BASE"] | D[stage])
    orig = emu.PROC_L1 | emu.TTBR_FLAGS
    fields = dict(expect_cpu=0, t1_expect_cpu=0, flags=D["F_OW_JUMP"] if t1_jump else 0,
                  timer_va=emu.TIMER_VA + 0x28, poll_iters=40000000, t1_go_iters=40000000, t1_rel_iters=40000000,
                  exp_ttbr0=orig, exp_ttbcr=1, new_ttbr0=TABLE_PA | emu.TTBR_FLAGS, probe=emu.PROBE_MAGIC,
                  tramp_entry=TRAMP_PA, tramp_va=HIGH_VA + 0x4000, tramp_len=len(code),
                  clean_va=HIGH_VA, clean_len=0x5000, ow_param=param, words_va=WORDS_VA,
                  tramp3_entry=TRAMP_PA + D["OW_TRAMP3_OFFSET"], park_va=PARK_VA, park_ret=park_ret,
                  park_iters=40000000, back_iters=40000000)
    fields.update(override)
    world.clear_args(**fields)
    mem = struct.unpack_from("<I", blob, 0x18)[0]
    t0, t1 = Cpu(world, 0, len(code), mem), Cpu(world, 1, len(code), mem)
    return world, t0, t1, code, (place, section, verify)


def interleave(t0, t1, stop, limit=40000000, chunk=4000):
    """Runs both cores in turns until stop() or both are done."""
    steps = 0
    while not stop() and steps < limit and not (t0.done and t1.done):
        t0.step(chunk)
        t1.step(chunk)
        steps += 2 * chunk
    return stop()


def start_t1(world, t1, D):
    t1.begin("crit_handoff_t1")
    ready = emu.run_until(t1, lambda: world.get("t1_state") == D["T1_READY"], 2000)
    check(ready, "T1 reports READY with interrupts enabled")
    check(not t1.masked(), "T1 is not masked while it waits for GO")


def mcr_names(cpu):
    return [event[1] for event in cpu.events if event[0] == "mcr"]


def collapse(names):
    out = []
    for name in names:
        if not out or out[-1][0] != name:
            out.append([name, 0])
        out[-1][1] += 1
    return out


T1_PARK_WRITES = ["ICIALLU", "BPIALL", "TTBR0", "TTBCR", "TLBIALL", "BPIALL",                # as CPU0
                  "SCTLR", "walk", "ICIALLU", "BPIALL", "SCTLR", "TLBIALL", "BPIALL"]          # trampoline 3


def t1_writes(t1):
    """CPU1's register writes with each set/way walk folded into one item ("clean" = DCCSW, "walk" =
    DCCISW). CSSELR writes are left out (the walks select levels with it; its restore is checked apart)."""
    seen = []
    for name, _ in collapse(mcr_names(t1)):
        item = {"DCCSW": "clean", "DCCISW": "walk"}.get(name, name)
        if name == "CSSELR" or (item in ("clean", "walk") and seen and seen[-1] == item):
            continue
        seen.append(item)
    return seen


def stub_state(world, t1, D, label, loops, state="OWK_PARKED"):
    """CPU1 is asleep in the stub, with what the stub should have left in its page."""
    words = park_words(world, D)
    pc = t1.uc.reg_read(UC_ARM_REG_PC)
    check(t1.sleeping and not t1.done and t1.park[0] <= pc < t1.park[1] and world.r32(pc) == WFE,
          "%s: CPU1 is stopped at the wfe of the stub (pc=0x%08x)" % (label, pc))
    check(t1.phase() == "mc" and t1.masked(), "%s: CPU1 has SCTLR.M = 0, SCTLR.C = 0 and is masked" % label)
    check(words["MAGIC"] == D["OWK_MAGIC_VALUE"] and words["STATE"] == D[state] and words["RELEASE"] == 0 and
          words["LOOPS"] == loops and words["SCTLR"] == emu.SCTLR_DEVICE & ~5,
          "%s: park page says PARKED, looks=%d, release word 0, SCTLR read in the stub 0x%08x"
          % (label, words["LOOPS"], words["SCTLR"]))


def park_words(world, D):
    return {name: world.r32(PARK_PA + D["OWK_" + name]) for name in
            ("MAGIC", "RELEASE", "STATE", "LOOPS", "TAKEN", "SCTLR", "MPIDR")}


def stage_words(world, D):
    return {i: world.r32(PMEM_PA + 4 * i) for i in range(0xC0, 0xE0) if world.r32(PMEM_PA + 4 * i)}


def test_constants(D, O, H):
    print("== handoff constants against the payload's header file")
    pairs = [("OWH_MAGIC0", "PAYLOAD_MAGIC0"), ("OWH_MAGIC1", "PAYLOAD_MAGIC1"), ("OWH_VERSION", "PAYLOAD_VERSION"),
             ("OWH_HDR_SIZE", "PAYLOAD_HDR_SIZE"), ("OWH_RT_MAGIC", "PAYLOAD_RT_MAGIC"), ("OWH_MAX_DENY", "MAX_DENY"),
             ("OWH_RT_WORDS", "RT_WORDS"), ("OWH_WORDS_BYTES", "WORDS_BYTES"), ("OWH_LOG_MIN", "LOG_MIN"),
             ("OWH_KPSS_BASE", "KPSS_BASE"), ("OWH_KPSS_WDT_RST", "KPSS_WDT_RST"), ("OWH_KPSS_WDT_EN", "KPSS_WDT_EN"),
             ("OWH_KPSS_WDT_STS", "KPSS_WDT_STS"), ("OWH_KPSS_WDT_BARK", "KPSS_WDT_BARK"),
             ("OWH_KPSS_WDT_BITE", "KPSS_WDT_BITE"), ("OWH_O_RT", "H_RT"), ("OWH_MAX_SEG", "MAX_SEG"),
             ("OWH_SEG_SIZE", "SEG_SIZE"), ("OWH_SEG_DST", "SEG_DST"), ("OWH_SEG_LEN", "SEG_LEN"),
             ("OWH_SEG_SUM", "SEG_SUM")]
    pairs += [(name, "H_" + name[6:]) for name in O if name.startswith("OWH_O_") and name != "OWH_O_RT"]
    for ours, theirs in pairs:
        check(ours in O and theirs in H and O[ours] == H[theirs],
              "%s = %s (%s, %s)" % (ours, theirs, O.get(ours), H.get(theirs)))
    check(D["OWS_BASE"] == H["PAYLOAD_CODE"], "loader stage words use the payload's code prefix")
    stages = [value for name, value in D.items() if name.startswith("OWS_") and name != "OWS_BASE"]
    check(len(stages) == len(set(stages)) and all(H["W_LOADER_FIRST"] <= value <= H["W_LOADER_LAST"] for value in stages),
          "every loader stage is distinct and inside word[0xC0..0xDF] %s" % sorted(hex(v) for v in stages))
    check(D["OWP_SIZE"] + D["OW_PARAM_OFFSET"] <= 0x1000, "the parameter block fits in the trampoline page")
    check(D["OW_TRAMP3_OFFSET"] < D["OW_PARAM_OFFSET"] and D["OWK_CODE_MAX"] == D["OWK_MAGIC"] and D["OWK_SIZE"] <= 0x1000 and
          O["OWM_PARK_BYTES"] == 0x1000 and PARK_PA == PMEM_PA + PMEM_LEN,
          "trampoline 3 sits between trampoline 2 and the parameter block; the park words follow the stub's code")
    check(O["OWH_BLOB_FLOOR"] == 0x8FE00000 and O["OWM_TOC_PA"] == 0xBF1F7000, "blob floor and table-of-contents address")


def test_real(elf, D, H, tablegen, blob):
    print("== handoff real run: trampoline -> caches and MMU off -> payload entry -> first stage word")
    world, t0, t1, code, built = setup(elf, D, tablegen, blob, go=True, t1_jump=True)
    check(built[0] == 0 and built[2] == 0, "tbl_build placed the identity section for 0x%08x %s" % (TRAMP_PA, built))
    check(len(code) <= D["OW_PARAM_OFFSET"], "trampoline 2 (%d bytes) ends before the parameter block" % len(code))
    run_id = struct.unpack_from("<I", blob, H["H_RT_RUN_ID"])[0]
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    entered = H["PAYLOAD_CODE"] | H["ST_ENTER"]
    reached = interleave(t0, t1, lambda: world.r32(PMEM_PA + 4 * H["ST_ENTER"]) == entered and
                         any(offset == H["KPSS_WDT_RST"] for offset, _ in world.kpss_writes))
    check(reached, "the payload wrote its first stage word (word[0x80] = 0x%08x) and petted the watchdog" % entered)
    check(t0.fault is None and not t0.violations, "T0: no fault, no violation %s %s" % (t0.fault, t0.violations[:3]))
    check(t1.fault is None and not t1.violations, "T1: no fault, no violation %s %s" % (t1.fault, t1.violations[:3]))
    check(not t0.done, "T0 never returned to its caller")
    # --- the order of the register writes on CPU0
    names = collapse(mcr_names(t0))
    flat = [name for name, _ in names]
    walk = len(emu.expected_setway(t0))
    want = ["DCCMVAC", "ICIALLU", "BPIALL", "TTBR0", "TTBCR", "TLBIALL", "BPIALL",         # as mmucycle
            "SCTLR", "CSSELR*", "ICIALLU", "BPIALL", "SCTLR", "TLBIALL", "BPIALL"]          # trampoline 2
    seen, count_dccisw = [], 0
    for name, count in names:
        if name in ("CSSELR", "DCCISW"):
            count_dccisw += count if name == "DCCISW" else 0
            if not seen or seen[-1] != "CSSELR*":
                seen.append("CSSELR*")
        else:
            seen.append(name)
    check(seen[:len(want)] == want, "CPU0 register writes in the contract's order: %s" % seen[:len(want) + 2])
    check(world.get("park_seen") == D["OWK_PARKED"] and world.get("crumb") & D["CR_T1_STUB"] and
          0 < world.get("park_left") <= 40000000,
          "CPU0 went on only after it read the stub's marker through the park mapping (wait left %d)"
          % world.get("park_left"))
    check(count_dccisw == walk, "the walk is DCCISW over every level: %d operations (expected %d)" % (count_dccisw, walk))
    check("DCCSW" not in flat, "CPU0 does not use the clean-only operation")
    sctlr = [e[2] for e in t0.events if e[0] == "mcr" and e[1] == "SCTLR"][:2]
    check(len(sctlr) == 2 and sctlr[0] == emu.SCTLR_DEVICE & ~4 and sctlr[1] == emu.SCTLR_DEVICE & ~5,
          "SCTLR writes: first C off only (0x%08x), then M off too (0x%08x)" % tuple(sctlr + [0] * (2 - len(sctlr))))
    # --- data accesses by phase
    cache_off = [event for event in t0.events if event[0] == "mem" and event[3] == "Mc"]
    mmu_off = [event for event in t0.events if event[0] == "mem" and event[3] == "mc"]
    check([e[1:3] for e in mmu_off] == [("w", PMEM_PA + 4 * D["OWS_M_OFF"])],
          "with the MMU off the trampoline touches one word: the last stage word %s" % mmu_off)
    check(t0.stores == [(WORDS_VA + 4 * D[name], "MC") for name in ("OWS_MASKED", "OWS_PARKED", "OWS_TABLE", "OWS_T1_SEEN",
                                                                    "OWS_COMMIT")] +
          [(WORDS_VA + 4 * D["OWS_C_OFF"], "Mc"), (PMEM_PA + 4 * D["OWS_M_OFF"], "mc")],
          "stage words go through the uncached mapping while the MMU is on and through the physical address "
          "once it is off: %s" % ["%08x/%s" % pair for pair in t0.stores])
    check(sorted(set((e[1], e[2]) for e in cache_off)) ==
          sorted([("r", TRAMP_PA + D["OW_PARAM_OFFSET"] + D[name]) for name in ("OWP_WORDS_VA", "OWP_WORDS_PA", "OWP_BLOB", "OWP_GO")] +
                 [("w", PMEM_PA + 4 * D["OWS_C_OFF"])]),
          "with the cache off: four parameter reads and one stage word")
    # --- the entry state
    entry = t0.entry or {}
    check(entry.get("pc") == BLOB_PA, "the payload is entered at the blob's first byte (0x%08x)" % entry.get("pc", 0))
    check(entry.get("sctlr", 5) & 5 == 0, "SCTLR.M = 0 and SCTLR.C = 0 at the entry (0x%08x)" % entry.get("sctlr", 0))
    check(entry.get("sctlr", 0) | 5 == emu.SCTLR_DEVICE, "no other SCTLR bit changed (I and Z stay as they were)")
    cpsr = entry.get("cpsr", 0)
    check(cpsr & 0x1F == 0x1F and cpsr & 0x180 == 0x180 and not cpsr & 0x20,
          "entry CPSR: SYS mode, I and A masked, ARM state (0x%08x)" % cpsr)
    check(entry.get("ttbr0") == TABLE_PA | emu.TTBR_FLAGS and entry.get("ttbcr") == 0,
          "TTBR0/TTBCR are left on the full table (unused with the MMU off)")
    # --- the trace page
    words = stage_words(world, D)
    want_words = {D[name]: D["OWS_BASE"] | D[name] for name in
                  ("OWS_CHECKED", "OWS_COPIED", "OWS_T1_READY", "OWS_LAST_C", "OWS_MASKED", "OWS_PARKED", "OWS_TABLE",
                   "OWS_T1_STUB", "OWS_T1_SEEN", "OWS_COMMIT", "OWS_C_OFF", "OWS_M_OFF")}
    check(words == want_words, "loader stage words c0..cf are all there after the payload cleared the page: %s"
          % " ".join("%02x" % i for i in sorted(words)))
    check(world.r32(PMEM_PA) == H["PAYLOAD_WORDS_MAGIC"] and world.r32(PMEM_PA + 4) == run_id,
          "payload: word[0] is its magic and word[1] the run id 0x%08x" % run_id)
    check((0x38, 1) in world.kpss_writes and all(offset == 0x38 for offset, _ in world.kpss_writes),
          "payload: the only KPSS write so far is RST <- 1 %s" % world.kpss_writes[:4])
    check(t0.blob_insns > 100, "the payload executed (%d instructions)" % t0.blob_insns)
    # --- CPU1
    check(world.get("t0_cmd") == D["CMD_COMMIT"] and world.get("t1_state") == D["T1_PARKED"],
          "T0 said COMMIT; T1's last word in the argument block is PARKED")
    # --- CPU1: out of QNX's mappings before CPU0 committed, asleep in the stub
    check(t1_writes(t1) == ["clean"] + T1_PARK_WRITES, "CPU1 register writes: its clean walk, then CPU0's order "
          "(table, cache off, walk, MMU off) %s" % t1_writes(t1))
    check(sum(1 for n in mcr_names(t1) if n == "DCCSW") == walk and sum(1 for n in mcr_names(t1) if n == "DCCISW") == walk,
          "CPU1: DCCSW over every level before the park, DCCISW over every level in trampoline 3")
    t1_sctlr = [e[2] for e in t1.events if e[0] == "mcr" and e[1] == "SCTLR"]
    check(t1_sctlr == [emu.SCTLR_DEVICE & ~4, emu.SCTLR_DEVICE & ~5], "CPU1 SCTLR writes: C off, then M off")
    check(world.get("t1_ttbr0_seen") == emu.PROC_L1 | emu.TTBR_FLAGS and world.get("t1_ttbcr_seen") == 1 and
          world.get("t1_probe_ident") == struct.unpack_from("<I", world.code3, 0)[0] and
          world.get("t1_crumb") == D["T1CR_TABLE"] | D["T1CR_TRAMP_IN"],
          "CPU1 checked its TTBR0/TTBCR, read trampoline 3 through the identity section, entered it and did not return")
    check(t1.cp(2, 0, 0, 0) == TABLE_PA | emu.TTBR_FLAGS and t1.cp(2, 0, 0, 2) == 0,
          "CPU1's TTBR0/TTBCR are left on the full table, TTBCR = 0")
    stub_state(world, t1, D, "real run", 1)
    check(t1.stores == [(PMEM_PA + 4 * D["OWS_T1_STUB"], "mc")],
          "CPU1's one stage word (ce) is written from the stub through the physical address")
    check(t1.stub_accesses and all(phase == "mc" for _, _, phase in t1.stub_accesses) and
          not [e for e in t1.events if e[0] == "mem" and e[3] == "mc"],
          "with its MMU off CPU1 touches the park page's words and that stage word, nothing else (%d accesses)"
          % len(t1.stub_accesses))
    check(t1.wfes == 1 and world.sevs == 0, "one wfe so far, no sev in a real run")
    seen_at = len(t1.stub_accesses)
    world.set("t0_cmd", D["CMD_RELEASE"])
    t1.step(20000)
    check(t1.sleeping and len(t1.stub_accesses) == seen_at, "a later RELEASE in the argument block does not free CPU1: "
          "it executes nothing while it sleeps")
    world.event[1] = True          # an event without a release word (any core's sev, a spurious wake)
    t1.step(20000)
    stub_state(world, t1, D, "after an event with the release word still 0", 2)
    check(t1.wfes == 2, "it looked once more and went back to wfe")
    # --- what a Linux kernel does later: the entry address into the release word, then sev
    target = DST_REGIONS[0][0] + 0x800
    world.w32(target, 0xEAFFFFFE)
    t1.kernel = (target, target + 4)
    world.w32(PARK_PA + D["OWK_RELEASE"], target)
    t1.step(20000)
    check(t1.sleeping and t1.kernel_entry is None, "the release word alone does not wake a wfe stub (no event yet)")
    world.event[1] = True
    t1.step(20000)
    state = t1.kernel_entry or dict(pc=0, sctlr=5, cpsr=0)
    words = park_words(world, D)
    check(state["pc"] == target and not t1.sleeping, "release word + event: CPU1 branched to 0x%08x" % state["pc"])
    check(state["sctlr"] & 5 == 0 and state["sctlr"] | 5 == emu.SCTLR_DEVICE and state["cpsr"] & 0x1F == 0x1F and
          state["cpsr"] & 0x180 == 0x180 and not state["cpsr"] & 0x20,
          "at the release address: SCTLR.M = 0, C = 0, SYS mode, I and A masked, ARM state (sctlr 0x%08x cpsr 0x%08x)"
          % (state["sctlr"], state["cpsr"]))
    check(t1.uc.reg_read(UC_ARM_REG_R0 + 7) == PARK_PA, "r7 holds the park page's physical address there")
    check(words["STATE"] == D["OWK_RELEASED"] and words["TAKEN"] == target and words["LOOPS"] == 2,
          "park page: RELEASED, taken = the address, looks = 2")
    check(mcr_names(t1)[-2:] == ["ICIALLU", "BPIALL"], "the stub invalidated the I-cache and the predictor before the branch")
    check(not t1.violations and t1.fault is None, "CPU1: no fault, no violation %s %s" % (t1.fault, t1.violations[:3]))


def test_rehearsal(elf, D, H, tablegen, blob):
    print("== handoff rehearsal (--dry): the same path, both off, both on again, return")
    world, t0, t1, code, built = setup(elf, D, tablegen, blob, go=False, t1_jump=False)
    walk = len(emu.expected_setway(t0))
    before = world.read(BLOB_PA, len(blob)), world.read(PMEM_PA, 0x300)
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    interleave(t0, t1, lambda: False)
    check(t0.done and t1.done, "both cores returned")
    rc0, rc1 = t0.finish("rehearsal T0"), t1.finish("rehearsal T1")
    want = ["CR_MASKED", "CR_CHECKED", "CR_RALLIED", "CR_TRAMP_PREP", "CR_TTBR0_SW", "CR_TTBCR_SW", "CR_TLB1",
            "CR_PROBE", "CR_IDENT_READ", "CR_T1_STUB", "CR_TRAMP_IN", "CR_C_OFF", "CR_M_BACK", "CR_TRAMP_OUT",
            "CR_BACK", "CR_TTBCR_RS", "CR_TTBR0_RS", "CR_TLB2", "CR_T1_BACK", "CR_RELEASED", "CR_UNMASKED"]
    check(rc0 == 0 and world.get("crumb") == sum(D[name] for name in want),
          "T0 rc and breadcrumbs 0x%x (no COMMIT)" % world.get("crumb"))
    check(rc1 == 0 and world.get("t1_state") == D["T1_DONE"] and world.get("t1_exit_reason") == D["WAIT_CHANGED"],
          "T1 left the park because T0 released it")
    orig = emu.PROC_L1 | emu.TTBR_FLAGS
    check(t0.cp(2, 0, 0, 0) == orig and t0.cp(2, 0, 0, 2) == 1 and t0.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE,
          "TTBR0, TTBCR and SCTLR are the originals again")
    check(world.get("sctlr_before") == emu.SCTLR_DEVICE and world.get("sctlr_read_off") == emu.SCTLR_DEVICE & ~5 and
          world.get("sctlr_after") == emu.SCTLR_DEVICE, "SCTLR read inside had M = 0 and C = 0")
    check(world.get("probe_got") == emu.PROBE_MAGIC and world.get("probe_ident") == struct.unpack_from("<I", code, 0)[0],
          "probe through the full table and identity read")
    seen = []
    for name, count in collapse(mcr_names(t0)):
        if name in ("CSSELR", "DCCISW"):
            if not seen or seen[-1] != "walk":
                seen.append("walk")
        else:
            seen.append(name)
    check(seen == ["DCCMVAC", "ICIALLU", "BPIALL", "TTBR0", "TTBCR", "TLBIALL", "BPIALL", "SCTLR", "walk", "ICIALLU",
                   "BPIALL", "SCTLR", "TLBIALL", "BPIALL", "SCTLR", "walk", "TTBCR", "TTBR0", "TLBIALL", "BPIALL"],
          "register writes of the rehearsal: %s" % seen)
    sctlr = [e[2] for e in t0.events if e[0] == "mcr" and e[1] == "SCTLR"]
    check(sctlr == [emu.SCTLR_DEVICE & ~4, emu.SCTLR_DEVICE & ~5, emu.SCTLR_DEVICE],
          "SCTLR: C off, M off, then one write that turns both back on")
    csselr = [e[2] for e in t0.events if e[0] == "mcr" and e[1] == "CSSELR"]
    check(csselr and csselr[-1] == world.get("csselr_save") and t0.cp(0, 0, 2, 0) == world.get("csselr_save"),
          "CSSELR is put back after the walk")
    check(t0.blob_insns == 0 and t0.entry is None, "no instruction of the blob was executed")
    words = stage_words(world, D)
    want_words = {D[name]: D["OWS_BASE"] | D[name] for name in
                  ("OWS_CHECKED", "OWS_COPIED", "OWS_T1_READY", "OWS_LAST_C", "OWS_MASKED", "OWS_PARKED", "OWS_TABLE",
                   "OWS_T1_STUB", "OWS_T1_SEEN", "OWS_C_OFF")}
    check(words == want_words, "stage words of a rehearsal: CPU1's ce and cf, no COMMIT (cb), no MMU-off word (cd): %s"
          % " ".join("%02x" % i for i in sorted(words)))
    after = world.read(BLOB_PA, len(blob)), world.read(PMEM_PA, 0x300)
    check(before == after, "the blob and the first 0xC0 words of the trace page are untouched")
    check(not [e for e in t0.events if e[0] == "mem" and e[3] == "mc"], "nothing is accessed while the MMU is off")
    check(t0.stores == [(WORDS_VA + 4 * D[name], "MC") for name in ("OWS_MASKED", "OWS_PARKED", "OWS_TABLE", "OWS_T1_SEEN")] +
          [(WORDS_VA + 4 * D["OWS_C_OFF"], "Mc")], "CPU0's stage words of the rehearsal all go through the uncached mapping")
    check(not world.kpss_writes, "no KPSS write from the masked code")
    # --- CPU1's round trip: stub and back through the release word
    back = ["ICIALLU", "BPIALL", "SCTLR", "TTBCR", "TTBR0", "TLBIALL", "BPIALL"]
    check(t1_writes(t1) == ["clean"] + T1_PARK_WRITES + back,
          "CPU1 register writes: clean, table, cache off, walk, MMU off | stub's invalidate, both on, tables back: %s"
          % t1_writes(t1)[1:])
    check(sum(1 for n in mcr_names(t1) if n == "DCCISW") == walk, "CPU1's walk in trampoline 3 is DCCISW over every level")
    t1_sctlr = [e[2] for e in t1.events if e[0] == "mcr" and e[1] == "SCTLR"]
    check(t1_sctlr == [emu.SCTLR_DEVICE & ~4, emu.SCTLR_DEVICE & ~5, emu.SCTLR_DEVICE],
          "CPU1 SCTLR: C off, M off, then one write that turns both back on")
    check(t1.cp(2, 0, 0, 0) == orig and t1.cp(2, 0, 0, 2) == 1 and t1.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE and
          t1.cp(0, 0, 2, 0) == world.get("t1_csselr_save"), "CPU1's TTBR0, TTBCR, SCTLR and CSSELR are the originals again")
    check(world.get("t1_ttbr0_seen") == orig and world.get("t1_ttbr0_after") == orig and world.get("t1_ttbcr_seen") == 1 and
          world.get("t1_ttbcr_after") == 1 and world.get("t1_sctlr_before") == emu.SCTLR_DEVICE and
          world.get("t1_sctlr_after") == emu.SCTLR_DEVICE, "the argument block has CPU1's registers before and after")
    check(world.get("t1_crumb") == sum(D[n] for n in ("T1CR_TABLE", "T1CR_TRAMP_IN", "T1CR_M_BACK", "T1CR_BACK", "T1CR_RESTORED")) and
          world.get("t1_probe_ident") == struct.unpack_from("<I", world.code3, 0)[0], "CPU1's breadcrumbs and identity read")
    words = park_words(world, D)
    check(words["STATE"] == D["OWK_RELEASED"] and words["TAKEN"] == world.park_ret and words["RELEASE"] == world.park_ret and
          words["SCTLR"] == emu.SCTLR_DEVICE & ~5, "park page: RELEASED to trampoline 3's return address 0x%08x, SCTLR in "
          "the stub had M = 0 and C = 0" % world.park_ret)
    check(words["LOOPS"] == 1 and t1.wfes == 1 and t1.wakes == 1 and world.sevs == 1,
          "wfe mode: one look, one sleep, and CPU0's one sev woke it (looks=%d wfe=%d sev=%d)"
          % (words["LOOPS"], t1.wfes, world.sevs))
    check(world.get("park_seen") == D["OWK_PARKED"] and world.get("t1_back_seen") == D["T1_BACK"] and
          world.get("back_left") > 0, "CPU0 saw the stub's marker, then T1_BACK after the release")
    check(t1.stores == [(PMEM_PA + 4 * D["OWS_T1_STUB"], "mc")] and all(phase == "mc" for _, _, phase in t1.stub_accesses),
          "CPU1's stage word (ce) comes from the stub; every stub access is made with the MMU off")
    # --- the same in poll mode
    world, t0, t1, code, built = setup(elf, D, tablegen, blob, go=False, t1_jump=False, park_mode=D["OWK_MODE_POLL"])
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    interleave(t0, t1, lambda: False)
    rc0, rc1 = t0.finish("poll rehearsal T0"), t1.finish("poll rehearsal T1")
    words = park_words(world, D)
    check(t0.done and t1.done and rc0 == 0 and rc1 == 0 and words["STATE"] == D["OWK_RELEASED"] and
          words["TAKEN"] == world.park_ret and words["LOOPS"] > 1 and t1.wfes == 0,
          "poll mode: both return, the stub looked %d times and never executed wfe" % words["LOOPS"])


def test_protocol(elf, D, H, tablegen, blob):
    print("== handoff two-core protocol")
    # 1. T1 never started: T0 backs out, nothing switched.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=True, t1_jump=True, poll_iters=3000)
    t0.begin("crit_handoff")
    t0.step(3000000)
    rc = t0.finish("no T1")
    check(rc == D["CRIT_E_NOPARK"] and world.get("t0_cmd") == D["CMD_ABORT"], "no T1: rc = not parked, ABORT written")
    check("TTBR0" not in mcr_names(t0) and "SCTLR" not in mcr_names(t0) and t0.blob_insns == 0,
          "no T1: no table switch, no SCTLR write, no jump")
    check(D["OWS_PARKED"] not in stage_words(world, D) and D["OWS_MASKED"] in stage_words(world, D),
          "no T1: the trace stops at 'masked'")
    # 2. Wrong TTBR0: refused before GO; T1 (real mode) sees ABORT and returns without masking.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=True, t1_jump=True, exp_ttbr0=0x12345678)
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    interleave(t0, t1, lambda: False, limit=3000000)
    rc0, rc1 = t0.finish("wrong TTBR0 T0"), t1.finish("wrong TTBR0 T1")
    check(rc0 == D["CRIT_E_TTBR0"] and rc1 == D["CRIT_E_T1_ABORTED"] and world.get("t1_state") == D["T1_ABORTED"],
          "wrong TTBR0: T0 refuses, T1 aborted")
    check(not t1.ever_masked and not mcr_names(t1), "wrong TTBR0: T1 never masked and wrote no register")
    # 3. T1 in real mode has no cap: it outlives its (tiny) cap, reads only t0_cmd, and RELEASE frees it.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=False, t1_jump=True, t1_rel_iters=50)
    start_t1(world, t1, D)
    world.set("t0_cmd", D["CMD_GO"])
    emu.run_until(t1, lambda: world.get("t1_state") == D["T1_PARKED"], 3000000)
    check(world.get("t1_state") == D["T1_PARKED"], "real-mode T1 parks")
    t1.parked = True
    t1.step(400000)
    check(not t1.done and world.get("t1_state") == D["T1_PARKED"], "real-mode T1 is still parked far past its cap")
    polls = [access for access in t1.parked_accesses if access != ("r", emu.ARGS_PA + D["A_FLAGS"])]
    check(polls and set(polls) == {("r", emu.ARGS_PA + D["A_T0_CMD"])} and len(t1.parked_accesses) - len(polls) <= 1,
          "while parked T1 only reads t0_cmd (after one read of the flags) %s" % sorted(set(t1.parked_accesses)))
    world.set("t0_cmd", D["CMD_RELEASE"])
    t1.step(400000)
    rc1 = t1.finish("released T1")
    check(t1.done and rc1 == 0 and world.get("t1_state") == D["T1_DONE"] and
          world.get("t1_exit_reason") == D["WAIT_CHANGED"], "RELEASE before COMMIT frees it (T0 backed out)")
    # 4. The same with ABORT.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=False, t1_jump=True)
    start_t1(world, t1, D)
    world.set("t0_cmd", D["CMD_GO"])
    emu.run_until(t1, lambda: world.get("t1_state") == D["T1_PARKED"], 3000000)
    world.set("t0_cmd", D["CMD_ABORT"])
    t1.step(400000)
    t1.finish("aborted T1")
    check(t1.done and world.get("t1_state") == D["T1_DONE"], "ABORT after the park frees it too")
    # 5. Rehearsal T1 keeps its cap: T0 never releases.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=False, t1_jump=False, t1_rel_iters=500)
    start_t1(world, t1, D)
    world.set("t0_cmd", D["CMD_GO"])
    t1.step(3000000)
    rc1 = t1.finish("capped T1")
    check(t1.done and rc1 == 0 and world.get("t1_exit_reason") == D["WAIT_COUNT"],
          "rehearsal T1 leaves by its cap when T0 never releases")
    # 6. Real T1, rehearsal T0 (never done by the tool): T0 returns and releases; nobody jumps.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=False, t1_jump=True)
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    interleave(t0, t1, lambda: False)
    check(t0.done and t1.done and t0.finish("mixed T0") == 0 and t1.finish("mixed T1") == 0 and t0.blob_insns == 0,
          "the trampoline decides on the parameter block alone: no magic, no jump, both return")
    # 7. T1 on the wrong core.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=True, t1_jump=True, t1_expect_cpu=1, poll_iters=200000)
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    interleave(t0, t1, lambda: False, limit=6000000)
    rc0, rc1 = t0.finish("wrong core T0"), t1.finish("wrong core T1")
    check(rc0 == D["CRIT_E_NOPARK"] and rc1 == D["CRIT_E_WRONGCPU"] and t0.blob_insns == 0 and
          "SCTLR" not in mcr_names(t0), "T1 on the wrong core: T0 backs out, nothing switched")
    orig = emu.PROC_L1 | emu.TTBR_FLAGS

    def to_park_command(**fields):
        """Both cores up to the moment T0 has written CMD_PARK and T1 has not looked yet."""
        world, t0, t1, code, _ = setup(elf, D, tablegen, blob, **fields)
        start_t1(world, t1, D)
        t0.begin("crit_handoff")
        while world.get("t0_cmd") != D["CMD_PARK"] and not t0.done:
            t0.step(1)
            if world.get("t1_state") != D["T1_PARKED"]:
                t1.step(50)
        return world, t0, t1

    # 8. CPU1 does not show up in the stub in time: T0 backs out before COMMIT, in a real run too.
    world, t0, t1 = to_park_command(go=True, t1_jump=True, park_iters=300)
    check(world.get("t0_cmd") == D["CMD_PARK"] and world.get("t1_state") == D["T1_PARKED"], "8: T0 wrote CMD_PARK")
    t1.step(12)                    # CPU1 has read the word and is on its way
    t0.step(3000000)
    rc0 = t0.finish("late CPU1, T0")
    check(rc0 == D["CRIT_E_NOSTUB"] and world.get("t0_cmd") == D["CMD_ABORT"] and t0.blob_insns == 0 and
          "SCTLR" not in mcr_names(t0) and not world.get("crumb") & (D["CR_COMMIT"] | D["CR_T1_STUB"]),
          "8: no marker from the stub: rc = cpu1-not-in-stub, ABORT, no COMMIT, no SCTLR write, no jump")
    check(t0.cp(2, 0, 0, 0) == orig and t0.cp(2, 0, 0, 2) == 1, "8: T0's TTBR0/TTBCR are the originals again")
    check(world.r32(PARK_PA + D["OWK_RELEASE"]) == world.park_ret and world.sevs == 1 and
          D["OWS_T1_SEEN"] not in stage_words(world, D) and D["OWS_COMMIT"] not in stage_words(world, D),
          "8: T0 left the return address in the release word and executed sev; no cf, no cb stage word")
    t1.step(3000000)
    rc1 = t1.finish("late CPU1, T1")
    words = park_words(world, D)
    check(t1.done and rc1 == 0 and world.get("t1_state") == D["T1_DONE"] and words["STATE"] == D["OWK_RELEASED"] and
          words["LOOPS"] == 0 and t1.wfes == 0, "8: the late CPU1 reaches the stub, finds the release word and comes "
          "straight back (looks=%d)" % words["LOOPS"])
    check(t1.cp(2, 0, 0, 0) == orig and t1.cp(2, 0, 0, 2) == 1 and t1.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE,
          "8: CPU1's TTBR0, TTBCR and SCTLR are the originals again")
    # 9. CPU1's TTBR0 is not the expected one when it gets CMD_PARK: it does not switch; T0 backs out.
    world, t0, t1 = to_park_command(go=True, t1_jump=True, park_iters=300)
    world.set("exp_ttbr0", 0x12345678)
    t1.step(3000000)
    rc1 = t1.finish("bad table T1")
    check(t1.done and rc1 == D["CRIT_E_TTBR0"] and world.get("t1_state") == D["T1_BADTT"] and
          [n for n in mcr_names(t1) if n not in ("CSSELR", "DCCSW")] == [],
          "9: CPU1 with another TTBR0 writes no register and returns BADTT")
    world.set("exp_ttbr0", orig)
    t0.step(3000000)
    check(t0.finish("bad table T0") == D["CRIT_E_NOSTUB"] and t0.blob_insns == 0 and "SCTLR" not in mcr_names(t0),
          "9: T0 then backs out (cpu1-not-in-stub)")
    # 10. Rehearsal, CPU1 does not come back (here: it is not run): T0 reports it and does not hang.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=False, t1_jump=False, back_iters=2000)
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    interleave(t0, t1, lambda: world.get("crumb") & D["CR_T1_STUB"])
    check(t1.sleeping, "10: CPU1 is asleep in the stub")
    t0.step(40000000)
    rc0 = t0.finish("lost CPU1, T0")
    check(rc0 == D["CRIT_E_NOBACK"] and world.get("t0_cmd") == D["CMD_ABORT"] and
          not world.get("crumb") & (D["CR_T1_BACK"] | D["CR_RELEASED"]) and world.get("crumb") & D["CR_BACK"] and
          world.get("back_left") == 0 and world.get("t1_back_seen") == D["T1_PARKED"],
          "10: rc = cpu1-not-back after the cap, ABORT; T0's own round trip is complete")
    check(t0.cp(2, 0, 0, 0) == orig and t0.cp(2, 0, 0, 2) == 1 and t0.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE and not t0.masked(),
          "10: T0 is back in QNX's state, unmasked")
    t1.step(3000000)
    rc1 = t1.finish("lost CPU1, T1")
    check(t1.done and rc1 == 0 and world.get("t1_state") == D["T1_DONE"] and t1.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE,
          "10: when CPU1 does wake later (the event was latched) it comes back and returns")
    # 11. Poll mode with the stub's own cap (rehearsal only): T0 never releases, CPU1 leaves by itself.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=False, t1_jump=False, park_mode=D["OWK_MODE_POLL"],
                                   park_cap=50, t1_rel_iters=500)
    start_t1(world, t1, D)
    world.set("t0_cmd", D["CMD_GO"])
    emu.run_until(t1, lambda: world.get("t1_state") == D["T1_PARKED"], 3000000)
    world.set("t0_cmd", D["CMD_PARK"])
    t1.step(3000000)
    rc1 = t1.finish("capped stub T1")
    words = park_words(world, D)
    check(t1.done and rc1 == 0 and words["STATE"] == D["OWK_CAPPED"] and words["LOOPS"] == 50 and
          words["TAKEN"] == world.park_ret and words["RELEASE"] == 0 and world.get("t1_exit_reason") == D["WAIT_COUNT"],
          "11: the stub's cap sends CPU1 back after %d looks (state LEFT-BY-CAP), then T1's own cap ends the wait"
          % words["LOOPS"])
    check(t1.cp(2, 0, 0, 0) == orig and t1.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE, "11: CPU1's registers are the originals again")
    # 12. A cap without an address (never written by the tool) does not leave the stub.
    world, t0, t1, code, _ = setup(elf, D, tablegen, blob, go=True, t1_jump=True, park_mode=D["OWK_MODE_POLL"])
    world.w32(PARK_PA + D["OWK_CAP"], 5)
    start_t1(world, t1, D)
    world.set("t0_cmd", D["CMD_GO"])
    emu.run_until(t1, lambda: world.get("t1_state") == D["T1_PARKED"], 3000000)
    world.set("t0_cmd", D["CMD_PARK"])
    t1.step(300000)
    words = park_words(world, D)
    check(not t1.done and words["STATE"] == D["OWK_PARKED"] and words["LOOPS"] > 5 and t1.phase() == "mc" and
          not t1.violations, "12: cap 5 with address 0: still in the stub after %d looks" % words["LOOPS"])


def test_segments(elf, D, O, H, tablegen, bundle):
    """The loader's part of a kernel boot, as cmd_handoff lays it out: each segment's bytes on pages of
    their own behind the blob's memory, their addresses in the runtime area at +0x184. The payload then
    copies them and jumps; the "kernel" of hosttest/mkfake.py stores r0, r1, r2 and a marker."""
    print("== handoff real run with segments: trampoline -> payload -> relocation -> entry of the segment")
    blob_len = struct.unpack_from("<I", bundle, O["OWH_O_FILE_SIZE"])[0]
    blob = bytearray(bundle[:blob_len])
    mem, count = struct.unpack_from("<I", blob, O["OWH_O_MEM_SIZE"])[0], struct.unpack_from("<I", blob, O["OWH_O_NSEG"])[0]
    entry, r0, r1, r2 = struct.unpack_from("<4I", blob, O["OWH_O_ENTRY_PA"])
    segs, sources, at, file_at = [], [], BLOB_PA + mem, blob_len
    for i in range(count):
        dst, length, checksum = struct.unpack_from("<3I", blob, O["OWH_O_SEG"] + O["OWH_SEG_SIZE"] * i)
        padded = (length + 3) & ~3
        segs.append((dst, length, bundle[file_at:file_at + length]))
        sources.append(at)
        struct.pack_into("<I", blob, O["OWH_O_RT_SEG_SRC"] + 4 * i, at)
        at += (padded + 0xFFF) & ~0xFFF
        file_at += padded
    check(count == 2 and file_at == len(bundle) and at <= HIGH_PA + HIGH_LEN, "the bundle is the blob and %d segments" % count)
    struct.pack_into("<I", blob, O["OWH_O_RT_MAGIC"], O["OWH_RT_MAGIC"])
    world, t0, t1, code, built = setup(elf, D, tablegen, bytes(blob), go=True, t1_jump=True)
    for pa, (dst, length, data) in zip(sources, segs):
        world.write(pa, data)
        t0.allow += [(pa, pa + length + 3), (dst, dst + length + 3)]
        check(not world.read(dst, length).strip(b"\0"), "destination 0x%08x is empty before the run" % dst)
    t0.kernel = (entry, entry + 0x400)
    start_t1(world, t1, D)
    t0.begin("crit_handoff")
    reached = interleave(t0, t1, lambda: world.r32(KERNEL_MARK + 12) == 0xF000)
    check(reached, "the segment at the entry ran and stored its marker")
    check(t0.fault is None and not t0.violations, "T0: no fault, no violation %s %s" % (t0.fault, t0.violations[:3]))
    check(t1.fault is None and not t1.violations, "T1: no fault, no violation %s %s" % (t1.fault, t1.violations[:3]))
    for (dst, length, data), pa in zip(segs, sources):
        got = bytearray(world.read(dst, length))
        if dst <= KERNEL_MARK < dst + length:      # the four words the fake kernel itself stored
            got[KERNEL_MARK - dst:KERNEL_MARK - dst + 16] = data[KERNEL_MARK - dst:KERNEL_MARK - dst + 16]
        check(bytes(got) == data, "segment at 0x%08x: the destination holds the bundle's %d bytes" % (dst, length))
        check(world.read(pa, length) == data, "its source at 0x%08x is unchanged" % pa)
    state = t0.kernel_entry or dict(pc=0, sctlr=5, cpsr=0, r=[1, 0, 0])
    check(state["pc"] == entry and state["r"] == [r0, r1, r2] and (r0, r1, r2) == (0, 4960, 0x90000100),
          "entered at 0x%08x with r0=%d r1=%d r2=0x%08x" % (state["pc"], state["r"][0], state["r"][1], state["r"][2]))
    check(state["sctlr"] & 5 == 0, "SCTLR.M = 0 and SCTLR.C = 0 at the entry (0x%08x)" % state["sctlr"])
    check(state["cpsr"] & 0x1F == 0x13 and state["cpsr"] & 0xC0 == 0xC0 and not state["cpsr"] & 0x20,
          "entry CPSR: SVC mode, I and F masked, ARM state (0x%08x)" % state["cpsr"])
    check([world.r32(KERNEL_MARK + 4 * i) for i in range(3)] == [r0, r1, r2], "the kernel saw the three registers")
    for name in ("ST_RELOC_CHECK", "ST_RELOC_COPY", "ST_RELOC_OK", "ST_JUMP"):
        check(world.r32(PMEM_PA + 4 * H[name]) == H["PAYLOAD_CODE"] | H[name], "payload stage %s is in the word page" % name)
    check(world.r32(PMEM_PA + 4 * H["ST_E_RELOC"]) == 0 and world.r32(PMEM_PA + 4 * H["ST_E_VERIFY"]) == 0,
          "no relocation error stage")
    words = stage_words(world, D)
    check(sorted(words) == sorted(D[name] for name in ("OWS_CHECKED", "OWS_COPIED", "OWS_T1_READY", "OWS_LAST_C", "OWS_MASKED",
                                                       "OWS_PARKED", "OWS_TABLE", "OWS_T1_STUB", "OWS_T1_SEEN", "OWS_COMMIT",
                                                       "OWS_C_OFF", "OWS_M_OFF")),
          "loader stage words c0..cf are still there")
    check(world.get("t0_cmd") == D["CMD_COMMIT"], "T0 said COMMIT")
    stub_state(world, t1, D, "segments", 1)
    stub = world.read(PARK_PA, len(world.stub))
    check(stub == world.stub and not any(dst <= PARK_PA < dst + length + 0x1000 for dst, length, _ in segs),
          "the stub's code is untouched by the relocation; no destination is near the park page")


def main():
    image, crit_h, handoff_h, tablegen, payload, blob_path = sys.argv[1:7]
    profile = parse(sys.argv[8])
    elf, D, O, H = emu.Elf(image), parse(crit_h), parse(handoff_h, profile), parse(payload)
    blob = open(blob_path, "rb").read()
    test_constants(D, O, H)
    check(O["OWH_KPSS_BASE"] == profile["DEV_KPSS_BASE"] and O["OWM_TAIL_FIRST"] == profile["DEV_PMEM_TAIL_FIRST"] and
          O["OWM_TAIL_LAST"] == profile["DEV_PMEM_TAIL_LAST"], "timer block and preserved-memory tail come from the device profile")
    test_real(elf, D, H, tablegen, blob)
    test_rehearsal(elf, D, H, tablegen, blob)
    test_protocol(elf, D, H, tablegen, blob)
    if len(sys.argv) > 7:
        test_segments(elf, D, O, H, tablegen, open(sys.argv[7], "rb").read())
    print("handofftest: %d checks passed, %d failed" % (emu.passed, len(emu.failures)))
    for text in emu.failures[:40]:
        print("FAILED: " + text)
    sys.exit(1 if emu.failures else 0)


if __name__ == "__main__":
    main()
