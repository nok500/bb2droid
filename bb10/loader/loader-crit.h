/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * loader-crit.h — shared by handoff-loader.c, loader-crit.S and the host tests.
 *
 * The argument block is the only memory the masked sections touch besides the timer register.
 * Every field is one 32-bit word. The offsets below are what the assembly uses; the C structure
 * is checked against them with _Static_assert, so a mismatch fails the build.
 */
#ifndef LOADER_CRIT_H
#define LOADER_CRIT_H

/* ---- inputs (written by C before the call, read-only for the assembly) */
#define A_EXPECT_CPU 0x00    /* MPIDR & 0xFF the caller must be running on */
#define A_FLAGS 0x04         /* F_* */
#define A_STAGE 0x08         /* mmucycle stage 2..5 */
#define A_TIMER_VA 0x0C      /* VA of a timer COUNT register (free-running or periodic), 0 = none */
#define A_HOLD_ITERS 0x10    /* hold loop: iteration cap */
#define A_HOLD_TICKS 0x14    /* hold loop: accumulated timer ticks that end it */
#define A_POLL_ITERS 0x18    /* T0: cap while waiting for T1 PARKED */
#define A_NEVER 0x1C         /* always 0: the word the hold loop watches */
#define A_T0_CMD 0x20        /* written by T0 only: CMD_* */
#define A_T1_STATE 0x24      /* written by T1 only: T1_* */
#define A_T1_EXPECT_CPU 0x28
#define A_T1_GO_ITERS 0x2C   /* T1: cap while waiting for GO (interrupts enabled) */
#define A_T1_REL_ITERS 0x30  /* T1: cap while parked (interrupts masked) */
#define A_EXP_TTBR0 0x34
#define A_EXP_TTBCR 0x38
#define A_NEW_TTBR0 0x3C
#define A_PROBE 0x40         /* magic word read back through the new table */
#define A_TRAMP_ENTRY 0x44   /* address the masked section branches to (identity PA, or a VA when dry) */
#define A_TRAMP_VA 0x48      /* VA of the trampoline copy (information; A_CLEAN_* covers it) */
#define A_TRAMP_LEN 0x4C
/* ---- outputs, T0 */
#define A_CPSR_BEFORE 0x50
#define A_CPSR_MASKED 0x54
#define A_CPSR_END 0x58
#define A_CPSR_AFTER 0x5C
#define A_MPIDR 0x60
#define A_T_START 0x64
#define A_T_RALLY 0x68
#define A_T_END 0x6C
#define A_ITERS_LEFT 0x70
#define A_EXIT_REASON 0x74   /* WAIT_* */
#define A_POLL_LEFT 0x78
#define A_T1_SEEN 0x7C       /* T1 state T0 saw when its poll ended */
#define A_CRUMB 0x80         /* CR_* bits, written only while the MMU is on */
#define A_TTBR0_SEEN 0x84
#define A_TTBCR_SEEN 0x88
#define A_TTBR0_INSIDE 0x8C
#define A_TTBCR_INSIDE 0x90
#define A_TTBR0_AFTER 0x94
#define A_TTBCR_AFTER 0x98
#define A_PROBE_GOT 0x9C
#define A_PROBE_IDENT 0xA0
#define A_SCTLR_BEFORE 0xA4
#define A_SCTLR_OFFVAL 0xA8
#define A_SCTLR_READ_OFF 0xAC
#define A_SCTLR_AFTER 0xB0
#define A_CSSELR_SAVE 0xB4
#define A_CSSELR_AFTER 0xB8
#define A_CLIDR 0xBC
#define A_SETWAY_OPS 0xC0
#define A_CCSIDR0 0xC4       /* CSSELR=0: level 1 data */
#define A_CCSIDR1 0xC8       /* CSSELR=1: level 1 instruction */
#define A_CCSIDR2 0xCC       /* CSSELR=2: level 2 */
/* ---- outputs, T1 */
#define A_T1_CPSR_BEFORE 0xD0
#define A_T1_CPSR_MASKED 0xD4
#define A_T1_CPSR_AFTER 0xD8
#define A_T1_MPIDR 0xDC
#define A_T1_GO_LEFT 0xE0
#define A_T1_REL_LEFT 0xE4
#define A_T1_EXIT_REASON 0xE8
#define A_T1_RESULT 0xEC
/* ---- the timers of this device are periodic */
#define A_TIMER_PERIOD 0xF0  /* input: ticks added when the count steps back (MATCH of a
                                clear-on-match timer), 0 for a free-running counter */
