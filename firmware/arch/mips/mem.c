/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Physical memory access for the debug protocol (MEM_READ/MEM_WRITE).
 * Addresses are iNIC physical addresses and are mapped through KSEG1.
 * Aligned words use 32-bit accesses; some MAC registers do not support
 * byte accesses.
 */
#include "inic_proto.h"

#define KSEG1_BASE 0xA0000000u
#define PHYS_MASK  0x1FFFFFFFu
#define PHYS_PTR(a) ((volatile inic_u8 *)(KSEG1_BASE | ((inic_u32)(a) & PHYS_MASK)))

extern volatile inic_u8 *inic_pci_window_ptr(inic_u32 addr);

static volatile inic_u8 *mem_ptr(inic_u32 addr)
{
	volatile inic_u8 *p;

	if (addr >= 0xC0000000u)
		return (volatile inic_u8 *)addr;
	p = inic_pci_window_ptr(addr);
	return p ? p : PHYS_PTR(addr);
}

int inic_arch_mem_read(inic_u32 addr, void *dst, inic_u32 len)
{
	volatile inic_u8 *src = mem_ptr(addr);
	inic_u8 *out = (inic_u8 *)dst;
	inic_u32 i = 0;

	while (i < len && (((addr + i) & 3u) || len - i < 4)) {
		out[i] = src[i];
		i++;
	}
	while (len - i >= 4) {
		volatile inic_u32 *w = (volatile inic_u32 *)(src + i);
		inic_u32 v = *w;

		out[i] = (inic_u8)v;
		out[i + 1] = (inic_u8)(v >> 8);
		out[i + 2] = (inic_u8)(v >> 16);
		out[i + 3] = (inic_u8)(v >> 24);
		i += 4;
	}
	while (i < len) {
		out[i] = src[i];
		i++;
	}
	return 0;
}

int inic_arch_mem_write(inic_u32 addr, const void *src, inic_u32 len)
{
	volatile inic_u8 *dst = mem_ptr(addr);
	const inic_u8 *in = (const inic_u8 *)src;
	inic_u32 i = 0;

	while (i < len && (((addr + i) & 3u) || len - i < 4)) {
		dst[i] = in[i];
		i++;
	}
	while (len - i >= 4) {
		volatile inic_u32 *w = (volatile inic_u32 *)(dst + i);
		inic_u32 v = (inic_u32)in[i] | ((inic_u32)in[i + 1] << 8) |
			     ((inic_u32)in[i + 2] << 16) |
			     ((inic_u32)in[i + 3] << 24);

		*w = v;
		i += 4;
	}
	while (i < len) {
		dst[i] = in[i];
		i++;
	}
	return 0;
}
