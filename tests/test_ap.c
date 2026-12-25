/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ap.h"
#include "crypto.h"

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

/* ---- fake hardware ---------------------------------------------------- */

struct tx_rec {
	unsigned char f[INIC_AP_FRAME_MAX];
	unsigned int len, rate, flags;
};

static struct tx_rec txq[32];
static unsigned int ntx;
static int fake_channel;
static int fake_width;
static int fake_set_channel_rc;
static int fake_tx_rc;
static int fake_beacon_rc;
static unsigned char beacon[256];
static unsigned int beacon_len, beacon_int, beacon_band5, beacon_on;
static unsigned char host_eth[2048];
static unsigned int host_len, host_count;

static int f_set_channel(int ch, int width)
{
	fake_channel = ch;
	fake_width = width;
	return fake_set_channel_rc;
}

static int f_tx(const inic_u8 *frame, inic_u32 len, inic_u32 rate, inic_u32 flags)
{
	if (fake_tx_rc)
		return fake_tx_rc;
	CHECK(ntx < 32 && len <= INIC_AP_FRAME_MAX);
	memcpy(txq[ntx].f, frame, len);
	txq[ntx].len = len;
	txq[ntx].rate = rate;
	txq[ntx].flags = flags;
	ntx++;
	return 0;
}

static int f_beacon_set(const inic_u8 *frame, inic_u32 len, inic_u32 tu, int band5)
{
	if (fake_beacon_rc)
		return fake_beacon_rc;
	CHECK(len <= sizeof(beacon));
	memcpy(beacon, frame, len);
	beacon_len = len;
	beacon_int = tu;
	beacon_band5 = (unsigned int)band5;
	beacon_on = 1;
	return 0;
}

static int f_beacon_tim(inic_u32 off, const inic_u8 *data, inic_u32 len)
{
	if (off + len > beacon_len)
		return -1;
	memcpy(beacon + off, data, len);
	return 0;
}

static void f_beacon_stop(void)
{
	beacon_on = 0;
}

static void f_to_host(const inic_u8 *eth, inic_u32 len)
{
	CHECK(len <= sizeof(host_eth));
	memcpy(host_eth, eth, len);
	host_len = len;
	host_count++;
}

static const struct inic_ap_ops ops = {
	.set_channel = f_set_channel,
	.tx = f_tx,
	.beacon_set = f_beacon_set,
	.beacon_tim = f_beacon_tim,
	.beacon_stop = f_beacon_stop,
	.to_host = f_to_host,
};

