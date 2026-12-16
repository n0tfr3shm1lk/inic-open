/* SPDX-License-Identifier: GPL-2.0 */
/* Minimal MIPS32 entry point for the open iNIC firmware. */
	.section .text.start, "ax", @progbits
	.set noreorder
	.globl _start
	.ent _start
_start:
	mtc0	$zero, $12
	la	$sp, __stack_top
	la	$t0, __bss_start
	la	$t1, __bss_end
1:
	bgeu	$t0, $t1, 2f
	 nop
	sw	$zero, 0($t0)
	addiu	$t0, $t0, 4
	b	1b
	 nop
2:
	jal	main
	 nop
3:
	b	3b
	 nop
	.end _start
