/* SPDX-License-Identifier: GPL-2.0 */
/* Host test for the open-system station state machine (firmware/src/sta.c). */
#include <stdio.h>
#include <string.h>
#include "sta.h"
#include "crypto.h"
#include "util.h"

static const unsigned char sta_mac[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const unsigned char ap_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
static const unsigned char peer_mac[6] = { 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb };
static const unsigned char bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static unsigned char sent[16][INIC_STA_FRAME_MAX];
static unsigned int sent_len[16], sent_rate[16];
static int nsent;

static unsigned char to_host[INIC_AP_DATA_MAX];
static unsigned int to_host_len;

static int set_ch;

static int fake_tx(const unsigned char *f, unsigned int l, unsigned int rate,
		   unsigned int flags)
{
	(void)flags;
	if (nsent >= 16 || l > sizeof(sent[0]))
		return -1;
	memcpy(sent[nsent], f, l);
	sent_len[nsent] = l;
	sent_rate[nsent] = rate;
	nsent++;
	return 0;
}

static void fake_host(const unsigned char *e, unsigned int l)
{
	if (l > sizeof(to_host))
		return;
	memcpy(to_host, e, l);
	to_host_len = l;
}

static int fake_ch(int ch)
{
	set_ch = ch;
	return 0;
}

static const struct inic_sta_ops ops = {
	.set_channel = fake_ch,
	.tx = fake_tx,
	.to_host = fake_host,
};

static unsigned int put_ie(unsigned char *p, unsigned char id,
			   const unsigned char *d, unsigned char len)
{
	p[0] = id;
	p[1] = len;
	memcpy(p + 2, d, len);
	return 2u + len;
}

static unsigned int make_beacon(unsigned char *b, const char *ssid)
{
	unsigned int n = 0;
	unsigned char rates[] = { 0x82, 0x84, 0x8b, 0x96 };
	unsigned char sl = (unsigned char)strlen(ssid);

	memset(b, 0, 64);
	b[0] = 0x80; /* beacon */
	memcpy(b + 4, bcast, 6);
	memcpy(b + 10, ap_mac, 6);
	memcpy(b + 16, ap_mac, 6);
	n = 36; /* hdr + timestamp + interval + capability */
	n += put_ie(b + n, 0, (const unsigned char *)ssid, sl);
	n += put_ie(b + n, 1, rates, sizeof(rates));
	return n;
}

static unsigned int make_auth_rsp(unsigned char *b, const unsigned char *da,
				  unsigned short seq, unsigned short status)
{
	memset(b, 0, 40);
	b[0] = 0xb0; /* auth */
	memcpy(b + 4, da, 6);
	memcpy(b + 10, ap_mac, 6);
	memcpy(b + 16, ap_mac, 6);
	inic_put_le16(b + 24, 0);
	inic_put_le16(b + 26, seq);
	inic_put_le16(b + 28, status);
	return 30;
}

static unsigned int make_assoc_rsp(unsigned char *b,
				   const unsigned char *da,
				   unsigned short status)
{
	unsigned char rates[] = { 0x82, 0x84, 0x8b, 0x96 };
	unsigned int n;

	memset(b, 0, 60);
	b[0] = 0x10; /* assoc response */
	memcpy(b + 4, da, 6);
	memcpy(b + 10, ap_mac, 6);
	memcpy(b + 16, ap_mac, 6);
	inic_put_le16(b + 24, 0x0001);
	inic_put_le16(b + 26, status);
	inic_put_le16(b + 28, status ? 0 : 0xc001);
	n = 30;
	n += put_ie(b + n, 1, rates, sizeof(rates));
	return n;
}

static unsigned int make_fromds(unsigned char *b, const unsigned char *sa)
{
	unsigned int n = 0;
	unsigned char payload[20];

	memset(payload, 0x5a, sizeof(payload));
	memset(b, 0, 80);
	b[0] = 0x08; /* data */
	b[1] = 0x02; /* FromDS */
	memcpy(b + 4, sta_mac, 6);  /* DA */
	memcpy(b + 10, ap_mac, 6);  /* BSSID */
	memcpy(b + 16, sa, 6);      /* SA */
	n = 24;
	b[n++] = 0xaa;
	b[n++] = 0xaa;
	b[n++] = 0x03;
	b[n++] = 0;
	b[n++] = 0;
	b[n++] = 0;
	b[n++] = 0x08;
	b[n++] = 0x00;
	memcpy(b + n, payload, sizeof(payload));
	return n + sizeof(payload);
}

static unsigned int make_fromds_qos(unsigned char *b, const unsigned char *sa)
{
	unsigned int n = 0;
	unsigned char payload[20];

	memset(payload, 0x5a, sizeof(payload));
	memset(b, 0, 80);
	b[0] = 0x88; /* QoS data */
	b[1] = 0x02; /* FromDS */
	memcpy(b + 4, sta_mac, 6);  /* DA */
	memcpy(b + 10, ap_mac, 6);  /* BSSID */
	memcpy(b + 16, sa, 6);      /* SA */
	n = 24;
	b[n++] = 0x00; /* QoS control: TID 0, normal ACK */
	b[n++] = 0x00;
	b[n++] = 0xaa;
	b[n++] = 0xaa;
	b[n++] = 0x03;
	b[n++] = 0;
	b[n++] = 0;
	b[n++] = 0;
	b[n++] = 0x08;
	b[n++] = 0x00;
	memcpy(b + n, payload, sizeof(payload));
	return n + sizeof(payload);
}

static int run_wpa(void);
static int run_dhcp(void);

int main(void)
{
	struct inic_sta st;
	unsigned char f[128], eth[64];
	unsigned int n;

	inic_sta_init(&st, &ops, sta_mac);

	/* No connection: data is refused. */
	if (inic_sta_tx_eth(&st, eth, 14) != -1)
		return 1;

	/* Start: channel is tuned, probe request carries the SSID. */
	if (inic_sta_start(&st, 6, (const unsigned char *)"open24", 6) != 0 ||
	    set_ch != 6 || nsent != 1 ||
	    sent[0][0] != 0x40 || /* probe request */
	    memcmp(sent[0] + 4, bcast, 6) != 0 ||
	    memcmp(sent[0] + 10, sta_mac, 6) != 0 ||
	    sent[0][24] != 0 || sent[0][25] != 6 ||
	    memcmp(sent[0] + 26, "open24", 6) != 0)
		return 2;
	/* Beacon from another SSID is ignored. */
	n = make_beacon(f, "other");
	if (memcmp(f + 16, ap_mac, 6) != 0)
		return 3;
	inic_sta_rx(&st, f, n);
	if (st.state != INIC_STA_STATE_SCAN || nsent != 1)
		return 4;
	/* Matching beacon: BSSID is learned and auth is sent. */
	n = make_beacon(f, "open24");
	inic_sta_rx(&st, f, n);
	if (st.state != INIC_STA_STATE_AUTH || nsent != 2 ||
	    memcmp(st.bssid, ap_mac, 6) != 0 ||
	    sent[1][0] != 0xb0 ||
	    memcmp(sent[1] + 4, ap_mac, 6) != 0 ||
	    sent[1][24] != 0 || sent[1][26] != 1)
		return 5;
	/* Retry while waiting: tick after the retry time resends auth. */
	inic_sta_tick(&st, INIC_STA_RETRY_US + 1);
	if (nsent != 3)
		return 6;
	/* Auth response with a failure is ignored; success moves on. */
	n = make_auth_rsp(f, sta_mac, 2, 1);
	inic_sta_rx(&st, f, n);
	if (st.state != INIC_STA_STATE_AUTH)
		return 7;
	n = make_auth_rsp(f, sta_mac, 2, 0);
	inic_sta_rx(&st, f, n);
	if (st.state != INIC_STA_STATE_ASSOC || nsent != 4 ||
	    sent[3][0] != 0x00 || sent[3][24] != 0x01 || sent[3][25] != 0x00 ||
	    sent[3][26] != 10 ||
	    sent[3][28] != 0 || sent[3][29] != 6 ||
	    memcmp(sent[3] + 30, "open24", 6) != 0)
		return 8;
	/* Assoc response: status 0 -> connected. */
	n = make_assoc_rsp(f, sta_mac, 0);
	inic_sta_rx(&st, f, n);
	if (st.state != INIC_STA_STATE_CONNECTED)
		return 9;

	/* Status layout. */
	{
		unsigned char out[128];
		unsigned int l = inic_sta_status(&st, out, sizeof(out));

		if (l != sizeof(struct inic_sta_status_hdr) ||
		    inic_get_le32(out + 0) != 1 ||
		    inic_get_le32(out + 4) != 6 ||
		    memcmp(out + 8, ap_mac, 6) != 0 ||
		    inic_get_le32(out + 16) != INIC_STA_STATE_CONNECTED)
			return 10;
	}

	/* Data to the AP: ToDS frame with LLC/SNAP. */
	memset(eth, 0, sizeof(eth));
	memcpy(eth, peer_mac, 6);
	memcpy(eth + 6, sta_mac, 6);
	eth[12] = 0x08;
	eth[13] = 0x06;
	memset(eth + 14, 0x33, 28);
	if (inic_sta_tx_eth(&st, eth, 42) != 0 || st.tx_data != 1 ||
	    nsent != 5 ||
	    sent[4][0] != 0x08 || sent[4][1] != 0x01 ||
	    memcmp(sent[4] + 4, ap_mac, 6) != 0 ||
	    memcmp(sent[4] + 10, sta_mac, 6) != 0 ||
	    memcmp(sent[4] + 16, peer_mac, 6) != 0 ||
	    sent[4][24] != 0xaa || sent[4][26] != 0x03 ||
	    sent[4][30] != 0x08 || sent[4][31] != 0x06 ||
	    sent_len[4] != 24 + 8 + 28 || sent_rate[4] != 3)
		return 11;

	/* Data from the AP: FromDS -> Ethernet to the host. */
	n = make_fromds(f, peer_mac);
	to_host_len = 0;
	inic_sta_rx(&st, f, n);
	if (st.rx_data != 1 || to_host_len != 34 ||
	    memcmp(to_host, sta_mac, 6) != 0 ||
	    memcmp(to_host + 6, peer_mac, 6) != 0 ||
	    to_host[12] != 0x08 || to_host[13] != 0x00 ||
	    to_host[14] != 0x5a || to_host[33] != 0x5a)
		return 12;

	/* QoS data from the AP: QoS control is skipped, payload is kept. */
	n = make_fromds_qos(f, peer_mac);
	to_host_len = 0;
	inic_sta_rx(&st, f, n);
	if (st.rx_data != 2 || st.dropped != 0 || to_host_len != 34 ||
	    to_host[12] != 0x08 || to_host[13] != 0x00 ||
	    to_host[14] != 0x5a || to_host[33] != 0x5a)
		return 16;

	/* Deauth from the AP: back to scan, probe again. */
	memset(f, 0, 40);
	f[0] = 0xc0; /* deauth */
	memcpy(f + 4, sta_mac, 6);
	memcpy(f + 10, ap_mac, 6);
	memcpy(f + 16, ap_mac, 6);
	inic_put_le16(f + 24, 3);
	inic_sta_rx(&st, f, 26);
	if (st.state != INIC_STA_STATE_SCAN || nsent != 6 || sent[5][0] != 0x40)
		return 13;
	/* Data is refused again. */
	if (inic_sta_tx_eth(&st, eth, 42) != -1)
		return 14;

	/* Refused association goes back to scan. */
	inic_sta_rx(&st, f, 0); /* empty frame must be ignored */
	inic_sta_stop(&st);
	if (st.running || st.state)
		return 15;

	{
		int rc = run_dhcp();

		if (rc)
			return rc;
	}
	return run_wpa();
}

/* ---- WPA2-PSK host test ---------------------------------------------- */

static void put_be16(unsigned char *p, unsigned int v)
{
	p[0] = (unsigned char)(v >> 8);
	p[1] = (unsigned char)v;
}

static unsigned int csum16(const unsigned char *p, unsigned int len)
{
	unsigned int sum = 0;

	while (len > 1) {
		sum += ((unsigned int)p[0] << 8) | p[1];
		p += 2;
		len -= 2;
	}
	if (len)
		sum += (unsigned int)p[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return (~sum) & 0xffff;
}

/* Build an unprotected FromDS data frame with an EAPOL-Key body. */
static unsigned int make_eapol_rx(unsigned char *b, unsigned int key_info,
				  const unsigned char replay[8],
				  const unsigned char nonce[32],
				  const unsigned char *kd,
				  unsigned int kdlen)
{
	unsigned int n = 0;

	memset(b, 0, 128 + 64);
	b[0] = 0x08;
	b[1] = 0x02; /* FromDS */
	memcpy(b + 4, sta_mac, 6);
	memcpy(b + 10, ap_mac, 6);
	memcpy(b + 16, ap_mac, 6);
	b[24] = 0xaa; b[25] = 0xaa; b[26] = 0x03;
	b[27] = 0; b[28] = 0; b[29] = 0; b[30] = 0x88; b[31] = 0x8e;
	n = 32;
	b[n + 0] = 2; /* EAPOL version */
	b[n + 1] = 3; /* EAPOL-Key */
	put_be16(b + n + 2, 95 + kdlen);
	b[n + 4] = 2; /* RSN */
	put_be16(b + n + 5, key_info);
	put_be16(b + n + 7, 0);
	memcpy(b + n + 9, replay, 8);
	memcpy(b + n + 17, nonce, 32);
	put_be16(b + n + 97, kdlen);
	if (kdlen)
		memcpy(b + n + 99, kd, kdlen);
	return n + 99 + kdlen;
}

static unsigned int wpa_pmk(const char *ssid, const char *pass,
			    unsigned char pmk[32])
{
	inic_pbkdf2_sha1((const unsigned char *)pass, (unsigned int)strlen(pass),
			 (const unsigned char *)ssid,
			 (unsigned int)strlen(ssid), 4096, pmk);
	return 0;
}

static void wpa_ptk(const unsigned char pmk[32], const unsigned char anonce[32],
		    const unsigned char snonce[32], unsigned char ptk[48])
{
	unsigned char data[76];

	memcpy(data, sta_mac, 6); /* min(AA, SA) = STA here */
	memcpy(data + 6, ap_mac, 6);
	if (memcmp(anonce, snonce, 32) <= 0) {
		memcpy(data + 12, anonce, 32);
		memcpy(data + 44, snonce, 32);
	} else {
		memcpy(data + 12, snonce, 32);
		memcpy(data + 44, anonce, 32);
	}
	inic_sha1_prf(pmk, 32, "Pairwise key expansion", data, 76, ptk, 48);
}

/* AP builds a message with MIC (KCK from ptk). */
static void wpa_mic(const unsigned char kck[16], unsigned char *p, unsigned int len)
{
	unsigned char h[20];

	memset(p + 81, 0, 16);
	inic_hmac_sha1(kck, 16, p, len, h);
	memcpy(p + 81, h, 16);
}

static int run_wpa(void)
{
	struct inic_sta st;
	unsigned char f[512], eth[128], gtk[16];
	unsigned char anonce[32], ptk[48], wrapped[64];
	unsigned char pn[6] = { 0, 0, 0, 0, 0, 1 };
	unsigned int n, i;

	for (i = 0; i < 32; i++)
		anonce[i] = (unsigned char)(0x40 + i);
	for (i = 0; i < 16; i++)
		gtk[i] = (unsigned char)(0x90 + i);

	inic_sta_init(&st, &ops, sta_mac);
	if (inic_sta_set_pass(&st, (const unsigned char *)"short", 5) != -2)
		return 50;
	if (inic_sta_set_pass(&st, (const unsigned char *)"password", 8) != 0)
		return 51;
	nsent = 0;
	if (inic_sta_start(&st, 6, (const unsigned char *)"wpa24", 5) != 0)
		return 52;
	/* Complete open auth and association. */
	n = make_beacon(f, "wpa24");
	inic_sta_rx(&st, f, n);
	n = make_auth_rsp(f, sta_mac, 2, 0);
	inic_sta_rx(&st, f, n);
	/* Association request must carry the RSN IE (id 48). */
	if (nsent != 3 || sent[2][0] != 0x00)
		return 53;
	{
		int found = 0;

		for (n = 28; n + 2 <= sent_len[2]; n++) {
			if (sent[2][n] == 48 && sent[2][n + 1] == 20)
				found = 1;
		}
		if (!found)
			return 54;
	}
	n = make_assoc_rsp(f, sta_mac, 0);
	inic_sta_rx(&st, f, n);

	/* Message 1: state WPA, message 2 sent with a valid MIC. */
	{
		unsigned char replay[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
		unsigned char pmk[32];

		wpa_pmk("wpa24", "password", pmk);
		n = make_eapol_rx(f, 0x008a, replay, anonce, NULL, 0);
		inic_sta_rx(&st, f, n);
		if (st.state != INIC_STA_STATE_WPA ||
		    st.wpa_state != INIC_STA_WPA_WAIT_M3 ||
		    nsent != 4 || st.eapol_rx != 1 || st.eapol_tx != 1)
			return 55;
		if (sent[3][0] != 0x08 || sent[3][1] != 0x01 ||
		    sent[3][30] != 0x88 || sent[3][31] != 0x8e)
			return 56;
		{
			unsigned char *e = sent[3] + 32;
			unsigned char mbuf[128], h[20];

			wpa_ptk(pmk, anonce, st.snonce, ptk);
			if (e[4] != 2 || e[5] != 0x01 || e[6] != 0x0a ||
			    memcmp(e + 9, replay, 8) != 0 ||
			    memcmp(e + 17, st.snonce, 32) != 0 ||
			    e[99] != 48 || e[100] != 20)
				return 57;
			memcpy(mbuf, e, 99 + 22);
			memset(mbuf + 81, 0, 16);
			inic_hmac_sha1(ptk, 16, mbuf, 99 + 22, h);
			if (memcmp(h, e + 81, 16) != 0)
				return 58;
		}
	}

	/* Message 3: wrapped GTK, message 4, keys installed. */
	{
		unsigned char replay[8] = { 0, 0, 0, 0, 0, 0, 0, 2 };
		unsigned char kde[24];

		memset(kde, 0, sizeof(kde));
		kde[0] = 0xdd;
		kde[1] = 22;
		kde[2] = 0x00; kde[3] = 0x0f; kde[4] = 0xac; kde[5] = 1;
		kde[6] = 0; kde[7] = 0;
		memcpy(kde + 8, gtk, 16);
		if (inic_aes_wrap(ptk + 16, kde, 24, wrapped) != 0)
			return 59;
		n = make_eapol_rx(f, 0x13ca, replay, anonce, wrapped, 32);
		wpa_mic(ptk, f + 32, 99 + 32);
		inic_sta_rx(&st, f, n);
		if (st.state != INIC_STA_STATE_CONNECTED ||
		    st.wpa_state != INIC_STA_WPA_READY || st.gtk_len != 16 ||
		    memcmp(st.gtk, gtk, 16) != 0 || nsent != 5 ||
		    st.eapol_tx != 2)
			return 60;
		{
			unsigned char *e = sent[4] + 32;
			unsigned char buf[99], h[20];

			memcpy(buf, e, 99);
			memset(buf + 81, 0, 16);
			inic_hmac_sha1(ptk, 16, buf, 99, h);
			if (e[4] != 2 || e[5] != 0x03 || e[6] != 0x0a ||
			    memcmp(e + 9, replay, 8) != 0 ||
			    memcmp(h, e + 81, 16) != 0 ||
			    e[97] != 0 || e[98] != 0)
				return 61;
		}
		/* TX data is protected and decrypts to the original payload. */
		memset(eth, 0, sizeof(eth));
		memcpy(eth, peer_mac, 6);
		memcpy(eth + 6, sta_mac, 6);
		eth[12] = 0x08; eth[13] = 0x06;
		memset(eth + 14, 0x44, 28);
		if (inic_sta_tx_eth(&st, eth, 42) != 0 || nsent != 6)
			return 62;
		if (sent[5][1] != 0x41 || sent_len[5] != 24 + 8 + 36 + 8 ||
		    sent[5][24] != 1 || sent[5][27] != 0x20 ||
		    sent[5][28] != 0 || sent[5][31] != 0)
			return 63;
		{
			unsigned char plain[64], dpn[6];
			unsigned int plen = 0;

			dpn[5] = sent[5][24]; dpn[4] = sent[5][25];
			dpn[3] = sent[5][28]; dpn[2] = sent[5][29];
			dpn[1] = sent[5][30]; dpn[0] = sent[5][31];
			if (inic_ccmp_decrypt(ptk + 32, dpn, sent[5], 24, 0,
					     sent[5] + 32, 36 + 8, plain,
					     &plen) != 0 || plen != 36 ||
			    plain[0] != 0xaa || plain[2] != 0x03 ||
			    plain[6] != 0x08 || plain[7] != 0x06 ||
			    plain[8] != 0x44 || plain[35] != 0x44)
				return 64;
		}
		/* RX data: CCMP FromDS frame is decrypted and delivered. */
		memset(f, 0, sizeof(f));
		f[0] = 0x08; f[1] = 0x42; /* FromDS | Protected */
		memcpy(f + 4, sta_mac, 6);
		memcpy(f + 10, ap_mac, 6);
		memcpy(f + 16, peer_mac, 6);
		{
			unsigned char plain[64], ct[64];

			memset(plain, 0x77, 36);
			plain[0] = 0xaa; plain[1] = 0xaa; plain[2] = 0x03;
			plain[3] = 0; plain[4] = 0; plain[5] = 0;
			plain[6] = 0x08; plain[7] = 0x06;
			if (inic_ccmp_encrypt(ptk + 32, pn, f, 24, 0, plain,
					      36, ct) != 0)
				return 65;
			f[24] = 1; f[25] = 0; f[26] = 0; f[27] = 0x20;
			f[28] = 0; f[29] = 0; f[30] = 0; f[31] = 0;
			memcpy(f + 32, ct, 36 + 8);
		}
		to_host_len = 0;
		inic_sta_rx(&st, f, 24 + 8 + 36 + 8);
		if (st.dropped != 0 || st.rx_data != 3 || to_host_len != 42 ||
		    memcmp(to_host, sta_mac, 6) != 0 ||
		    memcmp(to_host + 6, peer_mac, 6) != 0 ||
		    to_host[12] != 0x08 || to_host[13] != 0x06 ||
		    to_host[14] != 0x77 || to_host[41] != 0x77)
			return 66;
		/* Replayed PN is dropped. */
		to_host_len = 0;
		inic_sta_rx(&st, f, 24 + 8 + 36 + 8);
		if (st.dropped != 1 || to_host_len != 0)
			return 67;
	}
	/* Beacon timeout: without beacons for 2 s, go back to scan. */
	{
		unsigned char replay[8] = { 0, 0, 0, 0, 0, 0, 0, 3 };
		unsigned char anonce2[32], pmk[32], kde[24], wrapped2[64];
		unsigned char replay4[8] = { 0, 0, 0, 0, 0, 0, 0, 4 };

		inic_sta_tick(&st, 1000000);
		n = make_beacon(f, "wpa24");
		inic_sta_rx(&st, f, n);
		inic_sta_tick(&st, 2500000);
		if (st.state != INIC_STA_STATE_CONNECTED)
			return 68;
		inic_sta_tick(&st, 3000001);
		if (st.state != INIC_STA_STATE_SCAN ||
		    st.wpa_state != INIC_STA_WPA_WAIT_M1 ||
		    memcmp(st.bssid, ap_mac, 6) != 0 ||
		    st.last_reason != 0xff000000u || nsent != 7 ||
		    sent[6][0] != 0x40 || st.channel != 6)
			return 69;
		/* Scan hops to channel 7: the BSSID is kept, the AP is found there. */
		inic_sta_tick(&st, 3000001 + INIC_STA_SCAN_DWELL_US + 1);
		if (st.state != INIC_STA_STATE_SCAN || st.channel != 7 ||
		    set_ch != 7 || nsent != 8 || sent[7][0] != 0x40)
			return 70;
		n = make_beacon(f, "wpa24");
		inic_sta_rx(&st, f, n);
		if (st.state != INIC_STA_STATE_AUTH || st.channel != 7)
			return 71;
		n = make_auth_rsp(f, sta_mac, 2, 0);
		inic_sta_rx(&st, f, n);
		n = make_assoc_rsp(f, sta_mac, 0);
		inic_sta_rx(&st, f, n);
		if (st.state != INIC_STA_STATE_WPA || nsent != 10)
			return 72;
		for (i = 0; i < 32; i++)
			anonce2[i] = (unsigned char)(0x60 + i);
		wpa_pmk("wpa24", "password", pmk);
		n = make_eapol_rx(f, 0x008a, replay, anonce2, NULL, 0);
		inic_sta_rx(&st, f, n);
		if (st.wpa_state != INIC_STA_WPA_WAIT_M3 || nsent != 11)
			return 73;
		wpa_ptk(pmk, anonce2, st.snonce, ptk);
		memset(kde, 0, sizeof(kde));
		kde[0] = 0xdd;
		kde[1] = 22;
		kde[2] = 0x00; kde[3] = 0x0f; kde[4] = 0xac; kde[5] = 1;
		memcpy(kde + 8, gtk, 16);
		if (inic_aes_wrap(ptk + 16, kde, 24, wrapped2) != 0)
			return 74;
		n = make_eapol_rx(f, 0x13ca, replay4, anonce2, wrapped2, 32);
		wpa_mic(ptk, f + 32, 99 + 32);
		inic_sta_rx(&st, f, n);
		if (st.state != INIC_STA_STATE_CONNECTED ||
		    st.wpa_state != INIC_STA_WPA_READY || st.gtk_len != 16 ||
		    memcmp(st.gtk, gtk, 16) != 0 || nsent != 12 ||
		    st.channel != 7)
			return 75;
	}
	/* Group key rekey: AP message 1/2 installs a new GTK, STA sends 2/2. */
	{
		unsigned char replay5[8] = { 0, 0, 0, 0, 0, 0, 0, 5 };
		unsigned char gtk2[16], kde[24], wrapped3[64], nonce0[32];
		unsigned char pn2[6] = { 0, 0, 0, 0, 0, 1 };

		for (i = 0; i < 16; i++)
			gtk2[i] = (unsigned char)(0xb0 + i);
		memset(kde, 0, sizeof(kde));
		kde[0] = 0xdd;
		kde[1] = 22;
		kde[2] = 0x00; kde[3] = 0x0f; kde[4] = 0xac; kde[5] = 1;
		kde[6] = 1; kde[7] = 0;
		memcpy(kde + 8, gtk2, 16);
		if (inic_aes_wrap(ptk + 16, kde, 24, wrapped3) != 0)
			return 76;
		memset(nonce0, 0, sizeof(nonce0));
		{
			unsigned char ep[256], plain_ep[160], ct[160];
			unsigned char pn_ep[6] = { 0, 0, 0, 0, 0, 1 };
			unsigned int elen;

			n = make_eapol_rx(ep, 0x1382, replay5, nonce0,
					   wrapped3, 32);
			wpa_mic(ptk, ep + 32, 99 + 32);
			/* FRITZ sends group message 1 protected by the PTK. */
			memset(f, 0, sizeof(f));
			f[0] = 0x08; f[1] = 0x42;
			memcpy(f + 4, sta_mac, 6);
			memcpy(f + 10, ap_mac, 6);
			memcpy(f + 16, ap_mac, 6);
			memset(plain_ep, 0, sizeof(plain_ep));
			plain_ep[0] = 0xaa; plain_ep[1] = 0xaa; plain_ep[2] = 0x03;
			plain_ep[6] = 0x88; plain_ep[7] = 0x8e;
			elen = n - 32;
			memcpy(plain_ep + 8, ep + 32, elen);
			if (inic_ccmp_encrypt(ptk + 32, pn_ep, f, 24, 0,
					     plain_ep, 8 + elen, ct) != 0)
				return 81;
			f[24] = 1; f[25] = 0; f[26] = 0; f[27] = 0x20;
			f[28] = 0; f[29] = 0; f[30] = 0; f[31] = 0;
			memcpy(f + 32, ct, 8 + elen + 8);
			inic_sta_rx(&st, f, 24 + 8 + 8 + elen + 8);
		}
		if (st.state != INIC_STA_STATE_CONNECTED ||
		    st.wpa_state != INIC_STA_WPA_READY || st.gtk_len != 16 ||
		    st.gtk_keyid != 1 || memcmp(st.gtk, gtk2, 16) != 0 ||
		    nsent != 13 || st.eapol_tx != 5)
			return 77;
		{
			unsigned char plain[160], buf[99], dpn[6], h[20];
			unsigned int plen = 0;
			unsigned char *e = plain + 8;

			if (sent[12][1] != 0x41 || sent_len[12] != 24 + 8 + 8 + 99 + 8)
				return 78;
			dpn[5] = sent[12][24]; dpn[4] = sent[12][25];
			dpn[3] = sent[12][28]; dpn[2] = sent[12][29];
			dpn[1] = sent[12][30]; dpn[0] = sent[12][31];
			if (inic_ccmp_decrypt(ptk + 32, dpn, sent[12], 24, 0,
					     sent[12] + 32, sent_len[12] - 32,
					     plain, &plen) != 0 ||
			    plen != 8 + 99 || plain[6] != 0x88 || plain[7] != 0x8e)
				return 78;
			memcpy(buf, e, 99);
			memset(buf + 81, 0, 16);
			inic_hmac_sha1(ptk, 16, buf, 99, h);
			if (e[4] != 2 || e[5] != 0x03 || e[6] != 0x02 ||
			    memcmp(e + 9, replay5, 8) != 0 ||
			    memcmp(h, e + 81, 16) != 0 ||
			    e[97] != 0 || e[98] != 0)
				return 78;
		}
		/* Group RX frame uses the new GTK and key id 1. */
		memset(f, 0, sizeof(f));
		f[0] = 0x08; f[1] = 0x42;
		memcpy(f + 4, bcast, 6);
		memcpy(f + 10, ap_mac, 6);
		memcpy(f + 16, ap_mac, 6);
		{
			unsigned char plain[64], ct[64];

			memset(plain, 0x66, 36);
			plain[0] = 0xaa; plain[1] = 0xaa; plain[2] = 0x03;
			plain[3] = 0; plain[4] = 0; plain[5] = 0;
			plain[6] = 0x08; plain[7] = 0x00;
			if (inic_ccmp_encrypt(gtk2, pn2, f, 24, 0, plain,
					      36, ct) != 0)
				return 79;
			f[24] = 1; f[25] = 0; f[26] = 0; f[27] = 0x60;
			f[28] = 0; f[29] = 0; f[30] = 0; f[31] = 0;
			memcpy(f + 32, ct, 36 + 8);
		}
		to_host_len = 0;
		{
			unsigned int rx_before = st.rx_data;

			inic_sta_rx(&st, f, 24 + 8 + 36 + 8);
			if (st.dropped != 1 || st.rx_data != rx_before + 1 ||
			    to_host_len != 42 ||
			    memcmp(to_host, bcast, 6) != 0 ||
			    memcmp(to_host + 6, ap_mac, 6) != 0 ||
			    to_host[12] != 0x08 || to_host[13] != 0x00 ||
			    to_host[14] != 0x66 || to_host[41] != 0x66)
				return 80;
		}
	}
	printf("test_sta: ok (open + wpa2 + rekey + beacon timeout)\n");
	return 0;
}

/* ---- minimal DHCP + ARP responder host test --------------------------- */

static void put_be32(unsigned char *p, unsigned int v)
{
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

static unsigned int make_dhcp_reply_eth(unsigned char *eth, unsigned char mtype,
					unsigned int xid,
					const unsigned char yiaddr[4],
					const unsigned char srv[4])
{
	static const unsigned char bcast_ip[4] = { 255, 255, 255, 255 };
	unsigned char *ip = eth + 14, *udp = ip + 20, *dh = udp + 8, *p;
	static const unsigned char mask[4] = { 255, 255, 255, 0 };
	static const unsigned char gw[4] = { 192, 168, 178, 1 };

	memset(eth, 0, 342);
	memcpy(eth, sta_mac, 6);
	memcpy(eth + 6, ap_mac, 6);
	eth[12] = 0x08;
	eth[13] = 0x00;
	ip[0] = 0x45;
	put_be16(ip + 2, 328);
	ip[8] = 64;
	ip[9] = 17;
	memcpy(ip + 12, srv, 4);
	memcpy(ip + 16, bcast_ip, 4);
	put_be16(udp + 0, 67);
	put_be16(udp + 2, 68);
	put_be16(udp + 4, 308);
	dh[0] = 2;
	dh[1] = 1;
	dh[2] = 6;
	put_be32(dh + 4, xid);
	memcpy(dh + 16, yiaddr, 4);
	memcpy(dh + 28, sta_mac, 6);
	dh[236] = 0x63;
	dh[237] = 0x82;
	dh[238] = 0x53;
	dh[239] = 0x63;
	p = dh + 240;
	*p++ = 53; *p++ = 1; *p++ = mtype;
	*p++ = 54; *p++ = 4; memcpy(p, srv, 4); p += 4;
	*p++ = 1; *p++ = 4; memcpy(p, mask, 4); p += 4;
	*p++ = 3; *p++ = 4; memcpy(p, gw, 4); p += 4;
	*p++ = 6; *p++ = 4; memcpy(p, gw, 4); p += 4;
	*p++ = 51; *p++ = 4; put_be32(p, 3600); p += 4;
	*p++ = 255;
	while (p < dh + 300)
		*p++ = 0;
	return 342;
}

static unsigned int wrap_fromds(unsigned char *f, const unsigned char *eth,
				unsigned int elen)
{
	memset(f, 0, 24 + 8 + elen);
	f[0] = 0x08;
	f[1] = 0x02; /* FromDS */
	memcpy(f + 4, sta_mac, 6);
	memcpy(f + 10, ap_mac, 6);
	memcpy(f + 16, ap_mac, 6);
	f[24] = 0xaa; f[25] = 0xaa; f[26] = 0x03;
	f[27] = 0; f[28] = 0; f[29] = 0;
	f[30] = eth[12];
	f[31] = eth[13];
	memcpy(f + 32, eth + 14, elen - 14);
	return 32 + elen - 14;
}

static int run_dhcp(void)
{
	struct inic_sta st;
	unsigned char f[512], eth[512], out[128];
	unsigned char offer_ip[4] = { 192, 168, 178, 123 };
	unsigned char srv[4] = { 192, 168, 178, 1 };
	unsigned int n, xid, l;

	inic_sta_init(&st, &ops, sta_mac);
	inic_sta_set_dhcp(&st, 1);
	nsent = 0;
	to_host_len = 0;
	if (inic_sta_start(&st, 6, (const unsigned char *)"dhcp24", 6) != 0)
		return 90;
	n = make_beacon(f, "dhcp24");
	inic_sta_rx(&st, f, n);
	n = make_auth_rsp(f, sta_mac, 2, 0);
	inic_sta_rx(&st, f, n);
	n = make_assoc_rsp(f, sta_mac, 0);
	inic_sta_rx(&st, f, n);
	if (st.state != INIC_STA_STATE_CONNECTED ||
	    st.dhcp_state != INIC_STA_DHCP_SELECT || nsent != 4 ||
	    st.dhcp_tx != 1)
		return 91;
	/* Discover frame: broadcast Ethernet/IP, UDP 68->67, DHCP option 53=1. */
	if (sent[3][0] != 0x08 || sent[3][1] != 0x01 ||
	    sent_len[3] != 24 + 8 + 328 || sent[3][24] != 0xaa ||
	    sent[3][30] != 0x08 || sent[3][31] != 0x00 ||
	    sent[3][32 + 16] != 255 || sent[3][32 + 17] != 255 ||
	    sent[3][32 + 18] != 255 || sent[3][32 + 19] != 255 ||
	    sent[3][32 + 20] != 0 || sent[3][32 + 21] != 68 ||
	    sent[3][32 + 22] != 0 || sent[3][32 + 23] != 67 ||
	    sent[3][32 + 28] != 1 ||
	    sent[3][32 + 28 + 236] != 0x63 ||
	    sent[3][32 + 28 + 240] != 53 ||
	    sent[3][32 + 28 + 242] != 1)
		return 92;
	xid = ((unsigned int)sent[3][32 + 28 + 4] << 24) |
	      ((unsigned int)sent[3][32 + 28 + 5] << 16) |
	      ((unsigned int)sent[3][32 + 28 + 6] << 8) |
	      sent[3][32 + 28 + 7];
	if (xid == 0 || xid != st.dhcp_xid)
		return 93;
	/* DHCPOFFER -> DHCPREQUEST with requested IP and server id. */
	make_dhcp_reply_eth(eth, 2, xid, offer_ip, srv);
	n = wrap_fromds(f, eth, 342);
	inic_sta_rx(&st, f, n);
	if (st.dhcp_state != INIC_STA_DHCP_REQUEST || nsent != 5 ||
	    st.dhcp_rx != 1 || st.dhcp_tx != 2)
		return 94;
	if (sent[4][32 + 28 + 240] != 53 ||
	    sent[4][32 + 28 + 242] != 3 ||
	    sent[4][32 + 28 + 243] != 50 ||
	    memcmp(sent[4] + 32 + 28 + 245, offer_ip, 4) != 0 ||
	    sent[4][32 + 28 + 249] != 54 ||
	    memcmp(sent[4] + 32 + 28 + 251, srv, 4) != 0)
		return 95;
	/* DHCPACK -> lease bound and exposed in status. */
	make_dhcp_reply_eth(eth, 5, xid, offer_ip, srv);
	n = wrap_fromds(f, eth, 342);
	inic_sta_rx(&st, f, n);
	if (st.dhcp_state != INIC_STA_DHCP_BOUND || nsent != 5 ||
	    st.dhcp_rx != 2)
		return 96;
	l = inic_sta_status(&st, out, sizeof(out));
	if (l != sizeof(struct inic_sta_status_hdr) ||
	    inic_get_le32(out + 60) != INIC_STA_DHCP_BOUND ||
	    memcmp(out + 64, offer_ip, 4) != 0 ||
	    memcmp(out + 68, "\xff\xff\xff\x00", 4) != 0 ||
	    memcmp(out + 72, srv, 4) != 0 ||
	    inic_get_le32(out + 80) != 2 ||
	    inic_get_le32(out + 84) != 2 ||
	    inic_get_le32(out + 88) != 3600)
		return 97;
	/* ARP request for the leased IP gets a reply from the station MAC. */
	memset(eth, 0, 42);
	memcpy(eth, bcast, 6);
	memcpy(eth + 6, peer_mac, 6);
	eth[12] = 0x08;
	eth[13] = 0x06;
	put_be16(eth + 14, 1);
	put_be16(eth + 16, 0x0800);
	eth[18] = 6;
	eth[19] = 4;
	put_be16(eth + 20, 1);
	memcpy(eth + 22, peer_mac, 6);
	eth[28] = 192; eth[29] = 168; eth[30] = 178; eth[31] = 1;
	memcpy(eth + 38, offer_ip, 4);
	n = wrap_fromds(f, eth, 42);
	inic_sta_rx(&st, f, n);
	if (nsent != 6 || sent[5][0] != 0x08 || sent[5][1] != 0x01 ||
	    sent[5][30] != 0x08 || sent[5][31] != 0x06 ||
	    sent[5][32 + 6] != 0 || sent[5][32 + 7] != 2 ||
	    memcmp(sent[5] + 32 + 8, sta_mac, 6) != 0 ||
	    memcmp(sent[5] + 32 + 14, offer_ip, 4) != 0 ||
	    memcmp(sent[5] + 32 + 18, peer_mac, 6) != 0 ||
	    sent[5][32 + 24] != 192 || sent[5][32 + 25] != 168 ||
	    sent[5][32 + 26] != 178 || sent[5][32 + 27] != 1)
		return 98;
	/* ICMP echo request for the leased IP gets an echo reply. */
	{
		unsigned char *q, *ic, *rip, *ric;

		memset(eth, 0, 58);
		memcpy(eth, sta_mac, 6);
		memcpy(eth + 6, peer_mac, 6);
		eth[12] = 0x08;
		eth[13] = 0x00;
		q = eth + 14;
		q[0] = 0x45;
		put_be16(q + 2, 44);
		q[8] = 64;
		q[9] = 1;
		q[12] = 192; q[13] = 168; q[14] = 178; q[15] = 1;
		memcpy(q + 16, offer_ip, 4);
		ic = q + 20;
		ic[0] = 8;
		ic[1] = 0;
		ic[4] = 0x12;
		ic[5] = 0x34;
		ic[6] = 0;
		ic[7] = 1;
		memset(ic + 8, 0x55, 16);
		put_be16(ic + 2, csum16(ic, 24));
		n = wrap_fromds(f, eth, 58);
		inic_sta_rx(&st, f, n);
		if (nsent != 7 || sent_len[6] != 32 + 44 ||
		    sent[6][30] != 0x08 || sent[6][31] != 0x00)
			return 99;
		rip = sent[6] + 32;
		ric = rip + 20;
		if (rip[9] != 1 || memcmp(rip + 12, offer_ip, 4) != 0 ||
		    rip[16] != 192 || rip[19] != 1 ||
		    ric[0] != 0 || ric[1] != 0 ||
		    csum16(ric, 24) != 0 ||
		    memcmp(ric + 8, ic + 8, 16) != 0)
			return 100;
	}
	/* Lease timer: at T1 the client sends a renew request (ciaddr set). */
	{
		st.dhcp_lease = 4;
		st.dhcp_age_s = 0;
		st.dhcp_accum_us = 0;
		st.dhcp_last_tick_us = 0;
		st.last_beacon_us = 1000000;
		inic_sta_tick(&st, 1000000);
		if (nsent != 7 || st.dhcp_state != INIC_STA_DHCP_BOUND)
			return 101;
		inic_sta_tick(&st, 2000000);
		if (nsent != 8 || st.dhcp_state != INIC_STA_DHCP_RENEW ||
		    st.dhcp_tx != 3)
			return 102;
		if (memcmp(sent[7] + 32 + 12, offer_ip, 4) != 0 ||
		    memcmp(sent[7] + 32 + 28 + 12, offer_ip, 4) != 0 ||
		    sent[7][32 + 28 + 240] != 53 ||
		    sent[7][32 + 28 + 242] != 3 ||
		    sent[7][32 + 28 + 243] != 61)
			return 103;
		make_dhcp_reply_eth(eth, 5, st.dhcp_xid, offer_ip, srv);
		n = wrap_fromds(f, eth, 342);
		inic_sta_rx(&st, f, n);
		if (st.dhcp_state != INIC_STA_DHCP_BOUND || nsent != 8 ||
		    st.dhcp_age_s != 0 || st.dhcp_rx != 3)
			return 104;
	}
	printf("test_dhcp: ok\n");
	return 0;
}
