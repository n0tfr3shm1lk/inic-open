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
#include "wifi53_fw.h"
#include "rt5392_mac_init.h"
#include "wifi53_power.h"
#include "wifi.h"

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
#define REG_RX_FILTER_CFG   0x1400u
#define REG_H2M_MAILBOX_CSR 0x7010u
#define REG_H2M_MAILBOX_CID 0x7014u
#define REG_H2M_MAILBOX_STATUS 0x701cu
#define REG_H2M_BBP_AGENT   0x7028u
#define REG_PWR_PIN_CFG     0x1204u
#define REG_AUTOWAKEUP_CFG  0x1208u
#define REG_FIRMWARE_BASE   0x2000u
#define REG_TX_BAND_CFG     0x132cu
#define REG_TX_PIN_CFG      0x1328u
#define REG_CH_IDLE_STA     0x1130u
#define REG_CH_BUSY_STA     0x1134u
#define REG_CH_BUSY_STA_SEC 0x1138u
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
#define REG_BCN_OFFSET0     0x042cu
#define REG_BCN_OFFSET1     0x0430u
#define REG_BCN_TIME_CFG    0x1114u
#define REG_TBTT_SYNC_CFG   0x1118u
#define REG_TSF_TIMER_DW0   0x111cu
#define REG_TBTT_TIMER      0x1124u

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

#define WIFI53_TX_RING 4u
#define WIFI53_RX_RING 8u
#define WIFI53_TX_BUF_SIZE 2048u
#define WIFI53_RX_BUF_SIZE 2048u
#define WIFI53_RX_WI_SIZE 16u
#define WIFI53_BEACON_SLOT_SIZE 0x200u
#define WIFI53_TXWI_SIZE 16u

#define WPDMA_GLO_CFG_BURST_SIZE    0x00000030u
#define TX_STA_FIFO_VALID           0x00000001u

#define BCN_TIME_CFG_TICKING        0x00010000u
#define BCN_TIME_CFG_TSF_SYNC       0x00060000u
#define BCN_TIME_CFG_TSF_SYNC_INFRA (2u << 17)
#define BCN_TIME_CFG_TBTT_ENABLE    0x00080000u
#define BCN_TIME_CFG_BEACON_GEN     0x00100000u

extern volatile inic_u8 *inic_pci_reg_ptr(inic_u32 off);

/* Extended EEPROM word indices (SDK layout, byte offset = 2 * word). */
#define E53_W_NIC_CONF0   0x1au /* 0x34 */
#define E53_W_NIC_CONF1   0x1bu /* 0x36 */
#define E53_W_FREQ        0x1du /* 0x3a */
#define E53_W_LNA         0x22u /* 0x44 */
#define E53_W_TXPOWER_BG1 0x29u /* 0x52 */
#define E53_W_TXPOWER_BG2 0x30u /* 0x60 */


inic_u8 wifi53_eeprom[INIC_WIFI_EEPROM_SIZE];
static inic_u8 wifi53_fw[WIFI53_FW_SIZE];
static inic_u32 wifi53_fw_loaded;
static inic_u32 wifi53_eeprom_loaded;
static inic_u32 wifi53_inited;
static inic_s32 wifi53_init_status;
static inic_u32 wifi53_channel;
static inic_u32 wifi53_width;
static inic_u32 wifi53_bbp_version;
static inic_u32 wifi53_rfcsr0;
static inic_u32 wifi53_rfcsr1;
static inic_u32 wifi53_mac_status;
static inic_u32 wifi53_rfcsr8;
static inic_u32 wifi53_rfcsr9;
static inic_u32 wifi53_bbp66;

static inic_u32 wifi53_tx_desc[WIFI53_TX_RING][4] __attribute__((aligned(64)));
static inic_u8 wifi53_tx_wi[WIFI53_TX_RING][16] __attribute__((aligned(16)));
static inic_u8 wifi53_tx_buf[WIFI53_TX_RING][WIFI53_TX_BUF_SIZE] __attribute__((aligned(16)));
static inic_u32 wifi53_rx_desc[WIFI53_RX_RING][4] __attribute__((aligned(64)));
static inic_u8 wifi53_rx_buf[WIFI53_RX_RING][WIFI53_RX_BUF_SIZE] __attribute__((aligned(16)));
static inic_u32 wifi53_tx_idx;
static inic_u32 wifi53_rx_idx;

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

/* Low 32 bits of the MAC TSF timer in microseconds. */
inic_u32 inic_wifi53_tsf(void)
{
	if (!wifi53_inited)
		return 0;
	return r53_read(REG_TSF_TIMER_DW0);
}

