/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>

#include "proto.h"

static unsigned char last_tx[2048];
static unsigned int last_tx_len;

static int fake_send(void *ctx, const inic_u8 *data, inic_u32 len)
{
	(void)ctx;
	if (len > sizeof(last_tx))
		return -1;
	memcpy(last_tx, data, len);
	last_tx_len = len;
	return 0;
}

static unsigned int make_req(unsigned char *buf, unsigned char type,
			     unsigned int flags, unsigned int seq,
			     const void *payload, unsigned int len)
{
	memcpy(payload ? buf + 20 : buf + 20, payload, len);
	inic_put_le32(buf + 0, INIC_FRAME_MAGIC);
	buf[4] = INIC_PROTO_VERSION;
	buf[5] = type;
	inic_put_le16(buf + 6, flags);
	inic_put_le32(buf + 8, seq);
	inic_put_le32(buf + 12, len);
	inic_put_le32(buf + 16, inic_crc32((const unsigned char *)payload, len));
	return 20 + len;
}

int main(void)
{
	struct inic_proto proto;
	unsigned char req[1600];
	unsigned int len;
	unsigned int seq;

	inic_proto_init(&proto, "test-fw", fake_send, NULL);

	/* HELLO */
	len = make_req(req, INIC_MSG_HELLO, INIC_F_REQ, 42, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0)
		return 1;
	if (last_tx_len != 20 + 24)
		return 2;
	if (inic_get_le32(last_tx) != INIC_FRAME_MAGIC ||
	    last_tx[4] != INIC_PROTO_VERSION ||
	    last_tx[5] != INIC_MSG_HELLO ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    inic_get_le32(last_tx + 8) != 42 ||
	    inic_get_le32(last_tx + 12) != 24)
		return 3;
	if (memcmp(last_tx + 20, "test-fw", 7) != 0)
		return 4;
	if (inic_get_le32(last_tx + 36) != INIC_PROTO_VERSION)
		return 5;
	if (inic_get_le32(last_tx + 40) !=
	    (INIC_FEAT_LOG | INIC_FEAT_MEM | INIC_FEAT_IMG_LOAD))
		return 6;
	if (inic_crc32(last_tx + 20, 24) != inic_get_le32(last_tx + 16))
		return 7;

	/* PING */
	seq = 0x11223344;
	len = make_req(req, INIC_MSG_PING, INIC_F_REQ, seq, "hello", 5);
	if (inic_proto_handle(&proto, req, len) != 0)
		return 8;
	if (last_tx_len != 20 + 5)
		return 9;
	if (last_tx[5] != INIC_MSG_PONG ||
	    inic_get_le32(last_tx + 8) != seq ||
	    memcmp(last_tx + 20, "hello", 5) != 0)
		return 10;

	/* Bad CRC must be ignored. */
	last_tx_len = 0;
	len = make_req(req, INIC_MSG_PING, INIC_F_REQ, 1, "x", 1);
	req[16] ^= 0xFF;
	if (inic_proto_handle(&proto, req, len) == 0 || last_tx_len != 0)
		return 11;

	/* LOG frame from firmware. */
	last_tx_len = 0;
	if (inic_proto_log(&proto, "debug line") != 0)
		return 12;
	if (last_tx_len != 20 + 10 || last_tx[5] != INIC_MSG_LOG ||
	    memcmp(last_tx + 20, "debug line", 10) != 0)
		return 13;

	/* Image loading: build a raw INICIMG1 placed at 0x80200000. */
	unsigned char *mem = mmap((void *)0x80200000UL, 0x10000,
				 PROT_READ | PROT_WRITE,
				 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
				 -1, 0);
	if (mem == MAP_FAILED) {
		perror("mmap");
		return 14;
	}
	unsigned char img[40 + 0x200];
	unsigned char raw[0x200];
	for (unsigned int i = 0; i < sizeof(raw); i++)
		raw[i] = (unsigned char)(i * 7 + 3);
	memset(img, 0, sizeof(img));
	memcpy(img, "INICIMG1", 8);
	inic_put_le32(img + 8, 1);
	inic_put_le32(img + 12, 0x80200100);
	inic_put_le32(img + 16, 0x80200000);
	inic_put_le32(img + 20, sizeof(raw));
	inic_put_le32(img + 24, sizeof(raw));
	inic_put_le32(img + 28, 0);
	inic_put_le32(img + 32, inic_crc32(raw, sizeof(raw)));
	inic_put_le32(img + 36, inic_crc32(img, 36));
	memcpy(img + 40, raw, sizeof(raw));

	unsigned char req2[1200];
	unsigned int imglen = sizeof(img);
	/* IMG_START */
	inic_put_le32(req2, imglen);
	len = make_req(req, INIC_MSG_IMG_START, INIC_F_REQ, 100, req2, 4);
	if (inic_proto_handle(&proto, req, len) != 0 || last_tx_len != 32 ||
	    last_tx[5] != INIC_MSG_IMG_START ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    inic_get_le32(last_tx + 20) != imglen ||
	    inic_get_le32(last_tx + 24) != INIC_IMG_STAGE_MAX ||
	    inic_get_le32(last_tx + 28) != 0)
		return 15;
	/* IMG_DATA */
	for (unsigned int i = 0; i < 8; i++)
		last_tx[i] = 0;
	inic_put_le32(req2, 0);
	inic_put_le32(req2 + 4, imglen);
	memcpy(req2 + 8, img, imglen);
	len = make_req(req, INIC_MSG_IMG_DATA, INIC_F_REQ, 101, req2, 8 + imglen);
	if (inic_proto_handle(&proto, req, len) != 0 || last_tx_len != 32 ||
	    last_tx[5] != INIC_MSG_IMG_DATA ||
	    inic_get_le32(last_tx + 20) != 0 ||
	    inic_get_le32(last_tx + 24) != imglen ||
	    inic_get_le32(last_tx + 28) != 0)
		return 16;
	if (proto.jump_entry != 0)
		return 17;
	/* IMG_END */
	len = make_req(req, INIC_MSG_IMG_END, INIC_F_REQ, 102, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 || last_tx_len != 40 ||
	    last_tx[5] != INIC_MSG_IMG_END ||
	    inic_get_le32(last_tx + 20) != 0 ||
	    inic_get_le32(last_tx + 24) != 0x80200100 ||
	    inic_get_le32(last_tx + 28) != 0x80200000 ||
	    inic_get_le32(last_tx + 32) != sizeof(raw) ||
	    inic_get_le32(last_tx + 36) != inic_crc32(raw, sizeof(raw)))
		return 18;
	if (proto.jump_entry != 0x80200100)
		return 19;
	if (memcmp(mem, raw, sizeof(raw)) != 0)
		return 20;
	/* IMG_START with zero length must fail and set ERR. */
	inic_put_le32(req2, 0);
	len = make_req(req, INIC_MSG_IMG_START, INIC_F_REQ, 103, req2, 4);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR) ||
	    inic_get_le32(last_tx + 28) == 0)
		return 21;
	/* IMG_END without START must fail. */
	len = make_req(req, INIC_MSG_IMG_END, INIC_F_REQ, 104, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 22;
	munmap(mem, 0x10000);

	printf("test_proto: ok\n");
	return 0;
}
