/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * jump-probe: a stand-in for the Passport's kernel, to prove by timing that the handoff's payload
 * copies a kernel to 0x80008000 and jumps to it. It is entered as a zImage is: ARM state, MMU and
 * caches off, interrupts masked, at its first word.
 *
 * It pets the AP watchdog (pet register 0xF9017004, the only address it writes) every 5 s for
 * 40 s, timed on the MPM sleep counter (0xFC4A3000, 32768 Hz, only read), then stops and waits.
 * BB10 left the watchdog barking 25 s after a pet; the last pet is at 35 s, so the phone resets
 * about 60 s after the handoff's entry. Without the jump it would reset about 25 s after entry, as the first kernel
 * run did.
 *
 * The header has the zImage magic at +0x24, which the loader asks of the segment it enters,
 * and no Q20 breadcrumb block at +0x30.
 */
	.syntax unified
	.arm
	.text
	.global _start
_start:
	b	start			/* +0x00 */
	.rept	8
	.word	0			/* +0x04..+0x23 */
	.endr
	.word	0x016F2818		/* +0x24 zImage magic */
	.word	0			/* +0x28 start (as a zImage's: unused here) */
	.word	end - _start		/* +0x2C end */
	.word	0			/* +0x30 not "Q20B": no breadcrumb block */
	.word	0, 0, 0			/* +0x34..+0x3F */

start:					/* +0x40 */
	ldr	r4, =0xF9017004		/* AP watchdog pet register */
	ldr	r5, =0xFC4A3000		/* MPM sleep counter, 32768 Hz */
	ldr	r7, =(40 * 32768)	/* how long to pet */
	ldr	r9, =(5 * 32768)	/* between pets */
	ldr	r6, [r5]		/* start */
	mov	r1, r6
pet:
	mov	r8, r1			/* time of this pet: the read that called for it */
	mov	r0, #1
	str	r0, [r4]
	dsb
wait:
	ldr	r1, [r5]
	sub	r2, r1, r6
	cmp	r2, r7
	bhs	done			/* 40 s since the start: no more pets */
	sub	r3, r1, r8
	cmp	r3, r9
	blo	wait
	b	pet
done:
	wfe				/* the watchdog ends the run */
	b	done
	.ltorg
end:
