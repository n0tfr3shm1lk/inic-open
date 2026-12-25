/*
 * cfg80211 glue for the iNIC firmware.  Included at the end of inic_dbg.c
 * so it can reuse the transport/request helpers.
 */
#include <net/cfg80211.h>
#include <linux/ieee80211.h>
#include <linux/nl80211.h>
#include <linux/etherdevice.h>
#include <linux/ktime.h>

#define INIC_CFG_MAX_STA 16u
#define INIC_CFG_SSID_MAX 32u

struct inic_phy;

struct inic_wdev {
	struct wireless_dev wdev;
	struct inic_phy *phy;
};

struct inic_phy {
	struct wiphy *wiphy;
	int radio;
	struct net_device *dev;
	bool radio_ready;
	bool ap_running;
	u32 ap_channel;
	u32 ap_width;
	u32 ap_center1;
	bool sta_connecting;
	bool sta_connected;
	unsigned long connect_deadline;
	u32 sta_channel;
	u8 sta_bssid[ETH_ALEN];
	struct cfg80211_scan_request *scan_req;
	s32 scan_status;
	spinlock_t scan_lock;
	struct delayed_work poll_work;
	struct work_struct scan_work;
	struct sk_buff_head txq;
	struct work_struct tx_work;
	u8 ap_stas[INIC_CFG_MAX_STA][ETH_ALEN];
	u32 ap_nsta;
	u8 connect_req_ie[256];
	size_t connect_req_ie_len;
};

static struct inic_phy *g_phys[2];

/* ---- channel / band tables ------------------------------------------- */

#define INIC_CHAN(_band, _freq, _ch) \
	{ .band = (_band), .center_freq = (_freq), .hw_value = (_ch), \
	  .max_power = 20 }

static struct ieee80211_channel inic_chan_2g[] = {
	INIC_CHAN(NL80211_BAND_2GHZ, 2412, 1),
	INIC_CHAN(NL80211_BAND_2GHZ, 2417, 2),
	INIC_CHAN(NL80211_BAND_2GHZ, 2422, 3),
	INIC_CHAN(NL80211_BAND_2GHZ, 2427, 4),
	INIC_CHAN(NL80211_BAND_2GHZ, 2432, 5),
	INIC_CHAN(NL80211_BAND_2GHZ, 2437, 6),
	INIC_CHAN(NL80211_BAND_2GHZ, 2442, 7),
	INIC_CHAN(NL80211_BAND_2GHZ, 2447, 8),
	INIC_CHAN(NL80211_BAND_2GHZ, 2452, 9),
	INIC_CHAN(NL80211_BAND_2GHZ, 2457, 10),
	INIC_CHAN(NL80211_BAND_2GHZ, 2462, 11),
	INIC_CHAN(NL80211_BAND_2GHZ, 2467, 12),
	INIC_CHAN(NL80211_BAND_2GHZ, 2472, 13),
};

static struct ieee80211_channel inic_chan_5g[] = {
	INIC_CHAN(NL80211_BAND_5GHZ, 5180, 36),
	INIC_CHAN(NL80211_BAND_5GHZ, 5200, 40),
	INIC_CHAN(NL80211_BAND_5GHZ, 5220, 44),
	INIC_CHAN(NL80211_BAND_5GHZ, 5240, 48),
	INIC_CHAN(NL80211_BAND_5GHZ, 5745, 149),
	INIC_CHAN(NL80211_BAND_5GHZ, 5765, 153),
	INIC_CHAN(NL80211_BAND_5GHZ, 5785, 157),
	INIC_CHAN(NL80211_BAND_5GHZ, 5805, 161),
	INIC_CHAN(NL80211_BAND_5GHZ, 5825, 165),
};

static struct ieee80211_rate inic_rates_2g[] = {
	{ .bitrate = 10, .hw_value = 1 },
	{ .bitrate = 20, .hw_value = 2 },
	{ .bitrate = 55, .hw_value = 3 },
	{ .bitrate = 110, .hw_value = 4 },
	{ .bitrate = 60, .hw_value = 5 },
	{ .bitrate = 90, .hw_value = 6 },
	{ .bitrate = 120, .hw_value = 7 },
	{ .bitrate = 180, .hw_value = 8 },
	{ .bitrate = 240, .hw_value = 9 },
	{ .bitrate = 360, .hw_value = 10 },
	{ .bitrate = 480, .hw_value = 11 },
	{ .bitrate = 540, .hw_value = 12 },
};

static struct ieee80211_rate inic_rates_5g[] = {
	{ .bitrate = 60, .hw_value = 5 },
	{ .bitrate = 90, .hw_value = 6 },
	{ .bitrate = 120, .hw_value = 7 },
	{ .bitrate = 180, .hw_value = 8 },
	{ .bitrate = 240, .hw_value = 9 },
	{ .bitrate = 360, .hw_value = 10 },
	{ .bitrate = 480, .hw_value = 11 },
	{ .bitrate = 540, .hw_value = 12 },
};

static struct ieee80211_supported_band inic_band_2g;
static struct ieee80211_supported_band inic_band_5g;

static const u32 inic_cipher_suites[] = {
	WLAN_CIPHER_SUITE_CCMP,
	WLAN_CIPHER_SUITE_AES_CMAC,
	WLAN_CIPHER_SUITE_BIP_CMAC_256,
};

static const u32 inic_akm_suites[] = {
	WLAN_AKM_SUITE_PSK,
	WLAN_AKM_SUITE_SAE,
};

/* ---- small helpers --------------------------------------------------- */

static int inic_cfg_read_file(const char *path, u8 *buf, size_t len)
{
	struct file *f;
	loff_t pos = 0;
	ssize_t n;

	if (!path || !path[0])
		return -ENOENT;
	f = filp_open(path, O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);
	n = kernel_read(f, buf, len, &pos);
	filp_close(f, NULL);
	if (n < 0)
		return (int)n;
	return (int)n;
}

static int inic_cfg_read_mac(const char *path, u8 mac[ETH_ALEN])
{
	u8 buf[10];
	int n;

	n = inic_cfg_read_file(path, buf, sizeof(buf));
	if (n < 10)
		return -ENOENT;
	memcpy(mac, buf + 4, ETH_ALEN);
	if (!is_valid_ether_addr(mac))
		return -EINVAL;
	return 0;
}

