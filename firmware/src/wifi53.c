/* SPDX-License-Identifier: GPL-2.0 */
/*
 * RT5392L PCIe Wi-Fi bring-up for the second radio (2.4 GHz).
 *
 * The MAC/BBP/RF registers are at BAR0 of the RT5392 endpoint, mapped by
 * arch/mips/pci.c at 0xC0000000. The 512-byte EEPROM image is loaded by
 * the host. The init sequence follows mainline rt2800lib (RT5392/RF5392).
 */
#include "wifi.h"
#include "util.h"

#define REG_AUX_CTRL        0x010cu
#define REG_PBF_SYS_CTRL    0x0400u
#define REG_WPDMA_GLO_CFG   0x0208u
#define REG_WPDMA_RST_IDX   0x020cu
#define REG_RF_CSR_CFG      0x0500u
#define REG_OPT_14_CSR      0x0114u
#define REG_MAC_SYS_CTRL    0x1004u
#define REG_BBP_CSR_CFG     0x101cu
#define REG_MAC_ADDR_DW0    0x1008u
#define REG_MAC_ADDR_DW1    0x100cu
#define REG_MAC_BSSID_DW0   0x1010u
#define REG_MAC_BSSID_DW1   0x1014u
#define REG_MAC_STATUS_CFG  0x1200u
#define REG_HOST_CMD_CSR    0x0404u
#define REG_H2M_MAILBOX_CSR 0x7010u
#define REG_H2M_BBP_AGENT   0x7028u
#define REG_PWR_PIN_CFG     0x1204u
#define REG_FIRMWARE_BASE   0x2000u
#define REG_TX_BAND_CFG     0x132cu
#define REG_TX_PIN_CFG      0x1328u
#define REG_CH_IDLE_STA     0x1130u
#define REG_CH_BUSY_STA     0x1134u
#define REG_CH_BUSY_STA_SEC 0x1138u

#define MAC_SYS_CTRL_RESET_CSR  0x00000001u
#define MAC_SYS_CTRL_RESET_BBP  0x00000002u
#define MAC_SYS_CTRL_ENABLE_TX  0x00000004u
#define MAC_SYS_CTRL_ENABLE_RX  0x00000008u

#define BBP_CSR_CFG_VALUE        0x000000ffu
#define BBP_CSR_CFG_READ_CONTROL 0x00010000u
#define BBP_CSR_CFG_BUSY         0x00020000u
#define BBP_CSR_CFG_BBP_RW_MODE  0x00080000u

#define RF_CSR_CFG_DATA    0x000000ffu
#define RF_CSR_CFG_WRITE   0x00010000u
#define RF_CSR_CFG_BUSY    0x00020000u

#define WPDMA_GLO_CFG_ENABLE_TX_DMA 0x00000001u
#define WPDMA_GLO_CFG_ENABLE_RX_DMA 0x00000004u
#define WPDMA_GLO_CFG_TX_WRITEBACK  0x00000040u
#define WPDMA_RST_IDX_ALL           0x0001003fu

#define MAC_STATUS_BBP_RF_BUSY 0x00000003u

#define WIFI_BUSY_COUNT 100u
#define WIFI_BUSY_DELAY 100u

extern volatile inic_u8 *inic_pci_reg_ptr(inic_u32 off);

/* Extended EEPROM word indices (SDK layout, byte offset = 2 * word). */
#define E53_W_NIC_CONF0   0x1au /* 0x34 */
#define E53_W_NIC_CONF1   0x1bu /* 0x36 */
#define E53_W_FREQ        0x1du /* 0x3a */
#define E53_W_LNA         0x22u /* 0x44 */
#define E53_W_TXPOWER_BG1 0x29u /* 0x52 */
#define E53_W_TXPOWER_BG2 0x30u /* 0x60 */

#define WIFI53_FW_SIZE 8192u

