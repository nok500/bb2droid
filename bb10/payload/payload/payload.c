/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */

/*
 * payload.c — the payload after start.S: trace channels, watchdog, timed waits,
 * relocation and the jump. Runs on CPU0 with the MMU off, in SVC mode, on the blob's own stack.
 *
 * What it writes, all of it:
 *   - its own memory [base, base + mem_size)
 *   - the word page, the text log and the ring half named in the header (after the checks below)
 *   - the relocation destinations named in the header (after the checks below)
 *   - the KPSS watchdog: RST <- 1 (pet), and the BlackBerry reprogram sequence only when a flag
 *     asks for it. No other device register. The KPSS base is a constant of this file, not a
 *     header value: the header can only switch it off. An MSM8974 build (PAYLOAD_SOC_MSM8974)
 *     writes only RST <- 1 of its AP watchdog page and has no reprogram sequence; it reads its
 *     clock, the MPM sleep counter, from a second page it never writes.
 *   - (PAYLOAD_TZ builds, F_TZ_PET) the first TZ_BUF_BYTES of the stock SCM buffer page the loader
 *     names in its token table, after the checks of tz_page_ok(), followed by `smc`
 * A write target must lie in [H_RAM_LO, H_RAM_LAST], outside every deny range of the header and
 * outside the blob. The forbidden addresses are therefore header data written by make-payload.py and
 * never constants of this code (build.sh checks the machine code for them).
 *
 * No division, no 64-bit arithmetic, no library call, no pointer stored in data.
 */
#include "payload.h"

/* The timer and watchdog registers of the SoC the build is for. On the MSM8960 one KPSS block
 * holds both: the DGT timer and the AP watchdog. On the MSM8974 the AP watchdog has a page of its
 * own and the clock is the MPM sleep counter in another; it has no enable or match register and
 * wraps at 2^32, which the unsigned difference in time_poll() handles with a period of 0. */
#ifdef PAYLOAD_SOC_MSM8974
#define SOC_WDT_BASE M74_WDT_BASE
#define SOC_WDT_RST M74_WDT_RST
#define SOC_WDT_EN M74_WDT_EN
#define SOC_WDT_STS M74_WDT_STS
#define SOC_WDT_BARK M74_WDT_BARK
#define SOC_WDT_BITE M74_WDT_BITE
#define SOC_CLOCK_COUNT(kpss) (M74_MPM_BASE + M74_MPM_COUNT)
#else
#define SOC_WDT_BASE KPSS_BASE
#define SOC_WDT_RST KPSS_WDT_RST
#define SOC_WDT_EN KPSS_WDT_EN
#define SOC_WDT_STS KPSS_WDT_STS
#define SOC_WDT_BARK KPSS_WDT_BARK
#define SOC_WDT_BITE KPSS_WDT_BITE
#define SOC_CLOCK_COUNT(kpss) ((kpss) + KPSS_DGT_COUNT)
#endif

#pragma GCC visibility push(hidden)

typedef unsigned int u32;
typedef unsigned char u8;

u32 payload_set_vectors(u32 address);
void payload_icache_inval(void);
u32 payload_mpidr(void);
u32 payload_cpsr(void);
void payload_jump(u32 entry, u32 r0, u32 r1, u32 r2) __attribute__((noreturn));
void payload_spin(void) __attribute__((noreturn));     /* assembly: an endless loop the compiler cannot drop */
extern const char payload_vectors[];
#ifdef PAYLOAD_TZ
u32 payload_smc(u32 cmd_pa, u32 most, u32 *used);
#define MY_VERSION PAYLOAD_VERSION_TZ
#define MY_FLAGS TZ_KNOWN_MASK
#else
#define MY_VERSION PAYLOAD_VERSION
#define MY_FLAGS F_KNOWN_MASK
#endif
void payload_main(u32 base, u32 cpsr, u32 sctlr, u32 mem_size) __attribute__((noreturn));
void payload_exception(u32 vector, u32 lr, u32 spsr) __attribute__((noreturn));

static struct {
    u32 base, mem;                              /* the blob */
    u32 words;                                  /* word page, 0 = off */
    u32 log, log_len, log_at, log_state;         /* text log, 0 = off */
    u32 ring, ring_size, ring_left, ring_started, ring_err;
    u32 kpss;                                   /* KPSS_BASE or 0 */
    u32 tstate, tprev, tacc, tpm, period, ms, same, stuck_limit, cap, glitches, capped;
    u32 seq, nrec, pets, nest;
#ifdef PAYLOAD_TZ
    u32 tz_on, tz_tab, tz_pa, tz_pets, tz_sent, tz_ok, tz_due;
#endif
} S;                                            /* .bss: above the file image, zeroed by payload_main */

static inline u32 rd32(u32 address) { return *(volatile u32 *)address; }
static inline void wr32(u32 address, u32 value) { *(volatile u32 *)address = value; }
static inline u32 rd8(u32 address) { return *(volatile u8 *)address; }
static inline void wr8(u32 address, u32 value) { *(volatile u8 *)address = (u8)value; }
static inline u32 H(u32 offset) { return rd32(S.base + offset); }
static inline u32 rol1(u32 value) { return (value << 1) | (value >> 31); }

