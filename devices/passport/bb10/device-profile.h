/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * device-profile.h — PER-DEVICE PROFILE of the BB10-side tools (C side). PARTLY FILLED IN.
 *
 *   Device:    BlackBerry Passport (SQW100 series), MSM8974AA
 *   Firmware:  not yet recorded
 *
 * The memory values below come from the BB10 RAM map of a Passport, as tools/ram-map printed
 * it (devices/passport/hardware/memory-map.csv). None is copied from devices/classic: on this
 * phone RAM starts at address 0, and preserved memory lies at the bottom of it. The free tail of
 * preserved memory and its table of contents come from pmem-object list and toc. The timer block
 * and the SCM buffer windows are not measured yet, so the profile says it is incomplete: bb10/common/toolio.h and bb10/loader/loader-handoff.h then stop
 * the build of every tool but pmem-object, which needs only TrustZone RAM and the region, and
 * reads the free tail and the table of contents from the phone.
 */
#ifndef BB2DROID_DEVICE_PROFILE_H
#define BB2DROID_DEVICE_PROFILE_H

/* Not every value is measured: DEV_KPSS_BASE and DEV_SCM_WINDOWS are missing. */
#define DEV_PROFILE_COMPLETE 0

/* The SoC family: the payload is built for its AP watchdog page and MPM clock, and tools with
 * MSM8960 register addresses in their code are not built for it. */
#define DEV_SOC_MSM8974 1

/* RAM, inclusive: the window every address a handoff blob writes must lie in. Two banks,
 * 0x00000000..0x5FFFFFFF and 0x80000000..0xDFFFFFFF; the hole between them is the first deny
 * range. */
#define DEV_RAM_LO 0x00000000u
#define DEV_RAM_LAST 0xDFFFFFFFu

/* TrustZone RAM (asinfo "tz_non_reloc"). A non-secure read of it may raise an external abort. */
#define DEV_TZ_RAM_FIRST 0x0FC00000u
#define DEV_TZ_RAM_LAST 0x0FD5FFFFu

/* Timer and watchdog block: DEV_KPSS_BASE. MSM8974 has no KPSS block of the MSM8960 kind. Measured
 * on the phone: the AP watchdog is a page of its own at 0xF9017000 (BB10 runs it, bite at 26 s),
 * and the 32768 Hz clock is the MPM sleep counter at 0xFC4A3000. The payload and the loader need
 * two pages, not one, before these become profile values (devices/passport/README.md). */

/* The preserved-memory region the stock startup reserves (asinfo "preservedmem"), and the tail of
 * it that the stock software leaves unused (where the trace object and the park page are
 * reserved): after its seven objects, the last of them core_dump, 992 KiB are free. */
#define DEV_PMEM_BASE 0x0000D000u
#define DEV_PMEM_SIZE 0x00E00000u
#define DEV_PMEM_TAIL_FIRST 0x00D15000u
#define DEV_PMEM_TAIL_LAST 0x00E0CFFFu

/* Lowest physical address the handoff blob may be placed at (end of the second deny range + 1). */
#define DEV_BLOB_FLOOR 0x11851000u

/* The four address ranges (inclusive first, last) a handoff blob must never write: not RAM
 * between the two banks; the startup log and boot records, the ramdump page, the logging region,
 * the other processors' firmware, SMEM, TrustZone, the EFS buffers and the BB10 boot image (to
 * the end of its last page); page zero, the low sysram pages and the reset_info page; the
 * preserved-memory table of contents (its first page: pmem-object toc reads its entries there). The stock log
 * ring at 0x5000..0xCFFF lies between the last two, because the payload writes to it. */
#define DEV_HARD_DENY                                                                              \
    { 0x60000000u, 0x7FFFFFFFu, 0x00E0D000u, 0x11850FFFu, 0x00000000u, 0x00004FFFu, 0x0000D000u,  \
      0x0000DFFFu }

/* Three inclusive windows of the stock SCM buffer, cut out of the second deny range:
 * DEV_SCM_WINDOWS. Not measured: where the stock TrustZone manager's buffer lies is part of the
 * TrustZone watchdog study. */

#endif
