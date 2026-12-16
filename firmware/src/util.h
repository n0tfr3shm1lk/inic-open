/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_UTIL_H
#define INIC_UTIL_H

#include "inic_types.h"

void *inic_memcpy(void *dst, const void *src, inic_u32 n);
void *inic_memset(void *dst, int c, inic_u32 n);
int inic_memcmp(const void *a, const void *b, inic_u32 n);
inic_u32 inic_strlen(const char *s);

#endif
