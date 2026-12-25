/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal open-system 802.11 access point (see ap.h).
 *
 * The frame formats follow IEEE 802.11-2016 clauses 9 (frame formats) and
 * 11 (MLME: authentication, association). Nothing in this file touches
 * hardware registers.
 */
#include "ap.h"
#include "crypto.h"
#include "util.h"

/* Frame control: byte 0 = version(2) | type(2) | subtype(4). */
#define FC_TYPE_MGMT 0
#define FC_TYPE_CTRL 1
#define FC_TYPE_DATA 2

#define ST_ASSOC_REQ    0
#define ST_ASSOC_RESP   1
#define ST_REASSOC_REQ  2
#define ST_REASSOC_RESP 3
#define ST_PROBE_REQ    4
#define ST_PROBE_RESP   5
#define ST_BEACON       8
#define ST_DISASSOC     10
#define ST_AUTH         11
#define ST_DEAUTH       12
#define ST_PSPOLL       10

#define MGMT_HDR_LEN 24u
#define LLC_SNAP_LEN 8u

#define EID_SSID      0
#define EID_RATES     1
#define EID_DS_PARAM  3
#define EID_TIM       5
#define EID_ERP       42
#define EID_HT_CAP    45
#define EID_EXT_RATES 50
#define EID_HT_OP     61
#define EID_WMM       221

#define CAP_ESS 0x0001u
#define CAP_PRIVACY 0x0010u
#define EID_RSN 48u
#define STATUS_INVALID_RSN 40u

#define REASON_INACTIVITY 4u
#define REASON_LEAVING 3u

#define STA_F_OFDM 0x01u /* station supports 12 Mbit/s OFDM */
#define STA_F_PS   0x02u /* station is in 802.11 power save */

#define FC_FLAG_FROMDS   0x02u /* from DS bit in FC byte 1 */
#define FC_FLAG_PM       0x10u /* power management bit in FC byte 1 */
#define FC_FLAG_MOREDATA 0x20u /* more data bit in FC byte 1 */
#define FC_FLAG_PROT     0x40u /* protected frame bit in FC byte 1 */

#define EAPOL_KEY_MAX 600u
#define WPA_KD_MAX    128u /* plaintext key data for message 3 */

/* Rates in units of 500 kbit/s; bit 7 marks a basic rate. */
static const inic_u8 rates_bg[] = { 0x82, 0x84, 0x8b, 0x96,
				    0x0c, 0x12, 0x18, 0x24 };
static const inic_u8 rates_bg_ext[] = { 0x30, 0x48, 0x60, 0x6c };
static const inic_u8 rates_a[] = { 0x8c, 0x12, 0x98, 0x24,
				   0xb0, 0x48, 0x60, 0x6c };