#define A_TICKS_LEFT 0xF4    /* output, T0: hold ticks not yet waited when the hold ended */
#define A_CLEAN_VA 0xF8      /* input, ttbr/mmucycle: memory cleaned to RAM (DCCMVAC) before TTBR0 */
#define A_CLEAN_LEN 0xFC     /*   is switched: the table copy (and the trampoline behind it) */
/* handoff. These live in their own cache line: CPU1 never writes here, so what
 * CPU0 wrote is in CPU0's cache (and in memory after CPU0's own set/way clean). */
#define A_OW_PARAM 0x100     /* identity address of the trampoline parameter block (OWP_*) */
#define A_WORDS_VA 0x104     /* uncached writable VA of the trace word page, 0 = none */
/* handoff: CPU1 leaves the QNX mappings for the park stub. Inputs, written by C only. */
#define A_TRAMP3_ENTRY 0x108 /* identity address of trampoline 3 (CPU1) */
#define A_PARK_VA 0x10C      /* uncached writable VA of the park page (T0: marker poll, release) */
#define A_PARK_RET 0x110     /* physical address of trampoline 3's return entry: what T0 writes into
                                the stub's release word to bring CPU1 back (rehearsal, back-out) */
#define A_PARK_ITERS 0x114   /* T0: cap while waiting for the stub's PARKED marker */
#define A_BACK_ITERS 0x118   /* T0: cap while waiting for T1_BACK after the release */
/* outputs, T0 (same line as the inputs: only CPU0 writes here) */
#define A_PARK_LEFT 0x11C
#define A_PARK_SEEN 0x120    /* the stub's state word as T0 last read it */
#define A_BACK_LEFT 0x124
#define A_T1_BACK_SEEN 0x128 /* T1 state when T0's wait for T1_BACK ended */
/* More than two cores (DEV_CPUS > 2): every other core has an argument block of its own, the same
 * struct, and runs the T1 code on it unchanged. The blocks lie one behind the other (A_SIZE
 * apart); T0 writes its commands into each block's A_T0_CMD and reads each block's A_T1_STATE. */
#define A_SEC_BASE 0x12C     /* address of the first other core's block */
#define A_SEC_COUNT 0x130    /* number of those blocks: 1 to 3 */
#define A_SEC_FAILED 0x134   /* T0: index of the block whose core did not answer, or 0xFFFFFFFF */
/* outputs, T1 (a line of their own: only CPU1 writes here, and only while its data cache is on) */
#define A_T1_TTBR0_SEEN 0x140
#define A_T1_TTBCR_SEEN 0x144
#define A_T1_PROBE_IDENT 0x148
#define A_T1_CSSELR_SAVE 0x14C
#define A_T1_SCTLR_BEFORE 0x150
#define A_T1_SCTLR_AFTER 0x154
#define A_T1_TTBR0_AFTER 0x158
#define A_T1_TTBCR_AFTER 0x15C
#define A_T1_CRUMB 0x160     /* T1CR_* */
#define A_SIZE 0x180

/* Trampoline parameter block of `handoff`: four words in the identity page, behind the code.
 * Read (never written) by the masked code. The second trampoline reads it after the data cache
 * is off and cleaned, so everything it needs comes from memory this core alone wrote. */