/* ------------------------------------------------------------------ checksum */

static u32 sum_words(u32 h, u32 address, u32 words, u32 skip)
{
    for (; words; words--, address += 4)
        h = rol1(h) + (address == skip ? 0 : rd32(address));
    return h;
}

/* Checksum of a relocation segment: the same sum, a trailing 1..3 bytes padded with zeros. */
static u32 sum_bytes(u32 address, u32 len)
{
    u32 h = sum_words(0, address, len >> 2, 0xFFFFFFFF), tail = len & 3, word = 0, i;
    if (tail) {
        address += len & ~3u;
        for (i = 0; i < tail; i++)
            word |= rd8(address + i) << (8 * i);
        h = rol1(h) + word;
    }
    return h;
}

/* ------------------------------------------------------------------ address rules */

static u32 hits(u32 a_first, u32 a_last, u32 b_first, u32 b_last)
{
    return a_first <= b_last && b_first <= a_last;
}

/* [first, last] may be written: RAM window, no deny range, not the blob. */
static u32 writable(u32 first, u32 last)
{
    u32 i, n = H(H_NDENY), at = S.base + H_DENY;
    if (last < first || first < H(H_RAM_LO) || last > H(H_RAM_LAST))
        return 0;
    if (hits(first, last, S.base, S.base + S.mem - 1))
        return 0;
    for (i = 0; i < n; i++, at += DENY_SIZE)
        if (hits(first, last, rd32(at), rd32(at + 4)))
            return 0;
    return 1;
}

static u32 header_ok(u32 mem_size)
{
    u32 base = S.base, file = H(H_FILE_SIZE), h, i, n, at;
    if (H(H_MAGIC0) != PAYLOAD_MAGIC0 || H(H_MAGIC1) != PAYLOAD_MAGIC1 || H(H_VERSION) != MY_VERSION ||
        H(H_HDR_SIZE) != PAYLOAD_HDR_SIZE || H(H_MEM_SIZE) != mem_size)
        return 0;
    if ((file & 3) || file < PAYLOAD_HDR_SIZE || file > mem_size || mem_size > 0x40000 || (base & 0xFFF))
        return 0;
    h = sum_words(0, base, H_RT >> 2, base + H_CHECKSUM);
    h = sum_words(h, base + PAYLOAD_HDR_SIZE, (file - PAYLOAD_HDR_SIZE) >> 2, 0xFFFFFFFF);
    if (h != H(H_CHECKSUM))
        return 0;
    if ((H(H_FLAGS) & ~MY_FLAGS) || H(H_NSEG) > MAX_SEG || H(H_NDENY) > MAX_DENY ||
        H(H_SEG_OFF) != H_SEG || H(H_DENY_OFF) != H_DENY || H(H_RT_OFF) != H_RT ||
        H(H_RT_SIZE_F) != H_RT_SIZE)
        return 0;
    if (H(H_KPSS_BASE) != 0 && H(H_KPSS_BASE) != SOC_WDT_BASE)
        return 0;
#ifdef PAYLOAD_TZ
    /* the last deny slot is the buffer window: it must not also count as a deny range, and the
     * token table must fit between the file image and the state block */
    if ((H(H_FLAGS) & F_TZ_PET) && (H(H_NDENY) >= MAX_DENY || mem_size - file < TZ_TAB_BYTES))
        return 0;
#endif
    /* the blob itself must sit in the RAM window and outside every deny range */
    if (base + mem_size - 1 < base || base < H(H_RAM_LO) || base + mem_size - 1 > H(H_RAM_LAST))
        return 0;
    n = H(H_NDENY);
    for (i = 0, at = base + H_DENY; i < n; i++, at += DENY_SIZE)
        if (hits(base, base + mem_size - 1, rd32(at), rd32(at + 4)))
            return 0;
    return 1;
}

/* ------------------------------------------------------------------ time */

static void time_init(void)
{
    u32 kpss = S.kpss, enable;
    S.stuck_limit = H(H_STUCK_LIMIT);
    S.cap = H(H_ITER_CAP_PER_MS);
    if (!kpss) {
        S.tstate = TMR_NONE;
        return;
    }
#ifdef PAYLOAD_SOC_MSM8974
    enable = 1;                                 /* the MPM counter always runs */
    S.tpm = H(H_TICKS_PER_MS);
    S.period = H(H_TIMER_PERIOD);
#else
    enable = rd32(kpss + KPSS_DGT_EN);
    S.tpm = H(H_TICKS_PER_MS);
    S.period = H(H_TIMER_PERIOD);
    if (!S.period && (enable & 2))              /* clear-on-match: the count wraps at MATCH */
        S.period = rd32(kpss + KPSS_DGT_MATCH);
#endif
    if (!(enable & 1) || !S.tpm) {
        S.tstate = TMR_DISABLED;
        return;
    }
    S.tprev = rd32(SOC_CLOCK_COUNT(kpss));
}

