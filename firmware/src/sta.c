/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal open-system 802.11 station (see sta.h).
 *
 * The frame formats follow IEEE 802.11-2016 clauses 9 (frame formats) and
 * 11 (MLME: authentication, association). Nothing in this file touches
 * hardware registers.
 */
#include "sta.h"
#include "crypto.h"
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

static void dhcp_tick(struct inic_sta *st, inic_u32 now_us);
static void dhcp_link_up(struct inic_sta *st);
static void dhcp_reset(struct inic_sta *st);
static void sta_net_rx(struct inic_sta *st, const inic_u8 *eth, inic_u32 len);
static void icmp_reply(struct inic_sta *st, const inic_u8 *eth, inic_u32 len);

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

/* RSN IE: version 1, group CCMP, pairwise CCMP, AKM PSK, no caps. */
static const inic_u8 rsn_ie_ccmp_psk[] = {
	48, 20, 0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,             /* group CCMP */
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, /* pairwise CCMP */
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, /* AKM PSK */
	0x00, 0x00
};

static inic_u32 data_rate(const struct inic_sta *st)
{
	return st->band5 ? INIC_STA_TX_RATE_OFDM_12M : INIC_STA_TX_RATE_CCK_11M;
}

static const inic_u8 scan_ch5[] = {
	36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124,
	128, 132, 136, 140, 149, 153, 157, 161, 165
};

static int next_scan_channel(int band5, inic_u32 ch)
{
	inic_u32 i;

	if (!band5)
		return (ch < 1 || ch >= 13) ? 1 : (int)ch + 1;
	for (i = 0; i < sizeof(scan_ch5); i++) {
		if (scan_ch5[i] == ch)
			return scan_ch5[(i + 1) % sizeof(scan_ch5)];
	}
	return scan_ch5[0];
}

static int bssid_known(const struct inic_sta *st)
{
	return st->bssid[0] | st->bssid[1] | st->bssid[2] |
	       st->bssid[3] | st->bssid[4] | st->bssid[5];
}

static void send_assoc_req(struct inic_sta *st)
{
	inic_u8 *p = put_mgmt_hdr(st, tx_scratch, ST_ASSOC_REQ, st->bssid);

	inic_put_le16(p, CAP_ESS);
	inic_put_le16(p + 2, LISTEN_INTERVAL);
	p += 4;
	p = put_ie(p, EID_SSID, st->ssid, st->ssid_len);
	put_rates(st, &p);
	if (st->wpa) {
		inic_memcpy(p, rsn_ie_ccmp_psk, sizeof(rsn_ie_ccmp_psk));
		p += sizeof(rsn_ie_ccmp_psk);
	}
	sta_send(st, (inic_u32)(p - tx_scratch), INIC_WIFI_TXF_ACK);
}

/* ---- WPA2-PSK (CCMP) -------------------------------------------------- */

static inic_u32 get_be16(const inic_u8 *p)
{
	return ((inic_u32)p[0] << 8) | p[1];
}

static void put_be16(inic_u8 *p, inic_u32 v)
{
	p[0] = (inic_u8)(v >> 8);
	p[1] = (inic_u8)v;
}

/* Deliver an LLC/SNAP payload (LLC header included) as Ethernet to the host. */
static void deliver_llc(struct inic_sta *st, const inic_u8 *da,
			const inic_u8 *sa, const inic_u8 *p, inic_u32 llen)
{
	inic_u32 plen, elen;

	if (llen < LLC_SNAP_LEN) {
		st->dropped++;
		return;
	}
	if (p[0] != 0xaa || p[1] != 0xaa || p[2] != 0x03 || p[3] || p[4] ||
	    p[5]) {
		st->dropped++;
		return;
	}
	plen = llen - LLC_SNAP_LEN;
	elen = 14 + plen;
	if (elen > INIC_AP_DATA_MAX) {
		st->dropped++;
		return;
	}
	inic_memcpy(eth_scratch, da, 6);
	inic_memcpy(eth_scratch + 6, sa, 6);
	eth_scratch[12] = p[6];
	eth_scratch[13] = p[7];
	inic_memcpy(eth_scratch + 14, p + LLC_SNAP_LEN, plen);
	sta_net_rx(st, eth_scratch, elen);
	if (st->ops.to_host)
		st->ops.to_host(eth_scratch, elen);
}

static void make_snonce(struct inic_sta *st)
{
	inic_u8 buf[64], h[20];
	inic_u32 i = 0;

	st->nonce_ctr++;
	inic_memcpy(buf + i, st->mac, 6); i += 6;
	inic_memcpy(buf + i, st->anonce, 32); i += 32;
	inic_memcpy(buf + i, &st->nonce_ctr, 4); i += 4;
	inic_memcpy(buf + i, &st->now_us, 4); i += 4;
	inic_sha1(buf, i, h);
	inic_memcpy(st->snonce, h, 20);
	inic_sha1(h, 20, h);
	inic_memcpy(st->snonce + 20, h, 12);
}

static void derive_ptk(struct inic_sta *st)
{
	inic_u8 data[76], ptk[48];
	const inic_u8 *a = st->bssid, *b = st->mac, *n1 = st->anonce,
		      *n2 = st->snonce, *t;

	if (inic_memcmp(a, b, 6) > 0) {
		t = a; a = b; b = t;
	}
	if (inic_memcmp(n1, n2, 32) > 0) {
		t = n1; n1 = n2; n2 = t;
	}
	inic_memcpy(data, a, 6);
	inic_memcpy(data + 6, b, 6);
	inic_memcpy(data + 12, n1, 32);
	inic_memcpy(data + 44, n2, 32);
	inic_sha1_prf(st->pmk, 32, "Pairwise key expansion", data, 76,
		      ptk, 48);
	inic_memcpy(st->kck, ptk, 16);
	inic_memcpy(st->kek, ptk + 16, 16);
	inic_memcpy(st->tk, ptk + 32, 16);
}

