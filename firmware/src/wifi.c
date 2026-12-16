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
static inic_u32 wifi_channel;
static inic_u32 wifi_rfcsr8;
static inic_u32 wifi_rfcsr9;
static inic_u32 wifi_bbp66;

static void wifi_delay(volatile inic_u32 n)
{
	while (n--)
		__asm__ __volatile__("" ::: "memory");
}

static void wifi_delay_us(unsigned int us)
{
	wifi_delay(us * 20u);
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

int inic_wifi_set_channel(int channel)
{
	const struct wifi_channel_entry *entry = 0;
	unsigned int i, count = sizeof(wifi_channels_3853) /
				 sizeof(wifi_channels_3853[0]);
	inic_u16 nic_conf0, nic_conf1;
	int tx_chains, rx_chains, lna_gain = 0;
	inic_u8 pwr1, pwr2, pwr3, rfcsr, bbp;
	unsigned int pwr_idx;
	inic_u32 reg;

	if (!wifi_inited)
		return -1;
	if (!wifi_eeprom_loaded)
		return -3;
	for (i = 0; i < count; i++) {
		if (wifi_channels_3853[i].channel == (inic_u16)channel) {
			entry = &wifi_channels_3853[i];
			break;
		}
	}
	if (!entry)
		return -2;

	nic_conf0 = wifi_eeprom_read16(EEPROM_W_NIC_CONF0);
	nic_conf1 = wifi_eeprom_read16(EEPROM_W_NIC_CONF1);
	rx_chains = nic_conf0 & 0x0f;
	tx_chains = (nic_conf0 >> 4) & 0x0f;
	if (rx_chains < 1 || rx_chains > 3)
		rx_chains = 3;
	if (tx_chains < 1 || tx_chains > 3)
		tx_chains = 3;
	wifi_lna_gain(channel, &lna_gain);

	/* RT3883 BBP adjustment. */
	bbp = (channel > 14) ? 0x48 : 0x38;
	wifi_bbp_write_with_rx_chain(66, bbp, rx_chains);
	wifi_bbp_write(69, 0x12);
	wifi_bbp_write(70, channel <= 14 ? 0x0a : 0x00);
	wifi_bbp_write(73, 0x10);
	wifi_bbp_write(62, channel > 14 ? 0x1d : 0x2d);
	wifi_bbp_write(63, channel > 14 ? 0x1d : 0x2d);
	wifi_bbp_write(64, channel > 14 ? 0x1d : 0x2d);

	/* RF3853 channel programming (HT20). */
	wifi_rfcsr_write(6, channel <= 14 ? 0x40 :
			    (channel < 132 ? 0x80 : 0x40));
	wifi_rfcsr_write(8, entry->rf1);
	wifi_rfcsr_write(9, entry->rf3);
	wifi_rfcsr_write(11, channel <= 14 ? 0x46 : 0x48);
	wifi_rfcsr_write(12, channel <= 14 ? 0x1a : 0x52);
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
	rfcsr &= (inic_u8)~0x06;
	wifi_rfcsr_write(30, rfcsr);

	wifi_rfcsr_write(31, channel <= 14 ? 0xa0 : 0x80);
	wifi_rfcsr_write(32, 0xd8);
	wifi_rfcsr_write(34, channel <= 14 ? 0x3c : 0x20);

	rfcsr = wifi_rfcsr_read(36);
	if (channel <= 14)
		rfcsr |= RFCSR36_RF_BS;
	else
		rfcsr &= (inic_u8)~RFCSR36_RF_BS;
	wifi_rfcsr_write(36, rfcsr);

	if (channel <= 14)
		rfcsr = 0x23;
	else if (channel < 100)
		rfcsr = 0x36;
	else if (channel < 132)
		rfcsr = 0x32;
	else
		rfcsr = 0x30;
	wifi_rfcsr_write(39, rfcsr);

	wifi_rfcsr_write(44, channel <= 14 ? 0x93 : 0x9b);
	if (channel <= 14)
		rfcsr = 0xbb;
	else if (channel < 100)
		rfcsr = 0xeb;
	else if (channel < 132)
		rfcsr = 0xb3;
	else
		rfcsr = 0x9b;
	wifi_rfcsr_write(45, rfcsr);

	wifi_rfcsr_write(49, channel <= 14 ? 0x8e : 0x8a);
	wifi_rfcsr_write(50, 0x86);
	wifi_rfcsr_write(51, channel <= 14 ? 0x75 : 0x51);
	wifi_rfcsr_write(52, channel <= 14 ? 0x45 : 0x05);

	/* Default TX power from EEPROM. */
	if (channel <= 14)
		pwr_idx = (unsigned int)(channel - 1);
	else
		pwr_idx = i - 14;
	if (channel <= 14) {
		pwr1 = wifi_eeprom_byte(EEPROM_W_TXPOWER_BG1, pwr_idx) & 0x1f;
		pwr2 = wifi_eeprom_byte(EEPROM_W_TXPOWER_BG2, pwr_idx) & 0x1f;
		pwr3 = wifi_eeprom_byte(EEPROM_W_EXT_TXPOWER_BG3, pwr_idx) & 0x1f;
	} else {
		inic_u8 p1 = wifi_eeprom_byte(EEPROM_W_TXPOWER_A1, pwr_idx) & 0x1f;
		inic_u8 p2 = wifi_eeprom_byte(EEPROM_W_TXPOWER_A2, pwr_idx) & 0x1f;
		inic_u8 p3 = wifi_eeprom_byte(EEPROM_W_EXT_TXPOWER_A3, pwr_idx) & 0x1f;

		pwr1 = 0x48 | ((p1 & 0x18) << 1) | (p1 & 0x7);
		pwr2 = 0x48 | ((p2 & 0x18) << 1) | (p2 & 0x7);
		pwr3 = 0x48 | ((p3 & 0x18) << 1) | (p3 & 0x7);
	}
	wifi_rfcsr_write(53, pwr1);
	wifi_rfcsr_write(54, pwr2);
	wifi_rfcsr_write(55, pwr3);

	bbp = (inic_u8)((pwr1 >> 5) | ((pwr2 & 0xe0) >> 1));
	wifi_bbp_write(109, bbp);
	bbp = wifi_bbp_read(110);
	bbp = (inic_u8)((bbp & 0x0f) | ((pwr3 & 0xe0) >> 1));
	wifi_bbp_write(110, bbp);

	wifi_rfcsr_write(57, channel <= 14 ? 0x6e : 0x3e);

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

	if (channel <= 14) {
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
	inic_wifi_reg_write(REG_TX_BAND_CFG, reg);

	/* TX/RX antenna pin configuration. */
	inic_wifi_reg_write(REG_TX_PIN_CFG,
			    wifi_tx_pin_cfg(channel, tx_chains, rx_chains));

	/* RT3883 AGC init and HT20 bandwidth. */
	wifi_bbp_write(105, 0x34);
	if (channel <= 14)
		reg = (inic_u32)(0x2e + lna_gain);
	else
		reg = (inic_u32)(0x20 + (lna_gain * 5) / 3);
	wifi_bbp_write_with_rx_chain(66, (inic_u8)reg, rx_chains);
	wifi_delay_us(1200);

	bbp = wifi_bbp_read(4);
	bbp &= (inic_u8)~0x18u; /* BBP4_BANDWIDTH = 0 (HT20) */
	wifi_bbp_write(4, bbp);
	bbp = wifi_bbp_read(3);
	bbp &= (inic_u8)~0x20u; /* BBP3_HT40_MINUS = 0 */
	wifi_bbp_write(3, bbp);

	wifi_delay_us(1200);
	reg = inic_wifi_reg_read(REG_CH_IDLE_STA);
	reg = inic_wifi_reg_read(REG_CH_BUSY_STA);
	reg = inic_wifi_reg_read(REG_CH_BUSY_STA_SEC);
	(void)reg;

	wifi_channel = (inic_u32)channel;
	wifi_rfcsr8 = wifi_rfcsr_read(8);
	wifi_rfcsr9 = wifi_rfcsr_read(9);
	wifi_rfcsr1 = wifi_rfcsr_read(1);
	wifi_bbp66 = wifi_bbp_read(66);
	return 0;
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
	if (wifi_channel) {
		info->channel = wifi_channel;
		info->rfcsr8 = wifi_rfcsr8;
		info->rfcsr9 = wifi_rfcsr9;
		info->rfcsr1 = wifi_rfcsr1;
		info->bbp66 = wifi_bbp66;
	}
}
