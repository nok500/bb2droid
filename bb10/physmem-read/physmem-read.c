/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * physmem-read — physical memory and register reads on stock BB10 (QNX), read-only.
 *
 *   physmem-read [-l logfile] [--risky] <command> ...
 *     alloc [MiB=4]                 contiguous allocation, PA check, cached write vs uncached read
 *     peek <pa hex> <count> [4|1]   uncached read-only dump of any physical address
 *     wdt | smem | imem | rpm | gic predefined read-only sets (always-on blocks only)
 *     tlmm [first last]             TLMM GPIO_CFGn / GPIO_IN_OUTn, n = 0..151
 *     ssbi <reg hex> [count]        PM8922 SSBI read through /dev/pmic
 *     pmicwd                        SSBI 0x2B1 0x002 0x0E8 0x019 0x01A 0x01C 0x218
 *   and for an MSM8974 profile (the PM8941 on SPMI):
 *     spmi <slave> <reg hex> [count] PMIC register read through /dev/spmi
 *     pmicwd                        the PMIC and thermal (AFP) watchdogs, slave 0: 0x804 0x805
 *                                   0x854..0x857 0x86B 0x1604 0x1605 0x1645 0x1646
 *
 * The predefined sets, tlmm, ssbi and pmicwd hold MSM8960 and PM8922 addresses, so they are
 * built only for a profile that says DEV_SOC_MSM8960; an MSM8974 profile gets spmi and its own
 * pmicwd; for another SoC the tool has alloc and peek, which read only what the caller names. It needs only TrustZone RAM from the profile,
 * so it may be built with a profile that is not complete yet (TIO_PARTIAL_PROFILE).
 *
 * There is no way to write a physical address or a register in this program. Every mapping of
 * a caller-chosen physical address goes through tio_map_ro() (PROT_READ|PROT_NOCACHE). The one
 * writable mapping is the anonymous buffer `alloc` asks the kernel for and fills with a pattern.
 * The one devctl is the PMIC "read byte" command (SSBI on the MSM8960, SPMI on the MSM8974).
 * No ThreadCtl, no I/O privilege.
 *
 * Exit: 0 ok, 1 usage, 2 a call failed (errno in the output), 3 negative result (alloc:
 *       not contiguous or mismatch after flush), 4 a read faulted, 5 unexpected signal,
 *       6 refused by a guard.
 */

#include <devctl.h>
#include <sys/neutrino.h>

#define TIO_PARTIAL_PROFILE
#include "../common/toolio.h"

#define PEEK_MAX_WORDS 4096u
#define ALLOC_MAX_MIB 64u
#define TLMM_LAST_GPIO 151u
#define SSBI_MAX_COUNT 64u

/* The command the stock PMIC client library sends for an SSBI single-byte read. */
#define DCMD_PMIC_SSBI_READ_BYTE __DIOTF(_DCMD_MISC, 0x64, uint32_t)
_Static_assert(DCMD_PMIC_SSBI_READ_BYTE == 0xC0040564u, "PMIC SSBI read-byte devctl");

/* The read the stock SPMI client (libspmi_client.so, and the copy inside /proc/boot/watchdog)
 * sends to /dev/spmi: a 28-byte header sent, the header and the data back. Its write is
 * 0x801C0501 and its read-modify-write 0xC01C050A; neither is in this program. */
#define SPMI_MAX_COUNT 64u
#define SPMI_MAX_SLAVE 15u
#define DCMD_SPMI_READ 0xC01C0502u

struct reg {
    uint32_t offset;
    const char *name;
};

static int usage(void)
{
    out("usage: physmem-read [-l logfile] [--risky] <command>\n"
        "  alloc [MiB=4]\n"
        "  peek <pa hex> <count> [4|1]\n");
#if defined(DEV_SOC_MSM8960)
    out("  wdt | smem | imem | rpm | gic\n"
        "  tlmm [first last]\n"
        "  ssbi <reg hex> [count]\n"
        "  pmicwd\n");
#endif
#if defined(DEV_SOC_MSM8974)
    out("  spmi <slave 0..15> <reg hex 0..ffff> [count 1..64]\n"
        "  pmicwd\n");
#endif
    return tio_end(1, "usage");
}

/* ---------- alloc ---------- */

static uint32_t pattern(uint32_t seed, uint32_t index)
{
    return seed ^ (index * 0x9E3779B1u);
}

