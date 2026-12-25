/* SPDX-License-Identifier: GPL-2.0 */
#include "proto.h"
#include "inic_image.h"
#include "wifi.h"
#include "ap.h"
#include "sta.h"
#include "scan.h"
#include "util.h"

#ifndef INIC_FW_NAME
#define INIC_FW_NAME "inic-open"
#endif

int inic_arch_mem_read(inic_u32 addr, void *dst, inic_u32 len);
extern int inic_pci_init(void);
int inic_arch_mem_write(inic_u32 addr, const void *src, inic_u32 len);

/*
 * Hardware transport hooks. The board port (Ethernet/RGMII on the iNIC side)
 * provides these functions. The weak defaults only let the generic firmware
 * link and run its protocol self-test on a host.
 */
__attribute__((weak))
int inic_arch_send(void *ctx, const inic_u8 *data, inic_u32 len)
{
	(void)ctx;
	(void)data;
	(void)len;
	return -1;
}

__attribute__((weak))
int inic_arch_poll(struct inic_proto *p)
{
	(void)p;
	return 0;
}

__attribute__((weak))
void inic_arch_init(void)
{
}


/* ---- access point glue ---------------------------------------------- */

/*
 * One AP port per radio: port 0 is the 5 GHz radio (RT3883), port 1 is the
 * 2.4 GHz radio (RT5392L). Both ports can run at the same time.
 */
struct ap_port {
	struct inic_ap ap;
	inic_u8 rx_buf[2048];
	int radio;
	inic_u32 time_us;
	inic_u32 tsf_last;
	inic_u32 tbtt_last;
	int tbtt_seen;
};

static struct ap_port g_port[2];
static struct inic_sta g_sta[2];
static struct inic_scan g_scan[2];
static struct inic_proto *g_proto;
static int g_ap_cur = -1; /* port started last: the default for AP_* */
static int g_sta_cur = -1; /* station started last: the default for STA_* */

/*
 * Monotonic time for the AP. The hardware TSF restarts whenever the beacon
 * template is reloaded (inic_wifi_beacon_set disables TSF ticking), so only
 * forward deltas are accumulated here.
 */
static inic_u32 ap_port_time_us(struct ap_port *p)
{
	inic_u32 raw = (p->radio == 1) ? inic_wifi53_tsf() : inic_wifi_tsf();
	inic_u32 delta = raw - p->tsf_last;

	if (delta > 0x80000000u)
		delta = 0; /* TSF went backwards: it was restarted */
	p->time_us += delta;
	p->tsf_last = raw;
	return p->time_us;
}

static int ap_port_tx(int n, const inic_u8 *frame, inic_u32 len, inic_u32 rate,
		      inic_u32 flags)
{
	struct ap_port *p = &g_port[n];
	struct inic_wifi_tx_req req;
	struct inic_wifi_tx_rsp rsp;
	int rc;

	req.rate = rate;
	req.flags = flags;
	inic_memset(&rsp, 0, sizeof(rsp));
	if (p->radio == 1)
		rc = inic_wifi53_tx(&req, frame, len, &rsp);
	else
		rc = inic_wifi_tx(&req, frame, len, &rsp);
	return rc ? rc : rsp.status;
}

static int ap_port_set_channel(int n, int channel, int width)
{
	return (g_port[n].radio == 1) ? inic_wifi53_set_channel(channel, width) :
					inic_wifi_set_channel(channel, width);
}

static int ap_port_beacon_set(int n, const inic_u8 *frame, inic_u32 len,
			      inic_u32 interval_tu, int band5)
{
	struct ap_port *p = &g_port[n];
	int rc = (p->radio == 1) ?
		 inic_wifi53_beacon_set(frame, len, interval_tu, band5) :
		 inic_wifi_beacon_set(frame, len, interval_tu, band5);

	p->tbtt_seen = 0; /* wait for a real TBTT, not the reload */
	return rc;
}

