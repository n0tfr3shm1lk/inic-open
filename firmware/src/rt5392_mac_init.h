/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_RT5392_MAC_INIT_H
#define INIC_FW_RT5392_MAC_INIT_H

#include "inic_types.h"
#include "rt5392_mac_table.h"

/*
 * RT5392 (PCIe) MAC register initialisation, equivalent to the part of
 * rt2800_init_registers() that follows the DMA/MAC reset. The register
 * access functions are passed in, so the sequence can be tested on a host.
 */
typedef inic_u32 (*rt5392_rd_fn)(inic_u32 off);
typedef void (*rt5392_wr_fn)(inic_u32 off, inic_u32 val);

#define RT5392_REG_SHARED_KEY_MODE_BASE 0x7000u
#define RT5392_REG_MAC_WCID_BASE        0x1800u
#define RT5392_REG_MAC_WCID_ATTR_BASE   0x6800u
#define RT5392_REG_MAC_IVEIV_BASE       0x6000u
#define RT5392_REG_RX_STA_CNT0          0x1700u /* ..0x1714: cleared on read */
#define RT5392_NUM_WCID                 256u
#define RT5392_TXWI_SIZE                16u

/* Beacon memory slot i (HW_BEACON_BASE(i) in rt2800.h). */
static inline inic_u32 rt5392_beacon_base(unsigned int index)
{
	if (index < 4)
		return 0x7800u + index * 0x0200u;
	if (index < 6)
		return 0x7200u + (index - 4) * 0x0200u;
	return 0x5dc0u - (index - 6) * 0x0200u;
}

static inline void rt5392_apply_mac_table(rt5392_rd_fn rd, rt5392_wr_fn wr)
{
	unsigned int i;

	for (i = 0; i < sizeof(rt5392_mac_table) / sizeof(rt5392_mac_table[0]); i++) {
		const struct rt5392_mac_entry *e = &rt5392_mac_table[i];
		inic_u32 v = e->val;

		if (e->mask != 0xffffffffu)
			v |= rd(e->off) & ~e->mask;
		wr(e->off, v);
	}
}

/* Keys, WCID/IV tables, beacon memory and statistics counters. */
static inline void rt5392_clear_tables(rt5392_rd_fn rd, rt5392_wr_fn wr)
{
	unsigned int i, j;

	for (i = 0; i < 4; i++)
		wr(RT5392_REG_SHARED_KEY_MODE_BASE + i * 4, 0);
	for (i = 0; i < RT5392_NUM_WCID; i++) {
		wr(RT5392_REG_MAC_WCID_BASE + i * 8, 0xffffffffu);
		wr(RT5392_REG_MAC_WCID_BASE + i * 8 + 4, 0xffffffffu);
		wr(RT5392_REG_MAC_WCID_ATTR_BASE + i * 4, 0);
	}
	for (i = 0; i < RT5392_NUM_WCID; i++)
		wr(RT5392_REG_MAC_IVEIV_BASE + i * 8, 0);
	for (i = 0; i < 8; i++)
		for (j = 0; j < RT5392_TXWI_SIZE; j += 4)
			wr(rt5392_beacon_base(i) + j, 0);
	/* RX_STA_CNT0..2 and TX_STA_CNT0..2 are cleared by reading them. */
	for (i = 0; i < 6; i++)
		(void)rd(RT5392_REG_RX_STA_CNT0 + i * 4);
}

#endif