/* One timer read. Ticks since the previous read are accumulated; a count below the previous one
 * means one wrap of a clear-on-match timer (the period is added). A step above 128 ms cannot come
 * from this loop: it is counted and ignored, so a wrong period makes waits longer by one poll per
 * wrap, never shorter by a jump. */
static void time_poll(void)
{
    u32 now, prev = S.tprev, delta, tpm = S.tpm;
    if (S.tstate)
        return;
    now = rd32(SOC_CLOCK_COUNT(S.kpss));
    if (now == prev) {
        if (++S.same >= S.stuck_limit)
            S.tstate = TMR_STUCK;
        return;
    }
    S.same = 0;
    S.tprev = now;
    delta = now - prev;
    if (now < prev)
        delta += S.period;
    if (delta > (tpm << 7)) {
        S.glitches++;
        return;
    }
    delta += S.tacc;
    while (delta >= tpm) {
        delta -= tpm;
        S.ms++;
    }
    S.tacc = delta;
}

/* Waits `ms` milliseconds of timer time. Returns 0, or TMR_* when the timer cannot be used (the
 * caller then stops petting: no clock, no pets). H_ITER_CAP_PER_MS polls without a millisecond
 * passing force one, so a timer that moves but never adds up still ends the wait. */
static u32 wait_ms(u32 ms)
{
    u32 target = S.ms + ms, last = S.ms, left = S.cap;
    for (;;) {
        time_poll();
        if (S.tstate)
            return S.tstate;
        if ((int)(S.ms - target) >= 0)
            return 0;
        if (S.ms != last) {
            last = S.ms;
            left = S.cap;
        } else if (--left == 0) {
            S.capped++;
            S.ms++;
            S.tacc = 0;
            last = S.ms;
            left = S.cap;
        }
    }
}

/* ------------------------------------------------------------------ watchdog */

static void wdt_pet(void)
{
    if (S.kpss) {
        wr32(S.kpss + SOC_WDT_RST, 1);
        S.pets++;
    }
}

/* The order in which the stock BB10 software reprograms this watchdog. Only a
 * bite-first setting is accepted: a bark would go through TrustZone. Returns 1 when written. */
static u32 wdt_program(u32 bark, u32 bite)
{
    u32 kpss = S.kpss;
#ifdef PAYLOAD_SOC_MSM8974
    (void)kpss;
    (void)bark;
    (void)bite;
    return 0;                                   /* the stock MSM8974 sequence is not known */
#else
    if (!kpss || !bite || bark <= bite)
        return 0;
    wr32(kpss + KPSS_UNK00, 0x10);
    wr32(kpss + KPSS_WDT_EN, 0);
    wr32(kpss + KPSS_WDT_RST, 1);
    wr32(kpss + KPSS_WDT_BARK, bark);
    wr32(kpss + KPSS_WDT_BITE, bite);
    wr32(kpss + KPSS_WDT_EN, 1);
    return 1;
#endif
}

/* ------------------------------------------------------------------ trace */

static void aux(u32 index, u32 value)
{
    if (S.words)
        wr32(S.words + 4 * index, value);
}

static void ring_off(u32 why)
{
    S.ring = 0;
    S.ring_err = why;
    aux(AUX_RING_STATE, 0x100 | why);
}

/* One line into the kernel ring. The ring header is checked again every time: magic and buf_size
 * must be what they were at entry, buf_idx must be inside the buffer. Only data bytes and
 * buf_idx are written; buf_idx is written once, after the whole line. */
static void ring_line(const u8 *line, u32 len)
{
    u32 ring = S.ring, need = len + (S.ring_started ? 0 : 1), index, size = S.ring_size, i;
    if (!ring)
        return;
    if (S.ring_left < need) {
        ring_off(RING_E_BUDGET);
        return;
    }
    if (rd32(ring + RING_OFF_MAGIC) != H(H_RING_MAGIC) || rd32(ring + RING_OFF_SIZE) != size) {
        ring_off(RING_E_CHANGED);
        return;
    }
    index = rd32(ring + RING_OFF_IDX);
    if (index >= size) {
        ring_off(RING_E_INDEX);
        return;
    }
    if (!S.ring_started) {
        wr8(ring + RING_HDR + index, '\n');
        index = index + 1 >= size ? 0 : index + 1;
    }
    for (i = 0; i < len; i++) {
        wr8(ring + RING_HDR + index, line[i]);
        index = index + 1 >= size ? 0 : index + 1;
    }
    wr32(ring + RING_OFF_IDX, index);
    S.ring_started = 1;
    S.ring_left -= need;
}

/* One line into the text log: a plain ASCII area filled from its start, never wrapped. A NUL
 * follows the last line (the next line overwrites it), so older text behind it is cut off. */
static void log_line(const u8 *line, u32 len)
{
    u32 at = S.log_at, i;
    if (S.log_state != 1)
        return;
    if (len + 1 > S.log_len - at) {
        S.log_state = 2;
        aux(AUX_LOG_STATE, 2);
        return;
    }
    for (i = 0; i < len; i++)
        wr8(S.log + at + i, line[i]);
    wr8(S.log + at + len, 0);
    S.log_at = at + len;
    aux(AUX_LOG_AT, S.log_at);
}

