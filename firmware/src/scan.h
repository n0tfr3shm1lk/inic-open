/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_SCAN_H
#define INIC_FW_SCAN_H

#include "inic_proto.h"

/*
 * Minimal active scan for one radio: hops the channel list, sends probe
 * requests and forwards every beacon/probe response to the host. It shares
 * the radio with the AP and STA layers, so it runs only while both are off.
 * Hardware access goes through struct inic_scan_ops and it is testable on a
 * host.
 */

#define INIC_SCAN_TX_RATE_CCK_1M  0u
#define INIC_SCAN_TX_RATE_OFDM_6M 4u

struct inic_scan_ops {
	/* Tune the radio to a 20 MHz channel; returns 0 on success. */
	int (*set_channel)(int channel);
	/* Send a raw 802.11 frame; returns 0 on success. */
	int (*tx)(const inic_u8 *frame, inic_u32 len, inic_u32 rate,
		  inic_u32 flags);
	/* Deliver a beacon/probe response received on channel. */
	void (*result)(inic_u32 channel, const inic_u8 *frame, inic_u32 len);
	/* Scan finished (status 0) or was stopped/failed (status < 0). */
	void (*done)(inic_s32 status);
};

struct inic_scan {
	struct inic_scan_ops ops;
	inic_u8 mac[6];
	inic_u8 running;
	inic_u8 band5;
	inic_u8 ssid_len;
	inic_u8 ssid[INIC_AP_MAX_SSID];
	inic_u8 channels[INIC_SCAN_MAX_CH];
	inic_u32 n_channels;
	inic_u32 idx;
	inic_u32 channel;
	inic_u32 dwell_us;
	inic_u32 start_us;
	inic_u32 last_us;
	inic_u32 last_probe_us;
	inic_u16 seq;
};

void inic_scan_init(struct inic_scan *sc, const struct inic_scan_ops *ops,
		    const inic_u8 mac[6]);

/*
 * Start a scan with at most INIC_SCAN_MAX_CH channels. dwell_ms 0 selects
 * INIC_SCAN_DWELL_DEFAULT_US/1000; the value is clamped to the protocol
 * limits. Returns 0, -2 for a bad parameter or -3 if the radio rejected the
 * first channel.
 */
int inic_scan_start(struct inic_scan *sc, const inic_u8 *channels,
		    inic_u32 n_channels, inic_u32 dwell_ms,
		    const inic_u8 *ssid, inic_u32 ssid_len, inic_u32 now_us);

/* Advance the scan; called from the main loop with monotonic microseconds. */
void inic_scan_tick(struct inic_scan *sc, inic_u32 now_us);

/* Feed one received 802.11 frame (without FCS) into the scan. */
void inic_scan_rx(struct inic_scan *sc, const inic_u8 *frame, inic_u32 len);

/* Stop a running scan and report status through ops.done(). */
void inic_scan_stop(struct inic_scan *sc, inic_s32 status);

#endif
