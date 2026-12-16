/* SPDX-License-Identifier: GPL-2.0 */
#include "inic_image.h"

/*
 * LZSS variant used by the open iNIC image:
 *   flag byte, bits are used LSB first
 *   bit 0 -> one literal byte follows
 *   bit 1 -> two bytes follow:
 *              offset = ((b1 & 0x0f) << 8 | b0) + 1
 *              length = (b1 >> 4) + 3
 *            copy from dst - offset, overlapping copies are allowed.
 */
int inic_lzss_decompress(const inic_u8 *src, inic_u32 src_len,
			 inic_u8 *dst, inic_u32 dst_len)
{
	inic_u32 si = 0, di = 0;
	inic_u8 flags;
	int bit;

	while (si < src_len && di < dst_len) {
		flags = src[si++];
		for (bit = 0; bit < 8 && di < dst_len; bit++) {
			if ((flags & (1u << bit)) == 0) {
				if (si >= src_len)
					return -1;
				dst[di++] = src[si++];
			} else {
				inic_u32 offset, length, i;

				if (si + 1 >= src_len)
					return -1;
				offset = (inic_u32)src[si] |
					 ((inic_u32)(src[si + 1] & 0x0f) << 8);
				length = ((inic_u32)(src[si + 1] >> 4)) + 3;
				si += 2;
				offset++;
				if (offset > di)
					return -2;
				if (di + length > dst_len)
					length = dst_len - di;
				for (i = 0; i < length; i++) {
					dst[di] = dst[di - offset];
					di++;
				}
			}
		}
	}

	if (si != src_len || di != dst_len)
		return -3;
	return (int)di;
}
