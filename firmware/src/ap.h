/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_AP_H
#define INIC_FW_AP_H

#include "inic_proto.h"
#include "crypto.h"

/*
 * Minimal IEEE 802.11 access point for the open iNIC firmware.
 *
 * The layer is independent of the hardware: it only produces and consumes
 * raw 802.11 frames through struct inic_ap_ops, so it can be tested on a
 * host. Supported: open system authentication, association, probe
 * responses, hardware beacons, data bridging between 802.11 and Ethernet,
 * power-save buffering (TIM + PS-Poll), DTIM buffering of group traffic,
 * station inactivity timeouts and a minimal DHCPv4 server for stations
 * (192.168.4.1/24, leases 192.168.4.10..17), WPA2-PSK with CCMP and
 * WPA3-Personal (SAE group 19, PMF required, IGTK KDE) with CCMP
 * (4-way handshake, group key, software AES/CCMP/CMAC in crypto.c).
 * Optional HT40 (40 MHz) with HT Capabilities/Operation IEs.
 * Not supported: WEP/TKIP/WPA, 802.11w BIP/SA Query, VHT.
 */

#define INIC_AP_TX_RATE_CCK_1M   0u /* inic_wifi_tx rate codes */
#define INIC_AP_TX_RATE_OFDM_6M  4u
#define INIC_AP_TX_RATE_OFDM_12M 6u
#define INIC_AP_TX_RATE_HT_MCS(n) (0x80u | ((n) & 0x7fu)) /* HT mix, BW from radio width */

#define INIC_AP_BEACON_DEFAULT_TU 100u
#define INIC_AP_BEACON_MIN_TU     20u
#define INIC_AP_BEACON_MAX_TU     1000u

#define INIC_AP_FRAME_MAX 1600u /* largest frame the AP builds (MTU 1500 + WPA) */
#define INIC_AP_PS_DEPTH  4u    /* buffered frames per sleeping station */
#define INIC_AP_GROUP_DEPTH 4u  /* buffered group frames (until DTIM) */
#define INIC_AP_STA_TIMEOUT_US 300000000u /* station inactivity timeout */
#define INIC_AP_WPA_RETRY_US 1000000u /* resend handshake message after */
#define INIC_AP_WPA_RETRIES  5u
#define INIC_AP_REKEY_DEFAULT_US 3600000u /* group key rekey interval */

/* 802.11 status / reason codes used here. */
#define IEEE80211_STATUS_SUCCESS        0u
#define IEEE80211_STATUS_UNSPECIFIED    1u
#define IEEE80211_STATUS_AUTH_ALG       13u
#define IEEE80211_STATUS_AUTH_SEQ       14u
#define IEEE80211_STATUS_AP_FULL        17u
#define IEEE80211_STATUS_RATES          18u
#define IEEE80211_REASON_CLASS2         6u
#define IEEE80211_REASON_CLASS3         7u

struct inic_ap_ps_frame {
	inic_u32 len;
	inic_u32 rate;
	inic_u32 flags;
	inic_u8  data[INIC_AP_FRAME_MAX];
};

struct inic_ap_sta {
	inic_u8  mac[6];
	inic_u8  state; /* 0 = free, INIC_AP_STA_AUTH, INIC_AP_STA_ASSOC */
	inic_u8  flags; /* STA_F_* in ap.c */
	inic_u8  ps_head;
	inic_u8  ps_count;
	inic_u32 last_us; /* ap->now_us at the last frame from the STA */
	inic_u32 rx_frames;
	inic_u32 tx_frames;
	/* WPA2-PSK state (used only when ap->wpa is set). */
	inic_u8  wpa_state; /* INIC_AP_WPA_* */
	inic_u8  wpa_retries;
	inic_u8  anonce[32];
	inic_u8  snonce[32];
	inic_u8  kck[16];
	inic_u8  kek[16];
	inic_u8  tk[16];
	inic_u8  replay[8];
	inic_u8  tx_pn[6];
	inic_u8  rx_pn[6];
	inic_u8  gtk_rx_pn[6];
	inic_u32 wpa_retry_us;
	inic_u8  gtk_wait;    /* waiting for group message 2 */
	inic_u8  gtk_retries;
	inic_u32 gtk_retry_us;
	/* WPA3-Personal (SAE) state (used only when ap->wpa3 is set). */
	struct inic_sae sae;
	inic_u8  sae_done;
	inic_u8  sae_derived;
	struct inic_ap_ps_frame ps[INIC_AP_PS_DEPTH];
};

struct inic_ap_ops {
	/* Tune the radio; width is INIC_WIFI_WIDTH_*; returns 0 on success. */
	int (*set_channel)(int channel, int width);
	/*
	 * Send one frame. rate is an inic_wifi_tx rate code, flags are
	 * INIC_WIFI_TXF_*. Returns 0 on success.
	 */
	int (*tx)(const inic_u8 *frame, inic_u32 len, inic_u32 rate,
		  inic_u32 flags);
	/* Install the beacon template and start hardware beaconing. */
	int (*beacon_set)(const inic_u8 *frame, inic_u32 len,
			  inic_u32 interval_tu, int band5);
	/* Update the TIM element in the installed beacon without a reload. */
	int (*beacon_tim)(inic_u32 off, const inic_u8 *data, inic_u32 len);
	void (*beacon_stop)(void);
	/* Deliver an Ethernet frame received from a station. */
	void (*to_host)(const inic_u8 *eth, inic_u32 len);
};