inic_u8 wifi53_eeprom[INIC_WIFI_EEPROM_SIZE];
static inic_u8 wifi53_fw[WIFI53_FW_SIZE];
static inic_u32 wifi53_fw_loaded;
static inic_u32 wifi53_eeprom_loaded;
static inic_u32 wifi53_inited;
static inic_s32 wifi53_init_status;
static inic_u32 wifi53_channel;
static inic_u32 wifi53_bbp_version;
static inic_u32 wifi53_rfcsr0;
static inic_u32 wifi53_rfcsr1;
static inic_u32 wifi53_mac_status;
static inic_u32 wifi53_rfcsr8;
static inic_u32 wifi53_rfcsr9;
static inic_u32 wifi53_bbp66;

static void wifi53_delay(volatile inic_u32 n)
{
	while (n--)
		__asm__ __volatile__("" ::: "memory");
}

static void wifi53_delay_us(unsigned int us)
{
	wifi53_delay(us * 100u);
}

static volatile inic_u32 *wifi53_reg(inic_u32 off)
{
	return (volatile inic_u32 *)(inic_pci_reg_ptr(off));
}

static inic_u32 r53_read(inic_u32 off)
{
	return *wifi53_reg(off);
}

static void r53_write(inic_u32 off, inic_u32 val)
{
	*wifi53_reg(off) = val;
}

static int r53_wait(inic_u32 off, inic_u32 mask, inic_u32 want)
{
	inic_u32 i;

	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		if ((r53_read(off) & mask) == want)
			return 0;
		wifi53_delay(WIFI_BUSY_DELAY);
	}
	return -1;
}

static void r53_bbp_write(inic_u8 word, inic_u8 value)
{
	if (r53_wait(REG_BBP_CSR_CFG, BBP_CSR_CFG_BUSY, 0))
		return;
	r53_write(REG_BBP_CSR_CFG,
		  BBP_CSR_CFG_BBP_RW_MODE | BBP_CSR_CFG_BUSY |
		  ((inic_u32)word << 8) | value);
}

static inic_u8 r53_bbp_read(inic_u8 word)
{
	inic_u32 reg;

	if (r53_wait(REG_BBP_CSR_CFG, BBP_CSR_CFG_BUSY, 0))
		return 0xff;
	r53_write(REG_BBP_CSR_CFG,
		  BBP_CSR_CFG_BBP_RW_MODE | BBP_CSR_CFG_BUSY |
		  BBP_CSR_CFG_READ_CONTROL | ((inic_u32)word << 8));
	if (r53_wait(REG_BBP_CSR_CFG, BBP_CSR_CFG_BUSY, 0))
		return 0xff;
	reg = r53_read(REG_BBP_CSR_CFG);
	return (inic_u8)(reg & BBP_CSR_CFG_VALUE);
}

static void r53_rfcsr_write(inic_u8 word, inic_u8 value)
{
	if (r53_wait(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0))
		return;
	r53_write(REG_RF_CSR_CFG,
		  RF_CSR_CFG_WRITE | RF_CSR_CFG_BUSY |
		  ((inic_u32)(word & 0x7f) << 8) | value);
	r53_wait(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0);
}

static inic_u8 r53_rfcsr_read(inic_u8 word)
{
	inic_u32 reg;

	if (r53_wait(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0))
		return 0xff;
	r53_write(REG_RF_CSR_CFG,
		  RF_CSR_CFG_BUSY | ((inic_u32)(word & 0x7f) << 8));
	if (r53_wait(REG_RF_CSR_CFG, RF_CSR_CFG_BUSY, 0))
		return 0xff;
	reg = r53_read(REG_RF_CSR_CFG);
	return (inic_u8)(reg & RF_CSR_CFG_DATA);
}

static void r53_rf_init_calibration(inic_u8 reg)
{
	inic_u8 value;

	value = r53_rfcsr_read(reg);
	value |= 0x80;
	r53_rfcsr_write(reg, value);
	wifi53_delay_us(1000);
	value &= (inic_u8)~0x80;
	r53_rfcsr_write(reg, value);
}

static void r53_bbp4_mac_if_ctrl(void)
{
	inic_u8 value = r53_bbp_read(4);

	value |= 0x40;
	r53_bbp_write(4, value);
}

static inic_u16 r53_eeprom_read16(unsigned int word)
{
	if (!wifi53_eeprom_loaded || word * 2 + 1 >= INIC_WIFI_EEPROM_SIZE)
		return 0;
	return (inic_u16)wifi53_eeprom[word * 2] |
	       ((inic_u16)wifi53_eeprom[word * 2 + 1] << 8);
}

