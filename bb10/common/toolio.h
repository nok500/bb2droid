/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * toolio.h — shared by the BB10-side command-line tools (physmem-read, pmem-object, handoff-loader).
 *
 * Unbuffered line output (+ optional O_SYNC log), SIGSEGV/SIGBUS/SIGILL guard, argument
 * parsing, and the ONLY way these tools map an arbitrary physical address for reading:
 * tio_map_ro(), which is PROT_READ|PROT_NOCACHE and nothing else. Nothing in this header
 * creates a writable physical mapping.
 */
#ifndef TOOLIO_H
#define TOOLIO_H

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "device-profile.h"

/* A profile that is not complete (devices/<device>/bb10/device-profile.h says so) stops the build
 * of every tool, unless the tool defines TIO_PARTIAL_PROFILE before this file: it then needs only
 * TrustZone RAM from here, and checks the values it uses itself. A tool with device registers
 * built into its code never defines it. */
#if !defined(DEV_PROFILE_COMPLETE) || (DEV_PROFILE_COMPLETE != 1 && !defined(TIO_PARTIAL_PROFILE))
#error "the device profile is not complete, and this tool needs all of it (devices/<device>/README.md)"
#endif
#if !defined(DEV_TZ_RAM_FIRST) || !defined(DEV_TZ_RAM_LAST)
#error "the device profile lacks TrustZone RAM (DEV_TZ_RAM_FIRST, DEV_TZ_RAM_LAST)"
#endif

#define TIO_PAGE 0x1000u

/* TrustZone RAM (asinfo "tz"). A non-secure read may raise an external abort, so the
 * tools refuse to read it unless --risky is given. */
#define TIO_TZ_FIRST DEV_TZ_RAM_FIRST /* devices/<device>/bb10/device-profile.h */
#define TIO_TZ_LAST DEV_TZ_RAM_LAST

static const char *tio_tag = "TOOLIO";
static int tio_log = -1;
static int tio_risky;
static sigjmp_buf tio_jmp;
static volatile sig_atomic_t tio_armed;
static volatile sig_atomic_t tio_sig;
static volatile sig_atomic_t tio_code;
static volatile uintptr_t tio_addr;

static void tio_put(const char *text, size_t size)
{
    /* Unbuffered on purpose: the last step reached must survive a hang or a reset. */
    (void)write(1, text, size);
    if (tio_log >= 0)
        (void)write(tio_log, text, size);
}

__attribute__((format(printf, 1, 2)))
static void out(const char *format, ...)
{
    char line[400];
    va_list args;
    int size;

    va_start(args, format);
    size = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (size < 0)
        return;
    if ((size_t)size >= sizeof(line))
        size = sizeof(line) - 1;
    tio_put(line, (size_t)size);
}

static void tio_on_fault(int sig, siginfo_t *info, void *context)
{
    static const char fatal[] = "\nFATAL unexpected signal outside a guarded access, rc=5\n";

    (void)context;
    tio_sig = sig;
    tio_code = info ? info->si_code : 0;
    tio_addr = info ? (uintptr_t)info->si_addr : 0;
    if (tio_armed) {
        tio_armed = 0;
        siglongjmp(tio_jmp, 1);
    }
    tio_put(fatal, sizeof(fatal) - 1);
    _exit(5);
}

static void tio_install_handlers(void)
{
    static const int signals[] = { SIGILL, SIGSEGV, SIGBUS };
    struct sigaction action;
    size_t i;

    memset(&action, 0, sizeof(action));
    action.sa_sigaction = tio_on_fault;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        if (sigaction(signals[i], &action, NULL) != 0)
            out("%s sigaction sig=%d failed errno=%d\n", tio_tag, signals[i], errno);
}

/* if (TIO_GUARD()) { ...access...; TIO_UNGUARD(); } else { ...faulted, tio_sig is set... }
 * Locals written inside the guarded block and read after a fault must be volatile. */
#define TIO_GUARD() (tio_sig = 0, sigsetjmp(tio_jmp, 1) == 0 ? (tio_armed = 1, 1) : (tio_armed = 0, 0))
#define TIO_UNGUARD() (tio_armed = 0)

static const char *tio_signame(int sig)
{
    return sig == SIGILL ? "SIGILL" : sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" : "?";
}

static void tio_report_fault(void)
{
    out(" FAULT sig=%d(%s) si_code=%d si_addr=0x%08lx\n", (int)tio_sig, tio_signame(tio_sig),
        (int)tio_code, (unsigned long)tio_addr);
}

/* Whole-string unsigned parse. base 16 accepts an optional 0x; base 0 is decimal or 0x hex. */
static int tio_parse_u32(const char *text, int base, uint32_t *value)
{
    unsigned long long parsed;
    char *end;

    if (!text || !*text || *text == '-' || *text == '+' || *text == ' ')
        return -1;
    errno = 0;
    parsed = strtoull(text, &end, base);
    if (errno || *end || end == text || parsed > 0xFFFFFFFFull)
        return -1;
    *value = (uint32_t)parsed;
    return 0;
}

/* Monotonic microseconds, truncated to 32 bits: only differences are used (wraps after 71 min). */
static uint32_t tio_now_us(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 0;
    return (uint32_t)now.tv_sec * 1000000u + (uint32_t)now.tv_nsec / 1000u;
}

