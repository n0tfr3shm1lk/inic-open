/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal bring-up access to the RT3883 integrated Wi-Fi MAC.
 *
 * The MAC register window is at physical 0x10180000 and the EEPROM image
 * is mapped at 0x1F040000. Both are accessed through the uncached KSEG1
 * alias, so no cache maintenance is needed.
 */
#include "wifi.h"
#include "util.h"

#define KSEG1_BASE 0xA0000000u
#define PHYS_MASK  0x1FFFFFFFu
#define UNCACHED(a) ((void *)(KSEG1_BASE | ((inic_u32)(a) & PHYS_MASK)))

static inic_u8 wifi_eeprom[INIC_WIFI_EEPROM_SIZE];
static inic_u32 wifi_eeprom_loaded;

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
}