#define OWP_WORDS_VA 0x00    /* same as A_WORDS_VA */
#define OWP_WORDS_PA 0x04    /* physical address of the trace word page, 0 = none */
#define OWP_BLOB 0x08        /* physical address the trampoline jumps to */
#define OWP_GO 0x0C          /* OWP_GO_MAGIC = jump and never return; anything else = return */
#define OWP_PARK_PA 0x10     /* physical address of the park page (the stub's first instruction) */
#define OWP_SIZE 0x14
#define OWP_GO_MAGIC 0x4F4E4557
#define OW_PARAM_OFFSET 0x800 /* of the parameter block inside the trampoline page */
#define OW_TRAMP3_OFFSET 0x400 /* of trampoline 3 (CPU1) inside the trampoline page */
/* More than two cores: core n (1..3) gets a parameter block of its own at OW_PARAM_OFFSET +
 * n * OW_PARAM_STRIDE, the same words, of which trampoline 3 reads only OWP_PARK_PA, and a slot of
 * its own in the park page (OWK_SLOT_n): a copy of the stub and its words, at the same offsets
 * from the slot as they are from the page on the Classic. The Q20Z block keeps OWQ_OFFSET. */
#define OW_PARAM_STRIDE 0x20
#define OWK_SLOT_1 0x000
#define OWK_SLOT_2 0x800
#define OWK_SLOT_3 0xC00

/* The park page: one page of this boot's preservedmem object "bb2droid_park", outside
 * every memory bank the Linux kernel is given. The loader writes the stub's code to its start and
 * the words below; CPU1 enters it with the MMU and the data cache off and stays until the
 * release word is not 0, then branches to that address (`bx`). The same words are the interface
 * for a later Linux SMP bring-up: write the entry address to OWK_RELEASE in memory, then `sev`.
 * Every access is uncached (the loader's mapping is PROT_NOCACHE, the stub runs with SCTLR.C=0). */
#define OWK_CODE_MAX 0x200   /* the stub's code must fit in front of the words */
#define OWK_MAGIC 0x200      /* OWK_MAGIC_VALUE, written by the loader */
#define OWK_VERSION 0x204    /* the loader's version word */
#define OWK_RELEASE 0x208    /* 0 = stay. Anything else: the stub branches there */
#define OWK_STATE 0x20C      /* written by the stub: OWK_PARKED, OWK_RELEASED or OWK_CAPPED */
#define OWK_LOOPS 0x210      /* written by the stub: times it looked at the release word and found 0 */
#define OWK_TAKEN 0x214      /* written by the stub: the address it branched to */
#define OWK_SCTLR 0x218      /* written by the stub: its SCTLR on entry (M=0, C=0) */
#define OWK_MPIDR 0x21C      /* written by the stub */
#define OWK_MODE 0x220       /* OWK_MODE_WFE or OWK_MODE_POLL */
#define OWK_DELAY 0x224      /* poll mode: iterations of the delay loop between two looks */
#define OWK_CAP 0x228        /* rehearsal: leave through OWK_CAP_ADDR after this many looks; 0 = never */
#define OWK_CAP_ADDR 0x22C
#define OWK_WORDS_PA 0x230   /* physical address of the trace word page, 0 = none */
#define OWK_RUN_ID 0x234     /* the blob's run id (which run parked here) */
#define OWK_REHEARSAL 0x238  /* 1 = written for a rehearsal */
#define OWK_SIZE 0x23C
#define OWK_MAGIC_VALUE 0x4B303251 /* "Q20K" */
#define OWK_PARKED 0x4B500001
#define OWK_RELEASED 0x4B500002
#define OWK_CAPPED 0x4B500003
#define OWK_MODE_WFE 0
#define OWK_MODE_POLL 1

/* A_FLAGS */
#define F_CLEAN_ONLY 1       /* flush: DCCSW instead of DCCISW */
#define F_SOLO 2             /* mmucycle: do not rally CPU1 */
#define F_OW_JUMP 4          /* handoff, both threads: the real run. T1 parks without a cap, T0
                                commits (CMD_COMMIT) and the trampoline may jump */