static inic_u8 r53_eeprom_byte(unsigned int off)
{
	if (!wifi53_eeprom_loaded || off >= INIC_WIFI_EEPROM_SIZE)
		return 0;
	return wifi53_eeprom[off];
}

static void r53_freq_cal_mode1(inic_u8 freq_offset)
{
	inic_u8 code = freq_offset & 0x7fu;
	inic_u8 rfcsr, prev;

	if (code > 0x5f)
		code = 0x5f;
	rfcsr = r53_rfcsr_read(17);
	prev = rfcsr & 0x7fu;
	if (prev == code)
		return;
	while (prev != code) {
		if (prev < code)
			prev++;
		else
			prev--;
		rfcsr = (inic_u8)((rfcsr & ~0x7fu) | (prev & 0x7fu));
		r53_rfcsr_write(17, rfcsr);
		wifi53_delay_us(1000);
	}
}

static int r53_init_mac(void)
{
	inic_u32 reg, i;
	inic_u8 value;

	/* Stop WPDMA before the MAC reset. */
	reg = r53_read(REG_WPDMA_GLO_CFG);
	reg &= ~0x0000000fu;
	reg |= WPDMA_GLO_CFG_TX_WRITEBACK;
	r53_write(REG_WPDMA_GLO_CFG, reg);
	r53_write(REG_WPDMA_RST_IDX, WPDMA_RST_IDX_ALL);

	r53_write(REG_MAC_SYS_CTRL, MAC_SYS_CTRL_RESET_CSR | MAC_SYS_CTRL_RESET_BBP);
	r53_write(REG_MAC_SYS_CTRL, 0);

	if (r53_wait(REG_MAC_STATUS_CFG, MAC_STATUS_BBP_RF_BUSY, 0))
		return -1;

	r53_write(REG_H2M_BBP_AGENT, 0);
	r53_write(REG_H2M_MAILBOX_CSR, 0);
	r53_write(REG_BBP_CSR_CFG, 0);
	/* Boot the BBP/RF MCU (MCU_BOOT_SIGNAL = 0x72). */
	r53_write(REG_H2M_MAILBOX_CSR, 0x01000000u);
	r53_write(REG_HOST_CMD_CSR, 0x72u);
	wifi53_delay_us(1000);

	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		value = r53_bbp_read(0);
		if (value != 0xff && value != 0x00)
			return 0;
		wifi53_delay(WIFI_BUSY_DELAY);
	}
	return -2;
}

static void r53_init_bbp(void)
{
	inic_u16 nic0, nic1;
	inic_u8 value;

	r53_bbp4_mac_if_ctrl();

	r53_bbp_write(31, 0x08);
	r53_bbp_write(65, 0x2c);
	r53_bbp_write(66, 0x38);
	r53_bbp_write(68, 0x0b);
	r53_bbp_write(69, 0x12);
	r53_bbp_write(73, 0x13);
	r53_bbp_write(75, 0x46);
	r53_bbp_write(76, 0x28);
	r53_bbp_write(77, 0x59);
	r53_bbp_write(70, 0x0a);
	r53_bbp_write(79, 0x13);
	r53_bbp_write(80, 0x05);
	r53_bbp_write(81, 0x33);
	r53_bbp_write(82, 0x62);
	r53_bbp_write(83, 0x7a);
	r53_bbp_write(84, 0x9a);
	r53_bbp_write(86, 0x38);
	r53_bbp_write(88, 0x90);
	r53_bbp_write(91, 0x04);
	r53_bbp_write(92, 0x02);
	r53_bbp_write(95, 0x9a);
	r53_bbp_write(98, 0x12);
	r53_bbp_write(103, 0xc0);
	r53_bbp_write(104, 0x92);
	r53_bbp_write(105, 0x3c);
	r53_bbp_write(106, 0x12);
	r53_bbp_write(128, 0x12);
	r53_bbp_write(134, 0xd0);
	r53_bbp_write(135, 0xf6);

	nic0 = r53_eeprom_read16(E53_W_NIC_CONF0);
	value = r53_bbp_read(138);
	if (((nic0 >> 4) & 0x0f) == 1)
		value |= 0x20;
	if ((nic0 & 0x0f) == 1)
		value &= (inic_u8)~0x02;
	r53_bbp_write(138, value);

	nic1 = r53_eeprom_read16(E53_W_NIC_CONF1);
	value = r53_bbp_read(152);
	if (((nic1 >> 8) & 3) == 3)
		value |= 0x80;
	else
		value &= (inic_u8)~0x80;
	r53_bbp_write(152, value);

	r53_bbp_write(142, 0x01);
	r53_bbp_write(143, 0x39);
}

