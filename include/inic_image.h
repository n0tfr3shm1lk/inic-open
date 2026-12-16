/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_IMAGE_H
#define INIC_IMAGE_H

#include "inic_types.h"
#include "inic_proto.h"

/*
 * Open iNIC firmware image format.
 *
 * The first stage (boot loader in the adapter) validates header CRC,
 * decompresses the payload to load_addr and jumps to entry.
 * compression:
 *   0 = raw payload
 *   1 = LZSS (window 4096, max match 18)
 */

#define INIC_IMAGE_MAGIC   "INICIMG1"
#define INIC_IMAGE_VERSION 1

enum inic_image_comp {
	INIC_IMAGE_COMP_RAW  = 0,
	INIC_IMAGE_COMP_LZSS = 1,
};

struct inic_image_hdr {
	inic_u8  magic[8];
	inic_u32 version;
	inic_u32 entry;
	inic_u32 load_addr;
	inic_u32 raw_size;
	inic_u32 comp_size;
	inic_u32 comp_type;
	inic_u32 raw_crc32;
	inic_u32 hdr_crc32;
} __packed;

struct inic_image_info {
	inic_u32 entry;
	inic_u32 load_addr;
	inic_u32 raw_size;
	inic_u32 comp_size;
	inic_u32 comp_type;
	inic_u32 raw_crc32;
};

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Decompress LZSS stream into dst.
 * Returns number of produced bytes, or a negative error code.
 */
int inic_lzss_decompress(const inic_u8 *src, inic_u32 src_len,
			 inic_u8 *dst, inic_u32 dst_len);

/*
 * Validate and unpack an image into dst.
 * Returns 0 on success, negative error code on failure.
 */
int inic_image_unpack(const void *image, inic_u32 image_len,
		      void *dst, inic_u32 dst_len,
		      struct inic_image_info *info);

#ifdef __cplusplus
}
#endif

#endif
