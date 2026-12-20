/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_WIFI53_FW_H
#define INIC_FW_WIFI53_FW_H

#include "inic_types.h"

/*
 * MCU firmware image check for PCIe RT2x00 chips, as rt2800_check_firmware():
 * the image is exactly 8192 bytes; its last two bytes hold the CRC of the
 * preceding bytes. The CRC is the bit-reflected CCITT polynomial (0x8408)
 * with initial value 0xffff (Linux crc_ccitt(~0, ...)); the result is byte
 * swapped before it is compared with the big-endian value stored in the
 * image, i.e. the image holds the CRC in little-endian byte order.
 */
#define WIFI53_FW_SIZE 8192u

static inline inic_u16 wifi53_crc_ccitt(inic_u16 crc, const inic_u8 *p,
					inic_u32 len)
{
	inic_u32 i, b;

	for (i = 0; i < len; i++) {
		crc ^= p[i];
		for (b = 0; b < 8; b++)
			crc = (crc & 1) ? (inic_u16)((crc >> 1) ^ 0x8408u) :
					  (inic_u16)(crc >> 1);
	}
	return crc;
}

static inline int wifi53_fw_crc_ok(const inic_u8 *data, inic_u32 len)
{
	inic_u16 crc, stored;

	if (len != WIFI53_FW_SIZE)
		return 0;
	crc = wifi53_crc_ccitt(0xffffu, data, len - 2);
	crc = (inic_u16)((crc << 8) | (crc >> 8)); /* swab16 */
	stored = (inic_u16)(((inic_u16)data[len - 2] << 8) | data[len - 1]);
	return crc == stored;
}

#endif
