/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal Ralink RT3883 Frame Engine (FE/PDMA) transport for the open iNIC
 * debug firmware. Polling only, no interrupts.
 *
 *   FE base       0x10100000 (uncached 0xb0100000)
 *   GDMA1/GDMA2   MAC and forwarding configuration
 *   PDMA          0x100: TX/RX descriptor rings
 *
 * Only 802.3 frames with INIC_ETHERTYPE are handled. Descriptor rings and
 * packet buffers are accessed through the KSEG1 uncached alias so no cache
 * maintenance is needed.
 */
#include "inic_proto.h"
#include "inic_types.h"
#include "proto.h"

#define KSEG1_BASE 0xA0000000u
#define PHYS_MASK  0x1FFFFFFFu
#define UNCACHED(a) ((void *)(KSEG1_BASE | ((inic_u32)(a) & PHYS_MASK)))

#define FE_BASE    0x10100000u
#define SYS_BASE   0x10000000u

#define FE_REG(off)   ((volatile inic_u32 *)(KSEG1_BASE | (FE_BASE + (off))))
#define SYS_REG(off)  ((volatile inic_u32 *)(KSEG1_BASE | (SYS_BASE + (off))))

/* FE registers used here. */
#define FE_MDIO_ACCESS      0x0000
#define FE_MDIO_CFG         0x0004
#define FE_FE_GLO_CFG       0x0008
#define FE_FE_RST_GL        0x000c
#define FE_FE_INT_STATUS    0x0010
#define FE_FE_INT_ENABLE    0x0014
#define FE_MDIO_CFG2        0x0018

#define FE_GDMA1_FWD_CFG    0x0020
#define FE_GDMA1_MAC_ADRL   0x002c
#define FE_GDMA1_MAC_ADRH   0x0030
#define FE_GDMA2_FWD_CFG    0x0060
#define FE_GDMA2_MAC_ADRL   0x006c
#define FE_GDMA2_MAC_ADRH   0x0070

#define FE_PSE_FQ_CFG       0x0040
#define FE_CDMA_CSG_CFG     0x0080

#define FE_PDMA_GLO_CFG     0x0100
#define FE_PDMA_RST_CFG     0x0104
#define FE_TX_BASE_PTR0     0x0110
#define FE_TX_MAX_CNT0      0x0114
#define FE_TX_CTX_IDX0      0x0118
#define FE_TX_DTX_IDX0      0x011c
#define FE_RX_BASE_PTR0     0x0130
#define FE_RX_MAX_CNT0      0x0134
#define FE_RX_CALC_IDX0     0x0138
#define FE_RX_DRX_IDX0      0x013c

#define FE_RX_DMA_EN        0x00000004u
#define FE_TX_DMA_EN        0x00000001u
#define FE_TX_WB_DDONE      0x00000040u
#define FE_PDMA_SIZE_8DW    0x00000010u
#define FE_PST_DRX_IDX0     0x00010000u
#define FE_PST_DTX_IDX0     0x00000001u

/* Descriptor bits. */
#define RX_DMA_DONE         0x80000000u
#define RX_DMA_LSO          0x40000000u
#define TX_DMA_DONE         0x80000000u
#define TX_DMA_LS0          0x40000000u
#define TX_DMA_LEN_SHIFT    16
#define TX_DMA_LEN_MASK     0x3fff0000u

#define RING_SIZE           32u
#define RX_BUF_SIZE         2048u
#define TX_BUF_SIZE         2048u

struct fe_desc {
	inic_u32 d0;
	inic_u32 d1;
	inic_u32 d2;
	inic_u32 d3;
} __attribute__((packed, aligned(16)));

static struct fe_desc rx_ring[RING_SIZE] __attribute__((aligned(64)));
static struct fe_desc tx_ring[RING_SIZE] __attribute__((aligned(64)));
static inic_u8 rx_buf[RING_SIZE][RX_BUF_SIZE] __attribute__((aligned(64)));
static inic_u8 tx_buf[TX_BUF_SIZE] __attribute__((aligned(64)));

static const inic_u8 fw_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
static const inic_u8 bcast_mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static inic_u32 tx_next;   /* next descriptor index to give to hardware */
static inic_u32 rx_calc;   /* last processed RX descriptor index */