static inic_u32 eapol_format(struct inic_sta *st, inic_u8 *e,
			    inic_u16 key_info, const inic_u8 *replay,
			    const inic_u8 *nonce, const inic_u8 *kd,
			    inic_u32 kdlen, int add_mic)
{
	inic_u8 hash[20];
	inic_u32 total;

	if (99 + kdlen > INIC_STA_EAPOL_MAX)
		return 0;
	inic_memset(e, 0, 99 + kdlen);
	e[0] = 2; /* EAPOL version 2 */
	e[1] = 3; /* EAPOL-Key */
	put_be16(e + 2, 95 + kdlen);
	e[4] = 2; /* RSN key descriptor */
	put_be16(e + 5, key_info);
	put_be16(e + 7, 0); /* key length (RSN) */
	inic_memcpy(e + 9, replay, 8);
	if (nonce)
		inic_memcpy(e + 17, nonce, 32);
	put_be16(e + 97, kdlen);
	if (kdlen)
		inic_memcpy(e + 99, kd, kdlen);
	total = 99 + kdlen;
	if (add_mic) {
		inic_hmac_sha1(st->kck, 16, e, total, hash);
		inic_memcpy(e + 81, hash, 16);
	}
	return total;
}

static void sta_eapol_send(struct inic_sta *st, const inic_u8 *e,
			   inic_u32 total, int protect)
{
	inic_u8 *b = tx_scratch;
	inic_u32 i, plen, flen;

	b[0] = 0x08; /* data */
	b[1] = FC_FLAG_TODS | (protect ? FC_FLAG_PROT : 0);
	b[2] = 0;
	b[3] = 0;
	inic_memcpy(b + 4, st->bssid, 6);
	inic_memcpy(b + 10, st->mac, 6);
	inic_memcpy(b + 16, st->bssid, 6);
	sta_set_seq(st, b);
	if (!protect) {
		for (i = 0; i < LLC_SNAP_LEN; i++)
			b[24 + i] = (i < 6) ? (i < 2 ? 0xaa : (i == 2 ? 0x03 : 0x00)) :
					(i == 6 ? 0x88 : 0x8e);
		inic_memcpy(b + 24 + LLC_SNAP_LEN, e, total);
		flen = 32 + total;
	} else {
		static inic_u8 plain[LLC_SNAP_LEN + INIC_STA_EAPOL_MAX];
		inic_u8 *ccmp = b + MGMT_HDR_LEN;

		plen = LLC_SNAP_LEN + total;
		if (plen > sizeof(plain) || 24 + 8 + plen + 8 > INIC_STA_FRAME_MAX)
			return;
		for (i = 0; i < LLC_SNAP_LEN; i++)
			plain[i] = (i < 6) ? (i < 2 ? 0xaa : (i == 2 ? 0x03 : 0x00)) :
					   (i == 6 ? 0x88 : 0x8e);
		inic_memcpy(plain + LLC_SNAP_LEN, e, total);
		for (i = 6; i > 0; i--) {
			st->tx_pn[i - 1]++;
			if (st->tx_pn[i - 1])
				break;
		}
		ccmp[0] = st->tx_pn[5];
		ccmp[1] = st->tx_pn[4];
		ccmp[2] = 0;
		ccmp[3] = 0x20; /* ExtIV, key id 0 */
		ccmp[4] = st->tx_pn[3];
		ccmp[5] = st->tx_pn[2];
		ccmp[6] = st->tx_pn[1];
		ccmp[7] = st->tx_pn[0];
		if (inic_ccmp_encrypt(st->tk, st->tx_pn, b, MGMT_HDR_LEN, 0,
				      plain, plen, b + MGMT_HDR_LEN + 8)) {
			st->dropped++;
			return;
		}
		flen = 24 + 8 + plen + 8;
	}
	if (!st->ops.tx ||
	    st->ops.tx(b, flen, data_rate(st), INIC_WIFI_TXF_ACK)) {
		st->dropped++;
		return;
	}
	st->eapol_tx++;
}

static void sta_eapol_tx(struct inic_sta *st, inic_u16 key_info,
			 const inic_u8 *replay, const inic_u8 *nonce,
			 const inic_u8 *kd, inic_u32 kdlen, int add_mic)
{
	static inic_u8 e[INIC_STA_EAPOL_MAX];
	inic_u32 total = eapol_format(st, e, key_info, replay, nonce, kd,
				      kdlen, add_mic);

	if (total)
		sta_eapol_send(st, e, total, 0);
}

static void sta_eapol_tx_prot(struct inic_sta *st, inic_u16 key_info,
			      const inic_u8 *replay, const inic_u8 *nonce,
			      const inic_u8 *kd, inic_u32 kdlen, int add_mic)
{
	static inic_u8 e[INIC_STA_EAPOL_MAX];
	inic_u32 total = eapol_format(st, e, key_info, replay, nonce, kd,
				      kdlen, add_mic);

	if (total)
		sta_eapol_send(st, e, total, 1);
}

static int eapol_mic_ok(struct inic_sta *st, const inic_u8 *p, inic_u32 len)
{
	inic_u8 buf[INIC_STA_EAPOL_MAX], hash[20];

	if (len > sizeof(buf) || len < 99)
		return 0;
	inic_memcpy(buf, p, len);
	inic_memset(buf + 81, 0, 16); /* Key MIC */
	inic_hmac_sha1(st->kck, 16, buf, len, hash);
	return inic_memcmp(hash, p + 81, 16) == 0;
}

static void handle_msg1(struct inic_sta *st, const inic_u8 *p)
{
	if (!(p[6] & 0x80)) /* Key ACK */
		return;
	if (st->wpa_state == INIC_STA_WPA_READY ||
	    st->state != INIC_STA_STATE_WPA)
		return;
	inic_memcpy(st->anonce, p + 17, 32); /* Key Nonce */
	inic_memcpy(st->replay, p + 9, 8);   /* Replay Counter */
	make_snonce(st);
	derive_ptk(st);
	/* Message 2: version 2 | Pairwise | MIC, key data = RSN IE. */
	sta_eapol_tx(st, 0x010a, st->replay, st->snonce,
		     rsn_ie_ccmp_psk, sizeof(rsn_ie_ccmp_psk), 1);
	st->wpa_state = INIC_STA_WPA_WAIT_M3;
}

/* Return the length of the GTK from a GTK KDE (00-0f-ac:1), or 0. */
static int extract_gtk(const inic_u8 *plain, inic_u32 plen, inic_u8 *gtk,
		       inic_u8 *keyid)
{
	inic_u32 i;
	int glen = 0;

	for (i = 0; i + 2 <= plen;) {
		inic_u32 elen = plain[i + 1];

		if (i + 2 + elen > plen)
			break;
		if (plain[i] == 0xdd && elen >= 8 &&
		    plain[i + 2] == 0x00 && plain[i + 3] == 0x0f &&
		    plain[i + 4] == 0xac && plain[i + 5] == 0x01) {
			if (elen - 6 <= 16) {
				glen = (int)(elen - 6);
				*keyid = plain[i + 6] & 3;
				inic_memcpy(gtk, plain + i + 8, elen - 6);
			}
		}
		i += 2 + elen;
	}
	return glen;
}

