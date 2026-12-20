/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_WIFI_CALC_H
#define INIC_FW_WIFI_CALC_H

#include "inic_types.h"

/*
 * Pure helpers for RT3883 per-channel TX power, matching the vendor iNIC
 * 2.5.1.3 image (RTMPRT3883ReadChannelPwr + AsicSwitchChannel).
 */

#define WIFI_RF_TX_POWER_DEFAULT 5u  /* DEFAULT_RF_TX_POWER */
#define WIFI_RF_TX_POWER_MAX     31u /* MAX_RF_TX_POWER */
#define WIFI_RF_TX_POWER_BOOST   4u  /* vendor adds 4 steps before writing */

/* EEPROM byte -> power index; unprogrammed or invalid values (> 31) -> 5. */
static inline inic_u8 wifi_tx_power_norm(inic_u8 eeprom_byte)
{
	return eeprom_byte > WIFI_RF_TX_POWER_MAX ?
	       (inic_u8)WIFI_RF_TX_POWER_DEFAULT : eeprom_byte;
}

/*
 * Value written to RFCSR53/54/55: power + 4 clamped to 31; on 5 GHz it is
 * encoded as 0x48 | ((p & 0x18) << 1) | (p & 0x07) (TX_PWR_TO_RF_REG).
 */
static inline inic_u8 wifi_rf_power_reg(inic_u8 power, int band_a)
{
	unsigned int p = (unsigned int)power + WIFI_RF_TX_POWER_BOOST;

	if (p > WIFI_RF_TX_POWER_MAX)
		p = WIFI_RF_TX_POWER_MAX;
	if (!band_a)
		return (inic_u8)p;
	return (inic_u8)(0x48u | ((p & 0x18u) << 1) | (p & 0x07u));
}

#endif
