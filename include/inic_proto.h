/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_PROTO_H
#define INIC_PROTO_H

#include "inic_types.h"

/*
 * Simple debug protocol between the host driver and the open iNIC firmware.
 *
 * Frames are carried in Ethernet frames with EtherType INIC_ETHERTYPE.
 * All fields are little-endian. A frame is:
 *
 *   struct inic_frame_hdr
 *   payload[len]
 *
 * CRC32 is the standard reflected CRC32 over the payload only.
 */

#define INIC_ETHERTYPE       0x88B5
#define INIC_FRAME_MAGIC     0x494E4943u /* "INIC" little-endian */
#define INIC_PROTO_VERSION   1
#define INIC_MAX_PAYLOAD     1536

enum inic_msg_type {
	INIC_MSG_HELLO      = 1,
	INIC_MSG_PING       = 2,
	INIC_MSG_PONG       = 3,
	INIC_MSG_LOG        = 4,
	INIC_MSG_MEM_READ   = 5,
	INIC_MSG_MEM_WRITE  = 6,
	INIC_MSG_RESET      = 7,
	INIC_MSG_IMG_START  = 8,
	INIC_MSG_IMG_DATA   = 9,
	INIC_MSG_IMG_END    = 10,
	INIC_MSG_WIFI_INFO  = 11,
	INIC_MSG_EEPROM     = 12,
	INIC_MSG_WIFI_INIT  = 13,
	INIC_MSG_WIFI_CHANNEL = 14,
	INIC_MSG_WIFI_TX    = 15,
	INIC_MSG_WIFI_RX    = 16,
	INIC_MSG_AP_START   = 17,
	INIC_MSG_AP_STOP    = 18,
	INIC_MSG_AP_STATUS  = 19,
	INIC_MSG_AP_DATA    = 20,
	INIC_MSG_FW53       = 21,
	INIC_MSG_STA_START  = 22,
	INIC_MSG_STA_STOP   = 23,
	INIC_MSG_STA_STATUS = 24,
	INIC_MSG_STA_DATA   = 25,
	INIC_MSG_STA_SCAN   = 26,
	INIC_MSG_STA_SCAN_STOP = 27,
	INIC_MSG_STA_SCAN_RESULT = 28,
	INIC_MSG_STA_SCAN_DONE = 29,
};

#define INIC_F_REQ   0x0001
#define INIC_F_RSP   0x0002
#define INIC_F_ACK   0x0004
#define INIC_F_ERR   0x0008

struct inic_frame_hdr {
	inic_u32 magic;
	inic_u8  version;
	inic_u8  type;
	inic_u16 flags;
	inic_u32 seq;
	inic_u32 len;
	inic_u32 crc32;
} __packed;

struct inic_hello {
	inic_u8  name[16];
	inic_u32 proto_version;
	inic_u32 features;
} __packed;

#define INIC_FEAT_LOG      0x00000001
#define INIC_FEAT_MEM      0x00000002
#define INIC_FEAT_IMG_LOAD 0x00000004
#define INIC_FEAT_WIFI     0x00000008

struct inic_mem_req {
	inic_u32 addr;
	inic_u32 len;
} __packed;

/*
 * Second-stage image loading.
 *
 * The host streams an INICIMG1 image to the running firmware. The firmware
 * keeps the compressed image in its stage buffer, validates the header on
 * IMG_END, unpacks the payload to load_addr inside adapter RAM and jumps to
 * entry.
 *
 * Status fields are negative error codes (0 = success).
 */
#define INIC_IMG_STAGE_MAX (128u * 1024u)
#define INIC_IMG_LOAD_MIN  0x80200000u
#define INIC_IMG_LOAD_MAX  0x80800000u

struct inic_img_start {
	inic_u32 total_len;
} __packed;

struct inic_img_start_rsp {
	inic_u32 total_len;
	inic_u32 max_len;
	inic_s32 status;
} __packed;

