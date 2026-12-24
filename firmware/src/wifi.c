/* SPDX-License-Identifier: GPL-2.0 */
/*
 * RT3883 integrated Wi-Fi MAC/BBP/RF bring-up.
 *
 * The MAC register window is at physical 0x10180000 and the EEPROM image
 * is mapped at 0x1F040000. Both are accessed through the uncached KSEG1
 * alias, so no cache maintenance is needed.
 *
 * The register accesses and the initialisation sequence follow the
 * mainline Linux rt2800soc/rt2800lib driver (RT3883 + RF3853). The vendor
 * driver was only used to confirm the hardware layout.
 */
#include "wifi.h"
#include "rt2800_regs.h"
#include "wifi_calc.h"
#include "util.h"

#define KSEG1_BASE 0xA0000000u
#define PHYS_MASK  0x1FFFFFFFu
#define UNCACHED(a) ((void *)(KSEG1_BASE | ((inic_u32)(a) & PHYS_MASK)))

/* MAC CSR registers (offsets from INIC_WIFI_MAC_BASE). */
#define REG_WPDMA_GLO_CFG   0x0208u
#define REG_WPDMA_RST_IDX   0x020cu
#define REG_PBF_SYS_CTRL    0x0400u
#define REG_RF_CSR_CFG      0x0500u
#define REG_MAC_SYS_CTRL    0x1004u
#define REG_BBP_CSR_CFG     0x101cu
#define REG_MAC_ADDR_DW0    0x1008u
#define REG_MAC_ADDR_DW1    0x100cu
#define REG_MAC_BSSID_DW0   0x1010u
#define REG_MAC_BSSID_DW1   0x1014u
#define REG_MAC_STATUS_CFG  0x1200u
#define REG_PWR_PIN_CFG     0x1204u
#define REG_H2M_MAILBOX_CSR 0x7010u
#define REG_H2M_BBP_AGENT   0x7028u
#define REG_INT_SOURCE_CSR  0x0200u
#define REG_DELAY_INT_CFG   0x0210u
#define REG_TX_BASE_PTR2    0x0250u
#define REG_TX_MAX_CNT2     0x0254u
#define REG_TX_CTX_IDX2     0x0258u
#define REG_TX_DTX_IDX2     0x025cu
#define REG_RX_BASE_PTR     0x0290u
#define REG_RX_MAX_CNT      0x0294u
#define REG_RX_CRX_IDX      0x0298u
#define REG_RX_DRX_IDX      0x029cu
#define REG_TX_STA_FIFO     0x1718u
#define REG_TSF_TIMER_DW0   0x111cu
#define REG_TBTT_TIMER      0x1124u

/* MAC_SYS_CTRL fields. */
#define MAC_SYS_CTRL_RESET_CSR  0x00000001u
#define MAC_SYS_CTRL_RESET_BBP  0x00000002u
#define MAC_SYS_CTRL_ENABLE_TX  0x00000004u
#define MAC_SYS_CTRL_ENABLE_RX  0x00000008u

/* WPDMA_GLO_CFG fields. */
#define WPDMA_GLO_CFG_ENABLE_TX_DMA 0x00000001u
#define WPDMA_GLO_CFG_TX_DMA_BUSY   0x00000002u
#define WPDMA_GLO_CFG_ENABLE_RX_DMA 0x00000004u
#define WPDMA_GLO_CFG_RX_DMA_BUSY   0x00000008u
#define WPDMA_GLO_CFG_BURST_SIZE    0x00000030u
#define WPDMA_GLO_CFG_TX_WRITEBACK  0x00000040u
#define WPDMA_GLO_CFG_BIG_ENDIAN    0x00000080u
#define WPDMA_GLO_CFG_RX_HDR_SCATTER 0x0000ff00u
#define WPDMA_GLO_CFG_HDR_SEG_LEN   0xffff0000u
#define TX_STA_FIFO_VALID           0x00000001u

/* WPDMA_RST_IDX: reset all TX queues and the RX queue. */
#define WPDMA_RST_IDX_ALL 0x0001003fu

/* BBP_CSR_CFG fields. */
#define BBP_CSR_CFG_VALUE        0x000000ffu
#define BBP_CSR_CFG_REGNUM       0x0000ff00u
#define BBP_CSR_CFG_READ_CONTROL 0x00010000u
#define BBP_CSR_CFG_BUSY         0x00020000u
#define BBP_CSR_CFG_BBP_RW_MODE  0x00080000u

/* RF_CSR_CFG fields. */
#define RF_CSR_CFG_DATA    0x000000ffu
#define RF_CSR_CFG_REGNUM  0x00003f00u
#define RF_CSR_CFG_WRITE   0x00010000u
#define RF_CSR_CFG_BUSY    0x00020000u

/* MAC_STATUS_CFG fields. */
#define MAC_STATUS_BBP_RF_BUSY 0x00000003u

/* RFCSR fields used during initialisation. */
#define RFCSR1_RF_BLOCK_EN 0x01u
#define RFCSR1_PLL_PD      0x02u
#define RFCSR1_RX0_PD      0x04u
#define RFCSR1_TX0_PD      0x08u
#define RFCSR1_RX1_PD      0x10u
#define RFCSR1_TX1_PD      0x20u
#define RFCSR1_RX2_PD      0x40u
#define RFCSR1_TX2_PD      0x80u
#define RFCSR2_RESCAL_BP   0x40u
#define RFCSR2_RESCAL_EN   0x80u
#define RFCSR3_VCOCAL_EN   0x80u
#define RFCSR17_CODE_MASK  0x7fu
#define RFCSR36_RF_BS      0x80u

/* Registers used for channel tuning. */
#define REG_TX_PIN_CFG      0x1328u
#define REG_TX_PWR_CFG_0    0x1314u
#define REG_TX_BAND_CFG     0x132cu
#define REG_CH_IDLE_STA     0x1130u
#define REG_CH_BUSY_STA     0x1134u
#define REG_CH_BUSY_STA_SEC 0x1138u

/* EEPROM word indices of the extended map used by RT3883. */
#define EEPROM_W_NIC_CONF0      0x1au
#define EEPROM_W_NIC_CONF1      0x1bu
#define EEPROM_W_FREQ           0x22u
#define EEPROM_W_LNA            0x26u
#define EEPROM_W_EXT_LNA2       0x27u
#define EEPROM_W_TXPOWER_BG1    0x30u
#define EEPROM_W_TXPOWER_BG2    0x37u
#define EEPROM_W_EXT_TXPOWER_BG3 0x3eu
#define EEPROM_W_TXPOWER_A1     0x4bu
#define EEPROM_W_TXPOWER_A2     0x65u
#define EEPROM_W_EXT_TXPOWER_A3 0x7fu
#define EEPROM_W_TXPOWER_BYRATE 0xa0u

#define WIFI_BUSY_COUNT 100u
#define WIFI_BUSY_DELAY 100u

#define WIFI_TX_RING 4u
#define WIFI_RX_RING 8u
#define WIFI_TX_BUF_SIZE 2048u
#define WIFI_RX_BUF_SIZE 2048u
#define WIFI_RX_WI_SIZE 20u

static inic_u8 wifi_eeprom[INIC_WIFI_EEPROM_SIZE];
static inic_u32 wifi_eeprom_loaded;
static inic_u32 wifi_inited;
static inic_s32 wifi_init_status;
static inic_u32 wifi_bbp_version;
static inic_u32 wifi_rfcsr0;
static inic_u32 wifi_rfcsr1;
static inic_u32 wifi_mac_status;
static inic_u32 wifi_channel;
static inic_u32 wifi_width;
static inic_u32 wifi_rfcsr8;
static inic_u32 wifi_rfcsr9;
static inic_u32 wifi_bbp66;

/* DMA rings and buffers. They are accessed only through KSEG1. */
static inic_u32 wifi_tx_desc[WIFI_TX_RING][4] __attribute__((aligned(64)));
static inic_u8 wifi_tx_wi[WIFI_TX_RING][16] __attribute__((aligned(16)));
static inic_u8 wifi_tx_buf[WIFI_TX_RING][WIFI_TX_BUF_SIZE] __attribute__((aligned(16)));
static inic_u32 wifi_rx_desc[WIFI_RX_RING][4] __attribute__((aligned(64)));
static inic_u8 wifi_rx_buf[WIFI_RX_RING][WIFI_RX_BUF_SIZE] __attribute__((aligned(16)));
static inic_u32 wifi_tx_idx;
static inic_u32 wifi_rx_idx;

static void wifi_delay(volatile inic_u32 n)
{
	while (n--)
		__asm__ __volatile__("" ::: "memory");
}

static void wifi_delay_us(unsigned int us)
{
	wifi_delay(us * 100u);
}

inic_u32 inic_wifi_reg_read(inic_u32 off)
{
	return *(volatile inic_u32 *)UNCACHED(INIC_WIFI_MAC_BASE + off);
}

void inic_wifi_reg_write(inic_u32 off, inic_u32 val)
{
	*(volatile inic_u32 *)UNCACHED(INIC_WIFI_MAC_BASE + off) = val;
}

/* Low 32 bits of the MAC TSF timer in microseconds. */
inic_u32 inic_wifi_tsf(void)
{
	if (!wifi_inited)
		return 0;
	return inic_wifi_reg_read(REG_TSF_TIMER_DW0);
}

/* Time left until the next TBTT, in microseconds (units are 1/16 TU). */
inic_u32 inic_wifi_tbtt_us(void)
{
	if (!wifi_inited)
		return 0;
	return inic_wifi_reg_read(REG_TBTT_TIMER) * 64u;
}

inic_u8 inic_wifi_eeprom_read8(inic_u32 off)
{
	return *(volatile inic_u8 *)UNCACHED(INIC_WIFI_EEPROM_BASE + off);
}

int inic_wifi_set_eeprom(const inic_u8 *data, inic_u32 len)
{
	if (!data || len != INIC_WIFI_EEPROM_SIZE)
		return -1;
	inic_memcpy(wifi_eeprom, data, len);
	wifi_eeprom_loaded = 1;
	return 0;
}

/* Return 0 when (reg & mask) equals want, -1 on timeout. */
static int wifi_wait_reg(inic_u32 off, inic_u32 mask, inic_u32 want)
{
	inic_u32 i;

	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		if ((inic_wifi_reg_read(off) & mask) == want)
			return 0;
		wifi_delay(WIFI_BUSY_DELAY);
	}
	return -1;
}

static void wifi_bbp_write(inic_u8 word, inic_u8 value)
{
	if (wifi_wait_reg(REG_BBP_CSR_CFG, BBP_CSR_CFG_BUSY, 0))
		return;
	inic_wifi_reg_write(REG_BBP_CSR_CFG,
		BBP_CSR_CFG_BBP_RW_MODE | BBP_CSR_CFG_BUSY |
		((inic_u32)word << 8) | value);
}

