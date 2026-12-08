/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * loader-handoff.h — what `handoff-loader handoff` checks before it lets the CPU go, as pure functions.
 *
 * Shared by handoff-loader.c and hosttest/tabletest.c. The contract with the
 * payload is documented in bb10/payload; the numbers are those of
 * bb10/payload/payload/payload.h (hosttest/handofftest.py compares the two files).
 * Nothing here touches memory other than the buffers it is given.
 */
#ifndef LOADER_HANDOFF_H
#define LOADER_HANDOFF_H

#include <stdint.h>
#include <string.h>

/* The device profile: devices/<device>/bb10, put on the include path by the build (DEVICE). */
#include "device-profile.h"

/* The values the loader needs. The SCM buffer windows may be missing from a profile that is not
 * complete (DEV_PROFILE_COMPLETE 0): a blob with TrustZone pets is then refused
 * (ow_sysram_window). Everything else must be there. */
#if !defined(DEV_PROFILE_COMPLETE) || (DEV_PROFILE_COMPLETE != 1 && DEV_PROFILE_COMPLETE != 0)
#error "the device profile does not say whether it is complete (DEV_PROFILE_COMPLETE)"
#endif
#if DEV_PROFILE_COMPLETE == 1 && !defined(DEV_SCM_WINDOWS)
#error "a complete device profile has the SCM buffer windows (DEV_SCM_WINDOWS)"
#endif
#if !defined(DEV_RAM_LO) || !defined(DEV_RAM_LAST) || !defined(DEV_HARD_DENY) || !defined(DEV_BLOB_FLOOR) ||   \
    !defined(DEV_PMEM_BASE) || !defined(DEV_PMEM_TAIL_FIRST) || !defined(DEV_PMEM_TAIL_LAST) || !defined(DEV_CPUS)
#error "the device profile lacks a memory value or DEV_CPUS the loader needs (devices/<device>/README.md)"
#endif
#if defined(DEV_SOC_MSM8960) == defined(DEV_SOC_MSM8974)
#error "the device profile must name one SoC the loader knows (DEV_SOC_MSM8960, DEV_SOC_MSM8974)"
#endif
#if defined(DEV_SOC_MSM8960) && !defined(DEV_KPSS_BASE)
#error "an MSM8960 profile needs the KPSS timer block (DEV_KPSS_BASE)"
#endif
#if defined(DEV_SOC_MSM8974) && (!defined(DEV_WDT_BASE) || !defined(DEV_MPM_BASE))
#error "an MSM8974 profile needs the AP watchdog page and the MPM counter page (DEV_WDT_BASE, DEV_MPM_BASE)"
#endif

#define OWH_MAGIC0 0x48443242u
#define OWH_MAGIC1 0x424F4C42u
#define OWH_VERSION 1u
#define OWH_VERSION_TZ 2u            /* the payload template with the TrustZone pet */
#define OWH_O_FLAGS 0x020u
#define OWH_F_TZ_PET 0x080u          /* version 2 only: the payload pets the secure watchdog with the
                                        tokens of the table this loader writes behind the file */
#define OWH_O_TZ_COUNT 0x0BCu        /* bits 0..7 pets (1..24), bits 8..31 most `smc` per pet (not 0) */
#define OWH_O_TZ_WIN_LO 0x178u       /* with OWH_F_TZ_PET the eighth deny slot is the window the SCM */
#define OWH_O_TZ_WIN_LAST 0x17Cu     /* buffer page must lie in (first address, last address) */
#define OWH_HDR_SIZE 0x200u
#define OWH_O_MAGIC0 0x004u
#define OWH_O_MAGIC1 0x008u
#define OWH_O_VERSION 0x00Cu
#define OWH_O_HDR_SIZE 0x010u
#define OWH_O_FILE_SIZE 0x014u
#define OWH_O_MEM_SIZE 0x018u
#define OWH_O_CHECKSUM 0x01Cu
#define OWH_O_KPSS_BASE 0x024u
#define OWH_O_WORDS_PA 0x038u
#define OWH_O_WORDS_LEN 0x03Cu
#define OWH_O_RING_PA 0x040u
#define OWH_O_RING_LEN 0x044u
#define OWH_O_RING_MAGIC 0x048u
#define OWH_O_ENTRY_PA 0x074u
#define OWH_O_ENTRY_R0 0x078u
#define OWH_O_ENTRY_R1 0x07Cu
#define OWH_O_ENTRY_R2 0x080u
#define OWH_O_NSEG 0x084u
#define OWH_O_NDENY 0x088u
#define OWH_O_RAM_LO 0x08Cu
#define OWH_O_RAM_LAST 0x090u
#define OWH_O_LOG_PA 0x0ACu
#define OWH_O_LOG_LEN 0x0B0u
#define OWH_O_SEG 0x0C0u             /* OWH_MAX_SEG x { dst, len, sum, reserved } */
#define OWH_SEG_DST 0u
#define OWH_SEG_LEN 4u
#define OWH_SEG_SUM 8u
#define OWH_SEG_SIZE 16u
#define OWH_MAX_SEG 8u
#define OWH_O_DENY 0x140u
#define OWH_MAX_DENY 8u
#define OWH_O_RT 0x180u
#define OWH_O_RT_MAGIC 0x180u
#define OWH_O_RT_SEG_SRC 0x184u      /* OWH_MAX_SEG x source physical address, filled by the loader */
#define OWH_O_RT_WORDS 0x1A4u
#define OWH_RT_WORDS 8u
#define OWH_O_RT_RUN_ID 0x1C4u
#define OWH_RT_MAGIC 0x4C443242u
#define OWH_WORDS_BYTES 0x1000u
#define OWH_LOG_MIN 256u
#define OWH_MEM_MAX 0x40000u
#define OWH_BUNDLE_MAX 0x00C00000u  /* blob + segment bytes: they must fit one 16 MiB buffer with the table */
/* The page header word +0x24 may name (the payload's H_KPSS_BASE) and the AP watchdog registers in
 * it: on the MSM8960 the KPSS timer block, on the MSM8974 the watchdog's own page
 * (msm_watchdog_v2 layout, as read on a Passport). */
#if defined(DEV_SOC_MSM8974)
#define OWH_KPSS_BASE DEV_WDT_BASE /* devices/<device>/bb10/device-profile.h */
#define OWH_KPSS_WDT_RST 0x04u
#define OWH_KPSS_WDT_EN 0x08u
#define OWH_KPSS_WDT_STS 0x0Cu
#define OWH_KPSS_WDT_BARK 0x10u
#define OWH_KPSS_WDT_BITE 0x14u
#else
#define OWH_KPSS_BASE DEV_KPSS_BASE /* devices/<device>/bb10/device-profile.h */
#define OWH_KPSS_WDT_RST 0x38u
#define OWH_KPSS_WDT_EN 0x40u
#define OWH_KPSS_WDT_STS 0x44u
#define OWH_KPSS_WDT_BARK 0x4Cu
#define OWH_KPSS_WDT_BITE 0x5Cu
#endif
#define OWH_BLOB_FLOOR DEV_BLOB_FLOOR /* lowest address of the blob (end of the second deny range + 1) */

/* preservedmem (bb10/preserved-memory): the region, its table of contents and the free tail in which
 * the object reserved for the traces has to lie (the policy of make-payload.py). */
#define OWM_TOC_PA DEV_PMEM_BASE
#define OWM_TOC_BYTES 0xC00u
#define OWM_ENTRY_BYTES 0x60u
#define OWM_ENTRIES 32u
#define OWM_ENTRY_MAGIC 0xBEEFBEEFu
#define OWM_TAIL_FIRST DEV_PMEM_TAIL_FIRST
#define OWM_TAIL_LAST DEV_PMEM_TAIL_LAST
#define OWM_NAME "bb2droid_trace"
#define OWM_PARK_NAME "bb2droid_park"      /* the object whose first page is CPU1's park page */
#define OWM_PARK_BYTES 0x1000u
/* Layout of the object (see bb10/payload): word page at +0, the Linux
 * kernel's own breadcrumb page at +0x1000, text log at +0x2000..+0x3ffff, ram_console from
 * +0x40000. The loader lets the payload's channels into the first 0x40000 bytes only, and never
 * onto the kernel's page. This is stricter than item 5 of the contract ("inside the object"). */
#define OWM_KERNEL_PAGE 0x1000u
#define OWM_PAYLOAD_END 0x40000u
#define OWM_RAMCON 0x40000u          /* ram_console of the Linux kernel: object + 0x40000 */

/* A Linux zImage with the Q20 breadcrumb address block (kernel/msm8960,
 * patch-crumb-addr.py) and the ATAG list the kernel is given (make-atags.py). */
#define OWZ_O_MAGIC 0x24u
#define OWZ_MAGIC 0x016F2818u
#define OWZ_O_TAG 0x30u
#define OWZ_TAG 0x42303251u          /* "Q20B" */
#define OWZ_O_BLOCK 0x34u            /* offset of the block inside the zImage */
#define OWZ_BLOCK_MAGIC 0x50303251u  /* "Q20P": [block] ; [block+4] = page, [block+8] = ~page */
#define OWA_CORE 0x54410001u
#define OWA_CMDLINE 0x54410009u
#define OWA_NONE 0u
#define OWA_MEM 0x54410002u
#define OWA_RAMCON_KEY "q20_ramcon="
#define OWA_INITRD2 0x54420005u      /* { start (physical), size } */
#define OWA_PARK_KEY "q20_park="     /* where the kernel is told CPU1's park page is */