static int inic_cfg_upload_eeprom2(void)
{
	u8 buf[4 + 512];
	int n, rc;
	u32 rsp_len = 0;
	u16 flags = 0;

	n = inic_cfg_read_file(eeprom2, buf + 4, 512);
	if (n < 512)
		return n < 0 ? n : -EINVAL;
	put_unaligned_le32(1, buf);
	rc = inic_request(INIC_MSG_EEPROM, buf, sizeof(buf), NULL, &rsp_len,
			  &flags, 1000);
	if (rc)
		return rc;
	return (flags & INIC_F_ERR) ? -EIO : 0;
}

static int inic_cfg_upload_mcu2(void)
{
	u8 *buf, *mcu;
	int n, off, rc;
	u32 rsp_len;
	u16 flags;

	mcu = kmalloc(8192, GFP_KERNEL);
	buf = kmalloc(INIC_MAX_PAYLOAD, GFP_KERNEL);
	if (!mcu || !buf) {
		kfree(mcu);
		kfree(buf);
		return -ENOMEM;
	}
	n = inic_cfg_read_file(mcu2, mcu, 8192);
	if (n != 8192) {
		rc = n < 0 ? n : -EINVAL;
		goto out;
	}
	for (off = 0; off < n; off += INIC_MAX_PAYLOAD - 4) {
		u32 chunk = min_t(u32, n - off, INIC_MAX_PAYLOAD - 4);

		put_unaligned_le32(off, buf);
		memcpy(buf + 4, mcu + off, chunk);
		rsp_len = 0;
		flags = 0;
		rc = inic_request(INIC_MSG_FW53, buf, 4 + chunk, NULL,
				  &rsp_len, &flags, 1000);
		if (rc)
			goto out;
		if (flags & INIC_F_ERR) {
			rc = -EIO;
			goto out;
		}
	}
	rc = 0;
out:
	kfree(mcu);
	kfree(buf);
	return rc;
}

static int inic_cfg_radio_init(int radio)
{
	struct inic_phy *phy = g_phys[radio];
	u8 req[4], rsp[512];
	u32 rsp_len = 0;
	u16 flags = 0;
	int rc;

	if (!phy)
		return -ENODEV;
	put_unaligned_le32(radio, req);
	rc = inic_request(INIC_MSG_WIFI_INIT, req, sizeof(req), rsp, &rsp_len,
			  &flags, 20000);
	if (rc)
		return rc;
	if (flags & INIC_F_ERR)
		pr_err("%s: WIFI_INIT radio %d ERR flag, rsp_len=%u status=%d\n",
		       DRV_NAME, radio, rsp_len,
		       rsp_len >= 4 ? (s32)get_unaligned_le32(rsp) : -9999);
	if (flags & INIC_F_ERR)
		return -EIO;
	if (rsp_len >= offsetof(struct inic_wifi_info, init_status) + 4) {
		s32 init_status = (s32)get_unaligned_le32(rsp +
				offsetof(struct inic_wifi_info, init_status));

		if (init_status) {
			pr_err("%s: WIFI_INIT radio %d init_status=%d rsp_len=%u\n",
			       DRV_NAME, radio, init_status, rsp_len);
			return -EIO;
		}
	}
	phy->radio_ready = true;
	return 0;
}

/* ---- data path ------------------------------------------------------- */

static int inic_cfg_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int inic_cfg_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	return 0;
}

static netdev_tx_t inic_cfg_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct inic_wdev *iw = netdev_priv(dev);
	struct inic_phy *phy = iw->phy;

	if (!phy || (!phy->ap_running && !phy->sta_connecting &&
		     !phy->sta_connected)) {
		dev_kfree_skb(skb);
		dev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}
	if (skb->len < ETH_HLEN || skb->len > INIC_AP_DATA_MAX) {
		dev_kfree_skb(skb);
		dev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}
	skb_queue_tail(&phy->txq, skb);
	schedule_work(&phy->tx_work);
	return NETDEV_TX_OK;
}

static void inic_cfg_tx_work(struct work_struct *work)
{
	struct inic_phy *phy = container_of(work, struct inic_phy, tx_work);
	struct sk_buff *skb;
	u8 *buf;

	buf = kmalloc(INIC_MAX_PAYLOAD, GFP_KERNEL);
	if (!buf) {
		while ((skb = skb_dequeue(&phy->txq)) != NULL)
			dev_kfree_skb(skb);
		return;
	}
	while ((skb = skb_dequeue(&phy->txq)) != NULL) {
		struct net_device *dev = phy->dev;
		u32 type;
		int len, rc;

		if (!dev || skb->len + 4 > INIC_MAX_PAYLOAD ||
		    (!phy->ap_running && !phy->sta_connecting &&
		     !phy->sta_connected)) {
			if (dev)
				dev->stats.tx_dropped++;
			dev_kfree_skb(skb);
			continue;
		}
		type = phy->ap_running ? INIC_MSG_AP_DATA : INIC_MSG_STA_DATA;
		put_unaligned_le32(phy->radio, buf);
		memcpy(buf + 4, skb->data, skb->len);
		len = skb->len + 4;
		rc = inic_send_msg(type, INIC_F_REQ, 0, buf, len);
		if (rc == 0) {
			dev->stats.tx_packets++;
			dev->stats.tx_bytes += skb->len;
		} else {
			dev->stats.tx_dropped++;
		}
		dev_kfree_skb(skb);
	}
	kfree(buf);
}

static void inic_cfg_deliver_rx(u32 radio, const u8 *eth, u32 len)
{
	struct inic_phy *phy;
	struct net_device *dev;
	struct sk_buff *skb;

	if (radio > 1)
		return;
	phy = g_phys[radio];
	if (!phy || !phy->dev)
		return;
	dev = phy->dev;
	if (!netif_running(dev) || len < ETH_HLEN || len > 2048)
		return;
	skb = dev_alloc_skb(len);
	if (!skb)
		return;
	skb_put_data(skb, eth, len);
	skb->dev = dev;
	skb->protocol = eth_type_trans(skb, dev);
	dev->stats.rx_packets++;
	dev->stats.rx_bytes += len;
	netif_rx(skb);
}

/* ---- scan ------------------------------------------------------------ */