/* Uncached view against the expected pattern. Returns 0, or -1 when a read faulted. */
static int compare(const struct tio_map *map, uint32_t seed, uint32_t words, const char *when)
{
    const volatile uint32_t *view = (const volatile uint32_t *)(const volatile void *)map->p;
    volatile uint32_t mismatches = 0, first = 0, at = 0;
    uint32_t start = tio_now_us(), elapsed;

    out("PHYSMEM alloc compare %s: reading 0x%08lx..0x%08lx uncached\n", when,
        (unsigned long)map->pa, (unsigned long)(map->pa + map->len - 1));
    if (TIO_GUARD()) {
        uint32_t i;

        for (i = 0; i < words; i++) {
            at = i;
            if (view[i] != pattern(seed, i)) {
                if (mismatches == 0)
                    first = i;
                mismatches++;
            }
        }
        TIO_UNGUARD();
    } else {
        out("PHYSMEM alloc compare %s: word %lu", when, (unsigned long)at);
        tio_report_fault();
        return -1;
    }
    elapsed = tio_now_us() - start;
    out("PHYSMEM alloc compare %s: mismatch_words=%lu of %lu", when, (unsigned long)mismatches,
        (unsigned long)words);
    if (mismatches)
        out(" first_word=%lu first_pa=0x%08lx", (unsigned long)first,
            (unsigned long)(map->pa + first * 4));
    out(" time_us=%lu\n", (unsigned long)elapsed);
    return mismatches ? 1 : 0;
}

/* The only writable mapping in the program. MAP_ANON is forced and the offset is 0, so the
 * kernel picks the memory: this cannot be aimed at a chosen physical address. */
__attribute__((noinline)) static void *alloc_anonymous(size_t length, int sharing)
{
    return mmap64(NULL, length, PROT_READ | PROT_WRITE, sharing | MAP_PHYS | MAP_ANON, NOFD, 0);
}