static inline void fe_wr(inic_u32 off, inic_u32 val)
{
	*FE_REG(off) = val;
}

static inline inic_u32 fe_rd(inic_u32 off)
{
	return *FE_REG(off);
}

static void mdelay(inic_u32 n)
{
	volatile inic_u32 i;
	for (i = 0; i < n; i++)
		__asm__ __volatile__("nop");
}

static void init_desc_rings(void)
{
	volatile struct fe_desc *rxd = (volatile struct fe_desc *)UNCACHED(rx_ring);
	volatile struct fe_desc *txd = (volatile struct fe_desc *)UNCACHED(tx_ring);
	inic_u32 i;

	for (i = 0; i < RING_SIZE; i++) {
		rxd[i].d0 = (inic_u32)rx_buf[i] & PHYS_MASK;
		rxd[i].d1 = RX_DMA_LSO;
		rxd[i].d2 = 0;
		rxd[i].d3 = 0;

		txd[i].d0 = 0;
		txd[i].d1 = TX_DMA_DONE | TX_DMA_LS0;
		txd[i].d2 = 0;
		txd[i].d3 = 0x01030000u;
	}
}

void inic_arch_init(void)
{
	inic_u32 rst, v, rev, mdio_cfg;

	/* Bring up FE reset via the SoC reset controller (bit 21). */
	rst = *SYS_REG(0x34);
	*SYS_REG(0x34) = rst | (1u << 21);
	mdelay(20000);
	*SYS_REG(0x34) = rst & ~(1u << 21);
	mdelay(30000);

	/* Global FE reset pulse. */
	v = fe_rd(FE_FE_RST_GL);
	fe_wr(FE_FE_RST_GL, v | 1u);
	mdelay(10000);
	fe_wr(FE_FE_RST_GL, v & ~1u);
	mdelay(10000);

	/* Reset TX/RX DMA indices. */
	fe_wr(FE_PDMA_RST_CFG, fe_rd(FE_PDMA_RST_CFG) |
				FE_PST_DRX_IDX0 | FE_PST_DTX_IDX0);
	mdelay(10000);

	/* RGMII / MDIO setup, same values as the vendor firmware init. */
	rev = *SYS_REG(0x10) & 0x0f;
	if (rev == 5 || rev == 6)
		mdio_cfg = 0x0101bc45u;
	else
		mdio_cfg = 0x0101dc45u;
	fe_wr(FE_MDIO_CFG, mdio_cfg);
	fe_wr(FE_MDIO_CFG2, 0x02017c45u);

	/* MAC address for both GDMA ports. */
	v = ((inic_u32)fw_mac[0] << 8) | fw_mac[1];
	fe_wr(FE_GDMA1_MAC_ADRH, v);
	fe_wr(FE_GDMA2_MAC_ADRH, v);
	v = ((inic_u32)fw_mac[2] << 24) | ((inic_u32)fw_mac[3] << 16) |
	    ((inic_u32)fw_mac[4] << 8) | fw_mac[5];
	fe_wr(FE_GDMA1_MAC_ADRL, v);
	fe_wr(FE_GDMA2_MAC_ADRL, v);

	/*
	 * Route everything to the CPU (no switch). Enable jumbo frames so
	 * protocol frames up to INIC_MAX_PAYLOAD fit: bit 19 JMB_EN, bits
	 * 31:28 JMB_LEN = 2 (2048-byte RX buffers).
	 */
	v = fe_rd(FE_GDMA1_FWD_CFG);
	v &= ~0x0000ffffu;
	v = (v & ~0xf0000000u) | (2u << 28) | (1u << 19);
	fe_wr(FE_GDMA1_FWD_CFG, v);
	fe_wr(FE_GDMA2_FWD_CFG, fe_rd(FE_GDMA2_FWD_CFG) & ~0x0000ffffu);
	/* No checksum offload. */
	fe_wr(FE_CDMA_CSG_CFG, fe_rd(FE_CDMA_CSG_CFG) & ~7u);
	fe_wr(FE_PSE_FQ_CFG, 0xff908000u);

	init_desc_rings();
	tx_next = 0;
	rx_calc = RING_SIZE - 1;

	/* Program DMA rings. */
	fe_wr(FE_TX_BASE_PTR0, (inic_u32)tx_ring & PHYS_MASK);
	fe_wr(FE_TX_MAX_CNT0, RING_SIZE);
	fe_wr(FE_TX_CTX_IDX0, 0);
	fe_wr(FE_RX_BASE_PTR0, (inic_u32)rx_ring & PHYS_MASK);
	fe_wr(FE_RX_MAX_CNT0, RING_SIZE);
	fe_wr(FE_RX_CALC_IDX0, RING_SIZE - 1);
	fe_wr(FE_PDMA_RST_CFG, FE_PST_DRX_IDX0 | FE_PST_DTX_IDX0);

	/* Clear pending interrupts, keep FE interrupts off (polling). */
	fe_wr(FE_FE_INT_ENABLE, 0);
	fe_wr(FE_FE_INT_STATUS, fe_rd(FE_FE_INT_STATUS));

	/* Enable TX and RX DMA. */
	fe_wr(FE_PDMA_GLO_CFG, FE_TX_WB_DDONE | FE_RX_DMA_EN |
		FE_TX_DMA_EN | FE_PDMA_SIZE_8DW);
	__asm__ __volatile__("sync" ::: "memory");
}