static void handle_msg3(struct inic_sta *st, const inic_u8 *p, inic_u32 len)
{
	inic_u32 kdlen, plen = 0;
	const inic_u8 *kd;
	static inic_u8 plain[INIC_STA_EAPOL_MAX];
	inic_u8 zero[32];

	if (!(p[6] & 0x80) || !(p[5] & 0x01)) /* Key ACK and Key MIC */
		return;
	if (st->state != INIC_STA_STATE_WPA ||
	    st->wpa_state != INIC_STA_WPA_WAIT_M3)
		return;
	if (inic_memcmp(st->anonce, p + 17, 32) != 0)
		return;
	if (!eapol_mic_ok(st, p, len))
		return;
	kdlen = get_be16(p + 97);
	if (kdlen > len - 99)
		return;
	kd = p + 99;
	if (p[5] & 0x10) { /* Encrypted Key Data (bit 12) */
		if (kdlen < 8 || (kdlen & 7))
			return;
		if (inic_aes_unwrap(st->kek, kd, kdlen, plain) != 0)
			return;
		plen = kdlen - 8;
	} else {
		if (kdlen > sizeof(plain))
			return;
		inic_memcpy(plain, kd, kdlen);
		plen = kdlen;
	}
	/* Look for the GTK KDE (00-0f-ac:1) and unpack the GTK. */
	st->gtk_len = (inic_u8)extract_gtk(plain, plen, st->gtk,
					   &st->gtk_keyid);
	inic_memcpy(st->replay, p + 9, 8);
	inic_memset(zero, 0, sizeof(zero));
	/* Message 4: version 2 | Pairwise | MIC | Secure, no key data. */
	sta_eapol_tx(st, 0x030a, st->replay, zero,
		     (const inic_u8 *)0, 0, 1);
	inic_memset(st->tx_pn, 0, sizeof(st->tx_pn));
	inic_memset(st->rx_pn, 0, sizeof(st->rx_pn));
	inic_memset(st->rx_gtk_pn, 0, sizeof(st->rx_gtk_pn));
	st->wpa_state = INIC_STA_WPA_READY;
	st->state = INIC_STA_STATE_CONNECTED;
	dhcp_link_up(st);
}

/* Group key handshake, message 1/2: install the new GTK and send 2/2. */
static void handle_group_msg1(struct inic_sta *st, const inic_u8 *p,
			      inic_u32 len)
{
	static inic_u8 plain[INIC_STA_EAPOL_MAX];
	inic_u8 newgtk[16], keyid = 0, zero[32];
	inic_u32 kdlen, plen;
	inic_u16 ki = get_be16(p + 5);
	int glen;

	if (st->state != INIC_STA_STATE_CONNECTED ||
	    st->wpa_state != INIC_STA_WPA_READY)
		return;
	/* Group message 1: Key ACK, Key MIC and encrypted Key Data. */
	if (!(ki & 0x0080) || !(ki & 0x0100) || !(ki & 0x1000))
		return;
	if (!eapol_mic_ok(st, p, len))
		return;
	kdlen = get_be16(p + 97);
	if (kdlen < 8 || (kdlen & 7) || kdlen > len - 99)
		return;
	if (inic_aes_unwrap(st->kek, p + 99, kdlen, plain) != 0)
		return;
	plen = kdlen - 8;
	glen = extract_gtk(plain, plen, newgtk, &keyid);
	if (glen != 16)
		return; /* CCMP group key only */
	inic_memcpy(st->gtk, newgtk, 16);
	st->gtk_len = 16;
	st->gtk_keyid = keyid;
	inic_memset(st->rx_gtk_pn, 0, sizeof(st->rx_gtk_pn));
	inic_memcpy(st->replay, p + 9, 8);
	inic_memset(zero, 0, sizeof(zero));
	/* Group message 2: protected by the PTK, no key data. */
	sta_eapol_tx_prot(st, (inic_u16)((ki & 3) | 0x0302), st->replay, zero,
			  (const inic_u8 *)0, 0, 1);
}

static void sta_eapol_rx(struct inic_sta *st, const inic_u8 *p, inic_u32 len)
{
	inic_u16 ki;
	inic_u32 elen;

	if (len < 4 || p[1] != 3) /* EAPOL-Key */
		return;
	if (p[0] < 1 || p[0] > 3)
		return;
	elen = get_be16(p + 2) + 4u;
	if (elen > len || elen < 99)
		return;
	ki = get_be16(p + 5);
	if ((ki & 7) != 2) /* CCMP key descriptor */
		return;
	if (!(ki & 0x0008)) { /* group key handshake */
		if (ki & 0x0100)
			handle_group_msg1(st, p, elen);
		return;
	}
	if (!(ki & 0x0100)) { /* no MIC: message 1 */
		handle_msg1(st, p);
		return;
	}
	handle_msg3(st, p, elen);
}

/*
 * Drop the connection and scan for the BSS again. The known BSSID is kept:
 * when the AP moved to another channel, the scan finds it there and connects.
 */
