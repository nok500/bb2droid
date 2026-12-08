/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * tabletest.c — host logic test for loader-table.h, loader-handoff.h and the argument block
 * layout.
 *
 *   tabletest                 run the unit tests, exit 0 when all pass
 *   tabletest gen <process.bin> <kernel.bin> <tramp_pa hex> <region> <shared> <out.bin>
 *                             build the full table with the same tbl_build() the tool uses and
 *                             write it (used by emu.py)
 *   tabletest q20z <export file> <left_ms> <0|1 clear H> <out.bin>
 *                             the Q20Z block (0x80 bytes) for that export, by the
 *                             functions the tool uses (flow.sh compares it with mkfake.py zcmp)
 *   tabletest tztab <export file> <left_ms> <info0 hex> <info1> <out.bin>
 *                             parse a `tzwdt-state export` file and write the token table with the
 *                             functions the tool uses (flow.sh compares it with make-payload.py tztab)
 *
 * Says nothing about the device: it checks the table arithmetic only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../loader-crit.h"
#include "../loader-handoff.h"
#include "../loader-table.h"

static int failures, checks;

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            failures++;                                                   \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                 \
    } while (0)

static uint32_t process[TBL_HALF], kernel[TBL_L1_ENTRIES], full[TBL_L1_ENTRIES];

static void fill(void)
{
    uint32_t i;

    for (i = 0; i < TBL_HALF; i++)
        process[i] = (i % 7 == 0) ? 0 : (0x81000000u + (i << 10)) | 1u; /* page-table entries */
    for (i = 0; i < TBL_L1_ENTRIES; i++)
        kernel[i] = 0;
    for (i = 0; i < TBL_HALF; i++)
        kernel[i] = 0xDEAD0000u | 2u; /* must never be copied: TTBR1 does not cover it */
    for (i = 0xFE0; i < 0xFF0; i++)
        kernel[i] = ((i - 0xFE0 + 0x802) << 20) | 0x40Eu;
    kernel[0xFFF] = 0x80270000u | 1u;
    memset(full, 0xA5, sizeof(full));
}

static void test_offsets(void)
{
    static const struct {
        const char *name;
        size_t c_offset;
        unsigned asm_offset;
    } fields[] = {
#define F(field, constant) { #field, offsetof(struct crit_args, field), constant }
        F(expect_cpu, A_EXPECT_CPU), F(flags, A_FLAGS), F(stage, A_STAGE), F(timer_va, A_TIMER_VA),
        F(hold_iters, A_HOLD_ITERS), F(hold_ticks, A_HOLD_TICKS), F(poll_iters, A_POLL_ITERS),
        F(never, A_NEVER), F(t0_cmd, A_T0_CMD), F(t1_state, A_T1_STATE),
        F(t1_expect_cpu, A_T1_EXPECT_CPU), F(t1_go_iters, A_T1_GO_ITERS),
        F(t1_rel_iters, A_T1_REL_ITERS), F(exp_ttbr0, A_EXP_TTBR0), F(exp_ttbcr, A_EXP_TTBCR),
        F(new_ttbr0, A_NEW_TTBR0), F(probe, A_PROBE), F(tramp_entry, A_TRAMP_ENTRY),
        F(tramp_va, A_TRAMP_VA), F(tramp_len, A_TRAMP_LEN), F(cpsr_before, A_CPSR_BEFORE),
        F(cpsr_masked, A_CPSR_MASKED), F(cpsr_end, A_CPSR_END), F(cpsr_after, A_CPSR_AFTER),
        F(mpidr, A_MPIDR), F(t_start, A_T_START), F(t_rally, A_T_RALLY), F(t_end, A_T_END),
        F(iters_left, A_ITERS_LEFT), F(exit_reason, A_EXIT_REASON), F(poll_left, A_POLL_LEFT),
        F(t1_seen, A_T1_SEEN), F(crumb, A_CRUMB), F(ttbr0_seen, A_TTBR0_SEEN),
        F(ttbcr_seen, A_TTBCR_SEEN), F(ttbr0_inside, A_TTBR0_INSIDE),
        F(ttbcr_inside, A_TTBCR_INSIDE), F(ttbr0_after, A_TTBR0_AFTER),
        F(ttbcr_after, A_TTBCR_AFTER), F(probe_got, A_PROBE_GOT), F(probe_ident, A_PROBE_IDENT),
        F(sctlr_before, A_SCTLR_BEFORE), F(sctlr_offval, A_SCTLR_OFFVAL),
        F(sctlr_read_off, A_SCTLR_READ_OFF), F(sctlr_after, A_SCTLR_AFTER),
        F(csselr_save, A_CSSELR_SAVE), F(csselr_after, A_CSSELR_AFTER), F(clidr, A_CLIDR),
        F(setway_ops, A_SETWAY_OPS), F(ccsidr[0], A_CCSIDR0), F(ccsidr[1], A_CCSIDR1),
        F(ccsidr[2], A_CCSIDR2), F(t1_cpsr_before, A_T1_CPSR_BEFORE),
        F(t1_cpsr_masked, A_T1_CPSR_MASKED), F(t1_cpsr_after, A_T1_CPSR_AFTER),
        F(t1_mpidr, A_T1_MPIDR), F(t1_go_left, A_T1_GO_LEFT), F(t1_rel_left, A_T1_REL_LEFT),
        F(t1_exit_reason, A_T1_EXIT_REASON), F(t1_result, A_T1_RESULT),
        F(timer_period, A_TIMER_PERIOD), F(ticks_left, A_TICKS_LEFT), F(clean_va, A_CLEAN_VA),
        F(clean_len, A_CLEAN_LEN), F(ow_param, A_OW_PARAM), F(words_va, A_WORDS_VA),
        F(tramp3_entry, A_TRAMP3_ENTRY), F(park_va, A_PARK_VA), F(park_ret, A_PARK_RET),
        F(park_iters, A_PARK_ITERS), F(back_iters, A_BACK_ITERS), F(park_left, A_PARK_LEFT),
        F(park_seen, A_PARK_SEEN), F(back_left, A_BACK_LEFT), F(t1_back_seen, A_T1_BACK_SEEN),
        F(sec_base, A_SEC_BASE), F(sec_count, A_SEC_COUNT), F(sec_failed, A_SEC_FAILED),
        F(t1_ttbr0_seen, A_T1_TTBR0_SEEN), F(t1_ttbcr_seen, A_T1_TTBCR_SEEN),
        F(t1_probe_ident, A_T1_PROBE_IDENT), F(t1_csselr_save, A_T1_CSSELR_SAVE),
        F(t1_sctlr_before, A_T1_SCTLR_BEFORE), F(t1_sctlr_after, A_T1_SCTLR_AFTER),
        F(t1_ttbr0_after, A_T1_TTBR0_AFTER), F(t1_ttbcr_after, A_T1_TTBCR_AFTER), F(t1_crumb, A_T1_CRUMB),
#undef F
    };
    size_t i, j;

    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        CHECK(fields[i].c_offset == fields[i].asm_offset);
        CHECK(fields[i].asm_offset % 4 == 0 && fields[i].asm_offset < A_SIZE);
        for (j = 0; j < i; j++)
            CHECK(fields[j].asm_offset != fields[i].asm_offset);
    }
    /* every word has exactly one name, but for the two paddings that keep what CPU1 writes on the
     * park path (0x140..) out of the cache line of what CPU0 writes there (0x100..0x13f) */
    CHECK(sizeof(fields) / sizeof(fields[0]) + 2 + 7 == A_SIZE / 4);
    CHECK(offsetof(struct crit_args, pad6) == A_SEC_FAILED + 4 && sizeof(((struct crit_args *)0)->pad6) == 8);
    CHECK(A_SEC_BASE == A_T1_BACK_SEEN + 4 && A_SEC_FAILED / 64 == A_T1_BACK_SEEN / 64); /* CPU0's line */
    CHECK(offsetof(struct crit_args, pad6b) == A_T1_CRUMB + 4 && sizeof(((struct crit_args *)0)->pad6b) == 28);
    CHECK(A_T1_TTBR0_SEEN / 64 != A_T1_BACK_SEEN / 64 && A_T1_TTBR0_SEEN / 64 == A_T1_CRUMB / 64);
    CHECK(sizeof(struct crit_args) == A_SIZE && A_SIZE == 0x180);
    CHECK(A_OW_PARAM / 64 != A_T1_STATE / 64); /* handoff's own words are not in a line T1 writes */
    CHECK(OWP_SIZE == 20 && OW_PARAM_OFFSET + OWP_SIZE <= 0x1000 && OW_PARAM_OFFSET % 64 == 0);
    CHECK(OW_TRAMP3_OFFSET % 64 == 0 && OW_TRAMP3_OFFSET > 0 && OW_TRAMP3_OFFSET < OW_PARAM_OFFSET);
    CHECK(OWK_CODE_MAX == OWK_MAGIC && OWK_SIZE <= 0x1000 && OWK_RELEASE == 0x208 && OWK_STATE == 0x20C);
    CHECK(OWK_PARKED != OWK_RELEASED && OWK_PARKED != OWK_CAPPED && OWK_RELEASED != OWK_CAPPED && OWK_PARKED != 0);
    CHECK(CMD_PARK != CMD_GO && CMD_PARK != CMD_COMMIT && CMD_PARK != CMD_RELEASE && CMD_PARK != CMD_ABORT &&
          CMD_PARK != CMD_IDLE && T1_BACK != T1_PARKED && T1_BADTT != T1_BACK);
    CHECK(!((CR_T1_STUB | CR_T1_BACK) & (CR_C_OFF | CR_COMMIT | CR_UNMASKED)) && CR_T1_STUB != CR_T1_BACK);
    CHECK(OWS_T1_STUB >= 0xC0 && OWS_T1_STUB <= 0xDF && OWS_T1_SEEN >= 0xC0 && OWS_T1_SEEN <= 0xDF &&
          OWS_T1_BACK >= 0xC0 && OWS_T1_BACK <= 0xDF);
    CHECK(CMD_COMMIT != CMD_GO && CMD_COMMIT != CMD_RELEASE && CMD_COMMIT != CMD_ABORT && CMD_COMMIT != CMD_IDLE);
    CHECK(!(F_OW_JUMP & (F_SOLO | F_CLEAN_ONLY)) && !(CR_C_OFF & CR_COMMIT) && CR_C_OFF > CR_UNMASKED);
    printf("offsets: %zu fields, block %u bytes\n", sizeof(fields) / sizeof(fields[0]), A_SIZE);
}

static void test_kinds(void)
{
    CHECK(tbl_kind(0) == TBL_FAULT && tbl_kind(0xFFFFFFFCu) == TBL_FAULT);
    CHECK(tbl_kind(0x80270001u) == TBL_TABLE);
    CHECK(tbl_kind(0x8090040Eu) == TBL_SECT);
    CHECK(tbl_kind(0x8004040Eu | (1u << 18)) == TBL_SUPER);
    CHECK(tbl_kind(3) == TBL_RESERVED);
    CHECK(tbl_ttbr0_size(0) == 0x4000 && tbl_ttbr0_size(1) == 0x2000 && tbl_ttbr0_size(2) == 0x1000);
    CHECK(tbl_align_offset(0x90900000u, 0x4000) == 0);
    CHECK(tbl_align_offset(0x90901000u, 0x4000) == 0x3000);
    CHECK(tbl_align_offset(0x90903000u, 0x4000) == 0x1000);
    CHECK(tbl_align_offset(0x90903000u, 0x2000) == 0x1000);
    CHECK(tbl_align_offset(0x90902000u, 0x2000) == 0);
}

static void test_attributes(void)
{
    /* Linux SMP values (arch/arm/mm/proc-v7-2level.S): region 7 is normal, write-back
     * write-allocate inside and outside. */
    const uint32_t prrr = 0xff0a81a8u, nmrr = 0x40e040e0u;
    unsigned region = 9, shared = 9;
    uint32_t section;

    CHECK(tbl_prrr_type(prrr, 0) == 0 && tbl_prrr_type(prrr, 4) == 1 && tbl_prrr_type(prrr, 7) == 2);
    CHECK(tbl_nmrr_inner(nmrr, 7) == 1 && tbl_nmrr_outer(nmrr, 7) == 1);
    CHECK(tbl_nmrr_inner(nmrr, 2) == 2 && tbl_nmrr_inner(nmrr, 3) == 3);
    CHECK(tbl_pick_region(prrr, nmrr) == 7);
    CHECK(tbl_pick_region(0, 0) == -1);            /* nothing is normal memory */
    CHECK(tbl_pick_region(0x00000008u, 0) == 1);   /* only region 1 is normal (non-cacheable) */
    CHECK(tbl_pick_region(0x000000A8u, 0x00C000C0u) == 3); /* 1,2,3 normal; 3 is write-back */
    section = tbl_section(0x90912345u, 7, 1);
    CHECK(section == 0x9091140Eu);
    CHECK((section & 3u) == 2u);                    /* section */
    CHECK(!(section & (1u << 4)));                  /* XN = 0 */
    CHECK(((section >> 5) & 0xFu) == 0);            /* domain 0 */
    CHECK(((section >> 10) & 3u) == 1u && !(section & (1u << 15))); /* AP = 001: PL1 only */
    CHECK(!(section & (1u << 17)) && !(section & (1u << 18)));       /* global, not supersection */
    CHECK(tbl_section(0x80000000u, 0, 0) == 0x80000402u);
    CHECK(tbl_section(0x80000000u, 2, 0) == 0x8000040Au);
    CHECK(tbl_small_page_region(0x8090147Eu, &region, &shared) == 0 && region == 7 && shared == 1);
    CHECK(tbl_small_page_region(0x8090103Au, &region, &shared) == 0 && region == 2 && shared == 0);
    CHECK(tbl_small_page_region(0x80901001u, &region, &shared) == -1); /* large page */
    CHECK(tbl_small_page_region(0, &region, &shared) == -1);
    /* large pages and sections: a big contiguous buffer may be mapped with either */
    CHECK(tbl_large_page_region(0x9090143Du, &region, &shared) == 0 && region == 7 && shared == 1);
    CHECK(tbl_large_page_region(0x90900039u, &region, &shared) == 0 && region == 2 && shared == 0);
    CHECK(tbl_large_page_region(0x90901005u, &region, &shared) == 0 && region == 5 && shared == 0);
    CHECK(tbl_large_page_region(0x8090147Eu, &region, &shared) == -1); /* small page */
    CHECK(tbl_large_page_region(0, &region, &shared) == -1);
    CHECK(tbl_section_region(0x90911C0Eu, &region, &shared) == 0 && region == 7 && shared == 1);
    CHECK(tbl_section_region(0x9090040Au, &region, &shared) == 0 && region == 2 && shared == 0);
    CHECK(tbl_section_region(tbl_section(0x12300000u, 5, 1), &region, &shared) == 0 && region == 5 &&
          shared == 1);
    CHECK(tbl_section_region(0x80270001u, &region, &shared) == -1); /* page table */
    CHECK(tbl_section_region(0x9094140Eu, &region, &shared) == -1); /* supersection */
    CHECK(tbl_section_region(0, &region, &shared) == -1);
}

/* The placement search: tbl_find_place() against the kernel table as read on the
 * device (page tables in slots 0x81c..0x90b, 0xfc4..0xfc7, a section at 0xfe1). */