static int cmd_alloc(uint32_t mib)
{
    static const struct {
        int flags;
        const char *name;
    } variants[] = {
        { MAP_PRIVATE, "PHYS|ANON|PRIVATE" },
        { MAP_SHARED, "PHYS|ANON|SHARED" },
        { 0, "PHYS|ANON" },
    };
    uint32_t length = mib << 20, pages = length / TIO_PAGE, words = length / 4;
    uint32_t start, seed, breaks = 0, i, pa0;
    volatile uint32_t *buffer = MAP_FAILED;
    struct tio_map view;
    off64_t offset = 0;
    size_t contiguous = 0;
    int before, after, sync_result, sync_errno;
    size_t v;

    for (v = 0; v < sizeof(variants) / sizeof(variants[0]) && buffer == MAP_FAILED; v++) {
        out("PHYSMEM alloc mmap len=0x%lx prot=READ|WRITE flags=%s calling\n",
            (unsigned long)length, variants[v].name);
        start = tio_now_us();
        buffer = alloc_anonymous(length, variants[v].flags);
        if (buffer == MAP_FAILED)
            out("PHYSMEM alloc mmap failed errno=%d(%s)\n", errno, strerror(errno));
        else
            out("PHYSMEM alloc mmap ok va=0x%08lx time_us=%lu\n", (unsigned long)(uintptr_t)buffer,
                (unsigned long)(tio_now_us() - start));
    }
    if (buffer == MAP_FAILED)
        return tio_end(2, "ALLOC-FAILED");

    if (mem_offset64((const void *)buffer, NOFD, length, &offset, &contiguous) != 0) {
        out("PHYSMEM alloc mem_offset64 failed errno=%d(%s)\n", errno, strerror(errno));
        munmap((void *)buffer, length);
        return tio_end(2, "MEM-OFFSET-FAILED");
    }
    out("PHYSMEM alloc pa=0x%08lx%08lx len=0x%lx contig_len=0x%lx\n",
        (unsigned long)((uint64_t)offset >> 32), (unsigned long)(uint32_t)offset,
        (unsigned long)length, (unsigned long)contiguous);
    if ((uint64_t)offset + length > 0x100000000ull) {
        munmap((void *)buffer, length);
        return tio_end(3, "PA-ABOVE-4G");
    }
    pa0 = (uint32_t)offset;

    start = tio_now_us();
    for (i = 0; i < pages; i++) {
        off64_t page_offset = 0;
        size_t page_contiguous = 0;

        if (mem_offset64((const char *)buffer + (size_t)i * TIO_PAGE, NOFD, TIO_PAGE, &page_offset,
                         &page_contiguous) != 0) {
            out("PHYSMEM alloc page %lu mem_offset64 failed errno=%d(%s)\n", (unsigned long)i, errno,
                strerror(errno));
            munmap((void *)buffer, length);
            return tio_end(2, "MEM-OFFSET-FAILED");
        }
        if ((uint64_t)page_offset != (uint64_t)pa0 + (uint64_t)i * TIO_PAGE) {
            if (breaks < 8)
                out("PHYSMEM alloc page %lu pa=0x%08lx expected=0x%08lx\n", (unsigned long)i,
                    (unsigned long)(uint32_t)page_offset, (unsigned long)(pa0 + i * TIO_PAGE));
            breaks++;
        }
    }
    out("PHYSMEM alloc pages=%lu discontinuities=%lu contiguous=%s time_us=%lu\n",
        (unsigned long)pages, (unsigned long)breaks, breaks ? "no" : "yes",
        (unsigned long)(tio_now_us() - start));
    if (breaks) {
        munmap((void *)buffer, length);
        return tio_end(3, "NOT-CONTIGUOUS");
    }

    seed = tio_now_us() ^ ((uint32_t)getpid() << 16) ^ 0xA5C3F00Du;
    out("PHYSMEM alloc writing pattern seed=0x%08lx through the cached mapping (own buffer)\n",
        (unsigned long)seed);
    start = tio_now_us();
    for (i = 0; i < words; i++)
        buffer[i] = pattern(seed, i);
    out("PHYSMEM alloc pattern written time_us=%lu\n", (unsigned long)(tio_now_us() - start));

    if (tio_map_ro(pa0, length, &view) != 0) {
        munmap((void *)buffer, length);
        return tio_end(2, "REMAP-FAILED");
    }
    out("PHYSMEM alloc uncached view va=0x%08lx\n", (unsigned long)(uintptr_t)view.base);
    before = compare(&view, seed, words, "before-flush");

    out("PHYSMEM alloc msync flags=MS_SYNC|MS_CACHE_ONLY calling\n");
    start = tio_now_us();
    errno = 0;
    sync_result = msync((void *)buffer, length, MS_SYNC | MS_CACHE_ONLY);
    sync_errno = errno;
    out("PHYSMEM alloc msync ret=%d errno=%d(%s) time_us=%lu\n", sync_result, sync_errno,
        sync_result ? strerror(sync_errno) : "-", (unsigned long)(tio_now_us() - start));
    after = before < 0 ? -1 : compare(&view, seed, words, "after-flush");

    tio_unmap(&view);
    if (munmap((void *)buffer, length) != 0)
        out("PHYSMEM alloc munmap failed errno=%d(%s)\n", errno, strerror(errno));
    else
        out("PHYSMEM alloc released\n");

    if (before < 0 || after < 0)
        return tio_end(4, "READ-FAULT");
    if (after)
        return tio_end(3, "MISMATCH-AFTER-FLUSH");
    return tio_end(0, before ? "ALLOC-OK flush-needed" : "ALLOC-OK no-mismatch-before-flush");
}

/* ---------- peek and the predefined sets ---------- */

static int cmd_peek(uint32_t pa, uint32_t count, int width)
{
    struct tio_map map;
    uint32_t i, value;

    int mapped = tio_map_ro(pa, count * (uint32_t)width, &map);

    if (mapped != 0)
        return tio_end(tio_map_rc(mapped), tio_map_verdict(mapped));
    for (i = 0; i < count; i++) {
        if (tio_read(&map, pa + i * (uint32_t)width, width, "peek", &value) != 0) {
            tio_unmap(&map);
            return tio_end(4, "READ-FAULT");
        }
        out("\n");
    }
    tio_unmap(&map);
    return tio_end(0, "PEEK-OK");
}

#if defined(DEV_SOC_MSM8960)
/* ---------- MSM8960 and PM8922 only: fixed addresses ---------- */

static const char *block_verdict(int rc, const char *ok)
{
    return rc == 0 ? ok : rc == 4 ? "READ-FAULT" : rc == 6 ? "REFUSED" : "MAP-FAILED";
}

/* Reads the listed offsets of one block. values[] receives them. Returns an exit code. */
static int read_block(uint32_t base, uint32_t length, const struct reg *regs, size_t count,
                      uint32_t *values)
{
    struct tio_map map;
    size_t i;
    int mapped = tio_map_ro(base, length, &map);

    if (mapped != 0)
        return tio_map_rc(mapped);
    for (i = 0; i < count; i++) {
        if (tio_read(&map, base + regs[i].offset, 4, regs[i].name, &values[i]) != 0) {
            tio_unmap(&map);
            return 4;
        }
        out("\n");
    }
    tio_unmap(&map);
    return 0;
}

