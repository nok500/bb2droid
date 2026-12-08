#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Runs rally_n, T0's side of the rally for more than two cores, under the Unicorn CPU emulator.

    emu-rally-n.py <out/<device>/handoff-loader> <loader-crit.h> [seed-count]

The image must be a build for more than two cores (DEV_CPUS > 2, the Passport's). The machine is
emu.py's: the real machine code of the masked sections on emulated ARMv7-A cores sharing one RAM,
in SYS mode with QNX-like tables. Here there are four cores: CPU0 runs rally_n on the main
argument block, and each other core runs rally_t1, unchanged, on an argument block of its own,
the blocks one behind the other (A_SEC_BASE, A_SEC_COUNT) as handoff-loader.c lays them out.

What it checks: every block gets GO, then T0 waits for each core to park, block by block; every
core is masked at the same time during the hold; RELEASE reaches every block; a core that does
not park (never runs, runs late, runs on the wrong core) makes T0 write ABORT into every block,
and A_SEC_FAILED says which; T0 writes no block past A_SEC_COUNT and touches nothing but the
blocks; a T0 that never releases leaves every other core to its own cap. As in emu.py, every
emulated core reports MPIDR 0x80000000, so each is told to expect core 0, and timing means
nothing.
"""
import importlib.util
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("emu", os.path.join(HERE, "emu.py"))
emu = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(emu)

SEC_OFFSET = 0x400        # the other cores' blocks, behind the main block in the argument page
CORES = 4                 # CPU0 and three others
check = emu.check


class World(emu.World):
    """emu.World with a stack page for each of four cores."""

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


class Cpu(emu.Cpu):
    """emu.Cpu that may touch the main block and the three blocks behind it, and its own stack."""

    def on_mem(self, uc, access, address, size, value, user):
        world, size_a = self.world, self.world.defs["A_SIZE"]
        pa = world.to_pa(address)
        if emu.ARGS_PA <= pa < emu.ARGS_PA + size_a:
            return
        if emu.ARGS_PA + SEC_OFFSET <= pa < emu.ARGS_PA + SEC_OFFSET + (CORES - 1) * size_a:
            return
        if emu.TIMER_PA <= pa < emu.TIMER_PA + 0x1000 or emu.STACK_PA <= pa < emu.STACK_PA + 0x2000:
            return super().on_mem(uc, access, address, size, value, user)
        if emu.STACK_PA + 0x2000 <= pa < emu.STACK_PA + 0x1000 * CORES:
            if self.masked():
                self.violations.append("stack access while masked: 0x%08x" % address)
            return
        self.violations.append("access outside the argument blocks/timer/stack: 0x%08x" % address)


def setup(elf, defs, dry, count=CORES - 1, sec=None, **fields):
    """World, T0 and the other cores. sec: per-block fields, {index: {name: value}}."""
    world = World(elf, defs)
    cpus = [Cpu(world, i, dry) for i in range(CORES)]
    base = dict(expect_cpu=0, timer_va=0, hold_iters=600, hold_ticks=0xFFFFFFFF, poll_iters=3000,
                sec_base=emu.ARGS_VA + SEC_OFFSET, sec_count=count)
    base.update(fields)
    world.clear_args(**base)
    for i in range(CORES - 1):
        block = dict(t1_expect_cpu=0, t1_go_iters=200000, t1_rel_iters=200000)
        block.update((sec or {}).get(i, {}))
        for name, value in block.items():
            world.sset(i, name, value)
    return world, cpus[0], cpus[1:]


def ready(world, others, D, which=None):
    for i, cpu in enumerate(others):
        if which is None or i in which:
            cpu.begin("crit_rally_t1", emu.ARGS_VA + SEC_OFFSET + i * D["A_SIZE"])
            check(emu.run_until(cpu, lambda i=i: world.sget(i, "t1_state") == D["T1_READY"]),
                  "core %d reaches READY" % (i + 1))


def test(elf, defs, dry, seeds):
    tag = "rally_n/%s" % ("dry" if dry else "real")
    print("== " + tag)
    D = defs
    NONE = 0xFFFFFFFF

    # 1. the ordinary run: GO everywhere, all four masked together, RELEASE everywhere
    world, t0, others = setup(elf, defs, dry)
    ready(world, others, D)
    check(not any(cpu.masked() for cpu in others), tag + " the other cores wait for GO unmasked")
    t0.begin("crit_rally_n")
    all_masked = False
    while not (t0.done and all(cpu.done for cpu in others)):
        t0.step(7)
        for n, cpu in enumerate(others):
            cpu.step(3 + 2 * n)
        if t0.masked() and all(cpu.masked() for cpu in others):
            all_masked = True
    rc0 = t0.finish(tag + " T0")
    rcs = [cpu.finish("%s core %d" % (tag, n + 1)) for n, cpu in enumerate(others)]
    check(rc0 == 0 and rcs == [0, 0, 0], tag + " every core returns OK (%d, %s)" % (rc0, rcs))
    for i in range(3):
        check(world.sget(i, "t1_state") == D["T1_DONE"] and world.sget(i, "t1_seen") == D["T1_PARKED"],
              "%s core %d PARKED then DONE, and T0 wrote what it saw into its block" % (tag, i + 1))
        check(world.sget(i, "t1_exit_reason") == D["WAIT_CHANGED"] and world.sget(i, "t0_cmd") == D["CMD_RELEASE"],
              "%s core %d left the park because of RELEASE" % (tag, i + 1))
    check(world.get("exit_reason") == D["WAIT_COUNT"] and world.get("sec_failed") == NONE,
          tag + " T0 held for its count, no core failed")
    check(world.get("t0_cmd") == 0 and world.get("t1_state") == 0, tag + " T0 left its own block's T1 words alone")
    if not dry:
        check(all_masked, tag + " all four cores were masked at the same time")
        check(all(world.sget(i, "t1_cpsr_masked") & 0x80 for i in range(3)) and world.get("cpsr_masked") & 0x80,
              tag + " every core recorded I=1")

    # 2. CPU3 never runs after READY: T0 gives up on it, ABORT everywhere, the parked ones unmask
    world, t0, others = setup(elf, defs, dry, poll_iters=500)
    ready(world, others, D)
    t0.begin("crit_rally_n")
    while not (t0.done and others[0].done and others[1].done):
        t0.step(7)
        others[0].step(5)
        others[1].step(5)
    rc0 = t0.finish(tag + " T0(CPU3 silent)")
    rc1, rc2 = others[0].finish(tag + " core 1"), others[1].finish(tag + " core 2")
    check(rc0 == D["CRIT_E_NOPARK"] and world.get("sec_failed") == 2 and world.sget(2, "poll_left") == 0,
          tag + " T0 aborts after CPU3's poll cap, sec_failed=2")
    check(all(world.sget(i, "t0_cmd") == D["CMD_ABORT"] for i in range(3)), tag + " ABORT in every block")
    check(rc1 == 0 and rc2 == 0 and world.sget(0, "t1_state") == D["T1_DONE"] and
          world.sget(1, "t1_exit_reason") == D["WAIT_CHANGED"], tag + " CPU1 and CPU2 left their park on ABORT")
    others[2].reset_trace()
    others[2].step(1000000)
    rc3 = others[2].finish(tag + " core 3(aborted)")
    check(rc3 == D["CRIT_E_T1_ABORTED"] and not others[2].ever_masked, tag + " CPU3 sees ABORT and never masks")

    # 3. CPU2 on the wrong core: it reports WRONGCPU, T0 aborts before it looks at CPU3
    world, t0, others = setup(elf, defs, dry, sec={1: dict(t1_expect_cpu=1)})
    ready(world, others, D)
    t0.begin("crit_rally_n")
    while not (t0.done and all(cpu.done for cpu in others)):
        t0.step(3)
        for cpu in others:
            cpu.step(3)
    rc0 = t0.finish(tag + " T0(CPU2 wrong core)")
    rcs = [cpu.finish("%s core %d" % (tag, n + 1)) for n, cpu in enumerate(others)]
    check(rc0 == D["CRIT_E_NOPARK"] and world.get("sec_failed") == 1 and
          world.sget(1, "t1_seen") == D["T1_WRONGCPU"] and rcs[1] == D["CRIT_E_WRONGCPU"],
          tag + " CPU2 on the wrong core is reported (sec_failed=1) and T0 aborts")
    check(world.sget(2, "t1_seen") == 0 and world.sget(2, "t0_cmd") == D["CMD_ABORT"],
          tag + " T0 did not wait for CPU3 after CPU2 failed, and aborted it too")
    check(rcs[0] == 0 and rcs[2] in (0, D["CRIT_E_T1_ABORTED"]), tag + " CPU1 and CPU3 end cleanly")
    check(not any(cpu.masked() for cpu in [t0] + others), tag + " every core ends unmasked")

    # 4. T0 never releases (stuck in the hold): every other core leaves by its own cap
    world, t0, others = setup(elf, defs, dry, hold_iters=10000000, sec={i: dict(t1_rel_iters=800) for i in range(3)})
    ready(world, others, D)
    t0.begin("crit_rally_n")
    while not all(cpu.done for cpu in others):
        t0.step(50)
        for cpu in others:
            cpu.step(5)
    for i, cpu in enumerate(others):
        rc = cpu.finish("%s core %d(T0 stuck)" % (tag, i + 1))
        check(rc == 0 and world.sget(i, "t1_exit_reason") == D["WAIT_COUNT"],
              "%s core %d unparks by its cap when T0 never releases" % (tag, i + 1))

    # 5. T0 on the wrong core: ABORT into every block before any GO
    world, t0, others = setup(elf, defs, dry, expect_cpu=1)
    ready(world, others, D)
    rc0 = t0.run("crit_rally_n")
    check(rc0 == D["CRIT_E_WRONGCPU"] and all(world.sget(i, "t0_cmd") == D["CMD_ABORT"] for i in range(3)),
          tag + " T0 on the wrong core writes ABORT into every block")
    for i, cpu in enumerate(others):
        cpu.step(1000000)
        rc = cpu.finish("%s core %d(T0 wrong core)" % (tag, i + 1))
        check(rc == D["CRIT_E_T1_ABORTED"] and not cpu.ever_masked,
              "%s core %d sees ABORT and never masks" % (tag, i + 1))

    # 6. a count of 0: nothing written, NOPARK
    world, t0, others = setup(elf, defs, dry, count=0)
    rc0 = t0.run("crit_rally_n")
    check(rc0 == D["CRIT_E_NOPARK"] and all(world.sget(i, "t0_cmd") == 0 for i in range(3)),
          tag + " a count of 0 is refused and no block is written")

    # 7. a count of 1 (a phone with two cores online): only the first block is used
    world, t0, others = setup(elf, defs, dry, count=1)
    ready(world, others, D, which={0})
    t0.begin("crit_rally_n")
    while not (t0.done and others[0].done):
        t0.step(7)
        others[0].step(5)
    rc0, rc1 = t0.finish(tag + " T0(count 1)"), others[0].finish(tag + " core 1(count 1)")
    check(rc0 == 0 and rc1 == 0 and world.sget(0, "t0_cmd") == D["CMD_RELEASE"], tag + " count 1: the rally runs")
    check(world.sget(1, "t0_cmd") == 0 and world.sget(2, "t0_cmd") == 0 and world.sget(1, "t1_seen") == 0,
          tag + " count 1: the blocks past the count are not touched")

    # 8. random schedules: cores start late or never, caps small or large
    outcomes = {}
    for seed in range(seeds):
        rng = random.Random(seed)
        world, t0, others = setup(elf, defs, dry, hold_iters=rng.choice([1, 50, 400]),
                                  poll_iters=rng.choice([40, 300, 3000]),
                                  sec={i: dict(t1_go_iters=rng.choice([300, 100000]),
                                               t1_rel_iters=rng.choice([200, 100000])) for i in range(3)})
        started = [False] * 3
        for i, cpu in enumerate(others):
            if rng.random() < 0.85:
                cpu.begin("crit_rally_t1", emu.ARGS_VA + SEC_OFFSET + i * D["A_SIZE"])
                started[i] = True
                if rng.random() < 0.8:
                    emu.run_until(cpu, lambda i=i: world.sget(i, "t1_state") == D["T1_READY"])
        t0.begin("crit_rally_n")
        guard = 0
        while not (t0.done and all(cpu.done for i, cpu in enumerate(others) if started[i])) and guard < 600000:
            guard += 1
            who = rng.randrange(4)
            if who == 0:
                t0.step(rng.randint(1, 40))
            elif started[who - 1]:
                others[who - 1].step(rng.randint(1, 40))
        rc0 = t0.finish("%s seed %d T0" % (tag, seed))
        states = []
        for i, cpu in enumerate(others):
            if started[i]:
                cpu.finish("%s seed %d core %d" % (tag, seed, i + 1))
            states.append(world.sget(i, "t1_state"))
        check(guard < 600000, "%s seed %d terminates" % (tag, seed))
        check(not t0.masked() and not any(cpu.masked() for cpu in others), "%s seed %d every core ends unmasked" % (tag, seed))
        if rc0 == 0:
            check(all(s == D["T1_DONE"] for s in states) and world.get("sec_failed") == NONE and
                  all(world.sget(i, "t1_seen") == D["T1_PARKED"] for i in range(3)),
                  "%s seed %d T0 OK implies every core parked" % (tag, seed))
        else:
            check(rc0 == D["CRIT_E_NOPARK"] and world.get("sec_failed") < 3 and
                  all(world.sget(i, "t0_cmd") == D["CMD_ABORT"] for i in range(3)),
                  "%s seed %d a failed rally names a core and aborts every block" % (tag, seed))
        key = (rc0, tuple(states))
        outcomes[key] = outcomes.get(key, 0) + 1
    print("  random schedules: %d outcomes" % len(outcomes))
    check(len(outcomes) >= 3, tag + " the random schedules reached several outcomes")


def main():
    image, header = sys.argv[1:3]
    seeds = int(sys.argv[3]) if len(sys.argv) > 3 else 100
    elf, defs = emu.Elf(image), emu.load_defs(header)
    if "crit_rally_n_real" not in elf.symbols:
        print("emu-rally-n: %s has no rally_n (a build for two cores?)" % image)
        sys.exit(1)
    for dry in (False, True):
        test(elf, defs, dry, seeds)
    print("emu-rally-n: %d checks passed, %d failed" % (emu.passed, len(emu.failures)))
    for text in emu.failures[:40]:
        print("FAILED: " + text)
    sys.exit(1 if emu.failures else 0)


if __name__ == "__main__":
    main()