enum ow_err {
    OW_OK = 0,
    OW_E_LENGTH,     /* file shorter than the header, longer than the limit or not a word multiple */
    OW_E_MAGIC,
    OW_E_VERSION,
    OW_E_HDR_SIZE,
    OW_E_FILE_SIZE,  /* +0x14 is not the file length */
    OW_E_MEM_SIZE,   /* +0x18 not a 4 KiB multiple, above 0x40000 or below the file length */
    OW_E_CHECKSUM,
    OW_E_DENY,       /* fewer than four deny ranges, more than eight, or the first four differ */
    OW_E_RAM,        /* +0x8C / +0x90 */
    OW_E_KPSS,       /* +0x24 is neither 0 nor 0x0208A000 */
    OW_E_SEGMENTS,   /* more than eight relocation segments */
    OW_E_PMEM,       /* the object given is not page aligned or outside the preservedmem tail */
    OW_E_WORDS,      /* word page not inside the object, not page aligned, too short or denied */
    OW_E_LOG,        /* text log not inside the object, too short or denied */
    OW_E_NO_CHANNEL, /* neither a word page nor a text log: the run would leave no trace */
    OW_E_BLOB_LOW,   /* blob below 0x8FE00000, not page aligned or wrapping */
    OW_E_BLOB_DENY,  /* blob overlaps a deny range of the header */
    OW_E_BLOB_TRACE, /* blob overlaps the word page, the text log or the ring */
    /* blobs with relocation segments (a kernel boot) */
    OW_E_SEG_TABLE,  /* a segment with length 0, an unaligned or wrapping destination */
    OW_E_SEG_DST,    /* destination outside RAM, in a deny range or on the preservedmem object/ring */
    OW_E_SEG_OVERLAP,/* two destinations overlap */
    OW_E_ENTRY,      /* entry without segments, entry not the start of a segment, or no entry */
    OW_E_BUNDLE_LEN, /* the file is not the blob followed by exactly the segments' bytes */
    OW_E_SEG_SUM,    /* a segment's bytes do not have the checksum of the header */
    OW_E_SEG_SRC,    /* table, trampoline, blob or a source would lie on a destination or a trace */
    OW_E_ZIMAGE,     /* the entry segment is not a zImage with the Q20 breadcrumb address block
                        (MSM8974: not a zImage) */
    OW_E_CRUMB_ADDR, /* the zImage's breadcrumb page is not object + 0x1000 (MSM8974: it has a
                        breadcrumb block) */
    OW_E_ATAGS,      /* the segment at r2 is not an ATAG list with a command line */
    OW_E_RAMCON,     /* q20_ramcon= missing, malformed or not <size>@object+0x40000 inside the object
                        (MSM8974: present at all) */
    OW_E_PARK,       /* park page not page aligned, outside the preservedmem tail, on the bb2droid_trace object,
                        in a deny range, on the ring or on a segment destination */
    OW_E_PARK_LINUX, /* park page inside a memory bank of the ATAG list (or the list is unreadable) */
    OW_E_TZ_DENY,    /* OWH_F_TZ_PET: more than seven deny ranges (the eighth slot is the window) */
    OW_E_TZ_WINDOW,  /* +0x178/+0x17C not whole pages inside one of the three QNX sysram ranges */
    OW_E_TZ_COUNT,   /* +0xBC: pets not 1..24, or no `smc` limit */
    OW_E_TZ_KPSS,    /* +0x24 is not 0x0208A000 (the payload's clock) */
    OW_E_TZ_ROOM,    /* less than 0x400 bytes between the file and the end of the blob's memory */
    OW_E_TZBUF_WINDOW, /* the export's buffer page is not 4 KiB aligned or not inside the header's window */
    OW_E_TZBUF_OVERLAP, /* the buffer page lies on the loader's own memory, the blob, bb2droid_trace, the ring or the park page */
    /* a kernel bundle with this boot's bide state, and an initrd segment */
    OW_E_ATAG_PARK,  /* q20_park= of the ATAG command line is malformed or not --park-base */
    OW_E_ATAG_INITRD /* ATAG_INITRD2 names a start and size that no segment (other than the kernel and
                        the ATAG list) has */
};

static inline const char *ow_err_name(enum ow_err e)
{
    static const char *const names[] = { "OK", "LENGTH", "MAGIC", "VERSION", "HDR-SIZE", "FILE-SIZE",
                                         "MEM-SIZE", "CHECKSUM", "DENY-TABLE", "RAM-BOUNDS", "KPSS-BASE",
                                         "SEGMENTS", "PMEM-OBJECT", "WORD-PAGE", "TEXT-LOG", "NO-CHANNEL",
                                         "BLOB-LOW", "BLOB-DENIED", "BLOB-ON-TRACE", "SEGMENT-TABLE",
                                         "SEGMENT-DESTINATION", "SEGMENT-OVERLAP", "ENTRY", "BUNDLE-LENGTH",
                                         "SEGMENT-CHECKSUM", "SOURCE-PLACEMENT", "NOT-A-Q20-ZIMAGE",
                                         "BREADCRUMB-ADDRESS", "ATAG-LIST", "RAMCON-ADDRESS", "PARK-PAGE",
                                         "PARK-IN-LINUX-MEMORY", "TZ-DENY-COUNT", "TZ-WINDOW", "TZ-PET-COUNT",
                                         "TZ-KPSS-BASE", "TZ-TABLE-ROOM", "TZ-BUFFER-WINDOW",
                                         "TZ-BUFFER-OVERLAP", "ATAG-PARK-ADDRESS", "ATAG-INITRD-SEGMENT" };

    return (unsigned)e < sizeof(names) / sizeof(names[0]) ? names[e] : "?";
}

static inline uint32_t ow_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint32_t ow_rol1(uint32_t v)
{
    return v << 1 | v >> 31;
}

/* Checksum of a blob of `size` bytes (a word multiple, >= 0x200): [0, 0x180) with the checksum
 * word taken as 0, then [0x200, size). The bytes may be live memory, hence volatile. */
static inline uint32_t ow_sum(const volatile unsigned char *b, uint32_t size)
{
    uint32_t h = 0, at;

    for (at = 0; at < size; at += 4) {
        uint32_t word;

        if (at >= OWH_O_RT && at < OWH_HDR_SIZE)
            continue;
        word = (uint32_t)b[at] | (uint32_t)b[at + 1] << 8 | (uint32_t)b[at + 2] << 16 |
               (uint32_t)b[at + 3] << 24;
        if (at == OWH_O_CHECKSUM)
            word = 0;
        h = ow_rol1(h) + word;
    }
    return h;
}

/* [a, a + alen) and [b, b + blen) overlap (lengths > 0, 64-bit ends). */
static inline int ow_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
    return (uint64_t)a < (uint64_t)b + blen && (uint64_t)b < (uint64_t)a + alen;
}

/* [pa, pa + len) lies inside [first, first + flen). */
static inline int ow_inside(uint32_t pa, uint32_t len, uint32_t first, uint32_t flen)
{
    return len != 0 && pa >= first && (uint64_t)pa + len <= (uint64_t)first + flen;
}

/* [pa, pa + len) touches one of the header's deny ranges (inclusive pairs). */
static inline int ow_denied(const unsigned char *b, uint32_t pa, uint32_t len)
{
    uint32_t n = ow_le32(b + OWH_O_NDENY), i;

    for (i = 0; i < n && i < OWH_MAX_DENY; i++) {
        uint32_t first = ow_le32(b + OWH_O_DENY + 8 * i), last = ow_le32(b + OWH_O_DENY + 8 * i + 4);

        if (len != 0 && pa <= last && (uint64_t)pa + len - 1 >= first)
            return 1;
    }
    return 0;
}

/* Items 1-4 of the contract, on the blob part of the file (`len` bytes = +0x14). */
static inline enum ow_err ow_check_header(const unsigned char *b, uint32_t len)
{
    static const uint32_t fixed[8] = DEV_HARD_DENY;
    uint32_t mem, ndeny, i;

    if (len < OWH_HDR_SIZE + 4 || len > OWH_MEM_MAX || (len & 3u))
        return OW_E_LENGTH;
    if (ow_le32(b + OWH_O_MAGIC0) != OWH_MAGIC0 || ow_le32(b + OWH_O_MAGIC1) != OWH_MAGIC1)
        return OW_E_MAGIC;
    /* Version 2 is the same header plus the TrustZone pet. The flag needs version 2; a version 2
     * blob without the flag is handled exactly like a version 1 blob. */
    if (ow_le32(b + OWH_O_VERSION) != OWH_VERSION && ow_le32(b + OWH_O_VERSION) != OWH_VERSION_TZ)
        return OW_E_VERSION;
    if ((ow_le32(b + OWH_O_FLAGS) & OWH_F_TZ_PET) && ow_le32(b + OWH_O_VERSION) != OWH_VERSION_TZ)
        return OW_E_VERSION;
    if (ow_le32(b + OWH_O_HDR_SIZE) != OWH_HDR_SIZE)
        return OW_E_HDR_SIZE;
    if (ow_le32(b + OWH_O_FILE_SIZE) != len)
        return OW_E_FILE_SIZE;
    mem = ow_le32(b + OWH_O_MEM_SIZE);
    if (mem == 0 || (mem & 0xFFFu) || mem > OWH_MEM_MAX || mem < len)
        return OW_E_MEM_SIZE;
    if (ow_sum(b, len) != ow_le32(b + OWH_O_CHECKSUM))
        return OW_E_CHECKSUM;
    ndeny = ow_le32(b + OWH_O_NDENY);
    if (ndeny < 4 || ndeny > OWH_MAX_DENY)
        return OW_E_DENY;
    for (i = 0; i < 8; i++)
        if (ow_le32(b + OWH_O_DENY + 4 * i) != fixed[i])
            return OW_E_DENY;
    if (ow_le32(b + OWH_O_RAM_LO) != DEV_RAM_LO || ow_le32(b + OWH_O_RAM_LAST) != DEV_RAM_LAST)
        return OW_E_RAM;
    if (ow_le32(b + OWH_O_KPSS_BASE) != 0 && ow_le32(b + OWH_O_KPSS_BASE) != OWH_KPSS_BASE)
        return OW_E_KPSS;
    if (ow_le32(b + OWH_O_NSEG) > OWH_MAX_SEG)
        return OW_E_SEGMENTS;
    return OW_OK;
}