static void sta_drop_to_scan(struct inic_sta *st)
{
	st->state = INIC_STA_STATE_SCAN;
	st->wpa_state = st->wpa ? INIC_STA_WPA_WAIT_M1 : INIC_STA_WPA_OFF;
	inic_memset(st->tx_pn, 0, sizeof(st->tx_pn));
	inic_memset(st->rx_pn, 0, sizeof(st->rx_pn));
	inic_memset(st->rx_gtk_pn, 0, sizeof(st->rx_gtk_pn));
	st->gtk_len = 0;
	dhcp_reset(st);
	st->scan_fresh = 0;
	st->last_scan_us = st->now_us;
	send_probe(st);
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

		/* Keep the link alive while connected to this BSS. */
		if (st->state == INIC_STA_STATE_CONNECTED ||
		    st->state == INIC_STA_STATE_WPA) {
			if (!is_group(f + 10) && mac_eq(f + 16, st->bssid))
				st->last_beacon_us = st->now_us;
			return;
		}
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
		/* Prefer the BSS we were connected to, on whatever channel. */
		if (bssid_known(st) && !mac_eq(f + 16, st->bssid))
			return;
		inic_memcpy(st->bssid, f + 16, 6);
		st->last_beacon_us = st->now_us;
		st->scan_fresh = 0;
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
		st->last_status = status;
		if (status) {
			/* Refused: look for the BSS again. */
			sta_drop_to_scan(st);
			return;
		}
		st->last_beacon_us = st->now_us;
		if (st->wpa) {
			st->state = INIC_STA_STATE_WPA;
			st->wpa_state = INIC_STA_WPA_WAIT_M1;
			inic_memset(st->tx_pn, 0, sizeof(st->tx_pn));
			inic_memset(st->rx_pn, 0, sizeof(st->rx_pn));
			inic_memset(st->rx_gtk_pn, 0, sizeof(st->rx_gtk_pn));
		} else {
			st->state = INIC_STA_STATE_CONNECTED;
			dhcp_link_up(st);
		}
		break;
	}
	case ST_DEAUTH:
	case ST_DISASSOC:
		if (!mac_eq(f + 4, st->mac) || !mac_eq(f + 16, st->bssid))
			return;
		if (st->state == INIC_STA_STATE_SCAN)
			return;
		st->last_reason = ((inic_u32)sub << 24) |
				  (len >= 26 ? inic_get_le16(f + 24) : 0xffffu);
		sta_drop_to_scan(st);
		break;
	default:
		break;
	}
}