static void ticks_line(const char *name, uint32_t ticks)
{
    out("PHYSMEM wdt %s ticks=%lu = %lu.%03lu s at 32768 Hz\n", name, (unsigned long)ticks,
        (unsigned long)(ticks / 32768u), (unsigned long)((ticks % 32768u) * 1000u / 32768u));
}

static int cmd_wdt(void)
{
    /* 0x38 (WDT0_RST, the pet register) is deliberately absent. */
    static const struct reg regs[] = {
        { 0x00, "wdt+0x00(unnamed; BB writes 0x10)" }, { 0x40, "WDT0_EN" },
        { 0x44, "WDT0_STS" },                          { 0x48, "wdt+0x48(unnamed; BB writes 0x0A)" },
        { 0x4C, "WDT0_BARK_TIME" },                    { 0x5C, "WDT0_BITE_TIME" },
        { 0x88, "wdt+0x88(unnamed; BB tests bit24)" },
    };
    uint32_t values[sizeof(regs) / sizeof(regs[0])];
    int rc = read_block(0x0208A000u, 0x90, regs, sizeof(regs) / sizeof(regs[0]), values);

    if (rc)
        return tio_end(rc, block_verdict(rc, ""));
    out("PHYSMEM wdt EN=%lu (stock daemon: 1)\n", (unsigned long)(values[1] & 1));
    ticks_line("BARK (stock 0x18FF38)", values[4]);
    ticks_line("BITE (stock 0x1B7F24)", values[5]);
    out("PHYSMEM wdt +0x88 bit24=%lu\n", (unsigned long)(values[6] >> 24 & 1));
    return tio_end(0, "WDT-OK");
}

static int cmd_smem(void)
{
    /* Layout from msm-3.4 smd_private.h struct smem_shared: proc_comm[4], version[32], heap_info. */
    static const char *const comm[] = { "command", "status", "data1", "data2" };
    static const char *const heap[] = { "heap_info.initialized", "heap_info.free_offset",
                                        "heap_info.heap_remaining", "heap_info.reserved" };
    const uint32_t base = 0x80000000u;
    struct tio_map map;
    char label[48];
    uint32_t value, i;

    if (tio_map_ro(base, 0xD0, &map) != 0)
        return tio_end(2, "MAP-FAILED");
    for (i = 0; i < 52; i++) {
        if (i < 16)
            snprintf(label, sizeof(label), "proc_comm[%lu].%s", (unsigned long)(i / 4), comm[i % 4]);
        else if (i < 48)
            snprintf(label, sizeof(label), "version[%lu]", (unsigned long)(i - 16));
        else
            snprintf(label, sizeof(label), "%s", heap[i - 48]);
        if (tio_read(&map, base + i * 4, 4, label, &value) != 0) {
            tio_unmap(&map);
            return tio_end(4, "READ-FAULT");
        }
        out("\n");
    }
    tio_unmap(&map);
    return tio_end(0, "SMEM-OK");
}

static int cmd_imem(void)
{
    /* +0x00/+0x04 are the Linux download-mode cookies (restart.c); asinfo shared_imem/resetcause
     * starts at +0x08. Read only. */
    static const struct reg regs[] = {
        { 0x00, "imem+0x00(dload magic 1)" }, { 0x04, "imem+0x04(dload magic 2)" },
        { 0x08, "imem+0x08(resetcause)" },    { 0x0C, "imem+0x0c" },
        { 0x10, "imem+0x10" },                { 0x14, "imem+0x14" },
        { 0x18, "imem+0x18" },                { 0x1C, "imem+0x1c" },
    };
    uint32_t values[sizeof(regs) / sizeof(regs[0])];
    int rc = read_block(0x2A03F000u, 0x20, regs, sizeof(regs) / sizeof(regs[0]), values);

    if (rc)
        return tio_end(rc, block_verdict(rc, ""));
    out("PHYSMEM imem dload cookies %s (Linux sets 0xE47B337D / 0xCE14091A for download mode)\n",
        values[0] == 0 && values[1] == 0 ? "both zero" : "NOT both zero");
    return tio_end(0, "IMEM-OK");
}

static int cmd_rpm(void)
{
    static const struct reg regs[] = {
        { 0x00, "rpm+0x00" }, { 0x04, "rpm+0x04" }, { 0x08, "rpm+0x08" }, { 0x0C, "rpm+0x0c" },
    };
    uint32_t values[sizeof(regs) / sizeof(regs[0])];
    int rc = read_block(0x00108000u, 0x10, regs, sizeof(regs) / sizeof(regs[0]), values);

    return tio_end(rc, block_verdict(rc, "RPM-OK"));
}