static u32 fmt_text(u8 *line, u32 at, const char *text)
{
    while (*text)
        line[at++] = (u8)*text++;
    return at;
}

static u32 fmt_hex(u8 *line, u32 at, u32 value, u32 digits)
{
    u32 nibble;
    while (digits--) {
        nibble = (value >> (4 * digits)) & 0xF;
        line[at++] = (u8)(nibble + (nibble > 9 ? 'a' - 10 : '0'));
    }
    return at;
}

/* word[stage], the counters and the record first, word[W_LAST] last: W_LAST never names a stage
 * whose own slot is still missing. Every trace is a line of the text log; CR_RING adds the ring. */
static void trace(u32 stage, u32 value, u32 mode)
{
    u32 words = S.words, code = PAYLOAD_CODE | stage, record, at;
    u8 line[RING_LINE + 4];
    S.seq++;
    time_poll();
    if (words) {
        wr32(words + 4 * stage, code);
        wr32(words + 4 * W_SEQ, S.seq);
        wr32(words + 4 * W_MS, S.ms);
        wr32(words + 4 * W_TRAW, S.tprev);
        wr32(words + 4 * W_VALUE, value);
        if (mode & CR_RECORD) {
            record = words + 4 * (REC_BASE + 4 * (S.nrec & (NREC - 1)));
            wr32(record, code);
            wr32(record + 4, S.seq);
            wr32(record + 8, S.ms);
            wr32(record + 12, value);
            S.nrec++;
            wr32(words + 4 * W_NREC, S.nrec);
        }
        wr32(words + 4 * W_LAST, code);
    }
    if (S.log_state != 1 && !((mode & CR_RING) && S.ring))
        return;
    at = fmt_text(line, 0, "B2DH s=");
    at = fmt_hex(line, at, stage, 2);
    at = fmt_text(line, at, " n=");
    at = fmt_hex(line, at, S.seq, 4);
    at = fmt_text(line, at, " t=");
    at = fmt_hex(line, at, S.ms, 8);
    at = fmt_text(line, at, " v=");
    at = fmt_hex(line, at, value, 8);
    line[at++] = '\n';
    log_line(line, at);
    if (mode & CR_RING)
        ring_line(line, at);
}

static void channels_init(u32 flags)
{
    u32 words = H(H_WORDS_PA), ring = H(H_RING_PA), len = H(H_RING_LEN), size, i, why = 0, at;
    u32 log = H(H_LOG_PA), log_len = H(H_LOG_LEN);
    u8 line[16];
    if (words && !(words & 3) && H(H_WORDS_LEN) >= WORDS_BYTES &&
        writable(words, words + WORDS_BYTES - 1)) {
        S.words = words;
        if (flags & F_WORDS_CLEAR)
            for (i = 0; i < WORDS_BYTES; i += 4)
                if (i < 4 * W_LOADER_FIRST || i > 4 * W_LOADER_LAST)
                    wr32(words + i, 0);
        wr32(words + 4 * W_MAGIC, PAYLOAD_WORDS_MAGIC);
        if (H(H_RT_MAGIC) == PAYLOAD_RT_MAGIC)
            wr32(words + 4 * W_RUN_ID, H(H_RT_RUN_ID));
    }
    if (log) {
        if (log_len >= LOG_MIN && writable(log, log + log_len - 1) &&
            !(S.words && hits(log, log + log_len - 1, S.words, S.words + WORDS_BYTES - 1))) {
            S.log = log;
            S.log_len = log_len;
            S.log_state = 1;
            at = fmt_text(line, 0, "B2DH id=");
            at = fmt_hex(line, at, H(H_RT_MAGIC) == PAYLOAD_RT_MAGIC ? H(H_RT_RUN_ID) : 0, 8);
            line[at++] = '\n';
            log_line(line, at);
        } else {
            S.log_state = 3;
        }
        aux(AUX_LOG_STATE, S.log_state);
    }
    if (!ring)
        return;
    if ((ring & 3) || len < RING_HDR + 2 * RING_LINE || !writable(ring, ring + len - 1) ||
        (S.words && hits(ring, ring + len - 1, S.words, S.words + WORDS_BYTES - 1)) ||
        (S.log && hits(ring, ring + len - 1, S.log, S.log + S.log_len - 1))) {
        why = RING_E_RANGE;
    } else if (rd32(ring + RING_OFF_MAGIC) != H(H_RING_MAGIC)) {
        why = RING_E_MAGIC;
    } else {
        size = rd32(ring + RING_OFF_SIZE);
        if (size < 2 * RING_LINE || size > len - RING_HDR)
            why = RING_E_SIZE;
        else if (rd32(ring + RING_OFF_IDX) >= size)
            why = RING_E_INDEX;
        else {
            S.ring = ring;
            S.ring_size = size;
            S.ring_left = H(H_RING_BUDGET);
        }
    }
    S.ring_err = why;
    aux(AUX_RING_STATE, why ? 0x100 | why : 1);
}

