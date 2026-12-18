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

static int ap_glue_tx(const inic_u8 *frame, inic_u32 len, inic_u32 rate,
		      inic_u32 flags)
{
	struct inic_wifi_tx_req req;
	struct inic_wifi_tx_rsp rsp;
	int rc;

	req.rate = rate;
	req.flags = flags;
	inic_memset(&rsp, 0, sizeof(rsp));
	rc = inic_wifi_tx(&req, frame, len, &rsp);
	return rc ? rc : rsp.status;
}

static void ap_glue_to_host(const inic_u8 *eth, inic_u32 len)
{
	if (g_proto)
		inic_proto_send(g_proto, INIC_MSG_AP_DATA, INIC_F_RSP, 0, eth,
				len);
}

static int ap_glue_start(inic_u32 channel, inic_u32 beacon_int,
			 inic_u32 flags, const inic_u8 *ssid,
			 inic_u32 ssid_len, inic_u8 bssid[6],
			 inic_u32 *beacon_int_out)
{
	inic_u8 mac[6];
	int rc;

	/* The MAC comes from the EEPROM image supplied by the host. */
	if (inic_wifi_get_mac(mac))
		return -5;
	if (!g_ap.running)
		inic_memcpy(g_ap.mac, mac, 6);
	rc = inic_ap_start(&g_ap, channel, beacon_int, flags, ssid, ssid_len,
			   beacon_int_out);
	if (!rc)
		inic_memcpy(bssid, g_ap.mac, 6);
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
	for (budget = 0; budget < 8; budget++) {
		if (inic_wifi_rx(&rsp, g_ap_rx_buf, sizeof(g_ap_rx_buf)) ||
		    rsp.status)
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
		static const struct inic_ap_ops ops = {
			.set_channel = inic_wifi_set_channel,
			.tx = ap_glue_tx,
			.beacon_set = inic_wifi_beacon_set,
			.beacon_stop = inic_wifi_beacon_stop,
			.to_host = ap_glue_to_host,
		};
		static const inic_u8 zero_mac[6];

		inic_ap_init(&g_ap, &ops, zero_mac);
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
