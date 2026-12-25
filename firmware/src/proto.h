/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_PROTO_H
#define INIC_FW_PROTO_H

#include "inic_proto.h"

struct inic_proto {
	int (*send)(void *ctx, const inic_u8 *data, inic_u32 len);
	void *send_ctx;
	void (*wifi_info)(struct inic_wifi_info *info);
	int (*wifi_init)(void);
	int (*wifi_set_channel)(int channel, int width);
	int (*wifi_tx)(const struct inic_wifi_tx_req *req, const inic_u8 *frame,
		       inic_u32 len, struct inic_wifi_tx_rsp *rsp);
	int (*wifi_rx)(struct inic_wifi_rx_rsp *rsp, inic_u8 *frame,
		       inic_u32 maxlen);
	/* Access point hooks (all optional). `radio` is -1 for auto, 0 or 1. */
	int (*ap_start)(int radio, inic_u32 channel, inic_u32 beacon_int,
			inic_u32 flags, const inic_u8 *ssid, inic_u32 ssid_len,
			const inic_u8 *pass, inic_u32 pass_len,
			inic_u32 rekey_sec,
			inic_u8 bssid[6], inic_u32 *beacon_int_out);
	int (*ap_stop)(int radio);
	inic_u32 (*ap_status)(int radio, inic_u8 *out, inic_u32 max);
	int (*ap_tx_eth)(int radio, const inic_u8 *eth, inic_u32 len);
	/* Station (client) hooks (optional). `radio` is -1 for auto, 0 or 1. */
	int (*sta_start)(int radio, inic_u32 channel, const inic_u8 *ssid,
			 inic_u32 ssid_len, const inic_u8 *pass, inic_u32 pass_len,
			 inic_u32 flags, inic_u8 bssid[6]);
	int (*sta_stop)(int radio);
	inic_u32 (*sta_status)(int radio, inic_u8 *out, inic_u32 max);
	int (*sta_tx_eth)(int radio, const inic_u8 *eth, inic_u32 len);
	int (*scan_start)(int radio, inic_u32 dwell_ms, const inic_u8 *ssid,
			  inic_u32 ssid_len, const inic_u8 *channels,
			  inic_u32 n_channels);
	int (*scan_stop)(int radio);
	int (*mem_read)(inic_u32 addr, void *dst, inic_u32 len);
	int (*mem_write)(inic_u32 addr, const void *src, inic_u32 len);
	int (*eeprom_set)(const inic_u8 *data, inic_u32 len);
	/* Second radio (RT5392L on PCIe) hooks. */
	void (*wifi2_info)(struct inic_wifi_info *info);
	int (*wifi2_init)(void);
	int (*wifi2_set_channel)(int channel, int width);
	int (*eeprom2_set)(const inic_u8 *data, inic_u32 len);
	int (*fw53_set)(inic_u32 offset, const inic_u8 *data, inic_u32 len);
	char name[16];
	inic_u32 features;
	inic_u32 jump_entry;
	inic_u32 img_total;
	inic_u32 img_recv;
	inic_u8 img_active;
};

void inic_proto_init(struct inic_proto *p, const char *name,
		     int (*send)(void *ctx, const inic_u8 *data, inic_u32 len),
		     void *send_ctx);
int inic_proto_send(struct inic_proto *p, inic_u8 type, inic_u16 flags,
		    inic_u32 seq, const void *payload, inic_u32 len);
int inic_proto_log(struct inic_proto *p, const char *text);
int inic_proto_handle(struct inic_proto *p, const inic_u8 *frame, inic_u32 len);

#endif
