/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_STA_H
#define INIC_FW_STA_H

#include "inic_proto.h"

/*
 * Minimal IEEE 802.11 station (client) for the open iNIC firmware.
 *
 * The layer is independent of the hardware: it only produces and consumes
 * raw 802.11 frames through struct inic_sta_ops, so it can be tested on a
 * host. Supported: open system authentication, association to an open BSS
 * on the chosen channel, data in both directions (ToDS / FromDS).
 * Not supported: scanning other channels, encryption (WPA/WEP), HT/VHT,
 * power save.
 */

#define INIC_STA_TX_RATE_CCK_1M   0u /* inic_wifi_tx rate codes */
#define INIC_STA_TX_RATE_CCK_11M  3u
#define INIC_STA_TX_RATE_OFDM_6M  4u
#define INIC_STA_TX_RATE_OFDM_12M 6u

#define INIC_STA_FRAME_MAX 1100u
#define INIC_STA_RETRY_US  250000u /* resend probe/auth/assoc after this */

struct inic_sta_ops {
	/* Tune the radio; returns 0 on success. */
	int (*set_channel)(int channel);
	/*
	 * Send one frame. rate is an inic_wifi_tx rate code, flags are
	 * INIC_WIFI_TXF_*. Returns 0 on success.
	 */
	int (*tx)(const inic_u8 *frame, inic_u32 len, inic_u32 rate,
		  inic_u32 flags);
	/* Deliver an Ethernet frame received from the AP. */
	void (*to_host)(const inic_u8 *eth, inic_u32 len);
};

struct inic_sta {
	struct inic_sta_ops ops;
	inic_u8 mac[6];
	inic_u8 bssid[6];
	inic_u8 running;
	inic_u8 band5;
	inic_u8 state; /* INIC_STA_STATE_* */
	inic_u8 ssid_len;
	inic_u8 ssid[INIC_AP_MAX_SSID];
	inic_u32 channel;
	inic_u16 seq;
	inic_u32 now_us;
	inic_u32 last_tx_us;
	inic_u32 rx_mgmt;
	inic_u32 rx_data;
	inic_u32 tx_data;
	inic_u32 dropped;
};

void inic_sta_init(struct inic_sta *st, const struct inic_sta_ops *ops,
		   const inic_u8 mac[6]);

/*
 * Start a connection attempt: tune the radio to channel and send a probe
 * request for ssid. Returns 0 or a negative code: -2 bad parameter,
 * -3 channel rejected, -4 radio callbacks missing.
 */
int inic_sta_start(struct inic_sta *st, inic_u32 channel, const inic_u8 *ssid,
		   inic_u32 ssid_len);
void inic_sta_stop(struct inic_sta *st);

/* Feed one received 802.11 frame (without FCS) into the station. */
void inic_sta_rx(struct inic_sta *st, const inic_u8 *frame, inic_u32 len);

/*
 * Periodic housekeeping, called from the main loop with a monotonic time in
 * microseconds. Retries the current connection step until it succeeds.
 */
void inic_sta_tick(struct inic_sta *st, inic_u32 now_us);

/*
 * Send an Ethernet frame to the AP. Returns 0, -1 (not connected),
 * -2 (malformed frame) or -4 (TX error).
 */
int inic_sta_tx_eth(struct inic_sta *st, const inic_u8 *eth, inic_u32 len);

/* Fill a STA_STATUS response; returns its length. */
inic_u32 inic_sta_status(const struct inic_sta *st, inic_u8 *out, inic_u32 max);

#endif