struct inic_img_chunk {
	inic_u32 offset;
	inic_u32 len;
} __packed;

struct inic_img_ack {
	inic_u32 offset;
	inic_u32 len;
	inic_s32 status;
} __packed;

struct inic_img_result {
	inic_s32 status;
	inic_u32 entry;
	inic_u32 load_addr;
	inic_u32 raw_size;
	inic_u32 raw_crc32;
} __packed;

/*
 * Wi-Fi hardware information reported by the firmware.
 *
 * chipset/revision come from MAC_CSR0, mac_sys_ctrl is the raw MAC_SYS_CTRL
 * register and mac is the factory MAC address stored in EEPROM.
 * bbp_version/rfcsr0/rfcsr1 are values read back after WIFI_INIT,
 * rf_type is the RF chip type (0x3853 = RF3853 on RT3883) and
 * init_status is the result of the last WIFI_INIT (0 = success).
 */
#define INIC_WIFI_EEPROM_SIZE 512u
#define INIC_WIFI_RF_RT3883   0x3853u
#define INIC_WIFI_RF_RT5392   0x5392u

struct inic_wifi_info {
	inic_u32 chipset;
	inic_u32 revision;
	inic_u32 mac_csr0;
	inic_u32 mac_sys_ctrl;
	inic_u8  mac[8];
	inic_u32 eeprom_loaded;
	inic_u32 bbp_version;
	inic_u32 rf_type;
	inic_u32 rfcsr0;
	inic_u32 rfcsr1;
	inic_s32 init_status;
	inic_u32 mac_status;
	inic_u32 channel;
	inic_u32 rfcsr8;
	inic_u32 rfcsr9;
	inic_u32 bbp66;
	inic_u32 rfcsr3;
	inic_u32 rfcsr6;
	inic_u32 rfcsr17;
	inic_u32 rfcsr33;
	inic_u32 rfcsr36;
	inic_u32 rfcsr57;
	inic_u32 bbp3;
	inic_u32 bbp4;
	inic_u32 bbp49;
	inic_u32 bbp70;
	inic_u32 bbp105;
	inic_u32 tx_band_cfg;
	inic_u32 tx_pin_cfg;
};

/* inic_wifi_tx_req.flags */
#define INIC_WIFI_TXF_ACK 0x00000001u /* expect an ACK from the receiver */
#define INIC_WIFI_TXF_TS  0x00000002u /* hardware inserts the TSF timestamp */

struct inic_wifi_tx_req {
	inic_u32 rate;
	inic_u32 flags;
} __packed;

struct inic_wifi_tx_rsp {
	inic_s32 status;
	inic_u32 dtx;
	inic_u32 tx_fifo;
} __packed;

struct inic_wifi_rx_rsp {
	inic_s32 status;
	inic_u32 len;
	inic_u32 rxwi0;
	inic_u32 rxwi1;
	inic_u32 rxwi2;
	inic_u32 rxwi3;
	inic_u32 rxwi4;
} __packed;

struct inic_wifi_channel_req {
	inic_u32 channel;
} __packed;

struct inic_wifi_channel_rsp {
	inic_s32 status;
	inic_u32 channel;
	inic_u32 rfcsr8;
	inic_u32 rfcsr9;
	inic_u32 rfcsr1;
	inic_u32 bbp66;
	inic_u32 rfcsr3;
	inic_u32 rfcsr6;
	inic_u32 rfcsr17;
	inic_u32 rfcsr33;
	inic_u32 rfcsr36;
	inic_u32 rfcsr57;
	inic_u32 bbp3;
	inic_u32 bbp4;
	inic_u32 bbp49;
	inic_u32 bbp70;
	inic_u32 bbp105;
	inic_u32 tx_band_cfg;
	inic_u32 tx_pin_cfg;
	inic_u32 mac_sys_ctrl;
} __packed;

