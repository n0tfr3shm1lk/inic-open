/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>

#include "wifi_calc.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void)
{
	unsigned int v;

	/* EEPROM byte normalisation: > 31 (including 0xff) becomes 5. */
	CHECK(wifi_tx_power_norm(0) == 0);
	CHECK(wifi_tx_power_norm(14) == 14);
	CHECK(wifi_tx_power_norm(31) == 31);
	CHECK(wifi_tx_power_norm(32) == 5);
	CHECK(wifi_tx_power_norm(0xff) == 5);

	/* 2.4 GHz: power + 4, clamped to 31, written as-is. */
	CHECK(wifi_rf_power_reg(0, 0) == 4);
	CHECK(wifi_rf_power_reg(5, 0) == 9);
	CHECK(wifi_rf_power_reg(27, 0) == 31);
	CHECK(wifi_rf_power_reg(28, 0) == 31);
	CHECK(wifi_rf_power_reg(31, 0) == 31);

	/* 5 GHz: TX_PWR_TO_RF_REG(p) = 0x48 | ((p & 0x18) << 1) | (p & 7). */
	CHECK(wifi_rf_power_reg(0, 1) == 0x4c);  /* p = 4  */
	CHECK(wifi_rf_power_reg(5, 1) == 0x59);  /* p = 9  */
	CHECK(wifi_rf_power_reg(20, 1) == 0x78); /* p = 24 */
	CHECK(wifi_rf_power_reg(31, 1) == 0x7f); /* p = 31 */

	/* Never exceeds 31 before encoding, for every valid input. */
	for (v = 0; v <= 31; v++) {
		CHECK(wifi_rf_power_reg((inic_u8)v, 0) <= 31);
		CHECK((wifi_rf_power_reg((inic_u8)v, 1) & 0x48) == 0x48);
	}
	printf("test_wifi_calc: ok\n");
	return 0;
}
