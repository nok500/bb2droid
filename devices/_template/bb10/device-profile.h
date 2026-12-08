/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * device-profile.h — PER-DEVICE PROFILE of the BB10-side tools (C side). TEMPLATE: no values.
 *
 *   Device:    <model>
 *   Firmware:  <BB10 version>
 *
 * Define every name listed below with the value measured on the phone, note where each value
 * comes from, and delete the #error line. devices/classic/bb10/device-profile.h shows the form.
 * Its values belong to the Classic only.
 */
#ifndef BB2DROID_DEVICE_PROFILE_H
#define BB2DROID_DEVICE_PROFILE_H

#error "devices/_template is a skeleton: copy it to devices/<name> and fill in the values"

/* DEV_PROFILE_COMPLETE: 1 when every name below is defined. With 0, a partly measured profile
 * builds only pmem-object, which needs TrustZone RAM and the preserved-memory region. */
/* RAM, inclusive, from the first bank's start to the last bank's end: DEV_RAM_LO, DEV_RAM_LAST */
/* TrustZone RAM, inclusive: DEV_TZ_RAM_FIRST, DEV_TZ_RAM_LAST */
/* SoC family, one of: DEV_SOC_MSM8960, DEV_SOC_MSM8974 (defined as 1) */
/* CPU cores (the loader parks all but one): DEV_CPUS */
/* MSM8960: timer and watchdog block, DEV_KPSS_BASE. MSM8974: the AP watchdog page and the MPM
 * sleep counter page, DEV_WDT_BASE and DEV_MPM_BASE */
/* Preserved-memory region and its unused tail (inclusive): DEV_PMEM_BASE, DEV_PMEM_SIZE,
 * DEV_PMEM_TAIL_FIRST, DEV_PMEM_TAIL_LAST */
/* Lowest address of the handoff blob: DEV_BLOB_FLOOR */
/* Four inclusive ranges a blob never writes, as an initializer of eight words: DEV_HARD_DENY */
/* Three inclusive windows of the stock SCM buffer, as an initializer of three pairs:
 * DEV_SCM_WINDOWS */

#endif