/* ------------------------------------------------------------------ final wait */

/* No pets from here. Ticks keep the trace current so the last one tells when the reset came. */
static void final(u32 reason) __attribute__((noreturn));
static void final(u32 reason)
{
    u32 flags = H(H_FLAGS), start, tick = 0, countdown = 0, reported = 0, mode;
    u32 bark = H(H_WDT_BARK), bite = H(H_WDT_BITE);
    time_poll();
    start = S.ms;
    aux(AUX_MS_FINAL, start);
    trace(ST_FINAL, reason, CR_RECORD | CR_RING);
    if (S.tstate)
        trace(ST_E_TIMER, S.tstate, CR_RECORD | CR_RING);
    if ((flags & F_WDT_FINAL_REPROGRAM) && S.kpss && bite && bark > bite) {
        trace(ST_REPROG, bite, CR_RECORD | CR_RING);    /* written before the sequence */
        wdt_program(bark, bite);
    }
    for (;;) {
        if (wait_ms(H(H_FINAL_TICK_MS)))
            payload_spin();                                     /* no clock: wait for the stock bite */
        mode = 0;
        if (H(H_FINAL_RING_EVERY)) {
            if (!countdown) {
                mode = CR_RING;
                countdown = H(H_FINAL_RING_EVERY);
            }
            countdown--;
        }
        aux(AUX_TICKS, tick + 1);
        if (S.kpss)
            aux(AUX_WDT_STS_NOW, rd32(S.kpss + SOC_WDT_STS));
        trace(ST_TICK, tick, mode);
        tick++;
        if (!reported && S.ms - start >= H(H_FINAL_WAIT_MS)) {
            reported = 1;
            trace(ST_NOBITE, S.ms - start, CR_RECORD | CR_RING);
            if ((flags & F_WDT_FALLBACK) && S.kpss && bite && bark > bite) {
                trace(ST_FALLBACK, bite, CR_RECORD | CR_RING);
                wdt_program(bark, bite);
            }
        }
    }
}

/* ------------------------------------------------------------------ relocation */

static u32 seg(u32 index, u32 field) { return H(H_SEG + index * SEG_SIZE + field); }
static u32 seg_src(u32 index) { return H(H_RT_SEG_SRC + 4 * index); }

/* 0, or REL_E_* << 8 | segment. Nothing is copied unless the whole list passes. */
static u32 reloc_check(void)
{
    u32 n = H(H_NSEG), entry = H(H_ENTRY_PA), inside = 0, i, j, dst, src, len, dst_last, src_last;
    u32 base = S.base, blob_last = S.base + S.mem - 1;
    if (n > MAX_SEG)
        return REL_E_COUNT << 8;
    if (n && H(H_RT_MAGIC) != PAYLOAD_RT_MAGIC)
        return REL_E_RT << 8;
    for (i = 0; i < n; i++) {
        dst = seg(i, SEG_DST);
        len = seg(i, SEG_LEN);
        src = seg_src(i);
        dst_last = dst + len - 1;
        src_last = src + len - 1;
        if (!len || ((dst | src) & 3))
            return REL_E_ALIGN << 8 | i;
        if (dst_last < dst || !writable(dst, dst_last) ||
            (S.words && hits(dst, dst_last, S.words, S.words + WORDS_BYTES - 1)) ||
            (S.log && hits(dst, dst_last, S.log, S.log + S.log_len - 1)) ||
            (H(H_RING_PA) && hits(dst, dst_last, H(H_RING_PA), H(H_RING_PA) + H(H_RING_LEN) - 1)))
            return REL_E_DST << 8 | i;
        if (src_last < src || src < H(H_RAM_LO) || src_last > H(H_RAM_LAST) ||
            hits(src, src_last, base, blob_last))
            return REL_E_SRC << 8 | i;
        for (j = 0; j < i; j++) {
            u32 other = seg(j, SEG_DST), other_last = other + seg(j, SEG_LEN) - 1;
            if (hits(dst, dst_last, other, other_last))
                return REL_E_DSTDST << 8 | i;
            if (hits(src, src_last, other, other_last))     /* copy j would destroy source i */
                return REL_E_ORDER << 8 | i;
        }
        if (entry >= dst && entry <= dst_last)
            inside = 1;
    }
    if ((entry & 3) || (n ? !inside : !writable(entry, entry + 3)))
        return REL_E_ENTRY << 8 | n;
    return 0;
}

/* memmove for word-aligned addresses: forward when the destination is below the source,
 * backward otherwise. */
static void move(u32 dst, u32 src, u32 len)
{
    u32 words = len >> 2, tail = len & 3, i;
    if (dst == src)
        return;
    if (dst < src) {
        for (; words; words--, dst += 4, src += 4)
            wr32(dst, rd32(src));
        for (i = 0; i < tail; i++)
            wr8(dst + i, rd8(src + i));
    } else {
        dst += len;
        src += len;
        for (i = 0; i < tail; i++)
            wr8(--dst, rd8(--src));
        for (; words; words--) {
            dst -= 4;
            src -= 4;
            wr32(dst, rd32(src));
        }
    }
}