static int ap_port_beacon_tim(int n, inic_u32 off, const inic_u8 *data,
			      inic_u32 len)
{
	return (g_port[n].radio == 1) ?
		inic_wifi53_beacon_tim(off, data, len) :
		inic_wifi_beacon_tim(off, data, len);
}

static void ap_port_beacon_stop(int n)
{
	if (g_port[n].radio == 1)
		inic_wifi53_beacon_stop();
	else
		inic_wifi_beacon_stop();
}

static void ap_port_to_host(int n, const inic_u8 *eth, inic_u32 len)
{
	unsigned char buf[INIC_MAX_PAYLOAD];
	inic_u32 nlen = len + 4;

	if (!g_proto || nlen > sizeof(buf))
		return;
	inic_put_le32(buf, (inic_u32)n);
	inic_memcpy(buf + 4, eth, len);
	inic_proto_send(g_proto, INIC_MSG_AP_DATA, INIC_F_RSP, 0, buf, nlen);
}

#define AP_PORT_OPS(N)								\
static int ap_tx##N(const inic_u8 *f, inic_u32 l, inic_u32 r, inic_u32 fl)	\
{ return ap_port_tx(N, f, l, r, fl); }					\
static int ap_chan##N(int ch, int w) { return ap_port_set_channel(N, ch, w); }	\
static int ap_bcn##N(const inic_u8 *f, inic_u32 l, inic_u32 i, int b5)	\
{ return ap_port_beacon_set(N, f, l, i, b5); }					\
static int ap_bcntim##N(inic_u32 o, const inic_u8 *d, inic_u32 l)	\
{ return ap_port_beacon_tim(N, o, d, l); }					\
static void ap_bcnstop##N(void) { ap_port_beacon_stop(N); }					\
static void ap_host##N(const inic_u8 *e, inic_u32 l)			\
{ ap_port_to_host(N, e, l); }						\
static const struct inic_ap_ops ap_ops##N = {				\
	.set_channel = ap_chan##N,						\
	.tx = ap_tx##N,							\
	.beacon_set = ap_bcn##N,						\
	.beacon_tim = ap_bcntim##N,						\
	.beacon_stop = ap_bcnstop##N,						\
	.to_host = ap_host##N,							\
};

AP_PORT_OPS(0)
AP_PORT_OPS(1)

static void sta_port_to_host(int n, const inic_u8 *eth, inic_u32 len)
{
	unsigned char buf[INIC_MAX_PAYLOAD];
	inic_u32 nlen = len + 4;

	if (!g_proto || nlen > sizeof(buf))
		return;
	inic_put_le32(buf, (inic_u32)n);
	inic_memcpy(buf + 4, eth, len);
	inic_proto_send(g_proto, INIC_MSG_STA_DATA, INIC_F_RSP, 0, buf, nlen);
}

#define STA_PORT_OPS(N)							\
static int sta_tx##N(const inic_u8 *f, inic_u32 l, inic_u32 r, inic_u32 fl)	\
{ return ap_port_tx(N, f, l, r, fl); }					\
static int sta_chan##N(int ch) { return ap_port_set_channel(N, ch, INIC_WIFI_WIDTH_20); } \
static void sta_host##N(const inic_u8 *e, inic_u32 l)				\
{ sta_port_to_host(N, e, l); }						\
static const struct inic_sta_ops sta_ops##N = {				\
	.set_channel = sta_chan##N,						\
	.tx = sta_tx##N,							\
	.to_host = sta_host##N,							\
};

STA_PORT_OPS(0)
STA_PORT_OPS(1)

