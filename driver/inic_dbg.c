// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal host driver for the open iNIC firmware.
 *
 * It provides the transport for the debug protocol:
 *   - injects frames with EtherType INIC_ETHERTYPE on a master netdevice
 *   - receives frames from the adapter and queues them for /dev/inic_dbg
 *   - optionally exposes a station Ethernet netdevice (inicsta0) that
 *     sends/receives INIC_MSG_STA_DATA frames for one radio.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/poll.h>
#include <linux/wait.h>
#include <linux/mutex.h>
#include <linux/atomic.h>
#include <linux/string.h>
#include <linux/if_ether.h>
#include <linux/gpio.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/slab.h>
#include <linux/jiffies.h>
#include <linux/workqueue.h>
#include <net/net_namespace.h>
#include <linux/rtnetlink.h>
#include <net/cfg80211.h>
#include <linux/ieee80211.h>
#include <linux/nl80211.h>
#include <linux/ktime.h>

#include "inic_proto.h"

#define DRV_NAME "inic_dbg"
#define RX_MAX_FRAME (sizeof(struct inic_frame_hdr) + INIC_MAX_PAYLOAD)

static char *ifname = "wlan";
module_param(ifname, charp, 0444);
MODULE_PARM_DESC(ifname, "Master Ethernet interface connected to the iNIC");

static int reset_gpio = 533;
module_param(reset_gpio, int, 0444);
MODULE_PARM_DESC(reset_gpio, "iNIC reset GPIO (-1 to skip hardware reset)");

static char *firmware;
module_param(firmware, charp, 0444);
MODULE_PARM_DESC(firmware, "Optional Boot ROM firmware file to upload at load time");

static char *image;
module_param(image, charp, 0444);
MODULE_PARM_DESC(image, "Optional INICIMG1 second-stage image to load over the protocol");

static char *eeprom;
module_param(eeprom, charp, 0444);
MODULE_PARM_DESC(eeprom, "Optional 512-byte Wi-Fi EEPROM image to send to firmware");

static char *eeprom2;
module_param(eeprom2, charp, 0444);
MODULE_PARM_DESC(eeprom2, "Optional 512-byte radio1 (RT5392) EEPROM image");

static char *mcu2;
module_param(mcu2, charp, 0444);
MODULE_PARM_DESC(mcu2, "Optional 8192-byte radio1 (RT5392) MCU firmware image");

static struct net_device *inic_dev;
static int inic_dev_mtu_saved = -1;
/* Carry ETH_HLEN + inic_frame_hdr + INIC_MAX_PAYLOAD without fragmentation. */
#define INIC_IF_MTU 1600
static struct packet_type inic_ptype;
static DEFINE_MUTEX(inic_tx_lock);
static atomic_t tx_seq = ATOMIC_INIT(1);
static atomic_t rx_frames = ATOMIC_INIT(0);
static atomic_t rx_dropped = ATOMIC_INIT(0);
static DECLARE_WAIT_QUEUE_HEAD(rx_wait);
static struct sk_buff_head rx_queue;

/* Optional Ethernet netdevice that sends/receives STA_DATA frames. */
static char *sta_ifname = "inicsta0";
module_param(sta_ifname, charp, 0444);
MODULE_PARM_DESC(sta_ifname, "Station Ethernet netdevice name");

static int sta_radio;
module_param(sta_radio, int, 0444);
MODULE_PARM_DESC(sta_radio, "Station radio number (0 or 1)");

static char *sta_mac;
module_param(sta_mac, charp, 0444);
MODULE_PARM_DESC(sta_mac, "Station MAC address (default: learn from RX)");

static struct net_device *sta_dev;
static struct sk_buff_head sta_txq;
static struct work_struct sta_tx_work;
static bool sta_mac_set;

/*
 * Synchronous request/response slot. When internal requests are active,
 * matching responses are captured here instead of being queued for
 * /dev/inic_dbg.
 */
struct inic_rsp_slot {
	bool active;
	u8 type;
	u32 seq;
	bool valid;
	u16 flags;
	u32 len;
	u8 data[INIC_MAX_PAYLOAD];
};
static struct inic_rsp_slot rsp_slot;
static DEFINE_SPINLOCK(rsp_lock);
static DEFINE_MUTEX(req_lock);
static DECLARE_WAIT_QUEUE_HEAD(rsp_wait);