/*
 * Access point (802.11b/g/a rates, optional HT40 with HT IEs), open,
 * WPA2-PSK or WPA3-Personal (SAE, PMF required) with CCMP when AP_START
 * carries a passphrase; INIC_AP_F_WPA3 selects WPA3.
 * INIC_AP_F_HT40 enables 40 MHz with the secondary channel 4 above the
 * primary channel; INIC_AP_F_HT40_MINUS puts it 4 below (2.4 GHz only
 * for the minus case, channel 1..13; 5 GHz channels must have the pair
 * channel 4 away in the channel table).
 *
 * Two radios can run an AP at the same time: radio 0 is the RT3883 5 GHz
 * radio, radio 1 is the RT5392L 2.4 GHz radio. Each AP_* request names the
 * radio; INIC_AP_RADIO_AUTO picks it by channel for AP_START (1..14 -> radio 1)
 * and uses the AP started last for the other messages.
 *
 * AP_START   req: struct inic_ap_start_req   rsp: struct inic_ap_start_rsp
 * AP_STOP    req: u32 radio (empty = all)    rsp: empty (ERR flag on failure)
 * AP_STATUS  req: u32 radio (empty = auto)   rsp: struct inic_ap_status_hdr
 *                                                 followed by nsta entries of
 *                                                 struct inic_ap_sta_info
 * AP_DATA    req: u32 radio + Ethernet frame to send to the air;
 *            rsp: s32 status
 *            (adapter -> host: unsolicited RSP frame, seq 0, payload is
 *            u32 radio + the Ethernet frame received from a station)
 *
 * Ethernet frames are limited by INIC_MAX_PAYLOAD (1536 bytes); AP_DATA
 * carries u32 radio + frame, so frames up to 1532 bytes fit, enough for a
 * 1500-byte IP MTU (1514-byte Ethernet frame).
 */
#define INIC_AP_MAX_SSID    32u
#define INIC_AP_MAX_STA     16u
#define INIC_AP_PASS_MAX    63u /* WPA2 passphrase: 8..63 bytes */
#define INIC_AP_F_HIDDEN    0x00000001u /* empty SSID in beacons */
#define INIC_AP_F_WPA3      0x00000002u /* WPA3-Personal (SAE + PMF), needs pass */
#define INIC_AP_F_HT40      0x00000004u /* 40 MHz, secondary channel above */
#define INIC_AP_F_HT40_MINUS 0x00000008u /* 40 MHz, secondary channel below */
#define INIC_AP_F_PMK       0x00000010u /* pass[0..31] carries the 32-byte PMK */
#define INIC_AP_HT40_MASK   (INIC_AP_F_HT40 | INIC_AP_F_HT40_MINUS)

/* Channel width values for WIFI_CHANNEL and the radio hooks. */
#define INIC_WIFI_WIDTH_20       0u
#define INIC_WIFI_WIDTH_40_ABOVE 1u
#define INIC_WIFI_WIDTH_40_BELOW 2u
#define INIC_AP_DATA_MAX    (INIC_MAX_PAYLOAD - 4u)
#define INIC_AP_RADIO0      0u
#define INIC_AP_RADIO1      1u
#define INIC_AP_RADIO_AUTO  0xffffffffu

struct inic_ap_start_req {
	inic_u32 channel;
	inic_u32 beacon_int; /* in TU (1024 us); 0 selects the default of 100 */
	inic_u32 flags;
	inic_u32 ssid_len;
	inic_u8  ssid[INIC_AP_MAX_SSID];
	inic_u32 radio;      /* INIC_AP_RADIO_AUTO selects by channel */
	/* Optional WPA2-PSK extension; requests without it are open. */
	inic_u32 pass_len;   /* 0 = open network, else 8..63 */
	inic_u8  pass[64];
	/* Optional group key rekey period in seconds; 0 = default (3600). */
	inic_u32 rekey_sec;
} __packed;

struct inic_ap_start_rsp {
	inic_s32 status;
	inic_u32 channel;
	inic_u8  bssid[8];
	inic_u32 beacon_int;
} __packed;