static void inic_cfg_scan_inform(int radio, u32 ch, const u8 *frame, u32 len)
{
	struct inic_phy *phy = g_phys[radio];
	struct ieee80211_channel *chan;
	struct cfg80211_inform_bss data = {};
	struct cfg80211_bss *bss;
	int freq;

	if (!phy || !phy->scan_req || len < 24)
		return;
	freq = ieee80211_channel_to_frequency(ch,
			phy->radio == 0 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ);
	if (!freq)
		return;
	chan = ieee80211_get_channel(phy->wiphy, freq);
	if (!chan)
		return;
	data.chan = chan;
	data.signal = -45;
	data.boottime_ns = ktime_to_ns(ktime_get_boottime());
	bss = cfg80211_inform_bss_frame_data(phy->wiphy, &data,
					     (struct ieee80211_mgmt *)frame,
					     len, GFP_ATOMIC);
	if (!IS_ERR_OR_NULL(bss))
		cfg80211_put_bss(phy->wiphy, bss);
}

static void inic_cfg_rx_msg(u8 type, const u8 *p, u32 plen, u16 flags, u32 seq)
{
	u32 radio, ch;
	s32 status;

	if (!(flags & INIC_F_RSP) || seq != 0)
		return;
	if (type == INIC_MSG_STA_SCAN_RESULT) {
		if (plen < 8 + 24)
			return;
		radio = get_unaligned_le32(p);
		ch = get_unaligned_le32(p + 4);
		if (radio <= 1)
			inic_cfg_scan_inform(radio, ch, p + 8, plen - 8);
	} else if (type == INIC_MSG_STA_SCAN_DONE) {
		struct inic_phy *phy;

		if (plen < 8)
			return;
		radio = get_unaligned_le32(p);
		status = (s32)get_unaligned_le32(p + 4);
		if (radio > 1 || !g_phys[radio])
			return;
		phy = g_phys[radio];
		spin_lock_bh(&phy->scan_lock);
		phy->scan_status = status;
		spin_unlock_bh(&phy->scan_lock);
		schedule_work(&phy->scan_work);
	} else if (type == INIC_MSG_AP_DATA || type == INIC_MSG_STA_DATA) {
		if (plen < 4 + ETH_HLEN)
			return;
		radio = get_unaligned_le32(p);
		inic_cfg_deliver_rx(radio, p + 4, plen - 4);
	}
}

static void inic_cfg_scan_work(struct work_struct *work)
{
	struct inic_phy *phy = container_of(work, struct inic_phy, scan_work);
	struct cfg80211_scan_request *req;
	struct cfg80211_scan_info info = {};
	unsigned long flags;
	s32 status;

	spin_lock_irqsave(&phy->scan_lock, flags);
	req = phy->scan_req;
	status = phy->scan_status;
	phy->scan_req = NULL;
	spin_unlock_irqrestore(&phy->scan_lock, flags);
	if (!req)
		return;
	info.aborted = status != 0;
	cfg80211_scan_done(req, &info);
}

static int inic_cfg_scan(struct wiphy *wiphy, struct cfg80211_scan_request *req)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u8 buf[sizeof(struct inic_scan_start_req)], rsp[512];
	u8 ssid[INIC_CFG_SSID_MAX], channels[INIC_SCAN_MAX_CH];
	u32 rsp_len = 0, slen = 0;
	u16 flags = 0;
	unsigned long irqflags;
	int i, nch = 0, rc;

	if (!phy->radio_ready)
		return -ENODEV;
	if (phy->ap_running || phy->sta_connecting || phy->sta_connected)
		return -EBUSY;
	spin_lock_irqsave(&phy->scan_lock, irqflags);
	if (phy->scan_req) {
		spin_unlock_irqrestore(&phy->scan_lock, irqflags);
		return -EBUSY;
	}
	phy->scan_req = req;
	phy->scan_status = 0;
	spin_unlock_irqrestore(&phy->scan_lock, irqflags);

	memset(buf, 0, sizeof(buf));
	if (req->n_ssids == 1 && req->ssids[0].ssid_len > 0 &&
	    req->ssids[0].ssid_len <= INIC_CFG_SSID_MAX) {
		slen = req->ssids[0].ssid_len;
		memcpy(ssid, req->ssids[0].ssid, slen);
	}
	for (i = 0; i < req->n_channels && nch < INIC_SCAN_MAX_CH; i++) {
		struct ieee80211_channel *chan = req->channels[i];
		u32 ch;

		if (!chan)
			continue;
		ch = chan->hw_value;
		if (phy->radio == 0 && ch <= 14)
			continue;
		if (phy->radio == 1 && ch > 14)
			continue;
		channels[nch++] = (u8)ch;
	}
	if (nch == 0) {
		spin_lock_irqsave(&phy->scan_lock, irqflags);
		phy->scan_req = NULL;
		spin_unlock_irqrestore(&phy->scan_lock, irqflags);
		return -EINVAL;
	}
	put_unaligned_le32(phy->radio, buf + 0);
	put_unaligned_le32(0, buf + 4);
	put_unaligned_le32(slen, buf + 8);
	put_unaligned_le32(nch, buf + 12);
	if (slen)
		memcpy(buf + 16, ssid, slen);
	memcpy(buf + 48, channels, nch);
	rc = inic_request(INIC_MSG_STA_SCAN, buf, sizeof(buf), rsp,
			  &rsp_len, &flags, 1500);
	if (rc || (flags & INIC_F_ERR) ||
	    (rsp_len >= 4 && (s32)get_unaligned_le32(rsp) != 0)) {
		spin_lock_irqsave(&phy->scan_lock, irqflags);
		phy->scan_req = NULL;
		spin_unlock_irqrestore(&phy->scan_lock, irqflags);
		return rc ? rc : -EIO;
	}
	return 0;
}

static void inic_cfg_abort_scan(struct wiphy *wiphy, struct wireless_dev *wdev)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u8 buf[4], rsp[512];
	u32 rsp_len = 0;
	u16 flags = 0;

	if (!phy->scan_req)
		return;
	put_unaligned_le32(phy->radio, buf);
	inic_request(INIC_MSG_STA_SCAN_STOP, buf, sizeof(buf), rsp, &rsp_len,
		     &flags, 500);
}

/* ---- AP -------------------------------------------------------------- */

