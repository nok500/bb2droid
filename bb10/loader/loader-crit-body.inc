/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * loader-crit-body.inc — included twice by loader-crit.S (see there).
 *
 * Register conventions inside every function:
 *   r4  argument block (struct crit_args), never changed after entry
 *   r11 return value (CRIT_*), except across the trampoline
 *   r8  breadcrumb bits (ttbr, mmucycle, trampoline)
 * No function calls, no literal pools, no stack use between the first push and the last pop.
 * Interrupts are restored by putting the saved A/I/F bits back into the current CPSR (the mode
 * bits come from the live CPSR, so a damaged argument block cannot change the mode).
 */

/* Loop while [ptr] == val. Ends when the word changes, after cnt iterations, or (tva != 0) when
 * the timer has counted tleft ticks. The timer is read every 256 iterations and the ticks since
 * the previous read are subtracted from tleft. A count below the previous one means a
 * clear-on-match timer wrapped once: [r4 + A_TIMER_PERIOD] is added (0 for a free-running
 * counter, where the 32-bit difference is already right). This holds while two reads are less
 * than one period apart; a missed period only lengthens the wait, and cnt still ends it. A period
 * that is too small or a count that jumps makes the difference large and ends the wait early.
 * In: tprev = count at the start of the wait. Out: r1 = WAIT_*, cnt = iterations left,
 * tleft = ticks left (0 after WAIT_TIMER), tprev = last count read. Clobbers r0, r1. */
    .macro WAITEQ ptr, val, cnt, tva, tprev, tleft
    cmp     \cnt, #0
    moveq   \cnt, #1