/* ------------------------------------------------------------------ TrustZone watchdog */
#ifdef PAYLOAD_TZ

/* The page the loader named may be written when it lies in the header's window and touches
 * nothing else this payload uses. A deny range that contains the whole window is the one the
 * window was cut out of; every other deny range still applies. */
static u32 tz_page_ok(u32 pa)
{
    u32 last = pa + TZ_PAGE - 1, lo = H(H_TZ_WIN_LO), hi = H(H_TZ_WIN_LAST), i, n, at, first, end;
    if ((pa & (TZ_PAGE - 1)) || last < pa || pa < lo || last > hi || pa < H(H_RAM_LO) || last > H(H_RAM_LAST))
        return 0;
    if (hits(pa, last, S.base, S.base + S.mem - 1) ||
        (S.words && hits(pa, last, S.words, S.words + WORDS_BYTES - 1)) ||
        (S.log && hits(pa, last, S.log, S.log + S.log_len - 1)) ||
        (H(H_RING_PA) && hits(pa, last, H(H_RING_PA), H(H_RING_PA) + H(H_RING_LEN) - 1)))
        return 0;
    for (i = 0, n = H(H_NDENY), at = S.base + H_DENY; i < n; i++, at += DENY_SIZE) {
        first = rd32(at);
        end = rd32(at + 4);
        if (hits(pa, last, first, end) && !(first <= lo && hi <= end))
            return 0;
    }
    for (i = 0, n = H(H_NSEG); i < n; i++)
        if (hits(pa, last, H(H_SEG + i * SEG_SIZE + SEG_DST),
                 H(H_SEG + i * SEG_SIZE + SEG_DST) + H(H_SEG + i * SEG_SIZE + SEG_LEN) - 1))
            return 0;
    return 1;
}

static void tz_fail(u32 why, u32 index, u32 state)
{
    S.tz_on = 0;
    aux(AUX_TZ_STATE, state);
    aux(AUX_ERR, why);
    trace(ST_E_TZ, why | index << 8, CR_RECORD | CR_RING);
}

/* Checks the loader's table once. Without a good table the run goes on with the AP watchdog
 * only (the trace then says why TrustZone ended it). */
static void tz_init(void)
{
    u32 tab = S.base + H(H_FILE_SIZE), n = rd32(tab + TZ_TAB_COUNT), pets = H(H_TZ_COUNT) & 0xFF, why = 0;
    if (rd32(tab + TZ_TAB_MAGIC) != PAYLOAD_TZ_MAGIC)
        why = TZ_E_MAGIC;
    else if (!n || n > TZ_MAX_TOKENS)
        why = TZ_E_COUNT;
    else if (sum_words(0, tab, (TZ_TAB_TOKENS + TZ_TOKEN_BYTES * n) >> 2, tab + TZ_TAB_SUM) != rd32(tab + TZ_TAB_SUM))
        why = TZ_E_SUM;
    else if (!tz_page_ok(rd32(tab + TZ_TAB_BUF_PA)))
        why = TZ_E_BUF;
    else if (!pets || pets > n || !(H(H_TZ_COUNT) >> 8))
        why = TZ_E_SCHEDULE;
    if (why) {
        tz_fail(why, 0, 0x100 | why);
        return;
    }
    S.tz_tab = tab;
    S.tz_pa = rd32(tab + TZ_TAB_BUF_PA);
    S.tz_pets = pets;
    S.tz_due = H(H_TZ_FIRST_MS);
    S.tz_on = 1;
    aux(AUX_TZ_STATE, 1);
    aux(AUX_TZ_PA, S.tz_pa);
    aux(AUX_TZ_NTOK, n);
    aux(AUX_TZ_COUNTER0, rd32(tab + TZ_TAB_COUNTER));
    aux(AUX_TZ_LEFT_MS, rd32(tab + TZ_TAB_LEFT_MS));
    aux(AUX_TZ_INFO, rd32(tab + TZ_TAB_INFO));
    aux(AUX_TZ_INFO + 1, rd32(tab + TZ_TAB_INFO + 4));
    trace(ST_TZ_TABLE, n, CR_RECORD | CR_RING);
}

/* One pet: the buffer contents the stock trustzone-msm8x60 manager sets up for this command
 * (token, length, header, command id, arguments; +0x18 and +0x1c are left as found), then its smc. ST_TZ_PRE is
 * the last thing written before the smc and ST_TZ_RET the first after it, so a call that never
 * comes back leaves ST_TZ_PRE as the last stage. The AP watchdog is petted on both sides.
 * No cache maintenance: the stock manager maps this buffer PROT_NOCACHE and does none either, and
 * with SCTLR.C = 0 every access here goes to RAM the same way. */