/* ------------------------------------------------------------------ segments
 * make-payload.py puts only { destination, length, checksum } of each segment into the header; the
 * bytes are not in the blob. This loader therefore takes a "bundle": the blob (+0x14 bytes)
 * followed by the bytes of segment 0, 1, ... in header order, each padded with zeros to a
 * multiple of four (pack-bundle.py). The header, and so every destination, length and checksum, is
 * under the blob's own checksum. */

static inline uint32_t ow_nseg(const unsigned char *b)
{
    return ow_le32(b + OWH_O_NSEG);
}

static inline uint32_t ow_seg(const unsigned char *b, uint32_t i, uint32_t field)
{
    return ow_le32(b + OWH_O_SEG + OWH_SEG_SIZE * i + field);
}

static inline uint32_t ow_pad4(uint32_t len)
{
    return (len + 3u) & ~3u;
}

/* Length of the bundle file the header describes. */
static inline uint64_t ow_bundle_len(const unsigned char *b)
{
    uint64_t total = ow_le32(b + OWH_O_FILE_SIZE);
    uint32_t i, n = ow_nseg(b);

    for (i = 0; i < n && i < OWH_MAX_SEG; i++)
        total += ((uint64_t)ow_seg(b, i, OWH_SEG_LEN) + 3u) & ~(uint64_t)3u;
    return total;
}

/* The payload's segment_sum(): rol1-add over little-endian words, the tail padded with zeros. */
static inline uint32_t ow_seg_sum(const volatile unsigned char *p, uint32_t len)
{
    uint32_t h = 0, at;

    for (at = 0; at < len; at += 4) {
        uint32_t word = p[at];

        if (at + 1 < len)
            word |= (uint32_t)p[at + 1] << 8;
        if (at + 2 < len)
            word |= (uint32_t)p[at + 2] << 16;
        if (at + 3 < len)
            word |= (uint32_t)p[at + 3] << 24;
        h = ow_rol1(h) + word;
    }
    return h;
}

/* The segment table and the entry, before anything is placed. The rules of the payload's
 * reloc_check() that do not depend on where the loader puts things, and three stricter ones:
 * no destination on the preservedmem object (the kernel's own pages are there), the entry is the
 * first byte of a segment, and a blob with an entry has segments. A blob without segments must
 * have no entry (it boots nothing). */
static inline enum ow_err ow_check_segments(const unsigned char *b, uint32_t pmem_base, uint32_t pmem_len)
{
    uint32_t n = ow_nseg(b), entry = ow_le32(b + OWH_O_ENTRY_PA), i, k, found = 0;
    uint32_t lo = ow_le32(b + OWH_O_RAM_LO), last = ow_le32(b + OWH_O_RAM_LAST);
    uint32_t ring = ow_le32(b + OWH_O_RING_PA), ring_len = ow_le32(b + OWH_O_RING_LEN);

    if (n > OWH_MAX_SEG)
        return OW_E_SEGMENTS;
    if (n == 0)
        return entry == 0 ? OW_OK : OW_E_ENTRY;
    for (i = 0; i < n; i++) {
        uint32_t dst = ow_seg(b, i, OWH_SEG_DST), len = ow_seg(b, i, OWH_SEG_LEN);

        if (len == 0 || (dst & 3u) || (uint64_t)dst + len > 0x100000000ull)
            return OW_E_SEG_TABLE;
        if (dst < lo || dst + (len - 1u) > last || ow_denied(b, dst, len) ||
            ow_overlap(dst, len, pmem_base, pmem_len) ||
            (ring != 0 && ring_len != 0 && ow_overlap(dst, len, ring, ring_len)))
            return OW_E_SEG_DST;
        for (k = 0; k < i; k++)
            if (ow_overlap(dst, len, ow_seg(b, k, OWH_SEG_DST), ow_seg(b, k, OWH_SEG_LEN)))
                return OW_E_SEG_OVERLAP;
        if (dst == entry)
            found = 1;
    }
    return found ? OW_OK : OW_E_ENTRY;
}

/* Index of the segment whose destination is `dst`, or OWH_MAX_SEG. */
static inline uint32_t ow_seg_at(const unsigned char *b, uint32_t dst)
{
    uint32_t n = ow_nseg(b), i;

    for (i = 0; i < n && i < OWH_MAX_SEG; i++)
        if (ow_seg(b, i, OWH_SEG_DST) == dst)
            return i;
    return OWH_MAX_SEG;
}

/* Where the loader put things: everything it owns, [own_pa, own_pa + own_len) = table, trampoline
 * page, blob and segment sources, must stay clear of every destination (the copy runs with the
 * blob's code and reads the sources; the order rule of the payload follows from this), and the
 * sources must be word aligned, outside the deny ranges and off the trace channels. src[i] is the
 * physical address of segment i's bytes. */
static inline enum ow_err ow_check_sources(const unsigned char *b, uint32_t own_pa, uint32_t own_len,
                                           const uint32_t *src)
{
    uint32_t n = ow_nseg(b), i;
    uint32_t words = ow_le32(b + OWH_O_WORDS_PA), log = ow_le32(b + OWH_O_LOG_PA);
    uint32_t ring = ow_le32(b + OWH_O_RING_PA);

    for (i = 0; i < n && i < OWH_MAX_SEG; i++) {
        uint32_t dst = ow_seg(b, i, OWH_SEG_DST), len = ow_seg(b, i, OWH_SEG_LEN);

        if (ow_overlap(own_pa, own_len, dst, len))
            return OW_E_SEG_SRC;
        if ((src[i] & 3u) || !ow_inside(src[i], len, own_pa, own_len) || ow_denied(b, src[i], len) ||
            (words != 0 && ow_overlap(src[i], len, words, OWH_WORDS_BYTES)) ||
            (log != 0 && ow_overlap(src[i], len, log, ow_le32(b + OWH_O_LOG_LEN))) ||
            (ring != 0 && ow_overlap(src[i], len, ring, ow_le32(b + OWH_O_RING_LEN))))
            return OW_E_SEG_SRC;
    }
    return OW_OK;
}

/* The breadcrumb page a zImage will write to. 0 with *page set, or: -1 not a zImage, -2 no Q20
 * block (a kernel without the patch), -3 block offset or magic wrong, -4 the complement word does
 * not match (a half-patched image). */
static inline int ow_zimage_crumb(const volatile unsigned char *z, uint32_t len, uint32_t *page)
{
    uint32_t off, pa;
#define OWZ_W(at) ((uint32_t)z[at] | (uint32_t)z[(at) + 1] << 8 | (uint32_t)z[(at) + 2] << 16 | \
                   (uint32_t)z[(at) + 3] << 24)
    if (len < 0x40u || OWZ_W(OWZ_O_MAGIC) != OWZ_MAGIC)
        return -1;
    if (OWZ_W(OWZ_O_TAG) != OWZ_TAG)
        return -2;
    off = OWZ_W(OWZ_O_BLOCK);
    if ((off & 3u) || off < 0x40u || off > len - 16u || OWZ_W(off) != OWZ_BLOCK_MAGIC)
        return -3;
    pa = OWZ_W(off + 4u);
    if (OWZ_W(off + 8u) != ~pa)
        return -4;
#undef OWZ_W
    *page = pa;
    return 0;
}

/* memparse() of the kernel: base by prefix, then K, M or G. Returns the number of characters
 * used, 0 when there is no digit. */
static inline uint32_t ow_memparse(const volatile unsigned char *s, uint32_t len, uint64_t *value)
{
    uint32_t at = 0, base = 10, digits = 0;
    uint64_t v = 0;

    if (len >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        at = 2;
    } else if (len >= 1 && s[0] == '0') {
        base = 8;
    }
    for (; at < len; at++, digits++) {
        uint32_t c = s[at], d;

        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            break;
        if (d >= base)
            break;
        v = v * base + d;
        if (v > 0xFFFFFFFFFFull)
            return 0;
    }
    if (digits == 0)
        return 0;
    if (at < len && (s[at] == 'K' || s[at] == 'k'))
        v <<= 10, at++;
    else if (at < len && (s[at] == 'M' || s[at] == 'm'))
        v <<= 20, at++;
    else if (at < len && (s[at] == 'G' || s[at] == 'g'))
        v <<= 30, at++;
    *value = v;
    return at;
}