static void scan_port_result(int n, inic_u32 ch, const inic_u8 *frame,
			     inic_u32 len)
{
	unsigned char buf[INIC_MAX_PAYLOAD];
	inic_u32 nlen = 8u + len;

	if (!g_proto || len > 1500u || nlen > sizeof(buf))
		return;
	inic_put_le32(buf, (inic_u32)n);
	inic_put_le32(buf + 4, ch);
	inic_memcpy(buf + 8, frame, len);
	inic_proto_send(g_proto, INIC_MSG_STA_SCAN_RESULT, INIC_F_RSP, 0,
			buf, nlen);
}

static void scan_port_done(int n, inic_s32 status)
{
	unsigned char buf[8];

	if (!g_proto)
		return;
	inic_put_le32(buf, (inic_u32)n);
	inic_put_le32(buf + 4, (inic_u32)status);
	inic_proto_send(g_proto, INIC_MSG_STA_SCAN_DONE, INIC_F_RSP, 0, buf, 8);
}

#define SCAN_PORT_OPS(N)							\
static int scan_chan##N(int ch)							\
{ return ap_port_set_channel(N, ch, INIC_WIFI_WIDTH_20); }		\
static int scan_tx##N(const inic_u8 *f, inic_u32 l, inic_u32 r, inic_u32 fl)	\
{ return ap_port_tx(N, f, l, r, fl); }					\
static void scan_res##N(inic_u32 c, const inic_u8 *f, inic_u32 l)		\
{ scan_port_result(N, c, f, l); }					\
static void scan_done##N(inic_s32 st) { scan_port_done(N, st); }		\
static const struct inic_scan_ops scan_ops##N = {			\
	.set_channel = scan_chan##N,					\
	.tx = scan_tx##N,						\
	.result = scan_res##N,					\
	.done = scan_done##N,						\
};

SCAN_PORT_OPS(0)
SCAN_PORT_OPS(1)

static int scan_glue_start(int radio, inic_u32 dwell_ms, const inic_u8 *ssid,
			   inic_u32 ssid_len, const inic_u8 *channels,
			   inic_u32 n_channels)
{
	struct ap_port *p;
	inic_u8 mac[6];
	int n = radio;

	if (n != 0 && n != 1)
		return -2;
	p = &g_port[n];
	if (p->ap.running || g_sta[n].running)
		return -3;
	if (g_scan[n].running)
		inic_scan_stop(&g_scan[n], -2);
	if (p->radio == 1) {
		if (inic_wifi53_init())
			return -5;
		if (inic_wifi53_get_mac(mac))
			return -5;
		inic_wifi53_tsf_start();
	} else {
		if (inic_wifi_get_mac(mac))
			return -5;
		inic_wifi_tsf_start();
	}
	p->time_us = 0;
	p->tsf_last = (p->radio == 1) ? inic_wifi53_tsf() : inic_wifi_tsf();
	p->tbtt_seen = 0;
	if (p->radio == 1)
		inic_scan_init(&g_scan[n], &scan_ops1, mac);
	else
		inic_scan_init(&g_scan[n], &scan_ops0, mac);
	return inic_scan_start(&g_scan[n], channels, n_channels, dwell_ms,
				ssid, ssid_len, 0);
}

static int scan_glue_stop(int radio)
{
	int n;

	if (radio < 0) {
		for (n = 0; n < 2; n++)
			inic_scan_stop(&g_scan[n], -2);
		return 0;
	}
	if (radio > 1)
		return -2;
	inic_scan_stop(&g_scan[radio], -2);
	return 0;
}

