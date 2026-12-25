/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_STA_H
#define INIC_FW_STA_H

#include "inic_proto.h"

/*
 * Minimal IEEE 802.11 station (client) for the open iNIC firmware.
 *
 * The layer is independent of the hardware: it only produces and consumes
 * raw 802.11 frames through struct inic_sta_ops, so it can be tested on a
 * host. Supported: open system authentication, association to a BSS on the
 * chosen channel, data in both directions (ToDS / FromDS), and WPA2-PSK with
 * CCMP (4-way handshake, group key rekey, software AES/CCMP in crypto.c).
 * Not supported: WEP/TKIP/WPA, WPA3, HT/VHT, power save.
 */

#define INIC_STA_TX_RATE_CCK_1M   0u /* inic_wifi_tx rate codes */
#define INIC_STA_TX_RATE_CCK_11M  3u
#define INIC_STA_TX_RATE_OFDM_6M  4u
#define INIC_STA_TX_RATE_OFDM_12M 6u

#define INIC_STA_FRAME_MAX 1600u
#define INIC_STA_RETRY_US  250000u /* resend probe/auth/assoc after this */
#define INIC_STA_BEACON_TIMEOUT_US 2000000u /* no beacon -> scan again */
#define INIC_STA_SCAN_DWELL_US      200000u /* stay on one scan channel */
#define INIC_STA_EAPOL_MAX 512u
#define INIC_STA_DHCP_RETRY_US 3000000u /* resend discover/request after this */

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
	/* WPA2-PSK state (used only when pass_len is set). */
	inic_u8 wpa;      /* 1 if a passphrase was configured */
	inic_u8 pmk_set;  /* 1 if pmk[] was given directly (no PBKDF2) */
	inic_u8 wpa_state; /* INIC_STA_WPA_* */
	inic_u8 pass_len;
	inic_u8 pass[64];
	inic_u8 pmk[32];
	inic_u8 kck[16];
	inic_u8 kek[16];
	inic_u8 tk[16];
	inic_u8 anonce[32];
	inic_u8 snonce[32];
	inic_u8 replay[8];
	inic_u8 gtk[16];
	inic_u8 gtk_len;
	inic_u8 gtk_keyid;
	inic_u8 tx_pn[6];
	inic_u8 rx_pn[6];
	inic_u8 rx_gtk_pn[6];
	inic_u32 eapol_tx;
	inic_u32 eapol_rx;
	/* Minimal DHCP client (IPv4, broadcast discover/request). */
	inic_u8 dhcp_enable;
	inic_u8 dhcp_state; /* INIC_STA_DHCP_* */
	inic_u8 dhcp_offer[4];
	inic_u8 dhcp_server[4];
	inic_u8 dhcp_ip[4];
	inic_u8 dhcp_mask[4];
	inic_u8 dhcp_gw[4];
	inic_u8 dhcp_dns[4];
	inic_u32 dhcp_xid;
	inic_u32 dhcp_last_us;
	inic_u32 dhcp_last_tick_us;
	inic_u32 dhcp_age_s;
	inic_u32 dhcp_accum_us;
	inic_u32 dhcp_lease;
	inic_u32 dhcp_tx;
	inic_u32 dhcp_rx;
	inic_u32 dhcp_retry;
	inic_u32 last_status;
	inic_u32 last_reason;
	inic_u32 last_beacon_us;
	inic_u32 last_scan_us;
	inic_u8 scan_fresh;
	inic_u32 nonce_ctr;
};

void inic_sta_init(struct inic_sta *st, const struct inic_sta_ops *ops,
		   const inic_u8 mac[6]);

/*
 * Enable WPA2-PSK (CCMP) with a passphrase of 8..63 bytes. Must be called
 * before inic_sta_start. Returns 0, or -2 for a bad length.
 */
int inic_sta_set_pass(struct inic_sta *st, const inic_u8 *pass, inic_u32 len);

/*
 * Enable WPA2-PSK (CCMP) with a 32-byte PMK computed by the host (4-way
 * handshake offload). Must be called before inic_sta_start. Returns 0, or
 * -2 for a bad length.
 */
int inic_sta_set_pmk(struct inic_sta *st, const inic_u8 *pmk, inic_u32 len);

/* Enable the built-in DHCP client (on by default in main.c). */
void inic_sta_set_dhcp(struct inic_sta *st, int enable);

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
