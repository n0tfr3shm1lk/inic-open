/* SPDX-License-Identifier: GPL-2.0 */
/* Host test for the open-system station state machine (firmware/src/sta.c). */
#include <stdio.h>
#include <string.h>
#include "sta.h"
#include "util.h"

static const unsigned char sta_mac[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const unsigned char ap_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
static const unsigned char peer_mac[6] = { 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb };
static const unsigned char bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static unsigned char sent[16][1100];
static unsigned int sent_len[16], sent_rate[16];
static int nsent;

static unsigned char to_host[1024];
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
		unsigned char out[64];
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

	printf("test_sta: ok\n");
	return 0;
}
