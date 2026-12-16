/* SPDX-License-Identifier: GPL-2.0 */
#include "inic_image.h"
#include "util.h"

#define HDR_SIZE 40u

int inic_image_unpack(const void *image, inic_u32 image_len,
		      void *dst, inic_u32 dst_len,
		      struct inic_image_info *info)
{
	const inic_u8 *p = (const inic_u8 *)image;
	inic_u8 *out = (inic_u8 *)dst;
	inic_u32 version, entry, load_addr, raw_size, comp_size;
	inic_u32 comp_type, raw_crc, hdr_crc;
	inic_u32 payload_off = HDR_SIZE;
	inic_u32 crc;
	int rc;

	if (!p || !out || image_len < HDR_SIZE)
		return -1;
	if (inic_memcmp(p, INIC_IMAGE_MAGIC, 8) != 0)
		return -1;

	version    = inic_get_le32(p + 8);
	entry      = inic_get_le32(p + 12);
	load_addr  = inic_get_le32(p + 16);
	raw_size   = inic_get_le32(p + 20);
	comp_size  = inic_get_le32(p + 24);
	comp_type  = inic_get_le32(p + 28);
	raw_crc    = inic_get_le32(p + 32);
	hdr_crc    = inic_get_le32(p + 36);

	if (version != INIC_IMAGE_VERSION)
		return -1;
	if (hdr_crc != inic_crc32(p, 36))
		return -1;
	if (comp_size > image_len - payload_off)
		return -1;
	if (raw_size > dst_len)
		return -2;

	if (comp_type == INIC_IMAGE_COMP_RAW) {
		if (comp_size != raw_size)
			return -1;
		inic_memcpy(out, p + payload_off, raw_size);
	} else if (comp_type == INIC_IMAGE_COMP_LZSS) {
		rc = inic_lzss_decompress(p + payload_off, comp_size,
					  out, raw_size);
		if (rc != (int)raw_size)
			return -3;
	} else {
		return -1;
	}

	crc = inic_crc32(out, raw_size);
	if (crc != raw_crc)
		return -4;

	if (info) {
		info->entry = entry;
		info->load_addr = load_addr;
		info->raw_size = raw_size;
		info->comp_size = comp_size;
		info->comp_type = comp_type;
		info->raw_crc32 = raw_crc;
	}
	return 0;
}