static void tz_pet(void)
{
    u32 pa = S.tz_pa, index = S.tz_sent, token = S.tz_tab + TZ_TAB_TOKENS + TZ_TOKEN_BYTES * index;
    u32 i, r0, used = 0, status, bad = 0;
    S.tz_due += H(H_TZ_PERIOD_MS);
    if (!index)
        for (i = 0; i < 8; i++)
            aux(AUX_TZ_PRE0 + i, rd32(pa + 4 * i));
    for (i = 0; i < TZ_TOKEN_BYTES; i += 4)
        wr32(pa + TZ_BUF_TOKEN + i, rd32(token + i));
    wr32(pa + TZ_BUF_HLEN, TZ_TOKEN_BYTES);
    wr32(pa + 0x00, TZ_SCM_LEN);
    wr32(pa + 0x04, TZ_SCM_BUF_OFF);
    wr32(pa + 0x08, TZ_SCM_RESP_OFF);
    wr32(pa + 0x0C, TZ_SCM_ID);
    wr32(pa + 0x10, pa + TZ_BUF_STATUS);
    wr32(pa + 0x14, TZ_SCM_ARG_LEN);
    for (i = 0; i < TZ_TOKEN_BYTES; i += 4)
        bad |= rd32(pa + TZ_BUF_TOKEN + i) ^ rd32(token + i);
    bad |= (rd32(pa + TZ_BUF_HLEN) ^ TZ_TOKEN_BYTES) | (rd32(pa + 0x00) ^ TZ_SCM_LEN) | (rd32(pa + 0x04) ^ TZ_SCM_BUF_OFF) |
           (rd32(pa + 0x08) ^ TZ_SCM_RESP_OFF) | (rd32(pa + 0x0C) ^ TZ_SCM_ID) | (rd32(pa + 0x10) ^ (pa + TZ_BUF_STATUS)) |
           (rd32(pa + 0x14) ^ TZ_SCM_ARG_LEN);
    if (bad) {
        tz_fail(TZ_E_READBACK, index, 2);
        return;
    }
    S.tz_sent = index + 1;
    aux(AUX_TZ_SENT, S.tz_sent);
    aux(AUX_TZ_COUNTER, rd32(S.tz_tab + TZ_TAB_COUNTER) + index);
    wdt_pet();
    time_poll();
    aux(AUX_TZ_LAST_MS, S.ms);
    trace(ST_TZ_PRE, index, CR_RECORD | CR_RING);
    r0 = payload_smc(pa, H(H_TZ_COUNT) >> 8, &used);
    aux(AUX_TZ_R0, r0);
    aux(AUX_TZ_TRIES, used);
    trace(ST_TZ_RET, r0, CR_RECORD | CR_RING);
    wdt_pet();
    for (i = 0; i < 8; i++)
        aux(AUX_TZ_POST + i, rd32(pa + 4 * i));
    status = rd32(pa + TZ_BUF_STATUS);
    trace(ST_TZ_STATUS, status, CR_RECORD);
    trace(ST_TZ_HDR, (rd32(pa) & 0xFF) | (rd32(pa + 4) & 0xFF) << 8 | (rd32(pa + 8) & 0xFF) << 16, CR_RECORD);
    if (r0 == 1) {
        tz_fail(TZ_E_TRIES, index, 2);
    } else if (r0 || status) {
        aux(AUX_ERR, r0 ? TZ_E_R0 : TZ_E_STATUS);
        trace(ST_E_TZ, (r0 ? TZ_E_R0 : TZ_E_STATUS) | index << 8, CR_RECORD | CR_RING);
    } else {
        S.tz_ok++;
        aux(AUX_TZ_OK, S.tz_ok);
    }
}

#endif

/* ------------------------------------------------------------------ flow */

void payload_exception(u32 vector, u32 lr, u32 spsr)
{
    if (S.nest++ || !S.base)
        payload_spin();
    aux(AUX_EXC_VEC, vector);
    aux(AUX_EXC_LR, lr);
    aux(AUX_EXC_SPSR, spsr);
    trace(ST_E_EXC, vector, CR_RECORD | CR_RING);
    final(FIN_EXC);
}

