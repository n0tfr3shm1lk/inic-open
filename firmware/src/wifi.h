/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_WIFI_H
#define INIC_FW_WIFI_H

#include "inic_proto.h"

/* Wi-Fi MAC register window and EEPROM of the RT3883 integrated WMAC. */
#define INIC_WIFI_MAC_BASE     0x10180000u
#define INIC_WIFI_EEPROM_BASE  0x1F040000u

#define INIC_WIFI_MAC_CSR0     0x1000u
#define INIC_WIFI_MAC_SYS_CTRL 0x1004u

#define INIC_WIFI_EEPROM_MAC_OFFSET 4u

inic_u32 inic_wifi_reg_read(inic_u32 off);
void inic_wifi_reg_write(inic_u32 off, inic_u32 val);
inic_u8 inic_wifi_eeprom_read8(inic_u32 off);
int inic_wifi_set_eeprom(const inic_u8 *data, inic_u32 len);
void inic_wifi_get_info(struct inic_wifi_info *info);
int inic_wifi_init(void);
int inic_wifi_set_channel(int channel, int width);
void inic_wifi_band_select(int channel);
int inic_wifi_tx(const struct inic_wifi_tx_req *req, const inic_u8 *frame,
		 inic_u32 len, struct inic_wifi_tx_rsp *rsp);
int inic_wifi_rx(struct inic_wifi_rx_rsp *rsp, inic_u8 *frame, inic_u32 maxlen);
int inic_wifi_beacon_set(const inic_u8 *frame, inic_u32 len,
			 inic_u32 interval_tu, int band5);
int inic_wifi_beacon_tim(inic_u32 off, const inic_u8 *data, inic_u32 len);
void inic_wifi_beacon_stop(void);
void inic_wifi_tsf_start(void);
int inic_wifi_get_mac(inic_u8 mac[6]);
inic_u32 inic_wifi_tsf(void);
inic_u32 inic_wifi_tbtt_us(void);

/* Second radio: RT5392L on the RT3883 PCIe bus. */
int inic_wifi53_set_eeprom(const inic_u8 *data, inic_u32 len);
int inic_wifi53_set_fw(inic_u32 offset, const inic_u8 *data, inic_u32 len);
int inic_wifi53_init(void);
int inic_wifi53_set_channel(int channel, int width);
int inic_wifi53_tx(const struct inic_wifi_tx_req *req, const inic_u8 *frame,
		   inic_u32 len, struct inic_wifi_tx_rsp *rsp);
int inic_wifi53_rx(struct inic_wifi_rx_rsp *rsp, inic_u8 *frame, inic_u32 maxlen);
int inic_wifi53_beacon_set(const inic_u8 *frame, inic_u32 len,
			   inic_u32 interval_tu, int band5);
int inic_wifi53_beacon_tim(inic_u32 off, const inic_u8 *data, inic_u32 len);
void inic_wifi53_beacon_stop(void);
void inic_wifi53_tsf_start(void);
int inic_wifi53_get_mac(inic_u8 mac[6]);
inic_u32 inic_wifi53_tsf(void);
inic_u32 inic_wifi53_tbtt_us(void);
void inic_wifi53_get_info(struct inic_wifi_info *info);

#endif
