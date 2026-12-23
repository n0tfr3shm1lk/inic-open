/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_WIFI53_POWER_H
#define INIC_FW_WIFI53_POWER_H

#include "inic_types.h"

/*
 * RT5392 (PCIe) TX power and antenna helpers, as in mainline rt2800 and the
 * vendor rtpci 2.5.X.X driver.
 */

/* EEPROM word indices (normal map): the data is 14 bytes per band entry. */
#define WIFI53_E_TXPOWER_BG1     0x29u
#define WIFI53_E_TXPOWER_BG2     0x30u
#define WIFI53_E_TXPOWER_BYRATE  0x6fu
#define WIFI53_TXPOWER_BYRATE_WORDS 10u /* 5 TX_PWR_CFG registers x 2 words */

#define WIFI53_POWER_BOUND 0x27u /* max RFCSR49/50 TX field */

/*
 * Byte offset in the EEPROM image of the per-channel TX power byte of the
 * first (bg2 = 0) or second (bg2 = 1) chain, channel 1..14. The EEPROM map
 * lists word indices, so the byte offset is word * 2 + (channel - 1).
 */
static inline unsigned int wifi53_txpower_offset(int bg2, unsigned int channel)
{
	return (bg2 ? WIFI53_E_TXPOWER_BG2 : WIFI53_E_TXPOWER_BG1) * 2u +
	       (channel - 1u);
}

/* RFCSR49/50 TX field: the 6-bit EEPROM value plus one, limited to 0x27. */
static inline inic_u8 wifi53_rf_txpower(inic_u8 eeprom_byte)
{
	inic_u8 v = (eeprom_byte & 0x3fu) + 1u;

	return v > WIFI53_POWER_BOUND ? (inic_u8)WIFI53_POWER_BOUND : v;
}

/*
 * One TX_PWR_CFG_x value from two EEPROM by-rate words: the first word fills
 * RATE0..3 (bits 15:0), the second RATE4..7 (bits 31:16). Every 4-bit entry
 * is limited to 0xc (rt2800_compensate_txpower() without regulatory limit,
 * delta 0).
 */
static inline inic_u32 wifi53_tx_pwr_cfg(inic_u16 w0, inic_u16 w1)
{
	inic_u32 v = 0, i, n;

	for (i = 0; i < 4; i++) {
		n = (w0 >> (4 * i)) & 0xfu;
		v |= (n > 0xcu ? 0xcu : n) << (4 * i);
		n = (w1 >> (4 * i)) & 0xfu;
		v |= (n > 0xcu ? 0xcu : n) << (16 + 4 * i);
	}
	return v;
}

/*
 * BBP1: TX_POWER_CTRL (bits 1:0) = 0 (no extra attenuation) and TX_ANTENNA
 * (bits 4:3) = 0 for one chain, 2 for two chains (rt2800_config_ant).
 */
static inline inic_u8 wifi53_bbp1(inic_u8 bbp1, int tx_chains)
{
	bbp1 &= (inic_u8)~0x1bu;
	if (tx_chains >= 2)
		bbp1 |= (inic_u8)(2u << 3);
	return bbp1;
}

/* BBP3: RX_ANTENNA (bits 4:3) = 0 for one chain, 1 for two chains. */
static inline inic_u8 wifi53_bbp3(inic_u8 bbp3, int rx_chains)
{
	bbp3 &= (inic_u8)~0x18u;
	if (rx_chains >= 2)
		bbp3 |= (inic_u8)(1u << 3);
	return bbp3;
}

/* RFCSR1 for RT5392: RF block, PLL, RX0/1 and TX0/1 all enabled. */
#define WIFI53_RFCSR1_ALL_ON 0x3fu

#endif