int inic_arch_send(void *ctx, const inic_u8 *data, inic_u32 len)
{
	volatile struct fe_desc *txd;
	volatile inic_u8 *buf = (volatile inic_u8 *)UNCACHED(tx_buf);
	inic_u32 idx, total, i;

	(void)ctx;
	if (!data || len > TX_BUF_SIZE - 14)
		return -1;

	total = len + 14;
	/* Ethernet header: broadcast destination, firmware MAC, INIC ethertype. */
	for (i = 0; i < 6; i++)
		buf[i] = bcast_mac[i];
	for (i = 0; i < 6; i++)
		buf[6 + i] = fw_mac[i];
	buf[12] = (INIC_ETHERTYPE >> 8) & 0xff;
	buf[13] = INIC_ETHERTYPE & 0xff;
	for (i = 0; i < len; i++)
		buf[14 + i] = data[i];

	/* Pad to minimum 60 bytes (without FCS). */
	while (total < 60) {
		buf[total] = 0;
		total++;
	}

	idx = tx_next;
	txd = (volatile struct fe_desc *)UNCACHED(tx_ring);
	txd[idx].d0 = (inic_u32)tx_buf & PHYS_MASK;
	txd[idx].d1 = ((total & 0x3fff) << TX_DMA_LEN_SHIFT) | TX_DMA_LS0;
	txd[idx].d2 = 0;
	txd[idx].d3 = 0x01030000u;

	tx_next = (idx + 1) & (RING_SIZE - 1);
	__asm__ __volatile__("sync" ::: "memory");
	fe_wr(FE_TX_CTX_IDX0, tx_next);

	/* Wait until hardware consumes this descriptor. */
	for (i = 0; i < 1000000; i++) {
		if (fe_rd(FE_TX_DTX_IDX0) == tx_next)
			return 0;
	}
	return -1;
}

int inic_arch_poll(struct inic_proto *p)
{
	inic_u32 loop = 0;

	while (loop++ < RING_SIZE) {
		volatile struct fe_desc *rxd;
		volatile inic_u8 *data;
		inic_u32 idx, d1, plen;

		idx = (rx_calc + 1) & (RING_SIZE - 1);
		rxd = (volatile struct fe_desc *)UNCACHED(rx_ring);
		d1 = rxd[idx].d1;
		if (!(d1 & RX_DMA_DONE))
			break;

		plen = (d1 & TX_DMA_LEN_MASK) >> TX_DMA_LEN_SHIFT;
		data = (volatile inic_u8 *)UNCACHED(rx_buf[idx]);
		if (plen >= 14 && plen <= RX_BUF_SIZE &&
		    data[12] == ((INIC_ETHERTYPE >> 8) & 0xff) &&
		    data[13] == (INIC_ETHERTYPE & 0xff))
			inic_proto_handle(p, (const inic_u8 *)(data + 14),
					  plen - 14);

		/* Give the descriptor back to hardware. */
		rxd[idx].d1 = RX_DMA_LSO;
		rxd[idx].d2 = 0;
		rxd[idx].d3 = 0;
		rx_calc = idx;
		__asm__ __volatile__("sync" ::: "memory");
		fe_wr(FE_RX_CALC_IDX0, rx_calc);
	}
	return 0;
}