#define INIC_AP_STA_AUTH   1u
#define INIC_AP_STA_ASSOC  2u

/* wpa_state in inic_ap_status_hdr (per AP) and per station inside ap.c. */
#define INIC_AP_WPA_OFF      0u
#define INIC_AP_WPA_WAIT_M2  1u /* message 1 sent, waiting for 2 */
#define INIC_AP_WPA_WAIT_M4  2u /* message 3 sent, waiting for 4 */
#define INIC_AP_WPA_READY    3u /* PTK/GTK installed, data encrypted */

struct inic_ap_sta_info {
	inic_u8  mac[6];
	inic_u16 aid;
	inic_u32 state;
	inic_u32 rx_frames;
	inic_u32 tx_frames;
} __packed;

/*
 * Station (client) mode on the channel given by the host: an open network,
 * or WPA2-PSK with CCMP when STA_START carries a passphrase.
 *
 * STA_START  req: struct inic_sta_start_req   rsp: struct inic_sta_start_rsp
 * STA_STOP   req: u32 radio (empty = all)    rsp: empty
 * STA_STATUS req: u32 radio (empty = auto)   rsp: struct inic_sta_status_hdr
 * STA_DATA   req: u32 radio + Ethernet frame; rsp: s32 status
 *            (adapter -> host: unsolicited RSP frame, seq 0, payload is
 *            u32 radio + Ethernet frame received from the AP)
 *
 * The station shares a radio with the AP: starting one stops the other.
 */
#define INIC_STA_STATE_SCAN      1u /* probe sent, waiting for beacon */
#define INIC_STA_STATE_AUTH      2u /* auth sent, waiting for response */
#define INIC_STA_STATE_ASSOC     3u /* assoc request sent */
#define INIC_STA_STATE_CONNECTED 4u /* data path usable */
#define INIC_STA_STATE_WPA       5u /* associated, WPA2 4-way handshake */

#define INIC_STA_PASS_MAX        63u /* WPA2 passphrase: 8..63 bytes */
#define INIC_STA_F_PMK           0x00000001u /* pass[0..31] carries the PMK */

/*
 * Scan on one radio (STA_SCAN / STA_SCAN_STOP). The firmware tunes through
 * the channel list, sends probe requests (wildcard or the requested SSID)
 * and reports every received beacon/probe response as an unsolicited
 * STA_SCAN_RESULT RSP frame (seq 0, payload = u32 radio + u32 channel +
 * 802.11 frame). It finishes with an unsolicited STA_SCAN_DONE frame
 * (payload = u32 radio + s32 status; 0 = complete, <0 = aborted/error).
 * Scanning needs an idle radio (no AP or STA running) and 20 MHz channels.
 */
#define INIC_SCAN_MAX_CH        32u
#define INIC_SCAN_DWELL_DEFAULT_US 110000u
#define INIC_SCAN_DWELL_MIN_MS  20u
#define INIC_SCAN_DWELL_MAX_MS  500u

struct inic_scan_start_req {
	inic_u32 radio;      /* 0 or 1 (no auto) */
	inic_u32 dwell_ms;   /* 0 = default (110 ms) */
	inic_u32 ssid_len;   /* 0 = wildcard probe */
	inic_u32 n_channels;
	inic_u8  ssid[INIC_AP_MAX_SSID];
	inic_u8  channels[INIC_SCAN_MAX_CH];
} __packed;

struct inic_scan_start_rsp {
	inic_s32 status;
} __packed;

/* wpa_state in inic_sta_status_hdr */
#define INIC_STA_WPA_OFF         0u /* open network */
#define INIC_STA_WPA_WAIT_M1     1u /* waiting for EAPOL-Key message 1 */
#define INIC_STA_WPA_WAIT_M3     2u /* message 2 sent, waiting for 3 */
#define INIC_STA_WPA_READY       3u /* PTK/GTK installed, data encrypted */

