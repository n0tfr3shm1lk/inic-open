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
#define REG_MAC_STATUS_CFG  0x1200u
#define REG_PWR_PIN_CFG     0x1204u
#define REG_H2M_MAILBOX_CSR 0x7010u
#define REG_H2M_BBP_AGENT   0x7028u

/* MAC_SYS_CTRL fields. */
#define MAC_SYS_CTRL_RESET_CSR  0x00000001u
#define MAC_SYS_CTRL_RESET_BBP  0x00000002u
#define MAC_SYS_CTRL_ENABLE_TX  0x00000004u
#define MAC_SYS_CTRL_ENABLE_RX  0x00000008u

/* WPDMA_GLO_CFG fields. */
#define WPDMA_GLO_CFG_TX_DMA_BUSY 0x00000002u
#define WPDMA_GLO_CFG_RX_DMA_BUSY 0x00000008u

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
#define RFCSR2_RESCAL_BP   0x40u
#define RFCSR2_RESCAL_EN   0x80u

#define WIFI_BUSY_COUNT 100u
#define WIFI_BUSY_DELAY 100u

static inic_u8 wifi_eeprom[INIC_WIFI_EEPROM_SIZE];
static inic_u32 wifi_eeprom_loaded;
static inic_u32 wifi_inited;
static inic_s32 wifi_init_status;
static inic_u32 wifi_bbp_version;
static inic_u32 wifi_rfcsr0;
static inic_u32 wifi_rfcsr1;
static inic_u32 wifi_mac_status;

static void wifi_delay(volatile inic_u32 n)
{
	while (n--)
		__asm__ __volatile__("" ::: "memory");
}

inic_u32 inic_wifi_reg_read(inic_u32 off)
{
	return *(volatile inic_u32 *)UNCACHED(INIC_WIFI_MAC_BASE + off);
}

void inic_wifi_reg_write(inic_u32 off, inic_u32 val)
{
	*(volatile inic_u32 *)UNCACHED(INIC_WIFI_MAC_BASE + off) = val;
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
	wifi_delay(WIFI_BUSY_DELAY);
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

	/* TODO: get the actual ECO value from the SoC. */
	const unsigned int eco = 5;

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
		wifi_rfcsr_write(33, 0x32);
	}

	rfcsr = wifi_rfcsr_read(2);
	rfcsr &= (inic_u8)~RFCSR2_RESCAL_BP;
	rfcsr |= RFCSR2_RESCAL_EN;
	wifi_rfcsr_write(2, rfcsr);
	wifi_delay(WIFI_BUSY_DELAY);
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
	SETF(reg, RX_FILTER_CFG_DROP_PSPOLL, 1);
	SETF(reg, RX_FILTER_CFG_DROP_BA, 0);
	SETF(reg, RX_FILTER_CFG_DROP_BAR, 1);
	SETF(reg, RX_FILTER_CFG_DROP_CNTL, 1);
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

int inic_wifi_init(void)
{
	inic_s32 status;
	inic_u32 reg;

	status = wifi_init_mac();
	if (!status) {
		wifi_init_registers();
		wifi_init_bbp_3883();
		wifi_init_rfcsr_3883();

		/* Enable TX first, then RX, like rt2800_enable_radio. */
		reg = inic_wifi_reg_read(REG_MAC_SYS_CTRL);
		reg |= MAC_SYS_CTRL_ENABLE_TX;
		inic_wifi_reg_write(REG_MAC_SYS_CTRL, reg);
		wifi_delay(WIFI_BUSY_DELAY);

		reg = inic_wifi_reg_read(REG_MAC_SYS_CTRL);
		reg |= MAC_SYS_CTRL_ENABLE_TX | MAC_SYS_CTRL_ENABLE_RX;
		inic_wifi_reg_write(REG_MAC_SYS_CTRL, reg);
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
	}
}
