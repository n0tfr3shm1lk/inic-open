/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal open-system 802.11 station (see sta.h).
 *
 * The frame formats follow IEEE 802.11-2016 clauses 9 (frame formats) and
 * 11 (MLME: authentication, association). Nothing in this file touches
 * hardware registers.
 */
#include "sta.h"
#include "util.h"

/* Frame control: byte 0 = version(2) | type(2) | subtype(4). */
#define FC_TYPE_MGMT 0
#define FC_TYPE_DATA 2

#define ST_ASSOC_REQ   0
#define ST_ASSOC_RESP  1
#define ST_PROBE_REQ   4
#define ST_PROBE_RESP  5
#define ST_BEACON      8
#define ST_DISASSOC    10
#define ST_AUTH        11
#define ST_DEAUTH      12

#define MGMT_HDR_LEN 24u
#define LLC_SNAP_LEN 8u

#define EID_SSID      0
#define EID_RATES     1
#define EID_EXT_RATES 50

#define CAP_ESS 0x0001u
#define LISTEN_INTERVAL 10u

#define FC_FLAG_TODS   0x01u
#define FC_FLAG_FROMDS 0x02u
#define FC_FLAG_PROT   0x40u

/* Rates in units of 500 kbit/s; bit 7 marks a basic rate. */
static const inic_u8 rates_bg[] = { 0x82, 0x84, 0x8b, 0x96,
				    0x0c, 0x12, 0x18, 0x24 };
static const inic_u8 rates_bg_ext[] = { 0x30, 0x48, 0x60, 0x6c };
static const inic_u8 rates_a[] = { 0x8c, 0x12, 0x98, 0x24,
				   0xb0, 0x48, 0x60, 0x6c };