static inic_u8 wifi_bbp_read(inic_u8 word)
{
	inic_u32 reg;

	if (wifi_wait_reg(REG_BBP_CSR_CFG, BBP_CSR_CFG_BUSY, 0))
		return 0xff;
	inic_wifi_reg_write(REG_BBP_CSR_CFG,
		BBP_CSR_CFG_BBP_RW_MODE | BBP_CSR_CFG_BUSY |
		BBP_CSR_CFG_READ_CONTROL | ((inic_u32)word << 8));
	if (wifi_wait_reg(REG_BBP_CSR_CFG, BBP_CSR_CFG_BUSY, 0))
		return 0xff;
	reg = inic_wifi_reg_read(REG_BBP_CSR_CFG);
	return (inic_u8)(reg & BBP_CSR_CFG_VALUE);
}

static void wifi_rfcsr_write(inic_u8 word, inic_u8 value)
{
	if (wifi_wait_reg(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0))
		return;
	inic_wifi_reg_write(REG_RF_CSR_CFG,
		RF_CSR_CFG_WRITE | RF_CSR_CFG_BUSY |
		((inic_u32)(word & 0x3f) << 8) | value);
	wifi_wait_reg(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0);
}

static inic_u8 wifi_rfcsr_read(inic_u8 word)
{
	inic_u32 reg;

	if (wifi_wait_reg(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0))
		return 0xff;
	inic_wifi_reg_write(REG_RF_CSR_CFG,
		RF_CSR_CFG_BUSY | ((inic_u32)(word & 0x3f) << 8));
	if (wifi_wait_reg(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0))
		return 0xff;
	reg = inic_wifi_reg_read(REG_RF_CSR_CFG);
	return (inic_u8)(reg & RF_CSR_CFG_DATA);
}

static void wifi_rf_init_calibration(inic_u8 reg)
{
	inic_u8 value;

	value = wifi_rfcsr_read(reg);
	value |= 0x80;
	wifi_rfcsr_write(reg, value);
	wifi_delay_us(1000);
	value &= (inic_u8)~0x80;
	wifi_rfcsr_write(reg, value);
}

static int wifi_init_mac(void)
{
	inic_u32 reg;
	inic_u32 i;
	inic_u8 value;

	/* Disable WPDMA before programming the MAC. */
	reg = inic_wifi_reg_read(REG_WPDMA_GLO_CFG);
	reg &= ~0x0000000fu;
	reg |= 0x00000040u;
	inic_wifi_reg_write(REG_WPDMA_GLO_CFG, reg);

	inic_wifi_reg_write(REG_WPDMA_RST_IDX, WPDMA_RST_IDX_ALL);

	inic_wifi_reg_write(REG_PBF_SYS_CTRL, 0x00000e1fu);
	inic_wifi_reg_write(REG_PBF_SYS_CTRL, 0x00000e00u);

	inic_wifi_reg_write(REG_PWR_PIN_CFG, 0x00000003u);

	/* Reset MAC CSR and BBP. */
	inic_wifi_reg_write(REG_MAC_SYS_CTRL,
		MAC_SYS_CTRL_RESET_CSR | MAC_SYS_CTRL_RESET_BBP);
	inic_wifi_reg_write(REG_MAC_SYS_CTRL, 0x00000000u);

	/* Wait for the BBP/RF bridge to become idle. */
	if (wifi_wait_reg(REG_MAC_STATUS_CFG, MAC_STATUS_BBP_RF_BUSY, 0))
		return -1;

	/* Wake up the BBP and wait until it answers. */
	inic_wifi_reg_write(REG_H2M_BBP_AGENT, 0);
	inic_wifi_reg_write(REG_H2M_MAILBOX_CSR, 0);
	wifi_delay(WIFI_BUSY_DELAY);

	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		value = wifi_bbp_read(0);
		if (value != 0xff && value != 0x00)
			return 0;
		wifi_delay(WIFI_BUSY_DELAY);
	}
	return -2;
}

static void wifi_init_bbp_early(void)
{
	wifi_bbp_write(65, 0x2c);
	wifi_bbp_write(66, 0x38);
	wifi_bbp_write(68, 0x0b);
	wifi_bbp_write(69, 0x12);
	wifi_bbp_write(70, 0x0a);
	wifi_bbp_write(73, 0x10);
	wifi_bbp_write(81, 0x37);
	wifi_bbp_write(82, 0x62);
	wifi_bbp_write(83, 0x6a);
	wifi_bbp_write(84, 0x99);
	wifi_bbp_write(86, 0x00);
	wifi_bbp_write(91, 0x04);
	wifi_bbp_write(92, 0x00);
	wifi_bbp_write(103, 0x00);
	wifi_bbp_write(105, 0x05);
	wifi_bbp_write(106, 0x35);
}

static void wifi_init_bbp_3883(void)
{
	wifi_init_bbp_early();

	wifi_bbp_write(4, 0x50);
	wifi_bbp_write(47, 0x48);
	wifi_bbp_write(86, 0x46);
	wifi_bbp_write(88, 0x90);
	wifi_bbp_write(92, 0x02);
	wifi_bbp_write(103, 0xc0);
	wifi_bbp_write(104, 0x92);
	wifi_bbp_write(105, 0x34);
	wifi_bbp_write(106, 0x12);
	wifi_bbp_write(120, 0x50);
	wifi_bbp_write(137, 0x0f);
	wifi_bbp_write(163, 0x9d);

	/* ITxBF timeout 0x9c40 = 1000 ms. */
	wifi_bbp_write(179, 0x02);
	wifi_bbp_write(180, 0x00);
	wifi_bbp_write(182, 0x40);
	wifi_bbp_write(180, 0x01);
	wifi_bbp_write(182, 0x9c);
	wifi_bbp_write(179, 0x00);

	/* In-band interface values for RXWI. */
	wifi_bbp_write(142, 0x04);
	wifi_bbp_write(143, 0x3b);
	wifi_bbp_write(142, 0x06);
	wifi_bbp_write(143, 0xa0);
	wifi_bbp_write(142, 0x07);
	wifi_bbp_write(143, 0xa1);
	wifi_bbp_write(142, 0x08);
	wifi_bbp_write(143, 0xa2);
	wifi_bbp_write(148, 0xc8);
}

static const inic_u8 rfcsr_3883_table[64] = {
	[0] = 0xe0, [1] = 0x03, [2] = 0x50, [3] = 0x20,
	[4] = 0x00, [5] = 0x00, [6] = 0x40, [7] = 0x00,
	[8] = 0x5b, [9] = 0x08, [10] = 0xd3, [11] = 0x48,
	[12] = 0x1a, [13] = 0x12, [14] = 0x00, [15] = 0x00,
	[16] = 0x00, [18] = 0x40, [19] = 0x00, [20] = 0x00,
	[21] = 0x00, [22] = 0x20, [23] = 0xc0, [24] = 0x00,
	[25] = 0x00, [26] = 0x00, [27] = 0x00, [28] = 0x00,
	[29] = 0x00, [30] = 0x10, [31] = 0x80, [32] = 0x80,
	[33] = 0x00, [34] = 0x20, [35] = 0x00, [36] = 0x00,
	[37] = 0x00, [38] = 0x86, [39] = 0x23, [40] = 0x00,
	[41] = 0x00, [42] = 0x00, [43] = 0x00, [44] = 0x93,
	[45] = 0xbb, [46] = 0x60, [47] = 0x00, [48] = 0x00,
	[49] = 0x8e, [50] = 0x86, [51] = 0x51, [52] = 0x05,
	[53] = 0x76, [54] = 0x76, [55] = 0x76, [56] = 0xdb,
	[57] = 0x3e, [58] = 0x00, [59] = 0x00, [60] = 0x00,
	[61] = 0x00, [62] = 0x00, [63] = 0x00,
};

static void wifi_init_rfcsr_3883(void)
{
	inic_u8 rfcsr;
	unsigned int i;

	inic_u32 soc_cid = *(volatile inic_u32 *)UNCACHED(0x1000000cu);
	const unsigned int eco = soc_cid & 0x0fu;

	wifi_rf_init_calibration(2);

	for (i = 0; i < sizeof(rfcsr_3883_table); i++) {
		if (i == 17)
			continue;
		wifi_rfcsr_write((inic_u8)i, rfcsr_3883_table[i]);
	}

	/* TODO: RX filter calibration. */
	wifi_bbp_write(137, 0x0f);
	wifi_bbp_write(163, 0x9d);
	wifi_bbp_write(105, 0x05);

	wifi_bbp_write(179, 0x02);
	wifi_bbp_write(180, 0x00);
	wifi_bbp_write(182, 0x40);
	wifi_bbp_write(180, 0x01);
	wifi_bbp_write(182, 0x9c);
	wifi_bbp_write(179, 0x00);

	wifi_bbp_write(142, 0x04);
	wifi_bbp_write(143, 0x3b);
	wifi_bbp_write(142, 0x06);
	wifi_bbp_write(143, 0xa0);
	wifi_bbp_write(142, 0x07);
	wifi_bbp_write(143, 0xa1);
	wifi_bbp_write(142, 0x08);
	wifi_bbp_write(143, 0xa2);
	wifi_bbp_write(148, 0xc8);

	if (eco == 5) {
		wifi_rfcsr_write(32, 0xd8);
		wifi_rfcsr_write(33, 0x3b);
	}
	wifi_rfcsr_write(33, 0x3f);

	rfcsr = wifi_rfcsr_read(2);
	rfcsr &= (inic_u8)~RFCSR2_RESCAL_BP;
	rfcsr |= RFCSR2_RESCAL_EN;
	wifi_rfcsr_write(2, rfcsr);
	wifi_delay_us(1000);
	rfcsr &= (inic_u8)~RFCSR2_RESCAL_EN;
	wifi_rfcsr_write(2, rfcsr);

	rfcsr = wifi_rfcsr_read(1);
	rfcsr |= RFCSR1_RF_BLOCK_EN;
	wifi_rfcsr_write(1, rfcsr);

	rfcsr = wifi_rfcsr_read(6);
	rfcsr |= 0xc0;
	wifi_rfcsr_write(6, rfcsr);

	rfcsr = wifi_rfcsr_read(22);
	rfcsr |= 0x20;
	wifi_rfcsr_write(22, rfcsr);

	rfcsr = wifi_rfcsr_read(46);
	rfcsr |= 0x20;
	wifi_rfcsr_write(46, rfcsr);

	rfcsr = wifi_rfcsr_read(20);
	rfcsr &= (inic_u8)~0xee;
	wifi_rfcsr_write(20, rfcsr);
}

static inline inic_u32 wifi_setf(inic_u32 reg, inic_u32 mask, inic_u32 shift,
				 inic_u32 value)
{
	return (reg & ~mask) | ((value << shift) & mask);
}

#define SETF(reg, name, value) \
	((reg) = wifi_setf((reg), RT_F_##name##_MASK, RT_F_##name##_SHIFT, \
			   (value)))

static unsigned int wifi_beacon_base(unsigned int index)
{
	if (index < 4)
		return 0x7800u + index * 0x0200u;
	if (index < 6)
		return 0x7200u + (index - 4) * 0x0200u;
	return 0x5dc0u - (index - 6) * 0x0200u;
}