/* return values of the masked sections */
#define CRIT_OK 0
#define CRIT_E_WRONGCPU 1    /* MPIDR inside the masked section is not the expected core */
#define CRIT_E_NOPARK 2      /* T1 did not reach PARKED within A_POLL_ITERS */
#define CRIT_E_TTBR0 3       /* TTBR0 inside the masked section differs from A_EXP_TTBR0 */
#define CRIT_E_TTBCR 4
#define CRIT_E_T1_TIMEOUT 5  /* T1: GO never came */
#define CRIT_E_T1_ABORTED 6  /* T1: saw ABORT (or anything but GO) and never masked */
#define CRIT_E_NOSTUB 7      /* handoff T0: CPU1 did not show up in the park stub within A_PARK_ITERS */
#define CRIT_E_NOBACK 8      /* handoff T0 (rehearsal): CPU1 did not come back from the stub within A_BACK_ITERS */

/* A_T0_CMD */
#define CMD_IDLE 0
#define CMD_GO 1
#define CMD_RELEASE 2
#define CMD_ABORT 3
#define CMD_COMMIT 4         /* handoff: T0 will not come back (T1 is in the stub by then) */
#define CMD_PARK 5           /* handoff: T1, go to the park stub (full table, caches and MMU off) */

/* A_T1_STATE */
#define T1_IDLE 0
#define T1_READY 1
#define T1_PARKED 2
#define T1_DONE 3
#define T1_WRONGCPU 4
#define T1_TIMEOUT 5
#define T1_ABORTED 6
#define T1_NOSYS 7           /* set by C: the thread did not get SYS mode */
#define T1_CTLFAIL 8         /* set by C: ThreadCtl failed */
#define T1_BACK 9            /* handoff: back from the park stub, tables restored, still masked */
#define T1_BADTT 10          /* handoff: TTBR0/TTBCR on CPU1 are not what T0 saw; did not go to the stub */

/* why a wait loop ended */
#define WAIT_CHANGED 1       /* the watched word changed */
#define WAIT_COUNT 2         /* iteration cap */
#define WAIT_TIMER 3         /* timer target */

/* A_CRUMB */
#define CR_MASKED 0x00000001
#define CR_CHECKED 0x00000002
#define CR_RALLIED 0x00000004
#define CR_TRAMP_PREP 0x00000008 /* table (and trampoline) cleaned to memory */
#define CR_TTBR0_SW 0x00000010
#define CR_TTBCR_SW 0x00000020
#define CR_TLB1 0x00000040
#define CR_PROBE 0x00000080
#define CR_IDENT_READ 0x00000100
#define CR_TRAMP_IN 0x00000200
#define CR_CLEAN_DONE 0x00000400
#define CR_M_OFF_NEXT 0x00000800
#define CR_M_BACK 0x00001000
#define CR_TRAMP_OUT 0x00002000
#define CR_BACK 0x00004000
#define CR_TTBCR_RS 0x00008000
#define CR_TTBR0_RS 0x00010000
#define CR_TLB2 0x00020000
#define CR_RELEASED 0x00040000
#define CR_UNMASKED 0x00080000
#define CR_C_OFF 0x00100000      /* handoff trampoline: SCTLR.C cleared, caches cleaned and invalidated */
#define CR_COMMIT 0x00200000     /* handoff: CMD_COMMIT written (never seen after a return) */
#define CR_T1_STUB 0x00400000    /* handoff: T0 read the stub's PARKED marker */
#define CR_T1_BACK 0x00800000    /* handoff rehearsal: T0 saw T1_BACK after the release */

