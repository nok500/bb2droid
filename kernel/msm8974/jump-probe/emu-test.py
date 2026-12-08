#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Runs jump-probe.bin under the Unicorn emulator, entered at 0x80008000 as the payload enters a
kernel, with a model of the MPM sleep counter that advances 1/64 s at every read. Checks that the
only write is 1 to the AP watchdog's pet register, that the pets come every 5 s from the start, the
last of them before 40 s, and that afterwards the probe only waits.

    <python with unicorn> kernel/msm8974/jump-probe/emu-test.py kernel/msm8974/jump-probe/out/jump-probe.bin
"""
import struct
import sys

import unicorn
from unicorn import arm_const

BASE, PET, MPM, HZ, STEP = 0x80008000, 0xF9017004, 0xFC4A3000, 32768, 512
image = open(sys.argv[1], 'rb').read()
failures = []


def check(cond, what):
    print('%s %s' % ('ok  ' if cond else 'FAIL', what))
    if not cond:
        failures.append(what)


check(struct.unpack_from('<I', image, 0x24)[0] == 0x016F2818, 'zImage magic at +0x24')
check(struct.unpack_from('<I', image, 0x30)[0] != 0x42303251, 'no breadcrumb block (+0x30 is not "Q20B")')
emu = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_ARM)
emu.ctl_set_cpu_model(arm_const.UC_CPU_ARM_CORTEX_A15)   # ARMv7, as the Passport's Krait: dsb, wfe
emu.mem_map(BASE, 0x1000)
emu.mem_write(BASE, image)
emu.mem_map(0xF9017000, 0x1000)
emu.mem_map(0xFC4A3000, 0x1000)
clock = {'t': 0x7FFF0000}   # starts near a wrap of the low half, to keep the arithmetic honest
pets, writes = [], []


def on_read(uc, access, address, size, value, data):
    if address == MPM:
        clock['t'] = (clock['t'] + STEP) & 0xFFFFFFFF
        uc.mem_write(MPM, struct.pack('<I', clock['t']))


def on_write(uc, access, address, size, value, data):
    writes.append((address, value))
    if address == PET:
        pets.append(clock['t'])


emu.hook_add(unicorn.UC_HOOK_MEM_READ, on_read, begin=MPM, end=MPM + 3)
emu.hook_add(unicorn.UC_HOOK_MEM_WRITE, on_write)
start = (clock['t'] + STEP) & 0xFFFFFFFF
try:
    emu.emu_start(BASE, BASE + len(image), count=200000)
except unicorn.UcError as error:   # Unicorn cannot run wfe: the one stop allowed is right after it
    stop = emu.reg_read(arm_const.UC_ARM_REG_PC)
    check(stop == BASE + image.index(struct.pack('<I', 0xE320F002)) + 4, 'stopped after the wfe of the wait loop (%s)' % error)
check(all(w == (PET, 1) for w in writes), 'every write is 1 to the pet register (%d writes)' % len(writes))
seconds = [((t - start) & 0xFFFFFFFF) / HZ for t in pets]
check(len(pets) == 8, '8 pets (%d)' % len(pets))
check(all(abs(s - 5 * i) < 0.02 for i, s in enumerate(seconds)), 'a pet every 5 s from the start: %s'
      % ' '.join('%.2f' % s for s in seconds))
check(seconds and seconds[-1] < 40, 'the last pet before 40 s')
check(((clock['t'] - start) & 0xFFFFFFFF) / HZ >= 40, 'it went on reading the clock up to 40 s')
print('jump-probe emu-test: %d failures' % len(failures))
sys.exit(1 if failures else 0)
