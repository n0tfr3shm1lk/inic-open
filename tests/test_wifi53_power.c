/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>

#include "wifi53_power.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void)
{
	unsigned int ch;

	/* EEPROM map: word indices 0x29 / 0x30 are byte offsets 0x52 / 0x60. */
	CHECK(wifi53_txpower_offset(0, 1) == 0x52);
	CHECK(wifi53_txpower_offset(0, 6) == 0x57);
	CHECK(wifi53_txpower_offset(0, 14) == 0x5f);
	CHECK(wifi53_txpower_offset(1, 1) == 0x60);
	CHECK(wifi53_txpower_offset(1, 14) == 0x6d);
	/* The word index must never be used as the byte offset. */
	for (ch = 1; ch <= 14; ch++)
		CHECK(wifi53_txpower_offset(0, ch) >= 2 * WIFI53_E_TXPOWER_BG1);

	/* RFCSR49/50: low 6 bits plus one, limited to 0x27. */
	CHECK(wifi53_rf_txpower(0x00) == 0x01);
	CHECK(wifi53_rf_txpower(0x1b) == 0x1c);
	CHECK(wifi53_rf_txpower(0x26) == 0x27);
	CHECK(wifi53_rf_txpower(0x27) == 0x27);
	CHECK(wifi53_rf_txpower(0x28) == 0x27);
	CHECK(wifi53_rf_txpower(0x3f) == 0x27);
	CHECK(wifi53_rf_txpower(0xff) == 0x27); /* unprogrammed EEPROM */
	CHECK(wifi53_rf_txpower(0x40) == 0x01); /* only 6 bits are used */

	/* TX_PWR_CFG: first word -> RATE0..3, second word -> RATE4..7, each <= 0xc. */
	CHECK(wifi53_tx_pwr_cfg(0x7654, 0x0000) == 0x00007654);
	CHECK(wifi53_tx_pwr_cfg(0x0000, 0x7654) == 0x76540000);
	CHECK(wifi53_tx_pwr_cfg(0x7654, 0xfedc) == 0xcccc7654);
	CHECK(wifi53_tx_pwr_cfg(0xffff, 0xffff) == 0xccccccccu);
	CHECK(wifi53_tx_pwr_cfg(0x0000, 0x0000) == 0x00000000);
	/* mixed: a nibble above 0xc is clipped, the others are kept (0xd -> 0xc) */
	CHECK(wifi53_tx_pwr_cfg(0xd0c1, 0x0a9b) == 0x0a9bc0c1);

	/* BBP1: power control cleared, TX antenna 0 (1 chain) or 2 (2 chains). */
	CHECK(wifi53_bbp1(0xff, 1) == 0xe4);
	CHECK(wifi53_bbp1(0xff, 2) == 0xf4);
	CHECK(wifi53_bbp1(0x00, 2) == 0x10);
	CHECK(wifi53_bbp1(0x03, 1) == 0x00);
	/* BBP3: RX antenna 0 (1 chain) or 1 (2 chains); other bits kept. */
	CHECK(wifi53_bbp3(0xff, 1) == 0xe7);
	CHECK(wifi53_bbp3(0xff, 2) == 0xef);
	CHECK(wifi53_bbp3(0x20, 2) == 0x28);

	CHECK(WIFI53_RFCSR1_ALL_ON == 0x3f);
	printf("test_wifi53_power: ok\n");
	return 0;
}
