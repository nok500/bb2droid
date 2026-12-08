#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Fake physmem-read for the host test of bb10-camera-finder.sh. Never copied to a phone.

Prints the lines the real tool prints for the peek, tlmm and ssbi subcommands (format of
bb10/physmem-read/physmem-read.c and bb10/common/toolio.h), from a register map file, keeps the
real tool's limits (peek 1-4096 words, ssbi 1-64 registers below 0x400, refusal of 0x330, 0x339
and 0x..FC), and appends every call and every address it was asked for to an access record.

Environment:
  CAMPROBE_FAKE_MAP        lines "mmio <address> <value> [value ...]" and "ssbi <address> <value>
                           [value ...]" (hex). With several values, the k-th read of that address
                           in this access record gets value k, round robin: a register that
                           changes between samples
  CAMPROBE_FAKE_PHASES     instead of CAMPROBE_FAKE_MAP: map files separated by blanks, one per
                           phase; the phase changes every CAMPROBE_FAKE_PER_PHASE samples (a
                           sample starts with a tlmm call)
  CAMPROBE_FAKE_ACCESS     access record (appended)
  CAMPROBE_FAKE_FAULT      reading this address (hex) breaks off with a fault and exit code 4
"""

import os
import sys


def main():
    args = sys.argv[1:]
    log = None
    if args[:1] == ["-l"]:
        log, args = args[1], args[2:]
    record = os.environ["CAMPROBE_FAKE_ACCESS"]
    lines = open(record).read().split("\n") if os.path.exists(record) else []
    seen, samples = {}, 0
    for line in lines:
        f = line.split()
        if len(f) == 2 and f[0] in ("MMIO", "SSBI"):
            seen[(f[0], f[1])] = seen.get((f[0], f[1]), 0) + 1
        if line.startswith("CALL -l tlmm ") or line.startswith("CALL tlmm "):
            samples += 1
    cmd = args[0] if args else ""
    if cmd == "tlmm":
        samples += 1
    phases = os.environ.get("CAMPROBE_FAKE_PHASES", "").split()
    if phases:
        per = int(os.environ.get("CAMPROBE_FAKE_PER_PHASE", "1"))
        path = phases[min(max(samples - 1, 0) // per, len(phases) - 1)]
    else:
        path = os.environ["CAMPROBE_FAKE_MAP"]
    mmio, ssbi = {}, {}
    for line in open(path):
        f = line.split()
        if len(f) >= 3:
            (mmio if f[0] == "mmio" else ssbi)[int(f[1], 16)] = [int(v, 16) for v in f[2:]]
    fault = int(os.environ["CAMPROBE_FAKE_FAULT"], 16) if os.environ.get("CAMPROBE_FAKE_FAULT") else None
    access = open(record, "a")

    def pick(values, kind, name):
        k = seen.get((kind, name), 0)
        seen[(kind, name)] = k + 1
        return values[k % len(values)]

    access.write("CALL %s%s\n" % ("-l " if log else "", " ".join(args)))

    def out(text):
        sys.stdout.write(text)
        if log:
            with open(log, "a") as fh:
                fh.write(text)

    def rd(pa, label):
        access.write("MMIO 0x%08x\n" % pa)
        out("PHYSMEM rd 0x%08x %s =" % (pa, label))
        if pa == fault:
            out("\nPHYSMEM FAULT signal=7 at 0x%08x\nPHYSMEM RESULT rc=4 READ-FAULT\n" % pa)
            sys.exit(4)
        if pa in mmio:
            value = pick(mmio[pa], "MMIO", "0x%08x" % pa)
        else:
            access.write("UNLISTED 0x%08x\n" % pa)
            value = 0
        out(" 0x%08x\n" % value)
        return value

    out("PHYSMEM begin fake\n")
    if cmd == "peek":
        pa, count = int(args[1], 16), int(args[2]) if len(args) > 2 else 1
        if not 1 <= count <= 4096:
            access.write("BADCOUNT peek %d\n" % count)
            out("PHYSMEM RESULT rc=1 USAGE\n")
            sys.exit(1)
        for i in range(count):
            rd(pa + 4 * i, "peek")
        out("PHYSMEM RESULT rc=0 PEEK-OK\n")
    elif cmd == "tlmm":
        pulls = ["none", "down", "keeper", "up"]
        for n in range(int(args[1]), int(args[2]) + 1):
            config = rd(0x00801000 + 0x10 * n, "GPIO_CFG%d" % n)
            level = rd(0x00801004 + 0x10 * n, "GPIO_IN_OUT%d" % n)
            out("PHYSMEM tlmm gpio=%d func=%d dir=%s pull=%s drv=%dmA oe=%d in=%d out=%d\n" % (
                n, config >> 2 & 0xF, "out" if config >> 9 & 1 else "in", pulls[config & 3],
                ((config >> 6 & 7) + 1) * 2, config >> 9 & 1, level & 1, level >> 1 & 1))
        out("PHYSMEM RESULT rc=0 TLMM-OK\n")
    elif cmd == "ssbi":
        addr, count = int(args[1], 16), int(args[2]) if len(args) > 2 else 1
        if not 1 <= count <= 64 or addr + count > 0x400:
            access.write("BADCOUNT ssbi %d\n" % count)
            out("PHYSMEM RESULT rc=1 USAGE\n")
            sys.exit(1)
        for a in range(addr, addr + count):
            if a in (0x330, 0x339) or a & 0xFF == 0xFC:
                access.write("REFUSED-SSBI 0x%03x\n" % a)
                out("PHYSMEM ssbi 0x%03x refused: page select\nPHYSMEM RESULT rc=6 REFUSED\n" % a)
                sys.exit(6)
        out("PHYSMEM ssbi open /dev/pmic O_RDWR calling\n")
        for a in range(addr, addr + count):
            access.write("SSBI 0x%03x\n" % a)
            if a in ssbi:
                value = pick(ssbi[a], "SSBI", "0x%03x" % a)
            else:
                access.write("UNLISTED-SSBI 0x%03x\n" % a)
                value = 0
            out("PHYSMEM ssbi 0x%03x reg = 0x%02x status=0\n" % (a, value))
        out("PHYSMEM ssbi read=%d of %d\nPHYSMEM RESULT rc=0 SSBI-OK\n" % (count, count))
    else:
        access.write("OTHER %s\n" % cmd)
        out("PHYSMEM RESULT rc=1 USAGE\n")
        sys.exit(1)


if __name__ == "__main__":
    main()