static const unsigned char AP_MAC[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const unsigned char STA_A[6] = { 0x02, 0xaa, 0xaa, 0xaa, 0xaa, 0x01 };
static const unsigned char STA_B[6] = { 0x02, 0xbb, 0xbb, 0xbb, 0xbb, 0x02 };
static const unsigned char BCAST[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static struct inic_ap ap;

static void reset_fake(void)
{
	ntx = 0;
	host_count = 0;
	host_len = 0;
	fake_set_channel_rc = fake_tx_rc = fake_beacon_rc = 0;
	fake_width = -1;
	beacon_on = 0;
}

static void start_ap(unsigned int ch, unsigned int flags)
{
	unsigned int bi = 0;

	reset_fake();
	inic_ap_init(&ap, &ops, AP_MAC);
	CHECK(inic_ap_start(&ap, ch, 0, flags, (const inic_u8 *)"testnet", 7, &bi) == 0);
	CHECK(bi == 100);
}

/* ---- frame helpers ------------------------------------------------------ */

static unsigned int mk_mgmt(unsigned char *b, unsigned char subtype,
			    const unsigned char *da, const unsigned char *sa,
			    const unsigned char *bssid)
{
	memset(b, 0, 24);
	b[0] = (unsigned char)(subtype << 4);
	memcpy(b + 4, da, 6);
	memcpy(b + 10, sa, 6);
	memcpy(b + 16, bssid, 6);
	return 24;
}

static unsigned int put_ie(unsigned char *p, unsigned char id, const void *d, unsigned char l)
{
	p[0] = id;
	p[1] = l;
	memcpy(p + 2, d, l);
	return 2u + l;
}

static void send_auth(const unsigned char *sa, unsigned int alg, unsigned int seq)
{
	unsigned char f[64];
	unsigned int n = mk_mgmt(f, 11, AP_MAC, sa, AP_MAC);

	f[n++] = (unsigned char)alg;
	f[n++] = (unsigned char)(alg >> 8);
	f[n++] = (unsigned char)seq;
	f[n++] = (unsigned char)(seq >> 8);
	f[n++] = 0;
	f[n++] = 0;
	inic_ap_rx(&ap, f, n);
}

static const unsigned char RATES_OK[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
static const unsigned char RATES_BAD[] = { 0x01, 0x03 };

static void send_assoc_ex(const unsigned char *sa, const char *ssid,
			  const unsigned char *rates, unsigned int nrates, int reassoc)
{
	unsigned char f[128];
	unsigned int n = mk_mgmt(f, reassoc ? 2 : 0, AP_MAC, sa, AP_MAC);

	f[n++] = 0x01; /* capability ESS */
	f[n++] = 0x00;
	f[n++] = 10; /* listen interval */
	f[n++] = 0;
	if (reassoc) {
		memcpy(f + n, AP_MAC, 6);
		n += 6;
	}
	n += put_ie(f + n, 0, ssid, (unsigned char)strlen(ssid));
	n += put_ie(f + n, 1, rates, (unsigned char)nrates);
	inic_ap_rx(&ap, f, n);
}

static void send_assoc(const unsigned char *sa)
{
	send_assoc_ex(sa, "testnet", RATES_OK, sizeof(RATES_OK), 0);
}

static unsigned int le16(const unsigned char *p)
{
	return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static unsigned int be16(const unsigned char *p)
{
	return ((unsigned int)p[0] << 8) | p[1];
}

static void put_be16(unsigned char *p, unsigned int v)
{
	p[0] = (unsigned char)(v >> 8);
	p[1] = (unsigned char)v;
}

static void join(const unsigned char *sa)
{
	send_auth(sa, 0, 1);
	send_assoc(sa);
	ntx = 0;
}

static void send_null_pm(const unsigned char *sa, int pm)
{
	unsigned char f[32];
	unsigned int n = mk_mgmt(f, 4, AP_MAC, sa, AP_MAC);

	f[0] = 0x48; /* data, null function */
	f[1] = (unsigned char)(0x01 | (pm ? 0x10 : 0));
	inic_ap_rx(&ap, f, n);
}

static void send_pspoll(const unsigned char *sa, unsigned int aid)
{
	unsigned char f[20];

	memset(f, 0, sizeof(f));
	f[0] = 0xa4; /* control, PS-Poll */
	f[2] = (unsigned char)(aid | 0xc000); /* AID with the two high bits set */
	f[3] = (unsigned char)((aid | 0xc000) >> 8);
	memcpy(f + 4, AP_MAC, 6);
	memcpy(f + 10, sa, 6);
	inic_ap_rx(&ap, f, 16);
}

static void send_data(const unsigned char *sa, const unsigned char *da, unsigned char sub,
		      unsigned char flags, const void *pl, unsigned int pllen,
		      unsigned int ethertype)
{
	unsigned char f[256];
	unsigned int n = 24;

	memset(f, 0, sizeof(f));
	f[0] = (unsigned char)(0x08 | (sub << 4));
	f[1] = flags;
	memcpy(f + 4, AP_MAC, 6);
	memcpy(f + 10, sa, 6);
	memcpy(f + 16, da, 6);
	if (sub & 8)
		n += 2;
	f[n++] = 0xaa;
	f[n++] = 0xaa;
	f[n++] = 0x03;
	f[n++] = 0;
	f[n++] = 0;
	f[n++] = 0;
	f[n++] = (unsigned char)(ethertype >> 8);
	f[n++] = (unsigned char)ethertype;
	memcpy(f + n, pl, pllen);
	inic_ap_rx(&ap, f, n + pllen);
}

static void send_dhcp_frame(const unsigned char *sa, const unsigned char *da,
			    const void *pl, unsigned int pllen)
{
	unsigned char f[512];
	unsigned int n = 24;

	memset(f, 0, sizeof(f));
	f[0] = 0x08;
	f[1] = 0x01; /* ToDS */
	memcpy(f + 4, AP_MAC, 6);
	memcpy(f + 10, sa, 6);
	memcpy(f + 16, da, 6);
	f[n++] = 0xaa;
	f[n++] = 0xaa;
	f[n++] = 0x03;
	f[n++] = 0;
	f[n++] = 0;
	f[n++] = 0;
	f[n++] = 0x08;
	f[n++] = 0x00;
	memcpy(f + n, pl, pllen);
	inic_ap_rx(&ap, f, n + pllen);
}

static unsigned int mk_dhcp(unsigned char *b, unsigned char msgtype,
			    const unsigned char *xid, int request)
{
	unsigned char *dh = b + 28, *o;

	memset(b, 0, 328);
	b[0] = 0x45;
	b[2] = 328 >> 8;
	b[3] = 328 & 0xff;
	b[8] = 64;
	b[9] = 17;
	b[16] = b[17] = b[18] = b[19] = 255;
	b[20] = 0; b[21] = 68; b[22] = 0; b[23] = 67;
	b[24] = (8 + 300) >> 8; b[25] = (8 + 300) & 0xff;
	dh[0] = 1;
	dh[1] = 1;
	dh[2] = 6;
	memcpy(dh + 4, xid, 4);
	dh[10] = 0x80; /* broadcast flag */
	memcpy(dh + 28, STA_A, 6);
	dh[236] = 0x63; dh[237] = 0x82; dh[238] = 0x53; dh[239] = 0x63;
	o = dh + 240;
	*o++ = 53; *o++ = 1; *o++ = msgtype;
	if (request) {
		*o++ = 50; *o++ = 4; *o++ = 192; *o++ = 168; *o++ = 4; *o++ = 10;
		*o++ = 54; *o++ = 4; *o++ = 192; *o++ = 168; *o++ = 4; *o++ = 1;
	}
	*o++ = 255;
	return 328;
}

static void test_dhcp_server(void)
{
	unsigned char p[512];
	const unsigned char xid[4] = { 0x12, 0x34, 0x56, 0x78 };
	unsigned int n, ipoff, dhoff, o;

	start_ap(6, 0);
	join(STA_A);
	n = mk_dhcp(p, 1, xid, 0); /* DISCOVER */
	send_dhcp_frame(STA_A, BCAST, p, n);
	CHECK(ntx == 1 && host_count == 0);
	CHECK(txq[0].f[0] == 0x08 && txq[0].f[1] == 0x02);
	CHECK(memcmp(txq[0].f + 4, BCAST, 6) == 0);
	ipoff = 24 + 8;
	dhoff = ipoff + 20 + 8;
	CHECK(txq[0].f[ipoff] == 0x45 && txq[0].f[ipoff + 9] == 17);
	CHECK(memcmp(txq[0].f + ipoff + 16, BCAST, 4) == 0);
	CHECK(memcmp(txq[0].f + dhoff + 4, xid, 4) == 0);
	CHECK(txq[0].f[dhoff] == 2); /* BOOTREPLY */
	CHECK(txq[0].f[dhoff + 16] == 192 && txq[0].f[dhoff + 17] == 168 &&
	      txq[0].f[dhoff + 18] == 4 && txq[0].f[dhoff + 19] == 10);
	CHECK(txq[0].f[dhoff + 240] == 53 && txq[0].f[dhoff + 241] == 1 &&
	      txq[0].f[dhoff + 242] == 2);

	n = mk_dhcp(p, 3, xid, 1); /* REQUEST */
	send_dhcp_frame(STA_A, BCAST, p, n);
	CHECK(ntx == 2 && host_count == 0);
	CHECK(txq[1].f[dhoff + 240] == 53 && txq[1].f[dhoff + 242] == 5);
	for (o = dhoff + 240; o < dhoff + 300; o++) {
		if (txq[1].f[o] == 54) {
			CHECK(txq[1].f[o + 2] == 192 && txq[1].f[o + 3] == 168 &&
			      txq[1].f[o + 4] == 4 && txq[1].f[o + 5] == 1);
			break;
		}
	}
	CHECK(o < dhoff + 300);
}

static void test_gateway_arp_icmp(void)
{
	unsigned char arp[28], ip[64];
	unsigned int i;

	start_ap(6, 0);
	join(STA_A);

	memset(arp, 0, sizeof(arp));
	arp[0] = 0; arp[1] = 1;
	arp[2] = 0x08; arp[3] = 0x00;
	arp[4] = 6; arp[5] = 4;
	arp[6] = 0; arp[7] = 1; /* request */
	memcpy(arp + 8, STA_A, 6);
	arp[14] = 192; arp[15] = 168; arp[16] = 4; arp[17] = 10;
	arp[24] = 192; arp[25] = 168; arp[26] = 4; arp[27] = 1;
	send_data(STA_A, BCAST, 0, 0x01, arp, sizeof(arp), 0x0806);
	CHECK(ntx == 1 && host_count == 0);
	CHECK(txq[0].f[0] == 0x08 && memcmp(txq[0].f + 4, STA_A, 6) == 0);
	CHECK(txq[0].f[30] == 0x08 && txq[0].f[31] == 0x06);
	CHECK(txq[0].f[38] == 0 && txq[0].f[39] == 2); /* reply */
	CHECK(memcmp(txq[0].f + 40, AP_MAC, 6) == 0);
	CHECK(txq[0].f[46] == 192 && txq[0].f[47] == 168 &&
	      txq[0].f[48] == 4 && txq[0].f[49] == 1);
	CHECK(memcmp(txq[0].f + 50, STA_A, 6) == 0);
	CHECK(txq[0].f[56] == 192 && txq[0].f[57] == 168 &&
	      txq[0].f[58] == 4 && txq[0].f[59] == 10);

	memset(ip, 0, sizeof(ip));
	ip[0] = 0x45;
	ip[2] = 0; ip[3] = 32;
	ip[8] = 64; ip[9] = 1;
	ip[12] = 192; ip[13] = 168; ip[14] = 4; ip[15] = 10;
	ip[16] = 192; ip[17] = 168; ip[18] = 4; ip[19] = 1;
	ip[20] = 8; ip[21] = 0;
	ip[24] = 0x12; ip[25] = 0x34; ip[26] = 0; ip[27] = 1;
	ip[28] = 0xde; ip[29] = 0xad; ip[30] = 0xbe; ip[31] = 0xef;
	send_data(STA_A, AP_MAC, 0, 0x01, ip, 32, 0x0800);
	CHECK(ntx == 2 && host_count == 0);
	CHECK(txq[1].f[0] == 0x08 && memcmp(txq[1].f + 4, STA_A, 6) == 0);
	CHECK(txq[1].f[30] == 0x08 && txq[1].f[31] == 0x00);
	CHECK(txq[1].f[32] == 0x45 && txq[1].f[32 + 9] == 1);
	CHECK(txq[1].f[32 + 12] == 192 && txq[1].f[32 + 15] == 1);
	CHECK(txq[1].f[32 + 16] == 192 && txq[1].f[32 + 19] == 10);
	CHECK(txq[1].f[32 + 20] == 0 && txq[1].f[32 + 21] == 0);
	CHECK(txq[1].f[32 + 24] == 0x12 && txq[1].f[32 + 25] == 0x34);
	CHECK(txq[1].f[32 + 26] == 0 && txq[1].f[32 + 27] == 1);
	CHECK(memcmp(txq[1].f + 32 + 28, ip + 28, 4) == 0);
	/* IP header checksum must verify to zero. */
	{
		unsigned int sum = 0;

		for (i = 0; i < 20; i += 2)
			sum += ((unsigned int)txq[1].f[32 + i] << 8) |
			       txq[1].f[32 + i + 1];
		while (sum >> 16)
			sum = (sum & 0xffff) + (sum >> 16);
		CHECK((sum & 0xffff) == 0xffff);
	}
}

static const unsigned char *find_ie(const unsigned char *p, unsigned int len,
				    unsigned char id, unsigned char *l)
{
	while (len >= 2) {
		if (p[0] == id) {
			*l = p[1];
			return p + 2;
		}
		len -= 2u + p[1];
		p += 2u + p[1];
	}
	return NULL;
}

/* ---- WPA2-PSK helpers -------------------------------------------------- */

static const unsigned char RSN_IE[] = {
	48, 20, 0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,
	0x00, 0x00
};

static void send_assoc_wpa(const unsigned char *sa, int with_rsn)
{
	unsigned char f[160];
	unsigned int n = mk_mgmt(f, 0, AP_MAC, sa, AP_MAC);

	f[n++] = 0x11; /* capability: ESS | Privacy */
	f[n++] = 0x00;
	f[n++] = 10; /* listen interval */
	f[n++] = 0;
	n += put_ie(f + n, 0, "wpattest", 8);
	n += put_ie(f + n, 1, RATES_OK, sizeof(RATES_OK));
	if (with_rsn) {
		memcpy(f + n, RSN_IE, sizeof(RSN_IE));
		n += sizeof(RSN_IE);
	}
	inic_ap_rx(&ap, f, n);
}

static void start_ap_wpa(void)
{
	unsigned int bi = 0;

	reset_fake();
	inic_ap_init(&ap, &ops, AP_MAC);
	CHECK(inic_ap_set_pass(&ap, (const inic_u8 *)"testpass1", 9) == 0);
	CHECK(inic_ap_start(&ap, 6, 0, 0, (const inic_u8 *)"wpattest", 8,
			    &bi) == 0);
}

/* Send an 802.11 data frame from a station, optionally CCMP protected. */
static void send_prot_data(const unsigned char *sa, const unsigned char *da,
			   const void *pl, unsigned int pllen,
			   unsigned int ethertype, const unsigned char *key,
			   const unsigned char *pn, unsigned char keyid)
{
	unsigned char f[600], llc[512], cipher[600];
	unsigned int n = 0;

	llc[n++] = 0xaa; llc[n++] = 0xaa; llc[n++] = 0x03;
	llc[n++] = 0; llc[n++] = 0; llc[n++] = 0;
	llc[n++] = (unsigned char)(ethertype >> 8);
	llc[n++] = (unsigned char)ethertype;
	memcpy(llc + n, pl, pllen);
	n += pllen;
	memset(f, 0, 40);
	f[0] = 0x08;
	f[1] = 0x41; /* ToDS | Protected */
	memcpy(f + 4, AP_MAC, 6);
	memcpy(f + 10, sa, 6);
	memcpy(f + 16, da, 6);
	CHECK(inic_ccmp_encrypt(key, pn, f, 24, 0, llc, n, cipher) == 0);
	f[24] = pn[5]; f[25] = pn[4]; f[26] = 0;
	f[27] = (unsigned char)(0x20 | ((keyid & 3) << 6));
	f[28] = pn[3]; f[29] = pn[2]; f[30] = pn[1]; f[31] = pn[0];
	memcpy(f + 32, cipher, n + 8);
	inic_ap_rx(&ap, f, 32 + n + 8);
}

static void send_eapol_data(const unsigned char *sa, const unsigned char *eapol,
			    unsigned int elen)
{
	unsigned char f[512], llc[512];
	unsigned int n = 0;

	llc[n++] = 0xaa; llc[n++] = 0xaa; llc[n++] = 0x03;
	llc[n++] = 0; llc[n++] = 0; llc[n++] = 0;
	llc[n++] = 0x88; llc[n++] = 0x8e;
	memcpy(llc + n, eapol, elen);
	n += elen;
	memset(f, 0, 24);
	f[0] = 0x08;
	f[1] = 0x01; /* ToDS */
	memcpy(f + 4, AP_MAC, 6);
	memcpy(f + 10, sa, 6);
	memcpy(f + 16, AP_MAC, 6);
	memcpy(f + 24, llc, n);
	inic_ap_rx(&ap, f, 24 + n);
}

static void test_wpa(void)
{
	unsigned char l = 0, eth[64], pn[6], snonce[32], eapol[256], hash[20];
	unsigned char pmk[32], ptk[48], kck[16], kek[16], tk[16], data[76];
	unsigned char dec[128], cipher[256], kd[64], kdplain[64];
	const unsigned char *ie, *a, *b, *n1, *n2, *t;
	unsigned int i, len, dlen, kdlen;

	start_ap_wpa();

	/* A restart gives a fresh GTK: the RNG is not a fixed key hash. */
	{
		unsigned char gtk0[16];

		memcpy(gtk0, ap.gtk, 16);
		start_ap_wpa();
		CHECK(memcmp(gtk0, ap.gtk, 16) != 0);
	}

	/* Beacon carries the Privacy bit and the RSN IE. */
	CHECK(le16(beacon + 24 + 10) == 0x0011);
	ie = find_ie(beacon + 36, beacon_len - 36, 48, &l);
	CHECK(ie && l == 20 && ie[0] == 1 && ie[1] == 0);
	CHECK(ie[5] == 0x04 && ie[11] == 0x04 && ie[17] == 0x02);

	/* Association without RSN IE is refused, with it the handshake starts. */
	send_auth(STA_A, 0, 1);
	ntx = 0;
	send_assoc_wpa(STA_A, 0);
	CHECK(ntx == 1 && txq[0].f[0] == 0x10 && le16(txq[0].f + 26) == 40);
	CHECK(ap.sta[0].state == INIC_AP_STA_AUTH);

	ntx = 0;
	send_assoc_wpa(STA_A, 1);
	CHECK(ntx == 2);
	CHECK(txq[0].f[0] == 0x10 && le16(txq[0].f + 24) == 0x0011 &&
	      le16(txq[0].f + 26) == 0);
	/* Message 1: FromDS, unprotected EAPOL-Key, key info 0x008a, no MIC. */
	CHECK(txq[1].f[0] == 0x08 && (txq[1].f[1] & 0x02) &&
	      !(txq[1].f[1] & 0x40));
	CHECK(txq[1].f[24] == 0xaa && txq[1].f[31] == 0x8e);
	CHECK(txq[1].f[32] == 2 && txq[1].f[33] == 3);
	CHECK(be16(txq[1].f + 37) == 0x008a);
	CHECK(txq[1].f[32 + 17] == ap.sta[0].anonce[0]);
	CHECK(ap.sta[0].wpa_state == INIC_AP_WPA_WAIT_M2);

	/* Compute the station side PTK and build message 2. */
	inic_pbkdf2_sha1((const unsigned char *)"testpass1", 9,
			 (const unsigned char *)"wpattest", 8, 4096, pmk);
	for (i = 0; i < 32; i++)
		snonce[i] = (unsigned char)(0x40 + i);
	a = AP_MAC; b = STA_A; n1 = ap.sta[0].anonce; n2 = snonce;
	if (memcmp(a, b, 6) > 0) { t = a; a = b; b = t; }
	if (memcmp(n1, n2, 32) > 0) { t = n1; n1 = n2; n2 = t; }
	memcpy(data, a, 6);
	memcpy(data + 6, b, 6);
	memcpy(data + 12, n1, 32);
	memcpy(data + 44, n2, 32);
	inic_sha1_prf(pmk, 32, "Pairwise key expansion", data, 76, ptk, 48);
	memcpy(kck, ptk, 16);
	memcpy(kek, ptk + 16, 16);
	memcpy(tk, ptk + 32, 16);

	memset(eapol, 0, sizeof(eapol));
	eapol[0] = 2; eapol[1] = 3;
	put_be16(eapol + 2, 95 + sizeof(RSN_IE));
	eapol[4] = 2;
	put_be16(eapol + 5, 0x010a);
	memcpy(eapol + 9, txq[1].f + 32 + 9, 8);
	memcpy(eapol + 17, snonce, 32);
	put_be16(eapol + 97, sizeof(RSN_IE));
	memcpy(eapol + 99, RSN_IE, sizeof(RSN_IE));
	len = 99 + sizeof(RSN_IE);
	inic_hmac_sha1(kck, 16, eapol, len, hash);
	memcpy(eapol + 81, hash, 16);

	ntx = 0;
	send_eapol_data(STA_A, eapol, len);
	/* Message 3: protected key data with the wrapped GTK KDE. */
	CHECK(ntx == 1);
	CHECK(txq[0].f[0] == 0x08 && (txq[0].f[1] & 0x02));
	CHECK(be16(txq[0].f + 32 + 5) == 0x13ca);
	CHECK(ap.sta[0].wpa_state == INIC_AP_WPA_WAIT_M4);
	kdlen = be16(txq[0].f + 32 + 97);
	CHECK(kdlen == 56); /* 22 RSN + 24 GTK KDE -> 48 padded, +8 */
	memcpy(kd, txq[0].f + 32 + 99, kdlen);
	CHECK(inic_aes_unwrap(kek, kd, kdlen, kdplain) == 0);
	CHECK(kdplain[0] == 48 && kdplain[1] == 20);
	CHECK(kdplain[22] == 0xdd && kdplain[23] == 22 && kdplain[24] == 0x00 &&
	      kdplain[25] == 0x0f && kdplain[26] == 0xac && kdplain[27] == 0x01);
	CHECK((kdplain[28] & 3) == 1);
	CHECK(memcmp(kdplain + 30, ap.gtk, 16) == 0);
	CHECK(kdplain[46] == 0xdd && kdplain[47] == 0); /* KDE padding */

	/* Message 4 completes the handshake. */
	memset(eapol, 0, sizeof(eapol));
	eapol[0] = 2; eapol[1] = 3;
	put_be16(eapol + 2, 95);
	eapol[4] = 2;
	put_be16(eapol + 5, 0x030a);
	memcpy(eapol + 9, txq[0].f + 32 + 9, 8);
	len = 99;
	inic_hmac_sha1(kck, 16, eapol, len, hash);
	memcpy(eapol + 81, hash, 16);
	ntx = 0;
	send_eapol_data(STA_A, eapol, len);
	CHECK(ap.sta[0].wpa_state == INIC_AP_WPA_READY);
	CHECK(ap.eapol_rx == 2);

	/* Unicast from the AP is CCMP protected with the pairwise key. */
	memset(eth, 0, sizeof(eth));
	memcpy(eth, STA_A, 6);
	memcpy(eth + 6, STA_B, 6);
	eth[12] = 0x08; eth[13] = 0x00;
	memset(eth + 14, 0x77, 20);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0 && ntx == 1);
	CHECK(txq[0].f[0] == 0x08 && (txq[0].f[1] & 0x02) && (txq[0].f[1] & 0x40));
	CHECK(txq[0].len == 24 + 8 + 8 + 20 + 8);
	CHECK(txq[0].f[27] == 0x20); /* key id 0 */
	pn[5] = txq[0].f[24]; pn[4] = txq[0].f[25];
	pn[3] = txq[0].f[28]; pn[2] = txq[0].f[29];
	pn[1] = txq[0].f[30]; pn[0] = txq[0].f[31];
	memcpy(cipher, txq[0].f + 32, txq[0].len - 32);
	CHECK(inic_ccmp_decrypt(tk, pn, txq[0].f, 24, 0, cipher,
				txq[0].len - 32, dec, &dlen) == 0);
	CHECK(dlen == 8 + 20);
	CHECK(dec[0] == 0xaa && dec[6] == 0x08 && dec[7] == 0x00);
	CHECK(dec[8] == 0x77 && dec[27] == 0x77);

	/* Broadcast from the AP uses the group key and its key id. */
	ntx = 0;
	memcpy(eth, BCAST, 6);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0 && ntx == 1);
	CHECK(txq[0].f[1] & 0x40);
	CHECK((txq[0].f[27] >> 6) == 1);
	pn[5] = txq[0].f[24]; pn[4] = txq[0].f[25];
	pn[3] = txq[0].f[28]; pn[2] = txq[0].f[29];
	pn[1] = txq[0].f[30]; pn[0] = txq[0].f[31];
	memcpy(cipher, txq[0].f + 32, txq[0].len - 32);
	CHECK(inic_ccmp_decrypt(ap.gtk, pn, txq[0].f, 24, 0, cipher,
				txq[0].len - 32, dec, &dlen) == 0);
	CHECK(dlen == 8 + 20 && dec[8] == 0x77);

	/* Protected data from the station is decrypted and delivered. */
	host_count = 0;
	memset(pn, 0, 6);
	pn[0] = 1;
	send_prot_data(STA_A, STA_B, "\x01\x02\x03\x04\x05", 5, 0x0800,
		       tk, pn, 0);
	CHECK(host_count == 1 && host_len == 19);
	CHECK(memcmp(host_eth, STA_B, 6) == 0 && memcmp(host_eth + 6, STA_A, 6) == 0);
	CHECK(host_eth[12] == 0x08 && host_eth[13] == 0x00);
	CHECK(host_eth[14] == 1 && host_eth[18] == 5);

	/* The same PN again is a replay and must be dropped. */
	host_count = 0;
	send_prot_data(STA_A, STA_B, "\x01\x02\x03\x04\x05", 5, 0x0800,
		       tk, pn, 0);
	CHECK(host_count == 0);
	pn[0] = 2;
	send_prot_data(STA_A, STA_B, "\x01\x02\x03\x04\x05", 5, 0x0800,
		       tk, pn, 0);
	CHECK(host_count == 1);

	/* Unprotected data is dropped on a WPA AP. */
	host_count = 0;
	send_data(STA_A, STA_B, 0, 0x01, "\x01", 1, 0x0800);
	CHECK(host_count == 0 && ap.dropped >= 1);

	/* Status reports the WPA flag and EAPOL counters. */
	{
		unsigned char st[128];

		CHECK(inic_ap_status(&ap, st, sizeof(st)) == 52 + 20);
		CHECK((le16(st + 40) | (le16(st + 42) << 16)) == 1);
		CHECK((le16(st + 44) | (le16(st + 46) << 16)) == 2);
		CHECK((le16(st + 48) | (le16(st + 50) << 16)) == 2);
	}

	/* Group key rekey: timer sends group message 1 and installs a new GTK. */
	{
		unsigned char oldgtk[16], oldkeyid = ap.gtk_keyid;
		unsigned char gwrapped[64], gplain[64], geapol[256];
		unsigned char gkdlen, gkid;

		memcpy(oldgtk, ap.gtk, 16);
		CHECK(inic_ap_set_rekey(&ap, 2) == 0);
		ntx = 0;
		inic_ap_tick(&ap, 2000001); /* rekey interval elapsed */
		CHECK(ntx == 1);
		CHECK(ap.gtk_keyid != oldkeyid);
		CHECK(memcmp(ap.gtk, oldgtk, 16) != 0);
		CHECK(ap.sta[0].gtk_wait == 1);
		CHECK(txq[0].f[0] == 0x08 && (txq[0].f[1] & 0x02));
		CHECK(txq[0].f[24] == 0xaa && txq[0].f[31] == 0x8e);
		CHECK(be16(txq[0].f + 32 + 5) == 0x1382);
		CHECK(be16(txq[0].f + 32 + 7) == 0); /* group key length field */
		CHECK((be16(txq[0].f + 32 + 5) & 0x0200) &&
		      (be16(txq[0].f + 32 + 5) & 0x0080));
		gkdlen = (unsigned char)be16(txq[0].f + 32 + 97);
		CHECK(gkdlen == 32); /* 24-byte GTK KDE + 8 wrap */
		memcpy(gwrapped, txq[0].f + 32 + 99, gkdlen);
		CHECK(inic_aes_unwrap(kek, gwrapped, gkdlen, gplain) == 0);
		CHECK(gplain[0] == 0xdd && gplain[1] == 22 &&
		      gplain[2] == 0x00 && gplain[5] == 0x01);
		CHECK((gplain[6] & 3) == ap.gtk_keyid);
		CHECK(memcmp(gplain + 8, ap.gtk, 16) == 0);
		gkid = (unsigned char)(ap.gtk_keyid & 3);

		/* Group message 2 confirms receipt (MIC over the replay counter). */
		memset(geapol, 0, sizeof(geapol));
		geapol[0] = 2; geapol[1] = 3;
		put_be16(geapol + 2, 95);
		geapol[4] = 2;
		put_be16(geapol + 5, 0x0302);
		memcpy(geapol + 9, txq[0].f + 32 + 9, 8);
		len = 99;
		inic_hmac_sha1(kck, 16, geapol, len, hash);
		memcpy(geapol + 81, hash, 16);
		ntx = 0;
		send_eapol_data(STA_A, geapol, len);
		CHECK(ap.sta[0].gtk_wait == 0);

		/* Broadcast now uses the new key id and the new GTK. */
		memcpy(eth, BCAST, 6);
		CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0 && ntx == 1);
		CHECK((txq[0].f[27] >> 6) == gkid);
		pn[5] = txq[0].f[24]; pn[4] = txq[0].f[25];
		pn[3] = txq[0].f[28]; pn[2] = txq[0].f[29];
		pn[1] = txq[0].f[30]; pn[0] = txq[0].f[31];
		memcpy(cipher, txq[0].f + 32, txq[0].len - 32);
		CHECK(inic_ccmp_decrypt(ap.gtk, pn, txq[0].f, 24, 0, cipher,
					txq[0].len - 32, dec, &dlen) == 0);
		CHECK(dlen == 8 + 20 && dec[8] == 0x77);
	}
}

static const unsigned char RSN_SAE_IE[] = {
	48, 20,
	0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x08,
	0xc0, 0x00
};

static void send_auth_sae_body(const unsigned char *sa, unsigned int seq,
			       unsigned int status, const unsigned char *body,
			       unsigned int blen)
{
	unsigned char f[160];
	unsigned int n = mk_mgmt(f, 11, AP_MAC, sa, AP_MAC);

	f[n++] = 3; f[n++] = 0;
	f[n++] = (unsigned char)seq; f[n++] = (unsigned char)(seq >> 8);
	f[n++] = (unsigned char)status;
	f[n++] = (unsigned char)(status >> 8);
	memcpy(f + n, body, blen);
	n += blen;
	inic_ap_rx(&ap, f, n);
}

static void send_assoc_wpa3(const unsigned char *sa)
{
	unsigned char f[160];
	unsigned int n = mk_mgmt(f, 0, AP_MAC, sa, AP_MAC);

	f[n++] = 0x11; /* capability: ESS | Privacy */
	f[n++] = 0x00;
	f[n++] = 10;
	f[n++] = 0;
	n += put_ie(f + n, 0, "wpattest3", 9);
	n += put_ie(f + n, 1, RATES_OK, sizeof(RATES_OK));
	memcpy(f + n, RSN_SAE_IE, sizeof(RSN_SAE_IE));
	n += sizeof(RSN_SAE_IE);
	inic_ap_rx(&ap, f, n);
}

static void test_wpa3(void)
{
	struct inic_sae st;
	unsigned char rnd[96], body[128], conf[32], f[256];
	unsigned char snonce[32], pmk[32], data[76], ptk[48], kck[16], kek[16], tk[16];
	unsigned char eapol[256], hash[20], mic[16], kd[160], kdplain[160];
	unsigned char dec[128], cipher[256], pn[6], *a, *b, *n1, *n2, *t;
	unsigned char st_body[34], ap_commit[98];
	unsigned int i, bi = 0, len, kdlen, dlen;

	reset_fake();
	inic_ap_init(&ap, &ops, AP_MAC);
	/* WPA3 without a passphrase is rejected. */
	CHECK(inic_ap_start(&ap, 6, 0, INIC_AP_F_WPA3, (const inic_u8 *)"x", 1,
			    &bi) == -2);
	CHECK(inic_ap_set_pass(&ap, (const inic_u8 *)"testpass1", 9) == 0);
	CHECK(inic_ap_start(&ap, 6, 0, INIC_AP_F_WPA3,
			    (const inic_u8 *)"wpattest3", 9, &bi) == 0);

	/* Beacon carries the SAE AKM and MFPC+MFPR. */
	{
		unsigned char l = 0;
		const unsigned char *ie = find_ie(beacon + 36, beacon_len - 36, 48, &l);

		CHECK(ie && l == 20 && ie[17] == 0x08 &&
		      ie[18] == 0xc0 && ie[19] == 0x00);
	}

	/* Open-system authentication is refused on WPA3. */
	ntx = 0;
	send_auth(STA_A, 0, 1);
	CHECK(ntx == 1 && txq[0].f[0] == 0xb0 &&
	      le16(txq[0].f + 24 + 4) == 13);

	/* Station SAE commit with a fixed rnd; AP answers with its commit. */
	memset(rnd, 0x33, 32);
	memset(rnd + 32, 0x44, 32);
	memset(rnd + 64, 0, 32);
	CHECK(inic_sae_start(&st, STA_A, AP_MAC,
			     (const unsigned char *)"testpass1", 9,
			     rnd, sizeof(rnd)) == 0);
	body[0] = 19; body[1] = 0;
	memcpy(body + 2, st.own_scalar, 32);
	memcpy(body + 34, st.own_x, 32);
	memcpy(body + 66, st.own_y, 32);
	ntx = 0;
	send_auth_sae_body(STA_A, 1, 0, body, 98);
	CHECK(ntx == 1 && txq[0].len == 24 + 6 + 98);
	CHECK(txq[0].f[0] == 0xb0 && le16(txq[0].f + 24) == 3 &&
	      le16(txq[0].f + 26) == 1 && le16(txq[0].f + 28) == 0 &&
	      le16(txq[0].f + 30) == 19);
	memcpy(ap_commit, txq[0].f + 32, 98);
	CHECK(inic_sae_derive(&st, txq[0].f + 32, txq[0].f + 64,
			     txq[0].f + 96) == 0);
	CHECK(ap.sta[0].sae_derived == 0);

	/* A retransmitted commit gets the same AP commit. */
	ntx = 0;
	send_auth_sae_body(STA_A, 1, 0, body, 98);
	CHECK(ntx == 1 && txq[0].len == 24 + 6 + 98 &&
	      memcmp(txq[0].f + 32, ap_commit, 98) == 0);

	/* Station confirm; AP derives keys, verifies it and sends its confirm. */
	inic_sae_confirm(&st, conf);
	st_body[0] = (unsigned char)st.send_confirm;
	st_body[1] = (unsigned char)(st.send_confirm >> 8);
	memcpy(st_body + 2, conf, 32);
	ntx = 0;
	send_auth_sae_body(STA_A, 2, 0, st_body, 34);
	CHECK(ntx == 1 && txq[0].len == 24 + 6 + 34 &&
	      le16(txq[0].f + 26) == 2 && le16(txq[0].f + 28) == 0 &&
	      le16(txq[0].f + 30) == 1);
	CHECK(ap.sta[0].sae_done == 1 && ap.sta[0].sae_derived == 1);
	CHECK(memcmp(st.pmk, ap.sta[0].sae.pmk, 32) == 0);

	/* Association with the WPA3 RSN IE starts the 4-way handshake. */
	ntx = 0;
	send_assoc_wpa3(STA_A);
	CHECK(ntx == 2);
	CHECK(txq[0].f[0] == 0x10 && le16(txq[0].f + 26) == 0);
	CHECK(be16(txq[1].f + 32 + 5) == 0x0088); /* key descriptor v0 (AKM-defined) */
	CHECK(ap.sta[0].wpa_state == INIC_AP_WPA_WAIT_M2);

	/* Station side PTK uses the SAE PMK with the SHA-256 KDF. */
	for (i = 0; i < 32; i++)
		snonce[i] = (unsigned char)(0x40 + i);
	a = (unsigned char *)AP_MAC; b = (unsigned char *)STA_A;
	n1 = ap.sta[0].anonce; n2 = snonce;
	if (memcmp(a, b, 6) > 0) { t = a; a = b; b = t; }
	if (memcmp(n1, n2, 32) > 0) { t = n1; n1 = n2; n2 = t; }
	memcpy(data, a, 6);
	memcpy(data + 6, b, 6);
	memcpy(data + 12, n1, 32);
	memcpy(data + 44, n2, 32);
	memcpy(pmk, st.pmk, 32);
	inic_sha256_prf(pmk, 32, "Pairwise key expansion", data, 76, ptk, 48);
	memcpy(kck, ptk, 16);
	memcpy(kek, ptk + 16, 16);
	memcpy(tk, ptk + 32, 16);

	/* Message 2 with AES-CMAC MIC (key descriptor v0, AKM-defined). */
	memset(eapol, 0, sizeof(eapol));
	eapol[0] = 2; eapol[1] = 3;
	put_be16(eapol + 2, 95 + sizeof(RSN_SAE_IE));
	eapol[4] = 2;
	put_be16(eapol + 5, 0x0108);
	memcpy(eapol + 9, txq[1].f + 32 + 9, 8);
	memcpy(eapol + 17, snonce, 32);
	put_be16(eapol + 97, sizeof(RSN_SAE_IE));
	memcpy(eapol + 99, RSN_SAE_IE, sizeof(RSN_SAE_IE));
	len = 99 + sizeof(RSN_SAE_IE);
	inic_aes_cmac(kck, eapol, len, mic);
	memcpy(eapol + 81, mic, 16);
	ntx = 0;
	send_eapol_data(STA_A, eapol, len);
	CHECK(ntx == 1);
	CHECK(txq[0].f[0] == 0x08 && (txq[0].f[1] & 0x02));
	CHECK(be16(txq[0].f + 32 + 5) == 0x13c8);
	CHECK(ap.sta[0].wpa_state == INIC_AP_WPA_WAIT_M4);

	/* Message 3 key data: RSN IE, GTK KDE, IGTK KDE (key id 4). */
	kdlen = be16(txq[0].f + 32 + 97);
	CHECK(kdlen == 88); /* 22 RSN + 24 GTK + 30 IGTK = 76 -> 80 + 8 */
	memcpy(kd, txq[0].f + 32 + 99, kdlen);
	CHECK(inic_aes_unwrap(kek, kd, kdlen, kdplain) == 0);
	CHECK(kdplain[0] == 48 && kdplain[1] == 20);
	CHECK(kdplain[22] == 0xdd && kdplain[23] == 22 && kdplain[27] == 0x01);
	CHECK(memcmp(kdplain + 30, ap.gtk, 16) == 0);
	CHECK(kdplain[46] == 0xdd && kdplain[47] == 28);
	CHECK(kdplain[48] == 0x00 && kdplain[49] == 0x0f &&
	      kdplain[50] == 0xac && kdplain[51] == 0x09);
	CHECK(kdplain[52] == 4 && kdplain[53] == 0);
	CHECK(memcmp(kdplain + 60, ap.igtk, 16) == 0);
	CHECK(kdplain[76] == 0xdd && kdplain[77] == 0 && kdplain[79] == 0);

	/* Message 4 with AES-CMAC MIC completes the handshake. */
	memset(eapol, 0, sizeof(eapol));
	eapol[0] = 2; eapol[1] = 3;
	put_be16(eapol + 2, 95);
	eapol[4] = 2;
	put_be16(eapol + 5, 0x0308);
	memcpy(eapol + 9, txq[0].f + 32 + 9, 8);
	len = 99;
	inic_aes_cmac(kck, eapol, len, mic);
	memcpy(eapol + 81, mic, 16);
	send_eapol_data(STA_A, eapol, len);
	CHECK(ap.sta[0].wpa_state == INIC_AP_WPA_READY);

	/* Unicast from the AP is CCMP protected with the SAE PTK. */
	ntx = 0;
	memcpy(f, STA_A, 6);
	memcpy(f + 6, STA_B, 6);
	f[12] = 0x08; f[13] = 0x00;
	memset(f + 14, 0x55, 16);
	CHECK(inic_ap_tx_eth(&ap, f, 30) == 0 && ntx == 1);
	pn[5] = txq[0].f[24]; pn[4] = txq[0].f[25];
	pn[3] = txq[0].f[28]; pn[2] = txq[0].f[29];
	pn[1] = txq[0].f[30]; pn[0] = txq[0].f[31];
	memcpy(cipher, txq[0].f + 32, txq[0].len - 32);
	CHECK(inic_ccmp_decrypt(tk, pn, txq[0].f, 24, 0, cipher,
				txq[0].len - 32, dec, &dlen) == 0);
	CHECK(dlen == 8 + 16 && dec[8] == 0x55);

	/* Group rekey uses v0 AES-CMAC MIC and carries GTK + IGTK KDEs. */
	{
		unsigned char oldkeyid = ap.igtk_keyid;

		CHECK(inic_ap_set_rekey(&ap, 2) == 0);
		ntx = 0;
		inic_ap_tick(&ap, 2000001);
		CHECK(ntx == 1);
		CHECK(ap.igtk_keyid != oldkeyid);
		CHECK(be16(txq[0].f + 32 + 5) == 0x1380);
		kdlen = be16(txq[0].f + 32 + 97);
		CHECK(kdlen == 64); /* 24 GTK + 30 IGTK = 54 -> 56 + 8 */
		memcpy(kd, txq[0].f + 32 + 99, kdlen);
		CHECK(inic_aes_unwrap(kek, kd, kdlen, kdplain) == 0);
		CHECK(kdplain[0] == 0xdd && kdplain[1] == 22);
		CHECK(kdplain[24] == 0xdd && kdplain[25] == 28);
		CHECK((kdplain[30] & 0x0f) == ap.igtk_keyid);
		CHECK(memcmp(kdplain + 38, ap.igtk, 16) == 0);

		memset(eapol, 0, sizeof(eapol));
		eapol[0] = 2; eapol[1] = 3;
		put_be16(eapol + 2, 95);
		eapol[4] = 2;
		put_be16(eapol + 5, 0x0300);
		memcpy(eapol + 9, txq[0].f + 32 + 9, 8);
		len = 99;
		inic_aes_cmac(kck, eapol, len, mic);
		memcpy(eapol + 81, mic, 16);
		send_eapol_data(STA_A, eapol, len);
		CHECK(ap.sta[0].gtk_wait == 0);
	}
	(void)hash;
}

/* ---- tests ------------------------------------------------------------- */

static void test_beacon_24(void)
{
	unsigned char l = 0;
	const unsigned char *ie;

	start_ap(6, 0);
	CHECK(fake_channel == 6 && beacon_on && beacon_int == 100 && !beacon_band5);
	CHECK(beacon[0] == 0x80 && beacon[1] == 0);
	CHECK(memcmp(beacon + 4, BCAST, 6) == 0);
	CHECK(memcmp(beacon + 10, AP_MAC, 6) == 0);
	CHECK(memcmp(beacon + 16, AP_MAC, 6) == 0);
	CHECK(le16(beacon + 24 + 8) == 100);
	CHECK(le16(beacon + 24 + 10) == 0x0001);
	ie = find_ie(beacon + 36, beacon_len - 36, 0, &l);
	CHECK(ie && l == 7 && memcmp(ie, "testnet", 7) == 0);
	ie = find_ie(beacon + 36, beacon_len - 36, 3, &l);
	CHECK(ie && l == 1 && ie[0] == 6);
	ie = find_ie(beacon + 36, beacon_len - 36, 5, &l);
	CHECK(ie && l == 6 && ie[1] == 1);
	ie = find_ie(beacon + 36, beacon_len - 36, 1, &l);
	CHECK(ie && l == 8 && ie[0] == 0x82);
	ie = find_ie(beacon + 36, beacon_len - 36, 50, &l);
	CHECK(ie && l == 4);
	CHECK(find_ie(beacon + 36, beacon_len - 36, 42, &l) != NULL);
	/* HT20: no HT Capabilities or HT Operation elements. */
	CHECK(find_ie(beacon + 36, beacon_len - 36, 45, &l) == NULL);
	CHECK(find_ie(beacon + 36, beacon_len - 36, 61, &l) == NULL);
	/* HT20: no WMM Parameter Element. */
	CHECK(find_ie(beacon + 36, beacon_len - 36, 221, &l) == NULL);
}

static void test_beacon_5ghz_hidden(void)
{
	unsigned char l = 0;
	const unsigned char *ie;

	start_ap(36, INIC_AP_F_HIDDEN);
	CHECK(beacon_band5 == 1);
	ie = find_ie(beacon + 36, beacon_len - 36, 0, &l);
	CHECK(ie && l == 0);
	CHECK(find_ie(beacon + 36, beacon_len - 36, 3, &l) == NULL);
	CHECK(find_ie(beacon + 36, beacon_len - 36, 50, &l) == NULL);
	ie = find_ie(beacon + 36, beacon_len - 36, 1, &l);
	CHECK(ie && l == 8 && ie[0] == 0x8c);
}

static void test_ht40(void)
{
	unsigned char l = 0;
	const unsigned char *ie;
	unsigned int i, seen_assoc = 0;

	/* 5 GHz HT40 above: 40 MHz in HT Cap and secondary above in HT Op. */
	start_ap(36, INIC_AP_F_HT40);
	CHECK(fake_width == INIC_WIFI_WIDTH_40_ABOVE && beacon_band5);
	ie = find_ie(beacon + 36, beacon_len - 36, 45, &l);
	CHECK(ie && l == 26 && ie[0] == 0x02 && ie[1] == 0x00 && ie[2] == 0x1b);
	ie = find_ie(beacon + 36, beacon_len - 36, 61, &l);
	CHECK(ie && l == 22 && ie[0] == 36 && ie[1] == 0x05);
	ie = find_ie(beacon + 36, beacon_len - 36, 221, &l);
	CHECK(ie && l == 24 && ie[0] == 0x00 && ie[1] == 0x50 && ie[2] == 0xf2 &&
	      ie[3] == 0x02 && ie[4] == 0x01 && ie[6] == 0x00); /* no U-APSD */

	/* 2.4 GHz HT40 below: secondary channel offset 3. */
	start_ap(6, INIC_AP_F_HT40_MINUS);
	CHECK(fake_width == INIC_WIFI_WIDTH_40_BELOW && !beacon_band5);
	ie = find_ie(beacon + 36, beacon_len - 36, 61, &l);
	CHECK(ie && l == 22 && ie[0] == 6 && ie[1] == 0x07);

	/* 2.4 GHz HT40 above. */
	start_ap(6, INIC_AP_F_HT40);
	CHECK(fake_width == INIC_WIFI_WIDTH_40_ABOVE);
	ie = find_ie(beacon + 36, beacon_len - 36, 61, &l);
	CHECK(ie && l == 22 && ie[0] == 6 && ie[1] == 0x05);

	/* Association response repeats the HT elements. */
	send_auth(STA_A, 0, 1);
	send_assoc(STA_A);
	for (i = 0; i < ntx; i++) {
		if ((txq[i].f[0] >> 4) != 1) /* not an association response */
			continue;
		seen_assoc = 1;
		ie = find_ie(txq[i].f + 30, txq[i].len - 30, 45, &l);
		CHECK(ie && l == 26 && ie[0] == 0x02 && ie[1] == 0x00);
		ie = find_ie(txq[i].f + 30, txq[i].len - 30, 61, &l);
		CHECK(ie && l == 22 && ie[0] == 6 && ie[1] == 0x05);
		ie = find_ie(txq[i].f + 30, txq[i].len - 30, 221, &l);
		CHECK(ie && l == 24 && ie[4] == 0x01);
	}
	CHECK(seen_assoc);

	/* AP data frames in an HT40/WMM BSS are QoS Data (subtype 8). */
	ntx = 0;
	{
		unsigned char eth[64];

		memset(eth, 0, sizeof(eth));
		memcpy(eth, STA_A, 6);
		memcpy(eth + 6, AP_MAC, 6);
		eth[12] = 0x08;
		eth[13] = 0x00;
		CHECK(inic_ap_tx_eth(&ap, eth, sizeof(eth)) == 0);
		CHECK(ntx == 1 && txq[0].f[0] == 0x88 && txq[0].f[1] == 0x02 &&
		      txq[0].f[24] == 0 && txq[0].f[25] == 0);
		CHECK(txq[0].len == 26 + 8 + 50);
	}
}

static void test_start_validation(void)
{
	unsigned int bi;

	reset_fake();
	inic_ap_init(&ap, &ops, AP_MAC);
	CHECK(inic_ap_start(&ap, 6, 0, 0, (const inic_u8 *)"x", 0, &bi) == -2);
	CHECK(inic_ap_start(&ap, 6, 0, 0, (const inic_u8 *)"x", 33, &bi) == -2);
	CHECK(inic_ap_start(&ap, 0, 0, 0, (const inic_u8 *)"x", 1, &bi) == -2);
	CHECK(inic_ap_start(&ap, 6, 5, 0, (const inic_u8 *)"x", 1, &bi) == -2);
	CHECK(inic_ap_start(&ap, 6, 5000, 0, (const inic_u8 *)"x", 1, &bi) == -2);
	fake_set_channel_rc = -2;
	CHECK(inic_ap_start(&ap, 99, 0, 0, (const inic_u8 *)"x", 1, &bi) == -3);
	CHECK(!ap.running);
	fake_set_channel_rc = 0;
	fake_beacon_rc = -1;
	CHECK(inic_ap_start(&ap, 6, 0, 0, (const inic_u8 *)"x", 1, &bi) == -4);
	CHECK(!ap.running);
	fake_beacon_rc = 0;
	CHECK(inic_ap_start(&ap, 6, 250, 0, (const inic_u8 *)"x", 1, &bi) == 0 && bi == 250);
}

static void test_probe(void)
{
	unsigned char f[96], l = 0;
	unsigned int n;
	const unsigned char *ie;

	start_ap(6, 0);
	/* wildcard probe */
	n = mk_mgmt(f, 4, BCAST, STA_A, BCAST);
	n += put_ie(f + n, 0, "", 0);
	inic_ap_rx(&ap, f, n);
	CHECK(ntx == 1);
	CHECK(txq[0].f[0] == 0x50 && memcmp(txq[0].f + 4, STA_A, 6) == 0);
	CHECK(txq[0].flags == (INIC_WIFI_TXF_ACK | INIC_WIFI_TXF_TS));
	CHECK(txq[0].rate == INIC_AP_TX_RATE_CCK_1M);
	ie = find_ie(txq[0].f + 36, txq[0].len - 36, 0, &l);
	CHECK(ie && l == 7);
	CHECK(find_ie(txq[0].f + 36, txq[0].len - 36, 5, &l) == NULL); /* no TIM */

	/* directed probe for another SSID: ignored */
	ntx = 0;
	n = mk_mgmt(f, 4, BCAST, STA_A, BCAST);
	n += put_ie(f + n, 0, "other", 5);
	inic_ap_rx(&ap, f, n);
	CHECK(ntx == 0);

	/* probe addressed to another AP: ignored */
	n = mk_mgmt(f, 4, STA_B, STA_A, STA_B);
	n += put_ie(f + n, 0, "", 0);
	inic_ap_rx(&ap, f, n);
	CHECK(ntx == 0);

	/* hidden BSS: wildcard ignored, direct answered */
	start_ap(6, INIC_AP_F_HIDDEN);
	n = mk_mgmt(f, 4, BCAST, STA_A, BCAST);
	n += put_ie(f + n, 0, "", 0);
	inic_ap_rx(&ap, f, n);
	CHECK(ntx == 0);
	n = mk_mgmt(f, 4, BCAST, STA_A, BCAST);
	n += put_ie(f + n, 0, "testnet", 7);
	inic_ap_rx(&ap, f, n);
	CHECK(ntx == 1);
	ie = find_ie(txq[0].f + 36, txq[0].len - 36, 0, &l);
	CHECK(ie && l == 7); /* probe response reveals the SSID */
}

static void test_auth_assoc(void)
{
	start_ap(6, 0);

	send_auth(STA_A, 0, 1);
	CHECK(ntx == 1);
	CHECK(txq[0].f[0] == 0xb0 && memcmp(txq[0].f + 4, STA_A, 6) == 0);
	CHECK(le16(txq[0].f + 24) == 0 && le16(txq[0].f + 26) == 2 && le16(txq[0].f + 28) == 0);
	CHECK(txq[0].flags & INIC_WIFI_TXF_ACK);

	ntx = 0;
	send_auth(STA_B, 1, 1); /* shared key: refused */
	CHECK(ntx == 1 && le16(txq[0].f + 28) == 13);
	ntx = 0;
	send_auth(STA_B, 0, 3); /* wrong sequence */
	CHECK(ntx == 1 && le16(txq[0].f + 28) == 14);
	CHECK(inic_ap_status(&ap, (inic_u8[512]){ 0 }, 512) == 52 + 20); /* only A */

	ntx = 0;
	send_assoc(STA_B); /* never authenticated */
	CHECK(ntx == 1 && txq[0].f[0] == 0xc0 && le16(txq[0].f + 24) == 6);

	ntx = 0;
	send_assoc_ex(STA_A, "wrong", RATES_OK, sizeof(RATES_OK), 0);
	CHECK(ntx == 1 && txq[0].f[0] == 0x10 && le16(txq[0].f + 26) == 1);
	ntx = 0;
	send_assoc_ex(STA_A, "testnet", RATES_BAD, sizeof(RATES_BAD), 0);
	CHECK(ntx == 1 && le16(txq[0].f + 26) == 18);

	ntx = 0;
	send_assoc(STA_A);
	CHECK(ntx == 1 && txq[0].f[0] == 0x10);
	CHECK(le16(txq[0].f + 26) == 0 && le16(txq[0].f + 28) == (0xc000u | 1u));
	CHECK(ap.sta[0].state == INIC_AP_STA_ASSOC);

	ntx = 0;
	send_assoc_ex(STA_A, "testnet", RATES_OK, sizeof(RATES_OK), 1);
	CHECK(ntx == 1 && txq[0].f[0] == 0x30 && le16(txq[0].f + 26) == 0);
}

static void test_data_rx(void)
{
	unsigned char payload[] = { 1, 2, 3, 4, 5 };

	start_ap(6, 0);
	/* not associated: deauth reason 7 */
	send_data(STA_A, STA_B, 0, 0x01, payload, 5, 0x0800);
	CHECK(host_count == 0 && ntx == 1 && txq[0].f[0] == 0xc0 && le16(txq[0].f + 24) == 7);

	join(STA_A);
	send_data(STA_A, STA_B, 0, 0x01, payload, 5, 0x0800);
	CHECK(host_count == 1 && host_len == 19);
	CHECK(memcmp(host_eth, STA_B, 6) == 0 && memcmp(host_eth + 6, STA_A, 6) == 0);
	CHECK(host_eth[12] == 0x08 && host_eth[13] == 0x00);
	CHECK(memcmp(host_eth + 14, payload, 5) == 0);

	/* QoS data */
	host_count = 0;
	send_data(STA_A, STA_B, 8, 0x01, payload, 5, 0x86dd);
	CHECK(host_count == 1 && host_len == 19 && host_eth[12] == 0x86);
	/* null data: nothing to deliver */
	host_count = 0;
	send_data(STA_A, STA_B, 4, 0x01, payload, 0, 0);
	CHECK(host_count == 0);
	/* protected frame: dropped */
	send_data(STA_A, STA_B, 0, 0x41, payload, 5, 0x0800);
	CHECK(host_count == 0 && ap.dropped >= 1);
	/* FromDS frame arriving at an AP: dropped */
	send_data(STA_A, STA_B, 0, 0x02, payload, 5, 0x0800);
	CHECK(host_count == 0);
	/* wrong LLC */
	{
		unsigned char f[64] = { 0x08, 0x01 };

		memcpy(f + 4, AP_MAC, 6);
		memcpy(f + 10, STA_A, 6);
		memcpy(f + 16, STA_B, 6);
		memset(f + 24, 0x55, 20);
		inic_ap_rx(&ap, f, 44);
		CHECK(host_count == 0);
	}
}

static void test_tx_eth(void)
{
	unsigned char eth[64];

	start_ap(6, 0);
	join(STA_A);

	memcpy(eth, STA_A, 6);
	memcpy(eth + 6, STA_B, 6);
	eth[12] = 0x08;
	eth[13] = 0x00;
	memset(eth + 14, 0x77, 20);

	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0 && ntx == 1);
	CHECK(txq[0].len == 24 + 8 + 20);
	CHECK(txq[0].f[0] == 0x08 && txq[0].f[1] == 0x02);
	CHECK(memcmp(txq[0].f + 4, STA_A, 6) == 0);
	CHECK(memcmp(txq[0].f + 10, AP_MAC, 6) == 0);
	CHECK(memcmp(txq[0].f + 16, STA_B, 6) == 0);
	CHECK(txq[0].f[24] == 0xaa && txq[0].f[26] == 0x03 && txq[0].f[30] == 0x08);
	CHECK(txq[0].f[32] == 0x77);
	CHECK(txq[0].flags == INIC_WIFI_TXF_ACK);
	CHECK(txq[0].rate == INIC_AP_TX_RATE_OFDM_12M);
	CHECK(ap.sta[0].tx_frames == 1);

	/* unknown unicast destination */
	memcpy(eth, STA_B, 6);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == -3);
	/* broadcast: lowest rate, no ACK */
	ntx = 0;
	memcpy(eth, BCAST, 6);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(txq[0].flags == 0 && txq[0].rate == INIC_AP_TX_RATE_CCK_1M);
	/* malformed */
	CHECK(inic_ap_tx_eth(&ap, eth, 10) == -2);
	eth[12] = 0x00;
	eth[13] = 0x40; /* 802.3 length field */
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == -2);
	eth[12] = 0x08;
	eth[13] = 0x00;
	CHECK(inic_ap_tx_eth(&ap, eth, INIC_AP_DATA_MAX + 1) == -2);
	/* hardware failure */
	fake_tx_rc = -3;
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == -4 && ap.dropped >= 1);
	fake_tx_rc = 0;
	/* AP stopped */
	inic_ap_stop(&ap);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == -1);
}

