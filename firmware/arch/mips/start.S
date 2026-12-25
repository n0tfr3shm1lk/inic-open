/* SPDX-License-Identifier: GPL-2.0 */
/* Minimal MIPS32 entry point for the open iNIC firmware. */
	.section .text.start, "ax", @progbits
	.set noreorder
	.globl _start
	.ent _start
_start:
	mtc0	$zero, $12
	/*
	 * Boot ROM leaves KSEG0 uncached.  Start uncached, clear BSS and
	 * invalidate both caches, then turn on the caches (K0 = 3) so the
	 * byte-wise copy/CRC paths run at normal speed.
	 */
	mfc0	$t0, $16
	li	$t1, ~7
	and	$t0, $t0, $t1
	ori	$t0, $t0, 2
	mtc0	$t0, $16
	nop
	la	$t0, 0x80000000
	la	$t1, 0x80080000
1:
	cache	0x01, 0($t0)		/* Index_Writeback_Inv_D */
	cache	0x00, 0($t0)		/* Index_Invalidate_I */
	addiu	$t0, $t0, 32
	bne	$t0, $t1, 1b
	 nop
	la	$t0, __bss_start
	la	$t1, __bss_end
2:
	bgeu	$t0, $t1, 3f
	 nop
	sw	$zero, 0($t0)
	addiu	$t0, $t0, 4
	b	2b
	 nop
3:
	mfc0	$t0, $16
	li	$t1, ~7
	and	$t0, $t0, $t1
	ori	$t0, $t0, 3
	mtc0	$t0, $16
	nop
	la	$sp, __stack_top
	jal	main
	 nop
4:
	b	4b
	 nop
	.end _start