static int cmd_gic(void)
{
    /* GICC_IAR (0x0C) is deliberately absent: reading it acknowledges an interrupt. */
    static const struct reg distributor[] = {
        { 0x000, "GICD_CTLR" },       { 0x004, "GICD_TYPER" },      { 0x100, "GICD_ISENABLER0" },
        { 0x104, "GICD_ISENABLER1" }, { 0x108, "GICD_ISENABLER2" }, { 0x10C, "GICD_ISENABLER3" },
        { 0x110, "GICD_ISENABLER4" }, { 0x114, "GICD_ISENABLER5" }, { 0x118, "GICD_ISENABLER6" },
        { 0x11C, "GICD_ISENABLER7" },
    };
    static const struct reg cpu[] = { { 0x00, "GICC_CTLR" }, { 0x04, "GICC_PMR" } };
    uint32_t values[sizeof(distributor) / sizeof(distributor[0])], cpu_values[2];
    int rc = read_block(0x02000000u, 0x120, distributor, sizeof(distributor) / sizeof(distributor[0]),
                        values);

    if (rc == 0) {
        out("PHYSMEM gic TYPER lines=%lu cpus=%lu\n", (unsigned long)(((values[1] & 0x1F) + 1) * 32),
            (unsigned long)((values[1] >> 5 & 7) + 1));
        rc = read_block(0x02002000u, 0x08, cpu, 2, cpu_values);
    }
    return tio_end(rc, block_verdict(rc, "GIC-OK"));
}

static int cmd_tlmm(uint32_t first, uint32_t last)
{
    static const char *const pulls[] = { "none", "down", "keeper", "up" };
    const uint32_t base = 0x00801000u;
    struct tio_map map;
    char label[24];
    uint32_t n, config, level;

    if (tio_map_ro(base + first * 0x10, (last - first + 1) * 0x10, &map) != 0)
        return tio_end(2, "MAP-FAILED");
    for (n = first; n <= last; n++) {
        snprintf(label, sizeof(label), "GPIO_CFG%lu", (unsigned long)n);
        if (tio_read(&map, base + n * 0x10, 4, label, &config) != 0)
            break;
        out("\n");
        snprintf(label, sizeof(label), "GPIO_IN_OUT%lu", (unsigned long)n);
        if (tio_read(&map, base + n * 0x10 + 4, 4, label, &level) != 0)
            break;
        out("\n");
        out("PHYSMEM tlmm gpio=%lu func=%lu dir=%s pull=%s drv=%lumA oe=%lu in=%lu out=%lu\n",
            (unsigned long)n, (unsigned long)(config >> 2 & 0xF), config >> 9 & 1 ? "out" : "in",
            pulls[config & 3], (unsigned long)(((config >> 6 & 7) + 1) * 2),
            (unsigned long)(config >> 9 & 1), (unsigned long)(level & 1),
            (unsigned long)(level >> 1 & 1));
    }
    tio_unmap(&map);
    if (n <= last)
        return tio_end(4, "READ-FAULT");
    return tio_end(0, "TLMM-OK");
}

/* ---------- PM8922 SSBI through /dev/pmic ---------- */

/* What stock pmic_ssbi_ReadByte puts on the wire: 8 bytes, id then 16-bit address. */
struct pmic_read_request {
    uint32_t id;
    uint16_t address;
    uint8_t unused[2];
};
_Static_assert(sizeof(struct pmic_read_request) == 8, "pmic read request");

/* The stock PMIC server switches the SSBI page with a register WRITE before
 * reading these addresses, so a "read" of them is not read-only. They are refused. */
static const char *ssbi_refusal(uint32_t address)
{
    if (address > 0x3FF)
        return "above 0x3FF";
    if (address == 0x330 || address == 0x339 || (address & 0xFF) == 0xFC)
        return "server writes a page-select register for 0x330, 0x339 and 0x..FC";
    return NULL;
}

static int cmd_ssbi(const uint32_t *addresses, const char *const *names, uint32_t count,
                    uint8_t *values)
{
    uint32_t i, done = 0;
    int fd, rc = 0;

    for (i = 0; i < count; i++) {
        const char *reason = ssbi_refusal(addresses[i]);

        if (reason) {
            out("PHYSMEM ssbi 0x%03lx refused: %s\n", (unsigned long)addresses[i], reason);
            return 6;
        }
    }
    /* O_RDWR like the stock client: the server verifies OCB read and write access (flags 0x419). */
    out("PHYSMEM ssbi open /dev/pmic O_RDWR calling\n");
    fd = open("/dev/pmic", O_RDWR);
    if (fd < 0) {
        out("PHYSMEM ssbi open failed errno=%d(%s)\n", errno, strerror(errno));
        return 2;
    }
    for (i = 0; i < count; i++) {
        struct pmic_read_request request = { 0xFFFFFFFFu, (uint16_t)addresses[i], { 0, 0 } };
        struct iovec send[1], reply[2];
        uint8_t value = 0;
        int status = -1, result;

        /* Same shape as the stock call: one 8-byte send part, an empty reply part, a 1-byte one. */
        send[0].iov_base = &request;
        send[0].iov_len = sizeof(request);
        reply[0].iov_base = NULL;
        reply[0].iov_len = 0;
        reply[1].iov_base = &value;
        reply[1].iov_len = 1;
        out("PHYSMEM ssbi 0x%03lx %s =", (unsigned long)addresses[i], names ? names[i] : "reg");
        result = devctlv(fd, (int)DCMD_PMIC_SSBI_READ_BYTE, 1, 2, send, reply, &status);
        if (result != 0) {
            out(" DEVCTL-FAILED ret=%d(%s)\n", result, strerror(result));
            rc = 2;
            break;
        }
        out(" 0x%02lx status=%d%s\n", (unsigned long)value, status, status ? " (server error)" : "");
        if (status) {
            rc = 2;
            break;
        }
        values[i] = value;
        done++;
    }
    close(fd);
    out("PHYSMEM ssbi read=%lu of %lu\n", (unsigned long)done, (unsigned long)count);
    return rc;
}

static int cmd_ssbi_range(uint32_t first, uint32_t count)
{
    uint32_t addresses[SSBI_MAX_COUNT];
    uint8_t values[SSBI_MAX_COUNT];
    uint32_t i;
    int rc;

    for (i = 0; i < count; i++)
        addresses[i] = first + i;
    rc = cmd_ssbi(addresses, NULL, count, values);
    return tio_end(rc, rc == 0 ? "SSBI-OK" : rc == 6 ? "REFUSED" : "SSBI-FAILED");
}

static int cmd_pmicwd(void)
{
    static const uint32_t addresses[] = { 0x2B1, 0x002, 0x0E8, 0x019, 0x01A, 0x01C, 0x218 };
    static const char *const names[] = {
        "TFT(thermal)-wdog-ctl",   "revision",  "HWREV_2(model)", "PMIC-wdog-pet/cfg",
        "PMIC-wdog-ctl",           "reg-0x01C", "CHG-wdog",
    };
    uint8_t values[sizeof(addresses) / sizeof(addresses[0])];
    int rc = cmd_ssbi(addresses, names, sizeof(addresses) / sizeof(addresses[0]), values);

    if (rc)
        return tio_end(rc, rc == 6 ? "REFUSED" : "SSBI-FAILED");
    out("PHYSMEM pmicwd 0x2B1=0x%02x enable(b7)=%u mode(b6)=%u b5=%u force(b4)=%u delay(b3:2)=%u "
        "pet(b1:0)=%u (expected 0xC6)\n",
        values[0], values[0] >> 7 & 1, values[0] >> 6 & 1, values[0] >> 5 & 1, values[0] >> 4 & 1,
        values[0] >> 2 & 3, values[0] & 3);
    out("PHYSMEM pmicwd revision=0x%x model=0x%02x (0x0A = PM8922)\n", values[1] & 0x0F, values[2]);
    out("PHYSMEM pmicwd 0x01A=0x%02x PMIC-wdog enable(b7)=%u; 0x019=0x%02x; 0x01C=0x%02x b3=%u; "
        "0x218=0x%02x\n",
        values[4], values[4] >> 7 & 1, values[3], values[5], values[5] >> 3 & 1, values[6]);
    return tio_end(0, "PMICWD-OK");
}
#endif /* DEV_SOC_MSM8960 */

#if defined(DEV_SOC_MSM8974)
/* ---------- PM8941 through /dev/spmi ---------- */

/* The header of the stock spmi_read(): slave id, a word every stock call sets to 0, register
 * address, byte count. The stock code leaves the last 12 bytes as they are; here they are 0. */
struct spmi_request {
    uint32_t slave;
    uint32_t zero;
    uint32_t address;
    uint32_t length;
    uint8_t unused[12];
};
_Static_assert(sizeof(struct spmi_request) == 0x1C, "SPMI request header");
_Static_assert(DCMD_SPMI_READ == (0xC0000000u | (sizeof(struct spmi_request) << 16) | (5u << 8) | 2u),
               "SPMI read devctl");