static void test_legacy_client_rate(void)
{
	static const unsigned char b_only[] = { 0x82, 0x84, 0x8b, 0x96 };
	unsigned char eth[40] = { 0 };

	start_ap(6, 0);
	send_auth(STA_A, 0, 1);
	send_assoc_ex(STA_A, "testnet", b_only, sizeof(b_only), 0);
	ntx = 0;
	memcpy(eth, STA_A, 6);
	eth[12] = 0x08;
	CHECK(inic_ap_tx_eth(&ap, eth, 30) == 0);
	CHECK(txq[0].rate == 3); /* CCK 11M for an 802.11b-only station */
}

static void test_relay(void)
{
	unsigned char pl[8] = { 9, 9, 9, 9, 9, 9, 9, 9 };

	start_ap(6, 0);
	join(STA_A);
	join(STA_B);

	/* A -> B: relayed on the air, not sent to the host */
	send_data(STA_A, STA_B, 0, 0x01, pl, 8, 0x0800);
	CHECK(host_count == 0 && ntx == 1);
	CHECK(memcmp(txq[0].f + 4, STA_B, 6) == 0 && memcmp(txq[0].f + 16, STA_A, 6) == 0);

	/* A -> broadcast: host and the air */
	ntx = 0;
	send_data(STA_A, BCAST, 0, 0x01, pl, 8, 0x0806);
	CHECK(host_count == 1 && ntx == 1 && memcmp(txq[0].f + 4, BCAST, 6) == 0);
}

