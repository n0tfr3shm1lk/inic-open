/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "inic_image.h"
#include "util.h"

static unsigned char *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	unsigned char *buf;
	long n;

	if (!f) {
		perror(path);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = malloc((size_t)n);
	if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
		fclose(f);
		free(buf);
		return NULL;
	}
	fclose(f);
	*len = (size_t)n;
	return buf;
}

int main(int argc, char **argv)
{
	unsigned char *raw, *img, *out;
	size_t raw_len, img_len;
	struct inic_image_info info;
	int rc;

	if (argc != 3) {
		fprintf(stderr, "usage: %s raw.bin image.img\n", argv[0]);
		return 2;
	}
	raw = read_file(argv[1], &raw_len);
	img = read_file(argv[2], &img_len);
	if (!raw || !img)
		return 1;
	out = malloc(raw_len + 16);
	if (!out)
		return 1;
	memset(out, 0xA5, raw_len + 16);

	rc = inic_image_unpack(img, (inic_u32)img_len, out, (inic_u32)(raw_len + 16), &info);
	if (rc != 0) {
		fprintf(stderr, "unpack failed: %d\n", rc);
		return 1;
	}
	if (inic_memcmp(out, raw, (inic_u32)raw_len) != 0) {
		fprintf(stderr, "unpacked data differs\n");
		return 1;
	}
	if (info.raw_size != raw_len || info.raw_crc32 != inic_crc32(raw, (inic_u32)raw_len)) {
		fprintf(stderr, "info mismatch\n");
		return 1;
	}

	/* Corrupted header must fail. */
	img[12] ^= 1;
	if (inic_image_unpack(img, (inic_u32)img_len, out, (inic_u32)raw_len, NULL) == 0) {
		fprintf(stderr, "corrupted header accepted\n");
		return 1;
	}
	img[12] ^= 1;

	/* Corrupted payload must fail decompression or CRC. */
	img[40] ^= 0xFF;
	if (inic_image_unpack(img, (inic_u32)img_len, out, (inic_u32)raw_len, NULL) == 0) {
		fprintf(stderr, "corrupted payload accepted\n");
		return 1;
	}

	free(raw);
	free(img);
	free(out);
	printf("test_image: ok (%zu bytes, comp=%u)\n", raw_len, info.comp_type);
	return 0;
}