static void test_place(void)
{
    enum tbl_place kind = TBL_PLACE_FREE;
    uint32_t i, offset, pa;

    fill();
    for (i = TBL_HALF; i < TBL_L1_ENTRIES; i++)
        kernel[i] = 0;
    for (i = 0x81C; i <= 0x90B; i++)
        kernel[i] = 0x80248001u + (i - 0x81Cu) * 0x400u;
    for (i = 0xFC4; i <= 0xFC7; i++)
        kernel[i] = 0x80253001u;
    kernel[0xFE1] = 0x8031140Eu;

    CHECK(tbl_classify(0, 0x90C04000u) == TBL_PLACE_FREE);
    CHECK(tbl_classify(0x87539401u, 0x82D24000u) == TBL_PLACE_CONFLICT);
    CHECK(tbl_classify(0x82D1140Eu, 0x82D24000u) == TBL_PLACE_IDENTITY);
    CHECK(tbl_classify(0x8031140Eu, 0xFE104000u) == TBL_PLACE_CONFLICT); /* maps other memory */
    CHECK(tbl_classify(0x82D00000u | 0x4140Eu, 0x82D24000u) == TBL_PLACE_CONFLICT); /* supersection */
    CHECK(tbl_slot_entry(process, kernel, 0x82D24000u) == kernel[0x82D]);
    CHECK(tbl_slot_entry(process, kernel, 0x12345000u) == process[0x123]);

    /* the eight 64 KiB buffers of the second device run: every one of them conflicts */
    for (i = 0; i < 8; i++) {
        static const uint32_t seen[8] = { 0x82D20000u, 0x82D30000u, 0x82D40000u, 0x82D50000u,
                                          0x82D60000u, 0x82D70000u, 0x82DA0000u, 0x82DB0000u };

        CHECK(tbl_find_place(process, kernel, seen[i], 0x10000u, &kind) == TBL_NO_PLACE &&
              kind == TBL_PLACE_CONFLICT);
    }
    /* 16 MiB under the full part of the table: no megabyte of it is usable */
    CHECK(tbl_find_place(process, kernel, 0x83000000u, 0x1000000u, &kind) == TBL_NO_PLACE);
    CHECK(tbl_find_place(process, kernel, 0x8FC00000u, 0x1000000u, &kind) == TBL_NO_PLACE);
    /* 16 MiB that crosses the end of it: the first free megabyte is used, table megabyte-aligned */
    offset = tbl_find_place(process, kernel, 0x8FE00000u, 0x1000000u, &kind);
    CHECK(offset == 0x00E00000u && kind == TBL_PLACE_FREE);
    offset = tbl_find_place(process, kernel, 0x90B01000u, 0x1000000u, &kind); /* not aligned at all */
    CHECK(offset == 0x000FF000u && kind == TBL_PLACE_FREE);
    CHECK(((0x90B01000u + offset) & 0x3FFFu) == 0 && (0x90B01000u + offset + 0x4000u) >> 20 == 0x90C);
    /* the table may end exactly at a megabyte boundary: only the trampoline megabyte counts */
    offset = tbl_find_place(process, kernel, 0x90BFC000u, 0x10000u, &kind);
    CHECK(offset == 0 && kind == TBL_PLACE_FREE);
    offset = tbl_find_place(process, kernel, 0x90BF8000u, 0x10000u, &kind); /* trampoline in 0x90b */
    CHECK(offset == 0x8000u && kind == TBL_PLACE_FREE);                     /* so: the next megabyte */
    CHECK(tbl_find_place(process, kernel, 0x90BF8000u, 0xC000u, &kind) == TBL_NO_PLACE); /* too short for it */
    /* a buffer that is already high: the first 16 KiB boundary, as before */
    offset = tbl_find_place(process, kernel, 0x90901000u, 0x10000u, &kind);
    CHECK(offset == TBL_NO_PLACE); /* slot 0x909 is inside the full part */
    offset = tbl_find_place(process, kernel, 0x91001000u, 0x10000u, &kind);
    CHECK(offset == 0x3000u && kind == TBL_PLACE_FREE);
    /* the run must hold the table and one trampoline page */
    CHECK(tbl_find_place(process, kernel, 0x91000000u, 0x4FFFu, &kind) == TBL_NO_PLACE);
    CHECK(tbl_find_place(process, kernel, 0x91000000u, 0x5000u, &kind) == 0);
    CHECK(tbl_find_place(process, kernel, 0x91001000u, 0x7FFFu, &kind) == TBL_NO_PLACE);
    CHECK(tbl_find_place(process, kernel, 0x91001000u, 0x8000u, &kind) == 0x3000u);
    CHECK(tbl_find_place(process, kernel, 0x91001000u, 0x1000u, &kind) == TBL_NO_PLACE);
    CHECK(tbl_find_place(process, kernel, 0x91000000u, 0, &kind) == TBL_NO_PLACE);
    /* the last megabytes of the 32-bit space: no wrap-around */
    for (i = 0xFF0; i < TBL_L1_ENTRIES; i++)
        kernel[i] = 0x8027FC01u;
    CHECK(tbl_find_place(process, kernel, 0xFF000000u, 0x1000000u, &kind) == TBL_NO_PLACE);
    kernel[0xFFF] = 0;
    CHECK(tbl_find_place(process, kernel, 0xFF000000u, 0x1000000u, &kind) == 0x00F00000u);
    /* the 0xfc4..0xfc7 tables and the foreign section at 0xfe1 are stepped over */
    offset = tbl_find_place(process, kernel, 0xFC400000u, 0x1000000u, &kind);
    CHECK(offset == 0x00400000u && kind == TBL_PLACE_FREE);
    kernel[0xFE0] = 0x80271001u;
    offset = tbl_find_place(process, kernel, 0xFE000000u, 0x00300000u, &kind);
    CHECK(offset == 0x00200000u && kind == TBL_PLACE_FREE);
    /* an identity section that is already there is usable */
    kernel[0x90C] = 0x90C1140Eu;
    offset = tbl_find_place(process, kernel, 0x8FE00000u, 0x1000000u, &kind);
    CHECK(offset == 0x00E00000u && kind == TBL_PLACE_IDENTITY);
    /* every place it returns is one tbl_build() accepts, and the reverse */
    kernel[0x90C] = 0;
    for (pa = 0x8FE00000u; pa < 0x92000000u; pa += 0x5B000u) {
        uint32_t len;

        for (len = 0x5000u; len <= 0x1000000u; len *= 4) {
            offset = tbl_find_place(process, kernel, pa, len, &kind);
            if (offset == TBL_NO_PLACE) {
                uint32_t probe, usable = 0;

                for (probe = tbl_align_offset(pa, 0x4000u); probe + 0x5000u <= len; probe += 0x4000u)
                    usable += tbl_kind(kernel[(pa + probe + 0x4000u) >> 20]) == TBL_FAULT;
                CHECK(usable == 0); /* nothing was missed */
            } else {
                uint32_t tramp = pa + offset + 0x4000u;

                CHECK(((pa + offset) & 0x3FFFu) == 0 && offset + 0x5000u <= len);
                CHECK(tbl_build(full, process, kernel, tramp, tbl_section(tramp, 7, 1)) == kind);
                CHECK(kind == TBL_PLACE_FREE && full[tramp >> 20] == tbl_section(tramp, 7, 1));
            }
        }
    }
}

static void test_build(void)
{
    const uint32_t tramp = 0x90908000u, section = tbl_section(tramp, 7, 1);
    uint32_t i, bad = 0;

    fill();
    CHECK(tbl_build(full, process, kernel, tramp, section) == TBL_PLACE_FREE);
    for (i = 0; i < TBL_HALF; i++)
        bad += full[i] != process[i];
    for (i = TBL_HALF; i < TBL_L1_ENTRIES; i++)
        bad += full[i] != (i == 0x909 ? section : kernel[i]);
    CHECK(bad == 0);
    CHECK(full[0x909] == section && (full[0x909] & 0xFFF00000u) == 0x90900000u);
    CHECK(tbl_verify(full, process, kernel, tramp, section) == 0);
    process[5] ^= 0x400;
    kernel[0xFE3] ^= 0x400;
    CHECK(tbl_verify(full, process, kernel, tramp, section) == 2); /* sources moved under us */
    kernel[100] ^= 0x400;
    CHECK(tbl_verify(full, process, kernel, tramp, section) == 2); /* the low kernel half is not ours */

    fill();
    kernel[0x909] = 0x90900000u | 0x1140Eu; /* the kernel already maps that megabyte 1:1 */
    CHECK(tbl_build(full, process, kernel, tramp, section) == TBL_PLACE_IDENTITY);
    CHECK(full[0x909] == section && tbl_verify(full, process, kernel, tramp, section) == 0);

    fill();
    kernel[0x909] = 0x80300000u | 0x40Eu; /* a section that maps other memory */
    CHECK(tbl_build(full, process, kernel, tramp, section) == TBL_PLACE_CONFLICT);
    CHECK(full[0x909] == kernel[0x909]);
    fill();
    kernel[0x909] = 0x80270001u; /* a page table */
    CHECK(tbl_build(full, process, kernel, tramp, section) == TBL_PLACE_CONFLICT);
    CHECK(full[0x909] == kernel[0x909]);
    fill();
    process[0x123] = 0x81000001u; /* a trampoline below 2 GiB would land in the process half */
    CHECK(tbl_build(full, process, kernel, 0x12300000u, tbl_section(0x12300000u, 7, 1)) ==
          TBL_PLACE_CONFLICT);

    fill();
    tbl_copy(full, process, TBL_HALF);
    CHECK(tbl_diff(full, process, TBL_HALF) == 0);
    process[9] ^= 1;
    process[2047] ^= 1;
    CHECK(tbl_diff(full, process, TBL_HALF) == 2);
}

static int load(const char *path, uint32_t *to, size_t words)
{
    FILE *file = fopen(path, "rb");
    size_t got;

    if (!file)
        return -1;
    got = fread(to, 4, words, file);
    fclose(file);
    return got == words ? 0 : -1;
}

static int generate(char **argv)
{
    uint32_t tramp = (uint32_t)strtoul(argv[4], NULL, 16), section;
    unsigned region = (unsigned)strtoul(argv[5], NULL, 10), shared = (unsigned)strtoul(argv[6], NULL, 10);
    enum tbl_place place;
    FILE *file;

    if (load(argv[2], process, TBL_HALF) != 0 || load(argv[3], kernel, TBL_L1_ENTRIES) != 0) {
        fprintf(stderr, "cannot read the input tables\n");
        return 2;
    }
    section = tbl_section(tramp, region, shared);
    place = tbl_build(full, process, kernel, tramp, section);
    file = fopen(argv[7], "wb");
    if (!file || fwrite(full, 4, TBL_L1_ENTRIES, file) != TBL_L1_ENTRIES || fclose(file) != 0)
        return 2;
    printf("place=%d section=0x%08x verify=%u\n", (int)place, section,
           tbl_verify(full, process, kernel, tramp, section));
    return 0;
}

/* ------------------------------------------------------------------ handoff (loader-handoff.h) */

static void put32(unsigned char *b, uint32_t at, uint32_t value)
{
    b[at] = (unsigned char)value;
    b[at + 1] = (unsigned char)(value >> 8);
    b[at + 2] = (unsigned char)(value >> 16);
    b[at + 3] = (unsigned char)(value >> 24);
}

#define TB_LEN 0x400u
#define TB_PMEM 0xBFEFB000u
#define TB_PMEM_LEN 0x80000u
#define TB_PARK 0xBFF7B000u

/* A blob header as make-payload.py --preset hold --pmem-base 0xbfefb000 writes it (the fields the
 * loader looks at), with a valid checksum. */
static void test_blob(unsigned char *b)
{
    static const uint32_t deny[12] = { 0x00000000u, 0x7FFFFFFFu, 0x80000000u, 0x8FDFFFFFu, 0xBF1F6000u,
                                       0xBF1F7FFFu, 0xBFFFF000u, 0xBFFFFFFFu, 0xBFEFC000u, 0xBFEFCFFFu,
                                       0xBFF3B000u, 0xBFF7AFFFu };
    uint32_t i;

    memset(b, 0, TB_LEN);
    for (i = OWH_HDR_SIZE; i < TB_LEN; i++)
        b[i] = (unsigned char)(i * 7u + 3u);
    put32(b, 0, 0xEA00007Eu);
    put32(b, OWH_O_MAGIC0, OWH_MAGIC0);
    put32(b, OWH_O_MAGIC1, OWH_MAGIC1);
    put32(b, OWH_O_VERSION, 1);
    put32(b, OWH_O_HDR_SIZE, 0x200);
    put32(b, OWH_O_FILE_SIZE, TB_LEN);
    put32(b, OWH_O_MEM_SIZE, 0x3000);
    put32(b, OWH_O_KPSS_BASE, 0x0208A000u);
    put32(b, OWH_O_WORDS_PA, TB_PMEM);
    put32(b, OWH_O_WORDS_LEN, 0x1000);
    put32(b, OWH_O_NDENY, 6);
    put32(b, OWH_O_RAM_LO, 0x80000000u);
    put32(b, OWH_O_RAM_LAST, 0xFFFFFFFFu);
    put32(b, OWH_O_LOG_PA, TB_PMEM + 0x2000);
    put32(b, OWH_O_LOG_LEN, 0x3E000);
    for (i = 0; i < 12; i++)
        put32(b, OWH_O_DENY + 4 * i, deny[i]);
    put32(b, OWH_O_RT_MAGIC, OWH_RT_MAGIC);
    put32(b, OWH_O_RT_RUN_ID, 0x12030001u);
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
}

/* One field changed, checksum recomputed: what the header check alone has to catch. */
static enum ow_err with(uint32_t at, uint32_t value)
{
    unsigned char b[TB_LEN];

    test_blob(b);
    put32(b, at, value);
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
    return ow_check_header(b, TB_LEN);
}

static enum ow_err channels_with(uint32_t at, uint32_t value, uint32_t base, uint32_t len)
{
    unsigned char b[TB_LEN];

    test_blob(b);
    put32(b, at, value);
    return ow_check_channels(b, base, len);
}

static void toc_entry(unsigned char *toc, unsigned index, const char *name, uint32_t offset, uint32_t size)
{
    unsigned char *e = toc + index * OWM_ENTRY_BYTES;
    uint32_t sum = 0, k;

    memset(e, 0, OWM_ENTRY_BYTES);
    put32(e, 0, OWM_ENTRY_MAGIC);
    put32(e, 0x08, offset);
    put32(e, 0x10, size);
    strcpy((char *)e + 0x18, name);
    for (k = 0; k < 0x58; k++)
        sum += e[k];
    put32(e, 0x58, sum);
}

