/* SPDX-License-Identifier: GPL-2.0 */
#include "util.h"

void *inic_memcpy(void *dst, const void *src, inic_u32 n)
{
	inic_u8 *d = (inic_u8 *)dst;
	const inic_u8 *s = (const inic_u8 *)src;
	inic_u32 i;

	for (i = 0; i < n; i++)
		d[i] = s[i];
	return dst;
}

void *inic_memset(void *dst, int c, inic_u32 n)
{
	inic_u8 *d = (inic_u8 *)dst;
	inic_u32 i;

	for (i = 0; i < n; i++)
		d[i] = (inic_u8)c;
	return dst;
}

int inic_memcmp(const void *a, const void *b, inic_u32 n)
{
	const inic_u8 *pa = (const inic_u8 *)a;
	const inic_u8 *pb = (const inic_u8 *)b;
	inic_u32 i;

	for (i = 0; i < n; i++) {
		if (pa[i] != pb[i])
			return (int)pa[i] - (int)pb[i];
	}
	return 0;
}

inic_u32 inic_strlen(const char *s)
{
	inic_u32 n = 0;

	while (s[n])
		n++;
	return n;
}
