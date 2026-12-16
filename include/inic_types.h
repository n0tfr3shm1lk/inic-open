/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_TYPES_H
#define INIC_TYPES_H

#ifdef __KERNEL__
#include <linux/types.h>
typedef __u8  inic_u8;
typedef __u16 inic_u16;
typedef __u32 inic_u32;
typedef __s32 inic_s32;
#else
#include <stdint.h>
#include <stddef.h>
typedef uint8_t  inic_u8;
typedef uint16_t inic_u16;
typedef uint32_t inic_u32;
typedef int32_t  inic_s32;
#endif

#ifndef __packed
#define __packed __attribute__((packed))
#endif

#endif