static void test_disconnect_and_table(void)
{
	unsigned char f[64], st[1024];
	unsigned int n, i;
	unsigned char mac[6] = { 0x02, 0xcc, 0xcc, 0xcc, 0xcc, 0 };

	start_ap(6, 0);
	join(STA_A);

	n = mk_mgmt(f, 10, AP_MAC, STA_A, AP_MAC); /* disassoc */
	f[n++] = 8;
	f[n++] = 0;
	inic_ap_rx(&ap, f, n);
	CHECK(ap.sta[0].state == INIC_AP_STA_AUTH);

	n = mk_mgmt(f, 12, AP_MAC, STA_A, AP_MAC); /* deauth */
	f[n++] = 3;
	f[n++] = 0;
	inic_ap_rx(&ap, f, n);
	CHECK(ap.sta[0].state == 0);

	/* 16 associated stations fill the table, the 17th is refused */
	start_ap(6, 0);
	for (i = 0; i < INIC_AP_MAX_STA; i++) {
		mac[5] = (unsigned char)(i + 1);
		join(mac);
	}
	CHECK(inic_ap_status(&ap, st, sizeof(st)) == 52 + 16 * 20);
	mac[5] = 0xee;
	send_auth(mac, 0, 1);
	CHECK(ntx == 1 && le16(txq[0].f + 28) == 17);

	/* authenticated-only entries are evicted, least recently used first */
	start_ap(6, 0);
	for (i = 0; i < INIC_AP_MAX_STA; i++) {
		mac[5] = (unsigned char)(i + 1);
		send_auth(mac, 0, 1);
	}
	ntx = 0;
	mac[5] = 0xee;
	send_auth(mac, 0, 1);
	CHECK(ntx == 1 && le16(txq[0].f + 28) == 0);
	mac[5] = 1; /* the oldest one was evicted */
	CHECK(inic_ap_status(&ap, st, sizeof(st)) == 52 + 16 * 20);
	for (i = 0; i < INIC_AP_MAX_STA; i++)
		CHECK(memcmp(ap.sta[i].mac, mac, 6) != 0 || !ap.sta[i].state);
}

