/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * device-profile.h — PER-DEVICE PROFILE of the BB10-side tools (C side). NOT FILLED IN YET.
 *
 *   Device:    BlackBerry Passport (SQW100 series), MSM8974
 *   Firmware:  not yet recorded
 *
 * Nothing here has been measured. Every value must come from a Passport, by the read-only steps
 * in devices/passport/README.md, and none may be copied from devices/classic: the Classic is an
 * MSM8960 with a different RAM map, a different timer block and a different PMIC. Until each
 * name below is defined with a measured value and its source, the #error stops every build that
 * selects this profile (DEVICE=passport).
 */
#ifndef BB2DROID_DEVICE_PROFILE_H
#define BB2DROID_DEVICE_PROFILE_H

#error "devices/passport is not measured yet: see devices/passport/README.md"

/* TrustZone RAM, inclusive: DEV_TZ_RAM_FIRST, DEV_TZ_RAM_LAST. From the asinfo "tz" entry that
 * tools/ram-map prints. */
/* Timer and watchdog block: DEV_KPSS_BASE. MSM8974 has its own block layout; see the README. */
/* Preserved-memory region and its unused tail (inclusive): DEV_PMEM_BASE, DEV_PMEM_SIZE,
 * DEV_PMEM_TAIL_FIRST, DEV_PMEM_TAIL_LAST. From the stock startup arguments ("-p ...,
 * preservedmem") and the ram-map output. */
/* Lowest address of the handoff blob: DEV_BLOB_FLOOR */
/* Four inclusive ranges a blob never writes, as an initializer of eight words: DEV_HARD_DENY */
/* Three inclusive windows of the stock SCM buffer, as an initializer of three pairs:
 * DEV_SCM_WINDOWS */

#endif
