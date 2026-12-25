/* SPDX-License-Identifier: GPL-2.0 */
#include "proto.h"
#include "util.h"
#include "inic_image.h"

#define HDR_SIZE 20u
#define IMG_HDR_SIZE 40u

static inic_u8 tx_buf[HDR_SIZE + INIC_MAX_PAYLOAD];
static inic_u8 img_stage[INIC_IMG_STAGE_MAX];

void inic_proto_init(struct inic_proto *p, const char *name,
		     int (*send)(void *ctx, const inic_u8 *data, inic_u32 len),
		     void *send_ctx)
{
	inic_u32 i;

	inic_memset(p, 0, sizeof(*p));
	p->send = send;
	p->send_ctx = send_ctx;
	p->features = INIC_FEAT_LOG | INIC_FEAT_MEM | INIC_FEAT_IMG_LOAD |
		INIC_FEAT_WIFI;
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

static int img_send_rsp(struct inic_proto *p, inic_u8 type, inic_s32 status,
			inic_u32 seq, const inic_u8 *payload, inic_u32 len)
{
	inic_u16 flags = INIC_F_RSP;

	if (status)
		flags |= INIC_F_ERR;
	return inic_proto_send(p, type, flags, seq, payload, len);
}

static int img_handle_start(struct inic_proto *p, inic_u32 seq,
			    const inic_u8 *pay, inic_u32 plen)
{
	inic_u8 rsp[12];
	inic_u32 total = 0;
	inic_s32 status = 0;

	if (plen < 4) {
		status = -1;
	} else {
		total = inic_get_le32(pay);
		if (total == 0 || total > INIC_IMG_STAGE_MAX)
			status = -2;
	}
	if (!status) {
		p->img_active = 1;
		p->img_total = total;
		p->img_recv = 0;
	} else {
		p->img_active = 0;
	}

	inic_put_le32(rsp + 0, total);
	inic_put_le32(rsp + 4, INIC_IMG_STAGE_MAX);
	inic_put_le32(rsp + 8, (inic_u32)status);
	return img_send_rsp(p, INIC_MSG_IMG_START, status, seq, rsp, 12);
}

static int img_handle_data(struct inic_proto *p, inic_u32 seq,
			   const inic_u8 *pay, inic_u32 plen)
{
	inic_u8 rsp[12];
	inic_u32 offset = 0, clen = 0;
	inic_s32 status = 0;

	if (plen < 8) {
		status = -1;
	} else {
		offset = inic_get_le32(pay + 0);
		clen = inic_get_le32(pay + 4);
		if (clen != plen - 8)
			status = -2;
		else if (!p->img_active)
			status = -3;
		else if (offset > p->img_total || clen > p->img_total - offset)
			status = -4;
		else if (offset > p->img_recv)
			status = -5;
		else {
			inic_memcpy(img_stage + offset, pay + 8, clen);
			if (offset + clen > p->img_recv)
				p->img_recv = offset + clen;
		}
	}

	inic_put_le32(rsp + 0, offset);
	inic_put_le32(rsp + 4, clen);
	inic_put_le32(rsp + 8, (inic_u32)status);
	return img_send_rsp(p, INIC_MSG_IMG_DATA, status, seq, rsp, 12);
}

static int img_handle_end(struct inic_proto *p, inic_u32 seq)
{
	inic_u8 rsp[20];
	inic_s32 status = 0;
	inic_u32 entry = 0, load_addr = 0, raw_size = 0, raw_crc = 0;
	struct inic_image_info info;

	if (!p->img_active || p->img_total < IMG_HDR_SIZE ||
	    p->img_recv != p->img_total) {
		status = -1;
	} else if (inic_memcmp(img_stage, INIC_IMAGE_MAGIC, 8) != 0) {
		status = -2;
	} else {
		entry = inic_get_le32(img_stage + 12);
		load_addr = inic_get_le32(img_stage + 16);
		raw_size = inic_get_le32(img_stage + 20);
		raw_crc = inic_get_le32(img_stage + 32);

		if (inic_get_le32(img_stage + 8) != INIC_IMAGE_VERSION) {
			status = -3;
		} else if (raw_size == 0 ||
			   load_addr < INIC_IMG_LOAD_MIN ||
			   load_addr >= INIC_IMG_LOAD_MAX ||
			   raw_size > INIC_IMG_LOAD_MAX - load_addr) {
			status = -4;
		} else if (entry < load_addr ||
			   entry >= load_addr + raw_size) {
			status = -5;
		} else if (inic_image_unpack(img_stage, p->img_total,
					     (void *)(uintptr_t)load_addr,
					     INIC_IMG_LOAD_MAX - load_addr,
					     &info) != 0) {
			status = -6;
		} else {
			entry = info.entry;
			load_addr = info.load_addr;
			raw_size = info.raw_size;
			raw_crc = info.raw_crc32;
		}
	}
	p->img_active = 0;
	if (!status)
		p->jump_entry = entry;

	inic_put_le32(rsp + 0, (inic_u32)status);
	inic_put_le32(rsp + 4, entry);
	inic_put_le32(rsp + 8, load_addr);
	inic_put_le32(rsp + 12, raw_size);
	inic_put_le32(rsp + 16, raw_crc);
	return img_send_rsp(p, INIC_MSG_IMG_END, status, seq, rsp, 20);
}

/* Radio number from an AP_* payload word; -1 for auto, -2 for a bad value. */
static int ap_radio(inic_u32 v)
{
	if (v == INIC_AP_RADIO_AUTO)
		return -1;
	if (v > 1)
		return -2;
	return (int)v;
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
	case INIC_MSG_IMG_START:
		return img_handle_start(p, seq, pay, plen);
	case INIC_MSG_IMG_DATA:
		return img_handle_data(p, seq, pay, plen);
	case INIC_MSG_IMG_END:
		return img_handle_end(p, seq);
	case INIC_MSG_MEM_READ: {
		inic_u32 addr, rlen;
		int rc;

		if (plen < 8 || !p->mem_read)
			goto err;
		addr = inic_get_le32(pay + 0);
		rlen = inic_get_le32(pay + 4);
		if (rlen == 0 || rlen > INIC_MAX_PAYLOAD)
			goto err;
		rc = p->mem_read(addr, payload, rlen);
		if (rc)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq, payload, rlen);
	}
	case INIC_MSG_MEM_WRITE: {
		inic_u32 addr, wlen;
		int rc;

		if (plen < 8 || !p->mem_write)
			goto err;
		addr = inic_get_le32(pay + 0);
		wlen = inic_get_le32(pay + 4);
		if (wlen != plen - 8)
			goto err;
		rc = p->mem_write(addr, pay + 8, wlen);
		if (rc)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq,
				       (const void *)0, 0);
	}
	case INIC_MSG_EEPROM:
		if (plen == INIC_WIFI_EEPROM_SIZE && p->eeprom_set) {
			if (p->eeprom_set(pay, plen) != 0)
				goto err;
		} else if (plen == INIC_WIFI_EEPROM_SIZE + 4u &&
			   inic_get_le32(pay) == 1u && p->eeprom2_set) {
			if (p->eeprom2_set(pay + 4, INIC_WIFI_EEPROM_SIZE) != 0)
				goto err;
		} else {
			goto err;
		}
		return inic_proto_send(p, type, INIC_F_RSP, seq,
				       (const void *)0, 0);
	case INIC_MSG_WIFI_INIT: {
		struct inic_wifi_info info;
		const inic_u8 *raw = (const inic_u8 *)&info;
		inic_s32 status;
		inic_u32 i;
		int radio = (plen >= 4u) ? (int)inic_get_le32(pay) : 0;

		if (radio == 1) {
			if (!p->wifi2_init || !p->wifi2_info)
				goto err;
			status = p->wifi2_init();
			p->wifi2_info(&info);
		} else {
			if (!p->wifi_init || !p->wifi_info)
				goto err;
			status = p->wifi_init();
			p->wifi_info(&info);
		}
		for (i = 0; i < sizeof(info); i++)
			payload[i] = raw[i];
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, payload, sizeof(info));
	}
	case INIC_MSG_WIFI_INFO: {
		struct inic_wifi_info info;
		const inic_u8 *raw = (const inic_u8 *)&info;
		inic_u32 i;
		int radio = (plen >= 4u) ? (int)inic_get_le32(pay) : 0;

		if (radio == 1) {
			if (!p->wifi2_info)
				goto err;
			p->wifi2_info(&info);
		} else {
			if (!p->wifi_info)
				goto err;
			p->wifi_info(&info);
		}
		for (i = 0; i < sizeof(info); i++)
			payload[i] = raw[i];
		return inic_proto_send(p, type, INIC_F_RSP, seq, payload,
				       sizeof(info));
	}
	case INIC_MSG_WIFI_CHANNEL: {
		struct inic_wifi_channel_rsp rsp;
		inic_u32 channel, width = INIC_WIFI_WIDTH_20;
		inic_s32 status;
		int radio;

		if (plen < sizeof(struct inic_wifi_channel_req))
			goto err;
		channel = inic_get_le32(pay);
		radio = (plen >= 8u) ? (int)inic_get_le32(pay + 4) : 0;
		if (plen >= 12u)
			width = inic_get_le32(pay + 8);
		if (radio == 1) {
			if (!p->wifi2_set_channel)
				goto err;
			status = p->wifi2_set_channel((int)channel, (int)width);
		} else {
			if (!p->wifi_set_channel)
				goto err;
			status = p->wifi_set_channel((int)channel, (int)width);
		}
		inic_memset(&rsp, 0, sizeof(rsp));
		rsp.status = status;
		rsp.channel = channel;
		if (!status && ((radio == 1 && p->wifi2_info) ||
				(radio == 0 && p->wifi_info))) {
			struct inic_wifi_info info;

			if (radio == 1)
				p->wifi2_info(&info);
			else
				p->wifi_info(&info);
			rsp.channel = info.channel;
			rsp.rfcsr8 = info.rfcsr8;
			rsp.rfcsr9 = info.rfcsr9;
			rsp.rfcsr1 = info.rfcsr1;
			rsp.bbp66 = info.bbp66;
			rsp.rfcsr3 = info.rfcsr3;
			rsp.rfcsr6 = info.rfcsr6;
			rsp.rfcsr17 = info.rfcsr17;
			rsp.rfcsr33 = info.rfcsr33;
			rsp.rfcsr36 = info.rfcsr36;
			rsp.rfcsr57 = info.rfcsr57;
			rsp.bbp3 = info.bbp3;
			rsp.bbp4 = info.bbp4;
			rsp.bbp49 = info.bbp49;
			rsp.bbp70 = info.bbp70;
			rsp.bbp105 = info.bbp105;
			rsp.tx_band_cfg = info.tx_band_cfg;
			rsp.tx_pin_cfg = info.tx_pin_cfg;
			rsp.mac_sys_ctrl = info.mac_sys_ctrl;
		}
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, (const inic_u8 *)&rsp, sizeof(rsp));
	}
	case INIC_MSG_FW53: {
		if (plen < 4u || !p->fw53_set ||
		    p->fw53_set(inic_get_le32(pay), pay + 4, plen - 4) != 0)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq,
				       (const void *)0, 0);
	}
	case INIC_MSG_WIFI_TX: {
		struct inic_wifi_tx_req req;
		struct inic_wifi_tx_rsp rsp;
		inic_s32 status;
		inic_u32 rate, flags;

		if (plen < sizeof(struct inic_wifi_tx_req) + 10 ||
		    !p->wifi_tx)
			goto err;
		rate = inic_get_le32(pay + 0);
		flags = inic_get_le32(pay + 4);
		req.rate = rate;
		req.flags = flags;
		inic_memset(&rsp, 0, sizeof(rsp));
		status = p->wifi_tx(&req, pay + 8, plen - 8, &rsp);
		if (!status) {
			status = rsp.status;
			rsp.status = status;
		} else {
			rsp.status = status;
		}
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, (const inic_u8 *)&rsp, sizeof(rsp));
	}
	case INIC_MSG_WIFI_RX: {
		struct inic_wifi_rx_rsp rsp;
		inic_s32 status;
		inic_u32 flen;

		if (!p->wifi_rx)
			goto err;
		status = p->wifi_rx(&rsp, payload + sizeof(rsp),
				    INIC_MAX_PAYLOAD - sizeof(rsp));
		if (status) {
			inic_memset(&rsp, 0, sizeof(rsp));
			rsp.status = status;
			return inic_proto_send(p, type, INIC_F_RSP | INIC_F_ERR,
					       seq, (const inic_u8 *)&rsp,
					       sizeof(rsp));
		}
		inic_memcpy(payload, &rsp, sizeof(rsp));
		flen = 0;
		if (!rsp.status)
			flen = rsp.len;
		if (flen > INIC_MAX_PAYLOAD - sizeof(rsp))
			flen = INIC_MAX_PAYLOAD - sizeof(rsp);
		return inic_proto_send(p, type,
				       INIC_F_RSP | (rsp.status ? INIC_F_ERR : 0),
				       seq, payload, sizeof(rsp) + flen);
	}
	case INIC_MSG_AP_START: {
		struct inic_ap_start_rsp rsp;
		inic_u8 bssid[6];
		const inic_u8 *pass = 0;
		inic_u32 channel, bint, aflags, slen, bint_out = 0;
		inic_u32 pass_len = 0, rekey_sec = 0;
		inic_s32 status;
		int radio = -1;

		if (plen < 4u + 12u + INIC_AP_MAX_SSID || !p->ap_start)
			goto err;
		channel = inic_get_le32(pay + 0);
		bint = inic_get_le32(pay + 4);
		aflags = inic_get_le32(pay + 8);
		slen = inic_get_le32(pay + 12);
		if (plen >= 52u)
			radio = ap_radio(inic_get_le32(pay + 16u +
						       INIC_AP_MAX_SSID));
		if (plen >= 56u) {
			pass_len = inic_get_le32(pay + 52u);
			pass = pay + 56u;
			if (pass_len > INIC_AP_PASS_MAX ||
			    (pass_len && plen < 56u + pass_len))
				pass_len = 0xffffffffu;
		}
		if (plen >= 124u)
			rekey_sec = inic_get_le32(pay + 120u);
		inic_memset(bssid, 0, sizeof(bssid));
		if (slen == 0 || slen > INIC_AP_MAX_SSID || radio == -2 ||
		    pass_len == 0xffffffffu ||
		    ((aflags & INIC_AP_F_PMK) ?
		     (pass_len != 32 || (aflags & INIC_AP_F_WPA3)) :
		     (pass_len && pass_len < 8)))
			status = -2;
		else
			status = p->ap_start(radio, channel, bint, aflags,
					     pay + 16, slen,
					     pass_len ? pass : 0, pass_len,
					     rekey_sec, bssid, &bint_out);
		inic_memset(&rsp, 0, sizeof(rsp));
		rsp.status = status;
		rsp.channel = channel;
		if (!status) {
			inic_memcpy(rsp.bssid, bssid, 6);
			rsp.beacon_int = bint_out;
		}
		inic_memcpy(payload, &rsp, sizeof(rsp));
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, payload, sizeof(rsp));
	}
	case INIC_MSG_AP_STOP: {
		int radio = -1;

		if (!p->ap_stop)
			goto err;
		if (plen >= 4) {
			radio = ap_radio(inic_get_le32(pay));
			if (radio == -2)
				goto err;
		}
		if (p->ap_stop(radio) != 0)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq,
				       (const void *)0, 0);
	}
	case INIC_MSG_AP_STATUS: {
		inic_u32 n;
		int radio = -1;

		if (!p->ap_status)
			goto err;
		if (plen >= 4) {
			radio = ap_radio(inic_get_le32(pay));
			if (radio == -2)
				goto err;
		}
		n = p->ap_status(radio, payload, INIC_MAX_PAYLOAD);
		if (!n)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq, payload, n);
	}
	case INIC_MSG_AP_DATA: {
		inic_u8 rsp[4];
		inic_s32 status;
		int radio;

		if (!p->ap_tx_eth || plen < 4)
			goto err;
		radio = ap_radio(inic_get_le32(pay));
		if (radio == -2)
			goto err;
		status = p->ap_tx_eth(radio, pay + 4, plen - 4);
		inic_put_le32(rsp, (inic_u32)status);
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, rsp, sizeof(rsp));
	}
	case INIC_MSG_STA_START: {
		struct inic_sta_start_rsp rsp;
		inic_u8 bssid[6];
		const inic_u8 *pass = 0;
		inic_u32 channel, slen, pass_len = 0, sflags = 0;
		inic_s32 status;
		int radio = -1;

		if (plen < 8u + INIC_AP_MAX_SSID || !p->sta_start)
			goto err;
		channel = inic_get_le32(pay + 0);
		slen = inic_get_le32(pay + 4);
		if (plen >= 44u)
			radio = ap_radio(inic_get_le32(pay + 8u +
						       INIC_AP_MAX_SSID));
		if (plen >= 48u) {
			pass_len = inic_get_le32(pay + 44);
			pass = pay + 48;
			if (pass_len > INIC_STA_PASS_MAX ||
			    (pass_len && plen < 48u + pass_len))
				pass_len = 0xffffffffu;
		}
		if (plen >= 116u)
			sflags = inic_get_le32(pay + 112);
		inic_memset(bssid, 0, sizeof(bssid));
		if (slen == 0 || slen > INIC_AP_MAX_SSID || radio == -2 ||
		    pass_len == 0xffffffffu || (sflags & ~INIC_STA_F_PMK) ||
		    ((sflags & INIC_STA_F_PMK) ? (pass_len != 32) :
		     (pass_len && pass_len < 8)))
			status = -2;
		else
			status = p->sta_start(radio, channel, pay + 8, slen,
					       pass_len ? pass : 0, pass_len,
					       sflags, bssid);
		inic_memset(&rsp, 0, sizeof(rsp));
		rsp.status = status;
		rsp.channel = channel;
		if (!status)
			inic_memcpy(rsp.bssid, bssid, 6);
		inic_memcpy(payload, &rsp, sizeof(rsp));
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, payload, sizeof(rsp));
	}
	case INIC_MSG_STA_STOP: {
		int radio = -1;

		if (!p->sta_stop)
			goto err;
		if (plen >= 4) {
			radio = ap_radio(inic_get_le32(pay));
			if (radio == -2)
				goto err;
		}
		if (p->sta_stop(radio) != 0)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq,
				       (const void *)0, 0);
	}
	case INIC_MSG_STA_SCAN: {
		struct inic_scan_start_rsp rsp;
		const inic_u8 *ssid, *channels;
		inic_u32 radio, dwell_ms, slen, nch;
		inic_s32 status;

		if (plen < sizeof(struct inic_scan_start_req) || !p->scan_start)
			goto err;
		radio = inic_get_le32(pay + 0);
		dwell_ms = inic_get_le32(pay + 4);
		slen = inic_get_le32(pay + 8);
		nch = inic_get_le32(pay + 12);
		ssid = pay + 16;
		channels = pay + 48;
		if (radio > 1 || slen > INIC_AP_MAX_SSID || nch == 0 ||
		    nch > INIC_SCAN_MAX_CH ||
		    dwell_ms > INIC_SCAN_DWELL_MAX_MS)
			status = -2;
		else
			status = p->scan_start((int)radio, dwell_ms,
					       slen ? ssid : 0, slen,
					       channels, nch);
		rsp.status = status;
		inic_memcpy(payload, &rsp, sizeof(rsp));
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, payload, sizeof(rsp));
	}
	case INIC_MSG_STA_SCAN_STOP: {
		inic_u32 radio;

		if (plen < 4u || !p->scan_stop)
			goto err;
		radio = inic_get_le32(pay);
		if (radio > 1 || p->scan_stop((int)radio) != 0)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq,
				       (const void *)0, 0);
	}
	case INIC_MSG_STA_STATUS: {
		inic_u32 n;
		int radio = -1;

		if (!p->sta_status)
			goto err;
		if (plen >= 4) {
			radio = ap_radio(inic_get_le32(pay));
			if (radio == -2)
				goto err;
		}
		n = p->sta_status(radio, payload, INIC_MAX_PAYLOAD);
		if (!n)
			goto err;
		return inic_proto_send(p, type, INIC_F_RSP, seq, payload, n);
	}
	case INIC_MSG_STA_DATA: {
		inic_u8 rsp[4];
		inic_s32 status;
		int radio;

		if (!p->sta_tx_eth || plen < 4)
			goto err;
		radio = ap_radio(inic_get_le32(pay));
		if (radio == -2)
			goto err;
		status = p->sta_tx_eth(radio, pay + 4, plen - 4);
		inic_put_le32(rsp, (inic_u32)status);
		return inic_proto_send(p, type,
				       INIC_F_RSP | (status ? INIC_F_ERR : 0),
				       seq, rsp, sizeof(rsp));
	}
	default:
		return inic_proto_send(p, type, INIC_F_RSP | INIC_F_ERR,
				       seq, (const void *)0, 0);
	}

err:
	return inic_proto_send(p, type, INIC_F_RSP | INIC_F_ERR, seq,
			       (const void *)0, 0);
}