/* Consumes leading "-l <logfile>" and "--risky". Returns the index of the first other argument. */
static int tio_begin(const char *tag, int argc, char **argv)
{
    const char *log_path = NULL;
    int index = 1, i;

    tio_tag = tag;
    while (index < argc) {
        if (strcmp(argv[index], "-l") == 0 && index + 1 < argc) {
            log_path = argv[index + 1];
            index += 2;
        } else if (strcmp(argv[index], "--risky") == 0) {
            tio_risky = 1;
            index++;
        } else {
            break;
        }
    }
    if (log_path) {
        tio_log = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0644);
        if (tio_log < 0)
            out("%s log open failed path=%s errno=%d(%s), stdout only\n", tag, log_path, errno,
                strerror(errno));
    }
    out("%s begin pid=%d uid=%d euid=%d time=%ld log=%s risky=%d args=", tag, (int)getpid(),
        (int)getuid(), (int)geteuid(), (long)time(NULL), log_path ? log_path : "-", tio_risky);
    for (i = index; i < argc; i++)
        out("%s%s", i == index ? "" : " ", argv[i]);
    out("\n");
    tio_install_handlers();
    return index;
}

static int tio_end(int rc, const char *verdict)
{
    out("%s RESULT rc=%d %s\n", tio_tag, rc, verdict);
    if (tio_log >= 0)
        close(tio_log);
    return rc;
}

struct tio_map {
    void *base;                /* page-aligned mapping */
    size_t span;               /* mapped bytes */
    uint32_t pa;               /* first requested physical address */
    uint32_t len;              /* requested bytes */
    const volatile uint8_t *p; /* points at pa */
};

static int tio_range_ok(uint32_t pa, uint32_t len)
{
    return len != 0 && (uint64_t)pa + len <= 0x100000000ull;
}

static int tio_overlaps(uint32_t pa, uint32_t len, uint32_t first, uint32_t last)
{
    return pa <= last && (uint64_t)pa + len - 1 >= first;
}

/*
 * Read-only, uncached mapping of physical memory. Same call libc's mmap_device_memory() makes
 * (flags | MAP_PHYS | MAP_SHARED, fd NOFD, offset = physical address) with prot fixed to
 * PROT_READ | PROT_NOCACHE. Mapping does not touch the device; only the reads that follow do.
 * Returns 0, -1 when mmap failed, -2 when a guard refused the range.
 */
__attribute__((noinline)) static int tio_map_ro(uint32_t pa, uint32_t len, struct tio_map *map)
{
    uint32_t page = pa & ~(TIO_PAGE - 1);
    uint64_t span = (((uint64_t)pa + len + TIO_PAGE - 1) & ~(uint64_t)(TIO_PAGE - 1)) - page;
    void *va;

    memset(map, 0, sizeof(*map));
    if (!tio_range_ok(pa, len)) {
        out("%s map-ro pa=0x%08lx len=0x%lx rejected: range wraps or is empty\n", tio_tag,
            (unsigned long)pa, (unsigned long)len);
        return -2;
    }
    if (!tio_risky && tio_overlaps(pa, len, TIO_TZ_FIRST, TIO_TZ_LAST)) {
        out("%s map-ro pa=0x%08lx len=0x%lx rejected: overlaps TrustZone RAM 0x%08lx-0x%08lx "
            "(a read may abort; pass --risky to try)\n",
            tio_tag, (unsigned long)pa, (unsigned long)len, (unsigned long)TIO_TZ_FIRST,
            (unsigned long)TIO_TZ_LAST);
        return -2;
    }
    out("%s map-ro pa=0x%08lx len=0x%lx prot=READ|NOCACHE flags=PHYS|SHARED calling\n", tio_tag,
        (unsigned long)page, (unsigned long)span);
    va = mmap64(NULL, (size_t)span, PROT_READ | PROT_NOCACHE, MAP_PHYS | MAP_SHARED, NOFD,
                (off64_t)page);
    if (va == MAP_FAILED) {
        out("%s map-ro failed errno=%d(%s)\n", tio_tag, errno, strerror(errno));
        return -1;
    }
    map->base = va;
    map->span = (size_t)span;
    map->pa = pa;
    map->len = len;
    map->p = (const volatile uint8_t *)va + (pa - page);
    return 0;
}

/* Exit code for a tio_map_ro() failure: 2 call failed, 6 refused. */
static int tio_map_rc(int result)
{
    return result == -2 ? 6 : 2;
}

__attribute__((unused)) static const char *tio_map_verdict(int result)
{
    return result == -2 ? "REFUSED" : "MAP-FAILED";
}

static void tio_unmap(struct tio_map *map)
{
    if (map->base && munmap(map->base, map->span) != 0)
        out("%s munmap failed errno=%d(%s)\n", tio_tag, errno, strerror(errno));
    map->base = NULL;
}

/* One guarded read. The address goes out before the access, the value after it; the caller
 * finishes the line. */
__attribute__((unused)) static int tio_read(const struct tio_map *map, uint32_t pa, int width, const char *label,
                    uint32_t *value)
{
    volatile uint32_t result = 0;
    const volatile uint8_t *at;

    if (pa < map->pa || (uint64_t)pa + (uint32_t)width > (uint64_t)map->pa + map->len ||
        (pa & ((uint32_t)width - 1))) {
        out("%s rd 0x%08lx %s rejected: outside the mapping or misaligned\n", tio_tag,
            (unsigned long)pa, label);
        return -1;
    }
    at = map->p + (pa - map->pa);
    out("%s rd 0x%08lx %s =", tio_tag, (unsigned long)pa, label);
    if (TIO_GUARD()) {
        if (width == 4)
            result = *(const volatile uint32_t *)(const volatile void *)at;
        else
            result = *at;
        TIO_UNGUARD();
    } else {
        tio_report_fault();
        return -1;
    }
    if (width == 4)
        out(" 0x%08lx", (unsigned long)result);
    else
        out(" 0x%02lx", (unsigned long)result);
    *value = result;
    return 0;
}

#endif
