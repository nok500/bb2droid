# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""PER-DEVICE PROFILE of the BB10-side tools (Python side). NOT FILLED IN YET.

  Device:    BlackBerry Passport (SQW100 series), MSM8974
  Firmware:  not yet recorded

The same memory policy as device-profile.h next to this file, for make-payload.py. Nothing here
has been measured, and no value may be copied from devices/classic. Set every name below to the
value measured on a Passport (devices/passport/README.md) and delete the raise line.

  RAM_LO, RAM_LAST   first and last physical address of RAM
  HARD_DENY          list of four (first, last, description): ranges a blob never writes
  PMEM_TAIL          (first, last) of the unused tail of the preserved-memory region
  RING_HALVES        addresses of the two halves of the stock log ring
  RING_LEN           length of one half
  SCM_WINDOWS        list of (first, last): where the stock SCM buffer can be
  SCM_DENY           index in HARD_DENY of the range those windows are cut out of
  LINUX_BANKS        list of (first, last): the memory banks the Linux kernel is given
"""
raise RuntimeError("devices/passport is not measured yet: see devices/passport/README.md")
