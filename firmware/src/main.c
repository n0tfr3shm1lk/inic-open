/* SPDX-License-Identifier: GPL-2.0 */
#include "proto.h"
#include "inic_image.h"
#include "wifi.h"

#ifndef INIC_FW_NAME
#define INIC_FW_NAME "inic-open"
#endif

int inic_arch_mem_read(inic_u32 addr, void *dst, inic_u32 len);
int inic_arch_mem_write(inic_u32 addr, const void *src, inic_u32 len);

/*
 * Hardware transport hooks. The board port (Ethernet/RGMII on the iNIC side)
 * provides these functions. The weak defaults only let the generic firmware
 * link and run its protocol self-test on a host.
 */
__attribute__((weak))
int inic_arch_send(void *ctx, const inic_u8 *data, inic_u32 len)
{
	(void)ctx;
	(void)data;
	(void)len;
	return -1;
}

__attribute__((weak))
int inic_arch_poll(struct inic_proto *p)
{
	(void)p;
	return 0;
}

__attribute__((weak))
void inic_arch_init(void)
{
}

int main(void)
{
	static struct inic_proto proto;

	inic_arch_init();
	inic_proto_init(&proto, INIC_FW_NAME, inic_arch_send, (void *)0);
	proto.wifi_info = inic_wifi_get_info;
	proto.wifi_init = inic_wifi_init;
	proto.wifi_set_channel = inic_wifi_set_channel;
	proto.mem_read = inic_arch_mem_read;
	proto.mem_write = inic_arch_mem_write;
	proto.eeprom_set = inic_wifi_set_eeprom;
	inic_proto_log(&proto, INIC_FW_NAME " firmware started\n");

	for (;;) {
		inic_arch_poll(&proto);
		if (proto.jump_entry) {
			void (*entry)(void) = (void (*)(void))proto.jump_entry;

			proto.jump_entry = 0;
			__asm__ __volatile__("sync" ::: "memory");
			entry();
		}
	}

	return 0;
}