static int inic_cfg_start_ap(struct wiphy *wiphy, struct net_device *dev,
			     struct cfg80211_ap_settings *settings)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u8 buf[sizeof(struct inic_ap_start_req)], rsp[512];
	u32 rsp_len = 0, aflags = 0, chan, slen;
	u16 flags = 0;
	int rc;

	if (!phy->radio_ready)
		return -ENODEV;
	if (phy->ap_running)
		return -EALREADY;
	if (phy->sta_connecting || phy->sta_connected || phy->scan_req)
		return -EBUSY;
	if (!settings->chandef.chan)
		return -EINVAL;
	chan = settings->chandef.chan->hw_value;
	if (phy->radio == 0 && chan <= 14)
		return -EINVAL;
	if (phy->radio == 1 && chan > 14)
		return -EINVAL;
	switch (settings->chandef.width) {
	case NL80211_CHAN_WIDTH_20_NOHT:
	case NL80211_CHAN_WIDTH_20:
		break;
	case NL80211_CHAN_WIDTH_40:
		if (settings->chandef.center_freq1 >
		    settings->chandef.chan->center_freq)
			aflags |= INIC_AP_F_HT40;
		else if (settings->chandef.center_freq1 <
			 settings->chandef.chan->center_freq)
			aflags |= INIC_AP_F_HT40_MINUS;
		else
			return -EINVAL;
		break;
	default:
		return -EOPNOTSUPP;
	}
	if (settings->hidden_ssid != NL80211_HIDDEN_SSID_NOT_IN_USE)
		aflags |= INIC_AP_F_HIDDEN;

	memset(buf, 0, sizeof(buf));
	slen = min_t(size_t, settings->ssid_len, INIC_CFG_SSID_MAX);
	put_unaligned_le32(chan, buf + 0);
	put_unaligned_le32(settings->beacon_interval, buf + 4);
	put_unaligned_le32(aflags, buf + 8);
	put_unaligned_le32(slen, buf + 12);
	memcpy(buf + 16, settings->ssid, slen);
	put_unaligned_le32(phy->radio, buf + 48);
	if (settings->privacy || settings->crypto.wpa_versions) {
		if (settings->crypto.sae_pwd && settings->crypto.sae_pwd_len) {
			u32 plen;

			if (settings->crypto.sae_pwd_len > INIC_AP_PASS_MAX)
				return -EINVAL;
			plen = settings->crypto.sae_pwd_len;
			put_unaligned_le32(plen, buf + 52);
			memcpy(buf + 56, settings->crypto.sae_pwd, plen);
			aflags |= INIC_AP_F_WPA3;
			put_unaligned_le32(aflags, buf + 8);
		} else if (settings->crypto.psk) {
			put_unaligned_le32(32, buf + 52);
			memcpy(buf + 56, settings->crypto.psk, 32);
			aflags |= INIC_AP_F_PMK;
			put_unaligned_le32(aflags, buf + 8);
		} else {
			return -EOPNOTSUPP;
		}
	}
	rc = inic_request(INIC_MSG_AP_START, buf, sizeof(buf), rsp, &rsp_len,
			  &flags, 2000);
	if (rc)
		return rc;
	if ((flags & INIC_F_ERR) ||
	    (rsp_len >= 4 && (s32)get_unaligned_le32(rsp) != 0)) {
		s32 st = rsp_len >= 4 ? (s32)get_unaligned_le32(rsp) : -1;

		pr_err("%s: AP_START radio %d failed flags=0x%x stat=%d\n",
		       DRV_NAME, phy->radio, flags, st);
		return st == -2 ? -EINVAL : -EIO;
	}
	phy->ap_running = true;
	phy->ap_channel = chan;
	phy->ap_width = settings->chandef.width;
	phy->ap_center1 = settings->chandef.center_freq1 ?
			  settings->chandef.center_freq1 :
			  settings->chandef.chan->center_freq;
	phy->ap_nsta = 0;
	netif_carrier_on(dev);
	queue_delayed_work(system_wq, &phy->poll_work, msecs_to_jiffies(100));
	return 0;
}

static void inic_cfg_del_all_stas(struct inic_phy *phy)
{
	struct net_device *dev = phy->dev;
	u32 i;

	if (!dev)
		return;
	for (i = 0; i < phy->ap_nsta; i++)
		cfg80211_del_sta(dev, phy->ap_stas[i], GFP_KERNEL);
	phy->ap_nsta = 0;
}

static int inic_cfg_stop_ap(struct wiphy *wiphy, struct net_device *dev,
			    unsigned int link_id)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u8 buf[4], rsp[512];
	u32 rsp_len = 0;
	u16 flags = 0;
	int rc;

	if (!phy->ap_running)
		return 0;
	phy->ap_running = false;
	cancel_delayed_work_sync(&phy->poll_work);
	put_unaligned_le32(phy->radio, buf);
	rc = inic_request(INIC_MSG_AP_STOP, buf, sizeof(buf), rsp, &rsp_len,
			  &flags, 1000);
	inic_cfg_del_all_stas(phy);
	netif_carrier_off(dev);
	return rc;
}

static int inic_cfg_add_station(struct wiphy *wiphy, struct net_device *dev,
				const u8 *mac, struct station_parameters *params)
{
	return 0;
}

static int inic_cfg_del_station(struct wiphy *wiphy, struct net_device *dev,
				struct station_del_parameters *params)
{
	return 0;
}

static int inic_cfg_change_station(struct wiphy *wiphy, struct net_device *dev,
				   const u8 *mac,
				   struct station_parameters *params)
{
	return 0;
}

static int inic_cfg_change_beacon(struct wiphy *wiphy, struct net_device *dev,
				  struct cfg80211_ap_update *info)
{
	return 0;
}

static int inic_cfg_add_key(struct wiphy *wiphy, struct net_device *netdev,
			    int link_id, u8 key_index, bool pairwise,
			    const u8 *mac_addr, struct key_params *params)
{
	return 0;
}

static int inic_cfg_del_key(struct wiphy *wiphy, struct net_device *netdev,
			    int link_id, u8 key_index, bool pairwise,
			    const u8 *mac_addr)
{
	return 0;
}

static int inic_cfg_set_default_key(struct wiphy *wiphy,
				    struct net_device *netdev, int link_id,
				    u8 key_index, bool unicast, bool multicast)
{
	return 0;
}

static int inic_cfg_set_default_mgmt_key(struct wiphy *wiphy,
					 struct net_device *netdev,
					 int link_id, u8 key_index)
{
	return 0;
}

static int inic_cfg_set_power_mgmt(struct wiphy *wiphy, struct net_device *dev,
				   bool enabled, int timeout)
{
	return 0;
}

/* ---- station --------------------------------------------------------- */

static struct ieee80211_channel *inic_cfg_find_bss_channel(
	struct wiphy *wiphy, const u8 *bssid, const u8 *ssid, size_t ssid_len)
{
	struct cfg80211_bss *bss;
	struct ieee80211_channel *chan = NULL;
	const u8 *bssid_arg = bssid;

