/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * tzwdt-firmware-profile.h — PER-FIRMWARE PROFILE of tzwdt-state. NOT FILLED IN YET.
 *
 *   Phone:     BlackBerry Passport (SQW100 series), MSM8974
 *   Firmware:  not yet recorded
 *
 * Whether the Passport's firmware has a TrustZone watchdog of the same design as the Classic's,
 * which processes service it, and under which names, is not known yet. The Classic's daemon and
 * resource manager carry msm8x60 in their names; the Passport's may differ. The names below are
 * defined only from a study of the two stock executables of one firmware build, made on the
 * owner's own phone; no stock code or disassembly goes into the repository.
 * devices/classic/bb10/tzwdt-firmware-profile.h explains each name.
 */
#ifndef TZWDT_FIRMWARE_PROFILE_H
#define TZWDT_FIRMWARE_PROFILE_H

#error "devices/passport is not measured yet: see devices/passport/README.md"

/* The daemon that pets the TrustZone watchdog: BIDE_NAME, BIDE_FILE, BIDE_SIZE, BIDE_TEXT,
 * BIDE_WDT, BIDE_WDT_COUNTER, BIDE_WDT_HASH, BIDE_WDT_BYTES, BIDE_TIMER, BIDE_WFLAG,
 * WDT_PERIOD_S, BIDE_SHA256[32] */
/* The resource manager that passes commands to TrustZone: TZ_NAME, TZ_FILE, TZ_SIZE, TZ_TEXT,
 * TZ_BUF, TZ_BUF_BYTES, SCM_ID_PET, TZ_SHA256[32] */

#endif