static int cmd_spmi(uint32_t slave, const uint32_t *addresses, const char *const *names, uint32_t count,
                    uint8_t *values)
{
    uint32_t i, done = 0;
    int fd, rc = 0;

    /* O_RDWR like the stock client (spmi_open: "Can't open device %s for RDWR"). */
    out("PHYSMEM spmi open /dev/spmi O_RDWR calling\n");
    fd = open("/dev/spmi", O_RDWR);
    if (fd < 0) {
        out("PHYSMEM spmi open failed errno=%d(%s)\n", errno, strerror(errno));
        return 2;
    }
    for (i = 0; i < count; i++) {
        struct spmi_request request;
        struct iovec send[1], reply[2];
        uint8_t value = 0;
        int status = -1, result;

        memset(&request, 0, sizeof(request));
        request.slave = slave;
        request.address = addresses[i];
        request.length = 1;
        /* The stock call's shape: the header sent; the header and one data part back. */
        send[0].iov_base = &request;
        send[0].iov_len = sizeof(request);
        reply[0].iov_base = &request;
        reply[0].iov_len = sizeof(request);
        reply[1].iov_base = &value;
        reply[1].iov_len = 1;
        out("PHYSMEM spmi s%lu 0x%04lx %s =", (unsigned long)slave, (unsigned long)addresses[i],
            names ? names[i] : "reg");
        result = devctlv(fd, (int)DCMD_SPMI_READ, 1, 2, send, reply, &status);
        if (result != 0) {
            out(" DEVCTL-FAILED ret=%d(%s)\n", result, strerror(result));
            rc = 2;
            break;
        }
        /* The status is the number of bytes read: stock spmi_read returns it, and the stock
         * watchdog program takes 1, the length asked for, as success. */
        out(" 0x%02lx status=%d%s\n", (unsigned long)value, status, status != 1 ? " (not 1 byte: error)" : "");
        if (status != 1) {
            rc = 2;
            break;
        }
        values[i] = value;
        done++;
    }
    close(fd);
    out("PHYSMEM spmi read=%lu of %lu\n", (unsigned long)done, (unsigned long)count);
    return rc;
}

static int cmd_spmi_range(uint32_t slave, uint32_t first, uint32_t count)
{
    uint32_t addresses[SPMI_MAX_COUNT];
    uint8_t values[SPMI_MAX_COUNT];
    uint32_t i;
    int rc;

    for (i = 0; i < count; i++)
        addresses[i] = first + i;
    rc = cmd_spmi(slave, addresses, NULL, count, values);
    return tio_end(rc, rc == 0 ? "SPMI-OK" : "SPMI-FAILED");
}

/* The two PM8941 watchdogs the stock watchdog program runs besides the AP watchdog, both in
 * slave 0, as it sets them:
 *   PMIC: the power-on block's (peripheral 0x08): bark 0x854 and bite 0x855 in seconds, reset
 *         type 0x856, enable 0x857 bit 7, pet 0x858. Its masks' bit 1 (watchdog -d 2).
 *   AFP:  the one it calls TFT on the Classic and whose bark it reports as the thermal
 *         watchdog's: enable 0x86B bit 7, bark and bite codes in 0x1645 (b1:0 and b3:2), 0x1646,
 *         pet 0x1644. Its masks' bit 2 (watchdog -d 4, as on the Classic).
 * The pet registers 0x858 and 0x1644 are never read. 0x804/0x805 and 0x1604/0x1605 are the two
 * peripherals' type and subtype. */