/* Bus clock in MHz from RT3883 SYSCFG0, used for US_CYC_CNT. */
static inic_u32 wifi_bus_rate_mhz(void)
{
	inic_u32 cfg = *(volatile inic_u32 *)UNCACHED(0x10000010u);
	inic_u32 cpu;
	inic_u32 ddr2 = cfg & (1u << 17);

	switch ((cfg >> 8) & 3u) {
	case 0:
		cpu = 250;
		break;
	case 1:
		cpu = 384;
		break;
	case 2:
		cpu = 480;
		break;
	default:
		cpu = 500;
		break;
	}
	switch (cpu) {
	case 250:
		return ddr2 ? 125 : 83;
	case 384:
		return ddr2 ? 128 : 96;
	case 480:
		return ddr2 ? 160 : 120;
	default:
		return ddr2 ? 166 : 125;
	}
}

static void wifi_config_filter_allmulti(void)
{
	inic_u32 reg = inic_wifi_reg_read(RT_R_RX_FILTER_CFG);

	SETF(reg, RX_FILTER_CFG_DROP_CRC_ERROR, 1);
	SETF(reg, RX_FILTER_CFG_DROP_PHY_ERROR, 1);
	SETF(reg, RX_FILTER_CFG_DROP_NOT_TO_ME, 1);
	SETF(reg, RX_FILTER_CFG_DROP_NOT_MY_BSSD, 0);
	SETF(reg, RX_FILTER_CFG_DROP_VER_ERROR, 1);
	SETF(reg, RX_FILTER_CFG_DROP_MULTICAST, 0);
	SETF(reg, RX_FILTER_CFG_DROP_BROADCAST, 0);
	SETF(reg, RX_FILTER_CFG_DROP_DUPLICATE, 1);
	SETF(reg, RX_FILTER_CFG_DROP_CF_END_ACK, 1);
	SETF(reg, RX_FILTER_CFG_DROP_CF_END, 1);
	SETF(reg, RX_FILTER_CFG_DROP_ACK, 1);
	SETF(reg, RX_FILTER_CFG_DROP_CTS, 1);
	SETF(reg, RX_FILTER_CFG_DROP_RTS, 1);
	SETF(reg, RX_FILTER_CFG_DROP_PSPOLL, 0);
	SETF(reg, RX_FILTER_CFG_DROP_BA, 0);
	SETF(reg, RX_FILTER_CFG_DROP_BAR, 1);
	SETF(reg, RX_FILTER_CFG_DROP_CNTL, 0);
	inic_wifi_reg_write(RT_R_RX_FILTER_CFG, reg);
}