static const inic_u8 bcast_addr[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* RSN IE body: version 1, group CCMP, pairwise CCMP, AKM PSK, no caps. */
static const inic_u8 rsn_ie_ccmp_psk[] = {
	0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,             /* group CCMP */
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, /* pairwise CCMP */
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, /* AKM PSK */
	0x00, 0x00
};

/* RSN IE body for WPA3-Personal: AKM SAE, MFPC + MFPR required. */
static const inic_u8 rsn_ie_ccmp_sae[] = {
	0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,             /* group CCMP */
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, /* pairwise CCMP */
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x08, /* AKM SAE */
	0xc0, 0x00                          /* MFPC | MFPR */
};

static void sta_wpa_start(struct inic_ap *ap, struct inic_ap_sta *s);
static void rng_bytes(struct inic_ap *ap, inic_u8 *out, inic_u32 len);
static inic_u32 rng_seed_ctr;

/* Minimal DHCPv4 server: fixed /24 for stations attached to this BSS. */
#define INIC_AP_DHCP_BOOTP_LEN 240u
#define INIC_AP_DHCP_REPLY_LEN 300u
static const inic_u8 dhcp_server_ip[4] = { 192, 168, 4, 1 };
static const inic_u8 dhcp_netmask[4] = { 255, 255, 255, 0 };
static inic_u8 dhcp_tx[14 + 20 + 8 + INIC_AP_DHCP_REPLY_LEN];
static inic_u8 net_tx[INIC_AP_DATA_MAX];

static inic_u8 tx_scratch[INIC_AP_FRAME_MAX];
static inic_u8 beacon_scratch[INIC_AP_FRAME_MAX];
static inic_u8 eth_scratch[INIC_AP_DATA_MAX];

static int is_group(const inic_u8 *a)
{
	return a[0] & 1;
}

static int mac_eq(const inic_u8 *a, const inic_u8 *b)
{
	return inic_memcmp(a, b, 6) == 0;
}

static inic_u32 mgmt_rate(const struct inic_ap *ap)
{
	return ap->band5 ? INIC_AP_TX_RATE_OFDM_6M : INIC_AP_TX_RATE_CCK_1M;
}

/* ---- information elements ------------------------------------------ */

static inic_u8 *put_ie(inic_u8 *p, inic_u8 id, const inic_u8 *d, inic_u8 len)
{
	*p++ = id;
	*p++ = len;
	if (len)
		inic_memcpy(p, d, len);
	return p + len;
}

static inic_u8 *put_rsn_ie(const struct inic_ap *ap, inic_u8 *p)
{
	if (ap->wpa3)
		return put_ie(p, EID_RSN, rsn_ie_ccmp_sae,
			      sizeof(rsn_ie_ccmp_sae));
	return put_ie(p, EID_RSN, rsn_ie_ccmp_psk, sizeof(rsn_ie_ccmp_psk));
}

/*
 * WMM Parameter Element: QoS is required for 802.11n (HT) on Linux.
 * QoS Info = 0: U-APSD is not implemented, so stations must use legacy
 * power save (PS-Poll), which the AP supports.
 */
static const inic_u8 wmm_ie[] = {
	0x00, 0x50, 0xf2, 0x02,             /* OUI, type 2 (WMM) */
	0x01, 0x01, 0x00, 0x00,             /* subtype 1, version 1, QoS info */
	0x03, 0xa4, 0x00, 0x00,             /* AC_BE */
	0x27, 0xa4, 0x00, 0x00,             /* AC_BK */
	0x42, 0x43, 0x5e, 0x00,             /* AC_VI */
	0x62, 0x32, 0x2f, 0x00              /* AC_VO */
};

/*
 * HT Capabilities and HT Operation elements for an HT40 BSS. The station
 * sees the 40 MHz width and the secondary channel offset. Only MCS 0..7
 * are advertised: our TX path sends one spatial stream.
 */
static inic_u8 *put_ht_ies(const struct inic_ap *ap, inic_u8 *p)
{
	static const inic_u8 ht_cap[26] = {
		0x02, 0x00,             /* HT Cap Info: 20/40 MHz supported */
		0x1b,                   /* A-MPDU parameters */
		0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00,             /* HT Extended Capabilities */
		0x00, 0x00, 0x00, 0x00, /* TX Beamforming Capabilities */
		0x00                    /* ASEL Capability */
	};
	inic_u8 op[22];

	if (!ap->ht40)
		return p;
	inic_memset(op, 0, sizeof(op));
	op[0] = (inic_u8)ap->channel;
	/* Secondary channel offset (1 = above, 3 = below) and 20/40 width. */
	op[1] = ap->ht40_minus ? 0x07 : 0x05;
	p = put_ie(p, EID_HT_CAP, ht_cap, sizeof(ht_cap));
	p = put_ie(p, EID_HT_OP, op, sizeof(op));
	return p;
}

/* Check an RSN IE body for group CCMP, pairwise CCMP and AKM PSK. */
static int rsn_ccmp_psk_ok(const inic_u8 *r, inic_u8 len)
{
	if (!r || len < 20)
		return 0;
	if (r[0] != 1 || r[1] != 0) /* version 1 */
		return 0;
	if (r[2] != 0x00 || r[3] != 0x0f || r[4] != 0xac || r[5] != 0x04)
		return 0;
	if (r[6] != 1 || r[7] != 0) /* one pairwise suite */
		return 0;
	if (r[8] != 0x00 || r[9] != 0x0f || r[10] != 0xac || r[11] != 0x04)
		return 0;
	if (r[12] != 1 || r[13] != 0) /* one AKM suite */
		return 0;
	if (r[14] != 0x00 || r[15] != 0x0f || r[16] != 0xac || r[17] != 0x02)
		return 0;
	return 1;
}

/* Check an RSN IE for CCMP and AKM SAE with MFPC + MFPR set. */
static int rsn_ccmp_sae_ok(const inic_u8 *r, inic_u8 len)
{
	if (!r || len < 20)
		return 0;
	if (r[0] != 1 || r[1] != 0)
		return 0;
	if (r[2] != 0x00 || r[3] != 0x0f || r[4] != 0xac || r[5] != 0x04)
		return 0;
	if (r[6] != 1 || r[7] != 0)
		return 0;
	if (r[8] != 0x00 || r[9] != 0x0f || r[10] != 0xac || r[11] != 0x04)
		return 0;
	if (r[12] != 1 || r[13] != 0)
		return 0;
	if (r[14] != 0x00 || r[15] != 0x0f || r[16] != 0xac || r[17] != 0x08)
		return 0;
	if ((r[18] & 0xc0) != 0xc0)
		return 0;
	return 1;
}

/*
 * Find an element. Returns a pointer to its body or NULL; a truncated
 * element list ends the search instead of reading past the buffer.
 */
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

static int rate_in(const inic_u8 *tab, inic_u32 n, inic_u8 r)
{
	inic_u32 i;

	for (i = 0; i < n; i++)
		if ((tab[i] & 0x7f) == r)
			return 1;
	return 0;
}

static int ap_rate_known(const struct inic_ap *ap, inic_u8 r)
{
	if (ap->band5)
		return rate_in(rates_a, sizeof(rates_a), r);
	return rate_in(rates_bg, sizeof(rates_bg), r) ||
	       rate_in(rates_bg_ext, sizeof(rates_bg_ext), r);
}

/*
 * Scan the rate elements of an (re)association request. Returns the number
 * of rates in common with the BSS and sets *flags (STA_F_*).
 */
static inic_u32 scan_rates(const struct inic_ap *ap, const inic_u8 *ie,
			   inic_u32 len, inic_u8 *flags)
{
	static const inic_u8 ids[2] = { EID_RATES, EID_EXT_RATES };
	inic_u32 common = 0, k, i;

	*flags = 0;
	for (k = 0; k < 2; k++) {
		inic_u8 rl = 0;
		const inic_u8 *r = find_ie(ie, len, ids[k], &rl);

		if (!r)
			continue;
		for (i = 0; i < rl; i++) {
			inic_u8 v = r[i] & 0x7f;

			if (ap_rate_known(ap, v))
				common++;
			if (v == 0x18)
				*flags |= STA_F_OFDM;
		}
	}
	return common;
}

/* ---- frame builders -------------------------------------------------- */

static inic_u8 *put_mgmt_hdr(const struct inic_ap *ap, inic_u8 *b,
			     inic_u8 subtype, const inic_u8 *da)
{
	b[0] = (inic_u8)(subtype << 4);
	b[1] = 0;
	b[2] = 0; /* duration is filled in by the MAC */
	b[3] = 0;
	inic_memcpy(b + 4, da, 6);
	inic_memcpy(b + 10, ap->mac, 6);
	inic_memcpy(b + 16, ap->mac, 6); /* BSSID */
	b[22] = 0; /* sequence control, see ap_set_seq() */
	b[23] = 0;
	return b + MGMT_HDR_LEN;
}

static void ap_set_seq(struct inic_ap *ap, inic_u8 *frame)
{
	ap->seq = (inic_u16)((ap->seq + 1) & 0x0fff);
	inic_put_le16(frame + 22, (inic_u16)(ap->seq << 4));
}

inic_u32 inic_ap_build_beacon(const struct inic_ap *ap, inic_u8 *buf,
			      inic_u32 max, int probe_resp,
			      const inic_u8 *da)
{
	inic_u8 *p;
	inic_u8 tmp[4];
	inic_u8 tim[6];
	inic_u32 i, tim_len = 3; /* fixed bitmap (AID 1..16): stable TIM layout */

	if (max < 128)
		return 0;
	p = put_mgmt_hdr(ap, buf, probe_resp ? ST_PROBE_RESP : ST_BEACON,
			 probe_resp ? da : bcast_addr);
	inic_memset(p, 0, 8); /* timestamp, inserted by hardware */
	p += 8;
	inic_put_le16(p, (inic_u16)ap->beacon_int);
	p += 2;
	inic_put_le16(p, (inic_u16)(CAP_ESS | (ap->wpa ? CAP_PRIVACY : 0)));
	p += 2;

	if (ap->hidden && !probe_resp)
		p = put_ie(p, EID_SSID, ap->ssid, 0);
	else
		p = put_ie(p, EID_SSID, ap->ssid, ap->ssid_len);

	if (ap->band5) {
		p = put_ie(p, EID_RATES, rates_a, sizeof(rates_a));
	} else {
		p = put_ie(p, EID_RATES, rates_bg, sizeof(rates_bg));
		tmp[0] = (inic_u8)ap->channel;
		p = put_ie(p, EID_DS_PARAM, tmp, 1);
	}
	if (!probe_resp) {
		/*
		 * TIM: AID n is bit n in the partial virtual bitmap. AID 1 is
		 * byte 0 bit 1; the first bitmap byte is always present.
		 */
		inic_memset(tim, 0, sizeof(tim));
		tim[0] = 0; /* DTIM count: every beacon is a DTIM */
		tim[1] = 1; /* DTIM period */
		/* Bitmap control: offset 0, bit 0 = group traffic buffered. */
		tim[2] = ap->group_count ? 1 : 0;
		for (i = 0; i < INIC_AP_MAX_STA; i++) {
			inic_u32 aid, byte, bit;

			if (!ap->sta[i].ps_count)
				continue;
			aid = i + 1;
			byte = aid >> 3;
			bit = aid & 7;
			if (byte >= 3)
				continue;
			tim[3 + byte] |= (inic_u8)(1u << bit);
			if (byte + 1 > tim_len)
				tim_len = byte + 1;
		}
		p = put_ie(p, EID_TIM, tim, (inic_u8)(3 + tim_len));
	}
	if (!ap->band5) {
		tmp[0] = 0x04; /* WLAN_ERP_BARKER_PREAMBLE: long preamble only */
		p = put_ie(p, EID_ERP, tmp, 1);
		p = put_ie(p, EID_EXT_RATES, rates_bg_ext,
			   sizeof(rates_bg_ext));
	}
	p = put_ht_ies(ap, p);
	if (ap->ht40)
		p = put_ie(p, EID_WMM, wmm_ie, sizeof(wmm_ie));
	if (ap->wpa)
		p = put_rsn_ie(ap, p);
	return (inic_u32)(p - buf);
}

static void ap_refresh_beacon(struct inic_ap *ap)
{
	inic_u32 n;

	if (!ap->running || !ap->ops.beacon_set)
		return;
	n = inic_ap_build_beacon(ap, beacon_scratch, sizeof(beacon_scratch), 0,
				 (const inic_u8 *)0);
	if (n)
		ap->ops.beacon_set(beacon_scratch, n, ap->beacon_int, ap->band5);
}

/* Rewrite only the TIM element in the installed beacon; do not restart TBTT. */
static void ap_tim_sync(struct inic_ap *ap)
{
	inic_u8 *p, *end;
	inic_u32 n;

	if (!ap->running)
		return;
	n = inic_ap_build_beacon(ap, beacon_scratch, sizeof(beacon_scratch), 0,
				 (const inic_u8 *)0);
	if (!n)
		return;
	p = beacon_scratch + MGMT_HDR_LEN + 12;
	end = beacon_scratch + n;
	while (p + 2 <= end && p + 2 + p[1] <= end) {
		if (p[0] == EID_TIM && ap->ops.beacon_tim) {
			ap->ops.beacon_tim((inic_u32)(p + 2 - beacon_scratch),
					   p + 2, p[1]);
			return;
		}
		p += 2 + p[1];
	}
}

static int ap_send_mgmt(struct inic_ap *ap, inic_u32 len, inic_u32 flags)
{
	ap_set_seq(ap, tx_scratch);
	if (!ap->ops.tx)
		return -4;
	return ap->ops.tx(tx_scratch, len, mgmt_rate(ap), flags);
}

static void send_auth_body(struct inic_ap *ap, const inic_u8 *da, inic_u16 alg,
			   inic_u16 seq, inic_u16 status,
			   const inic_u8 *body, inic_u32 blen)
{
	inic_u8 *p = put_mgmt_hdr(ap, tx_scratch, ST_AUTH, da);

	inic_put_le16(p, alg);
	inic_put_le16(p + 2, seq);
	inic_put_le16(p + 4, status);
	if (blen)
		inic_memcpy(p + 6, body, blen);
	ap_send_mgmt(ap, MGMT_HDR_LEN + 6 + blen, INIC_WIFI_TXF_ACK);
}

static void send_auth(struct inic_ap *ap, const inic_u8 *da, inic_u16 alg,
		      inic_u16 seq, inic_u16 status)
{
	send_auth_body(ap, da, alg, seq, status, (const inic_u8 *)0, 0);
}

static void send_assoc_resp(struct inic_ap *ap, const inic_u8 *da,
			    int reassoc, inic_u16 status, inic_u16 aid)
{
	inic_u8 *p = put_mgmt_hdr(ap, tx_scratch,
				  reassoc ? ST_REASSOC_RESP : ST_ASSOC_RESP,
				  da);

	inic_put_le16(p, (inic_u16)(CAP_ESS | (ap->wpa ? CAP_PRIVACY : 0)));
	inic_put_le16(p + 2, status);
	inic_put_le16(p + 4, status ? 0 : (inic_u16)(aid | 0xc000u));
	p += 6;
	if (ap->band5) {
		p = put_ie(p, EID_RATES, rates_a, sizeof(rates_a));
	} else {
		p = put_ie(p, EID_RATES, rates_bg, sizeof(rates_bg));
		p = put_ie(p, EID_EXT_RATES, rates_bg_ext,
			   sizeof(rates_bg_ext));
	}
	if (!status)
		p = put_ht_ies(ap, p);
	if (!status && ap->ht40)
		p = put_ie(p, EID_WMM, wmm_ie, sizeof(wmm_ie));
	if (ap->wpa)
		p = put_rsn_ie(ap, p);
	ap_send_mgmt(ap, (inic_u32)(p - tx_scratch), INIC_WIFI_TXF_ACK);
}

static void send_deauth(struct inic_ap *ap, const inic_u8 *da, inic_u16 reason)
{
	inic_u8 *p = put_mgmt_hdr(ap, tx_scratch, ST_DEAUTH, da);

	inic_put_le16(p, reason);
	ap_send_mgmt(ap, MGMT_HDR_LEN + 2,
		     is_group(da) ? 0 : INIC_WIFI_TXF_ACK);
}

/* ---- station table --------------------------------------------------- */

static struct inic_ap_sta *sta_find(struct inic_ap *ap, const inic_u8 *mac)
{
	inic_u32 i;

	for (i = 0; i < INIC_AP_MAX_STA; i++)
		if (ap->sta[i].state && mac_eq(ap->sta[i].mac, mac))
			return &ap->sta[i];
	return (struct inic_ap_sta *)0;
}

/*
 * Return the entry of a known station or a new one. When the table is
 * full the least recently used station that never finished association
 * is evicted; associated stations are never evicted.
 */
static struct inic_ap_sta *sta_alloc(struct inic_ap *ap, const inic_u8 *mac)
{
	struct inic_ap_sta *s = sta_find(ap, mac), *victim = (void *)0;
	inic_u32 i;

	if (s)
		return s;
	for (i = 0; i < INIC_AP_MAX_STA; i++) {
		if (!ap->sta[i].state) {
			victim = &ap->sta[i];
			break;
		}
		if (ap->sta[i].state == INIC_AP_STA_AUTH &&
		    (!victim || ap->sta[i].last_us < victim->last_us))
			victim = &ap->sta[i];
	}
	if (!victim)
		return victim;
	inic_memset(victim, 0, sizeof(*victim));
	inic_memcpy(victim->mac, mac, 6);
	return victim;
}

static inic_u16 sta_aid(const struct inic_ap *ap, const struct inic_ap_sta *s)
{
	return (inic_u16)((s - ap->sta) + 1);
}

/* ---- management frames ----------------------------------------------- */

static void rx_probe_req(struct inic_ap *ap, const inic_u8 *f, inic_u32 len)
{
	const inic_u8 *ie = f + MGMT_HDR_LEN;
	inic_u32 ielen = len - MGMT_HDR_LEN, n;
	inic_u8 sl = 0;
	const inic_u8 *ssid;

	if (!is_group(f + 4) && !mac_eq(f + 4, ap->mac))
		return;
	if (!is_group(f + 16) && !mac_eq(f + 16, ap->mac))
		return;
	if (is_group(f + 10))
		return;

	ssid = find_ie(ie, ielen, EID_SSID, &sl);
	if (ssid && sl) {
		if (sl != ap->ssid_len || inic_memcmp(ssid, ap->ssid, sl))
			return;
	} else if (ap->hidden) {
		return; /* a hidden BSS does not answer wildcard probes */
	}

	n = inic_ap_build_beacon(ap, tx_scratch, sizeof(tx_scratch), 1, f + 10);
	if (!n)
		return;
	ap_send_mgmt(ap, n, INIC_WIFI_TXF_ACK | INIC_WIFI_TXF_TS);
}

static void rx_auth_sae_commit(struct inic_ap *ap, const inic_u8 *sa,
			       const inic_u8 *f, inic_u32 len)
{
	const inic_u8 *p = f + MGMT_HDR_LEN + 6;
	struct inic_ap_sta *s;
	inic_u8 rnd[96], body[98];

	if (len < MGMT_HDR_LEN + 6 + 98)
		return;
	if (inic_get_le16(p) != 19) { /* finite cyclic group 19 (P-256) */
		send_auth(ap, sa, 3, 1, IEEE80211_STATUS_UNSPECIFIED);
		return;
	}
	s = sta_alloc(ap, sa);
	if (!s) {
		send_auth(ap, sa, 3, 1, IEEE80211_STATUS_AP_FULL);
		return;
	}
	/* Retransmitted commit: resend the same AP commit. */
	if (s->state == INIC_AP_STA_AUTH && !s->sae_done &&
	    inic_memcmp(s->sae.peer_scalar, p + 2, 32) == 0 &&
	    inic_memcmp(s->sae.peer_x, p + 34, 32) == 0 &&
	    inic_memcmp(s->sae.peer_y, p + 66, 32) == 0) {
		body[0] = 19;
		body[1] = 0;
		inic_memcpy(body + 2, s->sae.own_scalar, 32);
		inic_memcpy(body + 34, s->sae.own_x, 32);
		inic_memcpy(body + 66, s->sae.own_y, 32);
		send_auth_body(ap, sa, 3, 1, IEEE80211_STATUS_SUCCESS, body, 98);
		return;
	}
	s->state = INIC_AP_STA_AUTH;
	s->flags = 0;
	s->ps_count = 0;
	s->ps_head = 0;
	s->wpa_state = 0;
	s->wpa_retries = 0;
	s->sae_done = 0;
	s->sae_derived = 0;
	inic_memset(s->tk, 0, sizeof(s->tk));
	rng_bytes(ap, rnd, sizeof(rnd));
	if (inic_sae_start(&s->sae, ap->mac, sa, ap->pass, ap->pass_len,
			   rnd, sizeof(rnd))) {
		inic_memset(s, 0, sizeof(*s));
		send_auth(ap, sa, 3, 1, IEEE80211_STATUS_UNSPECIFIED);
		return;
	}
	inic_memcpy(s->sae.peer_scalar, p + 2, 32);
	inic_memcpy(s->sae.peer_x, p + 34, 32);
	inic_memcpy(s->sae.peer_y, p + 66, 32);
	s->last_us = ap->now_us;
	ap_refresh_beacon(ap);
	body[0] = 19;
	body[1] = 0;
	inic_memcpy(body + 2, s->sae.own_scalar, 32);
	inic_memcpy(body + 34, s->sae.own_x, 32);
	inic_memcpy(body + 66, s->sae.own_y, 32);
	send_auth_body(ap, sa, 3, 1, IEEE80211_STATUS_SUCCESS, body, 98);
}

static void rx_auth_sae_confirm(struct inic_ap *ap, const inic_u8 *sa,
				const inic_u8 *f, inic_u32 len)
{
	const inic_u8 *p = f + MGMT_HDR_LEN + 6;
	struct inic_ap_sta *s;
	inic_u8 body[34];

	if (len < MGMT_HDR_LEN + 6 + 34)
		return;
	if (inic_get_le16(f + MGMT_HDR_LEN + 4) != IEEE80211_STATUS_SUCCESS)
		return;
	s = sta_find(ap, sa);
	if (!s || s->state != INIC_AP_STA_AUTH)
		return;
	if (s->sae_done) {
		/* Retransmitted confirm after our success response. */
		body[0] = 1;
		body[1] = 0;
		inic_sae_confirm(&s->sae, body + 2);
		send_auth_body(ap, sa, 3, 2, IEEE80211_STATUS_SUCCESS, body, 34);
		return;
	}
	if (!s->sae_derived) {
		if (inic_sae_derive(&s->sae, s->sae.peer_scalar, s->sae.peer_x,
				    s->sae.peer_y)) {
			send_auth(ap, sa, 3, 2, 15);
			return;
		}
		s->sae_derived = 1;
	}
	if (inic_sae_check_confirm(&s->sae, p, 34)) {
		send_auth(ap, sa, 3, 2, 15); /* challenge failure */
		return;
	}
	body[0] = 1;
	body[1] = 0;
	inic_sae_confirm(&s->sae, body + 2);
	s->sae_done = 1;
	s->last_us = ap->now_us;
	send_auth_body(ap, sa, 3, 2, IEEE80211_STATUS_SUCCESS, body, 34);
}

static void rx_auth_sae(struct inic_ap *ap, const inic_u8 *sa,
			const inic_u8 *f, inic_u32 len)
{
	inic_u16 seq = inic_get_le16(f + MGMT_HDR_LEN + 2);

	if (inic_get_le16(f + MGMT_HDR_LEN + 4) != IEEE80211_STATUS_SUCCESS)
		return;
	if (seq == 1)
		rx_auth_sae_commit(ap, sa, f, len);
	else if (seq == 2)
		rx_auth_sae_confirm(ap, sa, f, len);
}

static void rx_auth(struct inic_ap *ap, const inic_u8 *f, inic_u32 len)
{
	const inic_u8 *sa = f + 10;
	struct inic_ap_sta *s;
	inic_u16 alg, seq;

	if (len < MGMT_HDR_LEN + 6)
		return;
	alg = inic_get_le16(f + MGMT_HDR_LEN);
	seq = inic_get_le16(f + MGMT_HDR_LEN + 2);

	if (ap->wpa3) {
		if (alg != 3) {
			send_auth(ap, sa, alg, 2, IEEE80211_STATUS_AUTH_ALG);
			return;
		}
		rx_auth_sae(ap, sa, f, len);
		return;
	}
	if (alg != 0) {
		send_auth(ap, sa, alg, 2, IEEE80211_STATUS_AUTH_ALG);
		return;
	}
	if (seq != 1) {
		send_auth(ap, sa, alg, 2, IEEE80211_STATUS_AUTH_SEQ);
		return;
	}
	s = sta_alloc(ap, sa);
	if (!s) {
		send_auth(ap, sa, alg, 2, IEEE80211_STATUS_AP_FULL);
		return;
	}
	s->state = INIC_AP_STA_AUTH; /* a new auth also drops an old assoc */
	s->flags = 0;
	s->ps_count = 0;
	s->ps_head = 0;
	s->wpa_state = 0;
	s->wpa_retries = 0;
	s->sae_done = 0;
	inic_memset(s->tk, 0, sizeof(s->tk));
	s->last_us = ap->now_us;
	ap_refresh_beacon(ap);
	send_auth(ap, sa, 0, 2, IEEE80211_STATUS_SUCCESS);
}

static void rx_assoc_req(struct inic_ap *ap, const inic_u8 *f, inic_u32 len,
			 int reassoc)
{
	const inic_u8 *sa = f + 10;
	inic_u32 off = MGMT_HDR_LEN + 4 + (reassoc ? 6 : 0);
	struct inic_ap_sta *s = sta_find(ap, sa);
	const inic_u8 *ssid;
	inic_u8 sl = 0, flags = 0;

	if (len < off)
		return;
	if (!s) {
		/* Class 2 frame from a station that never authenticated. */
		send_deauth(ap, sa, IEEE80211_REASON_CLASS2);
		return;
	}

	ssid = find_ie(f + off, len - off, EID_SSID, &sl);
	if (!ssid || sl != ap->ssid_len || inic_memcmp(ssid, ap->ssid, sl)) {
		send_assoc_resp(ap, sa, reassoc, IEEE80211_STATUS_UNSPECIFIED,
				0);
		return;
	}
	if (!scan_rates(ap, f + off, len - off, &flags)) {
		send_assoc_resp(ap, sa, reassoc, IEEE80211_STATUS_RATES, 0);
		return;
	}
	if (ap->wpa3 && !s->sae_done) {
		send_assoc_resp(ap, sa, reassoc, IEEE80211_STATUS_UNSPECIFIED, 0);
		return;
	}
	if (ap->wpa) {
		inic_u8 rl = 0;
		const inic_u8 *r = find_ie(f + off, len - off, EID_RSN, &rl);

		if (!r || !(ap->wpa3 ? rsn_ccmp_sae_ok(r, rl) :
			       rsn_ccmp_psk_ok(r, rl))) {
			send_assoc_resp(ap, sa, reassoc, STATUS_INVALID_RSN, 0);
			return;
		}
	}
	s->state = INIC_AP_STA_ASSOC;
	s->flags = flags;
	s->ps_count = 0;
	s->ps_head = 0;
	s->wpa_state = 0;
	s->last_us = ap->now_us;
	ap_refresh_beacon(ap);
	send_assoc_resp(ap, sa, reassoc, IEEE80211_STATUS_SUCCESS,
			sta_aid(ap, s));
	if (ap->wpa)
		sta_wpa_start(ap, s);
}

static void rx_mgmt(struct inic_ap *ap, const inic_u8 *f, inic_u32 len)
{
	inic_u8 sub = (inic_u8)(f[0] >> 4);
	struct inic_ap_sta *s;

	ap->rx_mgmt++;
	if (len < MGMT_HDR_LEN)
		return;
	if (sub == ST_PROBE_REQ) {
		rx_probe_req(ap, f, len);
		return;
	}
	/* Everything else must be addressed to this BSS. */
	if (!mac_eq(f + 4, ap->mac) || !mac_eq(f + 16, ap->mac) ||
	    is_group(f + 10))
		return;

	switch (sub) {
	case ST_AUTH:
		rx_auth(ap, f, len);
		break;
	case ST_ASSOC_REQ:
		rx_assoc_req(ap, f, len, 0);
		break;
	case ST_REASSOC_REQ:
		rx_assoc_req(ap, f, len, 1);
		break;
	case ST_DEAUTH:
		s = sta_find(ap, f + 10);
		if (s) {
			inic_memset(s, 0, sizeof(*s));
			ap_refresh_beacon(ap);
		}
		break;
	case ST_DISASSOC:
		s = sta_find(ap, f + 10);
		if (s && s->state == INIC_AP_STA_ASSOC) {
			s->state = INIC_AP_STA_AUTH;
			s->flags &= (inic_u8)~STA_F_PS;
			s->ps_count = 0;
			s->ps_head = 0;
			s->wpa_state = 0;
			s->wpa_retries = 0;
			inic_memset(s->tk, 0, sizeof(s->tk));
			ap_refresh_beacon(ap);
		}
		break;
	default:
		break;
	}
}

/* ---- power save queue ------------------------------------------------ */

static int sta_ps_push(struct inic_ap_sta *s, const inic_u8 *frame,
		       inic_u32 len, inic_u32 rate, inic_u32 flags)
{
	struct inic_ap_ps_frame *q;

	if (len > INIC_AP_FRAME_MAX || s->ps_count >= INIC_AP_PS_DEPTH)
		return -1;
	q = &s->ps[(s->ps_head + s->ps_count) % INIC_AP_PS_DEPTH];
	q->len = len;
	q->rate = rate;
	q->flags = flags;
	inic_memcpy(q->data, frame, len);
	s->ps_count++;
	return 0;
}

/* Send the oldest buffered frame; set More Data when more remain. */
static int sta_ps_send_one(struct inic_ap *ap, struct inic_ap_sta *s)
{
	struct inic_ap_ps_frame *q;
	int rc;

	if (!s->ps_count)
		return 0;
	q = &s->ps[s->ps_head];
	if (s->ps_count > 1)
		q->data[1] |= FC_FLAG_MOREDATA;
	else
		q->data[1] &= (inic_u8)~FC_FLAG_MOREDATA;
	rc = ap->ops.tx ? ap->ops.tx(q->data, q->len, q->rate, q->flags) : -4;
	s->ps_head = (inic_u8)((s->ps_head + 1) % INIC_AP_PS_DEPTH);
	s->ps_count--;
	if (rc) {
		ap->dropped++;
		return -4;
	}
	ap->tx_data++;
	s->tx_frames++;
	return 0;
}

static void sta_ps_flush(struct inic_ap *ap, struct inic_ap_sta *s)
{
	while (s->ps_count)
		sta_ps_send_one(ap, s);
}

/* ---- group (broadcast/multicast) queue for DTIM ---------------------- */

static int sta_any_ps(const struct inic_ap *ap)
{
	inic_u32 i;

	for (i = 0; i < INIC_AP_MAX_STA; i++)
		if (ap->sta[i].state == INIC_AP_STA_ASSOC &&
		    (ap->sta[i].flags & STA_F_PS))
			return 1;
	return 0;
}

static int group_push(struct inic_ap *ap, const inic_u8 *frame, inic_u32 len,
		      inic_u32 rate, inic_u32 flags)
{
	struct inic_ap_ps_frame *q;

	if (len > INIC_AP_FRAME_MAX || ap->group_count >= INIC_AP_GROUP_DEPTH)
		return -1;
	q = &ap->group[(ap->group_head + ap->group_count) % INIC_AP_GROUP_DEPTH];
	q->len = len;
	q->rate = rate;
	q->flags = flags;
	inic_memcpy(q->data, frame, len);
	ap->group_count++;
	return 0;
}

static void group_send_one(struct inic_ap *ap)
{
	struct inic_ap_ps_frame *q;
	int rc;

	if (!ap->group_count)
		return;
	q = &ap->group[ap->group_head];
	rc = ap->ops.tx ? ap->ops.tx(q->data, q->len, q->rate, q->flags) : -4;
	ap->group_head = (inic_u8)((ap->group_head + 1) % INIC_AP_GROUP_DEPTH);
	ap->group_count--;
	if (rc) {
		ap->dropped++;
		return;
	}
	ap->tx_data++;
}

static void group_flush(struct inic_ap *ap)
{
	while (ap->group_count)
		group_send_one(ap);
}

/* ---- data frames ----------------------------------------------------- */

static inic_u32 be16(const inic_u8 *p)
{
	return ((inic_u32)p[0] << 8) | p[1];
}

static void put_be16(inic_u8 *p, inic_u32 v)
{
	p[0] = (inic_u8)(v >> 8);
	p[1] = (inic_u8)v;
}

static void put_be32(inic_u8 *p, inic_u32 v)
{
	p[0] = (inic_u8)(v >> 24);
	p[1] = (inic_u8)(v >> 16);
	p[2] = (inic_u8)(v >> 8);
	p[3] = (inic_u8)v;
}

static inic_u32 ip_csum(const inic_u8 *p, inic_u32 len)
{
	inic_u32 sum = 0;

	while (len > 1) {
		sum += be16(p);
		p += 2;
		len -= 2;
	}
	if (len)
		sum += (inic_u32)p[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffu) + (sum >> 16);
	return (~sum) & 0xffffu;
}

/* ---- WPA2-PSK (CCMP) -------------------------------------------------- */

static void replay_inc(inic_u8 r[8])
{
	int i;

	for (i = 7; i >= 0; i--) {
		r[i]++;
		if (r[i])
			break;
	}
}

static inic_u32 ap_data_rate(const struct inic_ap *ap,
			     const struct inic_ap_sta *s)
{
	if (ap->ht40)
		return INIC_AP_TX_RATE_HT_MCS(7);
	return (ap->band5 || (s && (s->flags & STA_F_OFDM))) ?
	       INIC_AP_TX_RATE_OFDM_12M : 3u /* CCK 11M */;
}

/* ---- entropy pool for nonces and GTK ------------------------------- */

/* Mix one word into the entropy pool. */
static void rng_add(struct inic_ap *ap, inic_u32 v)
{
	inic_u32 x = ap->rng[0] ^ v ^ (ap->rng_ctr++ * 2654435761u);
	inic_u32 i;

	for (i = 0; i < 8; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		ap->rng[i] = ((ap->rng[i] << 7) | (ap->rng[i] >> 25)) ^ x;
	}
}

/* Seed the pool from the BSS parameters and a process counter. */
static void rng_seed(struct inic_ap *ap)
{
	inic_u32 i;

	rng_seed_ctr++;
	for (i = 0; i < 8; i++)
		ap->rng[i] = 0x9e3779b9u * (i + 1) ^
			     ((inic_u32)ap->mac[i % 6] << (8 * (i & 3))) ^
			     ((inic_u32)ap->ssid[i % ap->ssid_len] << (i & 7));
	ap->rng_ctr = rng_seed_ctr;
	rng_add(ap, rng_seed_ctr);
	rng_add(ap, ap->now_us);
	rng_add(ap, ap->nonce_ctr);
}

/* Fill out with SHA-1 output of the pool; len is 1..32 bytes. */
static void rng_bytes(struct inic_ap *ap, inic_u8 *out, inic_u32 len)
{
	inic_u8 buf[40], h[20];
	inic_u32 i;

	while (len) {
		inic_u32 n = len > 20 ? 20 : len;

		for (i = 0; i < 8; i++)
			inic_memcpy(buf + i * 4, &ap->rng[i], 4);
		ap->rng_ctr++;
		inic_memcpy(buf + 32, &ap->rng_ctr, 4);
		inic_memcpy(buf + 36, &ap->now_us, 4);
		inic_sha1(buf, 40, h);
		for (i = 0; i < 5; i++) {
			inic_u32 w;

			inic_memcpy(&w, h + i * 4, 4);
			ap->rng[i] ^= w;
		}
		inic_memcpy(out, h, n);
		out += n;
		len -= n;
	}
}

static void make_anonce(struct inic_ap *ap, struct inic_ap_sta *s)
{
	ap->nonce_ctr++;
	rng_add(ap, ap->nonce_ctr);
	rng_bytes(ap, s->anonce, 32);
}

static void new_gtk(struct inic_ap *ap, inic_u8 out[16])
{
	rng_bytes(ap, out, 16);
}

static void new_igtk(struct inic_ap *ap, inic_u8 out[16])
{
	rng_bytes(ap, out, 16);
}

/* Append the GTK KDE (24 bytes: 00-0f-ac:1, key id, reserved, GTK). */
static inic_u8 *put_gtk_kde(struct inic_ap *ap, inic_u8 *p)
{
	*p++ = 0xdd;
	*p++ = 22;
	*p++ = 0x00;
	*p++ = 0x0f;
	*p++ = 0xac;
	*p++ = 0x01;
	*p++ = (inic_u8)(ap->gtk_keyid & 3);
	*p++ = 0;
	inic_memcpy(p, ap->gtk, 16);
	return p + 16;
}

/* Append the IGTK KDE (30 bytes: 00-0f-ac:9, key id LE16, IPN, IGTK). */
static inic_u8 *put_igtk_kde(const struct inic_ap *ap, inic_u8 *p)
{
	*p++ = 0xdd;
	*p++ = 28;
	*p++ = 0x00;
	*p++ = 0x0f;
	*p++ = 0xac;
	*p++ = 0x09;
	*p++ = (inic_u8)(ap->igtk_keyid & 0x0f);
	*p++ = 0;
	inic_memset(p, 0, 6); /* IPN */
	p += 6;
	inic_memcpy(p, ap->igtk, 16);
	return p + 16;
}

static void derive_ptk(struct inic_ap *ap, struct inic_ap_sta *s)
{
	inic_u8 data[76], ptk[48];
	const inic_u8 *a = ap->mac, *b = s->mac;
	const inic_u8 *n1 = s->anonce, *n2 = s->snonce, *t;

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
	if (ap->wpa3)
		inic_sha256_prf(s->sae.pmk, 32, "Pairwise key expansion",
				data, 76, ptk, 48);
	else
		inic_sha1_prf(ap->pmk, 32, "Pairwise key expansion", data, 76,
			      ptk, 48);
	inic_memcpy(s->kck, ptk, 16);
	inic_memcpy(s->kek, ptk + 16, 16);
	inic_memcpy(s->tk, ptk + 32, 16);
}

static inic_u32 eapol_format(const struct inic_ap *ap, struct inic_ap_sta *s,
			     inic_u8 *e, inic_u16 key_info, inic_u16 key_len,
			     const inic_u8 *replay, const inic_u8 *nonce,
			     const inic_u8 *kd, inic_u32 kdlen, int add_mic)
{
	inic_u8 hash[20], mic[16];
	inic_u32 total;

	if (99 + kdlen > EAPOL_KEY_MAX)
		return 0;
	inic_memset(e, 0, 99 + kdlen);
	e[0] = 2; /* EAPOL version 2 */
	e[1] = 3; /* EAPOL-Key */
	put_be16(e + 2, 95 + kdlen);
	e[4] = 2; /* RSN key descriptor */
	put_be16(e + 5, key_info);
	put_be16(e + 7, key_len); /* key length (16 for pairwise CCMP) */
	inic_memcpy(e + 9, replay, 8);
	if (nonce)
		inic_memcpy(e + 17, nonce, 32);
	put_be16(e + 97, kdlen);
	if (kdlen)
		inic_memcpy(e + 99, kd, kdlen);
	total = 99 + kdlen;
	if (add_mic) {
		if (ap->wpa3) {
			inic_aes_cmac(s->kck, e, total, mic);
			inic_memcpy(e + 81, mic, 16);
		} else {
			inic_hmac_sha1(s->kck, 16, e, total, hash);
			inic_memcpy(e + 81, hash, 16);
		}
	}
	return total;
}

static void ap_eapol_send(struct inic_ap *ap, struct inic_ap_sta *s,
			  const inic_u8 *e, inic_u32 total, int protect)
{
	static inic_u8 plain[LLC_SNAP_LEN + EAPOL_KEY_MAX];
	inic_u8 *b = tx_scratch;
	inic_u32 i, hdrlen, plen, flen;

	plen = LLC_SNAP_LEN + total;
	hdrlen = ap->ht40 ? MGMT_HDR_LEN + 2 : MGMT_HDR_LEN;
	if (plen > sizeof(plain) ||
	    hdrlen + 8 + plen + 8 > INIC_AP_FRAME_MAX)
		return;
	b[0] = ap->ht40 ? 0x88 : 0x08; /* QoS data when WMM is active */
	b[1] = FC_FLAG_FROMDS | (protect ? FC_FLAG_PROT : 0);
	b[2] = 0;
	b[3] = 0;
	inic_memcpy(b + 4, s->mac, 6);
	inic_memcpy(b + 10, ap->mac, 6);
	inic_memcpy(b + 16, ap->mac, 6);
	ap_set_seq(ap, b);
	if (ap->ht40) {
		b[24] = 0; /* QoS control: TID 0 */
		b[25] = 0;
	}
	for (i = 0; i < LLC_SNAP_LEN; i++)
		plain[i] = (i < 6) ? (i < 2 ? 0xaa : (i == 2 ? 0x03 : 0x00)) :
				    (i == 6 ? 0x88 : 0x8e);
	inic_memcpy(plain + LLC_SNAP_LEN, e, total);
	if (!protect) {
		inic_memcpy(b + hdrlen, plain, plen);
		flen = hdrlen + plen;
	} else {
		inic_u8 *ccmp = b + hdrlen;

		for (i = 6; i > 0; i--) {
			s->tx_pn[i - 1]++;
			if (s->tx_pn[i - 1])
				break;
		}
		ccmp[0] = s->tx_pn[5];
		ccmp[1] = s->tx_pn[4];
		ccmp[2] = 0;
		ccmp[3] = 0x20; /* ExtIV, key id 0 */
		ccmp[4] = s->tx_pn[3];
		ccmp[5] = s->tx_pn[2];
		ccmp[6] = s->tx_pn[1];
		ccmp[7] = s->tx_pn[0];
		if (inic_ccmp_encrypt(s->tk, s->tx_pn, b, hdrlen, 0,
				      plain, plen, ccmp + 8))
			return;
		flen = hdrlen + 8 + plen + 8;
	}
	if (s->flags & STA_F_PS) {
		/* Buffered unicast: the station fetches it with PS-Poll. */
		if (sta_ps_push(s, b, flen, ap_data_rate(ap, s),
				INIC_WIFI_TXF_ACK)) {
			ap->dropped++;
			return;
		}
		ap_tim_sync(ap);
		ap->eapol_tx++;
		return;
	}
	if (!ap->ops.tx || ap->ops.tx(b, flen, ap_data_rate(ap, s),
				      INIC_WIFI_TXF_ACK)) {
		ap->dropped++;
		return;
	}
	ap->eapol_tx++;
}

static void ap_send_msg1(struct inic_ap *ap, struct inic_ap_sta *s)
{
	inic_u8 e[128];
	inic_u32 total;

	total = eapol_format(ap, s, e,
			     (inic_u16)(0x0088 | (ap->wpa3 ? 0 : 2)), 16,
			     s->replay, s->anonce, (const inic_u8 *)0, 0, 0);
	if (total)
		ap_eapol_send(ap, s, e, total, 0);
	s->wpa_retry_us = ap->now_us;
}

static void sta_wpa_start(struct inic_ap *ap, struct inic_ap_sta *s)
{
	inic_memset(s->snonce, 0, sizeof(s->snonce));
	inic_memset(s->kck, 0, sizeof(s->kck));
	inic_memset(s->kek, 0, sizeof(s->kek));
	inic_memset(s->tk, 0, sizeof(s->tk));
	inic_memset(s->replay, 0, sizeof(s->replay));
	inic_memset(s->tx_pn, 0, sizeof(s->tx_pn));
	inic_memset(s->rx_pn, 0, sizeof(s->rx_pn));
	inic_memset(s->gtk_rx_pn, 0, sizeof(s->gtk_rx_pn));
	s->gtk_wait = 0;
	s->gtk_retries = 0;
	make_anonce(ap, s);
	replay_inc(s->replay);
	s->wpa_state = INIC_AP_WPA_WAIT_M2;
	s->wpa_retries = 0;
	ap_send_msg1(ap, s);
}

static void ap_send_msg3(struct inic_ap *ap, struct inic_ap_sta *s,
			 int new_replay)
{
	inic_u8 plain[WPA_KD_MAX], wrapped[WPA_KD_MAX + 8];
	inic_u8 e[256], *p = plain;
	inic_u32 plen, total;

	p = put_rsn_ie(ap, p);
	p = put_gtk_kde(ap, p);
	if (ap->wpa3)
		p = put_igtk_kde(ap, p);
	plen = (inic_u32)(p - plain);
	if (plen & 7) {
		/*
		 * Pad to a whole block for AES key wrap: the last KDE
		 * starts with 0xdd and has zero length.
		 */
		plain[plen++] = 0xdd;
		while (plen & 7)
			plain[plen++] = 0;
	}
	if (plen > WPA_KD_MAX)
		return;
	if (inic_aes_wrap(s->kek, plain, plen, wrapped))
		return;
	if (new_replay)
		replay_inc(s->replay);
	total = eapol_format(ap, s, e,
			     (inic_u16)(0x13c8 | (ap->wpa3 ? 0 : 2)), 16,
			     s->replay, s->anonce, wrapped, plen + 8, 1);
	if (total)
		ap_eapol_send(ap, s, e, total, 0);
	s->wpa_retry_us = ap->now_us;
}

/* Group key handshake message 1 (GTK KDE, encrypted key data, MIC). */
static void ap_send_group_msg1(struct inic_ap *ap, struct inic_ap_sta *s)
{
	inic_u8 kde[64], wrapped[72], e[256], zero[32];
	inic_u8 *p = kde;
	inic_u32 kdlen, total;

	p = put_gtk_kde(ap, p);
	if (ap->wpa3)
		p = put_igtk_kde(ap, p);
	kdlen = (inic_u32)(p - kde);
	if (kdlen & 7) {
		*p++ = 0xdd;
		while ((inic_u32)(p - kde) & 7)
			*p++ = 0;
		kdlen = (inic_u32)(p - kde);
	}
	if (inic_aes_wrap(s->kek, kde, kdlen, wrapped))
		return;
	inic_memset(zero, 0, sizeof(zero));
	total = eapol_format(ap, s, e,
			     (inic_u16)(0x1380 | (ap->wpa3 ? 0 : 2)), 0,
			     ap->gtk_replay, zero, wrapped, kdlen + 8, 1);
	if (total)
		ap_eapol_send(ap, s, e, total, 0);
	s->gtk_retry_us = ap->now_us;
}

static int eapol_mic_ok(const struct inic_ap *ap, const struct inic_ap_sta *s,
			const inic_u8 *p, inic_u32 len)
{
	inic_u8 buf[EAPOL_KEY_MAX], hash[20], mic[16];

	if (len < 99 || len > sizeof(buf))
		return 0;
	inic_memcpy(buf, p, len);
	inic_memset(buf + 81, 0, 16); /* Key MIC */
	if (ap->wpa3) {
		inic_aes_cmac(s->kck, buf, len, mic);
		return inic_memcmp(mic, p + 81, 16) == 0;
	}
	inic_hmac_sha1(s->kck, 16, buf, len, hash);
	return inic_memcmp(hash, p + 81, 16) == 0;
}

static void ap_handle_msg2(struct inic_ap *ap, struct inic_ap_sta *s,
			   const inic_u8 *p, inic_u32 len)
{
	inic_u16 ki;

	if (len < 99)
		return;
	ki = (inic_u16)(((inic_u16)p[5] << 8) | p[6]);
	if ((ki & 7) != (ap->wpa3 ? 0 : 2) || !(ki & 0x0008) ||
	    !(ki & 0x0100))
		return;
	if (ki & 0x0080) /* Key ACK must not be set in message 2 */
		return;
	if (ki & 0x0200) /* Secure belongs to message 4 */
		return;
	if (s->wpa_state != INIC_AP_WPA_WAIT_M2 &&
	    s->wpa_state != INIC_AP_WPA_WAIT_M4)
		return;
	if (inic_memcmp(p + 9, s->replay, 8) != 0)
		return;
	inic_memcpy(s->snonce, p + 17, 32);
	derive_ptk(ap, s);
	if (!eapol_mic_ok(ap, s, p, len))
		return;
	if (s->wpa_state == INIC_AP_WPA_WAIT_M2) {
		s->wpa_state = INIC_AP_WPA_WAIT_M4;
		ap_send_msg3(ap, s, 1);
	} else {
		ap_send_msg3(ap, s, 0); /* message 2 was resent */
	}
	s->wpa_retries = 0;
}

static void ap_handle_msg4(struct inic_ap *ap, struct inic_ap_sta *s,
			   const inic_u8 *p, inic_u32 len)
{
	inic_u16 ki;

	if (len < 99)
		return;
	ki = (inic_u16)(((inic_u16)p[5] << 8) | p[6]);
	if ((ki & 7) != (ap->wpa3 ? 0 : 2) || !(ki & 0x0008) ||
	    !(ki & 0x0100) || !(ki & 0x0200))
		return;
	if (s->wpa_state != INIC_AP_WPA_WAIT_M4 &&
	    s->wpa_state != INIC_AP_WPA_READY)
		return;
	if (inic_memcmp(p + 9, s->replay, 8) != 0)
		return;
	if (!eapol_mic_ok(ap, s, p, len))
		return;
	if (s->wpa_state != INIC_AP_WPA_READY) {
		inic_memset(s->tx_pn, 0, sizeof(s->tx_pn));
		inic_memset(s->rx_pn, 0, sizeof(s->rx_pn));
		inic_memset(s->gtk_rx_pn, 0, sizeof(s->gtk_rx_pn));
		s->wpa_state = INIC_AP_WPA_READY;
	}
}

static void ap_handle_group_msg2(struct inic_ap *ap, struct inic_ap_sta *s,
				 const inic_u8 *p, inic_u32 len)
{
	inic_u16 ki;

	if (len < 99)
		return;
	ki = (inic_u16)(((inic_u16)p[5] << 8) | p[6]);
	if ((ki & 7) != (ap->wpa3 ? 0 : 2) || (ki & 0x0008))
		return;
	if (!(ki & 0x0100) || (ki & 0x0080)) /* MIC set, ACK clear */
		return;
	if (s->wpa_state != INIC_AP_WPA_READY || !s->gtk_wait)
		return;
	if (inic_memcmp(p + 9, ap->gtk_replay, 8) != 0)
		return;
	if (!eapol_mic_ok(ap, s, p, len))
		return;
	s->gtk_wait = 0;
}

/* Generate a new GTK, switch key id and send group message 1. */
static void ap_group_rekey(struct inic_ap *ap)
{
	inic_u32 i;

	ap->rekey_last_us = ap->now_us;
	ap->gtk_keyid = (ap->gtk_keyid == 1) ? 2 : 1;
	new_gtk(ap, ap->gtk);
	if (ap->wpa3) {
		ap->igtk_keyid = (ap->igtk_keyid == 4) ? 5 : 4;
		new_igtk(ap, ap->igtk);
	}
	inic_memset(ap->gtk_tx_pn, 0, sizeof(ap->gtk_tx_pn));
	replay_inc(ap->gtk_replay);
	for (i = 0; i < INIC_AP_MAX_STA; i++) {
		struct inic_ap_sta *s = &ap->sta[i];

		if (!s->state || s->wpa_state != INIC_AP_WPA_READY)
			continue;
		s->gtk_wait = 1;
		s->gtk_retries = 0;
		inic_memset(s->gtk_rx_pn, 0, sizeof(s->gtk_rx_pn));
		ap_send_group_msg1(ap, s);
	}
}

static void ap_eapol_rx(struct inic_ap *ap, struct inic_ap_sta *s,
			const inic_u8 *p, inic_u32 len)
{
	inic_u16 ki;
	inic_u32 elen;

	if (len < 4 || p[1] != 3) /* EAPOL-Key */
		return;
	if (p[0] < 1 || p[0] > 3)
		return;
	elen = be16(p + 2) + 4u;
	if (elen > len || elen < 99)
		return;
	ki = (inic_u16)(((inic_u16)p[5] << 8) | p[6]);
	if ((ki & 7) != (ap->wpa3 ? 0 : 2))
		return;
	if (!(ki & 0x0100))
		return; /* stations never send message 1 */
	if (!(ki & 0x0008)) { /* group key handshake */
		ap_handle_group_msg2(ap, s, p, elen);
		return;
	}
	if (ki & 0x0200)
		ap_handle_msg4(ap, s, p, elen);
	else
		ap_handle_msg2(ap, s, p, elen);
}

/*
 * Handle DHCP DISCOVER/REQUEST from an associated station. Returns 1 if
 * the frame was a DHCP message for this server and a reply was built.
 */
static int ap_dhcp_rx(struct inic_ap *ap, const inic_u8 *eth, inic_u32 len)
{
	const inic_u8 *ip, *udp, *req_dh, *opts, *end;
	struct inic_ap_sta *s;
	inic_u32 ihl, udplen, optlen, msgtype = 0, idx, offered;
	inic_u8 reply_type, *e, *p, *rep, *rep_udp, offered_ip[4];
	int bcast, has_req_ip = 0;
	inic_u8 req_ip[4];

	if (len < 14 + 20 + 8 + INIC_AP_DHCP_BOOTP_LEN)
		return 0;
	if (eth[12] != 0x08 || eth[13] != 0x00)
		return 0;
	ip = eth + 14;
	if ((ip[0] >> 4) != 4 || ip[9] != 17)
		return 0;
	ihl = (inic_u32)(ip[0] & 0x0f) * 4u;
	if (ihl < 20 || ihl > 60 ||
	    len < 14 + ihl + 8 + INIC_AP_DHCP_BOOTP_LEN)
		return 0;
	udp = ip + ihl;
	if (be16(udp) != 68 || be16(udp + 2) != 67)
		return 0;
	udplen = be16(udp + 4);
	if (udplen < 8 + INIC_AP_DHCP_BOOTP_LEN ||
	    14 + ihl + udplen > len)
		return 0;
	req_dh = udp + 8;
	if (req_dh[0] != 1 || req_dh[1] != 1 || req_dh[2] != 6)
		return 0;
	if (req_dh[236] != 0x63 || req_dh[237] != 0x82 ||
	    req_dh[238] != 0x53 || req_dh[239] != 0x63)
		return 0;

	opts = req_dh + INIC_AP_DHCP_BOOTP_LEN;
	optlen = udplen - 8 - INIC_AP_DHCP_BOOTP_LEN;
	end = opts + optlen;
	while (opts + 2 <= end) {
		inic_u8 code = opts[0], olen;

		if (code == 0) {
			opts++;
			continue;
		}
		if (code == 255)
			break;
		olen = opts[1];
		if (opts + 2 + olen > end)
			break;
		if (code == 53 && olen == 1)
			msgtype = opts[2];
		else if (code == 54 && olen == 4) {
			if (inic_memcmp(opts + 2, dhcp_server_ip, 4))
				return 0;
		} else if (code == 50 && olen == 4) {
			inic_memcpy(req_ip, opts + 2, 4);
			has_req_ip = 1;
		}
		opts += 2 + olen;
	}

	if (msgtype == 1)
		reply_type = 2; /* OFFER */
	else if (msgtype == 3)
		reply_type = 5; /* ACK */
	else
		return 0;

	s = sta_find(ap, eth + 6);
	if (!s || s->state != INIC_AP_STA_ASSOC)
		return 0;
	idx = (inic_u32)(s - ap->sta);
	offered = 10u + idx;
	offered_ip[0] = 192;
	offered_ip[1] = 168;
	offered_ip[2] = 4;
	offered_ip[3] = (inic_u8)offered;
	if (msgtype == 3 && has_req_ip && inic_memcmp(req_ip, offered_ip, 4))
		return 0;

	bcast = (be16(req_dh + 10) & 0x8000u) != 0;
	e = dhcp_tx;
	if (bcast)
		inic_memcpy(e, bcast_addr, 6);
	else
		inic_memcpy(e, s->mac, 6);
	inic_memcpy(e + 6, ap->mac, 6);
	e[12] = 0x08;
	e[13] = 0x00;

	p = e + 14;
	inic_memset(p, 0, 20 + 8 + INIC_AP_DHCP_REPLY_LEN);
	p[0] = 0x45;
	put_be16(p + 2, 20 + 8 + INIC_AP_DHCP_REPLY_LEN);
	p[8] = 64;
	p[9] = 17;
	inic_memcpy(p + 12, dhcp_server_ip, 4);
	if (bcast) {
		p[16] = 255; p[17] = 255; p[18] = 255; p[19] = 255;
	} else {
		inic_memcpy(p + 16, offered_ip, 4);
	}
	put_be16(p + 10, (inic_u16)ip_csum(p, 20));

	rep_udp = p + 20;
	put_be16(rep_udp + 0, 67);
	put_be16(rep_udp + 2, 68);
	put_be16(rep_udp + 4, 8 + INIC_AP_DHCP_REPLY_LEN);

	rep = rep_udp + 8;
	rep[0] = 2; /* BOOTREPLY */
	rep[1] = 1;
	rep[2] = 6;
	inic_memcpy(rep + 4, req_dh + 4, 4); /* xid */
	put_be16(rep + 10, be16(req_dh + 10)); /* flags */
	inic_memcpy(rep + 16, offered_ip, 4); /* yiaddr */
	inic_memcpy(rep + 20, dhcp_server_ip, 4); /* siaddr */
	inic_memcpy(rep + 28, s->mac, 6); /* chaddr */
	rep[236] = 0x63; rep[237] = 0x82; rep[238] = 0x53; rep[239] = 0x63;

	p = rep + INIC_AP_DHCP_BOOTP_LEN;
	*p++ = 53; *p++ = 1; *p++ = reply_type;
	*p++ = 54; *p++ = 4; inic_memcpy(p, dhcp_server_ip, 4); p += 4;
	*p++ = 51; *p++ = 4; put_be32(p, 3600); p += 4;
	*p++ = 1; *p++ = 4; inic_memcpy(p, dhcp_netmask, 4); p += 4;
	*p++ = 3; *p++ = 4; inic_memcpy(p, dhcp_server_ip, 4); p += 4;
	*p++ = 6; *p++ = 4; inic_memcpy(p, dhcp_server_ip, 4); p += 4;
	*p++ = 255;

	inic_ap_tx_eth(ap, dhcp_tx, 14 + 20 + 8 + INIC_AP_DHCP_REPLY_LEN);
	return 1;
}

/* Answer ARP for the AP gateway address 192.168.4.1. */
static int ap_arp_rx(struct inic_ap *ap, const inic_u8 *eth, inic_u32 len)
{
	const inic_u8 *a;
	inic_u8 *e = net_tx, *r;

	if (len < 42 || eth[12] != 0x08 || eth[13] != 0x06)
		return 0;
	a = eth + 14;
	if (be16(a) != 1 || be16(a + 2) != 0x0800 || a[4] != 6 ||
	    a[5] != 4 || be16(a + 6) != 1) /* ARP request */
		return 0;
	if (inic_memcmp(a + 24, dhcp_server_ip, 4)) /* target IP */
		return 0;

	inic_memcpy(e, eth + 6, 6); /* reply to sender */
	inic_memcpy(e + 6, ap->mac, 6);
	e[12] = 0x08;
	e[13] = 0x06;
	r = e + 14;
	put_be16(r, 1);
	put_be16(r + 2, 0x0800);
	r[4] = 6;
	r[5] = 4;
	put_be16(r + 6, 2); /* ARP reply */
	inic_memcpy(r + 8, ap->mac, 6); /* sender MAC = AP */
	inic_memcpy(r + 14, dhcp_server_ip, 4);
	inic_memcpy(r + 18, a + 8, 6); /* target MAC = requester */
	inic_memcpy(r + 24, a + 14, 4); /* target IP = requester IP */
	inic_ap_tx_eth(ap, e, 42);
	return 1;
}

/* Answer ICMP echo requests addressed to the AP gateway address. */
static int ap_icmp_rx(struct inic_ap *ap, const inic_u8 *eth, inic_u32 len)
{
	const inic_u8 *ip, *icmp;
	inic_u8 *e = net_tx, *rip, *ricmp;
	inic_u32 ihl, icmp_len, total;

	if (len < 14 + 20 + 8 || eth[12] != 0x08 || eth[13] != 0x00)
		return 0;
	ip = eth + 14;
	if ((ip[0] >> 4) != 4 || ip[9] != 1)
		return 0;
	ihl = (inic_u32)(ip[0] & 0x0f) * 4u;
	if (ihl < 20 || ihl > 60 || len < 14 + ihl + 8)
		return 0;
	if (inic_memcmp(ip + 16, dhcp_server_ip, 4))
		return 0;
	icmp = ip + ihl;
	if (icmp[0] != 8 || icmp[1] != 0) /* echo request */
		return 0;
	icmp_len = len - 14 - ihl;
	total = 14 + 20 + icmp_len;
	if (total > INIC_AP_DATA_MAX)
		return 0;

	inic_memcpy(e, eth + 6, 6);
	inic_memcpy(e + 6, ap->mac, 6);
	e[12] = 0x08;
	e[13] = 0x00;
	rip = e + 14;
	inic_memset(rip, 0, 20);
	rip[0] = 0x45;
	put_be16(rip + 2, 20 + icmp_len);
	rip[8] = 64;
	rip[9] = 1;
	inic_memcpy(rip + 12, dhcp_server_ip, 4);
	inic_memcpy(rip + 16, ip + 12, 4); /* destination = requester */
	put_be16(rip + 10, (inic_u16)ip_csum(rip, 20));

	ricmp = rip + 20;
	inic_memcpy(ricmp, icmp, icmp_len);
	ricmp[0] = 0; /* echo reply */
	ricmp[1] = 0;
	ricmp[2] = 0;
	ricmp[3] = 0;
	put_be16(ricmp + 2, (inic_u16)ip_csum(ricmp, icmp_len));
	inic_ap_tx_eth(ap, e, total);
	return 1;
}

int inic_ap_tx_eth(struct inic_ap *ap, const inic_u8 *eth, inic_u32 len)
{
	static inic_u8 plain[LLC_SNAP_LEN + INIC_AP_DATA_MAX];
	const inic_u8 *dst;
	struct inic_ap_sta *s = (struct inic_ap_sta *)0;
	inic_u8 *b = tx_scratch;
	inic_u32 rate, flags, total, plen, u, hdrlen;
	int rc;

	if (!ap->running)
		return -1;
	if (len < 14 || len > INIC_AP_DATA_MAX || be16(eth + 12) < 0x0600)
		return -2;

	dst = eth;
	if (!is_group(dst)) {
		s = sta_find(ap, dst);
		if (!s || s->state != INIC_AP_STA_ASSOC)
			return -3;
		if (ap->wpa && s->wpa_state != INIC_AP_WPA_READY)
			return -3;
	}

	hdrlen = ap->ht40 ? MGMT_HDR_LEN + 2 : MGMT_HDR_LEN;
	b[0] = ap->ht40 ? 0x88 : 0x08; /* QoS data when WMM is active */
	b[1] = (inic_u8)(FC_FLAG_FROMDS | (ap->wpa ? FC_FLAG_PROT : 0));
	b[2] = 0;
	b[3] = 0;
	inic_memcpy(b + 4, dst, 6);       /* RA = DA */
	inic_memcpy(b + 10, ap->mac, 6);  /* TA = BSSID */
	inic_memcpy(b + 16, eth + 6, 6);  /* SA */
	ap_set_seq(ap, b);
	if (ap->ht40) {
		b[24] = 0; /* QoS control: TID 0 */
		b[25] = 0;
	}
	plain[0] = 0xaa; /* LLC/SNAP */
	plain[1] = 0xaa;
	plain[2] = 0x03;
	plain[3] = 0;
	plain[4] = 0;
	plain[5] = 0;
	plain[6] = eth[12];
	plain[7] = eth[13];
	inic_memcpy(plain + LLC_SNAP_LEN, eth + 14, len - 14);
	plen = LLC_SNAP_LEN + (len - 14);

	if (ap->wpa) {
		inic_u8 *ccmp = b + hdrlen;
		inic_u8 *pn;
		const inic_u8 *key;

		total = hdrlen + 8 + plen + 8;
		if (total > INIC_AP_FRAME_MAX)
			return -2;
		if (s) {
			pn = s->tx_pn;
			key = s->tk;
			ccmp[3] = 0x20; /* ExtIV, key id 0 */
		} else {
			pn = ap->gtk_tx_pn;
			key = ap->gtk;
			ccmp[3] = (inic_u8)(0x20 |
					    ((ap->gtk_keyid & 3) << 6));
		}
		for (u = 6; u > 0; u--) {
			pn[u - 1]++;
			if (pn[u - 1])
				break;
		}
		ccmp[0] = pn[5];
		ccmp[1] = pn[4];
		ccmp[2] = 0;
		ccmp[4] = pn[3];
		ccmp[5] = pn[2];
		ccmp[6] = pn[1];
		ccmp[7] = pn[0];
		if (inic_ccmp_encrypt(key, pn, b, hdrlen, 0,
				      plain, plen, ccmp + 8)) {
			ap->dropped++;
			return -4;
		}
	} else {
		total = hdrlen + plen;
		if (total > INIC_AP_FRAME_MAX)
			return -2;
		inic_memcpy(b + hdrlen, plain, plen);
	}

	if (s) {
		rate = ap_data_rate(ap, s);
		flags = INIC_WIFI_TXF_ACK;
	} else {
		rate = mgmt_rate(ap);
		flags = 0;
	}
	if (s && (s->flags & STA_F_PS)) {
		if (sta_ps_push(s, b, total, rate, flags)) {
			ap->dropped++;
			return -4;
		}
		ap_tim_sync(ap);
		return 0;
	}
	if (!s && sta_any_ps(ap)) {
		/* Group traffic waits for the next DTIM while a STA sleeps. */
		if (group_push(ap, b, total, rate, flags)) {
			ap->dropped++;
			return -4;
		}
		ap_tim_sync(ap);
		return 0;
	}
	rc = ap->ops.tx ? ap->ops.tx(b, total, rate, flags) : -4;
	if (rc) {
		ap->dropped++;
		return -4;
	}
	ap->tx_data++;
	if (s)
		s->tx_frames++;
	return 0;
}

static void rx_data(struct inic_ap *ap, const inic_u8 *f, inic_u32 len)
{
	inic_u8 sub = (inic_u8)(f[0] >> 4), flags = f[1];
	static inic_u8 plain[INIC_AP_FRAME_MAX];
	const inic_u8 *da, *sa, *llc;
	struct inic_ap_sta *s;
	inic_u32 hdr, plen, elen, llen;

	if (len < MGMT_HDR_LEN || (flags & 0x03) != 0x01) {
		ap->dropped++; /* only ToDS frames are meaningful for an AP */
		return;
	}
	if (!mac_eq(f + 4, ap->mac))
		return;
	sa = f + 10;
	da = f + 16;

	s = sta_find(ap, sa);
	if (!s || s->state != INIC_AP_STA_ASSOC) {
		send_deauth(ap, sa, IEEE80211_REASON_CLASS3);
		ap->dropped++;
		return;
	}
	s->last_us = ap->now_us;
	s->rx_frames++;
	/* Power Management bit: buffer frames while the station sleeps. */
	if (flags & 0x10u) {
		s->flags |= STA_F_PS;
	} else if (s->flags & STA_F_PS) {
		s->flags &= (inic_u8)~STA_F_PS;
		sta_ps_flush(ap, s);
		if (!sta_any_ps(ap) && ap->group_count)
			group_flush(ap);
		ap_tim_sync(ap);
	}
	if (sub & 0x04)
		return; /* null/poll frames carry no data */

	hdr = MGMT_HDR_LEN;
	if (sub & 0x08)
		hdr += 2; /* QoS control */
	if ((sub & 0x08) && (flags & 0x80))
		hdr += 4; /* HT control */
	if (len < hdr) {
		ap->dropped++;
		return;
	}

	if (!(flags & FC_FLAG_PROT)) {
		llc = f + hdr;
		llen = len - hdr;
		if (llen >= LLC_SNAP_LEN && llc[0] == 0xaa &&
		    llc[1] == 0xaa && llc[2] == 0x03 && !llc[3] &&
		    !llc[4] && !llc[5] && llc[6] == 0x88 && llc[7] == 0x8e) {
			ap->eapol_rx++;
			if (ap->wpa)
				ap_eapol_rx(ap, s, llc + LLC_SNAP_LEN,
					    llen - LLC_SNAP_LEN);
			return;
		}
		if (ap->wpa) {
			ap->dropped++; /* WPA needs protected data */
			return;
		}
	} else {
		inic_u8 pn[6], keyid;
		const inic_u8 *key;
		inic_u8 *rpn;
		inic_u32 outlen = 0;

		if (!ap->wpa || s->wpa_state < INIC_AP_WPA_WAIT_M4) {
			ap->dropped++;
			return;
		}
		if (len < hdr + 8 + 8) {
			ap->dropped++;
			return;
		}
		/* CCMP header: PN0, PN1, 0, ExtIV|KeyID, PN2..PN5. */
		keyid = (inic_u8)((f[hdr + 3] >> 6) & 3);
		pn[5] = f[hdr + 0];
		pn[4] = f[hdr + 1];
		pn[3] = f[hdr + 4];
		pn[2] = f[hdr + 5];
		pn[1] = f[hdr + 6];
		pn[0] = f[hdr + 7];
		if (keyid == ap->gtk_keyid &&
		    s->wpa_state == INIC_AP_WPA_READY) {
			key = ap->gtk;
			rpn = s->gtk_rx_pn;
		} else {
			key = s->tk;
			rpn = s->rx_pn;
		}
		if (inic_memcmp(pn, rpn, 6) <= 0) {
			ap->dropped++; /* replayed PN */
			return;
		}
		if (inic_ccmp_decrypt(key, pn, f, hdr, 0, f + hdr + 8,
				      len - hdr - 8, plain, &outlen) != 0) {
			ap->dropped++;
			return;
		}
		inic_memcpy(rpn, pn, 6);
		llc = plain;
		llen = outlen;
		if (llen >= LLC_SNAP_LEN && llc[0] == 0xaa &&
		    llc[1] == 0xaa && llc[2] == 0x03 && !llc[3] &&
		    !llc[4] && !llc[5] && llc[6] == 0x88 && llc[7] == 0x8e) {
			ap->eapol_rx++;
			if (ap->wpa)
				ap_eapol_rx(ap, s, llc + LLC_SNAP_LEN,
					    llen - LLC_SNAP_LEN);
			return;
		}
		if (s->wpa_state != INIC_AP_WPA_READY) {
			ap->dropped++;
			return;
		}
	}

	if (llen < LLC_SNAP_LEN) {
		ap->dropped++;
		return;
	}
	if (llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03 ||
	    llc[3] || llc[4] || llc[5]) {
		ap->dropped++;
		return;
	}
	plen = llen - LLC_SNAP_LEN;
	elen = 14 + plen;
	if (elen > INIC_AP_DATA_MAX) {
		ap->dropped++;
		return;
	}

	inic_memcpy(eth_scratch, da, 6);
	inic_memcpy(eth_scratch + 6, sa, 6);
	eth_scratch[12] = llc[6];
	eth_scratch[13] = llc[7];
	inic_memcpy(eth_scratch + 14, llc + LLC_SNAP_LEN, plen);
	ap->rx_data++;
	if (ap_dhcp_rx(ap, eth_scratch, elen))
		return;
	if (ap_arp_rx(ap, eth_scratch, elen))
		return;
	if (ap_icmp_rx(ap, eth_scratch, elen))
		return;

	if (!is_group(da)) {
		struct inic_ap_sta *d = sta_find(ap, da);

		if (d && d->state == INIC_AP_STA_ASSOC) {
			/* Both stations are in this BSS: relay on the air. */
			inic_ap_tx_eth(ap, eth_scratch, elen);
			return;
		}
	} else {
		/* Group frames also go back to the other stations. */
		inic_ap_tx_eth(ap, eth_scratch, elen);
	}
	if (ap->ops.to_host)
		ap->ops.to_host(eth_scratch, elen);
}

static void rx_pspoll(struct inic_ap *ap, const inic_u8 *f, inic_u32 len)
{
	const inic_u8 *ta = f + 10;
	struct inic_ap_sta *s;

	if (len < 16)
		return;
	if (!mac_eq(f + 4, ap->mac) || is_group(ta))
		return;
	s = sta_find(ap, ta);
	if (!s || s->state != INIC_AP_STA_ASSOC || !s->ps_count)
		return;
	sta_ps_send_one(ap, s);
	ap_tim_sync(ap);
}

void inic_ap_rx(struct inic_ap *ap, const inic_u8 *f, inic_u32 len)
{
	inic_u8 type;

	if (!ap->running || len < 10 || (f[0] & 0x03))
		return;
	rng_add(ap, len + (inic_u32)f[4] + ((inic_u32)f[10] << 8) +
		((inic_u32)f[16] << 16) + ap->now_us);
	type = (inic_u8)((f[0] >> 2) & 0x03);
	if (type == FC_TYPE_MGMT)
		rx_mgmt(ap, f, len);
	else if (type == FC_TYPE_DATA)
		rx_data(ap, f, len);
	else if (type == FC_TYPE_CTRL && (f[0] >> 4) == ST_PSPOLL)
		rx_pspoll(ap, f, len);
}

/* ---- control ----------------------------------------------------------- */

void inic_ap_init(struct inic_ap *ap, const struct inic_ap_ops *ops,
		  const inic_u8 mac[6])
{
	inic_memset(ap, 0, sizeof(*ap));
	ap->rekey_interval_us = INIC_AP_REKEY_DEFAULT_US;
	if (ops)
		inic_memcpy(&ap->ops, ops, sizeof(ap->ops));
	inic_memcpy(ap->mac, mac, 6);
}

int inic_ap_set_pass(struct inic_ap *ap, const inic_u8 *pass, inic_u32 len)
{
	ap->pmk_set = 0;
	if (len == 0) {
		ap->wpa = 0;
		ap->wpa3 = 0;
		ap->pass_len = 0;
		return 0;
	}
	if (!pass || len < 8 || len > INIC_AP_PASS_MAX)
		return -2;
	inic_memset(ap->pass, 0, sizeof(ap->pass));
	inic_memcpy(ap->pass, pass, len);
	ap->pass_len = (inic_u8)len;
	ap->wpa = 1;
	return 0;
}

int inic_ap_set_pmk(struct inic_ap *ap, const inic_u8 *pmk, inic_u32 len)
{
	if (!pmk || len != 32)
		return -2;
	ap->wpa = 1;
	ap->wpa3 = 0;
	ap->pass_len = 0;
	ap->pmk_set = 1;
	inic_memcpy(ap->pmk, pmk, 32);
	return 0;
}

int inic_ap_set_rekey(struct inic_ap *ap, inic_u32 sec)
{
	if (sec == 0)
		ap->rekey_interval_us = INIC_AP_REKEY_DEFAULT_US;
	else if (sec > 86400u)
		return -2;
	else
		ap->rekey_interval_us = sec * 1000000u;
	return 0;
}

void inic_ap_stop(struct inic_ap *ap)
{
	if (!ap->running)
		return;
	/* Tell everybody to leave before the beacon goes away. */
	send_deauth(ap, bcast_addr, REASON_LEAVING);
	if (ap->ops.beacon_stop)
		ap->ops.beacon_stop();
	ap->running = 0;
	ap->group_head = 0;
	ap->group_count = 0;
	inic_memset(ap->sta, 0, sizeof(ap->sta));
}

void inic_ap_tick(struct inic_ap *ap, inic_u32 now_us)
{
	inic_u32 i;
	int changed = 0;

	if (!ap->running)
		return;
	ap->now_us = now_us;
	rng_add(ap, now_us);

	/* Inactivity timeouts. */
	for (i = 0; i < INIC_AP_MAX_STA; i++) {
		struct inic_ap_sta *s = &ap->sta[i];

		if (!s->state)
			continue;
		if (ap->wpa && (s->wpa_state == INIC_AP_WPA_WAIT_M2 ||
				s->wpa_state == INIC_AP_WPA_WAIT_M4) &&
		    (inic_u32)(now_us - s->wpa_retry_us) >=
		    INIC_AP_WPA_RETRY_US &&
		    s->wpa_retries < INIC_AP_WPA_RETRIES) {
			s->wpa_retries++;
			if (s->wpa_state == INIC_AP_WPA_WAIT_M2)
				ap_send_msg1(ap, s);
			else
				ap_send_msg3(ap, s, 0);
		}
		if (ap->wpa && s->gtk_wait &&
		    (inic_u32)(now_us - s->gtk_retry_us) >=
		    INIC_AP_WPA_RETRY_US &&
		    s->gtk_retries < INIC_AP_WPA_RETRIES) {
			s->gtk_retries++;
			ap_send_group_msg1(ap, s);
		}
		if ((inic_u32)(now_us - s->last_us) > INIC_AP_STA_TIMEOUT_US) {
			if (s->state == INIC_AP_STA_ASSOC)
				send_deauth(ap, s->mac, REASON_INACTIVITY);
			inic_memset(s, 0, sizeof(*s));
			changed = 1;
		}
	}
	if (changed)
		ap_refresh_beacon(ap);
	if (ap->wpa && ap->rekey_interval_us &&
	    (inic_u32)(now_us - ap->rekey_last_us) >= ap->rekey_interval_us)
		ap_group_rekey(ap);
}

void inic_ap_dtim(struct inic_ap *ap)
{
	if (!ap->running)
		return;
	if (!ap->group_count)
		return;
	group_flush(ap);
	ap_tim_sync(ap);
}

int inic_ap_start(struct inic_ap *ap, inic_u32 channel, inic_u32 beacon_int,
		  inic_u32 flags, const inic_u8 *ssid, inic_u32 ssid_len,
		  inic_u32 *beacon_int_out)
{
	inic_u32 n;
	int width = INIC_WIFI_WIDTH_20;

	if (!ssid || ssid_len == 0 || ssid_len > INIC_AP_MAX_SSID ||
	    channel == 0 || channel > 255)
		return -2;
	if (beacon_int == 0)
		beacon_int = INIC_AP_BEACON_DEFAULT_TU;
	if (beacon_int < INIC_AP_BEACON_MIN_TU ||
	    beacon_int > INIC_AP_BEACON_MAX_TU)
		return -2;
	if ((flags & INIC_AP_F_WPA3) && !ap->wpa)
		return -2;

	if ((flags & INIC_AP_F_PMK) && (ap->wpa3 || !ap->pmk_set))
		return -2;
	if (flags & INIC_AP_F_HT40_MINUS)
		width = INIC_WIFI_WIDTH_40_BELOW;
	else if (flags & INIC_AP_F_HT40)
		width = INIC_WIFI_WIDTH_40_ABOVE;

	inic_ap_stop(ap);
	if (ap->ops.set_channel && ap->ops.set_channel((int)channel, width))
		return -3;

	inic_memset(ap->sta, 0, sizeof(ap->sta));
	ap->group_head = 0;
	ap->group_count = 0;
	inic_memset(ap->ssid, 0, sizeof(ap->ssid));
	inic_memcpy(ap->ssid, ssid, ssid_len);
	ap->ssid_len = (inic_u8)ssid_len;
	ap->hidden = (flags & INIC_AP_F_HIDDEN) ? 1 : 0;
	ap->wpa3 = (flags & INIC_AP_F_WPA3) ? 1 : 0;
	ap->ht40 = width != INIC_WIFI_WIDTH_20;
	ap->ht40_minus = width == INIC_WIFI_WIDTH_40_BELOW;
	ap->channel = channel;
	ap->band5 = channel > 14;
	ap->beacon_int = beacon_int;
	ap->eapol_tx = 0;
	ap->eapol_rx = 0;
	ap->nonce_ctr = 0;
	inic_memset(ap->gtk_tx_pn, 0, sizeof(ap->gtk_tx_pn));
	inic_memset(ap->gtk_replay, 0, sizeof(ap->gtk_replay));
	/* Above the pairwise replay counter (1..2): wpa_supplicant
	 * rejects group messages with a lower replay value. */
	ap->gtk_replay[7] = 0x10;
	ap->rekey_last_us = ap->now_us;
	if (ap->wpa) {
		if (!ap->wpa3 && !ap->pmk_set)
			inic_pbkdf2_sha1(ap->pass, ap->pass_len, ap->ssid,
					 ap->ssid_len, 4096, ap->pmk);
		rng_seed(ap);
		ap->gtk_keyid = 1;
		new_gtk(ap, ap->gtk);
		if (ap->wpa3) {
			ap->igtk_keyid = 4;
			new_igtk(ap, ap->igtk);
		} else {
			inic_memset(ap->igtk, 0, sizeof(ap->igtk));
		}
	}

	n = inic_ap_build_beacon(ap, beacon_scratch, sizeof(beacon_scratch), 0,
				 (const inic_u8 *)0);
	if (!n || !ap->ops.beacon_set ||
	    ap->ops.beacon_set(beacon_scratch, n, beacon_int, ap->band5))
		return -4;

	ap->running = 1;
	if (beacon_int_out)
		*beacon_int_out = beacon_int;
	return 0;
}

inic_u32 inic_ap_status(const struct inic_ap *ap, inic_u8 *out, inic_u32 max)
{
	struct inic_ap_status_hdr h;
	inic_u8 *p = out;
	inic_u32 i, nsta = 0;

	for (i = 0; i < INIC_AP_MAX_STA; i++)
		if (ap->sta[i].state)
			nsta++;
	if (max < sizeof(h) + nsta * sizeof(struct inic_ap_sta_info))
		return 0;

	inic_put_le32(p + 0, ap->running);
	inic_put_le32(p + 4, ap->running ? ap->channel : 0);
	inic_memset(p + 8, 0, 8);
	inic_memcpy(p + 8, ap->mac, 6);
	inic_put_le32(p + 16, ap->running ? ap->beacon_int : 0);
	inic_put_le32(p + 20, nsta);
	inic_put_le32(p + 24, ap->rx_mgmt);
	inic_put_le32(p + 28, ap->rx_data);
	inic_put_le32(p + 32, ap->tx_data);
	inic_put_le32(p + 36, ap->dropped);
	inic_put_le32(p + 40, ap->wpa);
	inic_put_le32(p + 44, ap->eapol_tx);
	inic_put_le32(p + 48, ap->eapol_rx);
	p += sizeof(h);

	for (i = 0; i < INIC_AP_MAX_STA; i++) {
		const struct inic_ap_sta *s = &ap->sta[i];

		if (!s->state)
			continue;
		inic_memcpy(p, s->mac, 6);
		inic_put_le16(p + 6, sta_aid(ap, s));
		inic_put_le32(p + 8, s->state);
		inic_put_le32(p + 12, s->rx_frames);
		inic_put_le32(p + 16, s->tx_frames);
		p += sizeof(struct inic_ap_sta_info);
	}
	return (inic_u32)(p - out);
}