static int ap_glue_start(int radio, inic_u32 channel, inic_u32 beacon_int,
			 inic_u32 flags, const inic_u8 *ssid,
			 inic_u32 ssid_len, const inic_u8 *pass,
			 inic_u32 pass_len, inic_u32 rekey_sec,
			 inic_u8 bssid[6], inic_u32 *beacon_int_out)
{
	struct ap_port *p;
	inic_u8 mac[6];
	int rc, n;

	n = (radio >= 0) ? radio : (channel <= 14 ? 1 : 0);
	if (n != 0 && n != 1)
		return -2;
	if (n == 1 && (channel < 1 || channel > 14))
		return -2;
	p = &g_port[n];
	if (g_scan[n].running)
		inic_scan_stop(&g_scan[n], -2);
	inic_ap_stop(&p->ap);
	/* The AP and the station share the radio and its RX ring. */
	inic_sta_stop(&g_sta[n]);
	if (g_sta_cur == n)
		g_sta_cur = -1;
	if (p->radio == 1) {
		if (inic_wifi53_init())
			return -5;
		if (inic_wifi53_get_mac(mac))
			return -5;
	} else {
		if (inic_wifi_get_mac(mac))
			return -5;
	}
	inic_ap_init(&p->ap, (p->radio == 1) ? &ap_ops1 : &ap_ops0, mac);
	if (flags & INIC_AP_F_PMK) {
		if (inic_ap_set_pmk(&p->ap, pass, pass_len))
			return -2;
	} else if (inic_ap_set_pass(&p->ap, pass, pass_len)) {
		return -2;
	}
	if (inic_ap_set_rekey(&p->ap, rekey_sec))
		return -2;
	rc = inic_ap_start(&p->ap, channel, beacon_int, flags, ssid, ssid_len,
			   beacon_int_out);
	if (!rc) {
		inic_memcpy(bssid, p->ap.mac, 6);
		p->time_us = 0;
		p->tsf_last = (p->radio == 1) ? inic_wifi53_tsf() :
						inic_wifi_tsf();
		p->tbtt_seen = 0;
		g_ap_cur = n;
	}
	return rc;
}

static int ap_glue_stop(int radio)
{
	int n;

	if (radio < 0) {
		for (n = 0; n < 2; n++)
			inic_ap_stop(&g_port[n].ap);
		g_ap_cur = -1;
		return 0;
	}
	if (radio > 1)
		return -2;
	inic_ap_stop(&g_port[radio].ap);
	if (g_ap_cur == radio)
		g_ap_cur = -1;
	return 0;
}

static inic_u32 ap_glue_status(int radio, inic_u8 *out, inic_u32 max)
{
	int n = (radio >= 0) ? radio : g_ap_cur;

	if (n < 0 || n > 1)
		return 0;
	return inic_ap_status(&g_port[n].ap, out, max);
}

static int ap_glue_tx_eth(int radio, const inic_u8 *eth, inic_u32 len)
{
	int n = (radio >= 0) ? radio : g_ap_cur;

	if (n < 0 || n > 1)
		return -1;
	return inic_ap_tx_eth(&g_port[n].ap, eth, len);
}

/* ---- station (client) glue ------------------------------------------- */

static int sta_glue_start(int radio, inic_u32 channel, const inic_u8 *ssid,
			  inic_u32 ssid_len, const inic_u8 *pass,
			  inic_u32 pass_len, inic_u32 flags, inic_u8 bssid[6])
{
	struct ap_port *p;
	struct inic_sta *st;
	inic_u8 mac[6];
	int rc, n;

	n = (radio >= 0) ? radio : (channel <= 14 ? 1 : 0);
	if (n != 0 && n != 1)
		return -2;
	if (n == 1 && (channel < 1 || channel > 14))
		return -2;
	p = &g_port[n];
	if (g_scan[n].running)
		inic_scan_stop(&g_scan[n], -2);
	/* Stop the AP on this radio: station and AP share the RX ring. */
	inic_ap_stop(&p->ap);
	if (g_ap_cur == n)
		g_ap_cur = -1;
	st = &g_sta[n];
	inic_sta_stop(st);
	if (p->radio == 1) {
		if (inic_wifi53_init())
			return -5;
		if (inic_wifi53_get_mac(mac))
			return -5;
	} else {
		if (inic_wifi_get_mac(mac))
			return -5;
	}
	inic_sta_init(st, (p->radio == 1) ? &sta_ops1 : &sta_ops0, mac);
	if (flags & INIC_STA_F_PMK) {
		if (inic_sta_set_pmk(st, pass, pass_len))
			return -2;
	} else if (inic_sta_set_pass(st, pass, pass_len)) {
		return -2;
	}
	inic_sta_set_dhcp(st, 1);
	if (p->radio == 1)
		inic_wifi53_tsf_start();
	else
		inic_wifi_tsf_start();
	p->time_us = 0;
	p->tsf_last = (p->radio == 1) ? inic_wifi53_tsf() : inic_wifi_tsf();
	p->tbtt_seen = 0;
	rc = inic_sta_start(st, channel, ssid, ssid_len);
	if (!rc) {
		inic_memset(bssid, 0, 6);
		g_sta_cur = n;
	}
	return rc;
}