	if (bssid_arg && is_zero_ether_addr(bssid_arg))
		bssid_arg = NULL;
	bss = cfg80211_get_bss(wiphy, NULL, bssid_arg, ssid, ssid_len,
			       IEEE80211_BSS_TYPE_ESS, IEEE80211_PRIVACY_ANY);
	if (bss) {
		chan = bss->channel;
		cfg80211_put_bss(wiphy, bss);
	}
	return chan;
}

static int inic_cfg_connect(struct wiphy *wiphy, struct net_device *dev,
			    struct cfg80211_connect_params *sme)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	struct ieee80211_channel *chan = sme->channel;
	u8 buf[sizeof(struct inic_sta_start_req)], rsp[512];
	u32 rsp_len = 0, sflags = 0, ch, slen;
	u16 flags = 0;
	int rc;

	if (!phy->radio_ready)
		return -ENODEV;
	if (phy->ap_running || phy->sta_connecting || phy->sta_connected)
		return -EALREADY;
	if (phy->scan_req)
		return -EBUSY;
	if (!chan)
		chan = inic_cfg_find_bss_channel(wiphy, sme->bssid, sme->ssid,
						 sme->ssid_len);
	if (!chan)
		return -EINVAL;
	ch = chan->hw_value;
	if (phy->radio == 0 && ch <= 14)
		return -EINVAL;
	if (phy->radio == 1 && ch > 14)
		return -EINVAL;

	memset(buf, 0, sizeof(buf));
	slen = min_t(size_t, sme->ssid_len, INIC_CFG_SSID_MAX);
	put_unaligned_le32(ch, buf + 0);
	put_unaligned_le32(slen, buf + 4);
	memcpy(buf + 8, sme->ssid, slen);
	put_unaligned_le32(phy->radio, buf + 40);
	if (sme->crypto.psk) {
		put_unaligned_le32(32, buf + 44);
		memcpy(buf + 48, sme->crypto.psk, 32);
		sflags |= INIC_STA_F_PMK;
	} else if (sme->crypto.wpa_versions) {
		return -EOPNOTSUPP;
	}
	put_unaligned_le32(sflags, buf + 112);
	rc = inic_request(INIC_MSG_STA_START, buf, sizeof(buf), rsp, &rsp_len,
			  &flags, 2000);
	if (rc)
		return rc;
	if ((flags & INIC_F_ERR) ||
	    (rsp_len >= 4 && (s32)get_unaligned_le32(rsp) != 0)) {
		s32 st = rsp_len >= 4 ? (s32)get_unaligned_le32(rsp) : -1;

		return st == -2 ? -EINVAL : -EIO;
	}
	phy->sta_connecting = true;
	phy->sta_connected = false;
	phy->sta_channel = ch;
	phy->connect_deadline = jiffies + msecs_to_jiffies(15000);
	if (sme->bssid)
		memcpy(phy->sta_bssid, sme->bssid, ETH_ALEN);
	else
		memset(phy->sta_bssid, 0, ETH_ALEN);
	phy->connect_req_ie_len = 0;
	if (sme->ie && sme->ie_len) {
		size_t n = min_t(size_t, sme->ie_len,
				 sizeof(phy->connect_req_ie));

		memcpy(phy->connect_req_ie, sme->ie, n);
		phy->connect_req_ie_len = n;
	}
	netif_carrier_off(dev);
	queue_delayed_work(system_wq, &phy->poll_work, msecs_to_jiffies(100));
	return 0;
}

static int inic_cfg_disconnect(struct wiphy *wiphy, struct net_device *dev,
			       u16 reason_code)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u8 buf[4], rsp[512];
	u32 rsp_len = 0;
	u16 flags = 0;
	bool was_conn = phy->sta_connected;
	bool was_connecting = phy->sta_connecting;
	int rc;

	if (!was_conn && !was_connecting)
		return 0;
	phy->sta_connected = false;
	phy->sta_connecting = false;
	cancel_delayed_work_sync(&phy->poll_work);
	put_unaligned_le32(phy->radio, buf);
	rc = inic_request(INIC_MSG_STA_STOP, buf, sizeof(buf), rsp, &rsp_len,
			  &flags, 1000);
	netif_carrier_off(dev);
	if (was_conn)
		cfg80211_disconnected(dev, reason_code, NULL, 0, true,
				      GFP_KERNEL);
	else if (was_connecting)
		cfg80211_connect_timeout(dev, NULL, NULL, 0, GFP_KERNEL,
					 NL80211_TIMEOUT_UNSPECIFIED);
	return rc;
}

static int inic_cfg_get_channel(struct wiphy *wiphy, struct wireless_dev *wdev,
				unsigned int link_id,
				struct cfg80211_chan_def *chandef)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u32 ch = 0;
	int band;

	if (phy->ap_running)
		ch = phy->ap_channel;
	else if (phy->sta_connected || phy->sta_connecting)
		ch = phy->sta_channel;
	if (!ch)
		return -ENODATA;
	band = phy->radio == 0 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	memset(chandef, 0, sizeof(*chandef));
	chandef->chan = ieee80211_get_channel(wiphy,
			ieee80211_channel_to_frequency(ch, band));
	if (!chandef->chan)
		return -ENODATA;
	if (phy->ap_running && phy->ap_channel == ch) {
		chandef->width = phy->ap_width;
		chandef->center_freq1 = phy->ap_center1;
	} else {
		chandef->width = NL80211_CHAN_WIDTH_20;
		chandef->center_freq1 = chandef->chan->center_freq;
	}
	return 0;
}

static int inic_cfg_dump_station(struct wiphy *wiphy, struct net_device *dev,
				 int idx, u8 *mac, struct station_info *sinfo)
{
	struct inic_phy *phy = wiphy_priv(wiphy);

	if (idx < 0 || (u32)idx >= phy->ap_nsta)
		return -ENOENT;
	if (phy->sta_connected) {
		/* No station entries in STA mode. */
	}
	memcpy(mac, phy->ap_stas[idx], ETH_ALEN);
	memset(sinfo, 0, sizeof(*sinfo));
	sinfo->filled = BIT_ULL(NL80211_STA_INFO_SIGNAL);
	sinfo->signal = -45;
	return 0;
}