static void wifi_init_registers(void)
{
	inic_u32 reg, i, j;

	/* Disable WPDMA before programming the MAC. */
	reg = inic_wifi_reg_read(RT_R_WPDMA_GLO_CFG);
	SETF(reg, WPDMA_GLO_CFG_ENABLE_TX_DMA, 0);
	SETF(reg, WPDMA_GLO_CFG_TX_DMA_BUSY, 0);
	SETF(reg, WPDMA_GLO_CFG_ENABLE_RX_DMA, 0);
	SETF(reg, WPDMA_GLO_CFG_RX_DMA_BUSY, 0);
	SETF(reg, WPDMA_GLO_CFG_TX_WRITEBACK_DONE, 1);
	inic_wifi_reg_write(RT_R_WPDMA_GLO_CFG, reg);

	inic_wifi_reg_write(RT_R_LEGACY_BASIC_RATE, 0x0000013fu);
	inic_wifi_reg_write(RT_R_HT_BASIC_RATE, 0x00008003u);
	inic_wifi_reg_write(RT_R_MAC_SYS_CTRL, 0x00000000u);

	reg = inic_wifi_reg_read(RT_R_BCN_TIME_CFG);
	SETF(reg, BCN_TIME_CFG_BEACON_INTERVAL, 1600);
	SETF(reg, BCN_TIME_CFG_TSF_TICKING, 0);
	SETF(reg, BCN_TIME_CFG_TSF_SYNC, 0);
	SETF(reg, BCN_TIME_CFG_TBTT_ENABLE, 0);
	SETF(reg, BCN_TIME_CFG_BEACON_GEN, 0);
	SETF(reg, BCN_TIME_CFG_TX_TIME_COMPENSATE, 0);
	inic_wifi_reg_write(RT_R_BCN_TIME_CFG, reg);

	wifi_config_filter_allmulti();

	reg = inic_wifi_reg_read(RT_R_BKOFF_SLOT_CFG);
	SETF(reg, BKOFF_SLOT_CFG_SLOT_TIME, 9);
	SETF(reg, BKOFF_SLOT_CFG_CC_DELAY_TIME, 2);
	inic_wifi_reg_write(RT_R_BKOFF_SLOT_CFG, reg);

	/* RT3883 TX/RX software configuration. */
	inic_wifi_reg_write(RT_R_TX_SW_CFG0, 0x00000402u);
	inic_wifi_reg_write(RT_R_TX_SW_CFG1, 0x00000000u);
	inic_wifi_reg_write(RT_R_TX_SW_CFG2, 0x00040000u);
	inic_wifi_reg_write(RT_R_TX_TXBF_CFG_0, 0x8000fc21u);
	inic_wifi_reg_write(RT_R_TX_TXBF_CFG_3, 0x00009c40u);

	reg = inic_wifi_reg_read(RT_R_TX_LINK_CFG);
	SETF(reg, TX_LINK_CFG_REMOTE_MFB_LIFETIME, 32);
	SETF(reg, TX_LINK_CFG_MFB_ENABLE, 0);
	SETF(reg, TX_LINK_CFG_REMOTE_UMFS_ENABLE, 0);
	SETF(reg, TX_LINK_CFG_TX_MRQ_EN, 0);
	SETF(reg, TX_LINK_CFG_TX_RDG_EN, 0);
	SETF(reg, TX_LINK_CFG_TX_CF_ACK_EN, 1);
	SETF(reg, TX_LINK_CFG_REMOTE_MFB, 0);
	SETF(reg, TX_LINK_CFG_REMOTE_MFS, 0);
	inic_wifi_reg_write(RT_R_TX_LINK_CFG, reg);

	reg = inic_wifi_reg_read(RT_R_TX_TIMEOUT_CFG);
	SETF(reg, TX_TIMEOUT_CFG_MPDU_LIFETIME, 9);
	SETF(reg, TX_TIMEOUT_CFG_RX_ACK_TIMEOUT, 32);
	SETF(reg, TX_TIMEOUT_CFG_TX_OP_TIMEOUT, 10);
	inic_wifi_reg_write(RT_R_TX_TIMEOUT_CFG, reg);

	reg = inic_wifi_reg_read(RT_R_MAX_LEN_CFG);
	SETF(reg, MAX_LEN_CFG_MAX_MPDU, 3840);
	SETF(reg, MAX_LEN_CFG_MAX_PSDU, 1);
	SETF(reg, MAX_LEN_CFG_MIN_PSDU, 10);
	SETF(reg, MAX_LEN_CFG_MIN_MPDU, 10);
	inic_wifi_reg_write(RT_R_MAX_LEN_CFG, reg);

	reg = inic_wifi_reg_read(RT_R_LED_CFG);
	SETF(reg, LED_CFG_ON_PERIOD, 70);
	SETF(reg, LED_CFG_OFF_PERIOD, 30);
	SETF(reg, LED_CFG_SLOW_BLINK_PERIOD, 3);
	SETF(reg, LED_CFG_R_LED_MODE, 3);
	SETF(reg, LED_CFG_G_LED_MODE, 3);
	SETF(reg, LED_CFG_Y_LED_MODE, 3);
	SETF(reg, LED_CFG_LED_POLAR, 1);
	inic_wifi_reg_write(RT_R_LED_CFG, reg);

	inic_wifi_reg_write(RT_R_PBF_MAX_PCNT, 0x1f3fbf9fu);

	reg = inic_wifi_reg_read(RT_R_TX_RTY_CFG);
	SETF(reg, TX_RTY_CFG_SHORT_RTY_LIMIT, 2);
	SETF(reg, TX_RTY_CFG_LONG_RTY_LIMIT, 2);
	SETF(reg, TX_RTY_CFG_LONG_RTY_THRE, 2000);
	SETF(reg, TX_RTY_CFG_NON_AGG_RTY_MODE, 0);
	SETF(reg, TX_RTY_CFG_AGG_RTY_MODE, 0);
	SETF(reg, TX_RTY_CFG_TX_AUTO_FB_ENABLE, 1);
	inic_wifi_reg_write(RT_R_TX_RTY_CFG, reg);

	reg = inic_wifi_reg_read(RT_R_AUTO_RSP_CFG);
	SETF(reg, AUTO_RSP_CFG_AUTORESPONDER, 1);
	SETF(reg, AUTO_RSP_CFG_BAC_ACK_POLICY, 1);
	SETF(reg, AUTO_RSP_CFG_CTS_40_MMODE, 1);
	SETF(reg, AUTO_RSP_CFG_CTS_40_MREF, 0);
	SETF(reg, AUTO_RSP_CFG_AR_PREAMBLE, 0);
	SETF(reg, AUTO_RSP_CFG_DUAL_CTS_EN, 0);
	SETF(reg, AUTO_RSP_CFG_ACK_CTS_PSM_BIT, 0);
	inic_wifi_reg_write(RT_R_AUTO_RSP_CFG, reg);

#define SET_PROT_CFG(regname, name, rate, ctrl, allow_cck, allow_mm40, allow_gf40) \
	do { \
		reg = inic_wifi_reg_read(RT_R_##regname); \
		SETF(reg, name##_PROTECT_RATE, rate); \
		SETF(reg, name##_PROTECT_CTRL, ctrl); \
		SETF(reg, name##_PROTECT_NAV_SHORT, 1); \
		SETF(reg, name##_TX_OP_ALLOW_CCK, allow_cck); \
		SETF(reg, name##_TX_OP_ALLOW_OFDM, 1); \
		SETF(reg, name##_TX_OP_ALLOW_MM20, 1); \
		SETF(reg, name##_TX_OP_ALLOW_MM40, allow_mm40); \
		SETF(reg, name##_TX_OP_ALLOW_GF20, 1); \
		SETF(reg, name##_TX_OP_ALLOW_GF40, allow_gf40); \
		SETF(reg, name##_RTS_TH_EN, 0); \
		inic_wifi_reg_write(RT_R_##regname, reg); \
	} while (0)

	SET_PROT_CFG(CCK_PROT_CFG, CCK_PROT_CFG, 3, 0, 1, 0, 0);
	SET_PROT_CFG(OFDM_PROT_CFG, OFDM_PROT_CFG, 3, 0, 1, 0, 0);
	SET_PROT_CFG(MM20_PROT_CFG, MM20_PROT_CFG, 0x4004, 1, 0, 0, 0);
	SET_PROT_CFG(MM40_PROT_CFG, MM40_PROT_CFG, 0x4084, 1, 0, 1, 1);
	SET_PROT_CFG(GF20_PROT_CFG, GF20_PROT_CFG, 0x4004, 1, 0, 0, 0);
	SET_PROT_CFG(GF40_PROT_CFG, GF40_PROT_CFG, 0x4084, 1, 0, 1, 1);

	reg = inic_wifi_reg_read(RT_R_TXOP_CTRL_CFG);
	SETF(reg, TXOP_CTRL_CFG_TIMEOUT_TRUN_EN, 1);
	SETF(reg, TXOP_CTRL_CFG_AC_TRUN_EN, 1);
	SETF(reg, TXOP_CTRL_CFG_TXRATEGRP_TRUN_EN, 1);
	SETF(reg, TXOP_CTRL_CFG_USER_MODE_TRUN_EN, 1);
	SETF(reg, TXOP_CTRL_CFG_MIMO_PS_TRUN_EN, 1);
	SETF(reg, TXOP_CTRL_CFG_RESERVED_TRUN_EN, 1);
	SETF(reg, TXOP_CTRL_CFG_LSIG_TXOP_EN, 0);
	SETF(reg, TXOP_CTRL_CFG_EXT_CCA_EN, 0);
	SETF(reg, TXOP_CTRL_CFG_EXT_CCA_DLY, 88);
	SETF(reg, TXOP_CTRL_CFG_EXT_CWMIN, 0);
	inic_wifi_reg_write(RT_R_TXOP_CTRL_CFG, reg);

	inic_wifi_reg_write(RT_R_TXOP_HLDR_ET, 0x00000002u);
	inic_wifi_reg_write(RT_R_TX_FBK_CFG_3S_0, 0x12111008u);
	inic_wifi_reg_write(RT_R_TX_FBK_CFG_3S_1, 0x16151413u);

	reg = inic_wifi_reg_read(RT_R_TX_RTS_CFG);
	SETF(reg, TX_RTS_CFG_AUTO_RTS_RETRY_LIMIT, 7);
	SETF(reg, TX_RTS_CFG_RTS_THRES, 2353);
	SETF(reg, TX_RTS_CFG_RTS_FBK_EN, 1);
	inic_wifi_reg_write(RT_R_TX_RTS_CFG, reg);

	inic_wifi_reg_write(RT_R_EXP_ACK_TIME, 0x002400cau);

	reg = inic_wifi_reg_read(RT_R_XIFS_TIME_CFG);
	SETF(reg, XIFS_TIME_CFG_CCKM_SIFS_TIME, 16);
	SETF(reg, XIFS_TIME_CFG_OFDM_SIFS_TIME, 16);
	SETF(reg, XIFS_TIME_CFG_OFDM_XIFS_TIME, 4);
	SETF(reg, XIFS_TIME_CFG_EIFS, 314);
	SETF(reg, XIFS_TIME_CFG_BB_RXEND_ENABLE, 1);
	inic_wifi_reg_write(RT_R_XIFS_TIME_CFG, reg);

	inic_wifi_reg_write(RT_R_PWR_PIN_CFG, 0x00000003u);

	/* Clear keys, WCID table and IVs. */
	for (i = 0; i < 4; i++)
		inic_wifi_reg_write(RT_R_SHARED_KEY_MODE_BASE + i * 4, 0);
	for (i = 0; i < 256; i++) {
		inic_wifi_reg_write(RT_R_MAC_WCID_BASE + i * 8, 0xffffffffu);
		inic_wifi_reg_write(RT_R_MAC_WCID_BASE + i * 8 + 4, 0xffffffffu);
		inic_wifi_reg_write(RT_R_MAC_WCID_ATTRIBUTE_BASE + i * 4, 0);
		inic_wifi_reg_write(RT_R_MAC_IVEIV_TABLE_BASE + i * 8, 0);
	}
	for (i = 0; i < 8; i++) {
		inic_u32 base = wifi_beacon_base(i);

		for (j = 0; j < 4; j++)
			inic_wifi_reg_write(base + j * 4, 0);
	}

	reg = inic_wifi_reg_read(RT_R_US_CYC_CNT);
	SETF(reg, US_CYC_CNT_CLOCK_CYCLE, wifi_bus_rate_mhz());
	inic_wifi_reg_write(RT_R_US_CYC_CNT, reg);

	reg = inic_wifi_reg_read(RT_R_HT_FBK_CFG0);
	SETF(reg, HT_FBK_CFG0_HTMCS0FBK, 0);
	SETF(reg, HT_FBK_CFG0_HTMCS1FBK, 0);
	SETF(reg, HT_FBK_CFG0_HTMCS2FBK, 1);
	SETF(reg, HT_FBK_CFG0_HTMCS3FBK, 2);
	SETF(reg, HT_FBK_CFG0_HTMCS4FBK, 3);
	SETF(reg, HT_FBK_CFG0_HTMCS5FBK, 4);
	SETF(reg, HT_FBK_CFG0_HTMCS6FBK, 5);
	SETF(reg, HT_FBK_CFG0_HTMCS7FBK, 6);
	inic_wifi_reg_write(RT_R_HT_FBK_CFG0, reg);

	reg = inic_wifi_reg_read(RT_R_HT_FBK_CFG1);
	SETF(reg, HT_FBK_CFG1_HTMCS8FBK, 8);
	SETF(reg, HT_FBK_CFG1_HTMCS9FBK, 8);
	SETF(reg, HT_FBK_CFG1_HTMCS10FBK, 9);
	SETF(reg, HT_FBK_CFG1_HTMCS11FBK, 10);
	SETF(reg, HT_FBK_CFG1_HTMCS12FBK, 11);
	SETF(reg, HT_FBK_CFG1_HTMCS13FBK, 12);
	SETF(reg, HT_FBK_CFG1_HTMCS14FBK, 13);
	SETF(reg, HT_FBK_CFG1_HTMCS15FBK, 14);
	inic_wifi_reg_write(RT_R_HT_FBK_CFG1, reg);

	reg = inic_wifi_reg_read(RT_R_LG_FBK_CFG0);
	SETF(reg, LG_FBK_CFG0_OFDMMCS0FBK, 8);
	SETF(reg, LG_FBK_CFG0_OFDMMCS1FBK, 8);
	SETF(reg, LG_FBK_CFG0_OFDMMCS2FBK, 9);
	SETF(reg, LG_FBK_CFG0_OFDMMCS3FBK, 10);
	SETF(reg, LG_FBK_CFG0_OFDMMCS4FBK, 11);
	SETF(reg, LG_FBK_CFG0_OFDMMCS5FBK, 12);
	SETF(reg, LG_FBK_CFG0_OFDMMCS6FBK, 13);
	SETF(reg, LG_FBK_CFG0_OFDMMCS7FBK, 14);
	inic_wifi_reg_write(RT_R_LG_FBK_CFG0, reg);

	reg = inic_wifi_reg_read(RT_R_LG_FBK_CFG1);
	SETF(reg, LG_FBK_CFG0_CCKMCS0FBK, 0);
	SETF(reg, LG_FBK_CFG0_CCKMCS1FBK, 0);
	SETF(reg, LG_FBK_CFG0_CCKMCS2FBK, 1);
	SETF(reg, LG_FBK_CFG0_CCKMCS3FBK, 2);
	inic_wifi_reg_write(RT_R_LG_FBK_CFG1, reg);

	reg = inic_wifi_reg_read(RT_R_AMPDU_BA_WINSIZE);
	SETF(reg, AMPDU_BA_WINSIZE_FORCE_WINSIZE_ENABLE, 0);
	SETF(reg, AMPDU_BA_WINSIZE_FORCE_WINSIZE, 0);
	inic_wifi_reg_write(RT_R_AMPDU_BA_WINSIZE, reg);

	/* Clear the statistics counters (cleared on read). */
	reg = inic_wifi_reg_read(RT_R_RX_STA_CNT0);
	reg = inic_wifi_reg_read(RT_R_RX_STA_CNT1);
	reg = inic_wifi_reg_read(RT_R_RX_STA_CNT2);
	reg = inic_wifi_reg_read(RT_R_TX_STA_CNT0);
	reg = inic_wifi_reg_read(RT_R_TX_STA_CNT1);
	reg = inic_wifi_reg_read(RT_R_TX_STA_CNT2);
	(void)reg;

	reg = inic_wifi_reg_read(RT_R_INT_TIMER_CFG);
	SETF(reg, INT_TIMER_CFG_PRE_TBTT_TIMER, 6 << 4);
	inic_wifi_reg_write(RT_R_INT_TIMER_CFG, reg);

	reg = inic_wifi_reg_read(RT_R_CH_TIME_CFG);
	SETF(reg, CH_TIME_CFG_EIFS_BUSY, 1);
	SETF(reg, CH_TIME_CFG_NAV_BUSY, 1);
	SETF(reg, CH_TIME_CFG_RX_BUSY, 1);
	SETF(reg, CH_TIME_CFG_TX_BUSY, 1);
	SETF(reg, CH_TIME_CFG_TMR_EN, 1);
	inic_wifi_reg_write(RT_R_CH_TIME_CFG, reg);

#undef SET_PROT_CFG
}

struct wifi_channel_entry {
	inic_u16 channel;
	inic_u8 rf1;
	inic_u8 rf3;
};

static const struct wifi_channel_entry wifi_channels_3853[] = {
	{1, 0xf1, 0x02}, {2, 0xf1, 0x07}, {3, 0xf2, 0x02},
	{4, 0xf2, 0x07}, {5, 0xf3, 0x02}, {6, 0xf3, 0x07},
	{7, 0xf4, 0x02}, {8, 0xf4, 0x07}, {9, 0xf5, 0x02},
	{10, 0xf5, 0x07}, {11, 0xf6, 0x02}, {12, 0xf6, 0x07},
	{13, 0xf7, 0x02}, {14, 0xf8, 0x04},
	{36, 0x56, 0x04}, {38, 0x56, 0x06}, {40, 0x56, 0x08},
	{44, 0x57, 0x00}, {46, 0x57, 0x02}, {48, 0x57, 0x04},
	{52, 0x57, 0x08}, {54, 0x57, 0x0a}, {56, 0x58, 0x00},
	{60, 0x58, 0x04}, {62, 0x58, 0x06}, {64, 0x58, 0x08},
	{100, 0x5b, 0x08}, {102, 0x5b, 0x0a}, {104, 0x5c, 0x00},
	{108, 0x5c, 0x04}, {110, 0x5c, 0x06}, {112, 0x5c, 0x08},
	{114, 0x5c, 0x0a}, {116, 0x5d, 0x00}, {118, 0x5d, 0x02},
	{120, 0x5d, 0x04}, {124, 0x5d, 0x08}, {126, 0x5d, 0x0a},
	{128, 0x5e, 0x00}, {132, 0x5e, 0x04}, {134, 0x5e, 0x06},
	{136, 0x5e, 0x08}, {140, 0x5f, 0x00}, {149, 0x5f, 0x09},
	{151, 0x5f, 0x0b}, {153, 0x60, 0x01}, {157, 0x60, 0x05},
	{159, 0x60, 0x07}, {161, 0x60, 0x09}, {165, 0x61, 0x01},
	{167, 0x61, 0x03}, {169, 0x61, 0x05}, {171, 0x61, 0x07},
	{173, 0x61, 0x09},
};

static inic_u16 wifi_eeprom_read16(unsigned int word)
{
	if (!wifi_eeprom_loaded)
		return 0;
	return (inic_u16)wifi_eeprom[word * 2] |
	       ((inic_u16)wifi_eeprom[word * 2 + 1] << 8);
}

static inic_u8 wifi_eeprom_byte(unsigned int word, unsigned int offset)
{
	if (!wifi_eeprom_loaded)
		return 0;
	return wifi_eeprom[word * 2 + offset];
}

static int wifi_lna_gain(int channel, int *gain)
{
	inic_u16 val;

	if (!wifi_eeprom_loaded)
		return -1;
	if (channel <= 14)
		*gain = wifi_eeprom_read16(EEPROM_W_LNA) & 0xff;
	else if (channel <= 64)
		*gain = (wifi_eeprom_read16(EEPROM_W_LNA) >> 8) & 0xff;
	else if (channel <= 128)
		*gain = wifi_eeprom_read16(EEPROM_W_EXT_LNA2) & 0xff;
	else
		*gain = (wifi_eeprom_read16(EEPROM_W_EXT_LNA2) >> 8) & 0xff;
	val = (inic_u16)*gain;
	return (int)val;
}

static void wifi_bbp_write_with_rx_chain(inic_u8 word, inic_u8 value,
					 int rx_chains)
{
	int chain;

	for (chain = 0; chain < rx_chains; chain++) {
		inic_u8 reg = wifi_bbp_read(27);

		reg = (inic_u8)((reg & ~0x60u) | ((chain << 5) & 0x60u));
		wifi_bbp_write(27, reg);
		wifi_bbp_write(word, value);
	}
}

static void wifi_freq_cal_mode1(inic_u8 freq_offset)
{
	inic_u8 code = freq_offset & RFCSR17_CODE_MASK;
	inic_u8 rfcsr, prev;

	if (code > 0x5f)
		code = 0x5f;
	rfcsr = wifi_rfcsr_read(17);
	prev = rfcsr & RFCSR17_CODE_MASK;
	if (prev == code)
		return;
	while (prev != code) {
		if (prev < code)
			prev++;
		else
			prev--;
		rfcsr = (inic_u8)((rfcsr & ~RFCSR17_CODE_MASK) |
				  (prev & RFCSR17_CODE_MASK));
		wifi_rfcsr_write(17, rfcsr);
		wifi_delay_us(1000);
	}
}

static inic_u32 wifi_tx_pin_cfg(int channel, int tx_chains, int rx_chains)
{
	inic_u32 tx_pin = 0;
	int chain;

	for (chain = 0; chain < tx_chains && chain < 3; chain++) {
		if (chain == 0) {
			if (channel > 14)
				tx_pin |= 0x00000001u; /* PA_PE_A0_EN */
			else
				tx_pin |= 0x00000002u; /* PA_PE_G0_EN */
		} else if (chain == 1) {
			if (channel > 14)
				tx_pin |= 0x00000004u; /* PA_PE_A1_EN */
			else
				tx_pin |= 0x00000008u; /* PA_PE_G1_EN */
		} else {
			if (channel > 14)
				tx_pin |= 0x01000000u; /* PA_PE_A2_EN */
			else
				tx_pin |= 0x02000000u; /* PA_PE_G2_EN */
		}
	}
	for (chain = 0; chain < rx_chains && chain < 3; chain++) {
		if (chain == 0)
			tx_pin |= 0x00000100u | 0x00000200u;
		else if (chain == 1)
			tx_pin |= 0x00000400u | 0x00000800u;
		else
			tx_pin |= 0x10000000u | 0x20000000u;
	}
	tx_pin |= 0x00010000u; /* RFTR_EN */
	tx_pin |= 0x00040000u; /* TRSW_EN */
	return tx_pin;
}

/* Board band switch, as in the vendor RT3883 firmware:
 * clear CLKCFG0 (0x1000002c) bit 8, make GPIO1 bit 0 (GPIO24) an output,
 * then drive it low for 2.4 GHz and high for 5 GHz. */
void inic_wifi_band_select(int channel)
{
	volatile inic_u32 *clkcfg0 = (volatile inic_u32 *)UNCACHED(0x1000002cu);
	volatile inic_u32 *gpio1_dir = (volatile inic_u32 *)UNCACHED(0x1000064cu);
	volatile inic_u32 *gpio1_set = (volatile inic_u32 *)UNCACHED(0x10000654u);
	volatile inic_u32 *gpio1_reset = (volatile inic_u32 *)UNCACHED(0x10000658u);
	inic_u32 value;

	value = *clkcfg0;
	value &= ~0x100u;
	*clkcfg0 = value;

	*gpio1_dir |= 1u;
	if (channel <= 14)
		*gpio1_reset = 1u;
	else
		*gpio1_set = 1u;
}

int inic_wifi_set_channel(int channel, int width)
{
	const struct wifi_channel_entry *entry = 0, *rf_entry = 0;
	unsigned int i, j, count = sizeof(wifi_channels_3853) /
				 sizeof(wifi_channels_3853[0]);
	inic_u16 nic_conf0, nic_conf1;
	int tx_chains, rx_chains, lna_gain = 0;
	int ht40, ht40_minus, rf_channel;
	inic_u8 pwr1, pwr2, pwr3, rfcsr, bbp;
	unsigned int pwr_idx;
	inic_u32 reg;

	if (!wifi_inited)
		return -1;
	if (!wifi_eeprom_loaded)
		return -3;
	if (width < 0 || width > (int)INIC_WIFI_WIDTH_40_BELOW)
		return -2;
	ht40 = width != INIC_WIFI_WIDTH_20;
	ht40_minus = width == INIC_WIFI_WIDTH_40_BELOW;
	for (i = 0; i < count; i++) {
		if (wifi_channels_3853[i].channel == (inic_u16)channel) {
			entry = &wifi_channels_3853[i];
			break;
		}
	}
	if (!entry)
		return -2;
	if (ht40) {
		int sec = channel + (ht40_minus ? -4 : 4);
		int found = 0;

		if (channel <= 14) {
			if (channel > 13 || sec < 1 || sec > 13)
				return -2;
		} else {
			for (j = 0; j < count; j++)
				if (wifi_channels_3853[j].channel == (inic_u16)sec)
					found = 1;
			if (!found)
				return -2;
		}
	}

	/* The RF PLL tunes to the center channel (10 MHz from the primary). */
	rf_channel = channel;
	if (ht40)
		rf_channel += ht40_minus ? -2 : 2;
	for (j = 0; j < count; j++) {
		if (wifi_channels_3853[j].channel == (inic_u16)rf_channel) {
			rf_entry = &wifi_channels_3853[j];
			break;
		}
	}
	if (!rf_entry)
		return -2;

	inic_wifi_band_select(channel);

	nic_conf0 = wifi_eeprom_read16(EEPROM_W_NIC_CONF0);
	nic_conf1 = wifi_eeprom_read16(EEPROM_W_NIC_CONF1);
	rx_chains = nic_conf0 & 0x0f;
	tx_chains = (nic_conf0 >> 4) & 0x0f;
	if (rx_chains < 1 || rx_chains > 3)
		rx_chains = 3;
	if (tx_chains < 1 || tx_chains > 3)
		tx_chains = 3;
		wifi_lna_gain(rf_channel, &lna_gain);

	/* RT3883 BBP adjustment. */
	bbp = (rf_channel > 14) ? 0x48 : 0x38;
	wifi_bbp_write_with_rx_chain(66, bbp, rx_chains);
	wifi_bbp_write(69, 0x12);
	wifi_bbp_write(70, rf_channel <= 14 ? 0x0a : 0x00);
	wifi_bbp_write(73, 0x10);
	wifi_bbp_write(62, rf_channel > 14 ? 0x1d : 0x2d);
	wifi_bbp_write(63, rf_channel > 14 ? 0x1d : 0x2d);
	wifi_bbp_write(64, rf_channel > 14 ? 0x1d : 0x2d);

	/* RF3853 channel programming at the center channel. */
	wifi_rfcsr_write(6, rf_channel <= 14 ? 0x40 :
				    (rf_channel < 132 ? 0x80 : 0x40));
	wifi_rfcsr_write(8, rf_entry->rf1);
	wifi_rfcsr_write(9, rf_entry->rf3);
	wifi_rfcsr_write(11, rf_channel <= 14 ? 0x46 : 0x48);
	wifi_rfcsr_write(12, rf_channel <= 14 ? 0x1a : 0x52);
	wifi_rfcsr_write(13, 0x12);

	rfcsr = wifi_rfcsr_read(1);
	rfcsr &= (inic_u8)~(RFCSR1_RX0_PD | RFCSR1_TX0_PD |
			    RFCSR1_RX1_PD | RFCSR1_TX1_PD |
			    RFCSR1_RX2_PD | RFCSR1_TX2_PD);
	rfcsr |= RFCSR1_RF_BLOCK_EN | RFCSR1_PLL_PD;
	if (tx_chains >= 1)
		rfcsr |= RFCSR1_TX0_PD;
	if (tx_chains >= 2)
		rfcsr |= RFCSR1_TX1_PD;
	if (tx_chains >= 3)
		rfcsr |= RFCSR1_TX2_PD;
	if (rx_chains >= 1)
		rfcsr |= RFCSR1_RX0_PD;
	if (rx_chains >= 2)
		rfcsr |= RFCSR1_RX1_PD;
	if (rx_chains >= 3)
		rfcsr |= RFCSR1_RX2_PD;
	wifi_rfcsr_write(1, rfcsr);

	wifi_freq_cal_mode1((inic_u8)(wifi_eeprom_read16(EEPROM_W_FREQ) & 0xff));

	rfcsr = wifi_rfcsr_read(30);
	if (ht40)
		rfcsr |= 0x06;
	else
		rfcsr &= (inic_u8)~0x06;
	wifi_rfcsr_write(30, rfcsr);

	wifi_rfcsr_write(31, rf_channel <= 14 ? 0xa0 : 0x80);
	wifi_rfcsr_write(32, ht40 ? 0x80 : 0xd8);
	wifi_rfcsr_write(34, rf_channel <= 14 ? 0x3c : 0x20);

	rfcsr = wifi_rfcsr_read(36);
	if (rf_channel <= 14)
		rfcsr |= RFCSR36_RF_BS;
	else
		rfcsr &= (inic_u8)~RFCSR36_RF_BS;
	wifi_rfcsr_write(36, rfcsr);

	if (rf_channel <= 14)
		rfcsr = 0x23;
	else if (rf_channel < 100)
		rfcsr = 0x36;
	else if (rf_channel < 132)
		rfcsr = 0x32;
	else
		rfcsr = 0x30;
	wifi_rfcsr_write(39, rfcsr);

	wifi_rfcsr_write(44, rf_channel <= 14 ? 0x93 : 0x9b);
	if (rf_channel <= 14)
		rfcsr = 0xbb;
	else if (rf_channel < 100)
		rfcsr = 0xeb;
	else if (rf_channel < 132)
		rfcsr = 0xb3;
	else
		rfcsr = 0x9b;
	wifi_rfcsr_write(45, rfcsr);

	wifi_rfcsr_write(49, rf_channel <= 14 ? 0x8e : 0x8a);
	wifi_rfcsr_write(50, 0x86);
	wifi_rfcsr_write(51, rf_channel <= 14 ? 0x75 : 0x51);
	wifi_rfcsr_write(52, rf_channel <= 14 ? 0x45 : 0x05);

	/*
	 * TX power from EEPROM, as the vendor image does: invalid bytes fall
	 * back to 5, RFCSR53..55 get power + 4 (clamped to 31), encoded with
	 * TX_PWR_TO_RF_REG on 5 GHz. The vendor image does not touch
	 * BBP109/110 during a channel switch, so neither do we.
	 */
	if (channel <= 14)
		pwr_idx = (unsigned int)(channel - 1);
	else
		pwr_idx = i - 14;
	if (channel <= 14) {
		pwr1 = wifi_tx_power_norm(wifi_eeprom_byte(EEPROM_W_TXPOWER_BG1, pwr_idx));
		pwr2 = wifi_tx_power_norm(wifi_eeprom_byte(EEPROM_W_TXPOWER_BG2, pwr_idx));
		pwr3 = wifi_tx_power_norm(wifi_eeprom_byte(EEPROM_W_EXT_TXPOWER_BG3, pwr_idx));
	} else {
		pwr1 = wifi_tx_power_norm(wifi_eeprom_byte(EEPROM_W_TXPOWER_A1, pwr_idx));
		pwr2 = wifi_tx_power_norm(wifi_eeprom_byte(EEPROM_W_TXPOWER_A2, pwr_idx));
		pwr3 = wifi_tx_power_norm(wifi_eeprom_byte(EEPROM_W_EXT_TXPOWER_A3, pwr_idx));
	}
	wifi_rfcsr_write(53, wifi_rf_power_reg(pwr1, channel > 14));
	wifi_rfcsr_write(54, wifi_rf_power_reg(pwr2, channel > 14));
	wifi_rfcsr_write(55, wifi_rf_power_reg(pwr3, channel > 14));

	wifi_rfcsr_write(57, rf_channel <= 14 ? 0x6e : 0x3e);

	/* Enable RF tuning and wait for VCO calibration. */
	rfcsr = wifi_rfcsr_read(3);
	rfcsr |= RFCSR3_VCOCAL_EN;
	wifi_rfcsr_write(3, rfcsr);
	wifi_delay_us(2000);

	bbp = wifi_bbp_read(49);
	wifi_bbp_write(49, bbp & 0xfe);
	wifi_bbp_write(49, bbp);

	/* BBP settings for RT3883. */
	wifi_bbp_write(62, (inic_u8)(0x37 - lna_gain));
	wifi_bbp_write(63, (inic_u8)(0x37 - lna_gain));
	wifi_bbp_write(64, (inic_u8)(0x37 - lna_gain));
	wifi_bbp_write(86, rx_chains > 1 ? 0x46 : 0x00);

	/* Antenna selection (rt2800_config_ant). */
	bbp = wifi_bbp_read(1);
	bbp = (inic_u8)((bbp & ~0x18u) |
			((inic_u8)(tx_chains - 1) << 3));
	wifi_bbp_write(1, bbp);
	bbp = wifi_bbp_read(3);
	bbp = (inic_u8)((bbp & ~0x18u) |
			((inic_u8)(rx_chains - 1) << 3));
	wifi_bbp_write(3, bbp);

	if (rf_channel <= 14) {
		if (nic_conf1 & 0x0004) { /* EXTERNAL_LNA_2G */
			wifi_bbp_write(82, 0x62);
			wifi_bbp_write(82, 0x62);
			wifi_bbp_write(75, 0x46);
		} else {
			wifi_bbp_write(82, 0x84);
			wifi_bbp_write(75, 0x50);
		}
		wifi_bbp_write(83, 0x8a);
	} else {
		wifi_bbp_write(82, 0x82);
		wifi_bbp_write(83, 0x9a);
		if (nic_conf1 & 0x0008) /* EXTERNAL_LNA_5G */
			wifi_bbp_write(75, 0x46);
		else
			wifi_bbp_write(75, 0x50);
	}

	/* TX band selection. */
	reg = inic_wifi_reg_read(REG_TX_BAND_CFG);
	reg &= ~0x00000007u;
	if (channel > 14)
		reg |= 0x00000002u; /* TX_BAND_CFG_A */
	else
		reg |= 0x00000004u; /* TX_BAND_CFG_BG */
	if (ht40_minus)
		reg |= 0x00000001u; /* TX_BAND_CFG_HT40_MINUS */
	inic_wifi_reg_write(REG_TX_BAND_CFG, reg);

	/* TX/RX antenna pin configuration. */
	inic_wifi_reg_write(REG_TX_PIN_CFG,
			    wifi_tx_pin_cfg(channel, tx_chains, rx_chains));

	/* Per-rate TX power from EEPROM (TX_PWR_CFG_0..4). */
	for (i = 0; i < 5; i++) {
		inic_u16 e0 = wifi_eeprom_read16(EEPROM_W_TXPOWER_BYRATE + 2 * i);
		inic_u16 e1 = wifi_eeprom_read16(EEPROM_W_TXPOWER_BYRATE + 2 * i + 1);

		reg = (inic_u32)(e0 & 0xffffu) | ((inic_u32)e1 << 16);
		inic_wifi_reg_write(REG_TX_PWR_CFG_0 + (inic_u32)(4 * i), reg);
	}

	/* RT3883 AGC init and bandwidth. */
	wifi_bbp_write(105, ht40 ? 0x04 : 0x34);
	if (rf_channel <= 14)
		reg = (inic_u32)(0x2e + lna_gain);
	else
		reg = (inic_u32)(0x20 + (lna_gain * 5) / 3);
	wifi_bbp_write_with_rx_chain(66, (inic_u8)reg, rx_chains);
	wifi_delay_us(1200);

	/* Restore the RF/baseband control value for the chosen width. */
	wifi_bbp_write(105, ht40 ? 0x04 : 0x34);

	bbp = wifi_bbp_read(4);
	bbp &= (inic_u8)~0x18u;
	if (ht40)
		bbp |= 0x10u; /* BBP4_BANDWIDTH = 2 (40 MHz) */
	wifi_bbp_write(4, bbp);
	bbp = wifi_bbp_read(3);
	if (ht40_minus)
		bbp |= 0x20u; /* BBP3_HT40_MINUS = 1 */
	else
		bbp &= (inic_u8)~0x20u;
	wifi_bbp_write(3, bbp);

	wifi_delay_us(1200);
	reg = inic_wifi_reg_read(REG_CH_IDLE_STA);
	reg = inic_wifi_reg_read(REG_CH_BUSY_STA);
	reg = inic_wifi_reg_read(REG_CH_BUSY_STA_SEC);
	(void)reg;

	wifi_channel = (inic_u32)channel;
	wifi_width = (inic_u32)width;
	wifi_rfcsr8 = wifi_rfcsr_read(8);
	wifi_rfcsr9 = wifi_rfcsr_read(9);
	wifi_rfcsr1 = wifi_rfcsr_read(1);
	wifi_bbp66 = wifi_bbp_read(66);
	return 0;
}

static volatile inic_u32 *wifi_dma_url(const void *p)
{
	return (volatile inic_u32 *)(KSEG1_BASE |
				     ((inic_u32)p & PHYS_MASK));
}

static volatile inic_u8 *wifi_dma_url8(const void *p)
{
	return (volatile inic_u8 *)(KSEG1_BASE |
				    ((inic_u32)p & PHYS_MASK));
}

static inic_u32 wifi_dma_phys(const void *p)
{
	return (inic_u32)p & PHYS_MASK;
}

static void wifi_dma_zero(void *p, inic_u32 len)
{
	volatile inic_u8 *d = wifi_dma_url8(p);
	inic_u32 i;

	for (i = 0; i < len; i++)
		d[i] = 0;
}

static void wifi_dma_init(void)
{
	unsigned int i;
	volatile inic_u32 *d;
	inic_u32 reg;

	/* Stop DMA and reset the ring state. */
	wifi_dma_zero(wifi_tx_desc, sizeof(wifi_tx_desc));
	wifi_dma_zero(wifi_tx_wi, sizeof(wifi_tx_wi));
	wifi_dma_zero(wifi_rx_desc, sizeof(wifi_rx_desc));
	wifi_tx_idx = 0;
	wifi_rx_idx = 0;

	inic_wifi_reg_write(REG_WPDMA_GLO_CFG, WPDMA_GLO_CFG_TX_WRITEBACK);
	inic_wifi_reg_write(REG_DELAY_INT_CFG, 0);

	/* TX ring 2 (AC_BE). Only entry fields are pre-filled. */
	inic_wifi_reg_write(REG_TX_BASE_PTR2, wifi_dma_phys(wifi_tx_desc));
	inic_wifi_reg_write(REG_TX_MAX_CNT2, WIFI_TX_RING);
	inic_wifi_reg_write(REG_TX_CTX_IDX2, 0);
	inic_wifi_reg_write(REG_TX_DTX_IDX2, 0);

	/* RX ring: each descriptor points to a receive buffer. */
	for (i = 0; i < WIFI_RX_RING; i++) {
		d = wifi_dma_url(wifi_rx_desc[i]);
		d[0] = wifi_dma_phys(wifi_rx_buf[i]);
		d[1] = ((WIFI_RX_BUF_SIZE & 0x3fffu) << 16);
		d[2] = 0;
		d[3] = 0;
	}
	inic_wifi_reg_write(REG_RX_BASE_PTR, wifi_dma_phys(wifi_rx_desc));
	inic_wifi_reg_write(REG_RX_MAX_CNT, WIFI_RX_RING);
	inic_wifi_reg_write(REG_RX_CRX_IDX, WIFI_RX_RING - 1);
	inic_wifi_reg_write(REG_RX_DRX_IDX, 0);

	/* The vendor firmware writes 0x65: burst size 2, not 3 (USB default). */
	inic_wifi_reg_write(REG_WPDMA_GLO_CFG,
		WPDMA_GLO_CFG_TX_WRITEBACK |
		(WPDMA_GLO_CFG_BURST_SIZE & (2u << 4)) |
		WPDMA_GLO_CFG_ENABLE_TX_DMA |
		WPDMA_GLO_CFG_ENABLE_RX_DMA);
	__asm__ __volatile__("sync" ::: "memory");

	/* Re-enable MAC RX after the RX ring is ready. */
	reg = inic_wifi_reg_read(REG_MAC_SYS_CTRL);
	reg &= ~MAC_SYS_CTRL_ENABLE_RX;
	inic_wifi_reg_write(REG_MAC_SYS_CTRL, reg);
	wifi_delay_us(50);
	reg |= MAC_SYS_CTRL_ENABLE_TX | MAC_SYS_CTRL_ENABLE_RX;
	inic_wifi_reg_write(REG_MAC_SYS_CTRL, reg);
}

int inic_wifi_tx(const struct inic_wifi_tx_req *req, const inic_u8 *frame,
		 inic_u32 len, struct inic_wifi_tx_rsp *rsp)
{
	volatile inic_u32 *d;
	volatile inic_u8 *wi, *buf;
	inic_u32 idx, phys_wi, phys_buf, word0, word1, phymode, mcs, ack;
	inic_u32 i, dtx, fifo = 0, frame_len;

	if (!wifi_inited)
		return -1;
	if (!req || !rsp || !frame || len < 10 || len > WIFI_TX_BUF_SIZE)
		return -2;
	if (wifi_channel == 0)
		return -4;

	idx = wifi_tx_idx;
	/* Wait only briefly for the next ring slot; never block the main loop. */
	dtx = idx;
	for (i = 0; i < 200; i++) {
		dtx = inic_wifi_reg_read(REG_TX_DTX_IDX2);
		if (dtx == idx)
			break;
		wifi_delay(10);
	}
	if (dtx != idx) {
		inic_memset(rsp, 0, sizeof(*rsp));
		rsp->status = -3;
		rsp->dtx = dtx;
		return 0;
	}
	d = wifi_dma_url(wifi_tx_desc[idx]);
	wi = wifi_dma_url8(wifi_tx_wi[idx]);
	buf = wifi_dma_url8(wifi_tx_buf[idx]);
	phys_wi = wifi_dma_phys(wifi_tx_wi[idx]);
	phys_buf = wifi_dma_phys(wifi_tx_buf[idx]);

	frame_len = len;
	{
		inic_u32 hdrlen = 24, pad = 0;

		if ((frame[0] & 0x0c) == 0x08) {
			if (frame[0] & 0x80) /* QoS data */
				hdrlen += 2;
			if ((frame[1] & 0x03) == 0x03) /* ToDS and FromDS */
				hdrlen += 6;
			if ((frame[0] & 0x80) && (frame[1] & 0x80))
				hdrlen += 4; /* Order: HT control */
		}
		if (len > hdrlen && len + 3 <= WIFI_TX_BUF_SIZE)
			pad = (0u - hdrlen) & 3u;
		if (len + pad > WIFI_TX_BUF_SIZE)
			return -2;
		for (i = 0; i < hdrlen && i < len; i++)
			buf[i] = frame[i];
		for (i = hdrlen; i < hdrlen + pad; i++)
			buf[i] = 0;
		for (i = hdrlen; i < len; i++)
			buf[i + pad] = frame[i];
		len += pad;
	}
	for (i = 0; i < 16; i++)
		wi[i] = 0;

	if (req->rate & 0x80u) {
		phymode = 2; /* HT mixed mode */
		mcs = req->rate & 0x7f;
	} else if (req->rate < 4) {
		phymode = 0; /* CCK */
		mcs = req->rate & 0x7f;
	} else {
		phymode = 1; /* OFDM */
		mcs = (req->rate - 4) & 0x7f;
	}
	if (mcs > 7 && phymode == 1)
		mcs = 7;
	ack = req->flags & INIC_WIFI_TXF_ACK;

	/* TXWI word 0: PHYMODE, MCS, TX_OP=3 (backoff), TS (TSF timestamp). */
	word0 = (phymode << 30) | (mcs << 16) | (3u << 8);
	if (wifi_width != INIC_WIFI_WIDTH_20)
		word0 |= 1u << 23; /* BW_40: duplicate legacy / send HT at 40 MHz */
	if (req->flags & INIC_WIFI_TXF_TS)
		word0 |= 1u << 3;
	/* TXWI word 1: ACK, logical length (no L2 pad), WCID (0xff), PID_MGMT. */
	word1 = ack | (0xffu << 8) | ((frame_len & 0x0fff) << 16) | (5u << 28);
	wi[0] = (inic_u8)word0;
	wi[1] = (inic_u8)(word0 >> 8);
	wi[2] = (inic_u8)(word0 >> 16);
	wi[3] = (inic_u8)(word0 >> 24);
	wi[4] = (inic_u8)word1;
	wi[5] = (inic_u8)(word1 >> 8);
	wi[6] = (inic_u8)(word1 >> 16);
	wi[7] = (inic_u8)(word1 >> 24);

	/* TX descriptor for entry idx. */
	d[0] = phys_wi;
	d[1] = (len & 0x3fffu) | 0x4000u | (16u << 16);
	d[2] = phys_buf;
	d[3] = 0x01000000u | 0x04000000u; /* WIV=1, QSEL=2 */
	__asm__ __volatile__("sync" ::: "memory");
	wifi_tx_idx = (idx + 1) % WIFI_TX_RING;
	inic_wifi_reg_write(REG_TX_CTX_IDX2, wifi_tx_idx);

	/* Transmit asynchronously: hardware retries on its own. */
	dtx = inic_wifi_reg_read(REG_TX_DTX_IDX2);
	fifo = inic_wifi_reg_read(REG_TX_STA_FIFO);
	inic_memset(rsp, 0, sizeof(*rsp));
	rsp->status = 0;
	rsp->dtx = dtx;
	rsp->tx_fifo = fifo;
	return 0;
}

int inic_wifi_rx(struct inic_wifi_rx_rsp *rsp, inic_u8 *frame, inic_u32 maxlen)
{
	volatile inic_u32 *d;
	volatile inic_u8 *wi, *buf;
	inic_u32 idx, w0, w1, w2, w3, w4, len, i, hdrlen = 0, pad = 0;
	inic_u32 intr;

	if (!wifi_inited)
		return -1;
	if (!rsp || !frame)
		return -2;

	idx = wifi_rx_idx;
	d = wifi_dma_url(wifi_rx_desc[idx]);
	if (!(d[1] & 0x80000000u)) {
		inic_memset(rsp, 0, sizeof(*rsp));
		rsp->status = -1;
		return 0;
	}

	/* Acknowledge the RX interrupt in polling mode. */
	intr = inic_wifi_reg_read(REG_INT_SOURCE_CSR);
	if (intr)
		inic_wifi_reg_write(REG_INT_SOURCE_CSR, intr);

	wi = wifi_dma_url8(wifi_rx_buf[idx]);
	buf = wi + WIFI_RX_WI_SIZE;
	w0 = (inic_u32)wi[0] | ((inic_u32)wi[1] << 8) |
	     ((inic_u32)wi[2] << 16) | ((inic_u32)wi[3] << 24);
	w1 = (inic_u32)wi[4] | ((inic_u32)wi[5] << 8) |
	     ((inic_u32)wi[6] << 16) | ((inic_u32)wi[7] << 24);
	w2 = (inic_u32)wi[8] | ((inic_u32)wi[9] << 8) |
	     ((inic_u32)wi[10] << 16) | ((inic_u32)wi[11] << 24);
	w3 = (inic_u32)wi[12] | ((inic_u32)wi[13] << 8) |
	     ((inic_u32)wi[14] << 16) | ((inic_u32)wi[15] << 24);
	w4 = (inic_u32)wi[16] | ((inic_u32)wi[17] << 8) |
	     ((inic_u32)wi[18] << 16) | ((inic_u32)wi[19] << 24);

	len = (w0 >> 16) & 0x0fff;
	if (len > WIFI_RX_BUF_SIZE - WIFI_RX_WI_SIZE)
		len = WIFI_RX_BUF_SIZE - WIFI_RX_WI_SIZE;
	if (len > maxlen)
		len = maxlen;

	/* Remove L2 padding between the 802.11 header and payload. */
	if (d[3] & 0x4000u) {
		hdrlen = 24;
		if (len >= 2) {
			inic_u8 fc0 = buf[0];

			if ((fc0 & 0x0c) == 0x08) { /* data frame */
				if (fc0 & 0x80) /* QoS data: QoS control field */
					hdrlen += 2;
				if ((fc0 & 0x80) && (buf[1] & 0x80))
					hdrlen += 4; /* Order: HT control field */
			}
		}
		if (hdrlen > 0 && hdrlen < len) {
			pad = (0u - hdrlen) & 3u;
			if (pad && hdrlen + pad > len)
				pad = 0;
		}
	}
	for (i = 0; i < len; i++) {
		if (pad && i >= hdrlen)
			frame[i] = buf[i + pad];
		else
			frame[i] = buf[i];
	}

	/* Re-arm the RX descriptor and advance the ring. */
	d[1] = 0;
	__asm__ __volatile__("sync" ::: "memory");
	inic_wifi_reg_write(REG_RX_CRX_IDX, idx);
	wifi_rx_idx = (idx + 1) % WIFI_RX_RING;

	inic_memset(rsp, 0, sizeof(*rsp));
	rsp->status = 0;
	rsp->len = len;
	rsp->rxwi0 = w0;
	rsp->rxwi1 = w1;
	rsp->rxwi2 = w2;
	rsp->rxwi3 = w3;
	rsp->rxwi4 = w4;
	return 0;
}

/*
 * Hardware beaconing, following rt2800_write_beacon()/rt2800_config_intf():
 * the beacon (TXWI + frame) lives in the MAC's beacon memory and the TBTT
 * timer transmits it every beacon interval.
 */
#define WIFI_BEACON_SLOT_SIZE 0x200u
#define WIFI_TXWI_SIZE 16u

int inic_wifi_beacon_set(const inic_u8 *frame, inic_u32 len,
			 inic_u32 interval_tu, int band5)
{
	static inic_u8 blk[WIFI_BEACON_SLOT_SIZE];
	inic_u32 base = wifi_beacon_base(0), word0, word1, total, i, reg;

	if (!wifi_inited)
		return -1;
	if (!frame || len < 24 || len + WIFI_TXWI_SIZE > WIFI_BEACON_SLOT_SIZE ||
	    interval_tu < 1 || interval_tu > 0xffffu / 16u)
		return -2;

	/* Stop beaconing while the template is replaced. */
	reg = inic_wifi_reg_read(RT_R_BCN_TIME_CFG);
	SETF(reg, BCN_TIME_CFG_TSF_TICKING, 0);
	SETF(reg, BCN_TIME_CFG_TBTT_ENABLE, 0);
	SETF(reg, BCN_TIME_CFG_BEACON_GEN, 0);
	inic_wifi_reg_write(RT_R_BCN_TIME_CFG, reg);

	/*
	 * TXWI: TS (hardware timestamp), TX_OP backoff, lowest mandatory rate
	 * of the band; NSEQ, broadcast WCID, no ACK.
	 */
	word0 = (1u << 3) | (3u << 8);
	if (band5)
		word0 |= 1u << 30; /* OFDM 6 Mbit/s */
	if (wifi_width != INIC_WIFI_WIDTH_20)
		word0 |= 1u << 23; /* BW_40 */
	/* PACKETID_QUEUE=QID_BCN(15)&3, PACKETID_ENTRY=1, NSEQ, WCID=0xff. */
	word1 = (7u << 28) | (1u << 1) | (0xffu << 8) |
		((len & 0x0fffu) << 16);

	inic_memset(blk, 0, sizeof(blk));
	inic_put_le32(blk + 0, word0);
	inic_put_le32(blk + 4, word1);
	inic_memcpy(blk + WIFI_TXWI_SIZE, frame, len);
	total = (WIFI_TXWI_SIZE + len + 3u) & ~3u;
	for (i = 0; i < total; i += 4)
		inic_wifi_reg_write(base + i, inic_get_le32(blk + i));

	/* AP beacon queue parameters and beacon offset (BEACON_BASE0 0x7800). */
	reg = inic_wifi_reg_read(RT_R_TBTT_SYNC_CFG);
	SETF(reg, TBTT_SYNC_CFG_BCN_CWMIN, 0);
	SETF(reg, TBTT_SYNC_CFG_BCN_AIFSN, 1);
	SETF(reg, TBTT_SYNC_CFG_BCN_EXP_WIN, 32);
	SETF(reg, TBTT_SYNC_CFG_TBTT_ADJUST, 0);
	inic_wifi_reg_write(RT_R_TBTT_SYNC_CFG, reg);
	inic_wifi_reg_write(RT_R_BCN_OFFSET0, 0x000000e0u);
	inic_wifi_reg_write(RT_R_BCN_OFFSET1, 0x00000000u);
	reg = inic_wifi_reg_read(REG_MAC_BSSID_DW1);
	reg = (reg & ~0xff000000u) | (0u << 24); /* BSS_BCN_NUM=0 */
	inic_wifi_reg_write(REG_MAC_BSSID_DW1, reg);

	reg = inic_wifi_reg_read(RT_R_BCN_TIME_CFG);
	SETF(reg, BCN_TIME_CFG_BEACON_INTERVAL, interval_tu * 16u);
	SETF(reg, BCN_TIME_CFG_TSF_TICKING, 1);
	SETF(reg, BCN_TIME_CFG_TSF_SYNC, 3); /* AP */
	SETF(reg, BCN_TIME_CFG_TBTT_ENABLE, 1);
	SETF(reg, BCN_TIME_CFG_BEACON_GEN, 1);
	inic_wifi_reg_write(RT_R_BCN_TIME_CFG, reg);
	return 0;
}

/* Patch TIM bytes in the live beacon template; TBTT keeps running. */
int inic_wifi_beacon_tim(inic_u32 off, const inic_u8 *data, inic_u32 len)
{
	inic_u32 base, start, end, addr, i;

	if (!wifi_inited || !data || !len || off + len > WIFI_BEACON_SLOT_SIZE)
		return -1;
	base = wifi_beacon_base(0) + WIFI_TXWI_SIZE;
	start = (base + off) & ~3u;
	end = (base + off + len + 3u) & ~3u;
	for (addr = start; addr < end; addr += 4) {
		inic_u32 reg = inic_wifi_reg_read(addr);

		for (i = 0; i < 4; i++) {
			inic_u32 pos = addr + i;

			if (pos >= base + off && pos < base + off + len) {
				inic_u32 sh = (pos & 3u) * 8u;

				reg = (reg & ~(0xffu << sh)) |
				      ((inic_u32)data[pos - (base + off)] << sh);
			}
		}
		inic_wifi_reg_write(addr, reg);
	}
	return 0;
}

void inic_wifi_beacon_stop(void)
{
	inic_u32 reg, base = wifi_beacon_base(0), i;

	if (!wifi_inited)
		return;
	reg = inic_wifi_reg_read(RT_R_BCN_TIME_CFG);
	SETF(reg, BCN_TIME_CFG_TBTT_ENABLE, 0);
	SETF(reg, BCN_TIME_CFG_BEACON_GEN, 0);
	inic_wifi_reg_write(RT_R_BCN_TIME_CFG, reg);
	/* Clear the TXWI so a stale beacon cannot be sent. */
	for (i = 0; i < WIFI_TXWI_SIZE; i += 4)
		inic_wifi_reg_write(base + i, 0);
}

/*
 * Free-running microsecond clock for station mode: infrastructure TSF sync
 * without beacons. Used only as the firmware time base.
 */
void inic_wifi_tsf_start(void)
{
	inic_u32 reg;

	if (!wifi_inited)
		return;
	reg = inic_wifi_reg_read(RT_R_BCN_TIME_CFG);
	SETF(reg, BCN_TIME_CFG_TSF_TICKING, 0);
	SETF(reg, BCN_TIME_CFG_TBTT_ENABLE, 0);
	SETF(reg, BCN_TIME_CFG_BEACON_GEN, 0);
	SETF(reg, BCN_TIME_CFG_TSF_SYNC, 2); /* infra */
	SETF(reg, BCN_TIME_CFG_TSF_TICKING, 1);
	inic_wifi_reg_write(RT_R_BCN_TIME_CFG, reg);
}

/* Factory MAC; fails while no EEPROM image was supplied. */
int inic_wifi_get_mac(inic_u8 mac[6])
{
	inic_u32 i, any = 0;

	if (!wifi_eeprom_loaded)
		return -1;
	for (i = 0; i < 6; i++) {
		mac[i] = wifi_eeprom[INIC_WIFI_EEPROM_MAC_OFFSET + i];
		any |= mac[i];
	}
	return any ? 0 : -1;
}

int inic_wifi_init(void)
{
	inic_s32 status;
	inic_u32 reg;

	status = wifi_init_mac();
	if (!status) {
		wifi_init_registers();
		wifi_init_bbp_3883();
		wifi_init_rfcsr_3883();
		/*
		 * Apply the crystal frequency offset (RF17) at init. The RT5392
		 * 2.4 GHz radio shares the reference clock with RT3883 and does
		 * not radiate until RF17 has the EEPROM calibration code.
		 */
		if (wifi_eeprom_loaded)
			wifi_freq_cal_mode1((inic_u8)(wifi_eeprom_read16(EEPROM_W_FREQ) & 0xff));

		/* Enable TX first, then RX, like rt2800_enable_radio. */
		reg = inic_wifi_reg_read(REG_MAC_SYS_CTRL);
		reg |= MAC_SYS_CTRL_ENABLE_TX;
		inic_wifi_reg_write(REG_MAC_SYS_CTRL, reg);
		wifi_delay(WIFI_BUSY_DELAY);

		if (wifi_eeprom_loaded) {
			inic_u32 mac0 = (inic_u32)wifi_eeprom[4] |
				((inic_u32)wifi_eeprom[5] << 8) |
				((inic_u32)wifi_eeprom[6] << 16) |
				((inic_u32)wifi_eeprom[7] << 24);
			inic_u32 mac1 = (inic_u32)wifi_eeprom[8] |
				((inic_u32)wifi_eeprom[9] << 8) |
				(0xffu << 16); /* UNICAST_TO_ME_MASK */
			inic_u32 bssid1 = (inic_u32)wifi_eeprom[8] |
				((inic_u32)wifi_eeprom[9] << 8) |
				(3u << 16); /* BSS_ID_MASK */

			inic_wifi_reg_write(REG_MAC_ADDR_DW0, mac0);
			inic_wifi_reg_write(REG_MAC_ADDR_DW1, mac1);
			inic_wifi_reg_write(REG_MAC_BSSID_DW0, mac0);
			inic_wifi_reg_write(REG_MAC_BSSID_DW1, bssid1);
		}
		reg = inic_wifi_reg_read(REG_MAC_SYS_CTRL);
		reg |= MAC_SYS_CTRL_ENABLE_TX | MAC_SYS_CTRL_ENABLE_RX;
		inic_wifi_reg_write(REG_MAC_SYS_CTRL, reg);
		wifi_dma_init();
	}

	wifi_inited = 1;
	wifi_init_status = status;
	wifi_bbp_version = wifi_bbp_read(0);
	wifi_rfcsr0 = wifi_rfcsr_read(0);
	wifi_rfcsr1 = wifi_rfcsr_read(1);
	wifi_mac_status = inic_wifi_reg_read(REG_MAC_STATUS_CFG);
	return (int)status;
}

void inic_wifi_get_info(struct inic_wifi_info *info)
{
	inic_u32 csr0, i;

	inic_memset(info, 0, sizeof(*info));
	csr0 = inic_wifi_reg_read(INIC_WIFI_MAC_CSR0);
	info->mac_csr0 = csr0;
	info->chipset = csr0 >> 16;
	info->revision = csr0 & 0xffff;
	info->mac_sys_ctrl = inic_wifi_reg_read(INIC_WIFI_MAC_SYS_CTRL);
	info->eeprom_loaded = wifi_eeprom_loaded;

	for (i = 0; i < 6; i++) {
		if (wifi_eeprom_loaded)
			info->mac[i] = wifi_eeprom[INIC_WIFI_EEPROM_MAC_OFFSET + i];
		else
			info->mac[i] = inic_wifi_eeprom_read8(
				INIC_WIFI_EEPROM_MAC_OFFSET + i);
	}
	info->mac[6] = 0;
	info->mac[7] = 0;

	info->rf_type = INIC_WIFI_RF_RT3883;
	info->init_status = -100;
	if (wifi_inited) {
		info->bbp_version = wifi_bbp_version;
		info->rfcsr0 = wifi_rfcsr0;
		info->rfcsr1 = wifi_rfcsr1;
		info->init_status = wifi_init_status;
		info->mac_status = wifi_mac_status;
		info->rfcsr3 = wifi_rfcsr_read(3);
		info->rfcsr6 = wifi_rfcsr_read(6);
		info->rfcsr17 = wifi_rfcsr_read(17);
		info->rfcsr33 = wifi_rfcsr_read(33);
		info->rfcsr36 = wifi_rfcsr_read(36);
		info->rfcsr57 = wifi_rfcsr_read(57);
		info->bbp3 = wifi_bbp_read(3);
		info->bbp4 = wifi_bbp_read(4);
		info->bbp49 = wifi_bbp_read(49);
		info->bbp70 = wifi_bbp_read(70);
		info->bbp105 = wifi_bbp_read(105);
		info->tx_band_cfg = inic_wifi_reg_read(REG_TX_BAND_CFG);
		info->tx_pin_cfg = inic_wifi_reg_read(REG_TX_PIN_CFG);
		info->mac_sys_ctrl = inic_wifi_reg_read(REG_MAC_SYS_CTRL);
	}
	if (wifi_channel) {
		info->channel = wifi_channel;
		info->rfcsr8 = wifi_rfcsr8;
		info->rfcsr9 = wifi_rfcsr9;
		info->rfcsr1 = wifi_rfcsr1;
		info->bbp66 = wifi_bbp66;
	}
}