static void test_handoff(void)
{
    static unsigned char b[TB_LEN], toc[OWM_TOC_BYTES];
    uint32_t pa = 0, size = 0, sum, i;
    enum tbl_place kind;
    int before = failures;

    /* checksum: the rule of make-payload.py, h = rol32(h, 1) + word */
    memset(b, 0, sizeof(b));
    CHECK(ow_sum(b, TB_LEN) == 0);
    put32(b, 0, 1);
    CHECK(ow_sum(b, 0x204) == 1u);                /* rotated once per following word: 0x5f + 1 = 96 of them */
    CHECK(ow_sum(b, 0x208) == 2u && ow_sum(b, 0x20C) == 4u);
    put32(b, 0, 0);
    put32(b, OWH_O_CHECKSUM, 0xFFFFFFFFu);
    CHECK(ow_sum(b, TB_LEN) == 0);                /* the checksum word counts as 0 */
    put32(b, OWH_O_RT + 4, 0x12345678u);
    put32(b, OWH_HDR_SIZE - 4, 0x9ABCDEF0u);
    CHECK(ow_sum(b, TB_LEN) == 0);                /* the runtime area is not covered */
    put32(b, OWH_O_RT - 4, 5);
    put32(b, OWH_HDR_SIZE, 7);
    CHECK(ow_sum(b, 0x204) == ((5u << 1) | 0) + 7u); /* 0x17C then 0x200: neighbours in the sum */

    /* header */
    test_blob(b);
    sum = ow_le32(b + OWH_O_CHECKSUM);
    CHECK(ow_check_header(b, TB_LEN) == OW_OK);
    CHECK(ow_check_header(b, TB_LEN - 4) == OW_E_FILE_SIZE && ow_check_header(b, 0x200) == OW_E_LENGTH);
    CHECK(ow_check_header(b, TB_LEN - 1) == OW_E_LENGTH);
    for (i = 0; i < TB_LEN; i++) { /* any single bit flip outside the runtime area is caught */
        if (i >= OWH_O_RT && i < OWH_HDR_SIZE)
            continue;
        b[i] ^= 0x10;
        CHECK(ow_check_header(b, TB_LEN) != OW_OK);
        b[i] ^= 0x10;
    }
    for (i = OWH_O_RT; i < OWH_HDR_SIZE; i++) { /* the loader may write there */
        b[i] ^= 0xFF;
        CHECK(ow_check_header(b, TB_LEN) == OW_OK && ow_sum(b, TB_LEN) == sum);
        b[i] ^= 0xFF;
    }
    CHECK(with(OWH_O_MAGIC0, 0) == OW_E_MAGIC && with(OWH_O_MAGIC1, 0) == OW_E_MAGIC);
    CHECK(with(OWH_O_VERSION, 3) == OW_E_VERSION && with(OWH_O_HDR_SIZE, 0x100) == OW_E_HDR_SIZE);
    CHECK(with(OWH_O_VERSION, 0) == OW_E_VERSION && with(OWH_O_VERSION, 2) == OW_OK); /* 2 = 1 + TZ pet */
    CHECK(with(OWH_O_FLAGS, OWH_F_TZ_PET) == OW_E_VERSION && with(OWH_O_FLAGS, 0x65) == OW_OK); /* the flag needs version 2 */
    CHECK(with(OWH_O_FILE_SIZE, TB_LEN + 4) == OW_E_FILE_SIZE);
    CHECK(with(OWH_O_MEM_SIZE, 0x3800) == OW_E_MEM_SIZE && with(OWH_O_MEM_SIZE, 0x41000) == OW_E_MEM_SIZE &&
          with(OWH_O_MEM_SIZE, 0) == OW_E_MEM_SIZE && with(OWH_O_MEM_SIZE, 0x40000) == OW_OK);
    CHECK(with(OWH_O_NDENY, 3) == OW_E_DENY && with(OWH_O_NDENY, 9) == OW_E_DENY && with(OWH_O_NDENY, 4) == OW_OK);
    for (i = 0; i < 8; i++) /* each of the eight fixed bounds */
        CHECK(with(OWH_O_DENY + 4 * i, ow_le32(b + OWH_O_DENY + 4 * i) ^ 0x1000u) == OW_E_DENY);
    CHECK(with(OWH_O_DENY + 4, 0x7FFFFFFEu) == OW_E_DENY && with(OWH_O_DENY + 12, 0x8FCFFFFFu) == OW_E_DENY);
    CHECK(with(OWH_O_RAM_LO, 0) == OW_E_RAM && with(OWH_O_RAM_LAST, 0xBFFFFFFFu) == OW_E_RAM);
    CHECK(with(OWH_O_KPSS_BASE, 0x0208B000u) == OW_E_KPSS && with(OWH_O_KPSS_BASE, 0x2A03F000u) == OW_E_KPSS &&
          with(OWH_O_KPSS_BASE, 0) == OW_OK);
    CHECK(with(OWH_O_NSEG, 9) == OW_E_SEGMENTS && with(OWH_O_NSEG, 8) == OW_OK); /* the table itself: ow_check_segments */

    /* channels: inside the first 0x40000 bytes of this boot's object, never the kernel's page */
    CHECK(ow_check_channels(b, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    CHECK(ow_check_channels(b, TB_PMEM + 0x1000, TB_PMEM_LEN) == OW_E_WORDS); /* object moved up a page */
    CHECK(ow_check_channels(b, TB_PMEM - 0x1000, TB_PMEM_LEN) == OW_E_PMEM);  /* below the tail */
    CHECK(ow_check_channels(b, 0xBFF00000u, TB_PMEM_LEN) == OW_E_WORDS);
    CHECK(ow_check_channels(b, TB_PMEM, 0xFC000u) == OW_OK && ow_check_channels(b, TB_PMEM, 0xFD000u) == OW_E_PMEM);
    CHECK(ow_check_channels(b, TB_PMEM + 0x800, TB_PMEM_LEN) == OW_E_PMEM);
    CHECK(ow_check_channels(b, 0x0208A000u, 0x1000) == OW_E_PMEM && ow_check_channels(b, 0x80000000u, 0x80000) == OW_E_PMEM);
    CHECK(channels_with(OWH_O_WORDS_PA, TB_PMEM + 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_E_WORDS); /* kernel page */
    CHECK(channels_with(OWH_O_WORDS_PA, TB_PMEM + 0x40000, TB_PMEM, TB_PMEM_LEN) == OW_E_WORDS); /* ram_console */
    CHECK(channels_with(OWH_O_WORDS_PA, TB_PMEM + 0x800, TB_PMEM, TB_PMEM_LEN) == OW_E_WORDS);
    CHECK(channels_with(OWH_O_WORDS_PA, 0x2A03F000u, TB_PMEM, TB_PMEM_LEN) == OW_E_WORDS);
    CHECK(channels_with(OWH_O_WORDS_LEN, 0x800, TB_PMEM, TB_PMEM_LEN) == OW_E_WORDS);
    CHECK(channels_with(OWH_O_LOG_PA, TB_PMEM + 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_E_LOG);
    CHECK(channels_with(OWH_O_LOG_LEN, 0x3F000, TB_PMEM, TB_PMEM_LEN) == OW_E_LOG);     /* into ram_console */
    CHECK(channels_with(OWH_O_LOG_PA, TB_PMEM, TB_PMEM, TB_PMEM_LEN) == OW_E_LOG);      /* over the word page */
    CHECK(channels_with(OWH_O_LOG_LEN, 0x80, TB_PMEM, TB_PMEM_LEN) == OW_E_LOG);
    CHECK(channels_with(OWH_O_LOG_PA, 0, TB_PMEM, TB_PMEM_LEN) == OW_OK);               /* log off */
    CHECK(channels_with(OWH_O_WORDS_PA, 0, TB_PMEM, TB_PMEM_LEN) == OW_OK);             /* words off */
    put32(b, OWH_O_WORDS_PA, 0);
    put32(b, OWH_O_LOG_PA, 0);
    CHECK(ow_check_channels(b, TB_PMEM, TB_PMEM_LEN) == OW_E_NO_CHANNEL);

    /* where the blob may go */
    test_blob(b);
    CHECK(ow_check_place(b, 0x9E005000u) == OW_OK && ow_check_place(b, 0x8FE00000u) == OW_OK);
    CHECK(ow_check_place(b, 0x8FDFF000u) == OW_E_BLOB_LOW && ow_check_place(b, 0x82D25000u) == OW_E_BLOB_LOW);
    CHECK(ow_check_place(b, 0x9E005800u) == OW_E_BLOB_LOW && ow_check_place(b, 0xFFFFE000u) == OW_E_BLOB_LOW);
    CHECK(ow_check_place(b, 0xFFFFD000u) == OW_OK);
    CHECK(ow_check_place(b, 0xBF1F4000u) == OW_E_BLOB_DENY && ow_check_place(b, 0xBF1F3000u) == OW_OK);
    CHECK(ow_check_place(b, 0xBFFFD000u) == OW_E_BLOB_DENY && ow_check_place(b, 0xBFEF9000u) == OW_E_BLOB_TRACE);
    CHECK(ow_check_place(b, 0xBFEFD000u) == OW_E_BLOB_TRACE && ow_check_place(b, 0xBFEFC000u) == OW_E_BLOB_DENY);
    put32(b, OWH_O_RING_PA, 0xBFFFB000u);
    put32(b, OWH_O_RING_LEN, 0x4000);
    CHECK(ow_check_place(b, 0xBFFF9000u) == OW_E_BLOB_TRACE && ow_check_place(b, 0xBFFF8000u) == OW_OK);

    /* the writable mapper's policy: two kinds of page and nothing else */
    CHECK(ow_rw_target_ok(0x0208A000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));
    CHECK(ow_rw_target_ok(0x0208A000u, 0x1000, 0, 0, 0, 0));
    CHECK(ow_rw_target_ok(TB_PMEM, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));
    CHECK(ow_rw_target_ok(TB_PMEM + 0x2000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));
    CHECK(!ow_rw_target_ok(TB_PMEM + 0x1000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));  /* the kernel's breadcrumb page */
    CHECK(!ow_rw_target_ok(TB_PMEM + 0x40000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0)); /* ram_console */
    CHECK(!ow_rw_target_ok(TB_PMEM, 0x2000, TB_PMEM, TB_PMEM_LEN, 0, 0) && !ow_rw_target_ok(TB_PMEM + 4, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));
    CHECK(!ow_rw_target_ok(TB_PMEM, 0x1000, 0, 0, 0, 0) && !ow_rw_target_ok(TB_PMEM, 0x1000, 0x80000000u, 0x7FFFF000u, 0, 0));
    CHECK(!ow_rw_target_ok(0x0208B000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0) && !ow_rw_target_ok(0x02089000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));
    CHECK(!ow_rw_target_ok(0x2A03F000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0));       /* IMEM */
    CHECK(!ow_rw_target_ok(0x2A03F000u, 0x1000, 0x2A03F000u, 0x1000, 0, 0));        /* even when "the object" is IMEM */
    CHECK(!ow_rw_target_ok(0xBF1F7000u, 0x1000, 0xBF1F7000u, 0x1000, 0, 0));        /* the table of contents */
    CHECK(!ow_rw_target_ok(0x80000000u, 0x1000, 0x80000000u, 0x80000, 0, 0));
    for (i = 0; i < 0x100000u; i += 61u) { /* a sweep over the 4 GiB: only the two targets pass */
        pa = i << 12;
        CHECK(ow_rw_target_ok(pa, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0) ==
              (pa == 0x0208A000u || pa == TB_PMEM || (pa >= TB_PMEM + 0x2000 && pa < TB_PMEM + 0x40000)));
    }
    for (pa = TB_PMEM - 0x4000; pa < TB_PMEM + 0x44000; pa += 0x1000) /* and every page around the object */
        CHECK(ow_rw_target_ok(pa, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0) ==
              (pa == TB_PMEM || (pa >= TB_PMEM + 0x2000 && pa < TB_PMEM + 0x40000)));

    /* the table of contents as read on the device, then our object */
    memset(toc, 0, sizeof(toc));
    toc_entry(toc, 0, "slogger2_preserved", 0x1000, 0x901000);
    toc_entry(toc, 1, "slogger", 0x902000, 0x200000);
    toc_entry(toc, 2, "CPU_DLL", 0xB02000, 0x14);
    toc_entry(toc, 3, "sanity_reset", 0xB03000, 0x100);
    toc_entry(toc, 4, "core_dump", 0xB04000, 0x200000);
    CHECK(ow_toc_find(toc, "bb2droid_trace", &pa, &size) == -1);
    toc_entry(toc, 5, "bb2droid_trace", 0xD04000, 0x80000);
    CHECK(ow_toc_find(toc, "bb2droid_trace", &pa, &size) == 0 && pa == 0xBFEFB000u && size == 0x80000);
    CHECK(ow_toc_find(toc, "bb2droid_trac", &pa, &size) == -1 && ow_toc_find(toc, "bb2droid_trace2", &pa, &size) == -1);
    CHECK(ow_toc_find(toc, "core_dump", &pa, &size) == 0 && pa == 0xBFCFB000u && size == 0x200000);
    toc[5 * OWM_ENTRY_BYTES + 0x10] ^= 1; /* size changed, checksum not */
    CHECK(ow_toc_find(toc, "bb2droid_trace", &pa, &size) == -2);
    toc_entry(toc, 5, "bb2droid_trace", 0xD04000, 0x80000);
    toc[4 * OWM_ENTRY_BYTES] = 0; /* the daemon stops at the first entry without the magic */
    CHECK(ow_toc_find(toc, "bb2droid_trace", &pa, &size) == -1);

    /* placement with a blob behind the trampoline page and a floor */
    fill();
    for (i = 0x81C; i <= 0x90B; i++)
        kernel[i] = 0x80248001u + (i - 0x81C) * 0x400u;
    CHECK(tbl_find_place_ex(process, kernel, 0x9E000000u, 0x1000000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == 0 &&
          kind == TBL_PLACE_FREE);
    CHECK(tbl_find_place_ex(process, kernel, 0x82D20000u, 0x10000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == TBL_NO_PLACE);
    CHECK(tbl_find_place_ex(process, kernel, 0x8FD00000u, 0x400000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == TBL_NO_PLACE); /* 0x8fd..0x900 are page tables */
    CHECK(tbl_find_place_ex(process, kernel, 0x90A00000u, 0x400000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == 0x200000u);
    kernel[0x8FD] = 0; /* a free slot below the floor is not taken */
    CHECK(tbl_find_place_ex(process, kernel, 0x8FD00000u, 0x400000u, TBL_USE_LEN + 0x3000, 0, &kind) == 0);
    CHECK(tbl_find_place_ex(process, kernel, 0x8FD00000u, 0x400000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == TBL_NO_PLACE);
    kernel[0x8FE] = 0;
    CHECK(tbl_find_place_ex(process, kernel, 0x8FD00000u, 0x400000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == 0x100000u);
    CHECK(tbl_find_place_ex(process, kernel, 0x90C01000u, 0x10000u, TBL_USE_LEN + 0x3000, OWH_BLOB_FLOOR, &kind) == 0x3000);
    CHECK(tbl_find_place_ex(process, kernel, 0x90C01000u, 0x10000u, TBL_USE_LEN + 0x9000, OWH_BLOB_FLOOR, &kind) == TBL_NO_PLACE);
    CHECK(tbl_find_place_ex(process, kernel, 0x90C01000u, 0x10000u, TBL_USE_LEN - 4, 0, &kind) == TBL_NO_PLACE); /* need too small */
    CHECK(tbl_find_place_ex(process, kernel, 0x9E000000u, 0x1000000u, TBL_USE_LEN + 0x40000, OWH_BLOB_FLOOR, &kind) == 0);
    printf("handoff: checksum, header, channel, placement, writable-page policy and table-of-contents checks %s\n",
           failures == before ? "ok" : "FAILED");
}

/* ------------------------------------------------------------------ settling, segments */

static void test_settle(void)
{
    static uint32_t shifted[TBL_L1_ENTRIES + 1];
    struct tbl_diffw list[TBL_DIFF_MAX + 1];
    const uint32_t tramp_pa = 0x9E004000u, section = tbl_section(tramp_pa, 0, 0);
    enum tbl_place place = TBL_PLACE_CONFLICT;
    uint32_t tries = 9, listed = 9, i, bad;
    int before = failures;

    fill();
    memset(list, 0xEE, sizeof(list));
    CHECK(tbl_settle(full, process, kernel, tramp_pa, section, TBL_SETTLE_TRIES, &tries, &place, list,
                      TBL_DIFF_MAX, &listed) == 0 && tries == 1 && listed == 0 && place == TBL_PLACE_FREE);
    CHECK(tbl_verify_list(full, process, kernel, tramp_pa, section, list, TBL_DIFF_MAX) == 0 &&
          list[0].index == 0xEEEEEEEEu);
    /* what the device showed: eight entries of the kernel half change after the copy */
    for (i = 0xFF0; i <= 0xFF7; i++)
        kernel[i] = 0x8F000001u + (i << 10);
    CHECK(tbl_verify(full, process, kernel, tramp_pa, section) == 8);
    CHECK(tbl_verify_list(full, process, kernel, tramp_pa, section, list, TBL_DIFF_MAX) == 8);
    for (i = 0; i < 8; i++)
        CHECK(list[i].index == 0xFF0 + i && list[i].copy == 0 && list[i].live == 0x8F000001u + ((0xFF0 + i) << 10));
    CHECK(list[8].index == 0xEEEEEEEEu);
    memset(list, 0xEE, sizeof(list));
    CHECK(tbl_verify_list(full, process, kernel, tramp_pa, section, list, 3) == 8 && list[2].index == 0xFF2 &&
          list[3].index == 0xEEEEEEEEu);
    process[1] ^= 0x400u; /* a word of the process half is listed first, with its half's value */
    CHECK(tbl_verify_list(full, process, kernel, tramp_pa, section, list, TBL_DIFF_MAX) == 9 &&
          list[0].index == 1 && list[0].live == process[1] && list[0].copy == (process[1] ^ 0x400u));
    for (i = 0xE00; i < 0xE20; i++)
        kernel[i] = 0x8E000001u; /* more than sixteen: counted, the list is cut */
    memset(list, 0xEE, sizeof(list));
    CHECK(tbl_verify_list(full, process, kernel, tramp_pa, section, list, TBL_DIFF_MAX) == 41 &&
          list[15].index == 0xE0E && list[16].index == 0xEEEEEEEEu);
    CHECK(tbl_settle(full, process, kernel, tramp_pa, section, TBL_SETTLE_TRIES, &tries, &place, list,
                      TBL_DIFF_MAX, &listed) == 0 && tries == 1 && listed == 0);
    CHECK(tbl_verify(full, process, kernel, tramp_pa, section) == 0 && full[tramp_pa >> 20] == section);
    /* the slot holds something else: one try, CONFLICT */
    kernel[tramp_pa >> 20] = 0x80248001u;
    CHECK(tbl_settle(full, process, kernel, tramp_pa, section, TBL_SETTLE_TRIES, &tries, &place, list,
                      TBL_DIFF_MAX, &listed) == TBL_L1_ENTRIES && tries == 1 && place == TBL_PLACE_CONFLICT);
    /* a table that changes under every copy: here the "live" kernel half is the copy itself, one
     * word further on, so each copy moves what the verification then reads (one word fewer per
     * try, as the last value spreads downwards). Three tries, then the differing words of the
     * last one. */
    for (i = 0; i <= TBL_L1_ENTRIES; i++)
        shifted[i] = 0x80000001u + (i << 10);
    memset(list, 0xEE, sizeof(list));
    bad = tbl_settle(shifted, process, shifted + 1, 0x00704000u, tbl_section(0x00704000u, 0, 0),
                      TBL_SETTLE_TRIES, &tries, &place, list, TBL_DIFF_MAX, &listed);
    CHECK(bad == TBL_HALF - 3 && tries == TBL_SETTLE_TRIES && listed == bad && place == TBL_PLACE_FREE);
    CHECK(list[0].index == TBL_HALF && list[0].copy != list[0].live && list[15].index == TBL_HALF + 15 &&
          list[16].index == 0xEEEEEEEEu);
    tries = 0;
    CHECK(tbl_settle(shifted, process, shifted + 1, 0x00704000u, tbl_section(0x00704000u, 0, 0), 1, &tries,
                      &place, list, 4, &listed) != 0 && tries == 1 && list[4].index == TBL_HALF + 4);
    printf("table copy: differing-word list and repeat-until-settled %s\n", failures == before ? "ok" : "FAILED");
}

#define TS_Z_DST 0x92000000u
#define TS_Z_LEN 0x401u
#define TS_A_DST 0x90000100u
#define TS_A_LEN 0xA8u

/* test_blob() with the two segments of a kernel boot. */
static void seg_blob(unsigned char *b)
{
    test_blob(b);
    put32(b, OWH_O_ENTRY_PA, TS_Z_DST);
    put32(b, OWH_O_ENTRY_R1, 4960);
    put32(b, OWH_O_ENTRY_R2, TS_A_DST);
    put32(b, OWH_O_NSEG, 2);
    put32(b, OWH_O_SEG + OWH_SEG_DST, TS_Z_DST);
    put32(b, OWH_O_SEG + OWH_SEG_LEN, TS_Z_LEN);
    put32(b, OWH_O_SEG + OWH_SEG_SUM, 0x11111111u);
    put32(b, OWH_O_SEG + OWH_SEG_SIZE + OWH_SEG_DST, TS_A_DST);
    put32(b, OWH_O_SEG + OWH_SEG_SIZE + OWH_SEG_LEN, TS_A_LEN);
    put32(b, OWH_O_SEG + OWH_SEG_SIZE + OWH_SEG_SUM, 0x22222222u);
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
}

static enum ow_err segs_with(uint32_t at, uint32_t value, uint32_t at2, uint32_t value2)
{
    unsigned char b[TB_LEN];

    seg_blob(b);
    put32(b, at, value);
    put32(b, at2, value2);
    return ow_check_segments(b, TB_PMEM, TB_PMEM_LEN);
}

static void fake_zimage(unsigned char *z, uint32_t page)
{
    memset(z, 0, 0x404);
    put32(z, OWZ_O_MAGIC, OWZ_MAGIC);
    put32(z, OWZ_O_TAG, OWZ_TAG);
    put32(z, OWZ_O_BLOCK, 0x220);
    put32(z, 0x220, OWZ_BLOCK_MAGIC);
    put32(z, 0x224, page);
    put32(z, 0x228, ~page);
}

/* ATAG_CORE, optionally ATAG_CMDLINE, ATAG_NONE. Returns the length. */
static uint32_t fake_atags(unsigned char *a, const char *cmdline)
{
    uint32_t at = 20, words;

    memset(a, 0, 0x200);
    put32(a, 0, 5);
    put32(a, 4, OWA_CORE);
    if (cmdline) {
        words = 2 + ((uint32_t)strlen(cmdline) + 4) / 4;
        put32(a, at, words);
        put32(a, at + 4, OWA_CMDLINE);
        memcpy(a + at + 8, cmdline, strlen(cmdline));
        at += 4 * words;
    }
    return at + 8;
}

static int ramcon(const char *cmdline, uint32_t *size, uint32_t *addr)
{
    unsigned char a[0x200];
    uint32_t len = fake_atags(a, cmdline);

    *size = *addr = 0;
    return ow_atags_ramcon(a, len, size, addr);
}

static void test_segments(void)
{
    unsigned char b[TB_LEN], z[0x404], a[0x200];
    const uint32_t s0 = OWH_O_SEG, s1 = OWH_O_SEG + OWH_SEG_SIZE;
    uint32_t src[OWH_MAX_SEG] = { 0x90E08000u, 0x910B4000u }, page = 0, size = 0, addr = 0, alen;
    struct tbl_range avoid[2] = { { TS_Z_DST, 0x2AB230u }, { TS_A_DST, TS_A_LEN } };
    enum tbl_place kind;
    uint64_t value = 0;
    unsigned avoided = 9;
    int before = failures;

    /* header, bundle length, the payload's segment checksum */
    seg_blob(b);
    CHECK(ow_check_header(b, TB_LEN) == OW_OK && ow_nseg(b) == 2);
    CHECK(ow_bundle_len(b) == TB_LEN + 0x404u + 0xA8u);
    test_blob(b);
    CHECK(ow_bundle_len(b) == TB_LEN && ow_check_segments(b, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    {
        static const unsigned char five[8] = { 1, 2, 3, 4, 5, 0xFF, 0xFF, 0xFF };

        CHECK(ow_seg_sum(five, 5) == ow_rol1(0x04030201u) + 5u && ow_seg_sum(five, 4) == 0x04030201u);
        CHECK(ow_seg_sum(five, 0) == 0 && ow_seg_sum(five, 1) == 1 && ow_seg_sum(five, 6) == ow_rol1(0x04030201u) + 0xFF05u);
    }
    /* the segment table */
    CHECK(segs_with(0, 0xEA00007Eu, 0, 0xEA00007Eu) == OW_OK);
    CHECK(segs_with(s0 + OWH_SEG_LEN, 0, 0, 0xEA00007Eu) == OW_E_SEG_TABLE);
    CHECK(segs_with(s1 + OWH_SEG_DST, TS_A_DST + 2, OWH_O_ENTRY_R2, TS_A_DST + 2) == OW_E_SEG_TABLE);
    CHECK(segs_with(s1 + OWH_SEG_DST, 0xFFFFFFFCu, s1 + OWH_SEG_LEN, 8) == OW_E_SEG_TABLE);
    CHECK(segs_with(s1 + OWH_SEG_DST, 0xFFFFFFF8u, s1 + OWH_SEG_LEN, 8) == OW_OK);        /* ends with the address space */
    CHECK(segs_with(s1 + OWH_SEG_DST, 0xBFFFFFF8u, s1 + OWH_SEG_LEN, 8) == OW_E_SEG_DST); /* the last fixed deny range */
    CHECK(segs_with(s1 + OWH_SEG_DST, 0x8FDFFFFCu, 0, 0xEA00007Eu) == OW_E_SEG_DST);      /* runs into nothing, starts denied */
    CHECK(segs_with(s1 + OWH_SEG_DST, 0x8FE00000u, 0, 0xEA00007Eu) == OW_OK);
    CHECK(segs_with(s1 + OWH_SEG_DST, 0x70000000u, 0, 0xEA00007Eu) == OW_E_SEG_DST);
    CHECK(segs_with(s1 + OWH_SEG_DST, 0xBF1F6F00u, 0, 0xEA00007Eu) == OW_E_SEG_DST);
    CHECK(segs_with(s1 + OWH_SEG_DST, TB_PMEM, 0, 0xEA00007Eu) == OW_E_SEG_DST);             /* the word page */
    CHECK(segs_with(s1 + OWH_SEG_DST, TB_PMEM + 0x1000, 0, 0xEA00007Eu) == OW_E_SEG_DST);    /* the kernel's page */
    CHECK(segs_with(s1 + OWH_SEG_DST, TB_PMEM + 0x7FF00, 0, 0xEA00007Eu) == OW_E_SEG_DST);   /* ram_console */
    CHECK(segs_with(s1 + OWH_SEG_DST, TB_PMEM - 0x100, s1 + OWH_SEG_LEN, 0x104) == OW_E_SEG_DST); /* runs into the object */
    CHECK(segs_with(s1 + OWH_SEG_DST, TB_PMEM - 0x100, s1 + OWH_SEG_LEN, 0x100) == OW_OK);   /* ends right before it */
    CHECK(segs_with(s1 + OWH_SEG_DST, TB_PMEM + TB_PMEM_LEN, 0, 0xEA00007Eu) == OW_OK);
    CHECK(segs_with(OWH_O_RING_PA, 0x90000000u, OWH_O_RING_LEN, 0x1000) == OW_E_SEG_DST);   /* on the ring */
    CHECK(segs_with(s1 + OWH_SEG_DST, TS_Z_DST + 0x400, 0, 0xEA00007Eu) == OW_E_SEG_OVERLAP);
    CHECK(segs_with(s1 + OWH_SEG_DST, TS_Z_DST + 0x404, 0, 0xEA00007Eu) == OW_OK);
    CHECK(segs_with(s1 + OWH_SEG_DST, TS_Z_DST - 0xA4, 0, 0xEA00007Eu) == OW_E_SEG_OVERLAP);
    CHECK(segs_with(s1 + OWH_SEG_DST, TS_Z_DST - 0xA8, 0, 0xEA00007Eu) == OW_OK);
    CHECK(segs_with(OWH_O_ENTRY_PA, TS_Z_DST + 4, 0, 0xEA00007Eu) == OW_E_ENTRY);
    CHECK(segs_with(OWH_O_ENTRY_PA, 0, 0, 0xEA00007Eu) == OW_E_ENTRY);
    CHECK(segs_with(OWH_O_ENTRY_PA, TS_A_DST, 0, 0xEA00007Eu) == OW_OK);
    CHECK(segs_with(OWH_O_NSEG, 0, 0, 0xEA00007Eu) == OW_E_ENTRY);       /* an entry, no segments */
    CHECK(segs_with(OWH_O_NSEG, 0, OWH_O_ENTRY_PA, 0) == OW_OK);         /* no kernel */
    CHECK(segs_with(OWH_O_NSEG, 9, 0, 0xEA00007Eu) == OW_E_SEGMENTS);
    CHECK(segs_with(OWH_O_NSEG, 1, 0, 0xEA00007Eu) == OW_OK);
    seg_blob(b);
    CHECK(ow_seg_at(b, TS_Z_DST) == 0 && ow_seg_at(b, TS_A_DST) == 1 && ow_seg_at(b, TS_A_DST + 4) == OWH_MAX_SEG);
    /* where the loader put things */
    put32(b, OWH_O_SEG + OWH_SEG_LEN, 0x2AB230u);
    CHECK(ow_check_sources(b, 0x90E00000u, 0x2B5000u, src) == OW_OK);
    CHECK(ow_check_sources(b, 0x91E00000u, 0x2B5000u, src) == OW_E_SEG_SRC);  /* our memory runs onto the kernel's place */
    CHECK(ow_check_sources(b, 0x8FFFF000u, 0x2B5000u, src) == OW_E_SEG_SRC);  /* ... onto the ATAG list's */
    src[1] = 0x910B4002u;
    CHECK(ow_check_sources(b, 0x90E00000u, 0x2B5000u, src) == OW_E_SEG_SRC);
    src[1] = 0x910B5000u;                                                     /* outside what we own */
    CHECK(ow_check_sources(b, 0x90E00000u, 0x2B5000u, src) == OW_E_SEG_SRC);
    src[1] = 0x910B4000u;
    src[0] = 0x90E0A000u;                                                     /* the kernel's bytes run out of it */
    CHECK(ow_check_sources(b, 0x90E00000u, 0x2B5000u, src) == OW_E_SEG_SRC);
    src[0] = 0x90E08000u;
    CHECK(ow_check_sources(b, 0x90E00000u, 0x2B5000u, src) == OW_OK);
    /* placement that keeps off the destinations */
    fill();
    CHECK(tbl_find_place_avoid(process, kernel, 0x91E00000u, 0x1000000u, 0x2B5000u, OWH_BLOB_FLOOR, avoid, 2, &kind,
                                &avoided) == 0x500000u && avoided == 5);  /* 0x91e..0x922 would touch 0x92000000.. */
    CHECK(tbl_find_place_avoid(process, kernel, 0x91E00000u, 0x1000000u, 0x2B5000u, OWH_BLOB_FLOOR, NULL, 0, &kind,
                                &avoided) == 0 && avoided == 0);
    CHECK(tbl_find_place_avoid(process, kernel, 0x91E00000u, 0x400000u, 0x2B5000u, OWH_BLOB_FLOOR, avoid, 2, &kind,
                                &avoided) == TBL_NO_PLACE && avoided == 2);
    CHECK(tbl_find_place_avoid(process, kernel, 0x90000000u, 0x1000000u, 0x2B5000u, OWH_BLOB_FLOOR, avoid, 2, &kind,
                                NULL) == 0x100000u);                      /* the megabyte of the ATAG list is skipped */
    /* the zImage's breadcrumb address block */
    fake_zimage(z, TB_PMEM + 0x1000);
    CHECK(ow_zimage_crumb(z, 0x401, &page) == 0 && page == TB_PMEM + 0x1000);
    CHECK(ow_zimage_crumb(z, 0x3F, &page) == -1 && ow_zimage_crumb(z, 0x230, &page) == 0 &&
          ow_zimage_crumb(z, 0x22C, &page) == -3);
    z[OWZ_O_MAGIC] ^= 1;
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -1);
    fake_zimage(z, TB_PMEM + 0x1000);
    z[OWZ_O_TAG] ^= 1;
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -2);
    fake_zimage(z, TB_PMEM + 0x1000);
    put32(z, OWZ_O_BLOCK, 0x222);
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -3);
    put32(z, OWZ_O_BLOCK, 0x3C);
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -3);
    put32(z, OWZ_O_BLOCK, 0xFFFFFFF0u);
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -3);
    put32(z, OWZ_O_BLOCK, 0x224);
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -3);
    fake_zimage(z, TB_PMEM + 0x1000);
    put32(z, 0x228, ~(TB_PMEM + 0x1000) ^ 0x1000u);
    CHECK(ow_zimage_crumb(z, 0x401, &page) == -4);
    /* memparse and q20_ramcon= */
    CHECK(ow_memparse((const unsigned char *)"0x40000@", 8, &value) == 7 && value == 0x40000);
    CHECK(ow_memparse((const unsigned char *)"256K", 4, &value) == 4 && value == 0x40000);
    CHECK(ow_memparse((const unsigned char *)"1m 2", 4, &value) == 2 && value == 0x100000);
    CHECK(ow_memparse((const unsigned char *)"010", 3, &value) == 3 && value == 8);
    CHECK(ow_memparse((const unsigned char *)"0", 1, &value) == 1 && value == 0);
    CHECK(ow_memparse((const unsigned char *)"12a", 3, &value) == 2 && value == 12);
    CHECK(ow_memparse((const unsigned char *)"", 0, &value) == 0 && ow_memparse((const unsigned char *)"x1", 2, &value) == 0);
    CHECK(ow_memparse((const unsigned char *)"0x", 2, &value) == 0);
    CHECK(ow_memparse((const unsigned char *)"0xFFFFFFFFFFFF", 14, &value) == 0);
    CHECK(ramcon("nosmp q20_ramcon=0x40000@0xBFF3B000", &size, &addr) == 0 && size == 0x40000 && addr == 0xBFF3B000u);
    CHECK(ramcon("q20_ramcon=256K@0xbff3b000 console=null", &size, &addr) == 0 && size == 0x40000 && addr == 0xBFF3B000u);
    CHECK(ramcon("q20_ramcon=0x1000@0x90000000 q20_ramcon=0x40000@0xBFF3B000", &size, &addr) == 0 && addr == 0xBFF3B000u);
    CHECK(ramcon("q20_ramcon=0x40000@0xBFF3B000 q20_ramcon=0", &size, &addr) == -4);
    CHECK(ramcon("nosmp q20_ramcon=0", &size, &addr) == -4 && ramcon("q20_ramcon=0@0xBFF3B000", &size, &addr) == -4);
    CHECK(ramcon("q20_ramcon=0x40000", &size, &addr) == -4 && ramcon("q20_ramcon=@0xBFF3B000", &size, &addr) == -4);
    CHECK(ramcon("q20_ramcon=0x40000@0xBFF3B000x", &size, &addr) == -4 && ramcon("q20_ramcon=0x40000@", &size, &addr) == -4);
    CHECK(ramcon("q20_ramcon=0x40000@0x1BFF3B000", &size, &addr) == -4);
    CHECK(ramcon("nosmp xq20_ramcon=0x40000@0xBFF3B000", &size, &addr) == -3 && ramcon("nosmp", &size, &addr) == -3);
    CHECK(ramcon("", &size, &addr) == -3 && ramcon(NULL, &size, &addr) == -2);
    alen = fake_atags(a, "q20_ramcon=0x40000@0xBFF3B000");
    CHECK(ow_atags_ramcon(a, alen, &size, &addr) == 0 && ow_atags_ramcon(a, alen - 8, &size, &addr) == -1); /* no ATAG_NONE */
    CHECK(ow_atags_ramcon(a, alen - 2, &size, &addr) == -1 && ow_atags_ramcon(a, 12, &size, &addr) == -1);
    put32(a, 20, 0x1000); /* the command line tag claims more than there is */
    CHECK(ow_atags_ramcon(a, alen, &size, &addr) == -1);
    put32(a, 20, 1);
    CHECK(ow_atags_ramcon(a, alen, &size, &addr) == -1);
    alen = fake_atags(a, "q20_ramcon=0x40000@0xBFF3B000");
    put32(a, 4, 0x54410002u);
    CHECK(ow_atags_ramcon(a, alen, &size, &addr) == -1);
    /* both together, against the object of this boot */
    fake_zimage(z, TB_PMEM + 0x1000);
    alen = fake_atags(a, "nosmp q20_ramcon=0x40000@0xBFF3B000");
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM + 0x1000, TB_PMEM_LEN) == OW_E_CRUMB_ADDR);
    CHECK(ow_check_linux(a, alen, a, alen, TB_PMEM, TB_PMEM_LEN) == OW_E_ZIMAGE);
    CHECK(ow_check_linux(z, 0x401, z, 0x400, TB_PMEM, TB_PMEM_LEN) == OW_E_ATAGS);
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM, 0x7F000) == OW_E_RAMCON);  /* the console runs out of the object */
    alen = fake_atags(a, "nosmp q20_ramcon=0x40000@0xBFF3C000");
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM, TB_PMEM_LEN) == OW_E_RAMCON);
    alen = fake_atags(a, "nosmp q20_ramcon=0x41000@0xBFF3B000");
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM, TB_PMEM_LEN) == OW_E_RAMCON);
    alen = fake_atags(a, "nosmp");
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM, TB_PMEM_LEN) == OW_E_RAMCON);
    fake_zimage(z, TB_PMEM + 0x1000);
    alen = fake_atags(a, "q20_ramcon=0x40000@0xBFF3C000");
    CHECK(ow_check_linux(z, 0x401, a, alen, TB_PMEM + 0x1000, TB_PMEM_LEN) == OW_E_CRUMB_ADDR);
    /* the writable-page policy: the kernel's breadcrumb page only when the caller says Linux */
    CHECK(ow_rw_target_ok(TB_PMEM + 0x1000, 0x1000, TB_PMEM, TB_PMEM_LEN, 1, 0));
    CHECK(!ow_rw_target_ok(TB_PMEM + 0x40000, 0x1000, TB_PMEM, TB_PMEM_LEN, 1, 0) &&
          !ow_rw_target_ok(TB_PMEM + 0x41000, 0x1000, TB_PMEM, TB_PMEM_LEN, 1, 0));
    CHECK(!ow_rw_target_ok(TB_PMEM + 0x1000, 0x2000, TB_PMEM, TB_PMEM_LEN, 1, 0) &&
          !ow_rw_target_ok(TB_PMEM + 0x1000, 0x1000, TB_PMEM, 0x1000, 1, 0));
    CHECK(!ow_rw_target_ok(0x2A03F000u + 0x1000, 0x1000, 0x2A03F000u, 0x80000, 1, 0)); /* "the object" must be in preservedmem */
    CHECK(ow_rw_target_ok(TB_PMEM, 0x1000, TB_PMEM, TB_PMEM_LEN, 1, 0) && ow_rw_target_ok(0x0208A000u, 0x1000, 0, 0, 1, 0));
    printf("handoff segments: table, bundle length, checksum, placement, zImage block, ATAG command line %s\n",
           failures == before ? "ok" : "FAILED");
}