/* A_T1_CRUMB (handoff T1) */
#define T1CR_TABLE 0x01          /* full table active on CPU1 */
#define T1CR_TRAMP_IN 0x02       /* trampoline 3 entered */
#define T1CR_M_BACK 0x04         /* back from the stub: SCTLR.M and C on again */
#define T1CR_BACK 0x08           /* back in handoff_t1 */
#define T1CR_RESTORED 0x10       /* TTBCR/TTBR0 of CPU1 restored */

/* Loader stages in the trace word page: word[ss] = 0x513200ss, ss in 0xC0..0xDF (the range
 * the payload leaves to the loader). C0..C7 are written by C before masking, C8..CD by the
 * masked code, D0.. by C after a rehearsal came back. */
#define OWS_BASE 0x51320000
#define OWS_CHECKED 0xC0     /* blob, placement and channel checks passed; page cleared (real run) */
#define OWS_COPIED 0xC1      /* blob copied and read back */
#define OWS_T1_READY 0xC2    /* CPU1 thread is waiting for GO */
#define OWS_LAST_C 0xC3      /* log closed, watchdog petted: the next instruction masks */
#define OWS_MASKED 0xC8      /* masked on CPU0, TTBR0/TTBCR as expected */
#define OWS_PARKED 0xC9      /* CPU1 parked */
#define OWS_TABLE 0xCA       /* full table active, identity read done */
#define OWS_COMMIT 0xCB      /* CMD_COMMIT written: no return from here (real run only) */
#define OWS_C_OFF 0xCC       /* trampoline: C off, caches cleaned and invalidated, MMU still on */
#define OWS_M_OFF 0xCD       /* trampoline: MMU off, TLB invalidated, next is the jump (real run only) */
#define OWS_T1_STUB 0xCE     /* written by CPU1 in the park stub (physical address, MMU and data cache off) */
#define OWS_T1_SEEN 0xCF     /* T0 read the stub's PARKED marker (before CMD_COMMIT) */
#define OWS_RETURNED 0xD0    /* rehearsal: the masked section came back */
#define OWS_REFUSED 0xD1     /* the section came back without doing the switch (wrong core, no park, ...) */
#define OWS_T1_BACK 0xD2     /* rehearsal: CPU1 came back from the stub and its thread ended */

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

struct crit_args {
    uint32_t expect_cpu, flags, stage, timer_va, hold_iters, hold_ticks, poll_iters, never;
    volatile uint32_t t0_cmd, t1_state;
    uint32_t t1_expect_cpu, t1_go_iters, t1_rel_iters;
    uint32_t exp_ttbr0, exp_ttbcr, new_ttbr0, probe, tramp_entry, tramp_va, tramp_len;
    uint32_t cpsr_before, cpsr_masked, cpsr_end, cpsr_after, mpidr;
    uint32_t t_start, t_rally, t_end, iters_left, exit_reason, poll_left, t1_seen, crumb;
    uint32_t ttbr0_seen, ttbcr_seen, ttbr0_inside, ttbcr_inside, ttbr0_after, ttbcr_after;
    uint32_t probe_got, probe_ident;
    uint32_t sctlr_before, sctlr_offval, sctlr_read_off, sctlr_after;
    uint32_t csselr_save, csselr_after, clidr, setway_ops, ccsidr[3];
    uint32_t t1_cpsr_before, t1_cpsr_masked, t1_cpsr_after, t1_mpidr, t1_go_left, t1_rel_left,
        t1_exit_reason, t1_result;
    uint32_t timer_period, ticks_left, clean_va, clean_len;
    uint32_t ow_param, words_va;
    uint32_t tramp3_entry, park_va, park_ret, park_iters, back_iters;
    uint32_t park_left, park_seen, back_left, t1_back_seen;
    uint32_t sec_base, sec_count, sec_failed;
    uint32_t pad6[2];
    uint32_t t1_ttbr0_seen, t1_ttbcr_seen, t1_probe_ident, t1_csselr_save, t1_sctlr_before, t1_sctlr_after,
        t1_ttbr0_after, t1_ttbcr_after, t1_crumb;
    uint32_t pad6b[7];
};