/* Time left until the next TBTT, in microseconds (units are 1/16 TU). */
inic_u32 inic_wifi53_tbtt_us(void)
{
	if (!wifi53_inited)
		return 0;
	return r53_read(REG_TBTT_TIMER) * 64u;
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

/*
 * RT5392 BBP access goes through the MCU BBP agent: write the command to
 * H2M_BBP_AGENT, then trigger MCU command 0x80 with H2M_MAILBOX_CSR set to
 * 0x01000000.  This is what the vendor driver does (FUN_80057964); direct
 * BBP_CSR_CFG (0x101c) access does not write all registers on RT5392.
 */
#define BBP_AGENT_CMD_WRITE 0x000a0000u
#define BBP_AGENT_CMD_READ  0x000b0000u
#define BBP_AGENT_BUSY      0x00020000u
#define HOST_CMD_BBP_AGENT  0x00000080u

static int r53_bbp_agent_wait(void)
{
	inic_u32 i, reg;

	for (i = 0; i < 100u; i++) {
		reg = r53_read(REG_H2M_BBP_AGENT);
		if (!(reg & BBP_AGENT_BUSY))
			return 0;
		if ((i % 20u) == 19u)
			r53_write(REG_H2M_BBP_AGENT, reg & ~BBP_AGENT_BUSY);
		wifi53_delay_us(10);
	}
	return -1;
}

static void r53_bbp_agent_trigger(inic_u32 cmd)
{
	r53_write(REG_H2M_BBP_AGENT, cmd);
	r53_write(REG_H2M_MAILBOX_CSR, 0x01000000u);
	r53_write(REG_HOST_CMD_CSR, HOST_CMD_BBP_AGENT);
}

static void r53_bbp_write(inic_u8 word, inic_u8 value)
{
	if (r53_bbp_agent_wait())
		return;
	r53_bbp_agent_trigger(BBP_AGENT_CMD_WRITE |
			      ((inic_u32)word << 8) | value);
	/* Wait for the MCU to accept the command. */
	if (r53_bbp_agent_wait()) {
		inic_u32 reg = r53_read(REG_H2M_BBP_AGENT);
		r53_write(REG_H2M_BBP_AGENT, reg & ~BBP_AGENT_BUSY);
	}
}

static inic_u8 r53_bbp_read(inic_u8 word)
{
	inic_u32 attempt, i, reg;

	for (attempt = 0; attempt < 100u; attempt++) {
		if (r53_bbp_agent_wait())
			break;
		r53_bbp_agent_trigger(BBP_AGENT_CMD_READ |
				      ((inic_u32)word << 8));
		wifi53_delay_us(100);
		for (i = 0; i < 100u; i++) {
			reg = r53_read(REG_H2M_BBP_AGENT);
			if (!(reg & BBP_AGENT_BUSY))
				break;
		}
		if (!(reg & BBP_AGENT_BUSY) &&
		    ((reg & 0x0000ff00u) == ((inic_u32)word << 8)))
			return (inic_u8)(reg & BBP_CSR_CFG_VALUE);
	}
	return 0xff;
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

	/* rt2800mmio_init_registers(): PBF reset, PCIe clock, power pins. */
	r53_write(REG_PBF_SYS_CTRL, 0x00000e1fu);
	r53_write(REG_PBF_SYS_CTRL, 0x00000e00u);
	reg = r53_read(REG_AUX_CTRL);
	reg |= 0x00000402u; /* WAKE_PCIE_EN | FORCE_PCIE_CLK */
	r53_write(REG_AUX_CTRL, reg);
	r53_write(REG_PWR_PIN_CFG, 0x00000003u);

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
	/* Vendor RT5392 BBP init, first part (from the vendor log). */
	r53_bbp_write(65, 0x2c);
	r53_bbp_write(66, 0x38);
	r53_bbp_write(68, 0x0b);
	r53_bbp_write(69, 0x12);
	r53_bbp_write(70, 0x0a);
	r53_bbp_write(73, 0x10);
	r53_bbp_write(81, 0x37);
	r53_bbp_write(82, 0x62);
	r53_bbp_write(83, 0x6a);
	r53_bbp_write(84, 0x99);
	r53_bbp_write(86, 0x00);
	r53_bbp_write(91, 0x04);
	r53_bbp_write(92, 0x00);
	r53_bbp_write(103, 0x00);
	r53_bbp_write(105, 0x05);
	r53_bbp_write(106, 0x35);
	r53_bbp_write(79, 0x13);
	r53_bbp_write(80, 0x05);
	r53_bbp_write(81, 0x33);
}

static void r53_init_rfcsr(void)
{
	static const inic_u8 rf_table[64] = {
		[1] = 0x17, [3] = 0x88, [5] = 0x10, [6] = 0xe0,
		[7] = 0x00, [10] = 0x53, [11] = 0x4a, [12] = 0x46,
		[13] = 0x9f, [14] = 0x00, [15] = 0x00, [16] = 0x00,
		[18] = 0x23, [19] = 0x4d, [20] = 0x00, [21] = 0x8d,
		[22] = 0x20, [23] = 0x0b, [24] = 0x44, [25] = 0x80,
		[26] = 0x82, [27] = 0x09, [28] = 0x00, [29] = 0x10,
		[30] = 0x10, [31] = 0x80, [32] = 0x80, [33] = 0xc0,
		[34] = 0x07, [35] = 0x12, [36] = 0x00, [37] = 0x08,
		[38] = 0x89, [39] = 0x1b, [40] = 0x0f, [41] = 0xbb,
		[42] = 0xd5, [43] = 0x9b, [44] = 0x0e, [45] = 0xa2,
		[46] = 0x73, [47] = 0x0c, [48] = 0x10, [49] = 0x94,
		[50] = 0x94, [51] = 0x3a, [52] = 0x48, [53] = 0x44,
		[54] = 0x38, [55] = 0x43, [56] = 0xa1, [57] = 0x00,
		[58] = 0x39, [59] = 0x07, [60] = 0x45, [61] = 0x91,
		[62] = 0x39, [63] = 0x00,
	};
	unsigned int i;

	/* Vendor RT5392 RF init: RF1=0x17, RF2=0x80, table, RF2=0x80. */
	r53_rfcsr_write(1, 0x17);
	r53_rfcsr_write(2, 0x80);
	for (i = 0; i < 64u; i++) {
		if (i == 0 || i == 1 || i == 2 || i == 4 || i == 8 ||
		    i == 9 || i == 17)
			continue;
		r53_rfcsr_write((inic_u8)i, rf_table[i]);
	}
	r53_rfcsr_write(2, 0x80);

	/* Vendor RT5392 BBP init, second part. */
	r53_bbp_read(152);
	r53_bbp_write(152, 0xa8);
	r53_bbp_write(79, 0x13);
	r53_bbp_write(80, 0x05);
	r53_bbp_write(81, 0x33);
	r53_bbp_write(103, 0xc0);
	r53_bbp_read(138);
	r53_bbp_write(138, 0x03);
	r53_rfcsr_write(26, r53_rfcsr_read(26));
	r53_rfcsr_write(27, r53_rfcsr_read(27));
	r53_bbp_read(4);
	r53_bbp_write(4, 0x40);
	r53_rfcsr_read(30);
	r53_rfcsr_write(30, 0x10);
	r53_bbp_read(105);
	r53_bbp_write(105, 0x05);
	r53_bbp_read(4);
	r53_bbp_write(4, 0x40);

	r53_bbp_write(68, 0x0b);
	r53_bbp_write(77, 0x59);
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
	r53_bbp_write(128, 0x12);
	r53_bbp_write(148, 0x84);
	r53_bbp_write(106, 0x12);
	r53_bbp_write(31, 0x08);
	r53_bbp_write(134, 0xd0);
	r53_bbp_write(135, 0xf6);
	r53_bbp_write(75, 0x4e);
	r53_bbp_write(76, 0x30);
	r53_bbp_write(75, 0x46);
	r53_bbp_write(76, 0x28);
	r53_bbp_write(70, 0x0a);
	r53_bbp_write(73, 0x13);
	r53_bbp_read(3);
	r53_bbp_write(3, 0x08);
	r53_bbp_write(103, 0xc0);
	r53_bbp_read(31);
	r53_bbp_write(31, 0x08);
	r53_bbp_read(47);
	r53_bbp_write(47, 0x80);
	r53_rfcsr_read(27);
	r53_rfcsr_write(27, 0x42);
	r53_bbp_read(3);
	r53_bbp_read(4);
	r53_bbp_write(4, 0x40); /* MAC_IF_CTRL=1, BANDWIDTH=0 (HT20) */
	r53_bbp_write(3, 0x28);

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

/* WPDMA_GLO_CFG as set by rt2800_disable_wpdma(). */
static void r53_disable_wpdma(void)
{
	inic_u32 reg = r53_read(REG_WPDMA_GLO_CFG);

	reg &= ~0x0000000fu; /* ENABLE_TX/RX_DMA, TX/RX_DMA_BUSY */
	reg |= WPDMA_GLO_CFG_TX_WRITEBACK;
	r53_write(REG_WPDMA_GLO_CFG, reg);
}

/*
 * MCU firmware load, following rt2800_load_firmware() with the PCIe
 * rt2800pci_write_firmware() (checked against mainline Linux):
 * autowakeup off, wait for MAC_CSR0, PCIe clock/wake, PWR_PIN_CFG = 2,
 * DMA off, copy, start the MCU, wait for PBF ready, DMA off, init the
 * H2M agent/mailbox.
 */
static int r53_load_firmware(void)
{
	inic_u32 reg, i;

	if (!wifi53_fw_loaded)
		return -4;
	if (!wifi53_fw_crc_ok(wifi53_fw, WIFI53_FW_SIZE))
		return -7; /* corrupt or wrong image (CRC in the last 2 bytes) */

	/*
	 * Disable autowakeup first, otherwise the firmware load can hang
	 * forever when the interface is brought up again.
	 */
	r53_write(REG_AUTOWAKEUP_CFG, 0x00000000u);

	/* Wait for stable hardware (MAC_CSR0 must read a real value). */
	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		reg = r53_read(0x1000u);
		if (reg != 0 && reg != 0xffffffffu)
			break;
		wifi53_delay_us(1000);
	}
	if (i == WIFI_BUSY_COUNT)
		return -6;

	/* PCIe clock/wake setup for RT5392. */
	reg = r53_read(REG_AUX_CTRL);
	reg |= 0x00000402u; /* WAKE_PCIE_EN | FORCE_PCIE_CLK */
	r53_write(REG_AUX_CTRL, reg);
	r53_write(REG_PWR_PIN_CFG, 0x00000002u);

	r53_disable_wpdma();

	/* Host program RAM write selection and 8 KiB firmware copy. */
	r53_write(REG_PBF_SYS_CTRL, 0x00010000u); /* HOST_RAM_WRITE */
	for (i = 0; i < WIFI53_FW_SIZE; i += 4) {
		inic_u32 w = (inic_u32)wifi53_fw[i] |
			((inic_u32)wifi53_fw[i + 1] << 8) |
			((inic_u32)wifi53_fw[i + 2] << 16) |
			((inic_u32)wifi53_fw[i + 3] << 24);
		r53_write(REG_FIRMWARE_BASE + i, w);
	}
	/* Flush posted PCIe writes before starting the MCU. */
	(void)r53_read(REG_FIRMWARE_BASE);
	__asm__ __volatile__("sync" ::: "memory");
	r53_write(REG_PBF_SYS_CTRL, 0x00000000u);
	r53_write(REG_PBF_SYS_CTRL, 0x00000001u);

	/* rt2800pci_write_firmware(): init the BBP agent and mailbox. */
	r53_write(REG_H2M_BBP_AGENT, 0);
	r53_write(REG_H2M_MAILBOX_CSR, 0);

	/* Wait for the MCU/PBF to become ready. */
	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		if (r53_read(REG_PBF_SYS_CTRL) & 0x00000080u)
			break;
		wifi53_delay_us(1000);
	}
	if (i == WIFI_BUSY_COUNT)
		return -5;

	/* Disable DMA again; it is re-enabled when the radio is enabled. */
	r53_disable_wpdma();

	/* rt2800_load_firmware(): initialise the firmware interface. */
	r53_write(REG_H2M_BBP_AGENT, 0);
	r53_write(REG_H2M_MAILBOX_CSR, 0);
	wifi53_delay_us(1000);
	return 0;
}