/* dhcp_state in inic_sta_status_hdr */
#define INIC_STA_DHCP_OFF         0u
#define INIC_STA_DHCP_SELECT      1u /* DHCPDISCOVER sent */
#define INIC_STA_DHCP_REQUEST     2u /* DHCPREQUEST sent */
#define INIC_STA_DHCP_BOUND       3u /* lease installed */
#define INIC_STA_DHCP_RENEW       4u /* lease renew/rebind started */

struct inic_sta_start_req {
	inic_u32 channel;
	inic_u32 ssid_len;
	inic_u8  ssid[INIC_AP_MAX_SSID];
	inic_u32 radio; /* INIC_AP_RADIO_AUTO selects by channel */
	/* Optional WPA2-PSK extension; requests without it are open. */
	inic_u32 pass_len; /* 0 = open network, else 8..63 */
	inic_u8  pass[64];
	/* Optional flags (appended; older hosts omit them). */
	inic_u32 flags; /* INIC_STA_F_* */
} __packed;

struct inic_sta_start_rsp {
	inic_s32 status;
	inic_u32 channel;
	inic_u8  bssid[8];
} __packed;

struct inic_sta_status_hdr {
	inic_u32 running;
	inic_u32 channel;
	inic_u8  bssid[8];
	inic_u32 state;
	inic_u32 rx_mgmt;
	inic_u32 rx_data;
	inic_u32 tx_data;
	inic_u32 dropped;
	inic_u32 wpa;       /* 1 when a passphrase was given */
	inic_u32 wpa_state; /* INIC_STA_WPA_* */
	inic_u32 eapol_tx;
	inic_u32 eapol_rx;
	inic_u32 last_status; /* last assoc response status */
	inic_u32 last_reason; /* subtype<<24 | deauth reason */
	inic_u32 dhcp_state;  /* INIC_STA_DHCP_* */
	inic_u8  ip[4];
	inic_u8  mask[4];
	inic_u8  gw[4];
	inic_u8  dns[4];
	inic_u32 dhcp_tx;
	inic_u32 dhcp_rx;
	inic_u32 dhcp_lease;  /* seconds */
} __packed;

struct inic_ap_status_hdr {
	inic_u32 running;
	inic_u32 channel;
	inic_u8  bssid[8];
	inic_u32 beacon_int;
	inic_u32 nsta;
	inic_u32 rx_mgmt;
	inic_u32 rx_data;
	inic_u32 tx_data;
	inic_u32 dropped;
	inic_u32 wpa;       /* 1 when a passphrase was given */
	inic_u32 eapol_tx;
	inic_u32 eapol_rx;
} __packed;

static inline inic_u16 inic_get_le16(const inic_u8 *p)
{
	return (inic_u16)p[0] | ((inic_u16)p[1] << 8);
}

static inline inic_u32 inic_get_le32(const inic_u8 *p)
{
	return (inic_u32)p[0] | ((inic_u32)p[1] << 8) |
	       ((inic_u32)p[2] << 16) | ((inic_u32)p[3] << 24);
}

static inline void inic_put_le16(inic_u8 *p, inic_u16 v)
{
	p[0] = (inic_u8)v;
	p[1] = (inic_u8)(v >> 8);
}

static inline void inic_put_le32(inic_u8 *p, inic_u32 v)
{
	p[0] = (inic_u8)v;
	p[1] = (inic_u8)(v >> 8);
	p[2] = (inic_u8)(v >> 16);
	p[3] = (inic_u8)(v >> 24);
}

static inline inic_u32 inic_crc32_update(inic_u32 crc, const inic_u8 *data, inic_u32 len)
{
	inic_u32 i, j;

	for (i = 0; i < len; i++) {
		crc ^= data[i];
		for (j = 0; j < 8; j++)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return crc;
}

static inline inic_u32 inic_crc32(const inic_u8 *data, inic_u32 len)
{
	return inic_crc32_update(0xFFFFFFFFu, data, len) ^ 0xFFFFFFFFu;
}

#endif
