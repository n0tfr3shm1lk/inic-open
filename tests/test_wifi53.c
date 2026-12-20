/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wifi53_fw.h"
#include "rt5392_mac_init.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* ---- fake register file ------------------------------------------------ */

#define NREG (0x8000 / 4)
static inic_u32 regs[NREG];
static unsigned int writes, reads;
static unsigned int rd_hits[0x20]; /* reads of 0x1700.. counters */
static inic_u32 wr_off[4096];
static unsigned int nwr_off;

static inic_u32 f_rd(inic_u32 off)
{
	CHECK(off < 0x8000 && !(off & 3));
	reads++;
	if (off >= 0x1700 && off < 0x1718)
		rd_hits[(off - 0x1700) / 4]++;
	return regs[off / 4];
}

static void f_wr(inic_u32 off, inic_u32 val)
{
	CHECK(off < 0x8000 && !(off & 3));
	writes++;
	regs[off / 4] = val;
	if (nwr_off < 4096)
		wr_off[nwr_off++] = off;
}

static inic_u32 R(inic_u32 off) { return regs[off / 4]; }

static void reset(void)
{
	memset(regs, 0, sizeof(regs));
	memset(rd_hits, 0, sizeof(rd_hits));
	writes = reads = nwr_off = 0;
}

/* ---- firmware image check ------------------------------------------------ */

static void test_fw_crc(void)
{
	static inic_u8 img[WIFI53_FW_SIZE];
	unsigned int i;

	/* CRC-16/MCRF4XX check value (reflected 0x1021, init 0xffff). */
	CHECK(wifi53_crc_ccitt(0xffff, (const inic_u8 *)"123456789", 9) == 0x6f91);

	for (i = 0; i < WIFI53_FW_SIZE - 2; i++)
		img[i] = (inic_u8)(i * 7 + 3);
	/* Reference computed independently (Python): 0x403d, stored little-endian. */
	CHECK(wifi53_crc_ccitt(0xffff, img, WIFI53_FW_SIZE - 2) == 0x403d);
	img[WIFI53_FW_SIZE - 2] = 0x3d;
	img[WIFI53_FW_SIZE - 1] = 0x40;
	CHECK(wifi53_fw_crc_ok(img, WIFI53_FW_SIZE));

	/* Any corruption, a wrong stored CRC or a wrong length is rejected. */
	img[100] ^= 1;
	CHECK(!wifi53_fw_crc_ok(img, WIFI53_FW_SIZE));
	img[100] ^= 1;
	CHECK(wifi53_fw_crc_ok(img, WIFI53_FW_SIZE));
	img[WIFI53_FW_SIZE - 1] ^= 0x80;
	CHECK(!wifi53_fw_crc_ok(img, WIFI53_FW_SIZE));
	img[WIFI53_FW_SIZE - 1] ^= 0x80;
	CHECK(!wifi53_fw_crc_ok(img, WIFI53_FW_SIZE - 2));
	CHECK(!wifi53_fw_crc_ok(img, 4096));
	/* Stored byte order matters (big-endian storing would fail). */
	img[WIFI53_FW_SIZE - 2] = 0x40;
	img[WIFI53_FW_SIZE - 1] = 0x3d;
	CHECK(!wifi53_fw_crc_ok(img, WIFI53_FW_SIZE));
}

/* ---- MAC register table ---------------------------------------------------- */

static void test_table_shape(void)
{
	unsigned int i, n = sizeof(rt5392_mac_table) / sizeof(rt5392_mac_table[0]);

	CHECK(n >= 30);
	for (i = 0; i < n; i++) {
		const struct rt5392_mac_entry *e = &rt5392_mac_table[i];

		CHECK(!(e->off & 3) && e->off < 0x2000);
		CHECK((e->val & ~e->mask) == 0); /* value stays inside the mask */
	}
}