static volatile inic_u32 *r53_dma_url(const void *p)
{
	return (volatile inic_u32 *)(0xA0000000u |
				     ((inic_u32)p & 0x1fffffffu));
}

static volatile inic_u8 *r53_dma_url8(const void *p)
{
	return (volatile inic_u8 *)(0xA0000000u |
				    ((inic_u32)p & 0x1fffffffu));
}

static inic_u32 r53_dma_phys(const void *p)
{
	return (inic_u32)p & 0x1fffffffu;
}

static void r53_dma_zero(void *p, inic_u32 len)
{
	volatile inic_u8 *d = r53_dma_url8(p);
	inic_u32 i;

	for (i = 0; i < len; i++)
		d[i] = 0;
}

static void r53_dma_init(void)
{
	unsigned int i;
	volatile inic_u32 *d;
	inic_u32 reg;

	r53_dma_zero(wifi53_tx_desc, sizeof(wifi53_tx_desc));
	r53_dma_zero(wifi53_tx_wi, sizeof(wifi53_tx_wi));
	r53_dma_zero(wifi53_rx_desc, sizeof(wifi53_rx_desc));
	wifi53_tx_idx = 0;
	wifi53_rx_idx = 0;

	r53_write(REG_WPDMA_GLO_CFG, WPDMA_GLO_CFG_BURST_SIZE |
		  WPDMA_GLO_CFG_TX_WRITEBACK);
	r53_write(REG_DELAY_INT_CFG, 0);

	r53_write(REG_TX_BASE_PTR2, r53_dma_phys(wifi53_tx_desc));
	r53_write(REG_TX_MAX_CNT2, WIFI53_TX_RING);
	r53_write(REG_TX_CTX_IDX2, 0);
	r53_write(REG_TX_DTX_IDX2, 0);

	for (i = 0; i < WIFI53_RX_RING; i++) {
		d = r53_dma_url(wifi53_rx_desc[i]);
		d[0] = r53_dma_phys(wifi53_rx_buf[i]);
		d[1] = 0;
		d[2] = 0;
		d[3] = 0;
	}
	r53_write(REG_RX_BASE_PTR, r53_dma_phys(wifi53_rx_desc));
	r53_write(REG_RX_MAX_CNT, WIFI53_RX_RING);
	r53_write(REG_RX_CRX_IDX, WIFI53_RX_RING - 1);
	r53_write(REG_RX_DRX_IDX, 0);

	r53_write(REG_WPDMA_GLO_CFG,
		  WPDMA_GLO_CFG_BURST_SIZE | WPDMA_GLO_CFG_TX_WRITEBACK |
		  WPDMA_GLO_CFG_ENABLE_TX_DMA | WPDMA_GLO_CFG_ENABLE_RX_DMA);
	__asm__ __volatile__("sync" ::: "memory");

	reg = r53_read(REG_MAC_SYS_CTRL);
	reg &= ~MAC_SYS_CTRL_ENABLE_RX;
	r53_write(REG_MAC_SYS_CTRL, reg);
	wifi53_delay_us(50);
	reg |= MAC_SYS_CTRL_ENABLE_TX | MAC_SYS_CTRL_ENABLE_RX;
	r53_write(REG_MAC_SYS_CTRL, reg);
}

