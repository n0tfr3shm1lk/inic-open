/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Physical memory access for the debug protocol (MEM_READ/MEM_WRITE).
 * Addresses are iNIC physical addresses and are mapped through KSEG1.
 */
#include "inic_proto.h"

#define KSEG1_BASE 0xA0000000u
#define PHYS_MASK  0x1FFFFFFFu
#define PHYS_PTR(a) ((volatile inic_u8 *)(KSEG1_BASE | ((inic_u32)(a) & PHYS_MASK)))

int inic_arch_mem_read(inic_u32 addr, void *dst, inic_u32 len)
{
	volatile inic_u8 *src = PHYS_PTR(addr);
	inic_u8 *out = (inic_u8 *)dst;
	inic_u32 i;

	for (i = 0; i < len; i++)
		out[i] = src[i];
	return 0;
}

int inic_arch_mem_write(inic_u32 addr, const void *src, inic_u32 len)
{
	volatile inic_u8 *dst = PHYS_PTR(addr);
	const inic_u8 *in = (const inic_u8 *)src;
	inic_u32 i;

	for (i = 0; i < len; i++)
		dst[i] = in[i];
	return 0;
}
