/* SPDX-License-Identifier: GPL-2.0 */
#include "proto.h"
#include "inic_image.h"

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
	inic_proto_init(&proto, "inic-open", inic_arch_send, (void *)0);
	inic_proto_log(&proto, "inic-open debug firmware started\n");

	for (;;)
		inic_arch_poll(&proto);

	return 0;
}