static int cmd_pmicwd_spmi(void)
{
    static const uint32_t addresses[] = { 0x804, 0x805, 0x854, 0x855, 0x856, 0x857,
                                          0x86B, 0x1604, 0x1605, 0x1645, 0x1646 };
    static const char *const names[] = {
        "PON-type", "PON-subtype", "PMIC-wdog-S1(bark)", "PMIC-wdog-S2(bite)", "PMIC-wdog-S2-ctl(reset-type)",
        "PMIC-wdog-S2-ctl2(enable)", "AFP-wdog-ctl(enable)", "AFP-block-type", "AFP-block-subtype",
        "AFP-wdog-timers", "AFP-wdog-0x46",
    };
    uint8_t values[sizeof(addresses) / sizeof(addresses[0])];
    int rc = cmd_spmi(0, addresses, names, sizeof(addresses) / sizeof(addresses[0]), values);

    if (rc)
        return tio_end(rc, "SPMI-FAILED");
    out("PHYSMEM pmicwd PON type=0x%02x subtype=0x%02x (0x01 = the power-on block)\n", values[0], values[1]);
    out("PHYSMEM pmicwd PMIC 0x857=0x%02x enable(b7)=%u; 0x854=0x%02x 0x855=0x%02x 0x856=0x%02x "
        "reset-type(b3:0)=%u (stock: bark 100 s, bite 1 s)\n",
        values[5], values[5] >> 7 & 1, values[2], values[3], values[4], values[4] & 0x0F);
    out("PHYSMEM pmicwd AFP 0x86B=0x%02x enable(b7)=%u; 0x1645=0x%02x bark-code(b1:0)=%u bite-code(b3:2)=%u "
        "0x1646=0x%02x; block type=0x%02x subtype=0x%02x (stock: bark code 3, bite code 1)\n",
        values[6], values[6] >> 7 & 1, values[9], values[9] & 3, values[9] >> 2 & 3, values[10], values[7],
        values[8]);
    return tio_end(0, "PMICWD-OK");
}
#endif /* DEV_SOC_MSM8974 */

int main(int argc, char **argv)
{
    int first = tio_begin("PHYSMEM", argc, argv);
    int count = argc - first;
    const char *command = count > 0 ? argv[first] : "";
    char **args = argv + first + 1;
    uint32_t a = 0, b = 0, width = 4;

    count--;
    if (strcmp(command, "alloc") == 0 && count <= 1) {
        a = 4;
        if (count == 1 && (tio_parse_u32(args[0], 0, &a) != 0 || a == 0 || a > ALLOC_MAX_MIB))
            return usage();
        return cmd_alloc(a);
    }
    if (strcmp(command, "peek") == 0 && (count == 2 || count == 3)) {
        if (tio_parse_u32(args[0], 16, &a) != 0 || tio_parse_u32(args[1], 0, &b) != 0 ||
            (count == 3 && tio_parse_u32(args[2], 0, &width) != 0) || (width != 4 && width != 1) ||
            b == 0 || b > PEEK_MAX_WORDS || (a & (width - 1)) || !tio_range_ok(a, b * width))
            return usage();
        return cmd_peek(a, b, (int)width);
    }
#if defined(DEV_SOC_MSM8960)
    if (strcmp(command, "wdt") == 0 && count == 0)
        return cmd_wdt();
    if (strcmp(command, "smem") == 0 && count == 0)
        return cmd_smem();
    if (strcmp(command, "imem") == 0 && count == 0)
        return cmd_imem();
    if (strcmp(command, "rpm") == 0 && count == 0)
        return cmd_rpm();
    if (strcmp(command, "gic") == 0 && count == 0)
        return cmd_gic();
    if (strcmp(command, "tlmm") == 0 && (count == 0 || count == 2)) {
        b = TLMM_LAST_GPIO;
        if (count == 2 && (tio_parse_u32(args[0], 0, &a) != 0 || tio_parse_u32(args[1], 0, &b) != 0 ||
                           a > b || b > TLMM_LAST_GPIO))
            return usage();
        return cmd_tlmm(a, b);
    }
    if (strcmp(command, "ssbi") == 0 && (count == 1 || count == 2)) {
        b = 1;
        if (tio_parse_u32(args[0], 16, &a) != 0 || (count == 2 && tio_parse_u32(args[1], 0, &b) != 0) ||
            b == 0 || b > SSBI_MAX_COUNT || a > 0x3FF)
            return usage();
        return cmd_ssbi_range(a, b);
    }
    if (strcmp(command, "pmicwd") == 0 && count == 0)
        return cmd_pmicwd();
#endif
#if defined(DEV_SOC_MSM8974)
    if (strcmp(command, "spmi") == 0 && (count == 2 || count == 3)) {
        uint32_t slave = 0;

        b = 1;
        if (tio_parse_u32(args[0], 0, &slave) != 0 || tio_parse_u32(args[1], 16, &a) != 0 ||
            (count == 3 && tio_parse_u32(args[2], 0, &b) != 0) || slave > SPMI_MAX_SLAVE || b == 0 ||
            b > SPMI_MAX_COUNT || a > 0xFFFF || a + b > 0x10000)
            return usage();
        return cmd_spmi_range(slave, a, b);
    }
    if (strcmp(command, "pmicwd") == 0 && count == 0)
        return cmd_pmicwd_spmi();
#endif
    return usage();
}