/* q20_ramcon=<size>@<address> of the last such word in the ATAG list's command line (the kernel
 * takes the last one). 0 with *size and *addr set, or: -1 not an ATAG list (no ATAG_CORE first,
 * a tag running past the end, no ATAG_NONE), -2 no ATAG_CMDLINE, -3 no q20_ramcon= word,
 * -4 its value is not <size>@<address> (which includes q20_ramcon=0, "no RAM console"). */
static inline int ow_atags_ramcon(const volatile unsigned char *a, uint32_t len, uint32_t *size,
                                  uint32_t *addr)
{
    static const char key[] = OWA_RAMCON_KEY;
    uint32_t at = 0, cmd = 0, cmd_len = 0, i, k;
    int result = -3;

#define OWA_W(at) ((uint32_t)a[at] | (uint32_t)a[(at) + 1] << 8 | (uint32_t)a[(at) + 2] << 16 | \
                   (uint32_t)a[(at) + 3] << 24)
    if (len < 16u || (len & 3u) || OWA_W(4) != OWA_CORE)
        return -1;
    for (;;) {
        uint32_t words, tag;

        if (at + 8u > len)
            return -1;
        words = OWA_W(at);
        tag = OWA_W(at + 4u);
        if (tag == OWA_NONE && words == 0)
            break;
        if (words < 2u || words > (len - at) / 4u)
            return -1;
        if (tag == OWA_CMDLINE) {
            cmd = at + 8u;
            cmd_len = words * 4u - 8u;
        }
        at += words * 4u;
    }
#undef OWA_W
    if (cmd == 0)
        return -2;
    for (i = 0; i < cmd_len && a[cmd + i] != 0; i++) {
        uint64_t v_size = 0, v_addr = 0;
        uint32_t used, rest;

        if (i != 0 && a[cmd + i - 1] != ' ')
            continue;
        for (k = 0; key[k] != 0 && i + k < cmd_len && a[cmd + i + k] == (unsigned char)key[k]; k++)
            ;
        if (key[k] != 0)
            continue;
        result = -4;
        rest = cmd_len - (i + k);
        used = ow_memparse(a + cmd + i + k, rest, &v_size);
        if (used == 0 || used >= rest || a[cmd + i + k + used] != '@')
            continue;
        k += used + 1u;
        rest = cmd_len - (i + k);
        used = ow_memparse(a + cmd + i + k, rest, &v_addr);
        if (used == 0 || (used < rest && a[cmd + i + k + used] != 0 && a[cmd + i + k + used] != ' ') ||
            v_size == 0 || v_size > 0xFFFFFFFFull || v_addr > 0xFFFFFFFFull)
            continue;
        *size = (uint32_t)v_size;
        *addr = (uint32_t)v_addr;
        result = 0;
    }
    return result;
}

#if defined(DEV_SOC_MSM8974)
/* Checks of a kernel boot on the bytes the loader placed, on the MSM8974: the segment the payload
 * jumps to is a zImage without the Q20 breadcrumb block, and the segment r2 points to is an ATAG
 * list with a command line and without a q20_ramcon= word. The Passport's kernel keeps neither a
 * breadcrumb page nor a RAM console: it is given the high bank alone and writes nothing into
 * preserved memory, which BB10's hard reset after every run wipes anyway. A block or a word of
 * that kind means a kernel or a list made for another kernel, which would write there, so either
 * is refused (devices/passport/README.md, "Decisions"). The object's arguments are kept for the
 * caller's sake and not read. */
static inline enum ow_err ow_check_linux(const volatile unsigned char *zimage, uint32_t zimage_len,
                                         const volatile unsigned char *atags, uint32_t atags_len,
                                         uint32_t pmem_base, uint32_t pmem_len)
{
    uint32_t page = 0, size = 0, addr = 0;
    int rc = ow_zimage_crumb(zimage, zimage_len, &page);

    (void)pmem_base;
    (void)pmem_len;
    if (rc == -1)
        return OW_E_ZIMAGE;
    if (rc != -2)
        return OW_E_CRUMB_ADDR;
    rc = ow_atags_ramcon(atags, atags_len, &size, &addr);
    if (rc == -1 || rc == -2)
        return OW_E_ATAGS;
    if (rc != -3)
        return OW_E_RAMCON;
    return OW_OK;
}
#else
/* Checks of a kernel boot on the bytes the loader placed: the segment the payload jumps
 * to is a zImage whose breadcrumb page is object + 0x1000, and the segment r2 points to is an
 * ATAG list whose q20_ramcon= lies at object + 0x40000 inside the object. zimage/atags = the
 * placed bytes of those two segments. */
static inline enum ow_err ow_check_linux(const volatile unsigned char *zimage, uint32_t zimage_len,
                                         const volatile unsigned char *atags, uint32_t atags_len,
                                         uint32_t pmem_base, uint32_t pmem_len)
{
    uint32_t page = 0, size = 0, addr = 0;
    int rc = ow_zimage_crumb(zimage, zimage_len, &page);

    if (rc != 0)
        return OW_E_ZIMAGE;
    if (page != pmem_base + OWM_KERNEL_PAGE || pmem_len < OWM_KERNEL_PAGE + 0x1000u)
        return OW_E_CRUMB_ADDR;
    rc = ow_atags_ramcon(atags, atags_len, &size, &addr);
    if (rc == -1 || rc == -2)
        return OW_E_ATAGS;
    if (rc != 0 || addr != pmem_base + OWM_RAMCON || pmem_len < OWM_RAMCON ||
        size > pmem_len - OWM_RAMCON)
        return OW_E_RAMCON;
    return OW_OK;
}
#endif

/* The object given with --pmem-base is page aligned and inside the free tail of preservedmem. */
static inline int ow_pmem_ok(uint32_t base, uint32_t len)
{
    return !(base & 0xFFFu) && !(len & 0xFFFu) && len >= OWH_WORDS_BYTES &&
           ow_inside(base, len, OWM_TAIL_FIRST, OWM_TAIL_LAST - OWM_TAIL_FIRST + 1u);
}

/* [pa, pa + len) lies in the part of the object the payload may write. */
static inline int ow_trace_ok(uint32_t pa, uint32_t len, uint32_t pmem_base, uint32_t pmem_len)
{
    uint32_t usable = pmem_len < OWM_PAYLOAD_END ? pmem_len : OWM_PAYLOAD_END;

    return ow_inside(pa, len, pmem_base, usable) &&
           !ow_overlap(pa, len, pmem_base + OWM_KERNEL_PAGE, 0x1000u);
}

/* Item 5: the word page and the text log lie inside the object of this boot. (The ring's magic
 * is a read of device memory: the caller does that part.) */
static inline enum ow_err ow_check_channels(const unsigned char *b, uint32_t pmem_base, uint32_t pmem_len)
{
    uint32_t words = ow_le32(b + OWH_O_WORDS_PA), words_len = ow_le32(b + OWH_O_WORDS_LEN);
    uint32_t log = ow_le32(b + OWH_O_LOG_PA), log_len = ow_le32(b + OWH_O_LOG_LEN);

    if (words == 0 && log == 0)
        return OW_E_NO_CHANNEL;
    if (!ow_pmem_ok(pmem_base, pmem_len))
        return OW_E_PMEM;
    if (words != 0 && ((words & 0xFFFu) || words_len < OWH_WORDS_BYTES ||
                       !ow_trace_ok(words, OWH_WORDS_BYTES, pmem_base, pmem_len) ||
                       ow_denied(b, words, OWH_WORDS_BYTES)))
        return OW_E_WORDS;
    if (log != 0 && (log_len < OWH_LOG_MIN || !ow_trace_ok(log, log_len, pmem_base, pmem_len) ||
                     ow_denied(b, log, log_len) ||
                     (words != 0 && ow_overlap(log, log_len, words, OWH_WORDS_BYTES))))
        return OW_E_LOG;
    return OW_OK;
}

/* Item 6: where the blob was put. */
static inline enum ow_err ow_check_place(const unsigned char *b, uint32_t blob_pa)
{
    uint32_t mem = ow_le32(b + OWH_O_MEM_SIZE);
    uint32_t words = ow_le32(b + OWH_O_WORDS_PA), log = ow_le32(b + OWH_O_LOG_PA);
    uint32_t ring = ow_le32(b + OWH_O_RING_PA);

    if (blob_pa < OWH_BLOB_FLOOR || (blob_pa & 0xFFFu) || (uint64_t)blob_pa + mem > 0x100000000ull)
        return OW_E_BLOB_LOW;
    if (ow_denied(b, blob_pa, mem))
        return OW_E_BLOB_DENY;
    if ((words != 0 && ow_overlap(blob_pa, mem, words, OWH_WORDS_BYTES)) ||
        (log != 0 && ow_overlap(blob_pa, mem, log, ow_le32(b + OWH_O_LOG_LEN))) ||
        (ring != 0 && ow_overlap(blob_pa, mem, ring, ow_le32(b + OWH_O_RING_LEN))))
        return OW_E_BLOB_TRACE;
    return OW_OK;
}