void payload_main(u32 base, u32 cpsr, u32 sctlr, u32 mem_size)
{
    u32 flags, kpss, i, n, every, countdown, mode, why, entry, bytes, sts = 0;
    for (i = 0; i < sizeof S; i += 4)           /* the loader does not have to clear it */
        wr32((u32)&S + i, 0);
    S.base = base;
    S.mem = mem_size;
    if (!header_ok(mem_size))
        payload_spin();                                 /* nothing is written: the stock bite ends it */
    flags = H(H_FLAGS);
    kpss = S.kpss = H(H_KPSS_BASE);
    if (kpss) {
        sts = rd32(kpss + SOC_WDT_STS);
        if (flags & F_WDT_PET)
            wdt_pet();                          /* first thing: from here the bark is 50 s away */
    }
    channels_init(flags);
    time_init();

    trace(ST_ENTER, base, CR_RECORD | CR_RING);
    aux(AUX_CPSR, cpsr);
    aux(AUX_SCTLR, sctlr);
    aux(AUX_MPIDR, payload_mpidr());
    aux(AUX_BASE, base);
    aux(AUX_FLAGS, flags);
    aux(AUX_CPSR_NOW, payload_cpsr());
    aux(AUX_RT_MAGIC, H(H_RT_MAGIC));
    for (i = 0; i < RT_WORDS; i++)
        aux(AUX_RT_WORDS + i, H(H_RT_WORDS + 4 * i));
    if (kpss) {
        aux(AUX_WDT_EN, rd32(kpss + SOC_WDT_EN));
        aux(AUX_WDT_STS, sts);
        aux(AUX_WDT_BARK, rd32(kpss + SOC_WDT_BARK));
        aux(AUX_WDT_BITE, rd32(kpss + SOC_WDT_BITE));
#ifndef PAYLOAD_SOC_MSM8974
        aux(AUX_WDT_88, rd32(kpss + KPSS_UNK88));
        aux(AUX_DGT_EN, rd32(kpss + KPSS_DGT_EN));
        aux(AUX_DGT_MATCH, rd32(kpss + KPSS_DGT_MATCH));
#endif
    }
    aux(AUX_PERIOD, S.period);
    aux(AUX_TMR_STATE, S.tstate);
    if (sctlr & 4)                              /* C set with M clear: not the contract, harmless here */
        trace(ST_E_STATE, sctlr, CR_RECORD | CR_RING);
    if (S.ring_err) {
        aux(AUX_ERR, S.ring_err);
        trace(ST_E_RING, S.ring_err, CR_RECORD);
    }
    if (S.pets)
        trace(ST_PET0, sts, CR_RECORD | CR_RING);
    if (flags & F_VECTORS)
        trace(ST_VECTORS, payload_set_vectors((u32)payload_vectors), CR_RECORD | CR_RING);
    if (S.tstate)
        trace(ST_E_TIMER, S.tstate, CR_RECORD | CR_RING);
#ifdef PAYLOAD_TZ
    if (flags & F_TZ_PET)
        tz_init();
#endif

    /* hold: heartbeat -> wait -> pet */
    n = H(H_HOLD_COUNT);
    trace(ST_HOLD, n, CR_RECORD | CR_RING);
    why = 0;
    every = countdown = 0;
    for (i = 0; i < n; i++) {
        mode = 0;
        if (H(H_HOLD_RECORD_EVERY)) {
            if (!every) {
                mode |= CR_RECORD;
                every = H(H_HOLD_RECORD_EVERY);
            }
            every--;
        }
        if (H(H_RING_EVERY)) {
            if (!countdown) {
                mode |= CR_RING;
                countdown = H(H_RING_EVERY);
            }
            countdown--;
        }
        aux(AUX_BEATS, i + 1);
        trace(ST_BEAT, i, mode);
        why = wait_ms(H(H_HOLD_PERIOD_MS));
        if (why)
            break;
        if (flags & F_WDT_PET)
            wdt_pet();
        aux(AUX_PETS, S.pets);
        aux(AUX_GLITCHES, S.glitches);
        aux(AUX_CAPPED, S.capped);
#ifdef PAYLOAD_TZ
        if (S.tz_on && S.tz_sent < S.tz_pets && (int)(S.ms - S.tz_due) >= 0)
            tz_pet();
#endif
    }
    aux(AUX_TMR_STATE, S.tstate);
    trace(ST_HOLD_END, S.pets, CR_RECORD | CR_RING);
    if (why)
        final(FIN_TIMER);

    entry = H(H_ENTRY_PA);
    if (!entry)
        final(FIN_NORMAL);

    /* relocation and jump */
    why = reloc_check();
    if (why) {
        aux(AUX_ERR, why);
        trace(ST_E_RELOC, why, CR_RECORD | CR_RING);
        final(FIN_RELOC);
    }
    n = H(H_NSEG);
    trace(ST_RELOC_CHECK, n, CR_RECORD | CR_RING);
    bytes = 0;
    for (i = 0; i < n; i++) {
        move(seg(i, SEG_DST), seg_src(i), seg(i, SEG_LEN));
        bytes += seg(i, SEG_LEN);
    }
    if (flags & F_WDT_PET)
        wdt_pet();
    trace(ST_RELOC_COPY, bytes, CR_RECORD | CR_RING);
    for (i = 0; i < n; i++) {
        u32 sum = sum_bytes(seg(i, SEG_DST), seg(i, SEG_LEN));
        aux(AUX_SEG_SUM + i, sum);
        if (sum != seg(i, SEG_SUM)) {
            aux(AUX_ERR, i);
            trace(ST_E_VERIFY, i, CR_RECORD | CR_RING);
            final(FIN_VERIFY);
        }
    }
    trace(ST_RELOC_OK, n, CR_RECORD | CR_RING);
    if (!((flags & F_WDT_JUMP_REPROGRAM) && wdt_program(H(H_JUMP_WDT_BARK), H(H_JUMP_WDT_BITE))) &&
        (flags & (F_WDT_JUMP_PET | F_WDT_JUMP_REPROGRAM)))
        wdt_pet();
    aux(AUX_PETS, S.pets);
    trace(ST_JUMP, entry, CR_RECORD | CR_RING);
    payload_icache_inval();
    payload_jump(entry, H(H_ENTRY_R0), H(H_ENTRY_R1), H(H_ENTRY_R2));
}
