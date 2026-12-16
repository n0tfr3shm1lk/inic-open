/* SPDX-License-Identifier: GPL-2.0 */
OUTPUT_ARCH(mips)
ENTRY(_start)

SECTIONS
{
	. = DEFINED(LOAD_ADDR) ? LOAD_ADDR : 0x80001000;

	.text : {
		*(.text.start)
		*(.text*)
	}

	.rodata : {
		*(.rodata*)
	}

	.data : {
		*(.data*)
	}

	.bss (NOLOAD) : {
		__bss_start = .;
		*(.bss*)
		*(COMMON)
		__bss_end = .;
	}

	. = ALIGN(16);
	. += 0x4000;
	__stack_top = .;
}