#define CRIT_AT(field, offset) \
    _Static_assert(offsetof(struct crit_args, field) == (offset), "arg block offset: " #field)
CRIT_AT(expect_cpu, A_EXPECT_CPU);
CRIT_AT(flags, A_FLAGS);
CRIT_AT(stage, A_STAGE);
CRIT_AT(timer_va, A_TIMER_VA);
CRIT_AT(hold_iters, A_HOLD_ITERS);
CRIT_AT(hold_ticks, A_HOLD_TICKS);
CRIT_AT(poll_iters, A_POLL_ITERS);
CRIT_AT(never, A_NEVER);
CRIT_AT(t0_cmd, A_T0_CMD);
CRIT_AT(t1_state, A_T1_STATE);
CRIT_AT(t1_expect_cpu, A_T1_EXPECT_CPU);
CRIT_AT(t1_go_iters, A_T1_GO_ITERS);
CRIT_AT(t1_rel_iters, A_T1_REL_ITERS);
CRIT_AT(exp_ttbr0, A_EXP_TTBR0);
CRIT_AT(exp_ttbcr, A_EXP_TTBCR);
CRIT_AT(new_ttbr0, A_NEW_TTBR0);
CRIT_AT(probe, A_PROBE);
CRIT_AT(tramp_entry, A_TRAMP_ENTRY);
CRIT_AT(tramp_va, A_TRAMP_VA);
CRIT_AT(tramp_len, A_TRAMP_LEN);
CRIT_AT(cpsr_before, A_CPSR_BEFORE);
CRIT_AT(cpsr_masked, A_CPSR_MASKED);
CRIT_AT(cpsr_end, A_CPSR_END);
CRIT_AT(cpsr_after, A_CPSR_AFTER);
CRIT_AT(mpidr, A_MPIDR);
CRIT_AT(t_start, A_T_START);
CRIT_AT(t_rally, A_T_RALLY);
CRIT_AT(t_end, A_T_END);
CRIT_AT(iters_left, A_ITERS_LEFT);
CRIT_AT(exit_reason, A_EXIT_REASON);
CRIT_AT(poll_left, A_POLL_LEFT);
CRIT_AT(t1_seen, A_T1_SEEN);
CRIT_AT(crumb, A_CRUMB);
CRIT_AT(ttbr0_seen, A_TTBR0_SEEN);
CRIT_AT(ttbcr_seen, A_TTBCR_SEEN);
CRIT_AT(ttbr0_inside, A_TTBR0_INSIDE);
CRIT_AT(ttbcr_inside, A_TTBCR_INSIDE);
CRIT_AT(ttbr0_after, A_TTBR0_AFTER);
CRIT_AT(ttbcr_after, A_TTBCR_AFTER);
CRIT_AT(probe_got, A_PROBE_GOT);
CRIT_AT(probe_ident, A_PROBE_IDENT);
CRIT_AT(sctlr_before, A_SCTLR_BEFORE);
CRIT_AT(sctlr_offval, A_SCTLR_OFFVAL);
CRIT_AT(sctlr_read_off, A_SCTLR_READ_OFF);
CRIT_AT(sctlr_after, A_SCTLR_AFTER);
CRIT_AT(csselr_save, A_CSSELR_SAVE);
CRIT_AT(csselr_after, A_CSSELR_AFTER);
CRIT_AT(clidr, A_CLIDR);
CRIT_AT(setway_ops, A_SETWAY_OPS);
CRIT_AT(ccsidr[0], A_CCSIDR0);
CRIT_AT(ccsidr[1], A_CCSIDR1);
CRIT_AT(ccsidr[2], A_CCSIDR2);
CRIT_AT(t1_cpsr_before, A_T1_CPSR_BEFORE);
CRIT_AT(t1_cpsr_masked, A_T1_CPSR_MASKED);
CRIT_AT(t1_cpsr_after, A_T1_CPSR_AFTER);
CRIT_AT(t1_mpidr, A_T1_MPIDR);
CRIT_AT(t1_go_left, A_T1_GO_LEFT);
CRIT_AT(t1_rel_left, A_T1_REL_LEFT);
CRIT_AT(t1_exit_reason, A_T1_EXIT_REASON);
CRIT_AT(t1_result, A_T1_RESULT);
CRIT_AT(timer_period, A_TIMER_PERIOD);
CRIT_AT(ticks_left, A_TICKS_LEFT);
CRIT_AT(clean_va, A_CLEAN_VA);
CRIT_AT(clean_len, A_CLEAN_LEN);
CRIT_AT(ow_param, A_OW_PARAM);
CRIT_AT(words_va, A_WORDS_VA);
CRIT_AT(tramp3_entry, A_TRAMP3_ENTRY);
CRIT_AT(park_va, A_PARK_VA);
CRIT_AT(park_ret, A_PARK_RET);
CRIT_AT(park_iters, A_PARK_ITERS);
CRIT_AT(back_iters, A_BACK_ITERS);
CRIT_AT(park_left, A_PARK_LEFT);
CRIT_AT(park_seen, A_PARK_SEEN);
CRIT_AT(back_left, A_BACK_LEFT);
CRIT_AT(t1_back_seen, A_T1_BACK_SEEN);
CRIT_AT(sec_base, A_SEC_BASE);
CRIT_AT(sec_count, A_SEC_COUNT);
CRIT_AT(sec_failed, A_SEC_FAILED);
CRIT_AT(t1_ttbr0_seen, A_T1_TTBR0_SEEN);
CRIT_AT(t1_ttbcr_seen, A_T1_TTBCR_SEEN);
CRIT_AT(t1_probe_ident, A_T1_PROBE_IDENT);
CRIT_AT(t1_csselr_save, A_T1_CSSELR_SAVE);
CRIT_AT(t1_sctlr_before, A_T1_SCTLR_BEFORE);
CRIT_AT(t1_sctlr_after, A_T1_SCTLR_AFTER);
CRIT_AT(t1_ttbr0_after, A_T1_TTBR0_AFTER);
CRIT_AT(t1_ttbcr_after, A_T1_TTBCR_AFTER);
CRIT_AT(t1_crumb, A_T1_CRUMB);
_Static_assert(sizeof(struct crit_args) == A_SIZE, "arg block size");

/* The masked sections. Each takes the argument block and returns CRIT_*. `_real` lives between
 * __crit_begin and __crit_end, `_dry` (every cps/msr/mcr replaced by nop) between __dry_begin and
 * __dry_end. */
#define CRIT_DECLARE(name)                  \
    int crit_##name##_real(struct crit_args *); \
    int crit_##name##_dry(struct crit_args *)
CRIT_DECLARE(irqoff);
CRIT_DECLARE(rally_t0);
CRIT_DECLARE(rally_t1);
CRIT_DECLARE(cache);
CRIT_DECLARE(flush);
CRIT_DECLARE(ttbr);
CRIT_DECLARE(mmucycle);
CRIT_DECLARE(handoff_t1);
CRIT_DECLARE(handoff);
CRIT_DECLARE(rally_n);   /* only in a build for more than two cores */
CRIT_DECLARE(handoff_n); /* the same */
extern const unsigned char __crit_begin[], __crit_end[], __dry_begin[], __dry_end[];
extern const unsigned char crit_tramp_real[], crit_tramp_end_real[];
extern const unsigned char crit_tramp_dry[], crit_tramp_end_dry[];
extern const unsigned char crit_tramp2_real[], crit_tramp2_end_real[];
extern const unsigned char crit_tramp3_real[], crit_tramp3_ret_real[], crit_tramp3_end_real[];
extern const unsigned char crit_park_real[], crit_park_end_real[];
#endif

#endif