static void test_power_save(void)
{
	unsigned char eth[64], bcn[256];
	unsigned char l = 0;
	const unsigned char *ie;
	unsigned int n;

	start_ap(6, 0);
	join(STA_A);

	memcpy(eth, STA_A, 6);
	memcpy(eth + 6, STA_B, 6);
	eth[12] = 0x08;
	eth[13] = 0x00;
	memset(eth + 14, 0x55, 20);

	/* STA enters PS with a null data frame (PM=1). */
	ntx = 0;
	send_null_pm(STA_A, 1);
	CHECK(ap.sta[0].flags & 0x02);

	/* Unicast is buffered, not sent; TIM bit for AID 1 appears. */
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ntx == 0 && ap.sta[0].ps_count == 1);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	CHECK(n > 0);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && (ie[3] & 0x02));
	/* The installed beacon template was refreshed with the same TIM. */
	ie = find_ie(beacon + 36, beacon_len - 36, 5, &l);
	CHECK(ie && l == 6 && (ie[3] & 0x02));

	/* A second frame is queued; More Data is set on the first response. */
	eth[14] = 0x66;
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ntx == 0 && ap.sta[0].ps_count == 2);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && (ie[3] & 0x02));

	/* Broadcast is buffered until DTIM while a STA sleeps. */
	memcpy(eth, BCAST, 6);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ntx == 0 && ap.group_count == 1);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && (ie[2] & 0x01));
	ntx = 0;

	/* PS-Poll sends one buffered frame with More Data; second poll the rest. */
	send_pspoll(STA_A, 1);
	CHECK(ntx == 1 && ap.sta[0].ps_count == 1);
	CHECK(txq[0].f[1] & 0x20);
	CHECK(memcmp(txq[0].f + 4, STA_A, 6) == 0);
	CHECK(txq[0].f[32] == 0x55);
	send_pspoll(STA_A, 1);
	CHECK(ntx == 2 && ap.sta[0].ps_count == 0);
	CHECK(!(txq[1].f[1] & 0x20));
	CHECK(txq[1].f[32] == 0x66);
	CHECK(ap.sta[0].tx_frames == 2);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && ie[3] == 0);

	/* PM=0 flushes the station queue and, with nobody sleeping, group frames. */
	ntx = 0;
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0); /* broadcast */
	CHECK(ntx == 0 && ap.group_count == 2);
	memcpy(eth, STA_A, 6);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ntx == 0 && ap.sta[0].ps_count == 1);
	send_null_pm(STA_A, 0);
	CHECK(ntx == 3 && ap.sta[0].ps_count == 0 && ap.group_count == 0);
	CHECK(memcmp(txq[0].f + 4, STA_A, 6) == 0 && txq[0].f[32] == 0x66);
	CHECK(memcmp(txq[1].f + 4, BCAST, 6) == 0);
	CHECK(memcmp(txq[2].f + 4, BCAST, 6) == 0);
	CHECK(!(ap.sta[0].flags & 0x02));

	/* A PS-Poll for an unknown station or a broadcast TA is ignored. */
	ntx = 0;
	send_pspoll(STA_B, 2);
	send_pspoll(BCAST, 1);
	CHECK(ntx == 0);

	/* Deauth drops buffered frames and clears the TIM bit. */
	send_null_pm(STA_A, 1);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ap.sta[0].ps_count == 1);
	{
		unsigned char f[32];
		unsigned int fn = mk_mgmt(f, 12, AP_MAC, STA_A, AP_MAC);

		f[fn++] = 3;
		f[fn++] = 0;
		inic_ap_rx(&ap, f, fn);
	}
	CHECK(ap.sta[0].state == 0 && ap.sta[0].ps_count == 0);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && ie[3] == 0);
}