/* Where CPU1 parks. One page of the "bb2droid_park" object: page aligned, inside the free
 * tail of preservedmem (which no memory bank of the kernel covers), and not on the bb2droid_trace object. */
static inline int ow_park_ok(uint32_t park, uint32_t pmem_base, uint32_t pmem_len)
{
    return park != 0 && !(park & 0xFFFu) &&
           ow_inside(park, OWM_PARK_BYTES, OWM_TAIL_FIRST, OWM_TAIL_LAST - OWM_TAIL_FIRST + 1u) &&
           !ow_overlap(park, OWM_PARK_BYTES, pmem_base, pmem_len);
}

/* The park page against this blob: ow_park_ok, the object is at least a page, and the page is in
 * no deny range, not on the ring and on no segment destination. */
static inline enum ow_err ow_check_park(const unsigned char *b, uint32_t park, uint32_t park_len,
                                        uint32_t pmem_base, uint32_t pmem_len)
{
    uint32_t ring = ow_le32(b + OWH_O_RING_PA), ring_len = ow_le32(b + OWH_O_RING_LEN);
    uint32_t n = ow_nseg(b), i;

    if (park_len < OWM_PARK_BYTES || !ow_park_ok(park, pmem_base, pmem_len) ||
        ow_denied(b, park, OWM_PARK_BYTES) ||
        (ring != 0 && ring_len != 0 && ow_overlap(park, OWM_PARK_BYTES, ring, ring_len)))
        return OW_E_PARK;
    for (i = 0; i < n && i < OWH_MAX_SEG; i++)
        if (ow_overlap(park, OWM_PARK_BYTES, ow_seg(b, i, OWH_SEG_DST), ow_seg(b, i, OWH_SEG_LEN)))
            return OW_E_PARK;
    return OW_OK;
}

/* Does a memory bank of the ATAG list (ATAG_MEM: size, start) touch [pa, pa + len)? 0 = none
 * does, with *banks = number of banks seen; 1 = one does; -1 = not an ATAG list. A kernel that is
 * given this list never puts the page into its memory map. */
static inline int ow_atags_mem_hits(const volatile unsigned char *a, uint32_t alen, uint32_t pa,
                                    uint32_t len, uint32_t *banks)
{
    uint32_t at = 0, hit = 0;

#define OWA_W(at) ((uint32_t)a[at] | (uint32_t)a[(at) + 1] << 8 | (uint32_t)a[(at) + 2] << 16 | \
                   (uint32_t)a[(at) + 3] << 24)
    *banks = 0;
    if (alen < 16u || (alen & 3u) || OWA_W(4) != OWA_CORE)
        return -1;
    for (;;) {
        uint32_t words, tag;

        if (at + 8u > alen)
            return -1;
        words = OWA_W(at);
        tag = OWA_W(at + 4u);
        if (tag == OWA_NONE && words == 0)
            break;
        if (words < 2u || words > (alen - at) / 4u)
            return -1;
        if (tag == OWA_MEM) {
            uint32_t size, start;

            if (words < 4u)
                return -1;
            size = OWA_W(at + 8u);
            start = OWA_W(at + 12u);
            (*banks)++;
            if (size != 0 && (uint64_t)start < (uint64_t)pa + len && (uint64_t)pa < (uint64_t)start + size)
                hit = 1;
        }
        at += words * 4u;
    }
#undef OWA_W
    return (int)hit;
}

/* The only physical pages `handoff` may map writable: the KPSS timer block (for the one watchdog
 * pet), the trace word page of the blob, which must lie in the object of this boot, (only when
 * the caller says the blob starts a Linux kernel, kernel_page != 0) the kernel's breadcrumb page
 * at object + 0x1000, which the loader clears before a real run, and (only when the caller names
 * it, park != 0) CPU1's park page, which must pass ow_park_ok. */
static inline int ow_rw_target_ok(uint32_t pa, uint32_t len, uint32_t pmem_base, uint32_t pmem_len,
                                  int kernel_page, uint32_t park)
{
    if (len != 0x1000u || (pa & 0xFFFu))
        return 0;
    if (pa == OWH_KPSS_BASE)
        return 1;
    if (!ow_pmem_ok(pmem_base, pmem_len))
        return 0;
    if (park != 0 && pa == park)
        return ow_park_ok(park, pmem_base, pmem_len);
    if (kernel_page && pa == pmem_base + OWM_KERNEL_PAGE && pmem_len >= OWM_KERNEL_PAGE + 0x1000u)
        return 1;
    return ow_trace_ok(pa, len, pmem_base, pmem_len);
}

/* Looks `name` up in a copy of the preservedmem table of contents (0xC00 bytes). The daemon's
 * rule: entries are valid up to the first one without the magic. Returns 0 with the object's
 * physical address and size, -1 when there is no such entry, -2 when its checksum is wrong or
 * its offset/size do not fit 32 bits. */