static int inic_cfg_get_station(struct wiphy *wiphy, struct net_device *dev,
				const u8 *mac, struct station_info *sinfo)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	u32 i;

	for (i = 0; i < phy->ap_nsta; i++) {
		if (ether_addr_equal(phy->ap_stas[i], mac)) {
			memset(sinfo, 0, sizeof(*sinfo));
			sinfo->filled = BIT_ULL(NL80211_STA_INFO_SIGNAL);
			sinfo->signal = -45;
			return 0;
		}
	}
	if (phy->sta_connected) {
		memset(sinfo, 0, sizeof(*sinfo));
		sinfo->filled = BIT_ULL(NL80211_STA_INFO_SIGNAL);
		sinfo->signal = -45;
		return 0;
	}
	return -ENOENT;
}

/* ---- interface management ------------------------------------------- */

static const struct net_device_ops inic_cfg_netdev_ops;

static struct wireless_dev *inic_cfg_add_virtual_intf(struct wiphy *wiphy,
						      const char *name,
						      unsigned char name_assign_type,
						      enum nl80211_iftype type,
						      struct vif_params *params)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	struct net_device *dev;
	struct inic_wdev *iw;
	int rc;

	(void)params;
	if (type != NL80211_IFTYPE_STATION && type != NL80211_IFTYPE_AP)
		return ERR_PTR(-EOPNOTSUPP);
	if (phy->dev)
		return ERR_PTR(-EBUSY);
	dev = alloc_netdev_mqs(sizeof(struct inic_wdev),
			       name ? name : "wlan%d",
			       name_assign_type, ether_setup, 1, 1);
	if (!dev)
		return ERR_PTR(-ENOMEM);
	iw = netdev_priv(dev);
	memset(iw, 0, sizeof(*iw));
	iw->wdev.wiphy = wiphy;
	iw->phy = phy;
	dev->ieee80211_ptr = &iw->wdev;
	dev->netdev_ops = &inic_cfg_netdev_ops;
	SET_NETDEV_DEV(dev, wiphy_dev(wiphy));
	dev_net_set(dev, wiphy_net(wiphy));
	eth_hw_addr_set(dev, wiphy->perm_addr);
	iw->wdev.iftype = type;
	iw->wdev.netdev = dev;
	rc = cfg80211_register_netdevice(dev);
	if (rc) {
		free_netdev(dev);
		return ERR_PTR(rc);
	}
	WRITE_ONCE(phy->dev, dev);
	return &iw->wdev;
}

static void inic_cfg_stop_all(struct inic_phy *phy)
{
	struct net_device *dev = phy->dev;

	if (!dev)
		return;
	if (phy->ap_running) {
		u8 buf[4], rsp[512];
		u32 rsp_len = 0;
		u16 flags = 0;

		phy->ap_running = false;
		cancel_delayed_work_sync(&phy->poll_work);
		put_unaligned_le32(phy->radio, buf);
		inic_request(INIC_MSG_AP_STOP, buf, sizeof(buf), rsp, &rsp_len,
			     &flags, 1000);
		inic_cfg_del_all_stas(phy);
		netif_carrier_off(dev);
	}
	if (phy->sta_connecting || phy->sta_connected) {
		u8 buf[4], rsp[512];
		u32 rsp_len = 0;
		u16 flags = 0;

		phy->sta_connecting = false;
		phy->sta_connected = false;
		cancel_delayed_work_sync(&phy->poll_work);
		put_unaligned_le32(phy->radio, buf);
		inic_request(INIC_MSG_STA_STOP, buf, sizeof(buf), rsp, &rsp_len,
			     &flags, 1000);
		netif_carrier_off(dev);
	}
	if (phy->scan_req) {
		u8 buf[4], rsp[512];
		u32 rsp_len = 0;
		u16 flags = 0;

		put_unaligned_le32(phy->radio, buf);
		inic_request(INIC_MSG_STA_SCAN_STOP, buf, sizeof(buf), rsp,
			     &rsp_len, &flags, 500);
	}
	skb_queue_purge(&phy->txq);
	cancel_work_sync(&phy->scan_work);
	cancel_work_sync(&phy->tx_work);
	cancel_delayed_work_sync(&phy->poll_work);
}

static int inic_cfg_del_virtual_intf(struct wiphy *wiphy,
				     struct wireless_dev *wdev)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	struct net_device *dev = wdev->netdev;

	if (phy->dev != dev)
		return -ENODEV;
	inic_cfg_stop_all(phy);
	WRITE_ONCE(phy->dev, NULL);
	netif_carrier_off(dev);
	if (dev->reg_state == NETREG_REGISTERED)
		cfg80211_unregister_netdevice(dev);
	return 0;
}

static int inic_cfg_change_virtual_intf(struct wiphy *wiphy,
					struct net_device *dev,
					enum nl80211_iftype type,
					struct vif_params *params)
{
	struct inic_phy *phy = wiphy_priv(wiphy);
	struct inic_wdev *iw = netdev_priv(dev);

	if (type != NL80211_IFTYPE_STATION && type != NL80211_IFTYPE_AP)
		return -EOPNOTSUPP;
	if (phy->ap_running || phy->sta_connecting || phy->sta_connected ||
	    phy->scan_req)
		return -EBUSY;
	iw->wdev.iftype = type;
	return 0;
}

/* ---- AP/STA status polling ------------------------------------------ */

static void inic_cfg_ap_reconcile(struct inic_phy *phy, const u8 *rsp,
				  u32 rsp_len)
{
	struct net_device *dev = phy->dev;
	u32 nsta, i, j;
	bool seen[INIC_CFG_MAX_STA] = {};

	if (!dev || rsp_len < 52)
		return;
	nsta = get_unaligned_le32(rsp + 20);
	if (nsta > INIC_AP_MAX_STA)
		nsta = INIC_AP_MAX_STA;
	if (rsp_len < 52 + nsta * 20)
		return;
	for (i = 0; i < nsta; i++) {
		const u8 *e = rsp + 52 + i * 20;
		u32 state = get_unaligned_le32(e + 8);
		u32 rx = get_unaligned_le32(e + 12);
		u32 tx = get_unaligned_le32(e + 16);
		bool known = false;

		if (state != 2)
			continue;
		for (j = 0; j < phy->ap_nsta; j++) {
			if (ether_addr_equal(phy->ap_stas[j], e)) {
				known = true;
				seen[j] = true;
				break;
			}
		}
		if (!known && phy->ap_nsta < INIC_CFG_MAX_STA) {
			struct station_info *sinfo;

			sinfo = kzalloc(sizeof(*sinfo), GFP_KERNEL);
			if (sinfo) {
				sinfo->filled = BIT_ULL(NL80211_STA_INFO_SIGNAL) |
						BIT_ULL(NL80211_STA_INFO_RX_PACKETS) |
						BIT_ULL(NL80211_STA_INFO_TX_PACKETS);
				sinfo->signal = -45;
				sinfo->rx_packets = rx;
				sinfo->tx_packets = tx;
				cfg80211_new_sta(dev, e, sinfo, GFP_KERNEL);
				kfree(sinfo);
			}
			memcpy(phy->ap_stas[phy->ap_nsta], e, ETH_ALEN);
			seen[phy->ap_nsta] = true;
			phy->ap_nsta++;
			cfg80211_port_authorized(dev, e, NULL, 0, GFP_KERNEL);
		}
	}
	/* Remove stations that disappeared. */
	for (j = 0; j < phy->ap_nsta; ) {
		if (seen[j]) {
			j++;
			continue;
		}
		cfg80211_del_sta(dev, phy->ap_stas[j], GFP_KERNEL);
		phy->ap_nsta--;
		if (j != phy->ap_nsta)
			memcpy(phy->ap_stas[j], phy->ap_stas[phy->ap_nsta],
			       ETH_ALEN);
	}
}