static void r53_init_rfcsr(void)
{
	static const inic_u8 rf_table[64] = {
		[1] = 0x17, [3] = 0x88, [5] = 0x10, [6] = 0xe0,
		[7] = 0x00, [10] = 0x53, [11] = 0x4a, [12] = 0x46,
		[13] = 0x9f, [14] = 0x00, [15] = 0x00, [16] = 0x00,
		[18] = 0x03, [19] = 0x4d, [20] = 0x00, [21] = 0x8d,
		[22] = 0x20, [23] = 0x0b, [24] = 0x44, [25] = 0x80,
		[26] = 0x82, [27] = 0x09, [28] = 0x00, [29] = 0x10,
		[30] = 0x10, [31] = 0x80, [32] = 0x20, [33] = 0xc0,
		[34] = 0x07, [35] = 0x12, [36] = 0x00, [37] = 0x08,
		[38] = 0x89, [39] = 0x1b, [40] = 0x0f, [41] = 0xbb,
		[42] = 0xd5, [43] = 0x9b, [44] = 0x0e, [45] = 0xa2,
		[46] = 0x73, [47] = 0x0c, [48] = 0x10, [49] = 0x94,
		[50] = 0x94, [51] = 0x3a, [52] = 0x48, [53] = 0x44,
		[54] = 0x38, [55] = 0x43, [56] = 0xa1, [57] = 0x00,
		[58] = 0x39, [59] = 0x07, [60] = 0x45, [61] = 0x91,
		[62] = 0x39, [63] = 0x07,
	};
	unsigned int i;

	r53_rf_init_calibration(2);
	for (i = 0; i < 64; i++) {
		if (i == 0 || i == 2 || i == 4 || i == 8 || i == 9 || i == 17)
			continue;
		r53_rfcsr_write((inic_u8)i, rf_table[i]);
	}

	/* normal_mode_setup_5xxx */
	r53_bbp_write(138, r53_bbp_read(138));
	r53_rfcsr_write(38, (inic_u8)(r53_rfcsr_read(38) & ~0x20u));
	r53_rfcsr_write(39, (inic_u8)(r53_rfcsr_read(39) & ~0x80u));
	r53_bbp4_mac_if_ctrl();
	r53_rfcsr_write(30, (inic_u8)((r53_rfcsr_read(30) & ~0x18u) | 0x10u));

	/* led_open_drain_enable */
	r53_write(REG_OPT_14_CSR, r53_read(REG_OPT_14_CSR) | 1u);
}

int inic_wifi53_set_eeprom(const inic_u8 *data, inic_u32 len)
{
	if (!data || len != INIC_WIFI_EEPROM_SIZE)
		return -1;
	inic_memcpy(wifi53_eeprom, data, len);
	wifi53_eeprom_loaded = 1;
	return 0;
}

int inic_wifi53_set_fw(inic_u32 offset, const inic_u8 *data, inic_u32 len)
{
	if (!data || offset > WIFI53_FW_SIZE ||
	    len > WIFI53_FW_SIZE - offset)
		return -1;
	inic_memcpy(wifi53_fw + offset, data, len);
	if (offset + len == WIFI53_FW_SIZE)
		wifi53_fw_loaded = 1;
	return 0;
}

