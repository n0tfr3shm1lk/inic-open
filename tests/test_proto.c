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

static unsigned char fake_mem[256];

static int fake_mem_read(inic_u32 addr, void *dst, inic_u32 len)
{
	if (addr > sizeof(fake_mem) || len > sizeof(fake_mem) - addr)
		return -1;
	memcpy(dst, fake_mem + addr, len);
	return 0;
}

static int fake_mem_write(inic_u32 addr, const void *src, inic_u32 len)
{
	if (addr > sizeof(fake_mem) || len > sizeof(fake_mem) - addr)
		return -1;
	memcpy(fake_mem + addr, src, len);
	return 0;
}

static unsigned char fake_eeprom[INIC_WIFI_EEPROM_SIZE];
static int fake_eeprom_len;

static int fake_eeprom_set(const unsigned char *data, unsigned int len)
{
	if (len != INIC_WIFI_EEPROM_SIZE)
		return -1;
	memcpy(fake_eeprom, data, len);
	fake_eeprom_len = (int)len;
	return 0;
}

static void fake_wifi_info(struct inic_wifi_info *info)
{
	memset(info, 0, sizeof(*info));
	info->chipset = 0x3883;
	info->revision = 0x0211;
	info->mac_csr0 = 0x38830211;
	info->mac_sys_ctrl = 0x00000005;
	info->mac[0] = 0x00;
	info->mac[1] = 0xe0;
	info->mac[2] = 0x92;
	info->mac[3] = 0x00;
	info->mac[4] = 0x01;
	info->mac[5] = 0x40;
	info->eeprom_loaded = 1;
	info->bbp_version = 0x30;
	info->rf_type = INIC_WIFI_RF_RT3883;
	info->rfcsr0 = 0xe0;
	info->rfcsr1 = 0x03;
	info->init_status = 0;
	info->mac_status = 0x00000000;
	info->channel = 6;
	info->rfcsr8 = 0xf3;
	info->rfcsr9 = 0x07;
	info->bbp66 = 0x30;
}

static int fake_set_channel_rc;

static int fake_wifi_set_channel(int channel)
{
	return fake_set_channel_rc;
}

static int fake_wifi_init_rc;