static void test_dtim_group(void)
{
	unsigned char eth[64], bcn[256];
	unsigned char l = 0;
	const unsigned char *ie;
	unsigned int n, i;

	start_ap(6, 0);
	inic_ap_tick(&ap, 10000);
	join(STA_A);

	memcpy(eth, BCAST, 6);
	memcpy(eth + 6, STA_A, 6);
	eth[12] = 0x08;
	eth[13] = 0x00;
	memset(eth + 14, 0x99, 20);

	/* With no sleeping station broadcast goes out at once. */
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ntx == 1 && ap.group_count == 0);

	/* With a sleeping station it waits for the next DTIM. */
	ntx = 0;
	send_null_pm(STA_A, 1);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ntx == 0 && ap.group_count == 1);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && ie[0] == 0 && ie[1] == 1 && (ie[2] & 0x01));
	/* The installed beacon template carries the same group bit. */
	ie = find_ie(beacon + 36, beacon_len - 36, 5, &l);
	CHECK(ie && l == 6 && (ie[2] & 0x01));

	/* Tick alone does not flush; the DTIM event does. */
	inic_ap_tick(&ap, 112399);
	CHECK(ntx == 0 && ap.group_count == 1);
	inic_ap_dtim(&ap);
	CHECK(ntx == 1 && ap.group_count == 0);
	CHECK(memcmp(txq[0].f + 4, BCAST, 6) == 0 && txq[0].flags == 0);
	CHECK(txq[0].rate == INIC_AP_TX_RATE_CCK_1M && txq[0].f[32] == 0x99);
	ie = find_ie(beacon + 36, beacon_len - 36, 5, &l);
	CHECK(ie && l == 6 && !(ie[2] & 0x01));
	ntx = 0;
	inic_ap_dtim(&ap); /* empty queue: nothing is sent */
	CHECK(ntx == 0);

	/* The queue holds INIC_AP_GROUP_DEPTH frames; extra frames are dropped. */
	for (i = 0; i < INIC_AP_GROUP_DEPTH; i++)
		CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	CHECK(ap.group_count == INIC_AP_GROUP_DEPTH && ntx == 0);
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == -4 && ap.dropped >= 1);
	inic_ap_dtim(&ap);
	CHECK(ntx == INIC_AP_GROUP_DEPTH && ap.group_count == 0);

	/* Stop drops pending group frames. */
	ntx = 0;
	CHECK(inic_ap_tx_eth(&ap, eth, 34) == 0);
	inic_ap_stop(&ap);
	CHECK(ap.group_count == 0);
}

