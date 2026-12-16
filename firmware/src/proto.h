/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_PROTO_H
#define INIC_FW_PROTO_H

#include "inic_proto.h"

struct inic_proto {
	int (*send)(void *ctx, const inic_u8 *data, inic_u32 len);
	void *send_ctx;
	void (*wifi_info)(struct inic_wifi_info *info);
	int (*wifi_init)(void);
	int (*wifi_set_channel)(int channel);
	int (*mem_read)(inic_u32 addr, void *dst, inic_u32 len);
	int (*mem_write)(inic_u32 addr, const void *src, inic_u32 len);
	int (*eeprom_set)(const inic_u8 *data, inic_u32 len);
	char name[16];
	inic_u32 features;
	inic_u32 jump_entry;
	inic_u32 img_total;
	inic_u32 img_recv;
	inic_u8 img_active;
};

void inic_proto_init(struct inic_proto *p, const char *name,
		     int (*send)(void *ctx, const inic_u8 *data, inic_u32 len),
		     void *send_ctx);
int inic_proto_send(struct inic_proto *p, inic_u8 type, inic_u16 flags,
		    inic_u32 seq, const void *payload, inic_u32 len);
int inic_proto_log(struct inic_proto *p, const char *text);
int inic_proto_handle(struct inic_proto *p, const inic_u8 *frame, inic_u32 len);

#endif