static int fake_wifi_init(void)
{
	return fake_wifi_init_rc;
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
	    (INIC_FEAT_LOG | INIC_FEAT_MEM | INIC_FEAT_IMG_LOAD |
	     INIC_FEAT_WIFI))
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

	/* WIFI_INFO with hardware callback. */
	proto.wifi_info = fake_wifi_info;
	len = make_req(req, INIC_MSG_WIFI_INFO, INIC_F_REQ, 105, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    last_tx_len != 20 + sizeof(struct inic_wifi_info) ||
	    last_tx[5] != INIC_MSG_WIFI_INFO ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    inic_get_le32(last_tx + 20) != 0x3883 ||
	    inic_get_le32(last_tx + 24) != 0x0211 ||
	    inic_get_le32(last_tx + 28) != 0x38830211 ||
	    inic_get_le32(last_tx + 32) != 0x00000005 ||
	    last_tx[36] != 0x00 || last_tx[37] != 0xe0 ||
	    last_tx[38] != 0x92 || last_tx[39] != 0x00 ||
	    last_tx[40] != 0x01 || last_tx[41] != 0x40 ||
	    inic_get_le32(last_tx + 44) != 1 ||
	    inic_get_le32(last_tx + 48) != 0x30 ||
	    inic_get_le32(last_tx + 52) != INIC_WIFI_RF_RT3883 ||
	    inic_get_le32(last_tx + 56) != 0xe0 ||
	    inic_get_le32(last_tx + 60) != 0x03 ||
	    inic_get_le32(last_tx + 64) != 0 ||
	    inic_get_le32(last_tx + 68) != 0 ||
	    inic_get_le32(last_tx + 72) != 6 ||
	    inic_get_le32(last_tx + 76) != 0xf3 ||
	    inic_get_le32(last_tx + 80) != 0x07 ||
	    inic_get_le32(last_tx + 84) != 0x30)
		return 23;
	/* WIFI_INFO without callback must return ERR. */
	proto.wifi_info = NULL;
	len = make_req(req, INIC_MSG_WIFI_INFO, INIC_F_REQ, 106, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 24;
	/* WIFI_INIT success and failure. */
	proto.wifi_info = fake_wifi_info;
	proto.wifi_init = fake_wifi_init;
	fake_wifi_init_rc = 0;
	len = make_req(req, INIC_MSG_WIFI_INIT, INIC_F_REQ, 113, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    last_tx_len != 20 + sizeof(struct inic_wifi_info) ||
	    last_tx[5] != INIC_MSG_WIFI_INIT ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    inic_get_le32(last_tx + 20) != 0x3883 ||
	    inic_get_le32(last_tx + 52) != INIC_WIFI_RF_RT3883)
		return 31;
	fake_wifi_init_rc = -5;
	len = make_req(req, INIC_MSG_WIFI_INIT, INIC_F_REQ, 114, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 32;
	proto.wifi_init = NULL;
	len = make_req(req, INIC_MSG_WIFI_INIT, INIC_F_REQ, 115, NULL, 0);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 33;
	/* WIFI_CHANNEL success and failure. */
	proto.wifi_set_channel = fake_wifi_set_channel;
	fake_set_channel_rc = 0;
	inic_put_le32(req2, 6);
	len = make_req(req, INIC_MSG_WIFI_CHANNEL, INIC_F_REQ, 116, req2, 4);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    last_tx_len != 20 + sizeof(struct inic_wifi_channel_rsp) ||
	    last_tx[5] != INIC_MSG_WIFI_CHANNEL ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    inic_get_le32(last_tx + 20) != 0 ||
	    inic_get_le32(last_tx + 24) != 6 ||
	    inic_get_le32(last_tx + 28) != 0xf3 ||
	    inic_get_le32(last_tx + 32) != 0x07 ||
	    inic_get_le32(last_tx + 36) != 0x03 ||
	    inic_get_le32(last_tx + 40) != 0x30)
		return 34;
	inic_put_le32(req2, 200);
	fake_set_channel_rc = -2;
	len = make_req(req, INIC_MSG_WIFI_CHANNEL, INIC_F_REQ, 117, req2, 4);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR) ||
	    inic_get_le32(last_tx + 20) != (unsigned int)-2)
		return 35;
	proto.wifi_set_channel = NULL;
	len = make_req(req, INIC_MSG_WIFI_CHANNEL, INIC_F_REQ, 118, req2, 4);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 36;

	/* MEM_WRITE / MEM_READ through callbacks. */
	proto.mem_read = fake_mem_read;
	proto.mem_write = fake_mem_write;
	inic_put_le32(req2 + 0, 0x10);
	inic_put_le32(req2 + 4, 4);
	memcpy(req2 + 8, "ABCD", 4);
	len = make_req(req, INIC_MSG_MEM_WRITE, INIC_F_REQ, 107, req2, 12);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    last_tx_len != 20 ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    memcmp(fake_mem + 0x10, "ABCD", 4) != 0)
		return 25;
	inic_put_le32(req2 + 0, 0x10);
	inic_put_le32(req2 + 4, 4);
	len = make_req(req, INIC_MSG_MEM_READ, INIC_F_REQ, 108, req2, 8);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    last_tx_len != 24 ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    memcmp(last_tx + 20, "ABCD", 4) != 0)
		return 26;
	inic_put_le32(req2 + 0, 0xF0);
	inic_put_le32(req2 + 4, 0x20);
	len = make_req(req, INIC_MSG_MEM_READ, INIC_F_REQ, 109, req2, 8);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 27;
	inic_put_le32(req2 + 0, 0x10);
	inic_put_le32(req2 + 4, 0);
	len = make_req(req, INIC_MSG_MEM_READ, INIC_F_REQ, 110, req2, 8);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 28;

	/* EEPROM upload. */
	proto.eeprom_set = fake_eeprom_set;
	for (unsigned int i = 0; i < INIC_WIFI_EEPROM_SIZE; i++)
		req2[i] = (unsigned char)(i * 3 + 1);
	len = make_req(req, INIC_MSG_EEPROM, INIC_F_REQ, 111, req2,
		       INIC_WIFI_EEPROM_SIZE);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    last_tx_len != 20 ||
	    inic_get_le16(last_tx + 6) != INIC_F_RSP ||
	    fake_eeprom_len != (int)INIC_WIFI_EEPROM_SIZE ||
	    memcmp(fake_eeprom, req2, INIC_WIFI_EEPROM_SIZE) != 0)
		return 29;
	len = make_req(req, INIC_MSG_EEPROM, INIC_F_REQ, 112, req2, 16);
	if (inic_proto_handle(&proto, req, len) != 0 ||
	    !(inic_get_le16(last_tx + 6) & INIC_F_ERR))
		return 30;

	printf("test_proto: ok\n");
	return 0;
}