static int sta_glue_stop(int radio)
{
	int n;

	if (radio < 0) {
		for (n = 0; n < 2; n++)
			inic_sta_stop(&g_sta[n]);
		g_sta_cur = -1;
		return 0;
	}
	if (radio > 1)
		return -2;
	inic_sta_stop(&g_sta[radio]);
	if (g_sta_cur == radio)
		g_sta_cur = -1;
	return 0;
}

static int sta_port_pick(int radio)
{
	int n = radio;

	if (n < 0) {
		n = g_sta_cur;
		if (n < 0 && g_sta[1].running)
			n = 1;
		if (n < 0 && g_sta[0].running)
			n = 0;
		if (n < 0)
			n = 1; /* default: the 2.4 GHz radio */
	}
	return n;
}

static inic_u32 sta_glue_status(int radio, inic_u8 *out, inic_u32 max)
{
	int n = (radio == 0 || radio == 1) ? radio : sta_port_pick(radio);

	return inic_sta_status(&g_sta[n], out, max);
}

static int sta_glue_tx_eth(int radio, const inic_u8 *eth, inic_u32 len)
{
	int n = (radio == 0 || radio == 1) ? radio : sta_port_pick(radio);

	return inic_sta_tx_eth(&g_sta[n], eth, len);
}

/* Drain the Wi-Fi RX rings into the AP / station state machines. */
static void ap_poll(void)
{
	struct inic_wifi_rx_rsp rsp;
	unsigned int budget, n;

	for (n = 0; n < 2; n++) {
		struct ap_port *p = &g_port[n];
		struct inic_sta *st = &g_sta[n];

		if (g_scan[n].running) {
			inic_scan_tick(&g_scan[n], ap_port_time_us(p));
			for (budget = 0; budget < 16; budget++) {
				int rc = (p->radio == 1) ?
					inic_wifi53_rx(&rsp, p->rx_buf,
						       sizeof(p->rx_buf)) :
					inic_wifi_rx(&rsp, p->rx_buf,
						     sizeof(p->rx_buf));

				if (rc || rsp.status)
					break;
				inic_scan_rx(&g_scan[n], p->rx_buf, rsp.len);
			}
			continue;
		}
		if (!p->ap.running && st->running) {
			inic_sta_tick(st, ap_port_time_us(p));
			for (budget = 0; budget < 8; budget++) {
				int rc = (p->radio == 1) ?
					inic_wifi53_rx(&rsp, p->rx_buf,
						       sizeof(p->rx_buf)) :
					inic_wifi_rx(&rsp, p->rx_buf,
						     sizeof(p->rx_buf));

				if (rc || rsp.status)
					break;
				inic_sta_rx(st, p->rx_buf, rsp.len);
			}
			continue;
		}
		if (!p->ap.running) {
			/*
			 * No AP and no station on this radio: free the RX ring
			 * anyway. The ring is small (8 slots on RT5392) and
			 * fills up fast when nothing consumes it; a full ring
			 * stops RX, so a later STA_START/AP_START is deaf.
			 */
			for (budget = 0; budget < 8; budget++) {
				int rc = (p->radio == 1) ?
					inic_wifi53_rx(&rsp, p->rx_buf,
						       sizeof(p->rx_buf)) :
					inic_wifi_rx(&rsp, p->rx_buf,
						     sizeof(p->rx_buf));

				if (rc || rsp.status)
					break;
			}
			continue;
		}
		inic_ap_tick(&p->ap, ap_port_time_us(p));
		{
			/*
			 * TBTT_TIMER counts down to the next beacon and reloads
			 * past the top when the beacon (and DTIM) was sent. A
			 * rise means a new beacon went out; the first value
			 * after a template reload is only the baseline.
			 */
			inic_u32 tbtt = (p->radio == 1) ?
				inic_wifi53_tbtt_us() : inic_wifi_tbtt_us();

			if (!p->tbtt_seen) {
				p->tbtt_last = tbtt;
				p->tbtt_seen = 1;
			} else if (tbtt > p->tbtt_last) {
				p->tbtt_last = tbtt;
				inic_ap_dtim(&p->ap);
			} else {
				p->tbtt_last = tbtt;
			}
		}
		for (budget = 0; budget < 8; budget++) {
			int rc = (p->radio == 1) ?
				inic_wifi53_rx(&rsp, p->rx_buf,
					       sizeof(p->rx_buf)) :
				inic_wifi_rx(&rsp, p->rx_buf,
					     sizeof(p->rx_buf));

			if (rc || rsp.status)
				break;
			inic_ap_rx(&p->ap, p->rx_buf, rsp.len);
		}
	}
}