static void test_timeout(void)
{
	unsigned char bcn[256], pl[4] = { 1, 2, 3, 4 };
	unsigned char l = 0;
	const unsigned char *ie;
	unsigned int n;

	start_ap(6, 0);
	inic_ap_tick(&ap, 1000000);
	join(STA_A);
	CHECK(ap.sta[0].state == INIC_AP_STA_ASSOC);

	/* At exactly the timeout the station is still there. */
	inic_ap_tick(&ap, 1000000 + INIC_AP_STA_TIMEOUT_US);
	CHECK(ap.sta[0].state == INIC_AP_STA_ASSOC);

	/* Traffic keeps the station alive. */
	send_data(STA_A, STA_B, 0, 0x01, pl, 4, 0x0800);
	inic_ap_tick(&ap, 1000000 + INIC_AP_STA_TIMEOUT_US + 500000);
	CHECK(ap.sta[0].state == INIC_AP_STA_ASSOC);

	/* After the timeout the station is dropped and gets a deauth. */
	ntx = 0;
	inic_ap_tick(&ap, 1000000 + INIC_AP_STA_TIMEOUT_US + 500000 +
		      INIC_AP_STA_TIMEOUT_US + 1);
	CHECK(ap.sta[0].state == 0 && ap.running);
	CHECK(ntx == 1 && txq[0].f[0] == 0xc0 &&
	      memcmp(txq[0].f + 4, STA_A, 6) == 0 && le16(txq[0].f + 24) == 4);
	n = inic_ap_build_beacon(&ap, bcn, sizeof(bcn), 0, NULL);
	ie = find_ie(bcn + 36, n - 36, 5, &l);
	CHECK(ie && l == 6 && ie[3] == 0 && !(ie[2] & 0x01));

	/* An authenticated station that never associates is removed quietly. */
	send_auth(STA_B, 0, 1);
	CHECK(ap.sta[0].state == INIC_AP_STA_AUTH &&
	      memcmp(ap.sta[0].mac, STA_B, 6) == 0);
	ntx = 0;
	inic_ap_tick(&ap, 601500001 + INIC_AP_STA_TIMEOUT_US + 1);
	CHECK(ap.sta[0].state == 0 && ntx == 0);
}