int inic_wifi53_tx(const struct inic_wifi_tx_req *req, const inic_u8 *frame,
		   inic_u32 len, struct inic_wifi_tx_rsp *rsp)
{
	volatile inic_u32 *d;
	volatile inic_u8 *wi, *buf;
	inic_u32 idx, phys_wi, phys_buf, word0, word1, phymode, mcs, ack;
	inic_u32 i, dtx, fifo = 0, frame_len;

	if (!wifi53_inited)
		return -1;
	if (!req || !rsp || !frame || len < 10 || len > WIFI53_TX_BUF_SIZE)
		return -2;
	if (wifi53_channel == 0)
		return -4;

	idx = wifi53_tx_idx;
	dtx = idx;
	for (i = 0; i < 200; i++) {
		dtx = r53_read(REG_TX_DTX_IDX2);
		if (dtx == idx)
			break;
		wifi53_delay(10);
	}
	if (dtx != idx) {
		inic_memset(rsp, 0, sizeof(*rsp));
		rsp->status = -3;
		rsp->dtx = dtx;
		return 0;
	}
	d = r53_dma_url(wifi53_tx_desc[idx]);
	wi = r53_dma_url8(wifi53_tx_wi[idx]);
	buf = r53_dma_url8(wifi53_tx_buf[idx]);
	phys_wi = r53_dma_phys(wifi53_tx_wi[idx]);
	phys_buf = r53_dma_phys(wifi53_tx_buf[idx]);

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
		if (len > hdrlen && len + 3 <= WIFI53_TX_BUF_SIZE)
			pad = (0u - hdrlen) & 3u;
		if (len + pad > WIFI53_TX_BUF_SIZE)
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
		phymode = 0;
		mcs = req->rate & 0x7f;
	} else {
		phymode = 1;
		mcs = (req->rate - 4) & 0x7f;
	}
	if (mcs > 7 && phymode == 1)
		mcs = 7;
	ack = req->flags & INIC_WIFI_TXF_ACK;

	word0 = (phymode << 30) | (mcs << 16) | (3u << 8);
	if (wifi53_width != INIC_WIFI_WIDTH_20)
		word0 |= 1u << 23; /* BW_40: duplicate legacy / send HT at 40 MHz */
	if (req->flags & INIC_WIFI_TXF_TS)
		word0 |= 1u << 3;
	word1 = ack | (0xffu << 8) | ((frame_len & 0x0fff) << 16) | (5u << 28);
	wi[0] = (inic_u8)word0;
	wi[1] = (inic_u8)(word0 >> 8);
	wi[2] = (inic_u8)(word0 >> 16);
	wi[3] = (inic_u8)(word0 >> 24);
	wi[4] = (inic_u8)word1;
	wi[5] = (inic_u8)(word1 >> 8);
	wi[6] = (inic_u8)(word1 >> 16);
	wi[7] = (inic_u8)(word1 >> 24);

	d[0] = phys_wi;
	d[1] = (len & 0x3fffu) | 0x4000u | (16u << 16);
	d[2] = phys_buf;
	d[3] = 0x01000000u | 0x04000000u;
	__asm__ __volatile__("sync" ::: "memory");
	wifi53_tx_idx = (idx + 1) % WIFI53_TX_RING;
	r53_write(REG_TX_CTX_IDX2, wifi53_tx_idx);

	dtx = r53_read(REG_TX_DTX_IDX2);
	fifo = r53_read(REG_TX_STA_FIFO);
	inic_memset(rsp, 0, sizeof(*rsp));
	rsp->status = 0;
	rsp->dtx = dtx;
	rsp->tx_fifo = fifo;
	return 0;
}

