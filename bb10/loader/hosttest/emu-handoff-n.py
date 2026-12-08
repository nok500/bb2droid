#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""handoff_n, T0's side of the handoff for more than two cores, under the Unicorn CPU emulator.

    emu-handoff-n.py <out/<device>/handoff-loader> <loader-crit.h> <tabletest binary> [seeds]

The image must be a build for more than two cores (DEV_CPUS > 2, the Passport's). The machine is
handofftest.py's (see there for what it models and what it cannot), with four cores: CPU0 runs
handoff_n on the main argument block; CPU1, CPU2 and CPU3 each run handoff_t1, unchanged, on an
argument block of their own, which names their own trampoline parameter block (OW_PARAM_OFFSET +
n * OW_PARAM_STRIDE) and their own slot in the park page (OWK_SLOT_n), where a copy of the stub
waits with its words. That is the layout handoff-loader.c makes on such a phone.

What it checks: in a rehearsal every core goes to its own stub with the MMU and the data cache
off, touching only its own slot's words, and comes back on one `sev`; in a real run CPU0 enters
the blob only after every slot shows its marker, every block holds COMMIT, and each core sleeps
in its own stub, where its own release word (and nothing else) frees it; a core that does not
reach its stub, does not park, is on the wrong core or does not come back ends the run with
ABORT in every block, every release word written, A_SEC_FAILED naming it, CPU0 back on QNX's
tables, and no jump. Every emulated core reports MPIDR 0x80000000.
"""
import importlib.util
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
_spec = importlib.util.spec_from_file_location("handofftest", os.path.join(HERE, "handofftest.py"))
ho = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ho)
emu = ho.emu
check = emu.check

CORES = 4
SEC_OFFSET = 0x400          # the other cores' blocks, behind the main block in the argument page
NONE = 0xFFFFFFFF


class World(ho.World):
    cores = CORES

    def __init__(self, elf, defs):
        super().__init__(elf, defs)
        for i in range(2, CORES):
            self.map_page(emu.STACK_VA + 0x1000 * i, emu.STACK_PA + 0x1000 * i)

    def sec_pa(self, i):
        return emu.ARGS_PA + SEC_OFFSET + i * self.defs["A_SIZE"]

    def sset(self, i, name, value):
        self.w32(self.sec_pa(i) + self.defs["A_" + name.upper()], value)

    def sget(self, i, name):
        return self.r32(self.sec_pa(i) + self.defs["A_" + name.upper()])


def slots(D):
    return [D["OWK_SLOT_1"], D["OWK_SLOT_2"], D["OWK_SLOT_3"]]


def blob_loop():
    """A blob that is a branch to itself: the payload's own code is bb10/payload's to test, and a
    Passport payload reaches pages this machine does not have. Its word 0x18 (never executed) is the
    memory size the core model reads."""
    blob = bytearray(struct.pack("<I", 0xEAFFFFFE) * 0x40)
    struct.pack_into("<I", blob, 0x18, len(blob))
    return bytes(blob)


def setup(elf, D, tablegen, go, jump, count=3, park_mode=None, park_cap=0, sec=None, **override):
    """The world as cmd_handoff leaves it right before the masked section on a four-core phone.
    Returns world, T0 and the three other cores (not started)."""
    ho.World, saved = World, ho.World
    try:
        world, t0, t1, code, built = ho.setup(elf, D, tablegen, blob_loop(), go, jump, park_mode=park_mode,
                                               park_cap=park_cap, **override)
    finally:
        ho.World = saved
    param0 = ho.TRAMP_PA + D["OW_PARAM_OFFSET"]
    mem = len(blob_loop())
    others = [t1] + [ho.Cpu(world, i, len(code), mem) for i in range(2, CORES)]
    stub = world.stub
    for i, cpu in enumerate(others):
        slot = ho.PARK_PA + slots(D)[i]
        if i > 0:              # slot 1 is the page's start, which ho.setup wrote
            world.write(slot, stub)
            for name in ("OWK_MAGIC", "OWK_MODE", "OWK_DELAY", "OWK_CAP", "OWK_CAP_ADDR", "OWK_WORDS_PA"):
                world.w32(slot + D[name], world.r32(ho.PARK_PA + D[name]))
        param = param0 + (i + 1) * D["OW_PARAM_STRIDE"]
        for name in ("OWP_WORDS_VA", "OWP_WORDS_PA", "OWP_BLOB", "OWP_GO"):
            world.w32(param + D[name], world.r32(param0 + D[name]))
        world.w32(param + D["OWP_PARK_PA"], slot)
        block = dict(t1_expect_cpu=0, flags=world.get("flags"), t1_go_iters=40000000, t1_rel_iters=40000000,
                     exp_ttbr0=world.get("exp_ttbr0"), exp_ttbcr=world.get("exp_ttbcr"),
                     new_ttbr0=world.get("new_ttbr0"), tramp3_entry=world.get("tramp3_entry"),
                     ow_param=param, park_va=ho.PARK_VA + slots(D)[i], park_ret=world.park_ret)
        block.update((sec or {}).get(i, {}))
        for name, value in block.items():
            world.sset(i, name, value)
        cpu.slot_pa = slot
        cpu.park = (slot, slot + D["OWK_CODE_MAX"])
        cpu.params = [param]
        cpu.arg_blocks = [(world.sec_pa(i), world.sec_pa(i) + D["A_SIZE"])]
        cpu.stacks = (emu.STACK_PA, emu.STACK_PA + 0x1000 * CORES)
    world.set("sec_base", emu.ARGS_VA + SEC_OFFSET)
    world.set("sec_count", count)
    t0.t0_slots = [ho.PARK_PA + s for s in slots(D)]
    t0.arg_blocks = [(emu.ARGS_PA, emu.ARGS_PA + D["A_SIZE"]),
                     (world.sec_pa(0), world.sec_pa(CORES - 1))]
    t0.stacks = (emu.STACK_PA, emu.STACK_PA + 0x1000 * CORES)
    return world, t0, others


def start(world, others, D, which=range(3)):
    for i in which:
        others[i].begin("crit_handoff_t1", emu.ARGS_VA + SEC_OFFSET + i * D["A_SIZE"])
        check(emu.run_until(others[i], lambda i=i: world.sget(i, "t1_state") == D["T1_READY"], 2000),
              "core %d reports READY" % (i + 1))


def run(cpus, stop, limit=60000000, chunk=3000, skip=()):
    steps = 0
    while not stop() and steps < limit and not all(c.done for i, c in enumerate(cpus) if i not in skip):
        for i, cpu in enumerate(cpus):
            if i not in skip:
                cpu.step(chunk)
        steps += chunk * len(cpus)
    return stop()


def slot_words(world, D, i):
    return {name: world.r32(ho.PARK_PA + slots(D)[i] + D["OWK_" + name]) for name in
            ("MAGIC", "RELEASE", "STATE", "LOOPS", "TAKEN", "SCTLR")}


def test_rehearsal(elf, D, tablegen, mode):
    tag = "rehearsal/%s" % ("poll" if mode == D["OWK_MODE_POLL"] else "wfe")
    print("== handoff_n " + tag)
    # caps a core that answers stays far inside, and that end a wait for one that does not
    world, t0, others = setup(elf, D, tablegen, go=False, jump=False, park_mode=mode, park_iters=200000,
                              back_iters=200000)
    orig = emu.PROC_L1 | emu.TTBR_FLAGS
    start(world, others, D)
    t0.begin("crit_handoff_n")
    run([t0] + others, lambda: False, limit=16000000)   # far more than a round trip takes
    rc0 = t0.finish(tag + " T0")
    rcs = [c.finish("%s core %d" % (tag, i + 1)) for i, c in enumerate(others)]
    check(t0.done and all(c.done for c in others) and rc0 == 0 and rcs == [0, 0, 0],
          tag + ": every core returns OK (%d, %s)" % (rc0, rcs))
    want = ["CR_MASKED", "CR_CHECKED", "CR_RALLIED", "CR_TRAMP_PREP", "CR_TTBR0_SW", "CR_TTBCR_SW", "CR_TLB1",
            "CR_PROBE", "CR_IDENT_READ", "CR_T1_STUB", "CR_TRAMP_IN", "CR_C_OFF", "CR_M_BACK", "CR_TRAMP_OUT",
            "CR_BACK", "CR_TTBCR_RS", "CR_TTBR0_RS", "CR_TLB2", "CR_T1_BACK", "CR_RELEASED", "CR_UNMASKED"]
    check(world.get("crumb") == sum(D[n] for n in want) and world.get("sec_failed") == NONE,
          tag + ": T0's breadcrumbs are a whole rehearsal (0x%x), no core failed" % world.get("crumb"))
    check(t0.cp(2, 0, 0, 0) == orig and t0.cp(2, 0, 0, 2) == 1 and t0.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE and
          t0.blob_insns == 0, tag + ": CPU0's tables and SCTLR are the originals again, no jump")
    for i, cpu in enumerate(others):
        words = slot_words(world, D, i)
        label = "%s core %d" % (tag, i + 1)
        check(world.sget(i, "t1_state") == D["T1_DONE"] and world.sget(i, "t1_exit_reason") == D["WAIT_CHANGED"] and
              world.sget(i, "t0_cmd") == D["CMD_RELEASE"], label + ": left the park because T0 released it")
        check(words["STATE"] == D["OWK_RELEASED"] and words["TAKEN"] == world.park_ret and
              words["RELEASE"] == world.park_ret and words["SCTLR"] == emu.SCTLR_DEVICE & ~5 and words["LOOPS"] >= 1,
              label + ": its own slot says RELEASED to trampoline 3's return, SCTLR in the stub had M = C = 0")
        check(world.sget(i, "park_seen") == D["OWK_PARKED"] and world.sget(i, "t1_back_seen") == D["T1_BACK"],
              label + ": T0 saw its marker, then T1_BACK")
        check(world.sget(i, "t1_crumb") == sum(D[n] for n in ("T1CR_TABLE", "T1CR_TRAMP_IN", "T1CR_M_BACK", "T1CR_BACK",
                                                              "T1CR_RESTORED")),
              label + ": its breadcrumbs are a whole round trip")
        check(cpu.cp(2, 0, 0, 0) == orig and cpu.cp(2, 0, 0, 2) == 1 and cpu.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE,
              label + ": its TTBR0, TTBCR and SCTLR are the originals again")
        check(cpu.stub_insns > 0 and all(phase == "mc" for _, _, phase in cpu.stub_accesses),
              label + ": it ran its own stub with the MMU off")
        if mode == D["OWK_MODE_WFE"]:
            check(cpu.wfes == 1 and cpu.wakes == 1, label + ": one sleep, woken once (wfe=%d)" % cpu.wfes)
        else:
            check(cpu.wfes == 0 and words["LOOPS"] > 1, label + ": poll mode, looked %d times" % words["LOOPS"])
    if mode == D["OWK_MODE_WFE"]:
        check(world.sevs == 1, tag + ": CPU0's one sev woke all three")
    check(not [e for e in t0.events if e[0] == "mem" and e[3] == "mc"], tag + ": CPU0 touches nothing with the MMU off")


def test_real(elf, D, tablegen):
    tag = "real run"
    print("== handoff_n " + tag)
    world, t0, others = setup(elf, D, tablegen, go=True, jump=True)
    start(world, others, D)
    t0.begin("crit_handoff_n")
    reached = run([t0] + others, lambda: t0.entry is not None)
    check(reached and t0.entry["pc"] == ho.BLOB_PA and t0.entry["sctlr"] & 5 == 0,
          tag + ": CPU0 entered the blob with the MMU and the data cache off")
    check(t0.fault is None and not t0.violations, tag + ": CPU0 no fault, no violation %s" % t0.violations[:3])
    check(world.get("crumb") & D["CR_COMMIT"] and world.get("crumb") & D["CR_T1_STUB"] and
          world.get("sec_failed") == NONE, tag + ": CPU0 committed after it saw every marker")
    for i, cpu in enumerate(others):
        label = "%s core %d" % (tag, i + 1)
        words = slot_words(world, D, i)
        pc = cpu.uc.reg_read(ho.UC_ARM_REG_PC)
        check(world.sget(i, "t0_cmd") == D["CMD_COMMIT"] and world.sget(i, "park_seen") == D["OWK_PARKED"],
              label + ": its block holds COMMIT and T0 saw its marker")
        check(cpu.sleeping and cpu.park[0] <= pc < cpu.park[1] and cpu.phase() == "mc" and cpu.masked(),
              label + ": asleep at the wfe of its own stub, MMU and data cache off, masked")
        check(words["STATE"] == D["OWK_PARKED"] and words["RELEASE"] == 0 and words["LOOPS"] == 1,
              label + ": its slot says PARKED, release word 0")
        check(cpu.fault is None and not cpu.violations, label + ": no fault, no violation %s" % cpu.violations[:3])
        check(cpu.stores == [(ho.PMEM_PA + 4 * D["OWS_T1_STUB"], "mc")], label + ": one stage word, from its stub")
    # what a Linux kernel does: the entry into CPU2's release word, then sev; only CPU2 leaves
    target = ho.DST_REGIONS[0][0] + 0x800
    world.w32(target, 0xEAFFFFFE)
    for cpu in others:
        cpu.kernel = (target, target + 4)
    world.w32(ho.PARK_PA + slots(D)[1] + D["OWK_RELEASE"], target)
    world.event = [True] * CORES
    for cpu in others:
        cpu.step(20000)
    check(others[1].kernel_entry is not None and others[1].kernel_entry["pc"] == target and not others[1].sleeping,
          tag + ": CPU2's release word and an event send CPU2, and only CPU2, to the address")
    check(others[0].sleeping and others[2].sleeping and others[0].kernel_entry is None and others[2].kernel_entry is None
          and slot_words(world, D, 0)["LOOPS"] == 2 and slot_words(world, D, 2)["LOOPS"] == 2,
          tag + ": CPU1 and CPU3 looked once more at their own release word and went back to sleep")
    check(others[1].uc.reg_read(ho.UC_ARM_REG_R0 + 7) == ho.PARK_PA + slots(D)[1],
          tag + ": r7 holds CPU2's slot there")


def test_failures(elf, D, tablegen):
    print("== handoff_n failures")
    orig = emu.PROC_L1 | emu.TTBR_FLAGS

    def all_abort(world):
        return all(world.sget(i, "t0_cmd") == D["CMD_ABORT"] for i in range(3))

    # 1. CPU3 does not reach its stub in time (it is not run after CMD_PARK): T0 backs out, real run too
    world, t0, others = setup(elf, D, tablegen, go=True, jump=True, park_iters=400)
    start(world, others, D)
    t0.begin("crit_handoff_n")
    while world.sget(2, "t0_cmd") != D["CMD_PARK"] and not t0.done:   # T0 up to its CMD_PARK
        t0.step(1)
        for c in others:
            if c.world.sget(others.index(c), "t1_state") != D["T1_PARKED"]:
                c.step(50)
    run([others[0], others[1]], lambda: all(slot_words(world, D, i)["STATE"] == D["OWK_PARKED"] for i in (0, 1)))
    t0.step(3000000)                                                   # CPU3 never runs: its slot stays empty
    rc0 = t0.finish("1 T0")
    check(rc0 == D["CRIT_E_NOSTUB"] and world.get("sec_failed") == 2 and all_abort(world) and t0.blob_insns == 0 and
          not world.get("crumb") & D["CR_COMMIT"] and "SCTLR" not in ho.mcr_names(t0),
          "1: no marker from CPU3: not in stub, sec_failed=2, ABORT everywhere, no COMMIT, no jump")
    check(all(world.r32(ho.PARK_PA + s + D["OWK_RELEASE"]) == world.park_ret for s in slots(D)) and world.sevs == 1,
          "1: every slot's release word holds the return address, one sev")
    check(t0.cp(2, 0, 0, 0) == orig and t0.cp(2, 0, 0, 2) == 1 and not t0.masked(), "1: CPU0 is back on QNX's tables")
    run(others, lambda: all(c.done for c in others))
    rcs = [c.finish("1 core %d" % (i + 1)) for i, c in enumerate(others)]
    check(rcs == [0, 0, 0] and all(world.sget(i, "t1_state") == D["T1_DONE"] for i in range(3)) and
          slot_words(world, D, 2)["LOOPS"] == 0 and all(c.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE for c in others),
          "1: every core comes back; late CPU3 finds its release word at once (looks=%d)" % slot_words(world, D, 2)["LOOPS"])
    # 2. CPU2 on the wrong core: T0 backs out before any table switch
    world, t0, others = setup(elf, D, tablegen, go=True, jump=True, poll_iters=200000, sec={1: dict(t1_expect_cpu=1)})
    start(world, others, D)
    t0.begin("crit_handoff_n")
    run([t0] + others, lambda: False, limit=12000000)
    rc0 = t0.finish("2 T0")
    rcs = [c.finish("2 core %d" % (i + 1)) for i, c in enumerate(others)]
    check(rc0 == D["CRIT_E_NOPARK"] and world.get("sec_failed") == 1 and rcs[1] == D["CRIT_E_WRONGCPU"] and
          all_abort(world) and "TTBR0" not in ho.mcr_names(t0) and t0.blob_insns == 0,
          "2: CPU2 on the wrong core: not parked, sec_failed=1, ABORT everywhere, no table switch")
    check(all(not c.masked() for c in [t0] + others) and all(not ho.mcr_names(c) or "TTBR0" not in ho.mcr_names(c)
                                                              for c in others),
          "2: every core ends unmasked; none switched its table")
    # 3. Rehearsal, CPU3 does not come back (not run after the release): T0 reports it and returns
    world, t0, others = setup(elf, D, tablegen, go=False, jump=False, back_iters=20000)
    start(world, others, D)
    t0.begin("crit_handoff_n")
    run([t0] + others, lambda: world.get("crumb") & D["CR_T1_STUB"])
    run([t0, others[0], others[1]], lambda: t0.done)
    rc0 = t0.finish("3 T0")
    check(rc0 == D["CRIT_E_NOBACK"] and world.get("sec_failed") == 2 and all_abort(world) and
          world.get("crumb") & D["CR_BACK"] and not world.get("crumb") & D["CR_RELEASED"] and
          t0.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE and not t0.masked(),
          "3: CPU3 not back: rc = not back, sec_failed=2, ABORT everywhere, CPU0 back in QNX's state")
    run(others, lambda: all(c.done for c in others))
    rcs = [c.finish("3 core %d" % (i + 1)) for i, c in enumerate(others)]
    check(rcs == [0, 0, 0] and all(c.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE for c in others),
          "3: when CPU3 does wake (the event was latched) it comes back and returns, as do the others")
    # 4. A count of 0: refused before anything, no block written
    world, t0, others = setup(elf, D, tablegen, go=True, jump=True, count=0)
    rc0 = t0.run("crit_handoff_n")
    check(rc0 == D["CRIT_E_NOPARK"] and all(world.sget(i, "t0_cmd") == 0 for i in range(3)) and
          "TTBR0" not in ho.mcr_names(t0), "4: a count of 0 is refused, no block written, no table switch")
    # 5. A count of 1: the rehearsal runs with CPU1 alone and leaves the other blocks and slots alone
    world, t0, others = setup(elf, D, tablegen, go=False, jump=False, count=1)
    start(world, others, D, which=[0])
    t0.begin("crit_handoff_n")
    run([t0, others[0]], lambda: False)
    rc0, rc1 = t0.finish("5 T0"), others[0].finish("5 core 1")
    check(rc0 == 0 and rc1 == 0 and slot_words(world, D, 0)["STATE"] == D["OWK_RELEASED"] and
          slot_words(world, D, 1)["RELEASE"] == 0 and world.sget(1, "t0_cmd") == 0,
          "5: count 1: CPU1's round trip; CPU2's block and slot untouched")


def test_random(elf, D, tablegen, seeds):
    print("== handoff_n random schedules (rehearsal)")
    outcomes = {}
    for seed in range(seeds):
        rng = random.Random(seed)
        world, t0, others = setup(elf, D, tablegen, go=False, jump=False,
                                  park_mode=rng.choice([D["OWK_MODE_WFE"], D["OWK_MODE_POLL"]]),
                                  poll_iters=rng.choice([300, 200000, 200000, 200000]),
                                  park_iters=rng.choice([300, 200000, 200000, 200000]),
                                  back_iters=rng.choice([300, 200000, 200000, 200000]))
        start(world, others, D)
        t0.begin("crit_handoff_n")
        cpus = [t0] + others
        guard = 0
        while not all(c.done for c in cpus) and guard < 200000:
            guard += 1
            cpus[rng.randrange(4)].step(rng.choice([1, 30, 500, 3000]))
        rc0 = t0.finish("seed %d T0" % seed)
        for i, c in enumerate(others):
            c.finish("seed %d core %d" % (seed, i + 1))
        check(guard < 200000, "seed %d: every core returns" % seed)
        check(not any(c.masked() for c in cpus) and all(c.cp(1, 0, 0, 0) == emu.SCTLR_DEVICE for c in cpus),
              "seed %d: every core ends unmasked with its MMU and cache on" % seed)
        if rc0 == 0:
            check(world.get("sec_failed") == NONE and
                  all(slot_words(world, D, i)["STATE"] == D["OWK_RELEASED"] for i in range(3)),
                  "seed %d: T0 OK implies every core went to its stub and came back" % seed)
        else:
            check(world.get("sec_failed") < 3 and all(world.sget(i, "t0_cmd") == D["CMD_ABORT"] for i in range(3)),
                  "seed %d: a failure names a core and aborts every block" % seed)
        outcomes[rc0] = outcomes.get(rc0, 0) + 1
    print("  outcomes: %s" % sorted(outcomes.items()))
    check(len(outcomes) >= 2 and 0 in outcomes, "the random schedules reached more than one outcome, OK among them")


def main():
    image, header, tablegen = sys.argv[1:4]
    seeds = int(sys.argv[4]) if len(sys.argv) > 4 else 20
    elf, D = emu.Elf(image), ho.parse(header)
    if "crit_handoff_n_real" not in elf.symbols:
        print("emu-handoff-n: %s has no handoff_n (a build for two cores?)" % image)
        sys.exit(1)
    test_rehearsal(elf, D, tablegen, D["OWK_MODE_WFE"])
    test_rehearsal(elf, D, tablegen, D["OWK_MODE_POLL"])
    test_real(elf, D, tablegen)
    test_failures(elf, D, tablegen)
    test_random(elf, D, tablegen, seeds)
    print("emu-handoff-n: %d checks passed, %d failed" % (emu.passed, len(emu.failures)))
    for text in emu.failures[:40]:
        print("FAILED: " + text)
    sys.exit(1 if emu.failures else 0)


if __name__ == "__main__":
    main()