static int r53_load_firmware(void)
{
	inic_u32 reg, i;

	if (!wifi53_fw_loaded)
		return -4;

	/* PCIe clock/wake setup for RT5392, as in rt2800_load_firmware. */
	reg = r53_read(REG_AUX_CTRL);
	reg |= 0x00000402u; /* WAKE_PCIE_EN | FORCE_PCIE_CLK */
	r53_write(REG_AUX_CTRL, reg);
	r53_write(REG_PWR_PIN_CFG, 0x00000002u);

	/* Stop WPDMA before loading the MCU firmware. */
	reg = r53_read(REG_WPDMA_GLO_CFG);
	reg &= ~0x0000000fu;
	reg |= WPDMA_GLO_CFG_TX_WRITEBACK;
	r53_write(REG_WPDMA_GLO_CFG, reg);
	r53_write(REG_WPDMA_RST_IDX, WPDMA_RST_IDX_ALL);

	/* Host program RAM write selection and 8 KiB firmware copy. */
	r53_write(REG_PBF_SYS_CTRL, 0x00010000u);
	for (i = 0; i < WIFI53_FW_SIZE; i += 4) {
		inic_u32 w = (inic_u32)wifi53_fw[i] |
			((inic_u32)wifi53_fw[i + 1] << 8) |
			((inic_u32)wifi53_fw[i + 2] << 16) |
			((inic_u32)wifi53_fw[i + 3] << 24);
		r53_write(REG_FIRMWARE_BASE + i, w);
	}
	r53_write(REG_PBF_SYS_CTRL, 0x00000000u);
	r53_write(REG_PBF_SYS_CTRL, 0x00000001u);

	/* Wait for the MCU/PBF to become ready. */
	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		if (r53_read(REG_PBF_SYS_CTRL) & 0x00000080u)
			break;
		wifi53_delay_us(1000);
	}
	if (i == WIFI_BUSY_COUNT)
		return -5;

	r53_write(REG_H2M_BBP_AGENT, 0);
	r53_write(REG_H2M_MAILBOX_CSR, 0);
	wifi53_delay_us(1000);
	return 0;
}

int inic_wifi53_init(void)
{
	inic_u32 reg;
	inic_s32 status = 0;

	if (!wifi53_eeprom_loaded)
		return -3;
	if (!wifi53_fw_loaded)
		return -4;

	status = r53_load_firmware();
	if (status) {
		wifi53_init_status = status;
		return (int)status;
	}

	status = r53_init_mac();
	if (status) {
		wifi53_init_status = status;
		return (int)status;
	}

	r53_init_bbp();
	r53_init_rfcsr();

	/* MAC address from EEPROM bytes 4..9. */
	reg = (inic_u32)wifi53_eeprom[4] |
	      ((inic_u32)wifi53_eeprom[5] << 8) |
	      ((inic_u32)wifi53_eeprom[6] << 16) |
	      ((inic_u32)wifi53_eeprom[7] << 24);
	r53_write(REG_MAC_ADDR_DW0, reg);
	r53_write(REG_MAC_BSSID_DW0, reg);
	reg = (inic_u32)wifi53_eeprom[8] |
	      ((inic_u32)wifi53_eeprom[9] << 8) | (0xffu << 16);
	r53_write(REG_MAC_ADDR_DW1, reg);
	reg = (inic_u32)wifi53_eeprom[8] |
	      ((inic_u32)wifi53_eeprom[9] << 8) | (3u << 16);
	r53_write(REG_MAC_BSSID_DW1, reg);

	/* Enable TX, wait, then enable RX. */
	reg = r53_read(REG_MAC_SYS_CTRL);
	reg |= MAC_SYS_CTRL_ENABLE_TX;
	r53_write(REG_MAC_SYS_CTRL, reg);
	wifi53_delay_us(1000);
	reg |= MAC_SYS_CTRL_ENABLE_TX | MAC_SYS_CTRL_ENABLE_RX;
	r53_write(REG_MAC_SYS_CTRL, reg);

	wifi53_inited = 1;
	wifi53_init_status = status;
	wifi53_bbp_version = r53_bbp_read(0);
	wifi53_rfcsr0 = r53_rfcsr_read(0);
	wifi53_rfcsr1 = r53_rfcsr_read(1);
	wifi53_mac_status = r53_read(REG_MAC_STATUS_CFG);
	return 0;
}

struct wifi53_channel {
	inic_u16 channel;
	inic_u8 n;
	inic_u8 mod;
	inic_u8 r;
};