/* Expected values computed by hand from the mainline source and rt2800.h. */
static void test_table_values(void)
{
	reset();
	rt5392_apply_mac_table(f_rd, f_wr);

	CHECK(R(0x1408) == 0x0000013f); /* LEGACY_BASIC_RATE */
	CHECK(R(0x140c) == 0x00008003); /* HT_BASIC_RATE */
	CHECK(R(0x1004) == 0x00000000); /* MAC_SYS_CTRL */
	CHECK(R(0x1114) == 0x00000640); /* BCN_TIME_CFG: interval 1600 */
	CHECK(R(0x1104) == 0x00000209); /* BKOFF_SLOT_CFG: slot 9, cc delay 2 */
	CHECK(R(0x1330) == 0x00000404); /* TX_SW_CFG0, RT5390/RT5392 */
	CHECK(R(0x1334) == 0x00080606); /* TX_SW_CFG1 */
	CHECK(R(0x1338) == 0x00000000); /* TX_SW_CFG2 */
	CHECK(R(0x1350) == 0x00001020); /* TX_LINK_CFG */
	CHECK(R(0x1348) == 0x000a2090); /* TX_TIMEOUT_CFG */
	CHECK(R(0x1018) == 0x000a9f00); /* MAX_LEN_CFG (PSDU 1, MIN_PSDU field is 2 bits) */
	CHECK(R(0x102c) == 0x7f031e46); /* LED_CFG */
	CHECK(R(0x040c) == 0x1f3fbf9f); /* PBF_MAX_PCNT */
	CHECK(R(0x1340) == 0x0000583f); /* TXOP_CTRL_CFG */
	CHECK(R(0x1608) == 0x00000002); /* TXOP_HLDR_ET (not RT5592) */
	CHECK(R(0x1344) == 0x01093107); /* TX_RTS_CFG: 7 retries, threshold 2353 */
	CHECK(R(0x1380) == 0x002400ca); /* EXP_ACK_TIME */
	CHECK(R(0x1100) == 0x33a41010); /* XIFS_TIME_CFG: SIFS 16/16, XIFS 4, EIFS 314 */
	CHECK(R(0x1204) == 0x00000003); /* PWR_PIN_CFG */
	CHECK(R(0x02a4) == 0x0000007d); /* US_CYC_CNT: 125 for PCIe */
	CHECK(R(0x1400) == 0x0001bf97); /* RX_FILTER_CFG: all-multicast filter */
	/* Registers that RT5392 must NOT get (RT3883-only and USB-only). */
	CHECK(R(0x138c) == 0 && R(0x13ac) == 0);       /* TX_TXBF_CFG */
	CHECK(R(0x13bc) == 0 && R(0x13c8) == 0);       /* RT6352 gain tables */
	CHECK(R(0x0408) == 0);                         /* PBF_CFG is USB only */
}

static void test_table_rmw(void)
{
	/* Bits outside the mask must survive: they hold reset defaults. */
	reset();
	regs[0x1114 / 4] = 0x0fe00000;   /* bits outside BCN_TIME_CFG mask 0xf01fffff */
	regs[0x1104 / 4] = 0xdead0000;   /* upper half survives BKOFF mask 0xffff */
	regs[0x1400 / 4] = 0xfffe0000;   /* above RX_FILTER mask 0x1ffff */
	rt5392_apply_mac_table(f_rd, f_wr);
	CHECK(R(0x1114) == (0x0fe00000 | 0x640));
	CHECK(R(0x1104) == (0xdead0000 | 0x209));
	CHECK(R(0x1400) == (0xfffe0000 | 0x0001bf97));
	/* Plain writes replace the value completely. */
	CHECK(R(0x1408) == 0x13f);
}

static void test_clear_tables(void)
{
	unsigned int i;

	reset();
	for (i = 0; i < NREG; i++)
		regs[i] = 0x5a5a5a5a; /* garbage after reset */
	rt5392_clear_tables(f_rd, f_wr);

	for (i = 0; i < 4; i++)
		CHECK(R(0x7000 + i * 4) == 0);               /* shared key modes */
	for (i = 0; i < 256; i++) {
		CHECK(R(0x1800 + i * 8) == 0xffffffff);      /* WCID entries */
		CHECK(R(0x1800 + i * 8 + 4) == 0xffffffff);
		CHECK(R(0x6800 + i * 4) == 0);               /* WCID attributes */
		CHECK(R(0x6000 + i * 8) == 0);               /* IV/EIV */
	}
	/* The odd words of the IV/EIV table are not touched. */
	CHECK(R(0x6004) == 0x5a5a5a5a);
	/* Beacon slots 0..7: first 16 bytes cleared, rest untouched. */
	{
		static const inic_u32 base[8] = { 0x7800, 0x7a00, 0x7c00, 0x7e00,
						   0x7200, 0x7400, 0x5dc0, 0x5bc0 };
		for (i = 0; i < 8; i++) {
			CHECK(R(base[i]) == 0 && R(base[i] + 12) == 0);
			CHECK(R(base[i] + 16) == 0x5a5a5a5a);
			CHECK(rt5392_beacon_base(i) == base[i]);
		}
	}
	/* Statistics counters are read once each to clear them. */
	for (i = 0; i < 6; i++)
		CHECK(rd_hits[i] == 1);
	CHECK(rd_hits[6] == 0);
}

int main(void)
{
	test_fw_crc();
	test_table_shape();
	test_table_values();
	test_table_rmw();
	test_clear_tables();
	printf("test_wifi53: ok\n");
	return 0;
}