71: ldr     r0, [\ptr]
    cmp     r0, \val
    movne   r1, #WAIT_CHANGED
    bne     79f
    subs    \cnt, \cnt, #1
    moveq   r1, #WAIT_COUNT
    beq     79f
    tst     \cnt, #0xFF
    bne     71b
    cmp     \tva, #0
    beq     71b
    ldr     r0, [\tva]
    subs    r1, r0, \tprev                  @ ticks since the previous read; LO = stepped back
    mov     \tprev, r0
    ldrlo   r0, [r4, #A_TIMER_PERIOD]
    addlo   r1, r1, r0
    cmp     r1, \tleft
    sublo   \tleft, \tleft, r1
    blo     71b
    mov     \tleft, #0
    mov     r1, #WAIT_TIMER
79:
    .endm

/* dst = timer count, or 0 when there is no timer. */
    .macro TSAMPLE dst, tva
    cmp     \tva, #0
    ldrne   \dst, [\tva]
    moveq   \dst, #0
    .endm

/* Put the A/I/F bits saved in the argument block back. Out: r0 = CPSR afterwards. Clobbers r1. */
    .macro UNMASK field
    ldr     r1, [r4, #\field]
    and     r1, r1, #0x1C0
    mrs     r0, cpsr
    bic     r0, r0, #0x1C0
    orr     r0, r0, r1
    P_MSR_XC(r0)
    mrs     r0, cpsr
    .endm

/* Clean the data cache lines of [A_CLEAN_VA, A_CLEAN_VA + A_CLEAN_LEN) to memory (DCCMVAC), so
 * that a table about to be put into TTBR0 (and the trampoline behind it) is in memory and not
 * only in this core's level-1 data cache. Steps by 32 bytes: right for any line of 32 bytes or
 * more. A length of 0 does nothing. Clobbers r0, r1. */
    .macro CLEANRANGE
    ldr     r0, [r4, #A_CLEAN_VA]
    ldr     r1, [r4, #A_CLEAN_LEN]
    add     r1, r0, r1
    bic     r0, r0, #31
73: cmp     r0, r1
    bhs     74f
    P_MCR(p15, 0, r0, c7, c10, 1)           @ DCCMVAC
    add     r0, r0, #32
    b       73b
74: dsb
    .endm

/* Store MPIDR and branch to `fail` unless its low byte is the expected core. Clobbers r0, r1. */
    .macro CHECKCPU expect, store, fail
    mrc     p15, 0, r0, c0, c0, 5
    str     r0, [r4, #\store]
    and     r0, r0, #0xFF
    ldr     r1, [r4, #\expect]
    cmp     r0, r1
    bne     \fail
    .endm

/* T0 side of the rally: GO, then wait until T1 leaves READY. r5 = &t0_cmd, r6 = &t1_state.
 * Branches to `fail` unless T1 is PARKED. Clobbers r0, r1, r3, r7, r10. */
    .macro RALLY_GO fail
    mov     r0, #CMD_GO
    str     r0, [r5]
    dsb
    ldr     r7, [r4, #A_POLL_ITERS]
    mov     r10, #T1_READY
    mov     r3, #0
    WAITEQ  r6, r10, r7, r3, r3, r3
    str     r7, [r4, #A_POLL_LEFT]
    ldr     r0, [r6]
    str     r0, [r4, #A_T1_SEEN]
    cmp     r0, #T1_PARKED
    bne     \fail
    .endm

/* Set/way walk over every data or unified cache level up to CLIDR.LoC, after Linux
 * v7_flush_dcache_all (arch/arm/mm/cache-v7.S) with the registers moved and the stack removed.
 * crm = c14 (DCCISW, clean and invalidate) or c10 (DCCSW, clean). count=1 adds the number of
 * operations to r12. Leaves CSSELR changed: the caller saves and restores it.
 * Clobbers r0-r3, r5-r7, r9-r11 (and r12 when counting). Preserves r4, r8, lr. */
    .macro SETWAY crm, count=0
    dmb
    mrc     p15, 1, r0, c0, c0, 1           @ CLIDR
    ands    r3, r0, #0x7000000
    mov     r3, r3, lsr #23                 @ LoC * 2
    beq     65f
    mov     r10, #0                         @ level * 2
61: add     r2, r10, r10, lsr #1
    mov     r1, r0, lsr r2
    and     r1, r1, #7
    cmp     r1, #2
    blt     64f                             @ no cache or instruction only
    P_MCR(p15, 2, r10, c0, c0, 0)           @ CSSELR
    isb
    mrc     p15, 1, r1, c0, c0, 0           @ CCSIDR
    and     r2, r1, #7
    add     r2, r2, #4                      @ log2(line bytes)
    movw    r6, #0x3ff
    ands    r6, r6, r1, lsr #3              @ ways - 1
    clz     r5, r6
    movw    r7, #0x7fff
    ands    r7, r7, r1, lsr #13             @ sets - 1
62: mov     r9, r6
63: orr     r11, r10, r9, lsl r5
    orr     r11, r11, r7, lsl r2
    P_MCR(p15, 0, r11, c7, \crm, 2)
    .if \count
    add     r12, r12, #1
    .endif
    subs    r9, r9, #1
    bge     63b
    subs    r7, r7, #1
    bge     62b
64: add     r10, r10, #2
    cmp     r3, r10
    bgt     61b
65: dsb
    .endm

/* ------------------------------------------------------------------ irqoff */
    .global FN(irqoff)
    .hidden FN(irqoff)
    .type FN(irqoff), %function
FN(irqoff):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    ldr     r5, [r4, #A_TIMER_VA]
    ldr     r6, [r4, #A_HOLD_ITERS]
    ldr     r7, [r4, #A_HOLD_TICKS]
    add     r9, r4, #A_NEVER
    mov     r10, #0
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(irqoff_wrong)
    TSAMPLE r8, r5
    str     r8, [r4, #A_T_START]
    WAITEQ  r9, r10, r6, r5, r8, r7
    str     r1, [r4, #A_EXIT_REASON]
    str     r6, [r4, #A_ITERS_LEFT]
    str     r7, [r4, #A_TICKS_LEFT]
    TSAMPLE r0, r5
    str     r0, [r4, #A_T_END]
    b       L(irqoff_out)
L(irqoff_wrong):
    mov     r11, #CRIT_E_WRONGCPU
L(irqoff_out):
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(irqoff), . - FN(irqoff)

/* ------------------------------------------------------------------ rally, T1 (CPU1) */
    .global FN(rally_t1)
    .hidden FN(rally_t1)
    .type FN(rally_t1), %function
FN(rally_t1):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    add     r5, r4, #A_T0_CMD
    add     r6, r4, #A_T1_STATE
    mov     r9, #0                          @ T1 uses no timer
    mrs     r0, cpsr
    str     r0, [r4, #A_T1_CPSR_BEFORE]
    mov     r0, #T1_READY
    str     r0, [r6]
    dsb
    ldr     r7, [r4, #A_T1_GO_ITERS]
    mov     r10, #CMD_IDLE
    WAITEQ  r5, r10, r7, r9, r9, r9         @ interrupts still enabled
    str     r7, [r4, #A_T1_GO_LEFT]
    cmp     r1, #WAIT_CHANGED
    movne   r2, #T1_TIMEOUT
    movne   r11, #CRIT_E_T1_TIMEOUT
    bne     L(t1_finish)
    ldr     r0, [r5]
    cmp     r0, #CMD_GO
    movne   r2, #T1_ABORTED
    movne   r11, #CRIT_E_T1_ABORTED
    bne     L(t1_finish)
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_T1_CPSR_MASKED]
    mov     r2, #T1_WRONGCPU
    mov     r11, #CRIT_E_WRONGCPU
    CHECKCPU A_T1_EXPECT_CPU, A_T1_MPIDR, L(t1_unmask)
    mov     r11, #CRIT_OK
    mov     r0, #T1_PARKED
    str     r0, [r6]
    dsb
    ldr     r7, [r4, #A_T1_REL_ITERS]
    mov     r10, #CMD_GO
    WAITEQ  r5, r10, r7, r9, r9, r9         @ parked until RELEASE, ABORT or the cap
    str     r7, [r4, #A_T1_REL_LEFT]
    str     r1, [r4, #A_T1_EXIT_REASON]
    mov     r2, #T1_DONE
L(t1_unmask):
    UNMASK  A_T1_CPSR_BEFORE
    str     r0, [r4, #A_T1_CPSR_AFTER]
L(t1_finish):
    str     r11, [r4, #A_T1_RESULT]
    str     r2, [r6]
    dsb
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(rally_t1), . - FN(rally_t1)

/* ------------------------------------------------------------------ rally, T0 (CPU0) */
    .global FN(rally_t0)
    .hidden FN(rally_t0)
    .type FN(rally_t0), %function
FN(rally_t0):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    add     r5, r4, #A_T0_CMD
    add     r6, r4, #A_T1_STATE
    ldr     r8, [r4, #A_TIMER_VA]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(rt0_wrong)
    TSAMPLE r9, r8
    str     r9, [r4, #A_T_START]
    RALLY_GO L(rt0_nopark)
    TSAMPLE r9, r8
    str     r9, [r4, #A_T_RALLY]
    ldr     r7, [r4, #A_HOLD_ITERS]
    ldr     r2, [r4, #A_HOLD_TICKS]
    add     r3, r4, #A_NEVER
    mov     r10, #0
    WAITEQ  r3, r10, r7, r8, r9, r2         @ both cores masked
    str     r1, [r4, #A_EXIT_REASON]
    str     r7, [r4, #A_ITERS_LEFT]
    str     r2, [r4, #A_TICKS_LEFT]
    TSAMPLE r0, r8
    str     r0, [r4, #A_T_END]
    mov     r0, #CMD_RELEASE
    str     r0, [r5]
    dsb
    b       L(rt0_out)
L(rt0_wrong):
    mov     r11, #CRIT_E_WRONGCPU
    b       L(rt0_abort)
L(rt0_nopark):
    mov     r11, #CRIT_E_NOPARK
L(rt0_abort):
    mov     r0, #CMD_ABORT
    str     r0, [r5]
    dsb
L(rt0_out):
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(rally_t0), . - FN(rally_t0)

#if DEV_CPUS > 2
/* Write CMD_* \cmd into A_T0_CMD of every other core's block, then dsb. Clobbers r0-r2. A count
 * of 0 writes nothing. */
    .macro SECCMD cmd
    mov     r0, #\cmd
    ldr     r1, [r4, #A_SEC_BASE]
    ldr     r2, [r4, #A_SEC_COUNT]
    cmp     r2, #0
    beq     78f
77: str     r0, [r1, #A_T0_CMD]
    add     r1, r1, #A_SIZE
    subs    r2, r2, #1
    bne     77b
78: dsb
    .endm

/* ------------------------------------------------------------------ rally, T0 for N cores */
/* rally_t0 for a phone with more than two cores. Each other core runs rally_t1 on its own block
 * (A_SEC_BASE, A_SEC_COUNT). GO goes to every block, then T0 waits, block by block and each with
 * the cap A_POLL_ITERS, until that core leaves READY; anything but PARKED ends the rally with
 * ABORT to every block (A_SEC_FAILED says which). Then the hold as in rally_t0, with every core
 * masked, and RELEASE to every block. T0's A_T1_SEEN and A_POLL_LEFT hold the last block's
 * values; every block gets its own. */
    .global FN(rally_n)
    .hidden FN(rally_n)
    .type FN(rally_n), %function
FN(rally_n):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    mvn     r0, #0
    str     r0, [r4, #A_SEC_FAILED]
    ldr     r8, [r4, #A_TIMER_VA]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(rn_wrong)
    TSAMPLE r9, r8
    str     r9, [r4, #A_T_START]
    ldr     r6, [r4, #A_SEC_COUNT]
    cmp     r6, #0
    beq     L(rn_nopark)
    SECCMD  CMD_GO
    ldr     r5, [r4, #A_SEC_BASE]
    mov     r6, #0                          @ block index
L(rn_next):
    add     r2, r5, #A_T1_STATE
    ldr     r7, [r4, #A_POLL_ITERS]
    mov     r10, #T1_READY
    mov     r3, #0
    WAITEQ  r2, r10, r7, r3, r3, r3
    str     r7, [r5, #A_POLL_LEFT]
    str     r7, [r4, #A_POLL_LEFT]
    ldr     r0, [r5, #A_T1_STATE]
    str     r0, [r5, #A_T1_SEEN]
    str     r0, [r4, #A_T1_SEEN]
    cmp     r0, #T1_PARKED
    strne   r6, [r4, #A_SEC_FAILED]
    bne     L(rn_nopark)
    add     r5, r5, #A_SIZE
    add     r6, r6, #1
    ldr     r0, [r4, #A_SEC_COUNT]
    cmp     r6, r0
    blo     L(rn_next)
    TSAMPLE r9, r8
    str     r9, [r4, #A_T_RALLY]
    ldr     r7, [r4, #A_HOLD_ITERS]
    ldr     r2, [r4, #A_HOLD_TICKS]
    add     r3, r4, #A_NEVER
    mov     r10, #0
    WAITEQ  r3, r10, r7, r8, r9, r2         @ every core masked
    str     r1, [r4, #A_EXIT_REASON]
    str     r7, [r4, #A_ITERS_LEFT]
    str     r2, [r4, #A_TICKS_LEFT]
    TSAMPLE r0, r8
    str     r0, [r4, #A_T_END]
    SECCMD  CMD_RELEASE
    b       L(rn_out)
L(rn_wrong):
    mov     r11, #CRIT_E_WRONGCPU
    b       L(rn_abort)
L(rn_nopark):
    mov     r11, #CRIT_E_NOPARK
L(rn_abort):
    SECCMD  CMD_ABORT
L(rn_out):
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(rally_n), . - FN(rally_n)
#endif

/* ------------------------------------------------------------------ cache geometry */
/* CCSIDR depends on CSSELR and nothing saves CSSELR across a context switch, so the
 * select-and-read pairs are done with interrupts masked (a few instructions). */
    .global FN(cache)
    .hidden FN(cache)
    .type FN(cache), %function
FN(cache):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(cache_wrong)
    mrc     p15, 2, r5, c0, c0, 0           @ CSSELR
    str     r5, [r4, #A_CSSELR_SAVE]
    mrc     p15, 1, r0, c0, c0, 1           @ CLIDR
    str     r0, [r4, #A_CLIDR]
    mov     r0, #0
    P_MCR(p15, 2, r0, c0, c0, 0)
    isb
    mrc     p15, 1, r1, c0, c0, 0
    str     r1, [r4, #A_CCSIDR0]
    mov     r0, #1
    P_MCR(p15, 2, r0, c0, c0, 0)
    isb
    mrc     p15, 1, r1, c0, c0, 0
    str     r1, [r4, #A_CCSIDR1]
    mov     r0, #2
    P_MCR(p15, 2, r0, c0, c0, 0)
    isb
    mrc     p15, 1, r1, c0, c0, 0
    str     r1, [r4, #A_CCSIDR2]
    P_MCR(p15, 2, r5, c0, c0, 0)
    isb
    mrc     p15, 2, r0, c0, c0, 0
    str     r0, [r4, #A_CSSELR_AFTER]
    b       L(cache_out)
L(cache_wrong):
    mov     r11, #CRIT_E_WRONGCPU
L(cache_out):
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(cache), . - FN(cache)

/* ------------------------------------------------------------------ flush */
    .global FN(flush)
    .hidden FN(flush)
    .type FN(flush), %function
FN(flush):
    push    {r4-r11, lr}
    mov     r4, r0
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(flush_wrong)
    ldr     r8, [r4, #A_TIMER_VA]
    TSAMPLE r0, r8
    str     r0, [r4, #A_T_START]
    mrc     p15, 2, r0, c0, c0, 0           @ CSSELR
    str     r0, [r4, #A_CSSELR_SAVE]
    mrc     p15, 1, r0, c0, c0, 1           @ CLIDR
    str     r0, [r4, #A_CLIDR]
    mov     r12, #0
    ldr     r0, [r4, #A_FLAGS]
    tst     r0, #F_CLEAN_ONLY
    bne     L(flush_clean)
    SETWAY  c14, 1                          @ DCCISW
    b       L(flush_done)
L(flush_clean):
    SETWAY  c10, 1                          @ DCCSW
L(flush_done):
    str     r12, [r4, #A_SETWAY_OPS]
    ldr     r0, [r4, #A_CSSELR_SAVE]
    P_MCR(p15, 2, r0, c0, c0, 0)
    isb
    mrc     p15, 2, r0, c0, c0, 0
    str     r0, [r4, #A_CSSELR_AFTER]
    mov     r0, #0
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    TSAMPLE r0, r8
    str     r0, [r4, #A_T_END]
    mov     r11, #CRIT_OK
    b       L(flush_out)
L(flush_wrong):
    mov     r11, #CRIT_E_WRONGCPU
L(flush_out):
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(flush), . - FN(flush)

/* ------------------------------------------------------------------ ttbr */
/* TTBR0 <- a copy of the same level-1 table, one read through it, TTBR0 back. */
    .global FN(ttbr)
    .hidden FN(ttbr)
    .type FN(ttbr), %function
FN(ttbr):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    mov     r8, #0
    ldr     r9, [r4, #A_TIMER_VA]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    orr     r8, r8, #CR_MASKED
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(ttbr_wrong)
    mrc     p15, 0, r5, c2, c0, 0           @ TTBR0, kept in r5 for the restore
    str     r5, [r4, #A_TTBR0_SEEN]
    ldr     r0, [r4, #A_EXP_TTBR0]
    cmp     r5, r0
    movne   r11, #CRIT_E_TTBR0
    bne     L(ttbr_out)
    mrc     p15, 0, r0, c2, c0, 2           @ TTBCR
    str     r0, [r4, #A_TTBCR_SEEN]
    ldr     r1, [r4, #A_EXP_TTBCR]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBCR
    bne     L(ttbr_out)
    orr     r8, r8, #CR_CHECKED
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_START]
    CLEANRANGE                              @ the copy of the table
    orr     r8, r8, #CR_TRAMP_PREP
    ldr     r6, [r4, #A_NEW_TTBR0]
    P_MCR(p15, 0, r6, c2, c0, 0)            @ TTBR0 <- copy
    isb
    orr     r8, r8, #CR_TTBR0_SW
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL (this core)
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TLB1
    str     r8, [r4, #A_CRUMB]              @ first walk through the copy
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_INSIDE]
    ldr     r0, [r4, #A_PROBE]
    str     r0, [r4, #A_PROBE_GOT]
    orr     r8, r8, #CR_PROBE
    P_MCR(p15, 0, r5, c2, c0, 0)            @ TTBR0 <- original
    isb
    orr     r8, r8, #CR_TTBR0_RS
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)
    P_MCR(p15, 0, r0, c7, c5, 6)
    dsb
    isb
    orr     r8, r8, #CR_TLB2
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_AFTER]
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_END]
    b       L(ttbr_out)
L(ttbr_wrong):
    mov     r11, #CRIT_E_WRONGCPU
L(ttbr_out):
    str     r8, [r4, #A_CRUMB]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    orr     r8, r8, #CR_UNMASKED
    str     r8, [r4, #A_CRUMB]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(ttbr), . - FN(ttbr)

/* ------------------------------------------------------------------ mmucycle, stages 2..5 */
/* Stage 2: TTBR0 <- full 16 KiB table, TTBCR <- 0, one read, back.
 * Stage 3: + read and branch through the identity section to the trampoline copy.
 * Stage 4: + the trampoline clears SCTLR.M and sets it again.
 * Stage 5: + the trampoline cleans the data caches by set/way first.
 * TTBR0 is switched before TTBCR and restored after it: the lower half of the full table is the
 * process table, so no address translates differently at any point of the sequence. */
    .global FN(mmucycle)
    .hidden FN(mmucycle)
    .type FN(mmucycle), %function
FN(mmucycle):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    mov     r8, #0
    add     r5, r4, #A_T0_CMD
    add     r6, r4, #A_T1_STATE
    ldr     r9, [r4, #A_TIMER_VA]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    orr     r8, r8, #CR_MASKED
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(mm_wrong)
    mrc     p15, 0, r0, c2, c0, 0           @ TTBR0
    str     r0, [r4, #A_TTBR0_SEEN]
    ldr     r1, [r4, #A_EXP_TTBR0]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBR0
    bne     L(mm_abort)
    mrc     p15, 0, r0, c2, c0, 2           @ TTBCR
    str     r0, [r4, #A_TTBCR_SEEN]
    ldr     r1, [r4, #A_EXP_TTBCR]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBCR
    bne     L(mm_abort)
    orr     r8, r8, #CR_CHECKED
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_START]
    ldr     r0, [r4, #A_FLAGS]
    tst     r0, #F_SOLO
    bne     L(mm_solo)
    RALLY_GO L(mm_nopark)
    orr     r8, r8, #CR_RALLIED
L(mm_solo):
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_RALLY]
    str     r8, [r4, #A_CRUMB]
    @ The full table and the trampoline copy behind it must be in memory, not only in the level-1
    @ data cache, and no stale instruction line may exist for the trampoline.
    CLEANRANGE
    mov     r0, #0
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TRAMP_PREP
    ldr     r0, [r4, #A_NEW_TTBR0]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- full table (TTBCR.N still 1)
    isb
    orr     r8, r8, #CR_TTBR0_SW
    mov     r0, #0
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- 0: the full table now covers 4 GiB
    isb
    orr     r8, r8, #CR_TTBCR_SW
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TLB1
    str     r8, [r4, #A_CRUMB]
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_INSIDE]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_TTBCR_INSIDE]
    ldr     r0, [r4, #A_PROBE]
    str     r0, [r4, #A_PROBE_GOT]
    orr     r8, r8, #CR_PROBE
    ldr     r0, [r4, #A_STAGE]
    cmp     r0, #3
    blo     L(mm_restore)
    ldr     r1, [r4, #A_TRAMP_ENTRY]
    ldr     r0, [r1]                        @ data read through the identity section
    str     r0, [r4, #A_PROBE_IDENT]
    orr     r8, r8, #CR_IDENT_READ
    str     r8, [r4, #A_CRUMB]
    adr     lr, L(mm_back)
    bx      r1                              @ trampoline: preserves r4, r8, lr only
L(mm_back):
    orr     r8, r8, #CR_BACK
    mov     r11, #CRIT_OK
    add     r5, r4, #A_T0_CMD
    ldr     r9, [r4, #A_TIMER_VA]
L(mm_restore):
    ldr     r0, [r4, #A_TTBCR_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- original
    isb
    orr     r8, r8, #CR_TTBCR_RS
    ldr     r0, [r4, #A_TTBR0_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- original
    isb
    orr     r8, r8, #CR_TTBR0_RS
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)
    P_MCR(p15, 0, r0, c7, c5, 6)
    dsb
    isb
    orr     r8, r8, #CR_TLB2
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_AFTER]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_TTBCR_AFTER]
    mrc     p15, 0, r0, c1, c0, 0
    str     r0, [r4, #A_SCTLR_AFTER]
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_END]
    ldr     r0, [r4, #A_FLAGS]
    tst     r0, #F_SOLO
    bne     L(mm_out)
    mov     r0, #CMD_RELEASE
    str     r0, [r5]
    dsb
    orr     r8, r8, #CR_RELEASED
    b       L(mm_out)
L(mm_wrong):
    mov     r11, #CRIT_E_WRONGCPU
    b       L(mm_abort)
L(mm_nopark):
    mov     r11, #CRIT_E_NOPARK
L(mm_abort):
    mov     r0, #CMD_ABORT
    str     r0, [r5]
    dsb
L(mm_out):
    str     r8, [r4, #A_CRUMB]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    orr     r8, r8, #CR_UNMASKED
    str     r8, [r4, #A_CRUMB]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(mmucycle), . - FN(mmucycle)

/* ------------------------------------------------------------------ trampoline */
/* Copied to the identity page and entered with `bx` from mmucycle. Position independent.
 * In:  r4 = argument block (used only while the MMU is on), r8 = breadcrumbs, lr = return.
 * Out: r4, r8 (more breadcrumbs), lr preserved; everything else clobbered.
 * No data access between the two SCTLR writes. */
    .global FN(tramp)
    .hidden FN(tramp)
    .type FN(tramp), %function
    .balign 64
FN(tramp):
    orr     r8, r8, #CR_TRAMP_IN
    str     r8, [r4, #A_CRUMB]
    ldr     r0, [r4, #A_STAGE]
    cmp     r0, #5
    blo     L(tr_noclean)
    mrc     p15, 2, r12, c0, c0, 0          @ CSSELR
    SETWAY  c10                             @ DCCSW, every level
    P_MCR(p15, 2, r12, c0, c0, 0)
    isb
    orr     r8, r8, #CR_CLEAN_DONE
    str     r8, [r4, #A_CRUMB]
L(tr_noclean):
    ldr     r0, [r4, #A_STAGE]
    cmp     r0, #4
    blo     L(tr_out)
    mrc     p15, 0, r5, c1, c0, 0           @ SCTLR
    bic     r6, r5, #1
    orr     r8, r8, #CR_M_OFF_NEXT
    str     r8, [r4, #A_CRUMB]              @ last data access before the MMU goes off
    dsb
    P_MCR(p15, 0, r6, c1, c0, 0)            @ SCTLR.M <- 0
    isb
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    mrc     p15, 0, r7, c1, c0, 0
    P_MCR(p15, 0, r5, c1, c0, 0)            @ SCTLR <- original
    isb
    orr     r8, r8, #CR_M_BACK
    str     r5, [r4, #A_SCTLR_BEFORE]
    str     r6, [r4, #A_SCTLR_OFFVAL]
    str     r7, [r4, #A_SCTLR_READ_OFF]
    str     r8, [r4, #A_CRUMB]
L(tr_out):
    orr     r8, r8, #CR_TRAMP_OUT
    str     r8, [r4, #A_CRUMB]
    bx      lr
    .global FN(tramp_end)
    .hidden FN(tramp_end)
FN(tramp_end):
    .size FN(tramp), . - FN(tramp)

/* ================================================================== handoff
 * Everything below belongs to `handoff-loader handoff`; the commands above do not use it.
 *
 * The contract with the payload is documented in bb10/payload. CPU1 parks first, CPU0 switches to the full
 * table, enters the second trampoline through the identity section and there turns the data
 * cache off, cleans and invalidates every cache level, turns the MMU off and either jumps to the
 * payload (real run) or turns both back on and returns (rehearsal).
 */

/* [reg + ss*4] <- 0x513200ss when reg != 0: one loader stage in the trace word page. reg is the
 * uncached mapping of the page, or its physical address once the MMU is off. Clobbers r0. */
    .macro OWTRACE reg, ss
    cmp     \reg, #0
    movw    r0, #\ss
    movt    r0, #(OWS_BASE >> 16)
    strne   r0, [\reg, #(\ss * 4)]
    .endm

/* ------------------------------------------------------------------ handoff, T1 (CPU1) */
/* Like rally_t1 up to the mask. Then: clean this core's data cache to memory (DCCSW), write
 * PARKED and wait for T0's next word.
 *   F_OW_JUMP clear (rehearsal): the wait has the same cap as rally_t1.
 *   F_OW_JUMP set (real run): no cap; only t0_cmd is read.
 * CMD_PARK sends this core out of the QNX mappings the way CPU0 leaves them: check
 * TTBR0/TTBCR, switch to the full table (TTBCR <- 0), enter trampoline 3 through the identity
 * section; there the data cache goes off, every level is cleaned and invalidated, the MMU goes
 * off, and the core runs the stub in the park page (loader-crit.h, OWK_*), memory no Linux bank
 * covers. It stays there in a real run. When the stub's release word holds trampoline 3's return
 * address (T0 in a rehearsal or when it backs out, or the stub's own cap) the core comes back:
 * MMU and cache on, tables restored, T1_BACK, a capped wait for T0's last word, unmask.
 * RELEASE or ABORT instead of CMD_PARK (T0 backed out early) unmasks and returns. CMD_COMMIT
 * without CMD_PARK cannot happen; it ends in a branch to itself. */
    .global FN(handoff_t1)
    .hidden FN(handoff_t1)
    .type FN(handoff_t1), %function
FN(handoff_t1):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    add     r5, r4, #A_T0_CMD
    add     r6, r4, #A_T1_STATE
    mov     r9, #0                          @ T1 uses no timer
    mrs     r0, cpsr
    str     r0, [r4, #A_T1_CPSR_BEFORE]
    mov     r0, #T1_READY
    str     r0, [r6]
    dsb
    ldr     r7, [r4, #A_T1_GO_ITERS]
    mov     r10, #CMD_IDLE
    WAITEQ  r5, r10, r7, r9, r9, r9         @ interrupts still enabled
    str     r7, [r4, #A_T1_GO_LEFT]
    cmp     r1, #WAIT_CHANGED
    movne   r2, #T1_TIMEOUT
    movne   r11, #CRIT_E_T1_TIMEOUT
    bne     L(o1_finish)
    ldr     r0, [r5]
    cmp     r0, #CMD_GO
    movne   r2, #T1_ABORTED
    movne   r11, #CRIT_E_T1_ABORTED
    bne     L(o1_finish)
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_T1_CPSR_MASKED]
    mov     r2, #T1_WRONGCPU
    mov     r11, #CRIT_E_WRONGCPU
    CHECKCPU A_T1_EXPECT_CPU, A_T1_MPIDR, L(o1_unmask)
    mrc     p15, 2, r12, c0, c0, 0          @ CSSELR
    SETWAY  c10                             @ DCCSW: what this core holds goes to memory
    P_MCR(p15, 2, r12, c0, c0, 0)
    isb
    add     r5, r4, #A_T0_CMD               @ the walk clobbered r5, r6, r9-r11
    add     r6, r4, #A_T1_STATE
    mov     r11, #CRIT_OK
    mov     r0, #T1_PARKED
    str     r0, [r6]
    dsb
    ldr     r0, [r4, #A_FLAGS]
    tst     r0, #F_OW_JUMP
    beq     L(o1_capped)
L(o1_poll):                                 @ real run: no cap, reads only
    ldr     r0, [r5]
    cmp     r0, #CMD_GO
    beq     L(o1_poll)
    b       L(o1_cmd)
L(o1_capped):                               @ rehearsal: the next word or the cap
    mov     r9, #0
    ldr     r7, [r4, #A_T1_REL_ITERS]
    mov     r10, #CMD_GO
    WAITEQ  r5, r10, r7, r9, r9, r9
    str     r7, [r4, #A_T1_REL_LEFT]
    str     r1, [r4, #A_T1_EXIT_REASON]
    cmp     r1, #WAIT_CHANGED
    bne     L(o1_done)
L(o1_cmd):
    ldr     r0, [r5]
    cmp     r0, #CMD_PARK
    beq     L(o1_park)
    cmp     r0, #CMD_COMMIT
    bne     L(o1_released)
L(o1_forever):                              @ cannot happen: T0 commits only after the stub's marker
    b       L(o1_forever)
L(o1_park):
    mov     r8, #0
    mrc     p15, 0, r0, c2, c0, 0           @ TTBR0 of this core
    str     r0, [r4, #A_T1_TTBR0_SEEN]
    ldr     r1, [r4, #A_EXP_TTBR0]
    cmp     r0, r1
    bne     L(o1_badtt)
    mrc     p15, 0, r0, c2, c0, 2           @ TTBCR
    str     r0, [r4, #A_T1_TTBCR_SEEN]
    ldr     r1, [r4, #A_EXP_TTBCR]
    cmp     r0, r1
    bne     L(o1_badtt)
    mov     r0, #0                          @ T0 already cleaned the table and the trampoline page
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU (this core's)
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    ldr     r0, [r4, #A_NEW_TTBR0]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- full table (TTBCR.N still 1)
    isb
    mov     r0, #0
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- 0
    isb
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #T1CR_TABLE
    str     r8, [r4, #A_T1_CRUMB]
    ldr     r1, [r4, #A_TRAMP3_ENTRY]
    ldr     r0, [r1]                        @ data read through the identity section
    str     r0, [r4, #A_T1_PROBE_IDENT]
    ldr     r12, [r4, #A_OW_PARAM]
    adr     lr, L(o1_back)
    bx      r1                              @ trampoline 3: r4, r8, r12, lr in; r4, r8, lr kept
L(o1_back):                                 @ released from the stub (rehearsal, back-out, cap)
    orr     r8, r8, #T1CR_BACK
    ldr     r0, [r4, #A_T1_TTBCR_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- original
    isb
    ldr     r0, [r4, #A_T1_TTBR0_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- original
    isb
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)
    P_MCR(p15, 0, r0, c7, c5, 6)
    dsb
    isb
    orr     r8, r8, #T1CR_RESTORED
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_T1_TTBR0_AFTER]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_T1_TTBCR_AFTER]
    mrc     p15, 0, r0, c1, c0, 0
    str     r0, [r4, #A_T1_SCTLR_AFTER]
    str     r8, [r4, #A_T1_CRUMB]
    add     r5, r4, #A_T0_CMD               @ the walk in the trampoline clobbered r5, r6, r9-r11
    add     r6, r4, #A_T1_STATE
    mov     r11, #CRIT_OK
    mov     r0, #T1_BACK
    str     r0, [r6]
    dsb
    mov     r9, #0                          @ capped in a real run too: T0 is back in QNX if we are here
    ldr     r7, [r4, #A_T1_REL_ITERS]
    mov     r10, #CMD_PARK
    WAITEQ  r5, r10, r7, r9, r9, r9
    str     r7, [r4, #A_T1_REL_LEFT]
    str     r1, [r4, #A_T1_EXIT_REASON]
    b       L(o1_done)
L(o1_badtt):
    mov     r2, #T1_BADTT
    mov     r11, #CRIT_E_TTBR0
    b       L(o1_unmask)
L(o1_released):
    mov     r1, #WAIT_CHANGED
    str     r1, [r4, #A_T1_EXIT_REASON]
L(o1_done):
    mov     r2, #T1_DONE
L(o1_unmask):
    UNMASK  A_T1_CPSR_BEFORE
    str     r0, [r4, #A_T1_CPSR_AFTER]
L(o1_finish):
    str     r11, [r4, #A_T1_RESULT]
    str     r2, [r6]
    dsb
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(handoff_t1), . - FN(handoff_t1)

/* ------------------------------------------------------------------ handoff, T0 (CPU0) */
/* The same steps as mmucycle up to the identity read, with a stage word written to the trace page
 * after each. Then CMD_PARK and a capped wait for the marker CPU1 writes from the
 * park stub, read through the uncached mapping of the park page: CPU1 is out of the QNX mappings,
 * with its MMU and data cache off, before CPU0 goes any further. No marker: back out
 * (CRIT_E_NOSTUB) after putting the return address into the stub's release word, so that a late
 * CPU1 still comes back. Then: if the trampoline parameter block holds OWP_GO_MAGIC, CMD_COMMIT
 * and the trampoline does not come back. Otherwise the trampoline returns, the tail is the tail
 * of mmucycle, and before RELEASE the stub's release word gets the return address, `sev`, and T0
 * waits (capped) for T1_BACK. r2 = trace page VA until the trampoline is entered. */
    .global FN(handoff)
    .hidden FN(handoff)
    .type FN(handoff), %function
FN(handoff):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    mov     r8, #0
    add     r5, r4, #A_T0_CMD
    add     r6, r4, #A_T1_STATE
    ldr     r9, [r4, #A_TIMER_VA]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    orr     r8, r8, #CR_MASKED
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(ow_wrong)
    mrc     p15, 0, r0, c2, c0, 0           @ TTBR0
    str     r0, [r4, #A_TTBR0_SEEN]
    ldr     r1, [r4, #A_EXP_TTBR0]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBR0
    bne     L(ow_abort)
    mrc     p15, 0, r0, c2, c0, 2           @ TTBCR
    str     r0, [r4, #A_TTBCR_SEEN]
    ldr     r1, [r4, #A_EXP_TTBCR]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBCR
    bne     L(ow_abort)
    orr     r8, r8, #CR_CHECKED
    ldr     r2, [r4, #A_WORDS_VA]
    OWTRACE r2, OWS_MASKED
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_START]
    RALLY_GO L(ow_nopark)
    orr     r8, r8, #CR_RALLIED
    OWTRACE r2, OWS_PARKED
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_RALLY]
    str     r8, [r4, #A_CRUMB]
    CLEANRANGE                              @ table, trampoline page (code and parameter block)
    mov     r0, #0
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TRAMP_PREP
    ldr     r0, [r4, #A_NEW_TTBR0]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- full table (TTBCR.N still 1)
    isb
    orr     r8, r8, #CR_TTBR0_SW
    mov     r0, #0
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- 0
    isb
    orr     r8, r8, #CR_TTBCR_SW
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TLB1
    str     r8, [r4, #A_CRUMB]
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_INSIDE]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_TTBCR_INSIDE]
    ldr     r0, [r4, #A_PROBE]
    str     r0, [r4, #A_PROBE_GOT]
    orr     r8, r8, #CR_PROBE
    ldr     r1, [r4, #A_TRAMP_ENTRY]
    ldr     r0, [r1]                        @ data read through the identity section
    str     r0, [r4, #A_PROBE_IDENT]
    orr     r8, r8, #CR_IDENT_READ
    str     r8, [r4, #A_CRUMB]
    OWTRACE r2, OWS_TABLE
    mov     r0, #CMD_PARK                   @ CPU1: full table, trampoline 3, the stub
    str     r0, [r5]
    dsb
    ldr     r3, [r4, #A_PARK_VA]
    ldr     r7, [r4, #A_PARK_ITERS]
    movw    r10, #(OWK_PARKED & 0xFFFF)
    movt    r10, #(OWK_PARKED >> 16)
    cmp     r7, #0
    moveq   r7, #1
L(ow_stubwait):
    ldr     r0, [r3, #OWK_STATE]            @ uncached: what the stub stored is what is read
    cmp     r0, r10
    beq     L(ow_stubseen)
    subs    r7, r7, #1
    bne     L(ow_stubwait)
L(ow_stubseen):
    str     r7, [r4, #A_PARK_LEFT]
    ldr     r0, [r3, #OWK_STATE]
    str     r0, [r4, #A_PARK_SEEN]
    cmp     r0, r10
    bne     L(ow_nostub)
    orr     r8, r8, #CR_T1_STUB
    str     r8, [r4, #A_CRUMB]
    OWTRACE r2, OWS_T1_SEEN
    ldr     r12, [r4, #A_OW_PARAM]
    ldr     r0, [r12, #OWP_GO]              @ the trampoline decides on the same word
    movw    r3, #(OWP_GO_MAGIC & 0xFFFF)
    movt    r3, #(OWP_GO_MAGIC >> 16)
    cmp     r0, r3
    bne     L(ow_enter)
    mov     r0, #CMD_COMMIT                 @ point of no return
    str     r0, [r5]
    dsb
    orr     r8, r8, #CR_COMMIT
    str     r8, [r4, #A_CRUMB]
    OWTRACE r2, OWS_COMMIT
L(ow_enter):
    adr     lr, L(ow_back)
    bx      r1                              @ trampoline 2: r4, r8, r12, lr in; r4, r8, lr kept
L(ow_back):                                 @ rehearsal only
    orr     r8, r8, #CR_BACK
    mov     r11, #CRIT_OK
L(ow_restore):
    add     r5, r4, #A_T0_CMD
    add     r6, r4, #A_T1_STATE
    ldr     r9, [r4, #A_TIMER_VA]
    ldr     r0, [r4, #A_TTBCR_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- original
    isb
    orr     r8, r8, #CR_TTBCR_RS
    ldr     r0, [r4, #A_TTBR0_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- original
    isb
    orr     r8, r8, #CR_TTBR0_RS
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)
    P_MCR(p15, 0, r0, c7, c5, 6)
    dsb
    isb
    orr     r8, r8, #CR_TLB2
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_AFTER]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_TTBCR_AFTER]
    mrc     p15, 0, r0, c1, c0, 0
    str     r0, [r4, #A_SCTLR_AFTER]
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_END]
    cmp     r11, #CRIT_OK
    bne     L(ow_abort)                     @ CRIT_E_NOSTUB: the release word is already written
    ldr     r3, [r4, #A_PARK_VA]            @ bring CPU1 back from the stub
    ldr     r0, [r4, #A_PARK_RET]
    str     r0, [r3, #OWK_RELEASE]
    dsb
    sev
    ldr     r7, [r4, #A_BACK_ITERS]
    cmp     r7, #0
    moveq   r7, #1
L(ow_backwait):
    ldr     r0, [r6]
    cmp     r0, #T1_BACK
    beq     L(ow_backseen)
    subs    r7, r7, #1
    bne     L(ow_backwait)
L(ow_backseen):
    str     r7, [r4, #A_BACK_LEFT]
    ldr     r0, [r6]
    str     r0, [r4, #A_T1_BACK_SEEN]
    cmp     r0, #T1_BACK
    movne   r11, #CRIT_E_NOBACK
    bne     L(ow_abort)
    orr     r8, r8, #CR_T1_BACK
    mov     r0, #CMD_RELEASE
    str     r0, [r5]
    dsb
    orr     r8, r8, #CR_RELEASED
    b       L(ow_out)
L(ow_nostub):                               @ r3 = park page VA
    mov     r11, #CRIT_E_NOSTUB
    ldr     r0, [r4, #A_PARK_RET]
    str     r0, [r3, #OWK_RELEASE]          @ a late CPU1 finds its way back
    dsb
    sev
    b       L(ow_restore)
L(ow_wrong):
    mov     r11, #CRIT_E_WRONGCPU
    b       L(ow_abort)
L(ow_nopark):
    mov     r11, #CRIT_E_NOPARK
L(ow_abort):
    mov     r0, #CMD_ABORT
    str     r0, [r5]
    dsb
L(ow_out):
    str     r8, [r4, #A_CRUMB]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    orr     r8, r8, #CR_UNMASKED
    str     r8, [r4, #A_CRUMB]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(handoff), . - FN(handoff)

#if DEV_CPUS > 2
/* GO into every other core's block, then, block by block with the cap A_POLL_ITERS each, wait
 * until that core leaves READY. Anything but PARKED (or a count of 0) records the block's index
 * in A_SEC_FAILED and branches to `fail`. Each block gets what T0 saw (A_T1_SEEN, A_POLL_LEFT),
 * and so does the main block, for the last block looked at. Clobbers r0-r3, r5-r7, r10. */
    .macro SECGO fail
    ldr     r6, [r4, #A_SEC_COUNT]
    cmp     r6, #0
    beq     \fail
    SECCMD  CMD_GO
    ldr     r5, [r4, #A_SEC_BASE]
    mov     r6, #0
81: add     r2, r5, #A_T1_STATE
    ldr     r7, [r4, #A_POLL_ITERS]
    mov     r10, #T1_READY
    mov     r3, #0
    WAITEQ  r2, r10, r7, r3, r3, r3
    str     r7, [r5, #A_POLL_LEFT]
    str     r7, [r4, #A_POLL_LEFT]
    ldr     r0, [r5, #A_T1_STATE]
    str     r0, [r5, #A_T1_SEEN]
    str     r0, [r4, #A_T1_SEEN]
    cmp     r0, #T1_PARKED
    strne   r6, [r4, #A_SEC_FAILED]
    bne     \fail
    add     r5, r5, #A_SIZE
    add     r6, r6, #1
    ldr     r0, [r4, #A_SEC_COUNT]
    cmp     r6, r0
    blo     81b
    .endm

/* Put trampoline 3's return address (A_PARK_RET) into the release word of every other core's
 * stub (each block's A_PARK_VA: its slot in the park page, uncached), then `sev`. A core that is
 * late still finds its way back. Clobbers r0, r3, r5, r6. */
    .macro SECRELEASE
    ldr     r0, [r4, #A_PARK_RET]
    ldr     r5, [r4, #A_SEC_BASE]
    ldr     r6, [r4, #A_SEC_COUNT]
    cmp     r6, #0
    beq     83f
82: ldr     r3, [r5, #A_PARK_VA]
    str     r0, [r3, #OWK_RELEASE]
    add     r5, r5, #A_SIZE
    subs    r6, r6, #1
    bne     82b
83: dsb
    sev
    .endm

/* ------------------------------------------------------------------ handoff, T0 for N cores */
/* handoff for a phone with more than two cores. Each other core runs handoff_t1, unchanged, on
 * its own block (A_SEC_BASE, A_SEC_COUNT); each block names that core's slot in the park page
 * (A_PARK_VA) and its own trampoline parameter block (A_OW_PARAM), so that trampoline 3 sends it
 * to its own copy of the stub. The steps are handoff's: GO to every block and a capped wait for
 * each core to park; the table switch and the identity read; CMD_PARK to every block and a capped
 * wait, block by block, for the marker in each slot (none: release every slot, back out with
 * CRIT_E_NOSTUB); CMD_COMMIT to every block when the parameter block holds OWP_GO_MAGIC, and
 * trampoline 2. Back from it (a rehearsal): release every slot, a capped wait for T1_BACK in each
 * block (CRIT_E_NOBACK otherwise), RELEASE to every block. Every failure writes ABORT to every
 * block. A_SEC_FAILED names the block whose core did not answer. */
    .global FN(handoff_n)
    .hidden FN(handoff_n)
    .type FN(handoff_n), %function
FN(handoff_n):
    push    {r4-r11, lr}
    mov     r4, r0
    mov     r11, #CRIT_OK
    mov     r8, #0
    mvn     r0, #0
    str     r0, [r4, #A_SEC_FAILED]
    ldr     r9, [r4, #A_TIMER_VA]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_BEFORE]
    P_CPSID
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_MASKED]
    orr     r8, r8, #CR_MASKED
    CHECKCPU A_EXPECT_CPU, A_MPIDR, L(hn_wrong)
    mrc     p15, 0, r0, c2, c0, 0           @ TTBR0
    str     r0, [r4, #A_TTBR0_SEEN]
    ldr     r1, [r4, #A_EXP_TTBR0]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBR0
    bne     L(hn_abort)
    mrc     p15, 0, r0, c2, c0, 2           @ TTBCR
    str     r0, [r4, #A_TTBCR_SEEN]
    ldr     r1, [r4, #A_EXP_TTBCR]
    cmp     r0, r1
    movne   r11, #CRIT_E_TTBCR
    bne     L(hn_abort)
    orr     r8, r8, #CR_CHECKED
    ldr     r2, [r4, #A_WORDS_VA]
    OWTRACE r2, OWS_MASKED
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_START]
    SECGO   L(hn_nopark)
    ldr     r2, [r4, #A_WORDS_VA]
    orr     r8, r8, #CR_RALLIED
    OWTRACE r2, OWS_PARKED
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_RALLY]
    str     r8, [r4, #A_CRUMB]
    CLEANRANGE                              @ table, trampoline page (code and parameter blocks)
    mov     r0, #0
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TRAMP_PREP
    ldr     r0, [r4, #A_NEW_TTBR0]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- full table (TTBCR.N still 1)
    isb
    orr     r8, r8, #CR_TTBR0_SW
    mov     r0, #0
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- 0
    isb
    orr     r8, r8, #CR_TTBCR_SW
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_TLB1
    str     r8, [r4, #A_CRUMB]
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_INSIDE]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_TTBCR_INSIDE]
    ldr     r0, [r4, #A_PROBE]
    str     r0, [r4, #A_PROBE_GOT]
    orr     r8, r8, #CR_PROBE
    ldr     r1, [r4, #A_TRAMP_ENTRY]
    ldr     r0, [r1]                        @ data read through the identity section
    str     r0, [r4, #A_PROBE_IDENT]
    orr     r8, r8, #CR_IDENT_READ
    str     r8, [r4, #A_CRUMB]
    OWTRACE r2, OWS_TABLE
    SECCMD  CMD_PARK                        @ every other core: full table, trampoline 3, its stub
    movw    r10, #(OWK_PARKED & 0xFFFF)
    movt    r10, #(OWK_PARKED >> 16)
    ldr     r5, [r4, #A_SEC_BASE]
    mov     r6, #0
L(hn_stubnext):
    ldr     r3, [r5, #A_PARK_VA]            @ this core's slot, uncached
    ldr     r7, [r4, #A_PARK_ITERS]
    cmp     r7, #0
    moveq   r7, #1
L(hn_stubwait):
    ldr     r0, [r3, #OWK_STATE]            @ uncached: what the stub stored is what is read
    cmp     r0, r10
    beq     L(hn_stubseen)
    subs    r7, r7, #1
    bne     L(hn_stubwait)
L(hn_stubseen):
    str     r7, [r5, #A_PARK_LEFT]
    str     r7, [r4, #A_PARK_LEFT]
    ldr     r0, [r3, #OWK_STATE]
    str     r0, [r5, #A_PARK_SEEN]
    str     r0, [r4, #A_PARK_SEEN]
    cmp     r0, r10
    strne   r6, [r4, #A_SEC_FAILED]
    bne     L(hn_nostub)
    add     r5, r5, #A_SIZE
    add     r6, r6, #1
    ldr     r0, [r4, #A_SEC_COUNT]
    cmp     r6, r0
    blo     L(hn_stubnext)
    orr     r8, r8, #CR_T1_STUB
    str     r8, [r4, #A_CRUMB]
    ldr     r2, [r4, #A_WORDS_VA]
    OWTRACE r2, OWS_T1_SEEN
    ldr     r12, [r4, #A_OW_PARAM]
    ldr     r0, [r12, #OWP_GO]              @ the trampoline decides on the same word
    movw    r3, #(OWP_GO_MAGIC & 0xFFFF)
    movt    r3, #(OWP_GO_MAGIC >> 16)
    cmp     r0, r3
    bne     L(hn_enter)
    SECCMD  CMD_COMMIT                      @ point of no return
    orr     r8, r8, #CR_COMMIT
    str     r8, [r4, #A_CRUMB]
    ldr     r2, [r4, #A_WORDS_VA]
    OWTRACE r2, OWS_COMMIT
L(hn_enter):
    ldr     r1, [r4, #A_TRAMP_ENTRY]
    adr     lr, L(hn_back)
    bx      r1                              @ trampoline 2: r4, r8, r12, lr in; r4, r8, lr kept
L(hn_back):                                 @ rehearsal only
    orr     r8, r8, #CR_BACK
    mov     r11, #CRIT_OK
L(hn_restore):
    ldr     r9, [r4, #A_TIMER_VA]
    ldr     r0, [r4, #A_TTBCR_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 2)            @ TTBCR <- original
    isb
    orr     r8, r8, #CR_TTBCR_RS
    ldr     r0, [r4, #A_TTBR0_SEEN]
    P_MCR(p15, 0, r0, c2, c0, 0)            @ TTBR0 <- original
    isb
    orr     r8, r8, #CR_TTBR0_RS
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)
    P_MCR(p15, 0, r0, c7, c5, 6)
    dsb
    isb
    orr     r8, r8, #CR_TLB2
    mrc     p15, 0, r0, c2, c0, 0
    str     r0, [r4, #A_TTBR0_AFTER]
    mrc     p15, 0, r0, c2, c0, 2
    str     r0, [r4, #A_TTBCR_AFTER]
    mrc     p15, 0, r0, c1, c0, 0
    str     r0, [r4, #A_SCTLR_AFTER]
    TSAMPLE r0, r9
    str     r0, [r4, #A_T_END]
    cmp     r11, #CRIT_OK
    bne     L(hn_abort)                     @ CRIT_E_NOSTUB: every release word is already written
    SECRELEASE                              @ bring every other core back from its stub
    ldr     r5, [r4, #A_SEC_BASE]
    mov     r6, #0
L(hn_backnext):
    add     r2, r5, #A_T1_STATE
    ldr     r7, [r4, #A_BACK_ITERS]
    cmp     r7, #0
    moveq   r7, #1
L(hn_backwait):
    ldr     r0, [r2]
    cmp     r0, #T1_BACK
    beq     L(hn_backseen)
    subs    r7, r7, #1
    bne     L(hn_backwait)
L(hn_backseen):
    str     r7, [r5, #A_BACK_LEFT]
    str     r7, [r4, #A_BACK_LEFT]
    ldr     r0, [r2]
    str     r0, [r5, #A_T1_BACK_SEEN]
    str     r0, [r4, #A_T1_BACK_SEEN]
    cmp     r0, #T1_BACK
    strne   r6, [r4, #A_SEC_FAILED]
    movne   r11, #CRIT_E_NOBACK
    bne     L(hn_abort)
    add     r5, r5, #A_SIZE
    add     r6, r6, #1
    ldr     r0, [r4, #A_SEC_COUNT]
    cmp     r6, r0
    blo     L(hn_backnext)
    orr     r8, r8, #CR_T1_BACK
    SECCMD  CMD_RELEASE
    orr     r8, r8, #CR_RELEASED
    b       L(hn_out)
L(hn_nostub):
    mov     r11, #CRIT_E_NOSTUB
    SECRELEASE                              @ a late core finds its way back
    b       L(hn_restore)
L(hn_wrong):
    mov     r11, #CRIT_E_WRONGCPU
    b       L(hn_abort)
L(hn_nopark):
    mov     r11, #CRIT_E_NOPARK
L(hn_abort):
    SECCMD  CMD_ABORT
L(hn_out):
    str     r8, [r4, #A_CRUMB]
    mrs     r0, cpsr
    str     r0, [r4, #A_CPSR_END]
    UNMASK  A_CPSR_BEFORE
    str     r0, [r4, #A_CPSR_AFTER]
    orr     r8, r8, #CR_UNMASKED
    str     r8, [r4, #A_CRUMB]
    mov     r0, r11
    pop     {r4-r11, pc}
    .size FN(handoff_n), . - FN(handoff_n)
#endif

/* ------------------------------------------------------------------ trampoline 2 (handoff) */
/* Copied to the identity page and entered with `bx` from handoff. Position independent.
 * In:  r4 = argument block (used only while the data cache is on), r8 = breadcrumbs,
 *      r12 = parameter block (OWP_*) at its identity address, lr = return (rehearsal).
 * Between the SCTLR.C write and the end of the set/way walk there is no data access: memory may
 * be older than the caches until the walk has cleaned them. After the walk every read comes from
 * the parameter block, which only this core ever wrote, and the only writes are stage words to
 * the uncached trace page. With the MMU off the one data access is the last stage word of the
 * real run, written through the page's physical address. Nothing is written through the identity
 * section. */
    .global FN(tramp2)
    .hidden FN(tramp2)
    .type FN(tramp2), %function
    .balign 64
FN(tramp2):
    orr     r8, r8, #CR_TRAMP_IN
    str     r8, [r4, #A_CRUMB]
    mrc     p15, 2, r0, c0, c0, 0           @ CSSELR
    str     r0, [r4, #A_CSSELR_SAVE]
    mrc     p15, 0, r5, c1, c0, 0           @ SCTLR
    str     r5, [r4, #A_SCTLR_BEFORE]
    bic     r6, r5, #4
    dsb
    P_MCR(p15, 0, r6, c1, c0, 0)            @ SCTLR.C <- 0
    isb
    SETWAY  c14                             @ DCCISW, every level: clean and invalidate
    mov     r0, #0
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    orr     r8, r8, #CR_C_OFF
    ldr     r3, [r12, #OWP_WORDS_VA]
    OWTRACE r3, OWS_C_OFF
    ldr     r7, [r12, #OWP_WORDS_PA]
    ldr     r2, [r12, #OWP_BLOB]
    ldr     r1, [r12, #OWP_GO]
    movw    r3, #(OWP_GO_MAGIC & 0xFFFF)
    movt    r3, #(OWP_GO_MAGIC >> 16)
    cmp     r1, r3
    movne   r2, #0                          @ rehearsal: come back
    mrc     p15, 0, r6, c1, c0, 0           @ SCTLR as it is now (C off)
    orr     r5, r6, #4                      @ the entry value
    bic     r6, r6, #1
    dsb
    P_MCR(p15, 0, r6, c1, c0, 0)            @ SCTLR.M <- 0
    isb
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    isb
    mrc     p15, 0, r9, c1, c0, 0
    cmp     r2, #0
    beq     L(t2_return)
    OWTRACE r7, OWS_M_OFF                   @ physical address: the MMU is off
    dsb
    bx      r2                              @ the payload. Nothing comes back from here.
L(t2_return):
    P_MCR(p15, 0, r5, c1, c0, 0)            @ SCTLR <- entry value: M and C back on
    isb
    ldr     r0, [r4, #A_CSSELR_SAVE]
    P_MCR(p15, 2, r0, c0, c0, 0)            @ CSSELR <- what it was (the walk changed it)
    isb
    orr     r8, r8, #CR_M_BACK
    str     r6, [r4, #A_SCTLR_OFFVAL]
    str     r9, [r4, #A_SCTLR_READ_OFF]
    orr     r8, r8, #CR_TRAMP_OUT
    str     r8, [r4, #A_CRUMB]
    bx      lr
    .global FN(tramp2_end)
    .hidden FN(tramp2_end)
FN(tramp2_end):
    .size FN(tramp2), . - FN(tramp2)

/* ------------------------------------------------------------------ trampoline 3 (handoff, CPU1) */
/* Copied to the identity page (OW_TRAMP3_OFFSET) and entered with `bx` from handoff_t1. The steps
 * and their order are trampoline 2's: data cache off, set/way clean and invalidate of every
 * level, ICIALLU, MMU off, TLBIALL. Then the stub in the park page.
 * In:  r4 = argument block (used only while the data cache is on), r8 = T1 breadcrumbs,
 *      r12 = parameter block at its identity address, lr = return.
 * The stub keeps r4, r5, r8 and lr; it comes back to tramp3_ret (its physical address is what the
 * release word then holds) with the MMU still off. Between the SCTLR.C write and the return of
 * the MMU the only data access is one load from the parameter block. */
    .global FN(tramp3)
    .hidden FN(tramp3)
    .type FN(tramp3), %function
    .balign 64
FN(tramp3):
    orr     r8, r8, #T1CR_TRAMP_IN
    str     r8, [r4, #A_T1_CRUMB]
    mrc     p15, 2, r0, c0, c0, 0           @ CSSELR
    str     r0, [r4, #A_T1_CSSELR_SAVE]
    mrc     p15, 0, r5, c1, c0, 0           @ SCTLR
    str     r5, [r4, #A_T1_SCTLR_BEFORE]
    bic     r6, r5, #4
    dsb
    P_MCR(p15, 0, r6, c1, c0, 0)            @ SCTLR.C <- 0
    isb
    SETWAY  c14                             @ DCCISW, every level
    mov     r0, #0
    P_MCR(p15, 0, r0, c7, c5, 0)            @ ICIALLU
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    dsb
    isb
    ldr     r7, [r12, #OWP_PARK_PA]
    mrc     p15, 0, r6, c1, c0, 0           @ SCTLR as it is now (C off)
    orr     r5, r6, #4                      @ the value that turns both back on
    bic     r6, r6, #1
    dsb
    P_MCR(p15, 0, r6, c1, c0, 0)            @ SCTLR.M <- 0
    isb
    mov     r0, #0
    P_MCR(p15, 0, r0, c8, c7, 0)            @ TLBIALL
    P_MCR(p15, 0, r0, c7, c5, 6)            @ BPIALL
    isb
    bx      r7                              @ the stub. A real run never comes back from here.
    .global FN(tramp3_ret)
    .hidden FN(tramp3_ret)
FN(tramp3_ret):                             @ from the stub: MMU off, r4, r5, r8, lr as they were
    P_MCR(p15, 0, r5, c1, c0, 0)            @ SCTLR: M and C back on
    isb
    ldr     r0, [r4, #A_T1_CSSELR_SAVE]
    P_MCR(p15, 2, r0, c0, c0, 0)            @ CSSELR <- what it was
    isb
    orr     r8, r8, #T1CR_M_BACK
    str     r8, [r4, #A_T1_CRUMB]
    bx      lr
    .global FN(tramp3_end)
    .hidden FN(tramp3_end)
FN(tramp3_end):
    .size FN(tramp3), . - FN(tramp3)

/* ------------------------------------------------------------------ park stub (handoff, CPU1) */
/* Copied to the start of the park page and entered from trampoline 3 with the MMU and the data
 * cache off. Position independent, no stack. In: r7 = physical address of the page.
 * Uses r0-r3; keeps r4, r5, r8, lr (trampoline 3's return needs them) and r7.
 * Every data access is to the page's own words (OWK_*), plus one stage word in the trace page.
 * The loop: release word not 0 -> ICIALLU, BPIALL, `bx` there (in the mode and with the mask it
 * was entered with: SYS, A and I masked). Otherwise count the look, then `wfe` (OWK_MODE_WFE: the
 * releasing core writes the word to memory and executes `sev`) or a delay loop (OWK_MODE_POLL).
 * OWK_CAP (rehearsal only) sends the core back by itself after that many looks. */
    .global FN(park)
    .hidden FN(park)
    .type FN(park), %function
    .balign 64
FN(park):
    mrc     p15, 0, r0, c1, c0, 0           @ SCTLR: M and C read 0 here
    str     r0, [r7, #OWK_SCTLR]
    mrc     p15, 0, r0, c0, c0, 5           @ MPIDR
    str     r0, [r7, #OWK_MPIDR]
    mov     r3, #0
    str     r3, [r7, #OWK_LOOPS]
    ldr     r1, [r7, #OWK_WORDS_PA]
    OWTRACE r1, OWS_T1_STUB
    movw    r0, #(OWK_PARKED & 0xFFFF)
    movt    r0, #(OWK_PARKED >> 16)
    str     r0, [r7, #OWK_STATE]            @ T0 waits for this
    dsb
L(pk_loop):
    ldr     r0, [r7, #OWK_RELEASE]
    cmp     r0, #0
    bne     L(pk_go)
    add     r3, r3, #1
    str     r3, [r7, #OWK_LOOPS]
    ldr     r1, [r7, #OWK_CAP]
    cmp     r1, #0
    beq     L(pk_wait)
    cmp     r3, r1
    blo     L(pk_wait)
    ldr     r0, [r7, #OWK_CAP_ADDR]
    cmp     r0, #0
    beq     L(pk_wait)
    movw    r1, #(OWK_CAPPED & 0xFFFF)
    movt    r1, #(OWK_CAPPED >> 16)
    b       L(pk_leave)
L(pk_wait):
    ldr     r1, [r7, #OWK_MODE]
    cmp     r1, #OWK_MODE_POLL
    beq     L(pk_delay)
    wfe
    b       L(pk_loop)
L(pk_delay):
    ldr     r1, [r7, #OWK_DELAY]
    cmp     r1, #0
    beq     L(pk_loop)
L(pk_spin):
    subs    r1, r1, #1
    bne     L(pk_spin)
    b       L(pk_loop)
L(pk_go):
    movw    r1, #(OWK_RELEASED & 0xFFFF)
    movt    r1, #(OWK_RELEASED >> 16)
L(pk_leave):
    str     r0, [r7, #OWK_TAKEN]
    str     r1, [r7, #OWK_STATE]
    dsb
    mov     r2, #0
    P_MCR(p15, 0, r2, c7, c5, 0)            @ ICIALLU: the code at the target comes from memory
    P_MCR(p15, 0, r2, c7, c5, 6)            @ BPIALL
    dsb
    isb
    bx      r0
    .global FN(park_end)
    .hidden FN(park_end)
FN(park_end):
    .size FN(park), . - FN(park)

    .purgem OWTRACE
    .purgem WAITEQ
    .purgem TSAMPLE
    .purgem UNMASK
    .purgem CLEANRANGE
    .purgem CHECKCPU
    .purgem RALLY_GO
    .purgem SETWAY
#if DEV_CPUS > 2
    .purgem SECCMD
    .purgem SECGO
    .purgem SECRELEASE
#endif
