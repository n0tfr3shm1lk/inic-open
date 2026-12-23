/* SPDX-License-Identifier: GPL-2.0 */
#include "proto.h"
#include "inic_image.h"
#include "wifi.h"
#include "ap.h"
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

static struct inic_ap g_ap;
static struct inic_proto *g_proto;
static inic_u8 g_ap_rx_buf[2048];
static int g_ap_radio;
static inic_u32 g_ap_time_us;
static inic_u32 g_ap_tsf_last;
static inic_u32 g_tbtt_last;
static int g_tbtt_seen;

/*
 * Monotonic time for the AP. The hardware TSF restarts whenever the beacon
 * template is reloaded (inic_wifi_beacon_set disables TSF ticking), so only
 * forward deltas are accumulated here.
 */
static inic_u32 ap_time_us(void)
{
	inic_u32 raw = (g_ap_radio == 1) ? inic_wifi53_tsf() : inic_wifi_tsf();
	inic_u32 delta = raw - g_ap_tsf_last;

	if (delta > 0x80000000u)
		delta = 0; /* TSF went backwards: it was restarted */
	g_ap_time_us += delta;
	g_ap_tsf_last = raw;
	return g_ap_time_us;
}

static int ap_glue_tx(const inic_u8 *frame, inic_u32 len, inic_u32 rate,
		      inic_u32 flags)
{
	struct inic_wifi_tx_req req;
	struct inic_wifi_tx_rsp rsp;
	int rc;

	req.rate = rate;
	req.flags = flags;
	inic_memset(&rsp, 0, sizeof(rsp));
	if (g_ap_radio == 1)
		rc = inic_wifi53_tx(&req, frame, len, &rsp);
	else
		rc = inic_wifi_tx(&req, frame, len, &rsp);
	return rc ? rc : rsp.status;
}

static int ap_glue2_set_channel(int channel)
{
	return inic_wifi53_set_channel(channel);
}

static int ap_glue1_beacon_set(const inic_u8 *frame, inic_u32 len,
			       inic_u32 interval_tu, int band5)
{
	int rc = inic_wifi_beacon_set(frame, len, interval_tu, band5);

	g_tbtt_seen = 0; /* wait for a real TBTT, not the reload */
	return rc;
}

static int ap_glue2_beacon_set(const inic_u8 *frame, inic_u32 len,
			       inic_u32 interval_tu, int band5)
{
	int rc = inic_wifi53_beacon_set(frame, len, interval_tu, band5);

	g_tbtt_seen = 0;
	return rc;
}

static void ap_glue2_beacon_stop(void)
{
	inic_wifi53_beacon_stop();
}

static void ap_glue_to_host(const inic_u8 *eth, inic_u32 len)
{
	if (g_proto)
		inic_proto_send(g_proto, INIC_MSG_AP_DATA, INIC_F_RSP, 0, eth,
				len);
}


static const struct inic_ap_ops ap_ops0 = {
	.set_channel = inic_wifi_set_channel,
	.tx = ap_glue_tx,
	.beacon_set = ap_glue1_beacon_set,
	.beacon_stop = inic_wifi_beacon_stop,
	.to_host = ap_glue_to_host,
};

static const struct inic_ap_ops ap_ops1 = {
	.set_channel = ap_glue2_set_channel,
	.tx = ap_glue_tx,
	.beacon_set = ap_glue2_beacon_set,
	.beacon_stop = ap_glue2_beacon_stop,
	.to_host = ap_glue_to_host,
};

static int ap_glue_start(inic_u32 channel, inic_u32 beacon_int,
			 inic_u32 flags, const inic_u8 *ssid,
			 inic_u32 ssid_len, inic_u8 bssid[6],
			 inic_u32 *beacon_int_out)
{
	inic_u8 mac[6];
	int rc;

	inic_ap_stop(&g_ap);
	if (channel <= 14) {
		if (inic_wifi53_init())
			return -5;
		if (inic_wifi53_get_mac(mac))
			return -5;
		inic_ap_init(&g_ap, &ap_ops1, mac);
		g_ap_radio = 1;
	} else {
		if (inic_wifi_get_mac(mac))
			return -5;
		inic_ap_init(&g_ap, &ap_ops0, mac);
		g_ap_radio = 0;
	}
	rc = inic_ap_start(&g_ap, channel, beacon_int, flags, ssid, ssid_len,
			   beacon_int_out);
	if (!rc) {
		inic_memcpy(bssid, g_ap.mac, 6);
		g_ap_time_us = 0;
		g_ap_tsf_last = (g_ap_radio == 1) ? inic_wifi53_tsf() :
				inic_wifi_tsf();
		g_tbtt_seen = 0;
	}
	return rc;
}

static int ap_glue_stop(void)
{
	inic_ap_stop(&g_ap);
	return 0;
}

static inic_u32 ap_glue_status(inic_u8 *out, inic_u32 max)
{
	return inic_ap_status(&g_ap, out, max);
}

static int ap_glue_tx_eth(const inic_u8 *eth, inic_u32 len)
{
	return inic_ap_tx_eth(&g_ap, eth, len);
}

/* Drain the Wi-Fi RX ring into the AP state machine. */
static void ap_poll(void)
{
	struct inic_wifi_rx_rsp rsp;
	unsigned int budget;

	if (!g_ap.running)
		return;
	inic_ap_tick(&g_ap, ap_time_us());
	{
		/*
		 * TBTT_TIMER counts down to the next beacon and reloads past
		 * the top when the beacon (and DTIM) was sent. A rise means
		 * a new beacon went out; the first value after a template
		 * reload is only the baseline.
		 */
		inic_u32 tbtt = (g_ap_radio == 1) ? inic_wifi53_tbtt_us() :
				inic_wifi_tbtt_us();

		if (!g_tbtt_seen) {
			g_tbtt_last = tbtt;
			g_tbtt_seen = 1;
		} else if (tbtt > g_tbtt_last) {
			g_tbtt_last = tbtt;
			inic_ap_dtim(&g_ap);
		} else {
			g_tbtt_last = tbtt;
		}
	}
	for (budget = 0; budget < 8; budget++) {
		int rc = (g_ap_radio == 1) ?
			inic_wifi53_rx(&rsp, g_ap_rx_buf, sizeof(g_ap_rx_buf)) :
			inic_wifi_rx(&rsp, g_ap_rx_buf, sizeof(g_ap_rx_buf));

		if (rc || rsp.status)
			break;
		inic_ap_rx(&g_ap, g_ap_rx_buf, rsp.len);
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

		inic_ap_init(&g_ap, &ap_ops0, zero_mac);
		g_proto = &proto;
		proto.ap_start = ap_glue_start;
		proto.ap_stop = ap_glue_stop;
		proto.ap_status = ap_glue_status;
		proto.ap_tx_eth = ap_glue_tx_eth;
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
