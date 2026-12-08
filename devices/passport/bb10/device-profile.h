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
 * preserved memory and its table of contents come from pmem-object list and toc, the watchdog and
 * clock pages from physmem-read peek. The SCM buffer windows are not measured yet, so the profile
 * says it is incomplete: bb10/common/toolio.h then stops the build of every tool that needs all
 * of it. pmem-object, physmem-read (alloc and peek only) and the loader, which refuses TrustZone
 * pets without the windows, are built.
 */
#ifndef BB2DROID_DEVICE_PROFILE_H
#define BB2DROID_DEVICE_PROFILE_H

/* Not every value is measured: DEV_SCM_WINDOWS is missing, so no tool may send a TrustZone pet. */
#define DEV_PROFILE_COMPLETE 0

/* The SoC family: the payload is built for its AP watchdog page and MPM clock, and tools with
 * MSM8960 register addresses in their code are not built for it. */
#define DEV_SOC_MSM8974 1

/* CPU cores: the loader parks every core but the one that runs the payload. */
#define DEV_CPUS 4

/* RAM, inclusive: the window every address a handoff blob writes must lie in. Two banks,
 * 0x00000000..0x5FFFFFFF and 0x80000000..0xDFFFFFFF; the hole between them is the first deny
 * range. */
#define DEV_RAM_LO 0x00000000u
#define DEV_RAM_LAST 0xDFFFFFFFu

/* TrustZone RAM (asinfo "tz_non_reloc"). A non-secure read of it may raise an external abort. */
#define DEV_TZ_RAM_FIRST 0x0FC00000u
#define DEV_TZ_RAM_LAST 0x0FD5FFFFu

/* The MSM8974 has no KPSS block of the MSM8960 kind (DEV_KPSS_BASE). Measured on the phone: the AP
 * watchdog is a page of its own (pet +0x04, enable +0x08, status +0x0C, bark +0x10, bite +0x14;
 * BB10 runs it with the bite at 26 s), and the 32768 Hz clock is the MPM sleep counter, a
 * free-running count at +0 of its page, which the loader and the payload only read. */
#define DEV_WDT_BASE 0xF9017000u
#define DEV_MPM_BASE 0xFC4A3000u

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