static int inic_send_msg(inic_u8 type, inic_u16 flags, inic_u32 seq,
			 const void *payload, inic_u32 len)
{
	struct sk_buff *skb;
	struct ethhdr *eth;
	inic_u8 *p;
	u8 *pay;
	int rc = 0;

	if (!inic_dev || !netif_running(inic_dev))
		return -ENETDOWN;
	if (len > INIC_MAX_PAYLOAD)
		return -EMSGSIZE;

	skb = alloc_skb(ETH_HLEN + sizeof(struct inic_frame_hdr) + len, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;

	eth = skb_put(skb, ETH_HLEN);
	/* Broadcast until a firmware MAC address is learned. */
	eth_broadcast_addr(eth->h_dest);
	ether_addr_copy(eth->h_source, inic_dev->dev_addr);
	eth->h_proto = htons(INIC_ETHERTYPE);

	pay = skb_put(skb, sizeof(struct inic_frame_hdr) + len);
	p = pay;
	inic_put_le32(p + 0, INIC_FRAME_MAGIC);
	p[4] = INIC_PROTO_VERSION;
	p[5] = type;
	inic_put_le16(p + 6, flags);
	inic_put_le32(p + 8, seq);
	inic_put_le32(p + 12, len);
	inic_put_le32(p + 16, inic_crc32((const inic_u8 *)payload, len));
	if (len && payload)
		memcpy(p + sizeof(struct inic_frame_hdr), payload, len);

	skb->dev = inic_dev;
	skb->protocol = htons(INIC_ETHERTYPE);
	skb_reset_mac_header(skb);
	skb_reset_network_header(skb);

	mutex_lock(&inic_tx_lock);
	rc = dev_queue_xmit(skb);
	mutex_unlock(&inic_tx_lock);

	if (rc != NET_XMIT_SUCCESS && rc != NET_XMIT_DROP) {
		/* dev_queue_xmit consumes the skb. */
		return -EIO;
	}
	return 0;
}

static int inic_hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int inic_parse_mac(const char *s, u8 out[6])
{
	int i;

	for (i = 0; i < 6; i++) {
		int hi, lo;

		if (!s || !s[0] || !s[1])
			return -1;
		hi = inic_hexval(s[0]);
		lo = inic_hexval(s[1]);
		if (hi < 0 || lo < 0)
			return -1;
		out[i] = (u8)((hi << 4) | lo);
		s += 2;
		if (i < 5) {
			if (*s != ':' && *s != '-')
				return -1;
			s++;
		}
	}
	return *s ? -1 : 0;
}

static void sta_deliver_rx(const u8 *eth, u32 len)
{
	struct sk_buff *skb;

	if (!sta_dev || !netif_running(sta_dev) || len < ETH_HLEN ||
	    len > INIC_AP_DATA_MAX)
		return;
	if (!sta_mac_set) {
		eth_hw_addr_set(sta_dev, eth);
		sta_mac_set = true;
	}
	/* Do not feed back frames that the AP echoed from our own TX. */
	if (ether_addr_equal(eth + ETH_ALEN, sta_dev->dev_addr))
		return;
	skb = alloc_skb(len, GFP_ATOMIC);
	if (!skb)
		return;
	memcpy(skb_put(skb, len), eth, len);
	skb->dev = sta_dev;
	skb->protocol = eth_type_trans(skb, sta_dev);
	sta_dev->stats.rx_packets++;
	sta_dev->stats.rx_bytes += len;
	netif_rx(skb);
}

static void sta_tx_work_func(struct work_struct *work)
{
	struct sk_buff *skb;

	(void)work;
	while ((skb = skb_dequeue(&sta_txq))) {
		u32 len = skb->len;
		u8 *buf = NULL;

		if (len >= ETH_HLEN && len <= INIC_MAX_PAYLOAD - 4) {
			buf = kmalloc(4 + len, GFP_KERNEL);
			if (buf) {
				inic_put_le32(buf, (u32)sta_radio);
				memcpy(buf + 4, skb->data, len);
				if (inic_send_msg(INIC_MSG_STA_DATA, INIC_F_REQ,
						  (u32)atomic_inc_return(&tx_seq),
						  buf, 4 + len) == 0) {
					if (sta_dev) {
						sta_dev->stats.tx_packets++;
						sta_dev->stats.tx_bytes += len;
					}
				} else if (sta_dev) {
					sta_dev->stats.tx_dropped++;
				}
				kfree(buf);
			}
		}
		dev_kfree_skb(skb);
	}
}

static netdev_tx_t sta_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
	(void)dev;
	if (skb->len < ETH_HLEN || skb->len > INIC_MAX_PAYLOAD - 4) {
		dev->stats.tx_dropped++;
		dev_kfree_skb(skb);
		return NETDEV_TX_OK;
	}
	skb_queue_tail(&sta_txq, skb);
	schedule_work(&sta_tx_work);
	return NETDEV_TX_OK;
}

static int sta_net_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int sta_net_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	return 0;
}

static const struct net_device_ops sta_netdev_ops = {
	.ndo_open = sta_net_open,
	.ndo_stop = sta_net_stop,
	.ndo_start_xmit = sta_start_xmit,
};

static void sta_netdev_setup(struct net_device *dev)
{
	ether_setup(dev);
	dev->netdev_ops = &sta_netdev_ops;
	/* STA_DATA payload is limited to INIC_MAX_PAYLOAD (4 + Ethernet). */
	dev->mtu = 1500;
	dev->max_mtu = 1500;
}

static int sta_netdev_init(void)
{
	struct net_device *dev;
	int rc;

	dev = alloc_netdev(0, sta_ifname, NET_NAME_UNKNOWN, sta_netdev_setup);
	if (!dev)
		return -ENOMEM;
	if (sta_mac) {
		u8 mac[6];

		if (inic_parse_mac(sta_mac, mac) != 0) {
			pr_err("%s: bad sta_mac %s\n", DRV_NAME, sta_mac);
			free_netdev(dev);
			return -EINVAL;
		}
		eth_hw_addr_set(dev, mac);
		sta_mac_set = true;
	} else {
		eth_hw_addr_random(dev);
	}
	strscpy(dev->name, sta_ifname, IFNAMSIZ);
	rc = register_netdev(dev);
	if (rc) {
		free_netdev(dev);
		return rc;
	}
	sta_dev = dev;
	pr_info("%s: station netdev %s (radio %d)\n",
		DRV_NAME, dev->name, sta_radio);
	return 0;
}

