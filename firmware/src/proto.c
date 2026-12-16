/* SPDX-License-Identifier: GPL-2.0 */
#include "proto.h"
#include "util.h"

#define HDR_SIZE 20u

static inic_u8 tx_buf[HDR_SIZE + INIC_MAX_PAYLOAD];

void inic_proto_init(struct inic_proto *p, const char *name,
		     int (*send)(void *ctx, const inic_u8 *data, inic_u32 len),
		     void *send_ctx)
{
	inic_u32 i;

	inic_memset(p, 0, sizeof(*p));
	p->send = send;
	p->send_ctx = send_ctx;
	p->features = INIC_FEAT_LOG | INIC_FEAT_MEM;
	for (i = 0; i < sizeof(p->name) - 1 && name && name[i]; i++)
		p->name[i] = name[i];
}

int inic_proto_send(struct inic_proto *p, inic_u8 type, inic_u16 flags,
		    inic_u32 seq, const void *payload, inic_u32 len)
{
	inic_u8 *h = tx_buf;
	const inic_u8 *src = (const inic_u8 *)payload;
	inic_u32 i;

	if (!p || !p->send || len > INIC_MAX_PAYLOAD)
		return -1;

	inic_put_le32(h + 0, INIC_FRAME_MAGIC);
	h[4] = INIC_PROTO_VERSION;
	h[5] = type;
	inic_put_le16(h + 6, flags);
	inic_put_le32(h + 8, seq);
	inic_put_le32(h + 12, len);
	inic_put_le32(h + 16, inic_crc32(src, len));
	for (i = 0; i < len; i++)
		h[HDR_SIZE + i] = src[i];

	return p->send(p->send_ctx, h, HDR_SIZE + len);
}

int inic_proto_log(struct inic_proto *p, const char *text)
{
	inic_u32 len;

	if (!text)
		return -1;
	len = inic_strlen(text);
	if (len > INIC_MAX_PAYLOAD)
		len = INIC_MAX_PAYLOAD;
	return inic_proto_send(p, INIC_MSG_LOG, INIC_F_RSP, 0, text, len);
}

int inic_proto_handle(struct inic_proto *p, const inic_u8 *frame, inic_u32 len)
{
	/* Statically allocated response payload, no big stack usage. */
	static inic_u8 payload[INIC_MAX_PAYLOAD];
	inic_u32 magic, plen, seq, crc;
	inic_u16 flags;
	inic_u8 version, type;
	const inic_u8 *pay;

	if (!p || !frame || len < HDR_SIZE)
		return -1;

	magic = inic_get_le32(frame + 0);
	version = frame[4];
	type = frame[5];
	flags = inic_get_le16(frame + 6);
	seq = inic_get_le32(frame + 8);
	plen = inic_get_le32(frame + 12);
	crc = inic_get_le32(frame + 16);
	pay = frame + HDR_SIZE;

	if (magic != INIC_FRAME_MAGIC || version != INIC_PROTO_VERSION)
		return -1;
	if (plen > len - HDR_SIZE || plen > INIC_MAX_PAYLOAD)
		return -1;
	if (inic_crc32(pay, plen) != crc)
		return -1;
	if (!(flags & INIC_F_REQ))
		return 0;

	switch (type) {
	case INIC_MSG_HELLO: {
		inic_u32 i;

		for (i = 0; i < 16; i++)
			payload[i] = (inic_u8)p->name[i];
		inic_put_le32(payload + 16, INIC_PROTO_VERSION);
		inic_put_le32(payload + 20, p->features);
		return inic_proto_send(p, INIC_MSG_HELLO, INIC_F_RSP,
				       seq, payload, 24);
	}
	case INIC_MSG_PING:
		return inic_proto_send(p, INIC_MSG_PONG, INIC_F_RSP,
				       seq, pay, plen);
	case INIC_MSG_MEM_READ:
	case INIC_MSG_MEM_WRITE:
	default:
		return inic_proto_send(p, type, INIC_F_RSP | INIC_F_ERR,
				       seq, (const void *)0, 0);
	}
}