static const struct wifi53_channel wifi53_channels[] = {
	{1, 241, 2, 2}, {2, 241, 2, 7}, {3, 242, 2, 2}, {4, 242, 2, 7},
	{5, 243, 2, 2}, {6, 243, 2, 7}, {7, 244, 2, 2}, {8, 244, 2, 7},
	{9, 245, 2, 2}, {10, 245, 2, 7}, {11, 246, 2, 2}, {12, 246, 2, 7},
	{13, 247, 2, 2}, {14, 248, 2, 4},
};

static const inic_u8 r59_non_bt[14] = {
	0x8f, 0x8f, 0x8f, 0x8f, 0x8f, 0x8f, 0x8f,
	0x8d, 0x8a, 0x88, 0x88, 0x87, 0x87, 0x86,
};

static inic_u32 r53_tx_pin_cfg(int channel, int tx_chains, int rx_chains)
{
	inic_u32 tx_pin = 0;
	int chain;

	for (chain = 0; chain < tx_chains && chain < 3; chain++) {
		if (chain == 0)
			tx_pin |= (channel > 14) ? 0x1u : 0x2u;
		else if (chain == 1)
			tx_pin |= (channel > 14) ? 0x4u : 0x8u;
		else
			tx_pin |= (channel > 14) ? 0x01000000u : 0x02000000u;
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

int inic_wifi53_set_channel(int channel)
{
	const struct wifi53_channel *entry = 0;
	unsigned int i;
	inic_u16 nic0;
	inic_u8 rfcsr, txpwr;
	int tx_chains, rx_chains;
	inic_u32 reg;

	if (!wifi53_inited)
		return -1;
	if (channel < 1 || channel > 14)
		return -2;
	for (i = 0; i < sizeof(wifi53_channels) / sizeof(wifi53_channels[0]); i++) {
		if (wifi53_channels[i].channel == (inic_u16)channel) {
			entry = &wifi53_channels[i];
			break;
		}
	}
	if (!entry)
		return -2;

	nic0 = r53_eeprom_read16(E53_W_NIC_CONF0);
	rx_chains = nic0 & 0x0f;
	tx_chains = (nic0 >> 4) & 0x0f;
	if (rx_chains < 1 || rx_chains > 2)
		rx_chains = 2;
	if (tx_chains < 1 || tx_chains > 2)
		tx_chains = 2;

	/* RF53xx channel programming (HT20). */
	r53_rfcsr_write(8, entry->n);
	r53_rfcsr_write(9, entry->r);
	rfcsr = r53_rfcsr_read(11);
	rfcsr = (inic_u8)((rfcsr & ~0x03u) | (entry->mod & 0x03u));
	r53_rfcsr_write(11, rfcsr);

	txpwr = r53_eeprom_byte(E53_W_TXPOWER_BG1 + (unsigned int)(channel - 1));
	txpwr &= 0x1fu;
	if (txpwr > 0x27)
		txpwr = 0x27;
	rfcsr = r53_rfcsr_read(49);
	rfcsr = (inic_u8)((rfcsr & ~0x3fu) | (txpwr & 0x3fu));
	r53_rfcsr_write(49, rfcsr);
	rfcsr = r53_rfcsr_read(50);
	rfcsr = (inic_u8)((rfcsr & ~0x3fu) | (txpwr & 0x3fu));
	r53_rfcsr_write(50, rfcsr);

	rfcsr = r53_rfcsr_read(1);
	if (rx_chains >= 2)
		rfcsr |= 0x10;
	if (tx_chains >= 2)
		rfcsr |= 0x20;
	rfcsr |= 0x01u | 0x02u | 0x04u | 0x08u;
	if (rx_chains >= 1)
		rfcsr |= 0x04;
	if (tx_chains >= 1)
		rfcsr |= 0x08;
	r53_rfcsr_write(1, rfcsr);

	r53_freq_cal_mode1((inic_u8)(r53_eeprom_read16(E53_W_FREQ) & 0xff));

	r53_rfcsr_write(59, r59_non_bt[channel - 1]);

	/* HT20 settings and BBP init. */
	r53_bbp_write(82, 0x62);
	r53_bbp_write(75, 0x46);
	r53_bbp_write(83, 0x7a);
	r53_bbp_write(84, 0x9a);
	r53_bbp_write(105, 0x3c);
	r53_bbp_write(4, (inic_u8)((r53_bbp_read(4) & ~0x18u) | 0x00u));
	r53_bbp_write(3, (inic_u8)(r53_bbp_read(3) & ~0x20u));

	/* Band selection and antenna pins. */
	reg = r53_read(REG_TX_BAND_CFG);
	reg &= ~0x7u;
	reg |= 0x4u; /* BG */
	r53_write(REG_TX_BAND_CFG, reg);
	r53_write(REG_TX_PIN_CFG, r53_tx_pin_cfg(channel, tx_chains, rx_chains));

	/* VCO calibration. */
	rfcsr = r53_rfcsr_read(3);
	rfcsr |= 0x80;
	r53_rfcsr_write(3, rfcsr);
	wifi53_delay_us(2000);

	r53_bbp_write(62, 0x37 - 0x0e);
	r53_bbp_write(63, 0x37 - 0x0e);
	r53_bbp_write(64, 0x37 - 0x0e);
	r53_bbp_write(66, 0x38 + 0x0e);
	wifi53_delay_us(1200);

	reg = r53_read(REG_CH_IDLE_STA);
	reg = r53_read(REG_CH_BUSY_STA);
	reg = r53_read(REG_CH_BUSY_STA_SEC);
	(void)reg;

	wifi53_channel = (inic_u32)channel;
	wifi53_rfcsr8 = r53_rfcsr_read(8);
	wifi53_rfcsr9 = r53_rfcsr_read(9);
	wifi53_rfcsr1 = r53_rfcsr_read(1);
	wifi53_bbp66 = r53_bbp_read(66);
	return 0;
}

void inic_wifi53_get_info(struct inic_wifi_info *info)
{
	inic_u32 csr0, i;

	inic_memset(info, 0, sizeof(*info));
	csr0 = r53_read(0x1000u); /* MAC_CSR0 */
	info->mac_csr0 = csr0;
	info->chipset = csr0 >> 16;
	info->revision = csr0 & 0xffff;
	info->mac_sys_ctrl = r53_read(REG_MAC_SYS_CTRL);
	info->eeprom_loaded = wifi53_eeprom_loaded;
	info->rf_type = INIC_WIFI_RF_RT5392;
	info->init_status = wifi53_init_status ? wifi53_init_status : -100;
	for (i = 0; i < 6; i++)
		info->mac[i] = wifi53_eeprom_loaded ? wifi53_eeprom[4 + i] : 0;
	if (wifi53_inited) {
		info->bbp_version = wifi53_bbp_version;
		info->rfcsr0 = wifi53_rfcsr0;
		info->rfcsr1 = wifi53_rfcsr1;
		info->init_status = wifi53_init_status;
		info->mac_status = wifi53_mac_status;
		info->rfcsr1 = r53_rfcsr_read(1);
		info->rfcsr3 = r53_rfcsr_read(3);
		info->rfcsr6 = r53_rfcsr_read(6);
		info->rfcsr17 = r53_rfcsr_read(17);
		info->rfcsr33 = r53_rfcsr_read(33);
		info->rfcsr36 = r53_rfcsr_read(36);
		info->rfcsr57 = r53_rfcsr_read(57);
		info->bbp3 = r53_bbp_read(3);
		info->bbp4 = r53_bbp_read(4);
		info->bbp49 = r53_bbp_read(49);
		info->bbp70 = r53_bbp_read(70);
		info->bbp105 = r53_bbp_read(105);
		info->tx_band_cfg = r53_read(REG_TX_BAND_CFG);
		info->tx_pin_cfg = r53_read(REG_TX_PIN_CFG);
		info->mac_sys_ctrl = r53_read(REG_MAC_SYS_CTRL);
	}
	if (wifi53_channel) {
		info->channel = wifi53_channel;
		info->rfcsr8 = wifi53_rfcsr8;
		info->rfcsr9 = wifi53_rfcsr9;
		info->rfcsr1 = wifi53_rfcsr1;
		info->bbp66 = wifi53_bbp66;
	}
}