static int inic_request(u8 type, const void *req, u32 req_len,
			void *rsp, u32 *rsp_len, u16 *rsp_flags,
			int timeout_ms)
{
	unsigned long irq;
	u32 seq = (u32)atomic_inc_return(&tx_seq);
	long left;
	int rc;

	mutex_lock(&req_lock);
	spin_lock_irqsave(&rsp_lock, irq);
	rsp_slot.active = true;
	rsp_slot.type = type;
	rsp_slot.seq = seq;
	rsp_slot.valid = false;
	rsp_slot.len = 0;
	spin_unlock_irqrestore(&rsp_lock, irq);

	rc = inic_send_msg(type, INIC_F_REQ, seq, req, req_len);
	if (rc)
		goto out;
	left = wait_event_interruptible_timeout(rsp_wait,
						READ_ONCE(rsp_slot.valid),
						msecs_to_jiffies(timeout_ms));
	if (left == 0) {
		rc = -ETIMEDOUT;
	} else if (left < 0) {
		rc = -EINTR;
	} else {
		spin_lock_irqsave(&rsp_lock, irq);
		if (rsp_slot.valid) {
			*rsp_len = rsp_slot.len;
			if (rsp_flags)
				*rsp_flags = rsp_slot.flags;
			if (rsp_slot.len)
				memcpy(rsp, rsp_slot.data, rsp_slot.len);
			rc = 0;
		} else {
			pr_err("%s: request EIO type=%u seq=%u left=%ld\n",
			       DRV_NAME, type, seq, left);
			rc = -EIO;
		}
		spin_unlock_irqrestore(&rsp_lock, irq);
	}
out:
	spin_lock_irqsave(&rsp_lock, irq);
	rsp_slot.active = false;
	rsp_slot.valid = false;
	spin_unlock_irqrestore(&rsp_lock, irq);
	mutex_unlock(&req_lock);
	return rc;
}

static void inic_cfg_rx_msg(u8 type, const u8 *p, u32 plen, u16 flags, u32 seq);
static int inic_cfg_init(void);
static void inic_cfg_exit(void);
static int inic_cfg_radio_init(int radio);
static int inic_cfg_upload_eeprom2(void);
static int inic_cfg_upload_mcu2(void);

static int inic_rx(struct sk_buff *skb, struct net_device *dev,
		   struct packet_type *pt, struct net_device *orig_dev)
{
	const inic_u8 *p = skb->data;
	u32 len = skb->len;
	u32 total, plen, seq, crc, magic;
	u8 version, type;
	u16 flags;
	struct sk_buff *copy;

	(void)orig_dev;
	if (dev != inic_dev)
		goto out;

	/* Some paths keep the Ethernet header in skb->data. */
	if (len >= ETH_HLEN + sizeof(struct inic_frame_hdr) &&
	    inic_get_le32(p) != INIC_FRAME_MAGIC &&
	    inic_get_le32(p + ETH_HLEN) == INIC_FRAME_MAGIC) {
		p += ETH_HLEN;
		len -= ETH_HLEN;
	}
	if (len < sizeof(struct inic_frame_hdr))
		goto out;

	magic = inic_get_le32(p + 0);
	version = p[4];
	type = p[5];
	flags = inic_get_le16(p + 6);
	seq = inic_get_le32(p + 8);
	plen = inic_get_le32(p + 12);
	crc = inic_get_le32(p + 16);

	if (magic != INIC_FRAME_MAGIC || version != INIC_PROTO_VERSION)
		goto out;
	if (plen > INIC_MAX_PAYLOAD || plen > len - sizeof(struct inic_frame_hdr))
		goto out;
	total = sizeof(struct inic_frame_hdr) + plen;
	if (inic_crc32(p + sizeof(struct inic_frame_hdr), plen) != crc)
		goto out;

	/* Requests sent by the host are not interesting to the user. */
	if (flags & INIC_F_REQ)
		goto out;

	if (flags & INIC_F_RSP) {
		bool matched = false;
		unsigned long irq;

		spin_lock_irqsave(&rsp_lock, irq);
		if (rsp_slot.active && rsp_slot.seq == seq &&
		    rsp_slot.type == type) {
			rsp_slot.flags = flags;
			rsp_slot.len = plen;
			if (plen)
				memcpy(rsp_slot.data,
				       p + sizeof(struct inic_frame_hdr), plen);
			rsp_slot.valid = true;
			matched = true;
		}
		spin_unlock_irqrestore(&rsp_lock, irq);
		if (matched) {
			wake_up_interruptible(&rsp_wait);
			goto out;
		}
	}

	pr_debug("%s: rx type=%u flags=0x%04x seq=%u len=%u\n",
		 DRV_NAME, type, flags, seq, plen);
	pr_debug("%s: rx payload len=%u\n", DRV_NAME, plen);

	/* Unsolicited STA_DATA carries one Ethernet frame plus a radio word. */
	if (sta_dev && type == INIC_MSG_STA_DATA && (flags & INIC_F_RSP) &&
	    seq == 0 && plen >= 4 + ETH_HLEN &&
	    inic_get_le32(p + sizeof(struct inic_frame_hdr)) == (u32)sta_radio) {
		sta_deliver_rx(p + sizeof(struct inic_frame_hdr) + 4, plen - 4);
	}
	if (!(flags & INIC_F_REQ) && seq == 0 &&
	    (type == INIC_MSG_STA_SCAN_RESULT || type == INIC_MSG_STA_SCAN_DONE ||
	     type == INIC_MSG_AP_DATA || type == INIC_MSG_STA_DATA))
		inic_cfg_rx_msg(type, p + sizeof(struct inic_frame_hdr), plen,
				flags, seq);