static const inic_u8 bcast_addr[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static inic_u8 tx_scratch[INIC_STA_FRAME_MAX];
static inic_u8 eth_scratch[INIC_AP_DATA_MAX];

static int is_group(const inic_u8 *a)
{
	return a[0] & 1;
}

static int mac_eq(const inic_u8 *a, const inic_u8 *b)
{
	return inic_memcmp(a, b, 6) == 0;
}

static inic_u32 mgmt_rate(const struct inic_sta *st)
{
	return st->band5 ? INIC_STA_TX_RATE_OFDM_6M : INIC_STA_TX_RATE_CCK_1M;
}

static inic_u8 *put_ie(inic_u8 *p, inic_u8 id, const inic_u8 *d, inic_u8 len)
{
	*p++ = id;
	*p++ = len;
	if (len)
		inic_memcpy(p, d, len);
	return p + len;
}

/* Find an element; returns its body or NULL. */
static const inic_u8 *find_ie(const inic_u8 *ie, inic_u32 len, inic_u8 id,
			      inic_u8 *ielen)
{
	while (len >= 2) {
		inic_u8 l = ie[1];

		if ((inic_u32)l + 2 > len)
			return (const inic_u8 *)0;
		if (ie[0] == id) {
			*ielen = l;
			return ie + 2;
		}
		ie += 2 + l;
		len -= 2 + l;
	}
	return (const inic_u8 *)0;
}

/* ---- frame builders -------------------------------------------------- */

/* Management header addressed to da, BSSID = st->bssid. */
static inic_u8 *put_mgmt_hdr(const struct inic_sta *st, inic_u8 *b,
			     inic_u8 subtype, const inic_u8 *da)
{
	b[0] = (inic_u8)(subtype << 4);
	b[1] = 0;
	b[2] = 0;
	b[3] = 0;
	inic_memcpy(b + 4, da, 6);
	inic_memcpy(b + 10, st->mac, 6);
	inic_memcpy(b + 16, st->bssid, 6);
	b[22] = 0;
	b[23] = 0;
	return b + MGMT_HDR_LEN;
}

static void put_rates(const struct inic_sta *st, inic_u8 **pp)
{
	inic_u8 *p = *pp;

	if (st->band5) {
		p = put_ie(p, EID_RATES, rates_a, sizeof(rates_a));
	} else {
		p = put_ie(p, EID_RATES, rates_bg, sizeof(rates_bg));
		p = put_ie(p, EID_EXT_RATES, rates_bg_ext,
			   sizeof(rates_bg_ext));
	}
	*pp = p;
}

static void sta_set_seq(struct inic_sta *st, inic_u8 *frame)
{
	st->seq = (inic_u16)((st->seq + 1) & 0x0fff);
	inic_put_le16(frame + 22, (inic_u16)(st->seq << 4));
}

static void sta_send(struct inic_sta *st, inic_u32 len, inic_u32 flags)
{
	sta_set_seq(st, tx_scratch);
	st->last_tx_us = st->now_us;
	if (!st->ops.tx || st->ops.tx(tx_scratch, len, mgmt_rate(st), flags)) {
		st->dropped++;
		return;
	}
}

static void send_probe(struct inic_sta *st)
{
	inic_u8 *p = put_mgmt_hdr(st, tx_scratch, ST_PROBE_REQ, bcast_addr);

	p = put_ie(p, EID_SSID, st->ssid, st->ssid_len);
	put_rates(st, &p);
	sta_send(st, (inic_u32)(p - tx_scratch), 0);
}

static void send_auth(struct inic_sta *st)
{
	inic_u8 *p = put_mgmt_hdr(st, tx_scratch, ST_AUTH, st->bssid);

	inic_put_le16(p, 0);      /* algorithm: open system */
	inic_put_le16(p + 2, 1);  /* transaction sequence 1 */
	inic_put_le16(p + 4, 0);  /* status */
	sta_send(st, MGMT_HDR_LEN + 6, INIC_WIFI_TXF_ACK);
}

static void send_assoc_req(struct inic_sta *st)
{
	inic_u8 *p = put_mgmt_hdr(st, tx_scratch, ST_ASSOC_REQ, st->bssid);

	inic_put_le16(p, CAP_ESS);
	inic_put_le16(p + 2, LISTEN_INTERVAL);
	p += 4;
	p = put_ie(p, EID_SSID, st->ssid, st->ssid_len);
	put_rates(st, &p);
	sta_send(st, (inic_u32)(p - tx_scratch), INIC_WIFI_TXF_ACK);
}

/* ---- received frames -------------------------------------------------- */

static void rx_mgmt(struct inic_sta *st, const inic_u8 *f, inic_u32 len)
{
	inic_u8 sub = (inic_u8)(f[0] >> 4);

	st->rx_mgmt++;
	if (len < MGMT_HDR_LEN)
		return;

	switch (sub) {
	case ST_BEACON:
	case ST_PROBE_RESP: {
		const inic_u8 *ie, *ssid;
		inic_u8 sl = 0;

		if (st->state != INIC_STA_STATE_SCAN)
			return;
		if (len < MGMT_HDR_LEN + 12)
			return;
		ie = f + MGMT_HDR_LEN + 12;
		ssid = find_ie(ie, len - MGMT_HDR_LEN - 12, EID_SSID, &sl);
		if (!ssid || sl != st->ssid_len ||
		    inic_memcmp(ssid, st->ssid, sl))
			return;
		if (is_group(f + 10))
			return;
		inic_memcpy(st->bssid, f + 16, 6);
		st->state = INIC_STA_STATE_AUTH;
		send_auth(st);
		break;
	}
	case ST_AUTH: {
		inic_u16 seq, status;

		if (st->state != INIC_STA_STATE_AUTH)
			return;
		if (len < MGMT_HDR_LEN + 6)
			return;
		if (!mac_eq(f + 4, st->mac) || !mac_eq(f + 16, st->bssid))
			return;
		seq = inic_get_le16(f + MGMT_HDR_LEN + 2);
		status = inic_get_le16(f + MGMT_HDR_LEN + 4);
		if (seq != 2 || status != 0)
			return;
		st->state = INIC_STA_STATE_ASSOC;
		send_assoc_req(st);
		break;
	}
	case ST_ASSOC_RESP: {
		inic_u16 status;

		if (st->state != INIC_STA_STATE_ASSOC)
			return;
		if (len < MGMT_HDR_LEN + 6)
			return;
		if (!mac_eq(f + 4, st->mac) || !mac_eq(f + 16, st->bssid))
			return;
		status = inic_get_le16(f + MGMT_HDR_LEN + 2);
		if (status) {
			/* Refused: look for the BSS again. */
			st->state = INIC_STA_STATE_SCAN;
			inic_memset(st->bssid, 0, 6);
			send_probe(st);
			return;
		}
		st->state = INIC_STA_STATE_CONNECTED;
		break;
	}
	case ST_DEAUTH:
	case ST_DISASSOC:
		if (!mac_eq(f + 4, st->mac) || !mac_eq(f + 16, st->bssid))
			return;
		if (st->state == INIC_STA_STATE_SCAN)
			return;
		st->state = INIC_STA_STATE_SCAN;
		inic_memset(st->bssid, 0, 6);
		send_probe(st);
		break;
	default:
		break;
	}
}

static void rx_data(struct inic_sta *st, const inic_u8 *f, inic_u32 len)
{
	inic_u8 sub = (inic_u8)(f[0] >> 4), flags = f[1];
	const inic_u8 *p;
	inic_u32 hdr, plen, elen;

	if (st->state != INIC_STA_STATE_CONNECTED)
		return;
	if (sub & 0x04)
		return; /* null/poll frames carry no data */
	if (!mac_eq(f + 4, st->mac) && !is_group(f + 4))
		return;
	if (!mac_eq(f + 10, st->bssid))
		return;
	st->rx_data++;
	if (flags & FC_FLAG_PROT) {
		st->dropped++; /* encryption not supported */
		return;
	}
	if (sub & 0x08) {
		/* QoS frames are not expected from a legacy open AP. */
		st->dropped++;
		return;
	}
	if (len < MGMT_HDR_LEN + LLC_SNAP_LEN) {
		st->dropped++;
		return;
	}
	hdr = MGMT_HDR_LEN;
	if (len < hdr + LLC_SNAP_LEN) {
		st->dropped++;
		return;
	}
	p = f + hdr;
	if (p[0] != 0xaa || p[1] != 0xaa || p[2] != 0x03 || p[3] || p[4] ||
	    p[5]) {
		st->dropped++;
		return;
	}
	plen = len - hdr - LLC_SNAP_LEN;
	elen = 14 + plen;
	if (elen > INIC_AP_DATA_MAX) {
		st->dropped++;
		return;
	}

	inic_memcpy(eth_scratch, f + 4, 6);   /* DA = addr1 */
	inic_memcpy(eth_scratch + 6, f + 16, 6); /* SA = addr3 */
	eth_scratch[12] = p[6];
	eth_scratch[13] = p[7];
	inic_memcpy(eth_scratch + 14, p + LLC_SNAP_LEN, plen);
	if (st->ops.to_host)
		st->ops.to_host(eth_scratch, elen);
}

/* ---- public API ------------------------------------------------------- */

void inic_sta_init(struct inic_sta *st, const struct inic_sta_ops *ops,
		   const inic_u8 mac[6])
{
	inic_memset(st, 0, sizeof(*st));
	if (ops)
		inic_memcpy(&st->ops, ops, sizeof(st->ops));
	inic_memcpy(st->mac, mac, 6);
}

int inic_sta_start(struct inic_sta *st, inic_u32 channel, const inic_u8 *ssid,
		   inic_u32 ssid_len)
{
	if (!st->ops.tx || !st->ops.set_channel)
		return -4;
	if (!ssid || ssid_len == 0 || ssid_len > INIC_AP_MAX_SSID ||
	    channel == 0)
		return -2;
	st->channel = channel;
	st->band5 = channel > 14;
	st->ssid_len = (inic_u8)ssid_len;
	inic_memcpy(st->ssid, ssid, ssid_len);
	inic_memset(st->bssid, 0, 6);
	st->seq = 0;
	st->now_us = 0;
	st->last_tx_us = 0;
	st->rx_mgmt = 0;
	st->rx_data = 0;
	st->tx_data = 0;
	st->dropped = 0;
	if (st->ops.set_channel((int)channel))
		return -3;
	st->running = 1;
	st->state = INIC_STA_STATE_SCAN;
	send_probe(st);
	return 0;
}

void inic_sta_stop(struct inic_sta *st)
{
	st->running = 0;
	st->state = 0;
}

void inic_sta_rx(struct inic_sta *st, const inic_u8 *frame, inic_u32 len)
{
	inic_u8 type;

	if (!st->running || len < 10 || (frame[0] & 0x03))
		return;
	type = (inic_u8)((frame[0] >> 2) & 0x03);
	if (type == FC_TYPE_MGMT)
		rx_mgmt(st, frame, len);
	else if (type == FC_TYPE_DATA)
		rx_data(st, frame, len);
}

void inic_sta_tick(struct inic_sta *st, inic_u32 now_us)
{
	st->now_us = now_us;
	if (!st->running || st->state == INIC_STA_STATE_CONNECTED)
		return;
	if ((inic_u32)(now_us - st->last_tx_us) < INIC_STA_RETRY_US)
		return;
	if (st->state == INIC_STA_STATE_SCAN)
		send_probe(st);
	else if (st->state == INIC_STA_STATE_AUTH)
		send_auth(st);
	else if (st->state == INIC_STA_STATE_ASSOC)
		send_assoc_req(st);
}

int inic_sta_tx_eth(struct inic_sta *st, const inic_u8 *eth, inic_u32 len)
{
	inic_u8 *b = tx_scratch;
	inic_u32 total, rate;

	if (!st->running || st->state != INIC_STA_STATE_CONNECTED)
		return -1;
	if (len < 14 || len > INIC_AP_DATA_MAX || eth == (const inic_u8 *)0)
		return -2;
	total = MGMT_HDR_LEN + LLC_SNAP_LEN + (len - 14);
	if (total > sizeof(tx_scratch))
		return -2;

	b[0] = 0x08; /* data */
	b[1] = FC_FLAG_TODS;
	b[2] = 0;
	b[3] = 0;
	inic_memcpy(b + 4, st->bssid, 6);  /* addr1 = BSSID */
	inic_memcpy(b + 10, st->mac, 6);   /* addr2 = SA */
	inic_memcpy(b + 16, eth, 6);       /* addr3 = DA */
	sta_set_seq(st, b);
	b[24] = 0xaa; /* LLC/SNAP */
	b[25] = 0xaa;
	b[26] = 0x03;
	b[27] = 0;
	b[28] = 0;
	b[29] = 0;
	b[30] = eth[12];
	b[31] = eth[13];
	inic_memcpy(b + MGMT_HDR_LEN + LLC_SNAP_LEN, eth + 14, len - 14);

	rate = st->band5 ? INIC_STA_TX_RATE_OFDM_12M : INIC_STA_TX_RATE_CCK_11M;
	if (st->ops.tx(b, total, rate, INIC_WIFI_TXF_ACK)) {
		st->dropped++;
		return -4;
	}
	st->tx_data++;
	return 0;
}

inic_u32 inic_sta_status(const struct inic_sta *st, inic_u8 *out, inic_u32 max)
{
	inic_u8 *p = out;

	if (max < sizeof(struct inic_sta_status_hdr))
		return 0;
	inic_put_le32(p + 0, st->running);
	inic_put_le32(p + 4, st->running ? st->channel : 0);
	inic_memset(p + 8, 0, 8);
	inic_memcpy(p + 8, st->bssid, 6);
	inic_put_le32(p + 16, st->state);
	inic_put_le32(p + 20, st->rx_mgmt);
	inic_put_le32(p + 24, st->rx_data);
	inic_put_le32(p + 28, st->tx_data);
	inic_put_le32(p + 32, st->dropped);
	return sizeof(struct inic_sta_status_hdr);
}