static void rx_data(struct inic_sta *st, const inic_u8 *f, inic_u32 len)
{
	inic_u8 sub = (inic_u8)(f[0] >> 4), flags = f[1];
	static inic_u8 plain[INIC_STA_FRAME_MAX];
	const inic_u8 *p;
	inic_u8 pn[6], qos_tid = 0;
	inic_u32 hdr, llen, plen = 0;

	if (st->state != INIC_STA_STATE_CONNECTED &&
	    st->state != INIC_STA_STATE_WPA)
		return;
	if (sub & 0x04)
		return; /* null/poll frames carry no data */
	if (!mac_eq(f + 4, st->mac) && !is_group(f + 4))
		return;
	if (!mac_eq(f + 10, st->bssid))
		return;
	st->rx_data++;
	hdr = MGMT_HDR_LEN;
	if (sub & 0x08) {
		hdr += 2; /* QoS control */
		if (len >= 25)
			qos_tid = (inic_u8)(f[24] & 0x0f);
	}
	if ((sub & 0x08) && (flags & 0x80))
		hdr += 4; /* HT control */
	if (!(flags & FC_FLAG_PROT)) {
		if (len < hdr) {
			st->dropped++;
			return;
		}
		p = f + hdr;
		llen = len - hdr;
		if (llen >= LLC_SNAP_LEN && p[0] == 0xaa && p[1] == 0xaa &&
		    p[2] == 0x03 && !p[3] && !p[4] && !p[5] &&
		    p[6] == 0x88 && p[7] == 0x8e) {
			st->eapol_rx++;
			if (st->wpa)
				sta_eapol_rx(st, p + LLC_SNAP_LEN,
					     llen - LLC_SNAP_LEN);
			return;
		}
		if (st->wpa_state == INIC_STA_WPA_READY ||
		    st->state != INIC_STA_STATE_CONNECTED) {
			st->dropped++; /* unprotected data not allowed */
			return;
		}
		deliver_llc(st, f + 4, f + 16, p, llen);
		return;
	}
	if (st->wpa_state != INIC_STA_WPA_READY) {
		st->dropped++;
		return;
	}
	if (len < hdr + 8 + 8) {
		st->dropped++;
		return;
	}
	/* CCMP header: PN0, PN1, 0, ExtIV|KeyID, PN2, PN3, PN4, PN5. */
	pn[5] = f[hdr + 0];
	pn[4] = f[hdr + 1];
	pn[3] = f[hdr + 4];
	pn[2] = f[hdr + 5];
	pn[1] = f[hdr + 6];
	pn[0] = f[hdr + 7];
	{
		int grp = is_group(f + 4);
		const inic_u8 *key = st->tk;
		inic_u8 *rpn = st->rx_pn;

		if (grp) {
			if (st->gtk_len != 16 || (f[hdr + 3] >> 6) != st->gtk_keyid) {
				st->dropped++;
				return;
			}
			key = st->gtk;
			rpn = st->rx_gtk_pn;
		}
		if (inic_memcmp(pn, rpn, 6) <= 0) {
			st->dropped++; /* replayed PN */
			return;
		}
		if (inic_ccmp_decrypt(key, pn, f, hdr, qos_tid, f + hdr + 8,
				      len - hdr - 8, plain, &plen) != 0) {
			st->dropped++;
			return;
		}
		inic_memcpy(rpn, pn, 6);
	}
	/* EAPOL may also arrive protected (e.g. group key rekey). */
	if (plen >= LLC_SNAP_LEN && plain[0] == 0xaa && plain[1] == 0xaa &&
	    plain[2] == 0x03 && !plain[3] && !plain[4] && !plain[5] &&
	    plain[6] == 0x88 && plain[7] == 0x8e) {
		st->eapol_rx++;
		if (st->wpa)
			sta_eapol_rx(st, plain + LLC_SNAP_LEN,
				     plen - LLC_SNAP_LEN);
		return;
	}
	deliver_llc(st, f + 4, f + 16, plain, plen);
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

void inic_sta_set_dhcp(struct inic_sta *st, int enable)
{
	st->dhcp_enable = enable ? 1 : 0;
	dhcp_reset(st);
	if (st->dhcp_enable && st->running &&
	    st->state == INIC_STA_STATE_CONNECTED &&
	    (!st->wpa || st->wpa_state == INIC_STA_WPA_READY))
		dhcp_link_up(st);
}

int inic_sta_set_pass(struct inic_sta *st, const inic_u8 *pass, inic_u32 len)
{
	st->pmk_set = 0;
	if (len == 0) {
		st->wpa = 0;
		st->pass_len = 0;
		return 0;
	}
	if (!pass || len < 8 || len > INIC_STA_PASS_MAX)
		return -2;
	inic_memset(st->pass, 0, sizeof(st->pass));
	inic_memcpy(st->pass, pass, len);
	st->pass_len = (inic_u8)len;
	st->wpa = 1;
	return 0;
}

int inic_sta_set_pmk(struct inic_sta *st, const inic_u8 *pmk, inic_u32 len)
{
	if (!pmk || len != 32)
		return -2;
	st->wpa = 1;
	st->pass_len = 0;
	st->pmk_set = 1;
	inic_memcpy(st->pmk, pmk, 32);
	return 0;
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
	st->eapol_tx = 0;
	st->eapol_rx = 0;
	dhcp_reset(st);
	st->dhcp_xid = 0x39000000u ^ st->now_us ^
		((inic_u32)st->mac[2] << 16) ^ (inic_u32)st->mac[5];
	st->dhcp_tx = 0;
	st->dhcp_rx = 0;
	st->dhcp_retry = 0;
	st->last_status = 0;
	st->last_reason = 0;
	st->last_beacon_us = 0;
	st->last_scan_us = 0;
	st->scan_fresh = 1;
	st->wpa_state = st->wpa ? INIC_STA_WPA_WAIT_M1 : INIC_STA_WPA_OFF;
	inic_memset(st->tx_pn, 0, sizeof(st->tx_pn));
	inic_memset(st->rx_pn, 0, sizeof(st->rx_pn));
	inic_memset(st->gtk, 0, sizeof(st->gtk));
	st->gtk_len = 0;
	if (st->wpa && !st->pmk_set)
		inic_pbkdf2_sha1(st->pass, st->pass_len, st->ssid,
				 st->ssid_len, 4096, st->pmk);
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
	st->wpa_state = st->wpa ? INIC_STA_WPA_WAIT_M1 : 0;
	dhcp_reset(st);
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
	if (!st->running)
		return;
	if (st->state == INIC_STA_STATE_CONNECTED ||
	    st->state == INIC_STA_STATE_WPA) {
		if ((inic_u32)(now_us - st->last_beacon_us) >=
		    INIC_STA_BEACON_TIMEOUT_US) {
			/* No beacon from the AP: the channel moved or the AP is gone. */
			st->last_reason = 0xff000000u;
			sta_drop_to_scan(st);
			return;
		}
		if (st->state == INIC_STA_STATE_CONNECTED) {
			dhcp_tick(st, now_us);
			return;
		}
		/* WPA: fall through for the assoc retry below. */
	}
	if (st->state == INIC_STA_STATE_SCAN) {
		if (st->scan_fresh) {
			st->scan_fresh = 0;
			st->last_scan_us = now_us;
			return;
		}
		if ((inic_u32)(now_us - st->last_scan_us) >=
		    INIC_STA_SCAN_DWELL_US) {
			int nch = next_scan_channel(st->band5, st->channel);

			st->channel = (inic_u32)nch;
			if (st->ops.set_channel)
				st->ops.set_channel(nch);
			st->last_scan_us = now_us;
			send_probe(st);
		}
		return;
	}
	if ((inic_u32)(now_us - st->last_tx_us) < INIC_STA_RETRY_US)
		return;
	if (st->state == INIC_STA_STATE_AUTH)
		send_auth(st);
	else if (st->state == INIC_STA_STATE_ASSOC)
		send_assoc_req(st);
	else if (st->state == INIC_STA_STATE_WPA &&
		 st->wpa_state == INIC_STA_WPA_WAIT_M1)
		send_assoc_req(st); /* AP sends message 1 after (re)assoc */
}

int inic_sta_tx_eth(struct inic_sta *st, const inic_u8 *eth, inic_u32 len)
{
	static inic_u8 plain[INIC_STA_FRAME_MAX];
	inic_u8 *b = tx_scratch;
	inic_u32 total, plen, i;

	if (!st->running || st->state != INIC_STA_STATE_CONNECTED)
		return -1;
	if (st->wpa && st->wpa_state != INIC_STA_WPA_READY)
		return -1;
	if (len < 14 || len > INIC_AP_DATA_MAX || eth == (const inic_u8 *)0)
		return -2;
	plen = LLC_SNAP_LEN + (len - 14);
	total = MGMT_HDR_LEN + LLC_SNAP_LEN + (len - 14);
	if (st->wpa)
		total += 16; /* CCMP header (8) + MIC (8) */
	if (total > sizeof(tx_scratch) || plen + 8 > sizeof(plain))
		return -2;

	b[0] = 0x08; /* data */
	b[1] = FC_FLAG_TODS | (st->wpa ? FC_FLAG_PROT : 0);
	b[2] = 0;
	b[3] = 0;
	inic_memcpy(b + 4, st->bssid, 6);  /* addr1 = BSSID */
	inic_memcpy(b + 10, st->mac, 6);   /* addr2 = SA */
	inic_memcpy(b + 16, eth, 6);       /* addr3 = DA */
	sta_set_seq(st, b);
	for (i = 0; i < LLC_SNAP_LEN; i++)
		plain[i] = (i < 6) ? (i < 2 ? 0xaa : (i == 2 ? 0x03 : 0x00)) :
				(i == 6 ? eth[12] : eth[13]);
	inic_memcpy(plain + LLC_SNAP_LEN, eth + 14, len - 14);

	if (st->wpa) {
		inic_u8 *ccmp = b + MGMT_HDR_LEN;

		/*
		 * Every ToDS frame from the station is protected with the
		 * pairwise key (addr1 is the BSSID, also for broadcast DA; this
		 * is what mac80211 does in ieee80211_tx_h_select_key).
		 */
		for (i = 6; i > 0; i--) {
			st->tx_pn[i - 1]++;
			if (st->tx_pn[i - 1])
				break;
		}
		ccmp[0] = st->tx_pn[5];
		ccmp[1] = st->tx_pn[4];
		ccmp[2] = 0;
		ccmp[3] = 0x20; /* ExtIV, key id 0 */
		ccmp[4] = st->tx_pn[3];
		ccmp[5] = st->tx_pn[2];
		ccmp[6] = st->tx_pn[1];
		ccmp[7] = st->tx_pn[0];
		if (inic_ccmp_encrypt(st->tk, st->tx_pn, b, MGMT_HDR_LEN, 0,
				      plain, plen, b + MGMT_HDR_LEN + 8) != 0) {
			st->dropped++;
			return -4;
		}
	} else {
		inic_memcpy(b + MGMT_HDR_LEN, plain, plen);
	}
	if (st->ops.tx(b, total, data_rate(st), INIC_WIFI_TXF_ACK)) {
		st->dropped++;
		return -4;
	}
	st->tx_data++;
	return 0;
}

/* ---- minimal DHCP client + ARP responder ------------------------------ */

#define DHCP_CLIENT_PORT 68u
#define DHCP_SERVER_PORT 67u
#define DHCP_FIXED_LEN   240u /* BOOTP header + magic cookie */
#define DHCP_TOTAL_LEN   300u

static inic_u32 csum_add(const inic_u8 *p, inic_u32 len, inic_u32 sum)
{
	while (len > 1) {
		sum += ((inic_u32)p[0] << 8) | p[1];
		p += 2;
		len -= 2;
	}
	if (len)
		sum += (inic_u32)p[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffu) + (sum >> 16);
	return sum;
}

static inic_u16 csum_finish(inic_u32 sum)
{
	while (sum >> 16)
		sum = (sum & 0xffffu) + (sum >> 16);
	return (inic_u16)~sum;
}

static void put_be32(inic_u8 *p, inic_u32 v)
{
	p[0] = (inic_u8)(v >> 24);
	p[1] = (inic_u8)(v >> 16);
	p[2] = (inic_u8)(v >> 8);
	p[3] = (inic_u8)v;
}

static inic_u32 get_be32(const inic_u8 *p)
{
	return ((inic_u32)p[0] << 24) | ((inic_u32)p[1] << 16) |
	       ((inic_u32)p[2] << 8) | p[3];
}

static void dhcp_tx(struct inic_sta *st, inic_u8 msgtype,
		    const inic_u8 *req_ip, const inic_u8 *server_ip,
		    const inic_u8 *ciaddr)
{
	static inic_u8 eth[14 + 20 + 8 + DHCP_TOTAL_LEN];
	static const inic_u8 bcast_ip[4] = { 255, 255, 255, 255 };
	inic_u8 *ip = eth + 14, *udp = ip + 20, *dh = udp + 8, *p;
	inic_u8 *end = dh + DHCP_TOTAL_LEN;
	inic_u32 i, sum;

	inic_memset(eth, 0, sizeof(eth));
	for (i = 0; i < 6; i++)
		eth[i] = 0xff;
	inic_memcpy(eth + 6, st->mac, 6);
	eth[12] = 0x08;
	eth[13] = 0x00;

	ip[0] = 0x45;
	put_be16(ip + 2, 20 + 8 + DHCP_TOTAL_LEN);
	ip[8] = 64;
	ip[9] = 17;
	/* 0.0.0.0 (or ciaddr for renew) -> 255.255.255.255 */
	if (ciaddr)
		inic_memcpy(ip + 12, ciaddr, 4);
	inic_memcpy(ip + 16, bcast_ip, 4);
	put_be16(ip + 10, csum_finish(csum_add(ip, 20, 0)));

	put_be16(udp + 0, DHCP_CLIENT_PORT);
	put_be16(udp + 2, DHCP_SERVER_PORT);
	put_be16(udp + 4, 8 + DHCP_TOTAL_LEN);
	dh[0] = 1; /* BOOTREQUEST */
	dh[1] = 1; /* Ethernet */
	dh[2] = 6; /* MAC length */
	put_be32(dh + 4, st->dhcp_xid);
	put_be16(dh + 10, 0x8000); /* broadcast reply */
	if (ciaddr)
		inic_memcpy(dh + 12, ciaddr, 4); /* ciaddr for renew */
	inic_memcpy(dh + 28, st->mac, 6); /* chaddr */
	dh[236] = 0x63;
	dh[237] = 0x82;
	dh[238] = 0x53;
	dh[239] = 0x63;

	p = dh + DHCP_FIXED_LEN;
	*p++ = 53; *p++ = 1; *p++ = msgtype;
	if (msgtype == 3 && req_ip && server_ip) {
		*p++ = 50; *p++ = 4; inic_memcpy(p, req_ip, 4); p += 4;
		*p++ = 54; *p++ = 4; inic_memcpy(p, server_ip, 4); p += 4;
	}
	*p++ = 61; *p++ = 7; *p++ = 1;
	inic_memcpy(p, st->mac, 6); p += 6;
	*p++ = 55; *p++ = 3; *p++ = 1; *p++ = 3; *p++ = 6;
	*p++ = 255;
	while (p < end)
		*p++ = 0;

	sum = csum_add(ip + 12, 4, 0);
	sum = csum_add(ip + 16, 4, sum);
	sum += 17u + 8u + DHCP_TOTAL_LEN;
	sum = csum_add(udp, 8 + DHCP_TOTAL_LEN, sum);
	put_be16(udp + 6, csum_finish(sum));

	if (inic_sta_tx_eth(st, eth, sizeof(eth)) == 0) {
		st->dhcp_tx++;
		st->dhcp_last_us = st->now_us;
	}
}

static void dhcp_discover(struct inic_sta *st)
{
	st->dhcp_xid += 0x6d2b79f5u;
	st->dhcp_xid ^= st->now_us + (++st->nonce_ctr);
	if (!st->dhcp_xid)
		st->dhcp_xid = 1;
	st->dhcp_state = INIC_STA_DHCP_SELECT;
	inic_memset(st->dhcp_offer, 0, 4);
	dhcp_tx(st, 1, (const inic_u8 *)0, (const inic_u8 *)0,
		(const inic_u8 *)0);
}

static void dhcp_request(struct inic_sta *st)
{
	st->dhcp_state = INIC_STA_DHCP_REQUEST;
	dhcp_tx(st, 3, st->dhcp_offer, st->dhcp_server,
		(const inic_u8 *)0);
}

static void dhcp_renew(struct inic_sta *st)
{
	st->dhcp_state = INIC_STA_DHCP_RENEW;
	dhcp_tx(st, 3, (const inic_u8 *)0, (const inic_u8 *)0, st->dhcp_ip);
}

static void dhcp_reset(struct inic_sta *st)
{
	st->dhcp_state = INIC_STA_DHCP_OFF;
	inic_memset(st->dhcp_offer, 0, 4);
	inic_memset(st->dhcp_server, 0, 4);
	inic_memset(st->dhcp_ip, 0, 4);
	inic_memset(st->dhcp_mask, 0, 4);
	inic_memset(st->dhcp_gw, 0, 4);
	inic_memset(st->dhcp_dns, 0, 4);
	st->dhcp_lease = 0;
	st->dhcp_age_s = 0;
	st->dhcp_accum_us = 0;
	st->dhcp_last_us = st->now_us;
	st->dhcp_last_tick_us = st->now_us;
}

static void dhcp_link_up(struct inic_sta *st)
{
	dhcp_reset(st);
	if (st->dhcp_enable)
		dhcp_discover(st);
}

static void dhcp_tick(struct inic_sta *st, inic_u32 now_us)
{
	inic_u32 delta, t1;

	if (!st->running || !st->dhcp_enable) {
		st->dhcp_last_tick_us = now_us;
		return;
	}
	delta = (inic_u32)(now_us - st->dhcp_last_tick_us);
	st->dhcp_last_tick_us = now_us;
	if (st->state != INIC_STA_STATE_CONNECTED ||
	    (st->wpa && st->wpa_state != INIC_STA_WPA_READY))
		return;
	if (st->dhcp_state == INIC_STA_DHCP_BOUND ||
	    st->dhcp_state == INIC_STA_DHCP_RENEW) {
		while (delta >= 1000000u) {
			delta -= 1000000u;
			st->dhcp_age_s++;
		}
		st->dhcp_accum_us += delta;
		if (st->dhcp_accum_us >= 1000000u) {
			st->dhcp_accum_us -= 1000000u;
			st->dhcp_age_s++;
		}
	}
	if (st->dhcp_state == INIC_STA_DHCP_BOUND) {
		if (!st->dhcp_lease)
			return;
		t1 = st->dhcp_lease / 2u;
		if (!t1)
			t1 = 1;
		if (st->dhcp_age_s >= t1)
			dhcp_renew(st);
		return;
	}
	if (st->dhcp_state == INIC_STA_DHCP_RENEW) {
		if (st->dhcp_lease && st->dhcp_age_s >= st->dhcp_lease) {
			dhcp_discover(st);
			return;
		}
		if ((inic_u32)(now_us - st->dhcp_last_us) >=
		    INIC_STA_DHCP_RETRY_US) {
			st->dhcp_retry++;
			dhcp_renew(st);
		}
		return;
	}
	if (st->dhcp_state != INIC_STA_DHCP_SELECT &&
	    st->dhcp_state != INIC_STA_DHCP_REQUEST)
		return;
	if ((inic_u32)(now_us - st->dhcp_last_us) < INIC_STA_DHCP_RETRY_US)
		return;
	st->dhcp_retry++;
	if (st->dhcp_state == INIC_STA_DHCP_SELECT)
		dhcp_discover(st);
	else
		dhcp_request(st);
}

static void arp_reply(struct inic_sta *st, const inic_u8 *eth, inic_u32 len)
{
	const inic_u8 *a = eth + 14;
	static inic_u8 r[42];
	inic_u32 have_ip = st->dhcp_state == INIC_STA_DHCP_BOUND &&
		(st->dhcp_ip[0] | st->dhcp_ip[1] | st->dhcp_ip[2] |
		 st->dhcp_ip[3]);

	if (!have_ip || len < 42 || get_be16(a + 6) != 1 ||
		inic_memcmp(a + 24, st->dhcp_ip, 4) != 0)
		return;
	inic_memcpy(r, a + 8, 6); /* requester MAC */
	inic_memcpy(r + 6, st->mac, 6);
	r[12] = 0x08;
	r[13] = 0x06;
	put_be16(r + 14, 1); /* Ethernet */
	put_be16(r + 16, 0x0800);
	r[18] = 6;
	r[19] = 4;
	put_be16(r + 20, 2); /* reply */
	inic_memcpy(r + 22, st->mac, 6);
	inic_memcpy(r + 28, st->dhcp_ip, 4);
	inic_memcpy(r + 32, a + 8, 6);
	inic_memcpy(r + 38, a + 14, 4);
	inic_sta_tx_eth(st, r, sizeof(r));
}

static void icmp_reply(struct inic_sta *st, const inic_u8 *eth, inic_u32 len)
{
	const inic_u8 *ip = eth + 14, *icmp;
	static inic_u8 r[INIC_AP_DATA_MAX];
	inic_u8 *oip = r + 14, *oicmp;
	inic_u32 ihl, tot, ilen;

	if (st->dhcp_state != INIC_STA_DHCP_BOUND || len < 14 + 20)
		return;
	if ((ip[0] >> 4) != 4)
		return;
	ihl = (inic_u32)(ip[0] & 0x0f) * 4u;
	if (ihl < 20 || len < 14 + ihl + 8 || ip[9] != 1)
		return;
	tot = get_be16(ip + 2);
	if (tot < ihl + 8 || 14 + tot > len)
		return;
	if (inic_memcmp(ip + 16, st->dhcp_ip, 4) != 0)
		return;
	icmp = ip + ihl;
	if (icmp[0] != 8 || icmp[1] != 0)
		return;
	ilen = tot - ihl;
	if (14 + 20 + ilen > sizeof(r))
		return;
	inic_memcpy(r, eth + 6, 6);
	inic_memcpy(r + 6, st->mac, 6);
	r[12] = 0x08;
	r[13] = 0x00;
	inic_memset(oip, 0, 20);
	oip[0] = 0x45;
	put_be16(oip + 2, 20 + ilen);
	oip[8] = 64;
	oip[9] = 1;
	inic_memcpy(oip + 12, st->dhcp_ip, 4);
	inic_memcpy(oip + 16, ip + 12, 4);
	put_be16(oip + 10, csum_finish(csum_add(oip, 20, 0)));
	oicmp = oip + 20;
	inic_memcpy(oicmp, icmp, ilen);
	oicmp[0] = 0; /* echo reply */
	oicmp[1] = 0;
	oicmp[2] = 0;
	oicmp[3] = 0;
	put_be16(oicmp + 2, csum_finish(csum_add(oicmp, ilen, 0)));
	inic_sta_tx_eth(st, r, 14 + 20 + ilen);
}

static void dhcp_rx(struct inic_sta *st, const inic_u8 *eth, inic_u32 len)
{
	const inic_u8 *ip, *udp, *dh, *opts, *optend;
	inic_u8 mtype = 0, got_mask = 0, got_gw = 0, got_dns = 0, got_srv = 0;
	inic_u8 mask[4] = { 0 }, gw[4] = { 0 }, dns[4] = { 0 };
	inic_u8 srv[4] = { 0 };
	inic_u32 ihl, tot, ulen, i, lease = 0;

	if (len < 14 + 20 + 8 + DHCP_FIXED_LEN || eth[12] != 0x08 ||
	    eth[13] != 0x00)
		return;
	ip = eth + 14;
	if ((ip[0] >> 4) != 4)
		return;
	ihl = (inic_u32)(ip[0] & 0x0f) * 4u;
	if (ihl < 20 || ip[9] != 17)
		return;
	tot = get_be16(ip + 2);
	if (tot < ihl + 8 || 14 + tot > len)
		return;
	udp = ip + ihl;
	if (get_be16(udp) != DHCP_SERVER_PORT ||
	    get_be16(udp + 2) != DHCP_CLIENT_PORT)
		return;
	ulen = get_be16(udp + 4);
	if (ulen < 8 + DHCP_FIXED_LEN || ihl + ulen > tot)
		return;
	dh = udp + 8;
	if (dh[0] != 2 || dh[1] != 1 || dh[2] != 6 ||
	    get_be32(dh + 4) != st->dhcp_xid ||
	    inic_memcmp(dh + 28, st->mac, 6) != 0 ||
	    get_be32(dh + 236) != 0x63825363u)
		return;

	opts = dh + DHCP_FIXED_LEN;
	optend = udp + ulen;
	for (i = 0; opts + i < optend;) {
		inic_u8 code = opts[i++];
		inic_u8 olen2;

		if (code == 0)
			continue;
		if (code == 255 || opts + i >= optend)
			break;
		olen2 = opts[i++];
		if (opts + i + olen2 > optend)
			break;
		if (code == 53 && olen2 >= 1)
			mtype = opts[i];
		else if (code == 54 && olen2 >= 4) {
			inic_memcpy(srv, opts + i, 4);
			got_srv = 1;
		} else if (code == 1 && olen2 >= 4) {
			inic_memcpy(mask, opts + i, 4);
			got_mask = 1;
		} else if (code == 3 && olen2 >= 4) {
			inic_memcpy(gw, opts + i, 4);
			got_gw = 1;
		} else if (code == 6 && olen2 >= 4) {
			inic_memcpy(dns, opts + i, 4);
			got_dns = 1;
		} else if (code == 51 && olen2 >= 4) {
			lease = get_be32(opts + i);
		}
		i += olen2;
	}
	if (!mtype)
		return;
	if (mtype == 2 && st->dhcp_state == INIC_STA_DHCP_SELECT) {
		if (!(dh[16] | dh[17] | dh[18] | dh[19]))
			return;
		inic_memcpy(st->dhcp_offer, dh + 16, 4);
		if (got_srv)
			inic_memcpy(st->dhcp_server, srv, 4);
		else
			inic_memcpy(st->dhcp_server, ip + 12, 4);
		if (got_mask)
			inic_memcpy(st->dhcp_mask, mask, 4);
		if (got_gw)
			inic_memcpy(st->dhcp_gw, gw, 4);
		if (got_dns)
			inic_memcpy(st->dhcp_dns, dns, 4);
		st->dhcp_rx++;
		dhcp_request(st);
	} else if (mtype == 5 &&
		   (st->dhcp_state == INIC_STA_DHCP_REQUEST ||
		    st->dhcp_state == INIC_STA_DHCP_BOUND ||
		    st->dhcp_state == INIC_STA_DHCP_RENEW)) {
		if (!(dh[16] | dh[17] | dh[18] | dh[19]))
			return;
		inic_memcpy(st->dhcp_ip, dh + 16, 4);
		if (got_mask)
			inic_memcpy(st->dhcp_mask, mask, 4);
		else if (!(st->dhcp_mask[0] | st->dhcp_mask[1] |
			   st->dhcp_mask[2] | st->dhcp_mask[3]))
			st->dhcp_mask[0] = st->dhcp_mask[1] = 255;
		if (got_gw)
			inic_memcpy(st->dhcp_gw, gw, 4);
		else if (!(st->dhcp_gw[0] | st->dhcp_gw[1] |
			   st->dhcp_gw[2] | st->dhcp_gw[3]))
			inic_memcpy(st->dhcp_gw, ip + 12, 4);
		if (got_dns)
			inic_memcpy(st->dhcp_dns, dns, 4);
		if (lease)
			st->dhcp_lease = lease;
		st->dhcp_state = INIC_STA_DHCP_BOUND;
		st->dhcp_age_s = 0;
		st->dhcp_accum_us = 0;
		st->dhcp_last_tick_us = st->now_us;
		st->dhcp_rx++;
	} else if (mtype == 6 &&
		   (st->dhcp_state == INIC_STA_DHCP_REQUEST ||
		    st->dhcp_state == INIC_STA_DHCP_SELECT ||
		    st->dhcp_state == INIC_STA_DHCP_RENEW)) {
		st->dhcp_rx++;
		dhcp_discover(st);
	}
}

static void sta_net_rx(struct inic_sta *st, const inic_u8 *eth, inic_u32 len)
{
	if (len < 14)
		return;
	if (eth[12] == 0x08 && eth[13] == 0x06) {
		arp_reply(st, eth, len);
	} else if (eth[12] == 0x08 && eth[13] == 0x00) {
		if (st->dhcp_enable)
			dhcp_rx(st, eth, len);
		icmp_reply(st, eth, len);
	}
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
	inic_put_le32(p + 36, st->wpa);
	inic_put_le32(p + 40, st->wpa_state);
	inic_put_le32(p + 44, st->eapol_tx);
	inic_put_le32(p + 48, st->eapol_rx);
	inic_put_le32(p + 52, st->last_status);
	inic_put_le32(p + 56, st->last_reason);
	inic_put_le32(p + 60, st->dhcp_state);
	inic_memcpy(p + 64, st->dhcp_ip, 4);
	inic_memcpy(p + 68, st->dhcp_mask, 4);
	inic_memcpy(p + 72, st->dhcp_gw, 4);
	inic_memcpy(p + 76, st->dhcp_dns, 4);
	inic_put_le32(p + 80, st->dhcp_tx);
	inic_put_le32(p + 84, st->dhcp_rx);
	inic_put_le32(p + 88, st->dhcp_lease);
	return sizeof(struct inic_sta_status_hdr);
}