struct inic_ap {
	struct inic_ap_ops ops;
	inic_u8  mac[6];
	inic_u8  running;
	inic_u8  band5;
	inic_u8  hidden;
	inic_u8  wpa;      /* 1 if a passphrase was configured */
	inic_u8  wpa3;     /* 1 for WPA3-Personal (SAE + PMF) */
	inic_u8  pmk_set;  /* 1 if pmk[] was given directly (no PBKDF2) */
	inic_u8  ht40;     /* 1 for 40 MHz (HT40) */
	inic_u8  ht40_minus; /* 1 if the secondary channel is below */
	inic_u8  pass_len;
	inic_u8  pass[64];
	inic_u8  pmk[32];
	inic_u8  gtk[16];
	inic_u8  gtk_keyid;
	inic_u8  igtk[16]; /* WPA3 management frame protection key */
	inic_u8  igtk_keyid;
	inic_u8  gtk_tx_pn[6];
	inic_u8  gtk_replay[8];
	inic_u32 rekey_interval_us; /* group key rekey period */
	inic_u32 rekey_last_us;
	inic_u32 eapol_tx;
	inic_u32 eapol_rx;
	inic_u32 nonce_ctr;
	inic_u32 rng[8]; /* entropy pool for ANonce and GTK */
	inic_u32 rng_ctr;
	inic_u8  ssid_len;
	inic_u8  ssid[INIC_AP_MAX_SSID];
	inic_u32 channel;
	inic_u32 beacon_int;
	inic_u32 now_us;      /* time of the last inic_ap_tick() */
	inic_u8  group_head;
	inic_u8  group_count;
	inic_u16 seq;
	inic_u32 rx_mgmt;
	inic_u32 rx_data;
	inic_u32 tx_data;
	inic_u32 dropped;
	struct inic_ap_ps_frame group[INIC_AP_GROUP_DEPTH];
	struct inic_ap_sta sta[INIC_AP_MAX_STA];
};

void inic_ap_init(struct inic_ap *ap, const struct inic_ap_ops *ops,
		  const inic_u8 mac[6]);

/*
 * Enable WPA2-PSK (CCMP) with a passphrase of 8..63 bytes. Must be called
 * after inic_ap_init and before inic_ap_start. Returns 0, or -2 for a bad
 * length. An empty passphrase keeps the AP open.
 */
int inic_ap_set_pass(struct inic_ap *ap, const inic_u8 *pass, inic_u32 len);

/*
 * Enable WPA2-PSK (CCMP) with a 32-byte PMK computed by the host (4-way
 * handshake offload; the PMK is used directly, without PBKDF2). Must be
 * called after inic_ap_init and before inic_ap_start. Returns 0, or -2 for
 * a bad length.
 */
int inic_ap_set_pmk(struct inic_ap *ap, const inic_u8 *pmk, inic_u32 len);

/*
 * Group key rekey period in seconds; 0 selects the default (3600 s).
 * Returns 0, or -2 when sec is too large.
 */
int inic_ap_set_rekey(struct inic_ap *ap, inic_u32 sec);

/*
 * Start (or restart) the BSS. Returns 0 or a negative code:
 * -2 bad parameter, -3 channel rejected, -4 beacon install failed.
 * On success *beacon_int (if not NULL) receives the interval in TU.
 */
int inic_ap_start(struct inic_ap *ap, inic_u32 channel, inic_u32 beacon_int,
		  inic_u32 flags, const inic_u8 *ssid, inic_u32 ssid_len,
		  inic_u32 *beacon_int_out);
void inic_ap_stop(struct inic_ap *ap);

/* Feed one received 802.11 frame (without FCS) into the AP. */
void inic_ap_rx(struct inic_ap *ap, const inic_u8 *frame, inic_u32 len);

/*
 * Periodic housekeeping, called from the main loop with a monotonic time in
 * microseconds. Drops stations that have been silent for
 * INIC_AP_STA_TIMEOUT_US.
 */
void inic_ap_tick(struct inic_ap *ap, inic_u32 now_us);

/*
 * DTIM event: called right after a beacon that carries a DTIM was sent.
 * Sends the buffered group frames and clears the TIM group bit.
 */
void inic_ap_dtim(struct inic_ap *ap);

/*
 * Send an Ethernet frame to the air. Returns 0, -1 (AP not running),
 * -2 (malformed frame), -3 (unknown destination station) or -4 (TX error).
 */
int inic_ap_tx_eth(struct inic_ap *ap, const inic_u8 *eth, inic_u32 len);

/* Fill an AP_STATUS response (header + stations); returns its length. */
inic_u32 inic_ap_status(const struct inic_ap *ap, inic_u8 *out, inic_u32 max);

/*
 * Build a beacon (probe_resp = 0) or a probe response (probe_resp = 1)
 * into buf. da is the destination for a probe response. Returns the
 * frame length or 0 if it does not fit.
 */
inic_u32 inic_ap_build_beacon(const struct inic_ap *ap, inic_u8 *buf,
			      inic_u32 max, int probe_resp,
			      const inic_u8 *da);

#endif