static unsigned int rd32(const unsigned char *p)
{
	return le16(p) | (le16(p + 2) << 16);
}

/* The AP_STATUS wire layout is what inicctl decodes: pin the offsets. */
static void test_status_layout(void)
{
	unsigned char st[512], pl[4] = { 1, 2, 3, 4 };
	const unsigned char *s0;
	unsigned int n;

	start_ap(11, 0);
	join(STA_A);
	join(STA_B);
	send_data(STA_A, BCAST, 0, 0x01, pl, 4, 0x0800);
	n = inic_ap_status(&ap, st, sizeof(st));
	CHECK(n == 52 + 2 * 20);
	CHECK(rd32(st + 0) == 1 && rd32(st + 4) == 11);
	CHECK(memcmp(st + 8, AP_MAC, 6) == 0 && st[14] == 0 && st[15] == 0);
	CHECK(rd32(st + 16) == 100 && rd32(st + 20) == 2);
	CHECK(rd32(st + 24) == 4 && rd32(st + 28) == 1 && rd32(st + 32) == 1);
	CHECK(rd32(st + 36) == 0);
	CHECK(rd32(st + 40) == 0 && rd32(st + 44) == 0 && rd32(st + 48) == 0);
	s0 = st + 52;
	CHECK(memcmp(s0, STA_A, 6) == 0 && le16(s0 + 6) == 1);
	CHECK(rd32(s0 + 8) == INIC_AP_STA_ASSOC && rd32(s0 + 12) == 1);
	CHECK(le16(s0 + 20 + 6) == 2);
	CHECK(inic_ap_status(&ap, st, 91) == 0); /* too small for 2 stations */
}

static void test_stop(void)
{
	start_ap(6, 0);
	join(STA_A);
	inic_ap_stop(&ap);
	CHECK(!ap.running && !beacon_on);
	CHECK(ntx == 1 && txq[0].f[0] == 0xc0 && memcmp(txq[0].f + 4, BCAST, 6) == 0);
	ntx = 0;
	send_auth(STA_B, 0, 1); /* ignored while stopped */
	CHECK(ntx == 0);
	CHECK(inic_ap_status(&ap, (inic_u8[128]){ 0 }, 128) == 52);
}

/* Random and truncated frames must never crash or overrun a buffer. */
static void test_fuzz(void)
{
	unsigned char f[300];
	unsigned int seed = 12345, i, j, len;

	start_ap(6, 0);
	join(STA_A);
	for (i = 0; i < 60000; i++) {
		len = 1 + (seed >> 8) % 280;
		for (j = 0; j < len; j++) {
			seed = seed * 1103515245u + 12345u;
			f[j] = (unsigned char)(seed >> 16);
		}
		/* bias frame control and addresses so the deep paths run */
		if (i & 1) {
			f[0] &= 0xfc;
			if (len > 21) {
				memcpy(f + 4, AP_MAC, 6);
				memcpy(f + 16, AP_MAC, 6);
			}
			if (len > 15 && (i & 2))
				memcpy(f + 10, STA_A, 6);
		}
		ntx = 0;
		inic_ap_rx(&ap, f, len);
	}
}

int main(void)
{
	test_beacon_24();
	test_beacon_5ghz_hidden();
	test_ht40();
	test_start_validation();
	test_probe();
	test_auth_assoc();
	test_data_rx();
	test_tx_eth();
	test_legacy_client_rate();
	test_relay();
	test_disconnect_and_table();
	test_status_layout();
	test_dhcp_server();
	test_gateway_arp_icmp();
	test_wpa();
	test_wpa3();
	test_power_save();
	test_dtim_group();
	test_timeout();
	test_stop();
	test_fuzz();
	printf("test_ap: ok\n");
	return 0;
}
