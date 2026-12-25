/* SPDX-License-Identifier: GPL-2.0 */
#include "scan.h"
#include "util.h"

#define SC_MGMT_HDR_LEN 24u
#define SC_PROBE_REQ    4
#define SC_PROBE_RESP   5
#define SC_BEACON       8

#define EID_SSID        0
#define EID_RATES       1
#define EID_EXT_RATES   50

static const inic_u8 sc_rates_bg[] = { 0x82, 0x84, 0x8b, 0x96,
				       0x0c, 0x12, 0x18, 0x24 };
static const inic_u8 sc_rates_bg_ext[] = { 0x30, 0x48, 0x60, 0x6c };
static const inic_u8 sc_rates_a[] = { 0x8c, 0x12, 0x98, 0x24,
				      0xb0, 0x48, 0x60, 0x6c };
static const inic_u8 sc_bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static inic_u8 sc_frame[128];

static inic_u8 *sc_put_ie(inic_u8 *p, inic_u8 id, const inic_u8 *d,
			  inic_u8 len)
{
	*p++ = id;
	*p++ = len;
	if (len)
		inic_memcpy(p, d, len);
	return p + len;
}

static void sc_send_probe(struct inic_scan *sc)
{
	inic_u8 *p = sc_frame;
	inic_u32 rate;

	p[0] = (inic_u8)(SC_PROBE_REQ << 4);
	p[1] = 0;
	p[2] = 0;
	p[3] = 0;
	inic_memcpy(p + 4, sc_bcast, 6);
	inic_memcpy(p + 10, sc->mac, 6);
	inic_memcpy(p + 16, sc_bcast, 6);
	sc->seq = (inic_u16)((sc->seq + 1) & 0x0fff);
	inic_put_le16(p + 22, (inic_u16)(sc->seq << 4));
	p += SC_MGMT_HDR_LEN;

	p = sc_put_ie(p, EID_SSID, sc->ssid_len ? sc->ssid :
		      (const inic_u8 *)0, sc->ssid_len);
	if (sc->band5) {
		p = sc_put_ie(p, EID_RATES, sc_rates_a, sizeof(sc_rates_a));
		rate = INIC_SCAN_TX_RATE_OFDM_6M;
	} else {
		p = sc_put_ie(p, EID_RATES, sc_rates_bg, sizeof(sc_rates_bg));
		p = sc_put_ie(p, EID_EXT_RATES, sc_rates_bg_ext,
			      sizeof(sc_rates_bg_ext));
		rate = INIC_SCAN_TX_RATE_CCK_1M;
	}
	if (sc->ops.tx)
		sc->ops.tx(sc_frame, (inic_u32)(p - sc_frame), rate, 0);
}

static void sc_finish(struct inic_scan *sc, inic_s32 status)
{
	if (!sc->running)
		return;
	sc->running = 0;
	if (sc->ops.done)
		sc->ops.done(status);
}

static int sc_go_channel(struct inic_scan *sc, inic_u32 idx, inic_u32 now_us)
{
	sc->idx = idx;
	sc->channel = sc->channels[idx];
	sc->band5 = sc->channel > 14 ? 1 : 0;
	sc->last_us = now_us;
	sc->last_probe_us = now_us;
	if (sc->ops.set_channel && sc->ops.set_channel((int)sc->channel))
		return -3;
	sc_send_probe(sc);
	return 0;
}

void inic_scan_init(struct inic_scan *sc, const struct inic_scan_ops *ops,
		    const inic_u8 mac[6])
{
	inic_memset(sc, 0, sizeof(*sc));
	if (ops)
		inic_memcpy(&sc->ops, ops, sizeof(sc->ops));
	if (mac)
		inic_memcpy(sc->mac, mac, 6);
}

int inic_scan_start(struct inic_scan *sc, const inic_u8 *channels,
		    inic_u32 n_channels, inic_u32 dwell_ms,
		    const inic_u8 *ssid, inic_u32 ssid_len, inic_u32 now_us)
{
	inic_u32 i;

	if (!channels)
		return -2;
	if (n_channels == 0)
		return -2;
	if (n_channels > INIC_SCAN_MAX_CH)
		return -2;
	if (ssid_len > INIC_AP_MAX_SSID)
		return -2;
	if (ssid_len && !ssid)
		return -2;
	if (dwell_ms == 0) {
		sc->dwell_us = INIC_SCAN_DWELL_DEFAULT_US;
	} else {
		if (dwell_ms < INIC_SCAN_DWELL_MIN_MS)
			dwell_ms = INIC_SCAN_DWELL_MIN_MS;
		if (dwell_ms > INIC_SCAN_DWELL_MAX_MS)
			dwell_ms = INIC_SCAN_DWELL_MAX_MS;
		sc->dwell_us = dwell_ms * 1000u;
	}
	sc->n_channels = n_channels;
	for (i = 0; i < n_channels; i++)
		sc->channels[i] = channels[i];
	sc->ssid_len = (inic_u8)ssid_len;
	if (ssid_len)
		inic_memcpy(sc->ssid, ssid, ssid_len);
	sc->seq = 0;
	sc->start_us = now_us;
	sc->running = 1;
	if (sc_go_channel(sc, 0, now_us)) {
		sc->running = 0;
		return -3;
	}
	return 0;
}

void inic_scan_tick(struct inic_scan *sc, inic_u32 now_us)
{
	if (!sc->running)
		return;
	if ((inic_u32)(now_us - sc->last_us) >= sc->dwell_us) {
		if (sc->idx + 1 >= sc->n_channels) {
			sc_finish(sc, 0);
			return;
		}
		if (sc_go_channel(sc, sc->idx + 1, now_us))
			sc_finish(sc, -3);
		return;
	}
	/* One repeat probe in the second half of the dwell time. */
	if ((inic_u32)(now_us - sc->last_probe_us) >= sc->dwell_us / 2u) {
		sc->last_probe_us = now_us;
		sc_send_probe(sc);
	}
}

void inic_scan_rx(struct inic_scan *sc, const inic_u8 *frame, inic_u32 len)
{
	inic_u8 type, sub;

	if (!sc->running || len < SC_MGMT_HDR_LEN)
		return;
	if (frame[0] & 0x03)
		return;
	type = (inic_u8)((frame[0] >> 2) & 0x03);
	if (type != 0)
		return;
	sub = (inic_u8)(frame[0] >> 4);
	if (sub != SC_BEACON && sub != SC_PROBE_RESP)
		return;
	/* Ignore group-addressed BSSIDs and malformed frames. */
	if (frame[16] & 1)
		return;
	if (sc->ops.result)
		sc->ops.result(sc->channel, frame, len);
}

void inic_scan_stop(struct inic_scan *sc, inic_s32 status)
{
	sc_finish(sc, status);
}