	copy = alloc_skb(total, GFP_ATOMIC);
	if (!copy) {
		atomic_inc(&rx_dropped);
		goto out;
	}
	memcpy(skb_put(copy, total), p, total);
	skb_queue_tail(&rx_queue, copy);
	atomic_inc(&rx_frames);
	wake_up_interruptible(&rx_wait);

out:
	consume_skb(skb);
	return NET_RX_SUCCESS;
}

#include "inic_cfg80211.inc"

static ssize_t inic_read(struct file *file, char __user *buf,
			 size_t count, loff_t *ppos)
{
	struct sk_buff *skb;
	size_t len;

	(void)file;
	(void)ppos;

	for (;;) {
		wait_event_interruptible(rx_wait, !skb_queue_empty(&rx_queue));
		if (signal_pending(current))
			return -ERESTARTSYS;
		skb = skb_dequeue(&rx_queue);
		if (!skb)
			continue;
		len = skb->len;
		if (count < len) {
			skb_queue_head(&rx_queue, skb);
			return -EMSGSIZE;
		}
		if (copy_to_user(buf, skb->data, len)) {
			consume_skb(skb);
			return -EFAULT;
		}
		consume_skb(skb);
		return (ssize_t)len;
	}
}

static ssize_t inic_write(struct file *file, const char __user *buf,
			  size_t count, loff_t *ppos)
{
	u8 *tmp;
	u32 seq;
	int rc;

	(void)file;
	(void)ppos;

	if (count < 1 || count > INIC_MAX_PAYLOAD + 1)
		return -EINVAL;
	tmp = kmalloc(count, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	if (copy_from_user(tmp, buf, count)) {
		kfree(tmp);
		return -EFAULT;
	}

	seq = (u32)atomic_inc_return(&tx_seq);
	rc = inic_send_msg(tmp[0], INIC_F_REQ, seq, tmp + 1, count - 1);
	kfree(tmp);
	if (rc)
		return rc;
	return count;
}

static __poll_t inic_poll(struct file *file, poll_table *wait)
{
	__poll_t mask = 0;

	(void)file;
	poll_wait(file, &rx_wait, wait);
	if (!skb_queue_empty(&rx_queue))
		mask |= EPOLLIN | EPOLLRDNORM;
	return mask;
}

static const struct file_operations inic_fops = {
	.owner = THIS_MODULE,
	.open = NULL,
	.read = inic_read,
	.write = inic_write,
	.poll = inic_poll,
	.llseek = noop_llseek,
};

static struct miscdevice inic_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = DRV_NAME,
	.fops = &inic_fops,
	.mode = 0600,
};

/*
 * Bootstrap (Boot ROM) uploader.
 *
 * The Boot ROM of the RT3883 iNIC speaks the vendor "RACFG" protocol on
 * EtherType 0xFFFF. After a reset it sends BOOT_NOTIFY frames, accepts
 * BOOT_UPLOAD chunks (up to 1024 bytes each, acknowledged with the same
 * sequence and an echo of the chunk) and starts the firmware on BOOT_STARTUP.
 * No profile upload is required for the open debug firmware.
 */
#define BOOT_ETHERTYPE 0xFFFFu
#define BOOT_MAGIC     0x18142880u
#define BOOT_CMD_NOTIFY  0x0001
#define BOOT_CMD_INITCFG 0x0002
#define BOOT_CMD_UPLOAD  0x0003
#define BOOT_CMD_STARTUP 0x0004
#define BOOT_CHUNK_MAX   1024u

struct inic_boot_hdr {
	u32 magic;
	u16 command_type;
	u16 command_id;
	u16 length;
	u16 sequence;
	u16 dev_id;
	u16 dev_type;
	u16 command_seq;
	u16 flags;
	s32 status;
	u32 reserved[2];
} __packed;

static const u8 inic_boot_src[ETH_ALEN] = { 0x01, 0x0c, 0x43, 0x00, 0x00, 0x00 };
static struct packet_type inic_boot_ptype;
static DECLARE_WAIT_QUEUE_HEAD(boot_wait);
static DEFINE_SPINLOCK(boot_lock);
static bool boot_uploading;
static u16 boot_expect_id;
static u16 boot_expect_seq;
static bool boot_expect_any_seq;
static u16 boot_expect_len;
static bool boot_ack_valid;
static u16 boot_ack_id;
static u16 boot_ack_seq;
static u16 boot_ack_len;
static u8 boot_ack_payload[BOOT_CHUNK_MAX];
static bool boot_gpio_owned;

static int inic_boot_rx(struct sk_buff *skb, struct net_device *dev,
			struct packet_type *pt, struct net_device *orig_dev)
{
	const struct inic_boot_hdr *h;
	u16 type, id, len, seq;
	unsigned long flags;

