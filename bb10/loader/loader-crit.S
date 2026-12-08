/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * loader-crit.S — every instruction handoff-loader executes with interrupts masked.
 *
 * Masking is `cpsid aif`: IRQ, FIQ and asynchronous aborts (an imprecise abort inside a window
 * where TTBR0/TTBCR/SCTLR are changed could not be handled). The non-secure side may not be
 * allowed to change F or A (SCR.FW/AW); the CPSR read back after the cpsid is stored so the log
 * shows what took effect. The A bit is CPSR bit 8, outside the control byte, so the restore
 * writes the x and c fields (bits 15:0) with the values just read from the live CPSR.
 *
 * The body (loader-crit-body.inc) is assembled twice:
 *   real: section .text.crit, between __crit_begin and __crit_end, symbols crit_<name>_real
 *   dry:  section .text.dry,  between __dry_begin  and __dry_end,  symbols crit_<name>_dry
 * In the dry copy P_CPSID, P_MSR_XC and P_MCR assemble to `nop`; `mrc`/`mrs` (reads) stay, so the
 * dry copy still needs SYS mode. Control flow, loops and the two-thread protocol are identical.
 *
 * Rules the build checks on the linked image (build.sh):
 *   - mcr/msr/cps exist only between __crit_begin and __crit_end
 *   - no bl/blx/svc/smc between __crit_begin and __crit_end, no literal pools
 *   - the stack is used only by the first push and the last pop of each function
 *   - the dry copy has no cps/msr/mcr
 */
#include "device-profile.h"
#include "loader-crit.h"

    .syntax unified
    .arch armv7-a
    .arm

#define CAT3_(a, b, c) a##b##c
#define CAT3(a, b, c) CAT3_(a, b, c)
#define FN(name) CAT3(crit_, name, SUFFIX)
#define L(name) CAT3(Lq_, name, SUFFIX)

/* ---- real */
    .section .text.crit, "ax", %progbits
    .balign 64
    .global __crit_begin
    .hidden __crit_begin
__crit_begin:
#define SUFFIX _real
#define P_CPSID cpsid aif
#define P_MSR_XC(reg) msr cpsr_xc, reg
#define P_MCR(...) mcr __VA_ARGS__
#include "loader-crit-body.inc"
#undef SUFFIX
#undef P_CPSID
#undef P_MSR_XC
#undef P_MCR
    .global __crit_end
    .hidden __crit_end
__crit_end:

/* ---- dry */
    .section .text.dry, "ax", %progbits
    .balign 64
    .global __dry_begin
    .hidden __dry_begin
__dry_begin:
#define SUFFIX _dry
#define P_CPSID nop
#define P_MSR_XC(reg) nop
#define P_MCR(...) nop
#include "loader-crit-body.inc"
    .global __dry_end
    .hidden __dry_end
__dry_end:

    .section .note.GNU-stack, "", %progbits
