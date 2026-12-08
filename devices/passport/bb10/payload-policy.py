# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""PER-DEVICE PROFILE of the BB10-side tools (Python side). PARTLY FILLED IN.

  Device:    BlackBerry Passport (SQW100 series), MSM8974AA
  Firmware:  not yet recorded

The same memory policy as device-profile.h next to this file, for make-payload.py. The values
below come from the BB10 RAM map of a Passport (devices/passport/hardware/memory-map.csv); none
is copied from devices/classic; PMEM_TAIL comes from pmem-object list and toc. SCM_WINDOWS is
empty until the TrustZone watchdog study finds the stock SCM buffer: make-payload.py then builds
every blob but the ones with TrustZone pets (hold-tzpet, hold-tzpet-long), which it refuses.

  RAM_LO, RAM_LAST   first and last physical address of RAM
  HARD_DENY          list of four (first, last, description): ranges a blob never writes
  PMEM_TAIL          (first, last) of the unused tail of the preserved-memory region
  RING_HALVES        addresses of the two halves of the stock log ring
  RING_LEN           length of one half
  SCM_WINDOWS        list of (first, last): where the stock SCM buffer can be
  SCM_DENY           index in HARD_DENY of the range those windows are cut out of
  LINUX_BANKS        list of (first, last): the memory banks the Linux kernel is given
"""
# Two banks, 0x00000000..0x5FFFFFFF and 0x80000000..0xDFFFFFFF; the first deny range is the
# hole between them.
RAM_LO, RAM_LAST = 0x00000000, 0xDFFFFFFF
# (first, last, what is there): ranges a blob must never write. The loader checks the same four.
HARD_DENY = [
    (0x60000000, 0x7FFFFFFF, "not RAM: the hole between the two banks"),
    (0x00E0D000, 0x11850FFF, "startup log, boot records, ramdump, logging, firmware, SMEM, tz, EFS, BB10 boot image"),
    (0x00000000, 0x00004FFF, "page zero, low sysram, reset_info page"),
    (0x0000D000, 0x0000DFFF, "preservedmem TOC (first page)"),
]
PMEM_TAIL = (0x00D15000, 0x00E0CFFF)          # tail of the BB10 preserved-memory area that the stock software leaves unused
RING_HALVES = (0x00005000, 0x00009000)        # ringbuffer and inactive_ringbuffer, below preserved memory
RING_LEN = 0x4000
SCM_WINDOWS = []                              # not measured: no TrustZone pet (the TrustZone watchdog study)
SCM_DENY = 1                                  # index in HARD_DENY of the range those windows are cut out of
# The high bank only, for the first kernels: a 3.4 kernel loaded at 0x80008000 takes its
# PHYS_OFFSET from there and cannot use the RAM below it. The free low RAM (0x11850200..0x5FFFFFFF)
# can be added later by a kernel change (devices/passport/README.md, "Decisions").
LINUX_BANKS = [(0x80000000, 0xDFFFFFFF)]