/* ATAG_CORE, n ATAG_MEM (size, start), ATAG_NONE. Returns the length. */
static uint32_t mem_atags(unsigned char *a, const uint32_t (*banks)[2], unsigned n)
{
    uint32_t at = 20;
    unsigned i;

    memset(a, 0, 0x200);
    put32(a, 0, 5);
    put32(a, 4, OWA_CORE);
    for (i = 0; i < n; i++, at += 16) {
        put32(a, at, 4);
        put32(a, at + 4, OWA_MEM);
        put32(a, at + 8, banks[i][0]);
        put32(a, at + 12, banks[i][1]);
    }
    return at + 8;
}

/* Where CPU1's park page may be, and who may map it writable. */
static void test_park(void)
{
    static const uint32_t device[2][2] = { { 0x2F100000u, 0x90000000u }, { 0x40000000u, 0xC0000000u } };
    static const uint32_t wide[1][2] = { { 0x30000000u, 0x90000000u } };
    static const uint32_t upto[2][2] = { { TB_PARK - 0x90000000u, 0x90000000u }, { 0, TB_PARK } };
    static const uint32_t last[1][2] = { { 0x1000u, TB_PARK + 0xFFFu } };
    unsigned char b[TB_LEN], a[0x200];
    uint32_t banks = 9, alen;
    int before = failures;

    /* the page itself */
    CHECK(ow_park_ok(TB_PARK, TB_PMEM, TB_PMEM_LEN));
    CHECK(TB_PARK == TB_PMEM + TB_PMEM_LEN && OWM_PARK_BYTES == 0x1000);
    CHECK(ow_park_ok(0xBFFF6000u, TB_PMEM, TB_PMEM_LEN) && !ow_park_ok(0xBFFF7000u, TB_PMEM, TB_PMEM_LEN));
    CHECK(!ow_park_ok(0, TB_PMEM, TB_PMEM_LEN) && !ow_park_ok(TB_PARK + 4, TB_PMEM, TB_PMEM_LEN));
    CHECK(!ow_park_ok(TB_PMEM, TB_PMEM, TB_PMEM_LEN) && !ow_park_ok(TB_PMEM + 0x1000, TB_PMEM, TB_PMEM_LEN) &&
          !ow_park_ok(TB_PMEM + TB_PMEM_LEN - 0x1000, TB_PMEM, TB_PMEM_LEN)); /* on the bb2droid_trace object */
    CHECK(!ow_park_ok(0xBFEFA000u, TB_PMEM, TB_PMEM_LEN) && !ow_park_ok(0xBFE00000u, TB_PMEM, TB_PMEM_LEN)); /* stock objects */
    CHECK(!ow_park_ok(0xBF1F7000u, TB_PMEM, TB_PMEM_LEN) && !ow_park_ok(0x2A03F000u, TB_PMEM, TB_PMEM_LEN) &&
          !ow_park_ok(0x92000000u, TB_PMEM, TB_PMEM_LEN) && !ow_park_ok(0xFFFFF000u, TB_PMEM, TB_PMEM_LEN));
    CHECK(ow_park_ok(TB_PMEM, TB_PARK, 0x1000) && ow_park_ok(TB_PARK, 0, 0)); /* only "not on the other object" depends on it */
    /* against a blob */
    test_blob(b);
    CHECK(ow_check_park(b, TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    CHECK(ow_check_park(b, TB_PARK, 0x100000, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    CHECK(ow_check_park(b, TB_PARK, 0xFFF, TB_PMEM, TB_PMEM_LEN) == OW_E_PARK);
    CHECK(ow_check_park(b, TB_PARK, 0, TB_PMEM, TB_PMEM_LEN) == OW_E_PARK);
    CHECK(ow_check_park(b, TB_PMEM + 0x3000, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_E_PARK);
    put32(b, OWH_O_RING_PA, TB_PARK - 0x2000);
    put32(b, OWH_O_RING_LEN, 0x2000);
    CHECK(ow_check_park(b, TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    put32(b, OWH_O_RING_LEN, 0x2001);
    CHECK(ow_check_park(b, TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_E_PARK); /* on the ring */
    put32(b, OWH_O_RING_PA, 0);
    put32(b, OWH_O_RING_LEN, 0);
    put32(b, OWH_O_DENY + 8 * 5, TB_PARK + 0xFFF);     /* a deny range that ends in the page */
    put32(b, OWH_O_DENY + 8 * 5 + 4, TB_PARK + 0xFFF);
    CHECK(ow_check_park(b, TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_E_PARK);
    CHECK(ow_check_park(b, TB_PARK + 0x1000, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    seg_blob(b);
    CHECK(ow_check_park(b, TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    put32(b, OWH_O_SEG + OWH_SEG_SIZE + OWH_SEG_DST, TB_PARK + 0xFFC); /* a destination that ends in the page */
    CHECK(ow_check_park(b, TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_E_PARK);
    CHECK(ow_check_park(b, TB_PARK + 0x2000, 0x1000, TB_PMEM, TB_PMEM_LEN) == OW_OK);
    /* the writable-page policy: the park page only when the caller names it, and only a good one */
    CHECK(ow_rw_target_ok(TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PARK));
    CHECK(!ow_rw_target_ok(TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0) &&
          !ow_rw_target_ok(TB_PARK, 0x1000, TB_PMEM, TB_PMEM_LEN, 1, 0));
    CHECK(!ow_rw_target_ok(TB_PARK + 0x1000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PARK) &&
          !ow_rw_target_ok(TB_PARK - 0x1000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PARK) &&
          !ow_rw_target_ok(TB_PARK, 0x2000, TB_PMEM, TB_PMEM_LEN, 0, TB_PARK));
    CHECK(!ow_rw_target_ok(0x2A03F000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0x2A03F000u));   /* IMEM named as the park page */
    CHECK(!ow_rw_target_ok(0xBF1F7000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0xBF1F7000u));   /* the table of contents */
    CHECK(!ow_rw_target_ok(0xBFE00000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0xBFE00000u));   /* a stock object */
    CHECK(!ow_rw_target_ok(0x92000000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, 0x92000000u));   /* Linux memory */
    CHECK(!ow_rw_target_ok(TB_PMEM + 0x40000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PMEM + 0x40000)); /* ram_console */
    CHECK(!ow_rw_target_ok(TB_PMEM + 0x1000, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PMEM + 0x1000));
    CHECK(ow_rw_target_ok(TB_PMEM, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PARK) &&
          ow_rw_target_ok(0x0208A000u, 0x1000, TB_PMEM, TB_PMEM_LEN, 0, TB_PARK));          /* the others are as before */
    /* the kernel's memory banks */
    alen = mem_atags(a, device, 2);
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == 0 && banks == 2);
    CHECK(ow_atags_mem_hits(a, alen, 0xBF0FF000u, 0x1000, &banks) == 1 && ow_atags_mem_hits(a, alen, 0xBF100000u, 0x1000, &banks) == 0);
    CHECK(ow_atags_mem_hits(a, alen, 0xBFFFF000u, 0x1000, &banks) == 0 && ow_atags_mem_hits(a, alen, 0xBFFFF000u, 0x1001, &banks) == 1);
    CHECK(ow_atags_mem_hits(a, alen, 0xFFFFF000u, 0x1000, &banks) == 1 && ow_atags_mem_hits(a, alen, 0x8FFFF000u, 0x1000, &banks) == 0);
    alen = mem_atags(a, wide, 1);
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == 1 && banks == 1);
    alen = mem_atags(a, upto, 2);                     /* a bank that ends where the page starts; an empty bank on it */
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == 0 && banks == 2);
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK - 1, 0x1000, &banks) == 1);
    alen = mem_atags(a, last, 1);                     /* a bank that starts on the page's last byte */
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == 1);
    alen = mem_atags(a, device, 0);
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == 0 && banks == 0); /* the caller refuses a list without banks */
    alen = fake_atags(a, "nosmp q20_ramcon=0x40000@0xBFF3B000");
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == 0 && banks == 0);
    memset(a, 0x11, sizeof(a));
    CHECK(ow_atags_mem_hits(a, 64, TB_PARK, 0x1000, &banks) == -1);
    alen = mem_atags(a, device, 2);
    CHECK(ow_atags_mem_hits(a, alen - 8, TB_PARK, 0x1000, &banks) == -1);   /* no ATAG_NONE */
    CHECK(ow_atags_mem_hits(a, 12, TB_PARK, 0x1000, &banks) == -1 && ow_atags_mem_hits(a, alen + 2, TB_PARK, 0x1000, &banks) == -1);
    put32(a, 20, 3);                                  /* an ATAG_MEM too short for size and start */
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == -1);
    put32(a, 20, 0x1000);                             /* a tag longer than the list */
    CHECK(ow_atags_mem_hits(a, alen, TB_PARK, 0x1000, &banks) == -1);
    CHECK(strcmp(ow_err_name(OW_E_PARK), "PARK-PAGE") == 0 && strcmp(ow_err_name(OW_E_PARK_LINUX), "PARK-IN-LINUX-MEMORY") == 0);
    printf("handoff park page: placement, blob overlaps, writable-page policy, ATAG memory banks %s\n",
           failures == before ? "ok" : "FAILED");
}

/* ------------------------------------------------------------------ TrustZone pet */
#define TZ_PID 1957923u
#define TZ_COUNTER 0x000001A4u
#define TZ_VA 0x0806AF74u
#define TZ_BUF 0x81ED0000u

/* test_blob() turned into what make-payload.py --preset t1 writes: version 2, F_TZ_PET, one pet, the
 * window in the eighth deny slot. */
static void tz_blob(unsigned char *b)
{
    test_blob(b);
    put32(b, OWH_O_VERSION, OWH_VERSION_TZ);
    put32(b, OWH_O_FLAGS, 0x0E5);
    put32(b, OWH_O_TZ_COUNT, 0x100001u);
    put32(b, OWH_O_TZ_WIN_LO, 0x81CC5000u);
    put32(b, OWH_O_TZ_WIN_LAST, 0x86432FFFu);
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
}

static enum ow_err tz_with(uint32_t at, uint32_t value)
{
    unsigned char b[TB_LEN];
    enum ow_err e;

    tz_blob(b);
    put32(b, at, value);
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
    e = ow_check_header(b, TB_LEN);
    return e != OW_OK ? e : ow_check_tz_header(b);
}

static void tz_token(uint32_t number, unsigned char *token)
{
    uint32_t k;

    for (k = 0; k < OWT_TOKEN_BYTES; k++)
        token[k] = (unsigned char)(number * 31u + k * 7u + 0x11u);
}

/* The file as tzwdt-state writes it (same keys, same order). `drop`: a key to leave out; `extra`: a
 * line to add before "end=1". Returns the length. */
static uint32_t tz_text(char *t, size_t room, uint32_t tokens, const char *check, const char *drop,
                        const char *extra)
{
    static const char *const keys[] = { "tzwdt_export", "time_epoch", "mono_ns", "bide_pid", "bide_base", "counter",
                                        "counter_va", "h", "h_entries", "h_hashed", "h_seek_skipped", "timer_found",
                                        "timer_period_ns", "timer_left_ns", "timer_expiry_clock_ns", "next_pet_epoch",
                                        "tzbuf_check", "tzbuf_pa", "tzbuf_words", "tzbuf_status", "tzbuf_value",
                                        "tokens" };
    char value[22][80], hex[65];
    unsigned char token[OWT_TOKEN_BYTES];
    size_t at = 0;
    uint32_t i, k;

    snprintf(value[0], 80, "1");
    snprintf(value[1], 80, "1796307000");
    snprintf(value[2], 80, "1000000000000");
    snprintf(value[3], 80, "%u", TZ_PID);
    snprintf(value[4], 80, "0x08052000");
    snprintf(value[5], 80, "0x%08x", TZ_COUNTER);
    snprintf(value[6], 80, "0x%08x", TZ_VA);
    snprintf(value[7], 80, "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
    snprintf(value[8], 80, "311");
    snprintf(value[9], 80, "300");
    snprintf(value[10], 80, "11");
    snprintf(value[11], 80, "1");
    snprintf(value[12], 80, "480000000000");
    snprintf(value[13], 80, "450000000000");
    snprintf(value[14], 80, "1450000000000");
    snprintf(value[15], 80, "1796307450");
    snprintf(value[16], 80, "%s", check);
    snprintf(value[17], 80, "0x%08x", TZ_BUF);
    snprintf(value[18], 80, "0xc,0xc,0x1,0x0003f840,0x000001a4,0x20");
    snprintf(value[19], 80, "0x0");
    snprintf(value[20], 80, "0x00000001");
    snprintf(value[21], 80, "%u", tokens);
    for (i = 0; i < 22; i++)
        if (!drop || strcmp(drop, keys[i]) != 0)
            at += (size_t)snprintf(t + at, room - at, "%s=%s\n", keys[i], value[i]);
    for (i = 0; i < tokens; i++) {
        tz_token(TZ_COUNTER + 1 + i, token);
        for (k = 0; k < OWT_TOKEN_BYTES; k++)
            snprintf(hex + 2 * k, 3, "%02x", token[k]);
        snprintf(value[0], 80, "token.0x%08x", TZ_COUNTER + 1 + i);
        if (!drop || strcmp(drop, value[0]) != 0)
            at += (size_t)snprintf(t + at, room - at, "%s=%s\n", value[0], hex);
    }
    if (extra)
        at += (size_t)snprintf(t + at, room - at, "%s\n", extra);
    if (!drop || strcmp(drop, "end") != 0)
        at += (size_t)snprintf(t + at, room - at, "end=1\n");
    return (uint32_t)at;
}

/* One value replaced in a good file. */
static enum ow_xerr tz_parse_with(const char *from, const char *to)
{
    static char t[0x6000], u[0x6000];
    static struct ow_export x;
    uint32_t n = tz_text(t, sizeof(t), 16, "MATCH", NULL, NULL);
    char *at = strstr(t, from);

    if (!at)
        return (enum ow_xerr)-1;
    memcpy(u, t, (size_t)(at - t));
    strcpy(u + (at - t), to);
    strcpy(u + (at - t) + strlen(to), at + strlen(from));
    (void)n;
    return ow_export_parse(u, (uint32_t)strlen(u), &x);
}

static void test_tz(void)
{
    static char t[0x6000];
    static struct ow_export x, y;
    static unsigned char b[TB_LEN], table[OWT_BYTES + 8], token[OWT_TOKEN_BYTES];
    uint32_t n, i, k, h, left = 0;
    int before = failures;

    /* (1) header */
    tz_blob(b);
    CHECK(ow_check_header(b, TB_LEN) == OW_OK && ow_tz(b) && ow_check_tz_header(b) == OW_OK && ow_tz_pets(b) == 1);
    test_blob(b);
    CHECK(!ow_tz(b));
    put32(b, OWH_O_VERSION, 2); /* version 2 without the flag: a version 1 blob */
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
    CHECK(ow_check_header(b, TB_LEN) == OW_OK && !ow_tz(b));
    CHECK(tz_with(OWH_O_VERSION, 1) == OW_E_VERSION && tz_with(OWH_O_VERSION, 3) == OW_E_VERSION);
    CHECK(tz_with(OWH_O_NDENY, 7) == OW_OK && tz_with(OWH_O_NDENY, 8) == OW_E_TZ_DENY);
    CHECK(tz_with(OWH_O_TZ_WIN_LO, 0x81CC5004u) == OW_E_TZ_WINDOW && tz_with(OWH_O_TZ_WIN_LAST, 0x86432FFEu) == OW_E_TZ_WINDOW);
    CHECK(tz_with(OWH_O_TZ_WIN_LO, 0x81CC4000u) == OW_E_TZ_WINDOW && tz_with(OWH_O_TZ_WIN_LAST, 0x86433FFFu) == OW_E_TZ_WINDOW);
    CHECK(tz_with(OWH_O_TZ_WIN_LAST, 0x81CC4FFFu) == OW_E_TZ_WINDOW); /* last below first */
    CHECK(tz_with(OWH_O_TZ_WIN_LAST, 0x81CC5FFFu) == OW_OK);          /* a window of one page */
    tz_blob(b);
    put32(b, OWH_O_TZ_WIN_LO, 0x8EC00000u);
    put32(b, OWH_O_TZ_WIN_LAST, 0x8F6FFFFFu);
    CHECK(ow_check_tz_header(b) == OW_OK);
    put32(b, OWH_O_TZ_WIN_LAST, 0x8F7FFFFFu); /* into TrustZone RAM */
    CHECK(ow_check_tz_header(b) == OW_E_TZ_WINDOW);
    put32(b, OWH_O_TZ_WIN_LO, 0x8F800000u);
    put32(b, OWH_O_TZ_WIN_LAST, 0x8FAFFFFFu);
    CHECK(ow_check_tz_header(b) == OW_OK);
    put32(b, OWH_O_TZ_WIN_LO, 0x8F700000u);
    CHECK(ow_check_tz_header(b) == OW_E_TZ_WINDOW);
    put32(b, OWH_O_TZ_WIN_LO, 0x81CC5000u); /* across two of the ranges */
    CHECK(ow_check_tz_header(b) == OW_E_TZ_WINDOW);
    CHECK(tz_with(OWH_O_TZ_COUNT, 0x100000u) == OW_E_TZ_COUNT && tz_with(OWH_O_TZ_COUNT, 0x100019u) == OW_E_TZ_COUNT);
    CHECK(tz_with(OWH_O_TZ_COUNT, 0x100018u) == OW_OK && tz_with(OWH_O_TZ_COUNT, 0x000001u) == OW_E_TZ_COUNT);
    CHECK(tz_with(OWH_O_KPSS_BASE, 0) == OW_E_TZ_KPSS);
    tz_blob(b);
    put32(b, OWH_O_MEM_SIZE, TB_LEN + 0x3FC);
    CHECK(ow_check_tz_header(b) == OW_E_TZ_ROOM);
    put32(b, OWH_O_MEM_SIZE, TB_LEN + 0x400);
    CHECK(ow_check_tz_header(b) == OW_OK);

    /* (2) the export */
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &x) == OWX_OK);
    CHECK(x.pid == TZ_PID && x.counter == TZ_COUNTER && x.counter_va == TZ_VA && x.tzbuf_pa == TZ_BUF);
    CHECK(x.tokens == 16 && x.stored == 16 && x.time_epoch == 1796307000u);
    CHECK(x.expiry_ns == 1450000000000ull && x.period_ns == 480000000000ull);
    for (i = 0; i < 16; i++) {
        tz_token(TZ_COUNTER + 1 + i, token);
        CHECK(memcmp(x.token[i], token, OWT_TOKEN_BYTES) == 0);
    }
    CHECK(ow_export_parse(t, n - 1, &y) == OWX_OK);             /* the last newline may be missing */
    CHECK(ow_export_parse(t, n - 2, &y) == OWX_FRAME);          /* "end=" : not the last line */
    CHECK(ow_export_parse(t, n - 6, &y) == OWX_FRAME);          /* cut after the last token */
    CHECK(ow_export_parse(t, n - 7, &y) == OWX_FRAME);          /* cut inside the last token: no end line */
    CHECK(ow_export_parse(t, 0, &y) == OWX_SIZE && ow_export_parse(t, 15, &y) == OWX_FRAME);
    CHECK(ow_export_parse(t, 10, &y) == OWX_LINE);              /* "tzwdt_expo": no '=' */
    for (i = 1; i + 1 < n; i += 97) { /* a file cut anywhere is refused */
        enum ow_xerr e = ow_export_parse(t, i, &y);

        CHECK(e != OWX_OK);
    }
    n = tz_text(t, sizeof(t), 24, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &y) == OWX_OK && y.tokens == 24 && y.stored == 24);
    n = tz_text(t, sizeof(t), 40, "MATCH", NULL, NULL); /* more than the table holds: the first 24 */
    CHECK(ow_export_parse(t, n, &y) == OWX_OK && y.tokens == 40 && y.stored == 24);
    tz_token(TZ_COUNTER + 24, token);
    CHECK(memcmp(y.token[23], token, OWT_TOKEN_BYTES) == 0);
    n = tz_text(t, sizeof(t), 1, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &y) == OWX_OK && y.stored == 1);
    n = tz_text(t, sizeof(t), 0, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &y) == OWX_TOKENS);
    n = tz_text(t, sizeof(t), 200, "MATCH", NULL, NULL);
    CHECK(n > OWX_FILE_MAX && ow_export_parse(t, n, &y) == OWX_SIZE);
    n = tz_text(t, sizeof(t), 16, "MISMATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &y) == OWX_TZCHECK);
    n = tz_text(t, sizeof(t), 16, "UNAVAILABLE", NULL, NULL); /* the reference parser takes it; the contract does not */
    CHECK(ow_export_parse(t, n, &y) == OWX_TZCHECK);
    n = tz_text(t, sizeof(t), 16, "MATCH ", NULL, NULL);
    CHECK(ow_export_parse(t, n, &y) == OWX_TZCHECK);
    {
        static const struct {
            const char *key;
            enum ow_xerr want;
        } missing[] = { { "tzwdt_export", OWX_FRAME }, { "end", OWX_FRAME }, { "tzbuf_check", OWX_TZCHECK },
                        { "timer_found", OWX_TIMER }, { "timer_period_ns", OWX_TIMER },
                        { "timer_expiry_clock_ns", OWX_TIMER }, { "bide_pid", OWX_FIELD }, { "counter", OWX_FIELD },
                        { "counter_va", OWX_FIELD }, { "tzbuf_pa", OWX_FIELD }, { "tokens", OWX_TOKENS },
                        { "token.0x000001a5", OWX_TOKENS }, { "token.0x000001ac", OWX_TOKENS },
                        { "token.0x000001b4", OWX_TOKENS }, { "time_epoch", OWX_OK }, { "h", OWX_OK },
                        { "bide_base", OWX_OK }, { "tzbuf_words", OWX_OK } };

        for (i = 0; i < sizeof(missing) / sizeof(missing[0]); i++) {
            n = tz_text(t, sizeof(t), 16, "MATCH", missing[i].key, NULL);
            CHECK(ow_export_parse(t, n, &y) == missing[i].want);
        }
    }
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "counter=0x000001a4"); /* a key twice */
    CHECK(ow_export_parse(t, n, &y) == OWX_REPEAT);
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "token.0x000001a5=00");
    CHECK(ow_export_parse(t, n, &y) == OWX_REPEAT);
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "no equals sign");
    CHECK(ow_export_parse(t, n, &y) == OWX_LINE);
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "");
    CHECK(ow_export_parse(t, n, &y) == OWX_LINE);
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "=1");
    CHECK(ow_export_parse(t, n, &y) == OWX_LINE);
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "x=\x01");
    CHECK(ow_export_parse(t, n, &y) == OWX_LINE);
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, "x=1\r");
    CHECK(ow_export_parse(t, n, &y) == OWX_LINE);
    /* one more token line than `tokens` says; a number that is not counter + 1 + i */
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL,
                "token.0x000001b5=0000000000000000000000000000000000000000000000000000000000000000");
    CHECK(ow_export_parse(t, n, &y) == OWX_TOKENS);
    n = tz_text(t, sizeof(t), 16, "MATCH", "token.0x000001a8",
                "token.0x000001b5=0000000000000000000000000000000000000000000000000000000000000000");
    CHECK(ow_export_parse(t, n, &y) == OWX_TOKENS);
    CHECK(tz_parse_with("counter=0x000001a4", "counter=0x000001a3") == OWX_TOKENS); /* tokens of another counter */
    CHECK(tz_parse_with("counter=0x000001a4", "counter=0x1a4") == OWX_OK);
    CHECK(tz_parse_with("counter=0x000001a4", "counter=0x0000001a4") == OWX_FIELD);
    CHECK(tz_parse_with("counter=0x000001a4", "counter=0x") == OWX_FIELD);
    CHECK(tz_parse_with("counter=0x000001a4", "counter=420") == OWX_TOKENS); /* hex: 0x420 */
    CHECK(tz_parse_with("counter=0x000001a4", "counter=0x1a4 ") == OWX_FIELD);
    CHECK(tz_parse_with("counter_va=0x0806af74", "counter_va=0x0806af75") == OWX_FIELD);
    CHECK(tz_parse_with("counter_va=0x0806af74", "counter_va=0x00000000") == OWX_FIELD);
    CHECK(tz_parse_with("bide_pid=1957923", "bide_pid=0") == OWX_FIELD);
    CHECK(tz_parse_with("bide_pid=1957923", "bide_pid=-5") == OWX_FIELD);
    CHECK(tz_parse_with("bide_pid=1957923", "bide_pid=0x1de023") == OWX_FIELD);
    CHECK(tz_parse_with("bide_pid=1957923", "bide_pid=4294967296") == OWX_FIELD);
    CHECK(tz_parse_with("timer_found=1", "timer_found=0") == OWX_TIMER);
    CHECK(tz_parse_with("timer_period_ns=480000000000", "timer_period_ns=0") == OWX_TIMER);
    CHECK(tz_parse_with("timer_expiry_clock_ns=1450000000000", "timer_expiry_clock_ns=18446744073709551615") == OWX_OK);
    CHECK(tz_parse_with("timer_expiry_clock_ns=1450000000000", "timer_expiry_clock_ns=18446744073709551616") == OWX_TIMER);
    CHECK(tz_parse_with("timer_expiry_clock_ns=1450000000000", "timer_expiry_clock_ns=1.45e12") == OWX_TIMER);
    CHECK(tz_parse_with("tokens=16", "tokens=15") == OWX_TOKENS && tz_parse_with("tokens=16", "tokens=17") == OWX_TOKENS);
    CHECK(tz_parse_with("tokens=16", "tokens=0x10") == OWX_TOKENS);
    /* a token that is not 64 hex digits */
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, NULL);
    {
        char *line = strstr(t, "token.0x000001a7=");

        line[17 + 10] = 'g';
        CHECK(ow_export_parse(t, n, &y) == OWX_TOKENS);
        line[17 + 10] = 'A'; /* upper case digits are digits */
        CHECK(ow_export_parse(t, n, &y) == OWX_OK);
        memmove(line + 17, line + 19, strlen(line + 19) + 1); /* 62 digits */
        CHECK(ow_export_parse(t, n - 2, &y) == OWX_TOKENS);
    }

    /* (3) the time to the next stock pet */
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 1000000000000ull, &left) == 0 && left == 450000);
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 1030000000001ull, &left) == 0 && left == 419999);
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 1450000000000ull, &left) == -1 && left == 0);
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 1500000000000ull, &left) == -1);
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 970000000000ull, &left) == 0 && left == 480000);
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 969999999999ull, &left) == -2 && left == 0);
    CHECK(ow_tz_left(1450000000000ull, 480000000000ull, 0, &left) == -2);

    /* (3) the buffer page: aligned, inside the header's window, on nothing of ours */
    tz_blob(b);
    CHECK(ow_check_tzbuf(b, TZ_BUF, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);
    CHECK(ow_check_tzbuf(b, TZ_BUF + 0x800, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_tzbuf(b, 0x81CC5000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);
    CHECK(ow_check_tzbuf(b, 0x81CC4000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_tzbuf(b, 0x86432000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);
    CHECK(ow_check_tzbuf(b, 0x86433000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_tzbuf(b, 0x8EC00000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_tzbuf(b, 0, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_tzbuf(b, 0xFFFFF000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_WINDOW);
    /* overlap needs a window that reaches our memory: no header that passes has one, the check is
     * a second line. Widen the window by hand. */
    put32(b, OWH_O_TZ_WIN_LO, 0x80000000u);
    put32(b, OWH_O_TZ_WIN_LAST, 0xBFFFFFFFu);
    CHECK(ow_check_tzbuf(b, 0x90903000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);
    CHECK(ow_check_tzbuf(b, 0x90904000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_tzbuf(b, 0x9090C000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_tzbuf(b, 0x9090D000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);
    CHECK(ow_check_tzbuf(b, TB_PMEM, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_tzbuf(b, TB_PMEM + TB_PMEM_LEN - 0x1000, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, 0) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_tzbuf(b, TB_PMEM - 0x1000, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);
    CHECK(ow_check_tzbuf(b, TB_PARK, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_tzbuf(b, TB_PARK, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, 0) == OW_OK);
    put32(b, OWH_O_RING_PA, 0xBFFFB000u);
    put32(b, OWH_O_RING_LEN, 0x2000);
    CHECK(ow_check_tzbuf(b, 0xBFFFC000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_tzbuf(b, 0xBFFFD000u, 0x90904000u, 0x9000, TB_PMEM, TB_PMEM_LEN, TB_PARK) == OW_OK);

    /* (4) the table: the layout the payload expects (bb10/payload), the checksum by its definition */
    memset(table, 0xEE, sizeof(table));
    ow_tz_table(table, &x, 449123, TZ_COUNTER, 37);
    CHECK(ow_le32(table + 0x00) == 0x5A303251u && ow_le32(table + 0x04) == 16 && ow_le32(table + 0x08) == TZ_BUF);
    CHECK(ow_le32(table + 0x0C) == TZ_COUNTER + 1 && ow_le32(table + 0x14) == 449123 && ow_le32(table + 0x18) == TZ_COUNTER &&
          ow_le32(table + 0x1C) == 37);
    for (i = 0; i < 16; i++) {
        tz_token(TZ_COUNTER + 1 + i, token);
        CHECK(memcmp(table + 0x20 + 32 * i, token, 32) == 0);
    }
    for (i = 0x20 + 32 * 16, k = 0; i < OWT_BYTES; i++)
        k += table[i] != 0;
    CHECK(k == 0 && table[OWT_BYTES] == 0xEE); /* the rest of the table is 0, nothing behind it is touched */
    for (i = 0, h = 0; i < 0x20 + 32 * 16; i += 4)
        h = ((h << 1) | (h >> 31)) + (i == 0x10 ? 0 : ow_le32(table + i));
    CHECK(h == ow_le32(table + 0x10) && h == ow_tz_table_sum(table) && h != 0);
    CHECK(ow_tz_table_diff(table, &x, 449123, TZ_COUNTER, 37) == 0);
    CHECK(ow_tz_table_diff(table, &x, 449124, TZ_COUNTER, 37) != 0 && ow_tz_table_diff(table, &x, 449123, TZ_COUNTER, 38) != 0);
    table[0x20 + 32 * 5 + 7] ^= 1; /* one bit of a token */
    CHECK(ow_tz_table_diff(table, &x, 449123, TZ_COUNTER, 37) == 1 && ow_tz_table_sum(table) != ow_le32(table + 0x10));
    table[0x20 + 32 * 5 + 7] ^= 1;
    table[0x3FF] = 1; /* behind the tokens: outside the checksum, inside the comparison */
    CHECK(ow_tz_table_diff(table, &x, 449123, TZ_COUNTER, 37) == 1 && ow_tz_table_sum(table) == ow_le32(table + 0x10));
    ow_tz_table(table, &y, 0, 0, 0); /* y: the last good parse above (16 tokens, one in upper case) */
    CHECK(ow_le32(table + 0x04) == y.stored && ow_tz_table_sum(table) == ow_le32(table + 0x10));
    n = tz_text(t, sizeof(t), 40, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &y) == OWX_OK);
    ow_tz_table(table, &y, 1, 2, 3);
    CHECK(ow_le32(table + 0x04) == 24 && ow_tz_table_sum(table) == ow_le32(table + 0x10) && table[0x31F] != 0 &&
          ow_le32(table + 0x320) == 0);
    put32(table, 0x04, 0);
    CHECK(ow_tz_table_sum(table) == 0);
    put32(table, 0x04, 25);
    CHECK(ow_tz_table_sum(table) == 0);
    CHECK(strcmp(ow_err_name(OW_E_TZBUF_OVERLAP), "TZ-BUFFER-OVERLAP") == 0 && strcmp(ow_err_name(OW_E_TZ_DENY), "TZ-DENY-COUNT") == 0);
    CHECK(strcmp(ow_xerr_name(OWX_TOKENS), "EXPORT-TOKENS") == 0 && strcmp(ow_xerr_name(OWX_OK), "OK") == 0);
    printf("tabletest: TrustZone pet (header, export parser, time left, buffer page, token table): %s\n",
           failures == before ? "ok" : "FAILED");
}

/* ------------------------------------------------------------------ the Q20Z block,
 * q20_park= and ATAG_INITRD2 */
/* ATAG_CORE, one ATAG_MEM, ATAG_CMDLINE, optionally ATAG_INITRD2 (start, size; words = 0: none), ATAG_NONE. */
static uint32_t full_atags(unsigned char *a, const char *cmdline, uint32_t initrd_words, uint32_t start,
                           uint32_t size)
{
    uint32_t at = 20, words;

    memset(a, 0, 0x200);
    put32(a, 0, 5);
    put32(a, 4, OWA_CORE);
    put32(a, at, 4);
    put32(a, at + 4, OWA_MEM);
    put32(a, at + 8, 0x10000000u);
    put32(a, at + 12, 0x90000000u);
    at += 16;
    if (cmdline) {
        words = 2 + ((uint32_t)strlen(cmdline) + 4) / 4;
        put32(a, at, words);
        put32(a, at + 4, OWA_CMDLINE);
        memcpy(a + at + 8, cmdline, strlen(cmdline));
        at += 4 * words;
    }
    if (initrd_words) {
        put32(a, at, initrd_words);
        put32(a, at + 4, OWA_INITRD2);
        put32(a, at + 8, start);
        put32(a, at + 12, size);
        at += 4 * initrd_words;
    }
    return at + 8;
}

static int park_word(const char *cmdline, uint32_t *addr)
{
    unsigned char a[0x200];
    uint32_t len = full_atags(a, cmdline, 0, 0, 0);

    *addr = 0;
    return ow_atags_park(a, len, addr);
}

#define TS_I_DST 0x93000000u
#define TS_I_LEN 0x14F068u /* 1,372,264: the LineageOS ramdisk.img */

/* seg_blob() with an initrd as the third segment. */
static void seg3_blob(unsigned char *b)
{
    seg_blob(b);
    put32(b, OWH_O_NSEG, 3);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_DST, TS_I_DST);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_LEN, TS_I_LEN);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_SUM, 0x33333333u);
    put32(b, OWH_O_CHECKSUM, ow_sum(b, TB_LEN));
}

static void test_q20z(void)
{
    static char t[0x6000];
    static struct ow_export x;
    static unsigned char b[TB_LEN], z[OWQ_BYTES + 8], w[OWQ_BYTES], a[0x200];
    static const unsigned char h[32] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa,
                                         0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55,
                                         0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
    uint32_t n, i, sum, addr = 0, found = 0, index = 0, start = 0, size = 0, own = 0x90904000u, own_len = 0xA000u;
    uint32_t src[3] = { 0x9090C000u, 0x9090D000u, 0x9090E000u };
    int before = failures;

    /* the place: behind the stub's words, inside the park page, word aligned */
    CHECK(OWQ_OFFSET == 0x400u && OWQ_BYTES == 0x80u && OWQ_OFFSET >= OWK_SIZE &&
          OWQ_OFFSET + OWQ_BYTES <= OWM_PARK_BYTES && OWQ_OFFSET >= OWK_CODE_MAX);
    CHECK(OWQ_MAGIC == 0x5A303251u && OWQ_VERSION == 1u && OWQ_O_H == 0x20u && OWQ_O_SUM == 0x40u &&
          OWQ_O_NSUM == 0x44u);

    /* the "h" line of the export */
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &x) == OWX_OK && x.has_h == 1 && memcmp(x.h, h, 32) == 0);
    n = tz_text(t, sizeof(t), 16, "MATCH", "h", NULL);
    CHECK(ow_export_parse(t, n, &x) == OWX_OK && x.has_h == 0); /* the token table does not need it */
    for (i = 0; i < 32; i++)
        CHECK(x.h[i] == 0);
    /* a malformed line: not an error of the parser (the token table path is as it was), has_h = 2 */
    {
        static char u[0x6000];
        static const char *const bad[] = { "h=0011\n", "h=\n",
            "h=00112233445566778899aabbccddeeff00112233445566778899aabbccddeef\n",
            "h=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff0\n",
            "h=00112233445566778899aabbccddeeff00112233445566778899aabbccddeegg\n",
            "h=0x112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n" };
        char *at;
        unsigned c;

        n = tz_text(t, sizeof(t), 16, "MATCH", NULL, NULL);
        at = strstr(t, "\nh=") + 1;
        for (c = 0; c < sizeof(bad) / sizeof(bad[0]); c++) {
            memcpy(u, t, (size_t)(at - t));
            strcpy(u + (at - t), bad[c]);
            strcpy(u + (at - t) + strlen(bad[c]), strchr(at, '\n') + 1);
            CHECK(ow_export_parse(u, (uint32_t)strlen(u), &x) == OWX_OK && x.has_h == 2);
            for (i = 0; i < 32; i++)
                CHECK(x.h[i] == 0);
        }
        memcpy(u, t, (size_t)(at - t)); /* upper case digits are digits */
        strcpy(u + (at - t), "h=00112233445566778899AABBCCDDEEFF00112233445566778899aabbccddeeff\n");
        strcpy(u + strlen(u), strchr(at, '\n') + 1);
        CHECK(ow_export_parse(u, (uint32_t)strlen(u), &x) == OWX_OK && x.has_h == 1 && memcmp(x.h, h, 32) == 0);
    }

    /* the block, word by word, against the contract */
    n = tz_text(t, sizeof(t), 16, "MATCH", NULL, NULL);
    CHECK(ow_export_parse(t, n, &x) == OWX_OK);
    memset(z, 0xEE, sizeof(z));
    ow_q20z(z, &x, 449123, 0);
    CHECK(ow_le32(z + 0x00) == 0x5A303251u && ow_le32(z + 0x04) == 1 && ow_le32(z + 0x08) == TZ_COUNTER &&
          ow_le32(z + 0x0C) == TZ_BUF && ow_le32(z + 0x10) == 480000 && ow_le32(z + 0x14) == 449123 &&
          ow_le32(z + 0x18) == TZ_PID && ow_le32(z + 0x1C) == 0);
    CHECK(memcmp(z + 0x20, h, 32) == 0);
    for (i = 0, sum = 0; i < 0x40; i += 4)
        sum += ow_le32(z + i);
    CHECK(ow_le32(z + 0x40) == sum && ow_le32(z + 0x44) == ~sum && ow_q20z_sum(z) == sum);
    for (i = 0x48; i < OWQ_BYTES; i++)
        CHECK(z[i] == 0);
    for (i = OWQ_BYTES; i < sizeof(z); i++)
        CHECK(z[i] == 0xEE); /* exactly 0x80 bytes */
    CHECK(ow_q20z_valid(z) && ow_q20z_diff(z, &x, 449123, 0) == 0 && ow_q20z_diff(z, &x, 449124, 0) != 0);
    CHECK(ow_q20z_diff(z, &x, 449123, 1) == 30); /* the 30 bytes of this H that are not zero */
    /* every single-bit change of the first 0x48 bytes is seen by the reader's check */
    for (i = 0; i < 0x48 * 8; i++) {
        z[i / 8] ^= (unsigned char)(1u << (i % 8));
        CHECK(!ow_q20z_valid(z));
        z[i / 8] ^= (unsigned char)(1u << (i % 8));
    }
    z[0x60] = 1;
    CHECK(!ow_q20z_valid(z)); /* the rest is zero */
    z[0x60] = 0;
    CHECK(ow_q20z_valid(z));
    /* what a rehearsal leaves: H zero, the sums of the block with H, not valid */
    ow_q20z(w, &x, 449123, 1);
    for (i = 0; i < OWQ_BYTES; i++)
        CHECK(w[i] == (i >= 0x20 && i < 0x40 ? 0 : z[i]));
    CHECK(!ow_q20z_valid(w) && ow_q20z_diff(w, &x, 449123, 1) == 0 && ow_q20z_diff(w, &x, 449123, 0) != 0);
    /* an all-zero page is "no block" */
    memset(w, 0, sizeof(w));
    CHECK(!ow_q20z_valid(w));
    /* the period: ms, 0 when it does not fit */
    x.period_ns = 480000000000ull;
    CHECK(ow_q20z_period_ms(&x) == 480000);
    x.period_ns = 0xFFFFFFFFull * 1000000u + 999999u;
    CHECK(ow_q20z_period_ms(&x) == 0xFFFFFFFFu);
    x.period_ns = 0x100000000ull * 1000000u;
    CHECK(ow_q20z_period_ms(&x) == 0);

    /* the buffer page of a kernel bundle: the three sysram ranges, nothing of ours, no destination */
    seg3_blob(b);
    CHECK(ow_check_zbuf(b, TZ_BUF, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x81CC5000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x86432000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x8EC00000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x8F6FF000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x8F800000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x8FAFF000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_check_zbuf(b, 0x81CC4000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, 0x86433000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, 0x8F700000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW); /* TrustZone RAM */
    CHECK(ow_check_zbuf(b, 0x8FB00000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, TZ_BUF + 0x800u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, 0, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, 0xFFFFF000u, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, TS_Z_DST, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_WINDOW);
    CHECK(ow_check_zbuf(b, TZ_BUF, TZ_BUF - 0x2000u, 0x2001u, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_zbuf(b, TZ_BUF, TZ_BUF + 0xFFFu, 0x10u, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_zbuf(b, TZ_BUF, own, own_len, TZ_BUF, 0x1000u, 0xBFF7B000u) == OW_E_TZBUF_OVERLAP);
    CHECK(ow_check_zbuf(b, TZ_BUF, own, own_len, TB_PMEM, TB_PMEM_LEN, TZ_BUF) == OW_E_TZBUF_OVERLAP);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_DST, TZ_BUF - 0x100000u); /* a destination over the page */
    CHECK(ow_check_zbuf(b, TZ_BUF, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_E_TZBUF_OVERLAP);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_DST, TZ_BUF + 0x1000u);
    CHECK(ow_check_zbuf(b, TZ_BUF, own, own_len, TB_PMEM, TB_PMEM_LEN, 0xBFF7B000u) == OW_OK);
    CHECK(ow_sysram_window(0x81CC5000u, 0x86432FFFu) && !ow_sysram_window(0x81CC5000u, 0x8F6FFFFFu) &&
          !ow_sysram_window(0x81CC6000u, 0x81CC5FFFu));

    /* q20_park= */
    CHECK(park_word("nosmp q20_park=0xBFF7B000", &addr) == 0 && addr == 0xBFF7B000u);
    CHECK(park_word("q20_park=0xbff7b000 console=null", &addr) == 0 && addr == 0xBFF7B000u);
    CHECK(park_word("q20_park=3220680704", &addr) == 0 && addr == 0xBFF7B000u);
    CHECK(park_word("q20_park=0xBFF7B000 q20_park=0xBFF7C000", &addr) == 0 && addr == 0xBFF7C000u); /* the last */
    CHECK(park_word("nosmp q20_ramcon=0x40000@0xBFF3B000", &addr) == -3);
    CHECK(park_word("xq20_park=0xBFF7B000", &addr) == -3 && park_word("q20_parks=1", &addr) == -3);
    CHECK(park_word("q20_park=", &addr) == -4 && park_word("q20_park=here", &addr) == -4);
    CHECK(park_word("q20_park=0xBFF7B000x", &addr) == -4 && park_word("q20_park=0x1BFF7B0000", &addr) == -4);
    CHECK(park_word("q20_park=0xBFF7B000@1", &addr) == -4);
    CHECK(park_word(NULL, &addr) == -2);
    memset(a, 0x11, sizeof(a));
    CHECK(ow_atags_park(a, 64, &addr) == -1);
    n = full_atags(a, "nosmp q20_park=0xBFF7B000", 0, 0, 0);
    CHECK(ow_check_atag_park(a, n, 0xBFF7B000u, &found, &addr) == OW_OK && found == 1 && addr == 0xBFF7B000u);
    CHECK(ow_check_atag_park(a, n, 0xBFF7C000u, &found, &addr) == OW_E_ATAG_PARK && found == 1);
    CHECK(ow_check_atag_park(a, n - 4, 0xBFF7B000u, &found, &addr) == OW_E_ATAGS && found == 0);
    n = full_atags(a, "nosmp", 0, 0, 0);
    CHECK(ow_check_atag_park(a, n, 0xBFF7B000u, &found, &addr) == OW_OK && found == 0);
    n = full_atags(a, "q20_park=zz", 0, 0, 0);
    CHECK(ow_check_atag_park(a, n, 0xBFF7B000u, &found, &addr) == OW_E_ATAG_PARK && found == 0);
    n = full_atags(a, NULL, 0, 0, 0);
    CHECK(ow_check_atag_park(a, n, 0xBFF7B000u, &found, &addr) == OW_E_ATAGS);
    CHECK(strcmp(ow_err_name(OW_E_ATAG_PARK), "ATAG-PARK-ADDRESS") == 0 &&
          strcmp(ow_err_name(OW_E_ATAG_INITRD), "ATAG-INITRD-SEGMENT") == 0);

    /* ATAG_INITRD2 against the segment table */
    seg3_blob(b);
    CHECK(ow_check_header(b, TB_LEN) == OW_OK && ow_check_segments(b, TB_PMEM, TB_PMEM_LEN) == OW_OK && ow_nseg(b) == 3);
    CHECK(ow_bundle_len(b) == (uint64_t)TB_LEN + 0x404u + TS_A_LEN + TS_I_LEN);
    CHECK(ow_check_sources(b, own, 0x200000u, src) == OW_OK);
    n = full_atags(a, "nosmp", 4, TS_I_DST, TS_I_LEN);
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_OK && index == 2 && start == TS_I_DST && size == TS_I_LEN);
    n = full_atags(a, "nosmp", 0, 0, 0);
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_OK && index == OWH_MAX_SEG); /* a note, not a refusal */
    n = full_atags(a, "nosmp", 4, TS_I_DST, TS_I_LEN - 4);
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD && size == TS_I_LEN - 4);
    n = full_atags(a, "nosmp", 4, TS_I_DST, TS_I_LEN + 1);
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD);
    n = full_atags(a, "nosmp", 4, TS_I_DST + 0x1000u, TS_I_LEN);
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD && index == OWH_MAX_SEG);
    n = full_atags(a, "nosmp", 4, TS_Z_DST, TS_Z_LEN); /* the kernel's own segment */
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD);
    n = full_atags(a, "nosmp", 4, TS_A_DST, TS_A_LEN); /* the ATAG list itself */
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD);
    n = full_atags(a, "nosmp", 4, 0, 0);
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD);
    n = full_atags(a, "nosmp", 3, TS_I_DST, TS_I_LEN); /* a tag too short to hold start and size */
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAGS);
    n = full_atags(a, "nosmp", 4, TS_I_DST, TS_I_LEN);
    CHECK(ow_check_initrd(b, a, n - 4, &index, &start, &size) == OW_E_ATAGS);
    seg_blob(b); /* the tag, and only two segments */
    CHECK(ow_check_initrd(b, a, n, &index, &start, &size) == OW_E_ATAG_INITRD);
    /* the walk leaves q20_ramcon= and the memory banks as they were */
    n = full_atags(a, "nosmp q20_ramcon=0x40000@0xBFF3B000 q20_park=0xBFF7B000", 4, TS_I_DST, TS_I_LEN);
    CHECK(ow_atags_ramcon(a, n, &size, &addr) == 0 && size == 0x40000u && addr == 0xBFF3B000u);
    CHECK(ow_atags_mem_hits(a, n, 0xBFF7B000u, 0x1000u, &index) == 0 && index == 1);
    CHECK(ow_atags_mem_hits(a, n, TS_I_DST, TS_I_LEN, &index) == 1); /* the initrd lies in the bank */
    /* an initrd destination must obey the rules of every segment */
    seg3_blob(b);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_DST, TS_Z_DST + 0x200u);
    CHECK(ow_check_segments(b, TB_PMEM, TB_PMEM_LEN) == OW_E_SEG_OVERLAP);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_DST, 0x8F000000u);
    CHECK(ow_check_segments(b, TB_PMEM, TB_PMEM_LEN) == OW_E_SEG_DST); /* a deny range (QNX) */
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_DST, TB_PMEM - 0x100000u);
    CHECK(ow_check_segments(b, TB_PMEM, TB_PMEM_LEN) == OW_E_SEG_DST); /* runs onto the trace object */
    seg3_blob(b);
    put32(b, OWH_O_SEG + 2 * OWH_SEG_SIZE + OWH_SEG_LEN, OWH_BUNDLE_MAX);
    CHECK(ow_check_segments(b, TB_PMEM, TB_PMEM_LEN) == OW_OK && ow_bundle_len(b) > OWH_BUNDLE_MAX);
    printf("tabletest: kernel bundle (Q20Z block, export h, buffer page of a kernel bundle, q20_park=, "
           "ATAG_INITRD2 and the third segment): %s\n", failures == before ? "ok" : "FAILED");
}

/* tabletest q20z <export> <left_ms> <0|1 clear H> <out.bin> */
static int q20z(char **argv)
{
    static char text[OWX_FILE_MAX + 4];
    static struct ow_export x;
    static unsigned char block[OWQ_BYTES];
    FILE *in = fopen(argv[2], "rb"), *out;
    size_t n;
    enum ow_xerr e;

    if (!in)
        return 2;
    n = fread(text, 1, sizeof(text), in);
    fclose(in);
    e = ow_export_parse(text, (uint32_t)n, &x);
    printf("tabletest q20z: %s has_h=%u\n", ow_xerr_name(e), (unsigned)x.has_h);
    if (e != OWX_OK || x.has_h != 1)
        return 3;
    ow_q20z(block, &x, (uint32_t)strtoul(argv[3], NULL, 10), argv[4][0] == '1');
    out = fopen(argv[5], "wb");
    if (!out || fwrite(block, 1, sizeof(block), out) != sizeof(block) || fclose(out) != 0)
        return 2;
    return 0;
}

/* tabletest tztab <export> <left_ms> <info0 hex> <info1> <out.bin> */
static int tztab(char **argv)
{
    static char text[OWX_FILE_MAX + 4];
    static struct ow_export x;
    static unsigned char table[OWT_BYTES];
    FILE *in = fopen(argv[2], "rb"), *out;
    size_t n;
    enum ow_xerr e;

    if (!in)
        return 2;
    n = fread(text, 1, sizeof(text), in);
    fclose(in);
    e = ow_export_parse(text, (uint32_t)n, &x);
    printf("tabletest tztab: %s\n", ow_xerr_name(e));
    if (e != OWX_OK)
        return 3;
    ow_tz_table(table, &x, (uint32_t)strtoul(argv[3], NULL, 10), (uint32_t)strtoul(argv[4], NULL, 16),
                (uint32_t)strtoul(argv[5], NULL, 10));
    out = fopen(argv[6], "wb");
    if (!out || fwrite(table, 1, sizeof(table), out) != sizeof(table) || fclose(out) != 0)
        return 2;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 8 && strcmp(argv[1], "gen") == 0)
        return generate(argv);
    if (argc == 7 && strcmp(argv[1], "tztab") == 0)
        return tztab(argv);
    if (argc == 6 && strcmp(argv[1], "q20z") == 0)
        return q20z(argv);
    test_offsets();
    test_kinds();
    test_attributes();
    test_build();
    test_place();
    test_handoff();
    test_settle();
    test_segments();
    test_park();
    test_tz();
    test_q20z();
    printf("tabletest: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