int inic_wifi53_rx(struct inic_wifi_rx_rsp *rsp, inic_u8 *frame, inic_u32 maxlen)
{
	volatile inic_u32 *d;
	volatile inic_u8 *wi, *buf;
	inic_u32 idx, w0, w1, w2, w3, w4, len, i, hdrlen = 0, pad = 0;
	inic_u32 intr;

	if (!wifi53_inited)
		return -1;
	if (!rsp || !frame)
		return -2;

	idx = wifi53_rx_idx;
	d = r53_dma_url(wifi53_rx_desc[idx]);
	if (!(d[1] & 0x80000000u)) {
		inic_memset(rsp, 0, sizeof(*rsp));
		rsp->status = -1;
		return 0;
	}

	intr = r53_read(REG_INT_SOURCE_CSR);
	if (intr)
		r53_write(REG_INT_SOURCE_CSR, intr);

	wi = r53_dma_url8(wifi53_rx_buf[idx]);
	buf = wi + WIFI53_RX_WI_SIZE;
	w0 = (inic_u32)wi[0] | ((inic_u32)wi[1] << 8) |
	     ((inic_u32)wi[2] << 16) | ((inic_u32)wi[3] << 24);
	w1 = (inic_u32)wi[4] | ((inic_u32)wi[5] << 8) |
	     ((inic_u32)wi[6] << 16) | ((inic_u32)wi[7] << 24);
	w2 = (inic_u32)wi[8] | ((inic_u32)wi[9] << 8) |
	     ((inic_u32)wi[10] << 16) | ((inic_u32)wi[11] << 24);
	w3 = (inic_u32)wi[12] | ((inic_u32)wi[13] << 8) |
	     ((inic_u32)wi[14] << 16) | ((inic_u32)wi[15] << 24);
	w4 = 0;

	len = (w0 >> 16) & 0x0fff;
	if (len > WIFI53_RX_BUF_SIZE - WIFI53_RX_WI_SIZE)
		len = WIFI53_RX_BUF_SIZE - WIFI53_RX_WI_SIZE;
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

	d[1] = 0;
	__asm__ __volatile__("sync" ::: "memory");
	r53_write(REG_RX_CRX_IDX, idx);
	wifi53_rx_idx = (idx + 1) % WIFI53_RX_RING;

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

int inic_wifi53_beacon_set(const inic_u8 *frame, inic_u32 len,
			   inic_u32 interval_tu, int band5)
{
	static inic_u8 blk[WIFI53_BEACON_SLOT_SIZE];
	inic_u32 base = rt5392_beacon_base(0), word0, word1, total, i, reg;

	(void)band5;
	if (!wifi53_inited)
		return -1;
	if (!frame || len < 24 || len + WIFI53_TXWI_SIZE > WIFI53_BEACON_SLOT_SIZE ||
	    interval_tu < 1 || interval_tu > 0xffffu / 16u)
		return -2;

	reg = r53_read(REG_BCN_TIME_CFG);
	reg &= ~(BCN_TIME_CFG_TICKING | BCN_TIME_CFG_TSF_SYNC |
		 BCN_TIME_CFG_TBTT_ENABLE | BCN_TIME_CFG_BEACON_GEN);
	r53_write(REG_BCN_TIME_CFG, reg);

	word0 = (1u << 3); /* TS; TXOP = HTTXOP (0), as mainline does for beacons */
	if (wifi53_width != INIC_WIFI_WIDTH_20)
		word0 |= 1u << 23; /* BW_40 */
	word1 = (7u << 28) | (1u << 1) | (0xffu << 8) |
		((len & 0x0fffu) << 16);

	inic_memset(blk, 0, sizeof(blk));
	inic_put_le32(blk + 0, word0);
	inic_put_le32(blk + 4, word1);
	inic_memcpy(blk + WIFI53_TXWI_SIZE, frame, len);
	total = (WIFI53_TXWI_SIZE + len + 3u) & ~3u;
	for (i = 0; i < total; i += 4)
		r53_write(base + i, inic_get_le32(blk + i));

	reg = r53_read(REG_TBTT_SYNC_CFG);
	reg &= ~0x00ffffffu;
	reg |= (32u << 8) | (1u << 16);
	r53_write(REG_TBTT_SYNC_CFG, reg);
	r53_write(REG_BCN_OFFSET0, 0x000000e0u);
	r53_write(REG_BCN_OFFSET1, 0x00000000u);
	reg = r53_read(REG_MAC_BSSID_DW1);
	reg = (reg & ~0xff000000u) | (0u << 24);
	r53_write(REG_MAC_BSSID_DW1, reg);

	reg = r53_read(REG_BCN_TIME_CFG);
	reg &= ~0x0000ffffu;
	reg |= interval_tu * 16u;
	reg |= BCN_TIME_CFG_TICKING | (3u << 17) |
	       BCN_TIME_CFG_TBTT_ENABLE | BCN_TIME_CFG_BEACON_GEN;
	r53_write(REG_BCN_TIME_CFG, reg);
	return 0;
}

/* Patch TIM bytes in the live beacon template; TBTT keeps running. */
int inic_wifi53_beacon_tim(inic_u32 off, const inic_u8 *data, inic_u32 len)
{
	inic_u32 base, start, end, addr, i;

	if (!wifi53_inited || !data || !len || off + len > WIFI53_BEACON_SLOT_SIZE)
		return -1;
	base = rt5392_beacon_base(0) + WIFI53_TXWI_SIZE;
	start = (base + off) & ~3u;
	end = (base + off + len + 3u) & ~3u;
	for (addr = start; addr < end; addr += 4) {
		inic_u32 reg = r53_read(addr);

		for (i = 0; i < 4; i++) {
			inic_u32 pos = addr + i;

			if (pos >= base + off && pos < base + off + len) {
				inic_u32 sh = (pos & 3u) * 8u;

				reg = (reg & ~(0xffu << sh)) |
				      ((inic_u32)data[pos - (base + off)] << sh);
			}
		}
		r53_write(addr, reg);
	}
	return 0;
}

void inic_wifi53_beacon_stop(void)
{
	inic_u32 reg, base = rt5392_beacon_base(0), i;

	if (!wifi53_inited)
		return;
	reg = r53_read(REG_BCN_TIME_CFG);
	reg &= ~(BCN_TIME_CFG_TBTT_ENABLE | BCN_TIME_CFG_BEACON_GEN);
	r53_write(REG_BCN_TIME_CFG, reg);
	for (i = 0; i < WIFI53_TXWI_SIZE; i += 4)
		r53_write(base + i, 0);
}

/*
 * Free-running microsecond clock for station mode: infrastructure TSF sync
 * without beacons. Used only as the firmware time base.
 */
void inic_wifi53_tsf_start(void)
{
	inic_u32 reg;

	if (!wifi53_inited)
		return;
	reg = r53_read(REG_BCN_TIME_CFG);
	reg &= ~(BCN_TIME_CFG_TICKING | BCN_TIME_CFG_TSF_SYNC |
		 BCN_TIME_CFG_TBTT_ENABLE | BCN_TIME_CFG_BEACON_GEN);
	reg |= BCN_TIME_CFG_TICKING | BCN_TIME_CFG_TSF_SYNC_INFRA;
	r53_write(REG_BCN_TIME_CFG, reg);
}

int inic_wifi53_get_mac(inic_u8 mac[6])
{
	inic_u32 i, any = 0;

	if (!wifi53_eeprom_loaded)
		return -1;
	for (i = 0; i < 6; i++) {
		mac[i] = wifi53_eeprom[4 + i];
		any |= mac[i];
	}
	return any ? 0 : -1;
}

/*
 * MCU mailbox commands (rt2800_mcu_request / rt2800pci_mcu_status and the
 * vendor AsicSendCommandToMcu / AsicCheckCommanOk).
 */
#define WIFI53_MCU_SLEEP   0x30u
#define WIFI53_MCU_WAKEUP  0x31u
#define WIFI53_TOKEN_RADIO_OFF 2u
#define WIFI53_TOKEN_WAKEUP    3u

static inic_u32 wifi53_mcu_wake_status; /* 0 = ok, else -1 busy / -2 no ack */

static int r53_mcu_request(inic_u8 cmd, inic_u8 token, inic_u8 arg0, inic_u8 arg1)
{
	inic_u32 i;

	/* Wait until the MCU owns no pending command (OWNER byte clear). */
	for (i = 0; i < WIFI_BUSY_COUNT; i++) {
		if (!(r53_read(REG_H2M_MAILBOX_CSR) & 0xff000000u))
			break;
		wifi53_delay_us(100);
	}
	if (i == WIFI_BUSY_COUNT)
		return -1;
	r53_write(REG_H2M_MAILBOX_CSR, 0x01000000u | ((inic_u32)token << 16) |
		  ((inic_u32)arg1 << 8) | arg0);
	r53_write(REG_HOST_CMD_CSR, cmd);
	return 0;
}

static int r53_mcu_status(inic_u8 token)
{
	inic_u32 i, cid;

	for (i = 0; i < 200; i++) {
		cid = r53_read(REG_H2M_MAILBOX_CID);
		if ((cid & 0xffu) == token || ((cid >> 8) & 0xffu) == token ||
		    ((cid >> 16) & 0xffu) == token || ((cid >> 24) & 0xffu) == token)
			break;
		wifi53_delay_us(100);
	}
	if (i == 200)
		return -2; /* leave CID/STATUS as they are for inspection */
	r53_write(REG_H2M_MAILBOX_STATUS, 0xffffffffu);
	r53_write(REG_H2M_MAILBOX_CID, 0xffffffffu);
	return 0;
}

/*
 * Radio-on handshake. The vendor RT28xxPciAsicRadioOn sends MCU command 0x31
 * (token 3, args 0x00/0x02) and waits for the acknowledge; mainline
 * rt2800pci_enable_radio does SLEEP (token 2) then WAKEUP (token 3). The MCU
 * firmware owns the RF power state of RT5390/5392, so without this the RF
 * blocks stay in the state the firmware booted in. Failures are not fatal
 * (mainline only logs them); wifi53_mcu_wake_status keeps the result.
 */
static void r53_mcu_wake(void)
{
	r53_write(REG_H2M_MAILBOX_STATUS, 0xffffffffu);
	r53_write(REG_H2M_MAILBOX_CID, 0xffffffffu);
	/* mainline rt2800pci_enable_radio: MCU_SLEEP then MCU_WAKEUP (0, 0). */
	if (!r53_mcu_request(WIFI53_MCU_SLEEP, WIFI53_TOKEN_RADIO_OFF, 0xff, 0x02))
		(void)r53_mcu_status(WIFI53_TOKEN_RADIO_OFF);
	if (r53_mcu_request(WIFI53_MCU_WAKEUP, WIFI53_TOKEN_WAKEUP, 0x00, 0x00)) {
		wifi53_mcu_wake_status = (inic_u32)-1;
		return;
	}
	wifi53_mcu_wake_status = r53_mcu_status(WIFI53_TOKEN_WAKEUP) ? (inic_u32)-2 : 0;
}

int inic_wifi53_init(void)
{
	inic_u32 reg;
	inic_s32 status = 0;

	if (!wifi53_eeprom_loaded)
		return -3;
	if (!wifi53_fw_loaded)
		return -4;
	if (wifi53_inited)
		return 0;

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

	/* Rest of rt2800_init_registers() for RT5392 (generated table). */
	rt5392_apply_mac_table(r53_read, r53_write);
	rt5392_clear_tables(r53_read, r53_write);

	/* Keep PS-Poll and other control frames for AP power-save support. */
	reg = r53_read(REG_RX_FILTER_CFG);
	reg &= ~0x00012000u; /* DROP_PSPOLL (bit 13) | DROP_CNTL (bit 16) */
	r53_write(REG_RX_FILTER_CFG, reg);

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
	r53_dma_init();
	r53_mcu_wake();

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

int inic_wifi53_set_channel(int channel, int width)
{
	const struct wifi53_channel *entry = 0;
	unsigned int i;
	inic_u16 nic0;
	inic_u8 rfcsr, txpwr;
	int tx_chains, rx_chains, ht40, ht40_minus, rf_channel;
	inic_u32 reg, lna_gain;

	if (!wifi53_inited)
		return -1;
	if (channel < 1 || channel > 14)
		return -2;
	if (width < 0 || width > (int)INIC_WIFI_WIDTH_40_BELOW)
		return -2;
	ht40 = width != INIC_WIFI_WIDTH_20;
	ht40_minus = width == INIC_WIFI_WIDTH_40_BELOW;
	if (ht40) {
		int sec = channel + (ht40_minus ? -4 : 4);

		/* 2.4 GHz HT40 is defined for channels 1..13 only. */
		if (channel > 13 || sec < 1 || sec > 13)
			return -2;
	}
	/* The RF PLL tunes to the center channel (10 MHz from the primary). */
	rf_channel = channel;
	if (ht40)
		rf_channel += ht40_minus ? -2 : 2;
	for (i = 0; i < sizeof(wifi53_channels) / sizeof(wifi53_channels[0]); i++) {
		if (wifi53_channels[i].channel == (inic_u16)rf_channel) {
			entry = &wifi53_channels[i];
			break;
		}
	}
	if (!entry)
		return -2;

	/* Board band switch: route the antennas to the 2.4 GHz front end. */
	inic_wifi_band_select(channel);

	lna_gain = r53_eeprom_read16(E53_W_LNA) & 0xffu;
	if (lna_gain > 0x20u)
		lna_gain = 0x20u;

	nic0 = r53_eeprom_read16(E53_W_NIC_CONF0);
	rx_chains = nic0 & 0x0f;
	tx_chains = (nic0 >> 4) & 0x0f;
	if (rx_chains < 1 || rx_chains > 2)
		rx_chains = 2;
	if (tx_chains < 1 || tx_chains > 2)
		tx_chains = 2;

	/* Vendor RT5392 channel switch sequence (from the vendor log). */
	r53_bbp_write(0x6d, 0x00);
	r53_rfcsr_write(8, entry->n);
	r53_rfcsr_write(9, entry->r);
	r53_rfcsr_read(11);
	r53_rfcsr_write(11, (inic_u8)(0x48u | (entry->mod & 0x03u)));
	txpwr = wifi53_rf_txpower(r53_eeprom_byte(wifi53_txpower_offset(0, (unsigned int)channel)));
	rfcsr = r53_rfcsr_read(49);
	rfcsr = (inic_u8)((rfcsr & ~0x3fu) | txpwr);
	r53_rfcsr_write(49, rfcsr);
	txpwr = wifi53_rf_txpower(r53_eeprom_byte(wifi53_txpower_offset(1, (unsigned int)channel)));
	rfcsr = r53_rfcsr_read(50);
	rfcsr = (inic_u8)((rfcsr & ~0x3fu) | txpwr);
	r53_rfcsr_write(50, rfcsr);
	r53_rfcsr_read(1);
	r53_rfcsr_write(1, 0x3f);
	r53_freq_cal_mode1((inic_u8)(r53_eeprom_read16(E53_W_FREQ) & 0xff));

	r53_rfcsr_read(30);
	r53_rfcsr_write(30, ht40 ? 0x16 : 0x10);
	r53_rfcsr_read(30);
	r53_rfcsr_write(30, ht40 ? 0x16 : 0x10);
	r53_rfcsr_read(3);
	r53_rfcsr_write(3, 0x88);

	r53_bbp_write(62, (inic_u8)(0x37u - lna_gain));
	r53_bbp_write(63, (inic_u8)(0x37u - lna_gain));
	r53_bbp_write(64, (inic_u8)(0x37u - lna_gain));
	r53_bbp_write(86, 0x00); /* mainline config_channel: 0 for RT5392 */
	r53_bbp_write(75, 0x46);
	r53_bbp_read(0x1b);
	r53_bbp_write(0x1b, 0x00);
	r53_bbp_write(0x42, 0x30);
	r53_bbp_write(0x1b, 0x20);
	r53_bbp_write(0x42, 0x30);
	r53_bbp_write(0x42, 0x30);
	r53_bbp_write(0x87, 0xf6);

	r53_bbp_write(0x9e, 0x2c); r53_bbp_write(0x9f, 0x00);
	r53_bbp_write(0x9e, 0x2d); r53_bbp_write(0x9f, 0x00);
	r53_bbp_write(0x9e, 0x4a); r53_bbp_write(0x9f, 0x00);
	r53_bbp_write(0x9e, 0x4b); r53_bbp_write(0x9f, 0x00);
	r53_bbp_write(0x9e, 0x04); r53_bbp_write(0x9f, 0xff);
	r53_bbp_write(0x9e, 0x03); r53_bbp_write(0x9f, 0xff);

	r53_bbp_read(3);
	r53_bbp_write(3, (inic_u8)(channel <= 6 ? 0x08 : 0x0c));
	r53_bbp_read(4);
	r53_bbp_write(4, 0x40);

	/* Vendor final channel configuration. */
	r53_bbp_read(3);
	r53_bbp_write(3, 0x0c);
	r53_bbp_write(0x3d, 0x01);
	r53_bbp_read(0x57);
	r53_bbp_write(0x57, 0x80);
	r53_bbp_write(0x53, 0x9a);
	r53_bbp_read(0x41);
	r53_bbp_write(0x41, 0x2c);
	r53_rfcsr_read(0x11);
	r53_bbp_read(1);
	r53_bbp_write(1, 0x50);
	r53_bbp_read(1);
	r53_bbp_write(1, 0x50);
	r53_bbp_read(3);
	r53_bbp_write(3, 0x0c);
	r53_rfcsr_read(0x11);
	r53_bbp_read(1);
	r53_bbp_write(1, 0x50);
	r53_bbp_read(1);
	r53_bbp_write(1, 0x50);

	/*
	 * Vendor post-init calibration state observed at 2.4 GHz (channel 8).
	 * These BBP registers keep the MCU/RF calibration values that mainline
	 * relies on the MCU to set; the open firmware must program them itself.
	 */
	{
		static const struct { inic_u8 reg; inic_u8 val; } bbp_fix[] = {
			{ 12, 0x07 }, { 13, 0x88 }, { 15, 0xf1 },
			{ 32, 0x0b }, { 33, 0x02 }, { 34, 0x2d }, { 35, 0x00 },
			{ 36, 0x1c }, { 38, 0x04 }, { 39, 0x00 }, { 40, 0x70 },
			{ 41, 0x0f }, { 42, 0x04 }, { 43, 0x01 }, { 44, 0xcf },
			{ 45, 0xb0 }, { 48, 0x40 }, { 50, 0x33 }, { 51, 0x00 },
			{ 53, 0x92 }, { 57, 0x00 },
			{ 107, 0x00 }, { 108, 0x00 },
			{ 133, 0xbe }, { 247, 0x61 },
		};
		unsigned int j;

		for (j = 0; j < sizeof(bbp_fix) / sizeof(bbp_fix[0]); j++)
			r53_bbp_write(bbp_fix[j].reg, bbp_fix[j].val);
	}

	/* Bandwidth setting after the vendor channel sequence (mainline order). */
	rfcsr = r53_bbp_read(4);
	rfcsr = (inic_u8)(rfcsr & ~0x18u);
	if (ht40)
		rfcsr |= 0x10u; /* BBP4_BANDWIDTH = 2 (40 MHz) */
	r53_bbp_write(4, rfcsr);
	rfcsr = r53_bbp_read(3);
	if (ht40_minus)
		rfcsr |= 0x20u; /* BBP3_HT40_MINUS = 1 */
	else
		rfcsr &= (inic_u8)~0x20u;
	r53_bbp_write(3, rfcsr);
	wifi53_delay_us(1200);

	/* Band selection and antenna pins. */
	reg = r53_read(REG_TX_BAND_CFG);
	reg &= ~0x7u;
	reg |= 0x4u; /* BG */
	if (ht40_minus)
		reg |= 0x1u; /* TX_BAND_CFG_HT40_MINUS */
	r53_write(REG_TX_BAND_CFG, reg);
	r53_write(REG_TX_PIN_CFG, r53_tx_pin_cfg(channel, tx_chains, rx_chains));

	/* rt2800_config_txpower(): TX_PWR_CFG_0..4 from the EEPROM by-rate table. */
	for (i = 0; i < 5; i++)
		r53_write(0x1314u + i * 4u,
			  wifi53_tx_pwr_cfg(r53_eeprom_read16(WIFI53_E_TXPOWER_BYRATE + 2u * i),
					    r53_eeprom_read16(WIFI53_E_TXPOWER_BYRATE + 2u * i + 1u)));

	reg = r53_read(REG_CH_IDLE_STA);
	reg = r53_read(REG_CH_BUSY_STA);
	reg = r53_read(REG_CH_BUSY_STA_SEC);
	(void)reg;

	wifi53_channel = (inic_u32)channel;
	wifi53_width = (inic_u32)width;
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