static void inic_cfg_sta_status(struct inic_phy *phy, const u8 *rsp,
				u32 rsp_len)
{
	struct net_device *dev = phy->dev;
	u32 running, state, wpa, wpa_state, channel;
	u8 bssid[ETH_ALEN];

	if (!dev || rsp_len < 92)
		return;
	running = get_unaligned_le32(rsp + 0);
	channel = get_unaligned_le32(rsp + 4);
	memcpy(bssid, rsp + 8, ETH_ALEN);
	state = get_unaligned_le32(rsp + 16);
	wpa = get_unaligned_le32(rsp + 36);
	wpa_state = get_unaligned_le32(rsp + 40);

	if (phy->sta_connecting) {
		bool success = running && state == INIC_STA_STATE_CONNECTED &&
			       (!wpa || wpa_state == INIC_STA_WPA_READY);

		if (success) {
			phy->sta_connecting = false;
			phy->sta_connected = true;
			phy->sta_channel = channel;
			memcpy(phy->sta_bssid, bssid, ETH_ALEN);
			netif_carrier_on(dev);
			cfg80211_connect_result(dev, bssid,
						phy->connect_req_ie_len ?
						phy->connect_req_ie : NULL,
						phy->connect_req_ie_len,
						NULL, 0, WLAN_STATUS_SUCCESS,
						GFP_KERNEL);
			cfg80211_port_authorized(dev, bssid, NULL, 0,
						 GFP_KERNEL);
		} else if (!running) {
			phy->sta_connecting = false;
			netif_carrier_off(dev);
			cfg80211_connect_timeout(dev, NULL, NULL, 0, GFP_KERNEL,
						 NL80211_TIMEOUT_UNSPECIFIED);
		} else if (time_after(jiffies, phy->connect_deadline)) {
			u8 buf[4], srsp[512];
			u32 srsp_len = 0;
			u16 sflags = 0;

			phy->sta_connecting = false;
			put_unaligned_le32(phy->radio, buf);
			inic_request(INIC_MSG_STA_STOP, buf, sizeof(buf), srsp,
				     &srsp_len, &sflags, 500);
			netif_carrier_off(dev);
			cfg80211_connect_timeout(dev, NULL, NULL, 0, GFP_KERNEL,
						 NL80211_TIMEOUT_UNSPECIFIED);
		}
	} else if (phy->sta_connected) {
		if (!running || state != INIC_STA_STATE_CONNECTED) {
			u8 buf[4], srsp[512];
			u32 srsp_len = 0;
			u16 sflags = 0;

			phy->sta_connected = false;
			put_unaligned_le32(phy->radio, buf);
			inic_request(INIC_MSG_STA_STOP, buf, sizeof(buf), srsp,
				     &srsp_len, &sflags, 500);
			netif_carrier_off(dev);
			cfg80211_disconnected(dev, WLAN_REASON_UNSPECIFIED,
					      NULL, 0, false, GFP_KERNEL);
		}
	}
}

static void inic_cfg_poll_work(struct work_struct *work)
{
	struct inic_phy *phy = container_of(to_delayed_work(work),
					    struct inic_phy, poll_work);
	u8 req[4], rsp[512];
	u32 rsp_len;
	u16 flags;
	bool again = false;

	if (!phy->dev)
		return;
	if (phy->ap_running) {
		rsp_len = 0;
		flags = 0;
		put_unaligned_le32(phy->radio, req);
		if (inic_request(INIC_MSG_AP_STATUS, req, sizeof(req), rsp,
				 &rsp_len, &flags, 800) == 0 &&
		    !(flags & INIC_F_ERR))
			inic_cfg_ap_reconcile(phy, rsp, rsp_len);
		again = true;
	}
	if (phy->sta_connecting || phy->sta_connected) {
		rsp_len = 0;
		flags = 0;
		put_unaligned_le32(phy->radio, req);
		if (inic_request(INIC_MSG_STA_STATUS, req, sizeof(req), rsp,
				 &rsp_len, &flags, 800) == 0 &&
		    !(flags & INIC_F_ERR))
			inic_cfg_sta_status(phy, rsp, rsp_len);
		if (phy->sta_connecting || phy->sta_connected)
			again = true;
	}
	if (again && phy->dev)
		queue_delayed_work(system_wq, &phy->poll_work,
				   msecs_to_jiffies(200));
}

static const struct net_device_ops inic_cfg_netdev_ops = {
	.ndo_open		= inic_cfg_open,
	.ndo_stop		= inic_cfg_stop,
	.ndo_start_xmit		= inic_cfg_xmit,
};

static const struct cfg80211_ops inic_cfg80211_ops = {
	.add_virtual_intf	= inic_cfg_add_virtual_intf,
	.del_virtual_intf	= inic_cfg_del_virtual_intf,
	.change_virtual_intf	= inic_cfg_change_virtual_intf,
	.start_ap		= inic_cfg_start_ap,
	.stop_ap		= inic_cfg_stop_ap,
	.add_station		= inic_cfg_add_station,
	.del_station		= inic_cfg_del_station,
	.change_beacon		= inic_cfg_change_beacon,
	.change_station		= inic_cfg_change_station,
	.add_key		= inic_cfg_add_key,
	.del_key		= inic_cfg_del_key,
	.set_default_key	= inic_cfg_set_default_key,
	.set_default_mgmt_key	= inic_cfg_set_default_mgmt_key,
	.set_power_mgmt		= inic_cfg_set_power_mgmt,
	.scan			= inic_cfg_scan,
	.abort_scan		= inic_cfg_abort_scan,
	.connect		= inic_cfg_connect,
	.disconnect		= inic_cfg_disconnect,
	.get_channel		= inic_cfg_get_channel,
	.dump_station		= inic_cfg_dump_station,
	.get_station		= inic_cfg_get_station,
};