	(void)pt;
	(void)orig_dev;
	if (dev != inic_dev || !READ_ONCE(boot_uploading))
		goto out;
	if (skb->len < sizeof(*h))
		goto out;
	if (!pskb_may_pull(skb, sizeof(*h)))
		goto out;
	h = (const struct inic_boot_hdr *)skb->data;
	if (le32_to_cpu(h->magic) != BOOT_MAGIC)
		goto out;
	type = le16_to_cpu(h->command_type);
	id = le16_to_cpu(h->command_id);
	len = le16_to_cpu(h->length);
	seq = le16_to_cpu(h->sequence);
	if ((type & 0x7fff) != 0x0001 || len > BOOT_CHUNK_MAX ||
	    skb->len < sizeof(*h) + len)
		goto out;
	if (!pskb_may_pull(skb, sizeof(*h) + len))
		goto out;

	spin_lock_irqsave(&boot_lock, flags);
	if (id == boot_expect_id &&
	    (boot_expect_any_seq || seq == boot_expect_seq) &&
	    len == boot_expect_len) {
		boot_ack_id = id;
		boot_ack_seq = seq;
		boot_ack_len = len;
		if (len)
			memcpy(boot_ack_payload, skb->data + sizeof(*h), len);
		boot_ack_valid = true;
		wake_up_interruptible(&boot_wait);
	}
	spin_unlock_irqrestore(&boot_lock, flags);
out:
	consume_skb(skb);
	return NET_RX_SUCCESS;
}

static void inic_boot_set_expect(u16 id, u16 seq, u16 len, bool any_seq)
{
	unsigned long flags;

	spin_lock_irqsave(&boot_lock, flags);
	boot_expect_id = id;
	boot_expect_seq = seq;
	boot_expect_len = len;
	boot_expect_any_seq = any_seq;
	boot_ack_valid = false;
	spin_unlock_irqrestore(&boot_lock, flags);
}

static int inic_boot_wait(u16 id, u16 seq, const void *payload, u16 len,
			  int timeout_ms, bool any_seq)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);

	while (1) {
		unsigned long flags;
		bool match = false;
		long left;

		spin_lock_irqsave(&boot_lock, flags);
		if (boot_ack_valid) {
			match = boot_ack_id == id &&
				(boot_expect_any_seq || boot_ack_seq == seq) &&
				boot_ack_len == len &&
				(!len || !memcmp(boot_ack_payload, payload, len));
			boot_ack_valid = false;
		}
		spin_unlock_irqrestore(&boot_lock, flags);
		if (match)
			return 0;
		left = (long)(deadline - jiffies);
		if (left <= 0)
			return -ETIMEDOUT;
		if (wait_event_interruptible_timeout(boot_wait,
						     READ_ONCE(boot_ack_valid),
						     left) < 0)
			return -EINTR;
	}
}