static inline int ow_toc_find(const unsigned char *toc, const char *name, uint32_t *pa, uint32_t *size)
{
    uint32_t i, k;

    for (i = 0; i < OWM_ENTRIES; i++) {
        const unsigned char *e = toc + i * OWM_ENTRY_BYTES;
        uint32_t sum = 0;

        if (ow_le32(e) != OWM_ENTRY_MAGIC || ow_le32(e + 4) != 0)
            return -1;
        for (k = 0; k < 0x40u && name[k] != 0 && e[0x18 + k] == (unsigned char)name[k]; k++)
            ;
        if (k == 0x40u || name[k] != 0 || e[0x18 + k] != 0)
            continue;
        for (k = 0; k < 0x58u; k++)
            sum += e[k];
        if (sum != ow_le32(e + 0x58) || ow_le32(e + 0x0C) != 0 || ow_le32(e + 0x14) != 0 ||
            (uint64_t)OWM_TOC_PA + ow_le32(e + 0x08) + ow_le32(e + 0x10) > 0x100000000ull)
            return -2;
        *pa = OWM_TOC_PA + ow_le32(e + 0x08);
        *size = ow_le32(e + 0x10);
        return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------ TrustZone pet
 * A blob with OWH_F_TZ_PET sends the stock secure-watchdog pet
 * (SCM 0x3F840) from the payload. The tokens come from a file `tzwdt-state export` wrote on the device;
 * the loader checks that file against the live bide process and writes the token table behind the
 * blob's file bytes. Reference: make-payload.py parse_export() and make_tz_table(). */
#define OWT_BYTES 0x400u
#define OWT_O_MAGIC 0x00u
#define OWT_O_COUNT 0x04u
#define OWT_O_BUF_PA 0x08u
#define OWT_O_COUNTER 0x0Cu
#define OWT_O_SUM 0x10u
#define OWT_O_LEFT_MS 0x14u
#define OWT_O_INFO 0x18u             /* two words: the counter read again, seconds since the export */
#define OWT_O_TOKENS 0x20u
#define OWT_MAGIC 0x5A303251u        /* "Q20Z" */
#define OWT_TOKEN_BYTES 32u
#define OWT_MAX_TOKENS 24u
#define OWX_FILE_MAX 0x4000u         /* an export with 24 tokens is about 3 KiB */
#define OWX_LINES_MAX 160u
#define OWX_MIN_LEFT_S 420u          /* default of --min-left-s: the stock pet was at most 60 s ago */
#define OWX_MIN_LEFT_REAL_S 60u      /* a real run does not take less than this */
#define OWX_TZBUF_W0 0xCu            /* what a stock pet leaves at +0, +4, +8 of its buffer */
#define OWX_TZBUF_W1 0xCu
#define OWX_TZBUF_W2 1u

static inline int ow_tz(const unsigned char *b)
{
    return (ow_le32(b + OWH_O_FLAGS) & OWH_F_TZ_PET) != 0;
}

static inline uint32_t ow_tz_pets(const unsigned char *b)
{
    return ow_le32(b + OWH_O_TZ_COUNT) & 0xFFu;
}

/* [lo, last] lies inside one of the three QNX sysram ranges in which the stock SCM buffer can be. */
static inline int ow_sysram_window(uint32_t lo, uint32_t last)
{
#if defined(DEV_SCM_WINDOWS)
    static const uint32_t window[3][2] = DEV_SCM_WINDOWS;
    uint32_t i;

    for (i = 0; i < 3 && !(lo >= window[i][0] && last <= window[i][1]); i++)
        ;
    return last >= lo && i < 3;
#else
    /* Not measured for this device: no window, so every TrustZone pet is refused. The count is a
     * volatile read the compiler cannot fold, so the TrustZone path stays in the binary as it is
     * on a device with windows, and the build checks count the same call sites on both. */
    static const volatile uint32_t windows = 0;

    return last >= lo && windows != 0;
#endif
}

/* 2.8 (1): what a blob with OWH_F_TZ_PET must say in addition to ow_check_header(). */
static inline enum ow_err ow_check_tz_header(const unsigned char *b)
{
    uint32_t lo = ow_le32(b + OWH_O_TZ_WIN_LO), last = ow_le32(b + OWH_O_TZ_WIN_LAST);
    uint32_t count = ow_le32(b + OWH_O_TZ_COUNT);

    if (ow_le32(b + OWH_O_NDENY) > OWH_MAX_DENY - 1)
        return OW_E_TZ_DENY;
    if ((lo & 0xFFFu) || (last & 0xFFFu) != 0xFFFu || last < lo)
        return OW_E_TZ_WINDOW;
    if (!ow_sysram_window(lo, last))
        return OW_E_TZ_WINDOW;
    if ((count & 0xFFu) < 1 || (count & 0xFFu) > OWT_MAX_TOKENS || (count >> 8) == 0)
        return OW_E_TZ_COUNT;
    if (ow_le32(b + OWH_O_KPSS_BASE) != OWH_KPSS_BASE)
        return OW_E_TZ_KPSS;
    if (ow_le32(b + OWH_O_MEM_SIZE) - ow_le32(b + OWH_O_FILE_SIZE) < OWT_BYTES)
        return OW_E_TZ_ROOM;
    return OW_OK;
}

/* What the loader takes from the export. H is parsed for the Q20Z block of a kernel bundle (eighth
 * build); the caller wipes it when the blob is a token-table one (which never needs it). */
#define OWX_H_BYTES 32u
struct ow_export {
    uint32_t pid, counter, counter_va, tzbuf_pa, tokens, stored, time_epoch;
    uint32_t has_h;                  /* 0 = no "h" line, 1 = 64 hex digits, 2 = an "h" line that is not */
    uint64_t expiry_ns, period_ns;
    unsigned char h[OWX_H_BYTES];
    unsigned char token[OWT_MAX_TOKENS][OWT_TOKEN_BYTES]; /* the first `stored` of the file's `tokens` */
};

enum ow_xerr {
    OWX_OK,
    OWX_SIZE,    /* empty, longer than OWX_FILE_MAX or more than OWX_LINES_MAX lines */
    OWX_LINE,    /* a line that is not key=value in printable ASCII (or an empty line) */
    OWX_REPEAT,  /* a key twice */
    OWX_FRAME,   /* not "tzwdt_export=1" first and "end=1" last: a file cut short */
    OWX_TZCHECK, /* tzbuf_check is not MATCH */
    OWX_TIMER,   /* timer_found is not 1, or the period / expiry is missing or malformed */
    OWX_FIELD,   /* bide_pid, counter, counter_va or tzbuf_pa missing or malformed */
    OWX_TOKENS   /* no token, a token line missing (numbers not consecutive from counter + 1), a
                    token that is not 64 hex digits, or more token lines than `tokens` says */
};

static inline const char *ow_xerr_name(enum ow_xerr e)
{
    static const char *const names[] = { "OK", "EXPORT-SIZE", "EXPORT-LINE", "EXPORT-REPEATED-KEY",
                                         "EXPORT-INCOMPLETE", "EXPORT-TZBUF-CHECK", "EXPORT-TIMER",
                                         "EXPORT-FIELD", "EXPORT-TOKENS" };

    return (unsigned)e < sizeof(names) / sizeof(names[0]) ? names[e] : "?";
}

/* The device's libc import list stays short: no memcmp. */
static inline int ow_x_same(const char *a, const char *b, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n && a[i] == b[i]; i++)
        ;
    return i == n;
}

static inline int ow_x_hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "0x" and 1..8 hex digits (the "0x" may be missing). */
static inline int ow_x_hex32(const char *v, uint32_t n, uint32_t *out)
{
    uint32_t value = 0, i = 0;

    if (n >= 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X'))
        i = 2;
    if (n == i || n - i > 8)
        return -1;
    for (; i < n; i++) {
        if (ow_x_hexval(v[i]) < 0)
            return -1;
        value = value << 4 | (uint32_t)ow_x_hexval(v[i]);
    }
    *out = value;
    return 0;
}

/* Decimal digits only, the value below 2^64. */
static inline int ow_x_dec64(const char *v, uint32_t n, uint64_t *out)
{
    uint64_t value = 0;
    uint32_t i;

    if (n == 0 || n > 20)
        return -1;
    for (i = 0; i < n; i++) {
        uint32_t digit = (uint32_t)(v[i] - '0');

        if (v[i] < '0' || v[i] > '9' || value > (0xFFFFFFFFFFFFFFFFull - digit) / 10u)
            return -1;
        value = value * 10u + digit;
    }
    *out = value;
    return 0;
}

struct ow_xline {
    uint32_t key, klen, val, vlen; /* offsets into the text */
};

/* The value of `key`, or -1. */
static inline int ow_x_find(const char *t, const struct ow_xline *l, uint32_t lines, const char *key,
                            uint32_t klen, const char **v, uint32_t *vlen)
{
    uint32_t i, k;

    for (i = 0; i < lines; i++) {
        if (l[i].klen != klen)
            continue;
        for (k = 0; k < klen && t[l[i].key + k] == key[k]; k++)
            ;
        if (k == klen) {
            *v = t + l[i].val;
            *vlen = l[i].vlen;
            return 0;
        }
    }
    return -1;
}

#define OWX_FIND(name) ow_x_find(t, line, lines, name, (uint32_t)sizeof(name) - 1, &v, &vlen)
#define OWX_IS(text) (vlen == sizeof(text) - 1 && ow_x_same(v, text, sizeof(text) - 1))

/* 2.8 (2). `t` is the file as read (`len` bytes, no terminator needed). Stricter than the reference
 * parser in three places the contract names: MATCH only, the first and the last line, timer_found. */
static inline enum ow_xerr ow_export_parse(const char *t, uint32_t len, struct ow_export *x)
{
    static const char hexdigit[] = "0123456789abcdef";
    struct ow_xline line[OWX_LINES_MAX];
    uint32_t lines = 0, at = 0, i, j, k, token_lines = 0;
    const char *v = NULL;
    uint32_t vlen = 0;
    uint64_t wide;

    memset(x, 0, sizeof(*x));
    if (len == 0 || len > OWX_FILE_MAX)
        return OWX_SIZE;
    while (at < len) {
        uint32_t start = at, eq = 0, have_eq = 0;

        for (; at < len && t[at] != '\n'; at++) {
            if (t[at] < 0x20 || t[at] > 0x7E)
                return OWX_LINE;
            if (t[at] == '=' && !have_eq) {
                eq = at;
                have_eq = 1;
            }
        }
        if (!have_eq || eq == start)
            return OWX_LINE;
        if (lines == OWX_LINES_MAX)
            return OWX_SIZE;
        line[lines].key = start;
        line[lines].klen = eq - start;
        line[lines].val = eq + 1;
        line[lines++].vlen = at - (eq + 1);
        at++; /* the newline; the last line may come without one */
    }
    for (i = 0; i < lines; i++)
        for (j = i + 1; j < lines; j++)
            if (line[i].klen == line[j].klen && ow_x_same(t + line[i].key, t + line[j].key, line[i].klen))
                return OWX_REPEAT;
    if (lines < 2 || line[0].klen != 12 || !ow_x_same(t + line[0].key, "tzwdt_export", 12) ||
        line[0].vlen != 1 || t[line[0].val] != '1' || line[lines - 1].klen != 3 ||
        !ow_x_same(t + line[lines - 1].key, "end", 3) || line[lines - 1].vlen != 1 ||
        t[line[lines - 1].val] != '1')
        return OWX_FRAME;
    if (OWX_FIND("tzbuf_check") != 0 || !OWX_IS("MATCH"))
        return OWX_TZCHECK;
    if (OWX_FIND("timer_found") != 0 || !OWX_IS("1"))
        return OWX_TIMER;
    if (OWX_FIND("timer_period_ns") != 0 || ow_x_dec64(v, vlen, &x->period_ns) != 0 || x->period_ns == 0)
        return OWX_TIMER;
    if (OWX_FIND("timer_expiry_clock_ns") != 0 || ow_x_dec64(v, vlen, &x->expiry_ns) != 0)
        return OWX_TIMER;
    if (OWX_FIND("bide_pid") != 0 || ow_x_dec64(v, vlen, &wide) != 0 || wide == 0 || wide > 0x7FFFFFFFu)
        return OWX_FIELD;
    x->pid = (uint32_t)wide;
    if (OWX_FIND("counter") != 0 || ow_x_hex32(v, vlen, &x->counter) != 0)
        return OWX_FIELD;
    if (OWX_FIND("counter_va") != 0 || ow_x_hex32(v, vlen, &x->counter_va) != 0 || x->counter_va == 0 ||
        (x->counter_va & 3u))
        return OWX_FIELD;
    if (OWX_FIND("tzbuf_pa") != 0 || ow_x_hex32(v, vlen, &x->tzbuf_pa) != 0)
        return OWX_FIELD;
    if (OWX_FIND("time_epoch") == 0 && ow_x_dec64(v, vlen, &wide) == 0 && wide <= 0xFFFFFFFFu)
        x->time_epoch = (uint32_t)wide; /* trace only */
    if (OWX_FIND("h") == 0) { /* not an error here: only the Q20Z block needs it (has_h must be 1) */
        x->has_h = vlen == 2 * OWX_H_BYTES ? 1u : 2u;
        for (k = 0; x->has_h == 1u && k < OWX_H_BYTES; k++) {
            int high = ow_x_hexval(v[2 * k]), low = ow_x_hexval(v[2 * k + 1]);

            if (high < 0 || low < 0)
                x->has_h = 2u;
            else
                x->h[k] = (unsigned char)(high << 4 | low);
        }
        for (k = 0; x->has_h != 1u && k < OWX_H_BYTES; k++)
            x->h[k] = 0;
    }
    if (OWX_FIND("tokens") != 0 || ow_x_dec64(v, vlen, &wide) != 0 || wide == 0 || wide > OWX_LINES_MAX)
        return OWX_TOKENS;
    x->tokens = (uint32_t)wide;
    for (i = 0; i < lines; i++)
        if (line[i].klen >= 6 && ow_x_same(t + line[i].key, "token.", 6))
            token_lines++;
    if (token_lines != x->tokens)
        return OWX_TOKENS;
    for (i = 0; i < x->tokens; i++) { /* token.0x<counter + 1 + i>, eight lower-case digits */
        char key[16] = "token.0x";
        uint32_t number = x->counter + 1u + i;

        for (k = 0; k < 8; k++)
            key[8 + k] = hexdigit[(number >> (28 - 4 * k)) & 0xFu];
        if (ow_x_find(t, line, lines, key, 16, &v, &vlen) != 0 || vlen != 2 * OWT_TOKEN_BYTES)
            return OWX_TOKENS;
        for (k = 0; k < OWT_TOKEN_BYTES; k++) {
            int high = ow_x_hexval(v[2 * k]), low = ow_x_hexval(v[2 * k + 1]);

            if (high < 0 || low < 0)
                return OWX_TOKENS;
            if (i < OWT_MAX_TOKENS)
                x->token[i][k] = (unsigned char)(high << 4 | low);
        }
    }
    x->stored = x->tokens < OWT_MAX_TOKENS ? x->tokens : OWT_MAX_TOKENS;
    return OWX_OK;
}
#undef OWX_FIND
#undef OWX_IS

/* 2.8 (3): time to the next stock pet. 0 and *left_ms, -1 when the pet is due or overdue, -2 when
 * more than one period is left (the export and the clock do not belong together). */
static inline int ow_tz_left(uint64_t expiry_ns, uint64_t period_ns, uint64_t now_ns, uint32_t *left_ms)
{
    *left_ms = 0;
    if (expiry_ns <= now_ns)
        return -1;
    if (expiry_ns - now_ns > period_ns)
        return -2;
    *left_ms = (uint32_t)((expiry_ns - now_ns) / 1000000u); /* below 2^32 ms: periods are minutes */
    return 0;
}

/* 2.8 (3): the buffer page of the export. The header's window is inside a deny range; this page is
 * the one address there the payload writes. The loader only reads it. */
static inline enum ow_err ow_check_tzbuf(const unsigned char *b, uint32_t tzbuf_pa, uint32_t own_pa,
                                         uint32_t own_len, uint32_t pmem_base, uint32_t pmem_len, uint32_t park)
{
    uint32_t lo = ow_le32(b + OWH_O_TZ_WIN_LO), last = ow_le32(b + OWH_O_TZ_WIN_LAST);
    uint32_t ring = ow_le32(b + OWH_O_RING_PA);

    if ((tzbuf_pa & 0xFFFu) || tzbuf_pa < lo || tzbuf_pa > last || last - tzbuf_pa < 0xFFFu)
        return OW_E_TZBUF_WINDOW;
    if (ow_overlap(tzbuf_pa, 0x1000u, own_pa, own_len) || ow_overlap(tzbuf_pa, 0x1000u, pmem_base, pmem_len) ||
        (ring != 0 && ow_overlap(tzbuf_pa, 0x1000u, ring, ow_le32(b + OWH_O_RING_LEN))) ||
        (park != 0 && ow_overlap(tzbuf_pa, 0x1000u, park, OWM_PARK_BYTES)))
        return OW_E_TZBUF_OVERLAP;
    return OW_OK;
}

/* The rol-add sum of a token table: the words [0, OWT_O_TOKENS + 32 * count) with the sum word as 0.
 * 0 for a count that is not 1..24. */
static inline uint32_t ow_tz_table_sum(const volatile unsigned char *t)
{
    uint32_t count = (uint32_t)t[OWT_O_COUNT] | (uint32_t)t[OWT_O_COUNT + 1] << 8 |
                     (uint32_t)t[OWT_O_COUNT + 2] << 16 | (uint32_t)t[OWT_O_COUNT + 3] << 24;
    uint32_t h = 0, at;

    if (count < 1 || count > OWT_MAX_TOKENS)
        return 0;
    for (at = 0; at < OWT_O_TOKENS + OWT_TOKEN_BYTES * count; at += 4) {
        uint32_t word = (uint32_t)t[at] | (uint32_t)t[at + 1] << 8 | (uint32_t)t[at + 2] << 16 |
                        (uint32_t)t[at + 3] << 24;

        h = ow_rol1(h) + (at == OWT_O_SUM ? 0 : word);
    }
    return h;
}

static inline void ow_tz_put32(volatile unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

/* 2.8 (4): the OWT_BYTES the loader writes at blob base + file size. Same bytes as make_tz_table(). */
static inline void ow_tz_table(volatile unsigned char *t, const struct ow_export *x, uint32_t left_ms,
                               uint32_t info0, uint32_t info1)
{
    uint32_t i, k;

    for (i = 0; i < OWT_BYTES; i++)
        t[i] = 0;
    ow_tz_put32(t + OWT_O_MAGIC, OWT_MAGIC);
    ow_tz_put32(t + OWT_O_COUNT, x->stored);
    ow_tz_put32(t + OWT_O_BUF_PA, x->tzbuf_pa);
    ow_tz_put32(t + OWT_O_COUNTER, x->counter + 1u);
    ow_tz_put32(t + OWT_O_LEFT_MS, left_ms);
    ow_tz_put32(t + OWT_O_INFO, info0);
    ow_tz_put32(t + OWT_O_INFO + 4, info1);
    for (i = 0; i < x->stored; i++)
        for (k = 0; k < OWT_TOKEN_BYTES; k++)
            t[OWT_O_TOKENS + OWT_TOKEN_BYTES * i + k] = x->token[i][k];
    ow_tz_put32(t + OWT_O_SUM, ow_tz_table_sum(t));
}

/* The table in memory is the one ow_tz_table() would write for these values. Bytes that differ. */
static inline uint32_t ow_tz_table_diff(const volatile unsigned char *t, const struct ow_export *x,
                                        uint32_t left_ms, uint32_t info0, uint32_t info1)
{
    unsigned char want[OWT_BYTES];
    uint32_t i, diff = 0;

    ow_tz_table(want, x, left_ms, info0, info1);
    for (i = 0; i < OWT_BYTES; i++)
        diff += t[i] != want[i] ? 1u : 0u;
    return diff;
}

/* ------------------------------------------------------------------ kernel bundle: Q20Z block, park page, initrd
 * (a) The Q20Z block: this boot's bide state for a Linux kernel (a blob with segments and without
 * OWH_F_TZ_PET), so that the kernel can send the stock secure-watchdog pet itself. The contract is
 * shared with the kernel side:
 *   place   park page (--park-base) + 0x400, 0x80 bytes
 *   +0x00 magic 0x5A303251 "Q20Z"   +0x04 version 1
 *   +0x08 counter (the last value the stock side wrote; the kernel's first pet is counter + 1)
 *   +0x0C tzbuf_pa   +0x10 period_ms   +0x14 left_ms (time to the next stock pet at the last look)
 *   +0x18 bide pid (for the trace)   +0x1C 0   +0x20..+0x3F H, the 32 bytes of the export
 *   +0x40 sum of the sixteen 32-bit words of [0, 0x40)   +0x44 its complement   rest 0
 * No block (all zero, magic 0) = no bide state was given: the kernel does not pet.
 * (b) q20_park=0x<address> of the ATAG command line against --park-base, and ATAG_INITRD2 against
 * the segment table (the bundle's third segment). */
#define OWQ_OFFSET 0x400u            /* inside the park page: behind the stub's words (OWK_SIZE) */
#define OWQ_BYTES 0x80u
#define OWQ_O_MAGIC 0x00u
#define OWQ_O_VERSION 0x04u
#define OWQ_O_COUNTER 0x08u
#define OWQ_O_BUF_PA 0x0Cu
#define OWQ_O_PERIOD_MS 0x10u
#define OWQ_O_LEFT_MS 0x14u
#define OWQ_O_PID 0x18u
#define OWQ_O_H 0x20u
#define OWQ_O_SUM 0x40u
#define OWQ_O_NSUM 0x44u
#define OWQ_MAGIC 0x5A303251u        /* "Q20Z" (the payload's token table has the same magic
                                        at another place: behind a blob's file bytes) */
#define OWQ_VERSION 1u

static inline uint32_t ow_q20z_get32(const volatile unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Sum of the 32-bit words of [0, OWQ_O_SUM). */
static inline uint32_t ow_q20z_sum(const volatile unsigned char *t)
{
    uint32_t sum = 0, at;

    for (at = 0; at < OWQ_O_SUM; at += 4)
        sum += ow_q20z_get32(t + at);
    return sum;
}

/* The export's period in ms, 0 when it does not fit a word (no such timer exists). */
static inline uint32_t ow_q20z_period_ms(const struct ow_export *x)
{
    uint64_t ms = x->period_ns / 1000000u;

    return ms > 0xFFFFFFFFull ? 0 : (uint32_t)ms;
}

/* The OWQ_BYTES of the block. clear_h != 0: what a rehearsal leaves (H zero, the sums as they were
 * with H: such a block does not pass ow_q20z_valid). */
static inline void ow_q20z(volatile unsigned char *t, const struct ow_export *x, uint32_t left_ms, int clear_h)
{
    uint32_t i, sum;

    for (i = 0; i < OWQ_BYTES; i++)
        t[i] = 0;
    ow_tz_put32(t + OWQ_O_MAGIC, OWQ_MAGIC);
    ow_tz_put32(t + OWQ_O_VERSION, OWQ_VERSION);
    ow_tz_put32(t + OWQ_O_COUNTER, x->counter);
    ow_tz_put32(t + OWQ_O_BUF_PA, x->tzbuf_pa);
    ow_tz_put32(t + OWQ_O_PERIOD_MS, ow_q20z_period_ms(x));
    ow_tz_put32(t + OWQ_O_LEFT_MS, left_ms);
    ow_tz_put32(t + OWQ_O_PID, x->pid);
    for (i = 0; i < OWX_H_BYTES; i++)
        t[OWQ_O_H + i] = x->h[i];
    sum = ow_q20z_sum(t);
    ow_tz_put32(t + OWQ_O_SUM, sum);
    ow_tz_put32(t + OWQ_O_NSUM, ~sum);
    for (i = 0; clear_h && i < OWX_H_BYTES; i++)
        t[OWQ_O_H + i] = 0;
}

/* What a reader of the block checks: magic, version, the two sums, zeros behind them. */
static inline int ow_q20z_valid(const volatile unsigned char *t)
{
    uint32_t i, sum = ow_q20z_sum(t);

    if (ow_q20z_get32(t + OWQ_O_MAGIC) != OWQ_MAGIC || ow_q20z_get32(t + OWQ_O_VERSION) != OWQ_VERSION ||
        ow_q20z_get32(t + OWQ_O_SUM) != sum || ow_q20z_get32(t + OWQ_O_NSUM) != ~sum)
        return 0;
    for (i = OWQ_O_NSUM + 4u; i < OWQ_BYTES; i++)
        if (t[i] != 0)
            return 0;
    return 1;
}

/* Bytes in which the block in memory differs from ow_q20z() for these values. */
static inline uint32_t ow_q20z_diff(const volatile unsigned char *t, const struct ow_export *x, uint32_t left_ms,
                                    int clear_h)
{
    volatile unsigned char want[OWQ_BYTES];
    uint32_t i, diff = 0;

    ow_q20z(want, x, left_ms, clear_h);
    for (i = 0; i < OWQ_BYTES; i++)
        diff += t[i] != want[i] ? 1u : 0u;
    for (i = 0; i < OWQ_BYTES; i++) /* H was on the stack */
        want[i] = 0;
    return diff;
}

/* The stock SCM buffer page the kernel will write its pet command to. A blob without OWH_F_TZ_PET
 * has no window in its header: the page must lie whole in one of the three QNX sysram ranges, off
 * everything the loader owns, the bb2droid_trace object, the ring, the park page and every destination. */
static inline enum ow_err ow_check_zbuf(const unsigned char *b, uint32_t tzbuf_pa, uint32_t own_pa,
                                        uint32_t own_len, uint32_t pmem_base, uint32_t pmem_len, uint32_t park)
{
    uint32_t ring = ow_le32(b + OWH_O_RING_PA), n = ow_nseg(b), i;

    if ((tzbuf_pa & 0xFFFu) || tzbuf_pa > 0xFFFFF000u || !ow_sysram_window(tzbuf_pa, tzbuf_pa + 0xFFFu))
        return OW_E_TZBUF_WINDOW;
    if (ow_overlap(tzbuf_pa, 0x1000u, own_pa, own_len) || ow_overlap(tzbuf_pa, 0x1000u, pmem_base, pmem_len) ||
        (ring != 0 && ow_overlap(tzbuf_pa, 0x1000u, ring, ow_le32(b + OWH_O_RING_LEN))) ||
        (park != 0 && ow_overlap(tzbuf_pa, 0x1000u, park, OWM_PARK_BYTES)))
        return OW_E_TZBUF_OVERLAP;
    for (i = 0; i < n && i < OWH_MAX_SEG; i++)
        if (ow_overlap(tzbuf_pa, 0x1000u, ow_seg(b, i, OWH_SEG_DST), ow_seg(b, i, OWH_SEG_LEN)))
            return OW_E_TZBUF_OVERLAP;
    return OW_OK;
}

/* Walks an ATAG list. 0 with *cmd / *cmd_len (0 / 0 when there is no ATAG_CMDLINE), *initrd = 1 and
 * start/size of the last ATAG_INITRD2 (0 when there is none); -1 when it is not an ATAG list. */
static inline int ow_atags_walk(const volatile unsigned char *a, uint32_t len, uint32_t *cmd, uint32_t *cmd_len,
                                uint32_t *initrd, uint32_t *start, uint32_t *size)
{
    uint32_t at = 0;

#define OWA_W(at) ((uint32_t)a[at] | (uint32_t)a[(at) + 1] << 8 | (uint32_t)a[(at) + 2] << 16 | \
                   (uint32_t)a[(at) + 3] << 24)
    *cmd = *cmd_len = *initrd = *start = *size = 0;
    if (len < 16u || (len & 3u) || OWA_W(4) != OWA_CORE)
        return -1;
    for (;;) {
        uint32_t words, tag;

        if (at + 8u > len)
            return -1;
        words = OWA_W(at);
        tag = OWA_W(at + 4u);
        if (tag == OWA_NONE && words == 0)
            break;
        if (words < 2u || words > (len - at) / 4u)
            return -1;
        if (tag == OWA_CMDLINE) {
            *cmd = at + 8u;
            *cmd_len = words * 4u - 8u;
        } else if (tag == OWA_INITRD2) {
            if (words < 4u)
                return -1;
            *initrd = 1;
            *start = OWA_W(at + 8u);
            *size = OWA_W(at + 12u);
        }
        at += words * 4u;
    }
#undef OWA_W
    return 0;
}

/* q20_park=<address> of the last such word of the command line. 0 with *addr, or: -1 not an ATAG
 * list, -2 no command line, -3 no q20_park= word, -4 its value is not one number. */
static inline int ow_atags_park(const volatile unsigned char *a, uint32_t len, uint32_t *addr)
{
    static const char key[] = OWA_PARK_KEY;
    uint32_t cmd, cmd_len, initrd, start, size, i, k;
    int result = -3;

    if (ow_atags_walk(a, len, &cmd, &cmd_len, &initrd, &start, &size) != 0)
        return -1;
    if (cmd == 0)
        return -2;
    for (i = 0; i < cmd_len && a[cmd + i] != 0; i++) {
        uint64_t value = 0;
        uint32_t used, rest;

        if (i != 0 && a[cmd + i - 1] != ' ')
            continue;
        for (k = 0; key[k] != 0 && i + k < cmd_len && a[cmd + i + k] == (unsigned char)key[k]; k++)
            ;
        if (key[k] != 0)
            continue;
        result = -4;
        rest = cmd_len - (i + k);
        used = ow_memparse(a + cmd + i + k, rest, &value);
        if (used == 0 || (used < rest && a[cmd + i + k + used] != 0 && a[cmd + i + k + used] != ' ') ||
            value > 0xFFFFFFFFull)
            continue;
        *addr = (uint32_t)value;
        result = 0;
    }
    return result;
}

/* q20_park= against --park-base. OW_OK with *found = 0 when the word is missing (a note, not a
 * refusal: kernels before the Q20Z block do not know it). */
static inline enum ow_err ow_check_atag_park(const volatile unsigned char *atags, uint32_t atags_len,
                                             uint32_t park, uint32_t *found, uint32_t *addr)
{
    int rc = ow_atags_park(atags, atags_len, addr);

    *found = rc == 0;
    if (rc == -1 || rc == -2)
        return OW_E_ATAGS;
    if (rc == -3)
        return OW_OK;
    return rc == 0 && *addr == park ? OW_OK : OW_E_ATAG_PARK;
}

/* ATAG_INITRD2 against the segment table: the kernel will unpack [start, start + size), so exactly
 * those bytes must be a segment of their own (not the kernel, not the ATAG list). OW_OK with
 * *index = OWH_MAX_SEG when the list has no ATAG_INITRD2. */
static inline enum ow_err ow_check_initrd(const unsigned char *b, const volatile unsigned char *atags,
                                          uint32_t atags_len, uint32_t *index, uint32_t *start, uint32_t *size)
{
    uint32_t cmd, cmd_len, initrd, i;

    *index = OWH_MAX_SEG;
    if (ow_atags_walk(atags, atags_len, &cmd, &cmd_len, &initrd, start, size) != 0)
        return OW_E_ATAGS;
    if (!initrd)
        return OW_OK;
    i = ow_seg_at(b, *start);
    if (i >= ow_nseg(b) || i >= OWH_MAX_SEG || ow_seg(b, i, OWH_SEG_LEN) != *size || *size == 0 ||
        *start == ow_le32(b + OWH_O_ENTRY_PA) || *start == ow_le32(b + OWH_O_ENTRY_R2))
        return OW_E_ATAG_INITRD;
    *index = i;
    return OW_OK;
}

#endif