/* ---- init / exit ----------------------------------------------------- */

static void inic_cfg_bands_init(void)
{
	static bool done;
	size_t i;

	if (done)
		return;
	done = true;
	memset(&inic_band_2g, 0, sizeof(inic_band_2g));
	memset(&inic_band_5g, 0, sizeof(inic_band_5g));
	inic_band_2g.band = NL80211_BAND_2GHZ;
	inic_band_2g.channels = inic_chan_2g;
	inic_band_2g.n_channels = ARRAY_SIZE(inic_chan_2g);
	inic_band_2g.bitrates = inic_rates_2g;
	inic_band_2g.n_bitrates = ARRAY_SIZE(inic_rates_2g);
	inic_band_5g.band = NL80211_BAND_5GHZ;
	inic_band_5g.channels = inic_chan_5g;
	inic_band_5g.n_channels = ARRAY_SIZE(inic_chan_5g);
	inic_band_5g.bitrates = inic_rates_5g;
	inic_band_5g.n_bitrates = ARRAY_SIZE(inic_rates_5g);
	for (i = 0; i < 2; i++) {
		struct ieee80211_supported_band *b = i ? &inic_band_2g :
							     &inic_band_5g;

		b->ht_cap.ht_supported = true;
		b->ht_cap.cap = IEEE80211_HT_CAP_SUP_WIDTH_20_40 |
				 IEEE80211_HT_CAP_SM_PS |
				 IEEE80211_HT_CAP_MAX_AMSDU;
		b->ht_cap.ampdu_factor = 3;
		b->ht_cap.ampdu_density = 0;
		b->ht_cap.mcs.rx_mask[0] = 0xff;
		b->ht_cap.mcs.rx_mask[1] = 0xff;
		b->ht_cap.mcs.rx_highest = cpu_to_le16(0);
	}
}

static const struct ieee80211_regdomain inic_cfg_regdom = {
	.n_reg_rules = 2,
	.alpha2 = "99",
	.reg_rules = {
		REG_RULE(2412 - 10, 2472 + 10, 40, 6, 20, 0),
		REG_RULE(5150 - 10, 5850 + 10, 160, 6, 20, 0),
	},
};

static void inic_cfg_wiphy_init(struct inic_phy *phy, struct wiphy *wiphy)
{
	int band = phy->radio == 0 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;

	wiphy->flags |= WIPHY_FLAG_HAVE_AP_SME;
	wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION) |
				 BIT(NL80211_IFTYPE_AP);
	wiphy->max_scan_ssids = 1;
	wiphy->max_scan_ie_len = 0;
	wiphy->max_num_akm_suites = 4;
	wiphy->cipher_suites = inic_cipher_suites;
	wiphy->n_cipher_suites = ARRAY_SIZE(inic_cipher_suites);
	wiphy->akm_suites = inic_akm_suites;
	wiphy->n_akm_suites = ARRAY_SIZE(inic_akm_suites);
	wiphy->regulatory_flags = REGULATORY_CUSTOM_REG;
	wiphy->bands[band] = (band == NL80211_BAND_5GHZ) ?
			     &inic_band_5g : &inic_band_2g;
	wiphy_apply_custom_regulatory(wiphy, &inic_cfg_regdom);
	wiphy_ext_feature_set(wiphy,
			      NL80211_EXT_FEATURE_4WAY_HANDSHAKE_STA_PSK);
	wiphy_ext_feature_set(wiphy,
			      NL80211_EXT_FEATURE_4WAY_HANDSHAKE_AP_PSK);
	wiphy_ext_feature_set(wiphy,
			      NL80211_EXT_FEATURE_SAE_OFFLOAD_AP);
}

static int inic_cfg_init(void)
{
	int radio;

	inic_cfg_bands_init();
	for (radio = 0; radio < 2; radio++) {
		struct wiphy *wiphy;
		struct inic_phy *phy;
		u8 mac[ETH_ALEN];
		const char *eep = radio ? eeprom2 : eeprom;
		int rc;

		wiphy = wiphy_new(&inic_cfg80211_ops, sizeof(struct inic_phy));
		if (!wiphy)
			goto err;
		phy = wiphy_priv(wiphy);
		memset(phy, 0, sizeof(*phy));
		phy->wiphy = wiphy;
		phy->radio = radio;
		spin_lock_init(&phy->scan_lock);
		skb_queue_head_init(&phy->txq);
		INIT_DELAYED_WORK(&phy->poll_work, inic_cfg_poll_work);
		INIT_WORK(&phy->scan_work, inic_cfg_scan_work);
		INIT_WORK(&phy->tx_work, inic_cfg_tx_work);
		inic_cfg_wiphy_init(phy, wiphy);
		if (inic_cfg_read_mac(eep, mac) != 0) {
			eth_random_addr(mac);
			mac[0] &= 0xfe;
		}
		ether_addr_copy(wiphy->perm_addr, mac);
		if (inic_dev)
			set_wiphy_dev(wiphy, &inic_dev->dev);
		rc = wiphy_register(wiphy);
		if (rc) {
			wiphy_free(wiphy);
			goto err;
		}
		phy->radio_ready = true;
		g_phys[radio] = phy;
	}
	return 0;

err:
	while (--radio >= 0) {
		if (g_phys[radio]) {
			wiphy_unregister(g_phys[radio]->wiphy);
			wiphy_free(g_phys[radio]->wiphy);
			g_phys[radio] = NULL;
		}
	}
	return -ENOMEM;
}

static void inic_cfg_exit(void)
{
	int radio;

	for (radio = 0; radio < 2; radio++) {
		struct inic_phy *phy = g_phys[radio];

		if (!phy)
			continue;
		if (phy->dev) {
			struct net_device *dev = phy->dev;

			inic_cfg_stop_all(phy);
			WRITE_ONCE(phy->dev, NULL);
			if (dev->reg_state == NETREG_REGISTERED)
				cfg80211_unregister_netdevice(dev);
		}
		wiphy_unregister(phy->wiphy);
		wiphy_free(phy->wiphy);
		g_phys[radio] = NULL;
	}
}