static int inic_boot_tx(u16 id, u16 seq, const void *data, u16 len)
{
	struct sk_buff *skb;
	struct ethhdr *eth;
	struct inic_boot_hdr *h;
	int rc;

	skb = alloc_skb(ETH_HLEN + sizeof(*h) + len, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;
	eth = skb_put(skb, ETH_HLEN);
	eth_broadcast_addr(eth->h_dest);
	memcpy(eth->h_source, inic_boot_src, ETH_ALEN);
	eth->h_proto = htons(BOOT_ETHERTYPE);
	h = skb_put(skb, sizeof(*h) + len);
	memset(h, 0, sizeof(*h));
	h->magic = cpu_to_le32(BOOT_MAGIC);
	h->command_type = cpu_to_le16(0x0001);
	h->command_id = cpu_to_le16(id);
	h->length = cpu_to_le16(len);
	h->sequence = cpu_to_le16(seq);
	if (len && data)
		memcpy((u8 *)h + sizeof(*h), data, len);
	skb->dev = inic_dev;
	skb->protocol = htons(BOOT_ETHERTYPE);
	skb_reset_mac_header(skb);
	skb_reset_network_header(skb);
	mutex_lock(&inic_tx_lock);
	rc = dev_queue_xmit(skb);
	mutex_unlock(&inic_tx_lock);
	return (rc == NET_XMIT_SUCCESS || rc == NET_XMIT_DROP) ? 0 : -EIO;
}

static int inic_read_firmware(const char *path, u8 **out, size_t *out_len)
{
	struct file *f;
	loff_t size, pos = 0;
	ssize_t n;
	u8 *buf;
	u32 magic, body_size;

	f = filp_open(path, O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);
	size = i_size_read(file_inode(f));
	if (size < 40 || size > 8 * 1024 * 1024) {
		filp_close(f, NULL);
		return -EINVAL;
	}
	buf = kvmalloc(size, GFP_KERNEL);
	if (!buf) {
		filp_close(f, NULL);
		return -ENOMEM;
	}
	n = kernel_read(f, buf, size, &pos);
	filp_close(f, NULL);
	if (n != size) {
		kvfree(buf);
		return -EIO;
	}
	magic = get_unaligned_le32(buf + size - 40);
	body_size = get_unaligned_le32(buf + size - 4);
	if (magic != 0x18140801 || body_size != (u32)(size - 40)) {
		pr_err("%s: %s is not a Boot ROM image (magic %08x size %u/%lld)\n",
		       DRV_NAME, path, magic, body_size, (long long)(size - 40));
		kvfree(buf);
		return -EINVAL;
	}
	*out = buf;
	*out_len = size;
	return 0;
}

static int inic_gpio_setup(void)
{
	int rc;

	if (reset_gpio < 0 || boot_gpio_owned)
		return 0;
	rc = gpio_request(reset_gpio, "inic_reset");
	if (rc) {
		pr_err("%s: gpio_request(%d) failed: %d\n", DRV_NAME,
		       reset_gpio, rc);
		return rc;
	}
	rc = gpio_direction_output(reset_gpio, 0);
	if (rc) {
		gpio_free(reset_gpio);
		return rc;
	}
	boot_gpio_owned = true;
	return 0;
}

static int inic_upload_firmware(void)
{
	u8 *buf;
	size_t size, off;
	u16 seq = 0;
	int rc;

	if (!firmware)
		return 0;
	if (!netif_running(inic_dev)) {
		pr_err("%s: %s is down\n", DRV_NAME, inic_dev->name);
		return -ENETDOWN;
	}
	rc = inic_read_firmware(firmware, &buf, &size);
	if (rc)
		return rc;
	rc = inic_gpio_setup();
	if (rc) {
		kvfree(buf);
		return rc;
	}

	WRITE_ONCE(boot_uploading, true);
	inic_boot_set_expect(BOOT_CMD_NOTIFY, 0, 0, true);
	if (boot_gpio_owned) {
		gpio_set_value(reset_gpio, 0);
		msleep(1000);
		gpio_set_value(reset_gpio, 1);
	}
	pr_info("%s: waiting for BOOT_NOTIFY\n", DRV_NAME);
	rc = inic_boot_wait(BOOT_CMD_NOTIFY, 0, NULL, 0, 4000, true);
	if (rc) {
		pr_err("%s: no BOOT_NOTIFY (%d)\n", DRV_NAME, rc);
		goto out;
	}

	off = 0;
	while (off < size - 40) {
		u16 len = min_t(size_t, BOOT_CHUNK_MAX, size - 40 - off);
		int attempt;

		for (attempt = 0; attempt < 10; attempt++) {
			inic_boot_set_expect(BOOT_CMD_UPLOAD, seq, len, false);
			rc = inic_boot_tx(BOOT_CMD_UPLOAD, seq, buf + off, len);
			if (rc)
				break;
			rc = inic_boot_wait(BOOT_CMD_UPLOAD, seq, buf + off, len,
					    200, false);
			if (!rc)
				break;
		}
		if (rc) {
			pr_err("%s: UPLOAD seq %u failed: %d\n", DRV_NAME,
			       seq, rc);
			goto out;
		}
		off += len;
		seq++;
	}
	pr_info("%s: uploaded %zu bytes (%u chunks), starting firmware\n",
		DRV_NAME, size - 40, seq);
	rc = inic_boot_tx(BOOT_CMD_STARTUP, 0, NULL, 0);
	if (!rc)
		msleep(100);
out:
	WRITE_ONCE(boot_uploading, false);
	kvfree(buf);
	return rc;
}

static int inic_read_image(const char *path, u8 **out, size_t *out_len)
{
	struct file *f;
	loff_t size, pos = 0;
	ssize_t n;
	u8 *buf;

	f = filp_open(path, O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);
	size = i_size_read(file_inode(f));
	if (size < 40 || size > 8 * 1024 * 1024) {
		filp_close(f, NULL);
		return -EINVAL;
	}
	buf = kvmalloc(size, GFP_KERNEL);
	if (!buf) {
		filp_close(f, NULL);
		return -ENOMEM;
	}
	n = kernel_read(f, buf, size, &pos);
	filp_close(f, NULL);
	if (n != size) {
		kvfree(buf);
		return -EIO;
	}
	if (memcmp(buf, "INICIMG1", 8) != 0) {
		pr_err("%s: %s is not an INICIMG1 image\n", DRV_NAME, path);
		kvfree(buf);
		return -EINVAL;
	}
	*out = buf;
	*out_len = size;
	return 0;
}

static int inic_upload_image(void)
{
	u8 *buf = NULL, *req = NULL, *rsp = NULL;
	size_t size = 0, off;
	u32 rsp_len, total;
	int rc, attempt;

	if (!image)
		return 0;
	rc = inic_read_image(image, &buf, &size);
	if (rc) {
		pr_err("%s: cannot read image %s: %d\n", DRV_NAME, image, rc);
		return rc;
	}
	if (size > INIC_IMG_STAGE_MAX) {
		pr_err("%s: image too large: %zu > %u\n", DRV_NAME, size,
		       INIC_IMG_STAGE_MAX);
		rc = -EFBIG;
		goto out;
	}
	total = (u32)size;
	req = kmalloc(INIC_MAX_PAYLOAD, GFP_KERNEL);
	rsp = kmalloc(INIC_MAX_PAYLOAD, GFP_KERNEL);
	if (!req || !rsp) {
		rc = -ENOMEM;
		goto out;
	}

	pr_info("%s: sending image %s (%u bytes)\n", DRV_NAME, image, total);
	inic_put_le32(req, total);
	for (attempt = 0; attempt < 40; attempt++) {
		rsp_len = 0;
		rc = inic_request(INIC_MSG_IMG_START, req,
				  sizeof(struct inic_img_start),
				  rsp, &rsp_len, NULL, 100);
		if (!rc)
			break;
		msleep(50);
	}
	if (rc) {
		pr_err("%s: no answer to IMG_START: %d\n", DRV_NAME, rc);
		goto out;
	}
	if (rsp_len < sizeof(struct inic_img_start_rsp)) {
		rc = -EPROTO;
		goto out;
	}
	if (inic_get_le32(rsp + 0) != total ||
	    inic_get_le32(rsp + 4) < total ||
	    inic_get_le32(rsp + 8) != 0) {
		pr_err("%s: IMG_START rejected (status %d, max %u)\n", DRV_NAME,
		       (s32)inic_get_le32(rsp + 8), inic_get_le32(rsp + 4));
		rc = -EINVAL;
		goto out;
	}

	off = 0;
	while (off < size) {
		u32 clen = (u32)min_t(size_t,
			INIC_MAX_PAYLOAD - sizeof(struct inic_img_chunk),
			size - off);

		inic_put_le32(req + 0, (u32)off);
		inic_put_le32(req + 4, clen);
		memcpy(req + sizeof(struct inic_img_chunk), buf + off, clen);
		for (attempt = 0; attempt < 10; attempt++) {
			u32 ack_off, ack_len;
			s32 status;

			rsp_len = 0;
			rc = inic_request(INIC_MSG_IMG_DATA, req,
					  sizeof(struct inic_img_chunk) + clen,
					  rsp, &rsp_len, NULL, 200);
			if (rc)
				continue;
			if (rsp_len < sizeof(struct inic_img_ack)) {
				rc = -EPROTO;
				break;
			}
			ack_off = inic_get_le32(rsp + 0);
			ack_len = inic_get_le32(rsp + 4);
			status = (s32)inic_get_le32(rsp + 8);
			if (status) {
				rc = -EIO;
				break;
			}
			if (ack_off != off || ack_len != clen) {
				rc = -EPROTO;
				break;
			}
			break;
		}
		if (rc) {
			pr_err("%s: IMG_DATA at %zu failed: %d\n",
			       DRV_NAME, off, rc);
			goto out;
		}
		off += clen;
	}

	rsp_len = 0;
	rc = inic_request(INIC_MSG_IMG_END, NULL, 0, rsp, &rsp_len, NULL, 3000);
	if (rc) {
		pr_err("%s: no answer to IMG_END: %d\n", DRV_NAME, rc);
		goto out;
	}
	if (rsp_len < sizeof(struct inic_img_result)) {
		rc = -EPROTO;
		goto out;
	}
	if (inic_get_le32(rsp + 0) != 0) {
		pr_err("%s: image unpack failed: status %d\n", DRV_NAME,
		       (s32)inic_get_le32(rsp + 0));
		rc = -EINVAL;
		goto out;
	}
	pr_info("%s: image ready: entry=%08x load=%08x raw=%u crc=%08x\n",
		DRV_NAME, inic_get_le32(rsp + 4), inic_get_le32(rsp + 8),
		inic_get_le32(rsp + 12), inic_get_le32(rsp + 16));
out:
	kfree(rsp);
	kfree(req);
	kvfree(buf);
	return rc;
}

static int inic_upload_eeprom(void)
{
	struct file *f;
	loff_t size, pos = 0;
	ssize_t n;
	u8 *buf;
	u8 rsp[8];
	u32 rsp_len = 0;
	u16 flags = 0;
	int rc, attempt;

	if (!eeprom)
		return 0;
	f = filp_open(eeprom, O_RDONLY, 0);
	if (IS_ERR(f)) {
		pr_err("%s: cannot open eeprom %s: %ld\n", DRV_NAME, eeprom,
		       PTR_ERR(f));
		return PTR_ERR(f);
	}
	size = i_size_read(file_inode(f));
	if (size != INIC_WIFI_EEPROM_SIZE) {
		filp_close(f, NULL);
		pr_err("%s: %s is not %u bytes\n", DRV_NAME, eeprom,
		       INIC_WIFI_EEPROM_SIZE);
		return -EINVAL;
	}
	buf = kmalloc(size, GFP_KERNEL);
	if (!buf) {
		filp_close(f, NULL);
		return -ENOMEM;
	}
	n = kernel_read(f, buf, size, &pos);
	filp_close(f, NULL);
	if (n != size) {
		kfree(buf);
		return -EIO;
	}
	for (attempt = 0; attempt < 40; attempt++) {
		rsp_len = 0;
		flags = 0;
		rc = inic_request(INIC_MSG_EEPROM, buf,
				  INIC_WIFI_EEPROM_SIZE, rsp, &rsp_len,
				  &flags, 100);
		if (!rc)
			break;
		msleep(50);
	}
	if (rc) {
		pr_err("%s: EEPROM upload failed: %d\n", DRV_NAME, rc);
	} else if (flags & INIC_F_ERR) {
		pr_err("%s: EEPROM rejected by firmware\n", DRV_NAME);
		rc = -EINVAL;
	} else {
		pr_info("%s: eeprom loaded (%u bytes, chip id 0x%04x)\n",
			DRV_NAME, INIC_WIFI_EEPROM_SIZE,
			inic_get_le16(buf));
	}
	kfree(buf);
	return rc;
}

static void inic_fail_cleanup(void)
{
	inic_cfg_exit();
	if (sta_dev) {
		unregister_netdev(sta_dev);
		sta_dev = NULL;
	}
	cancel_work_sync(&sta_tx_work);
	skb_queue_purge(&sta_txq);
	misc_deregister(&inic_misc);
	dev_remove_pack(&inic_boot_ptype);
	dev_remove_pack(&inic_ptype);
	skb_queue_purge(&rx_queue);
	if (boot_gpio_owned) {
		gpio_set_value(reset_gpio, 1);
		gpio_free(reset_gpio);
		boot_gpio_owned = false;
	}
	if (inic_dev && inic_dev_mtu_saved >= 0) {
		rtnl_lock();
		dev_set_mtu(inic_dev, inic_dev_mtu_saved);
		rtnl_unlock();
		inic_dev_mtu_saved = -1;
	}
	dev_put(inic_dev);
	inic_dev = NULL;
}

static int __init inic_dbg_init(void)
{
	int rc;

	skb_queue_head_init(&rx_queue);
	skb_queue_head_init(&sta_txq);
	INIT_WORK(&sta_tx_work, sta_tx_work_func);

	inic_dev = dev_get_by_name(&init_net, ifname);
	if (!inic_dev) {
		pr_err("%s: interface %s not found\n", DRV_NAME, ifname);
		return -ENODEV;
	}
	if (inic_dev->mtu < INIC_IF_MTU) {
		int old_mtu = inic_dev->mtu;

		rtnl_lock();
		if (dev_set_mtu(inic_dev, INIC_IF_MTU) == 0)
			inic_dev_mtu_saved = old_mtu;
		else
			pr_warn("%s: could not raise %s MTU to %d\n",
				DRV_NAME, inic_dev->name, INIC_IF_MTU);
		rtnl_unlock();
	}

	inic_ptype.type = htons(INIC_ETHERTYPE);
	inic_ptype.dev = inic_dev;
	inic_ptype.func = inic_rx;
	dev_add_pack(&inic_ptype);

	inic_boot_ptype.type = htons(BOOT_ETHERTYPE);
	inic_boot_ptype.dev = inic_dev;
	inic_boot_ptype.func = inic_boot_rx;
	dev_add_pack(&inic_boot_ptype);

	rc = misc_register(&inic_misc);
	if (rc) {
		dev_remove_pack(&inic_boot_ptype);
		dev_remove_pack(&inic_ptype);
		dev_put(inic_dev);
		inic_dev = NULL;
		return rc;
	}

	pr_info("%s: loaded on %s, ethertype 0x%04x\n",
		DRV_NAME, inic_dev->name, INIC_ETHERTYPE);

	rc = sta_netdev_init();
	if (rc) {
		pr_err("%s: station netdev failed: %d\n", DRV_NAME, rc);
		inic_fail_cleanup();
		return rc;
	}
	rc = inic_upload_firmware();
	if (rc) {
		pr_err("%s: firmware upload failed: %d\n", DRV_NAME, rc);
		inic_fail_cleanup();
		return rc;
	}
	rc = inic_upload_image();
	if (rc) {
		pr_err("%s: image upload failed: %d\n", DRV_NAME, rc);
		inic_fail_cleanup();
		return rc;
	}
	rc = inic_upload_eeprom();
	if (rc) {
		pr_err("%s: eeprom upload failed: %d\n", DRV_NAME, rc);
		inic_fail_cleanup();
		return rc;
	}
	if (mcu2) {
		rc = inic_cfg_upload_mcu2();
		if (rc) {
			pr_err("%s: radio1 MCU firmware upload failed: %d\n",
			       DRV_NAME, rc);
			inic_fail_cleanup();
			return rc;
		}
	}
	if (eeprom2) {
		rc = inic_cfg_upload_eeprom2();
		if (rc) {
			pr_err("%s: radio1 EEPROM upload failed: %d\n",
			       DRV_NAME, rc);
			inic_fail_cleanup();
			return rc;
		}
	}
	rc = inic_cfg_init();
	if (rc) {
		pr_err("%s: cfg80211 init failed: %d\n", DRV_NAME, rc);
		inic_fail_cleanup();
		return rc;
	}
	if (eeprom) {
		rc = inic_cfg_radio_init(0);
		if (rc) {
			pr_err("%s: radio0 init failed: %d\n", DRV_NAME, rc);
			inic_fail_cleanup();
			return rc;
		}
	}
	if (eeprom2 && mcu2) {
		rc = inic_cfg_radio_init(1);
		if (rc) {
			pr_err("%s: radio1 init failed: %d\n", DRV_NAME, rc);
			inic_fail_cleanup();
			return rc;
		}
	}
	return 0;
}

static void __exit inic_dbg_exit(void)
{
	inic_cfg_exit();
	if (sta_dev) {
		unregister_netdev(sta_dev);
		sta_dev = NULL;
	}
	cancel_work_sync(&sta_tx_work);
	skb_queue_purge(&sta_txq);
	misc_deregister(&inic_misc);
	dev_remove_pack(&inic_boot_ptype);
	dev_remove_pack(&inic_ptype);
	skb_queue_purge(&rx_queue);
	if (boot_gpio_owned) {
		gpio_set_value(reset_gpio, 1);
		gpio_free(reset_gpio);
		boot_gpio_owned = false;
	}
	if (inic_dev && inic_dev_mtu_saved >= 0) {
		rtnl_lock();
		dev_set_mtu(inic_dev, inic_dev_mtu_saved);
		rtnl_unlock();
		inic_dev_mtu_saved = -1;
	}
	if (inic_dev)
		dev_put(inic_dev);
	pr_info("%s: unloaded (rx=%d dropped=%d)\n",
		DRV_NAME, atomic_read(&rx_frames), atomic_read(&rx_dropped));
}

module_init(inic_dbg_init);
module_exit(inic_dbg_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Easybox 904 xDSL open iNIC project");
MODULE_DESCRIPTION("Open iNIC debug transport driver");