int main(void)
{
	static struct inic_proto proto;

	inic_arch_init();
	inic_pci_init();
	inic_proto_init(&proto, INIC_FW_NAME, inic_arch_send, (void *)0);
	proto.wifi_info = inic_wifi_get_info;
	proto.wifi_init = inic_wifi_init;
	proto.wifi_set_channel = inic_wifi_set_channel;
	proto.wifi_tx = inic_wifi_tx;
	proto.wifi_rx = inic_wifi_rx;
	proto.mem_read = inic_arch_mem_read;
	proto.mem_write = inic_arch_mem_write;
	proto.eeprom_set = inic_wifi_set_eeprom;
	proto.wifi2_info = inic_wifi53_get_info;
	proto.wifi2_init = inic_wifi53_init;
	proto.wifi2_set_channel = inic_wifi53_set_channel;
	proto.eeprom2_set = inic_wifi53_set_eeprom;
	proto.fw53_set = inic_wifi53_set_fw;
	{
		static const inic_u8 zero_mac[6];

		inic_ap_init(&g_port[0].ap, &ap_ops0, zero_mac);
		g_port[0].radio = 0;
		inic_ap_init(&g_port[1].ap, &ap_ops1, zero_mac);
		g_port[1].radio = 1;
		inic_sta_init(&g_sta[0], &sta_ops0, zero_mac);
		inic_sta_init(&g_sta[1], &sta_ops1, zero_mac);
		g_proto = &proto;
		proto.ap_start = ap_glue_start;
		proto.ap_stop = ap_glue_stop;
		proto.ap_status = ap_glue_status;
		proto.ap_tx_eth = ap_glue_tx_eth;
		proto.sta_start = sta_glue_start;
		proto.sta_stop = sta_glue_stop;
		proto.sta_status = sta_glue_status;
		proto.sta_tx_eth = sta_glue_tx_eth;
		proto.scan_start = scan_glue_start;
		proto.scan_stop = scan_glue_stop;
	}
	inic_proto_log(&proto, INIC_FW_NAME " firmware started\n");

	for (;;) {
		inic_arch_poll(&proto);
		ap_poll();
		if (proto.jump_entry) {
			void (*entry)(void) = (void (*)(void))proto.jump_entry;

			proto.jump_entry = 0;
			__asm__ __volatile__("sync" ::: "memory");
			entry();
		}
	}

	return 0;
}
