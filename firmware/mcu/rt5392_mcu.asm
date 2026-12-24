; SPDX-License-Identifier: GPL-2.0
;
; Minimal open MCU firmware for the RT5392 8051 core (loaded in place of
; the vendor rt2860.bin).
;
; The host driver loads this 8 KiB image into MCU program RAM and starts
; the MCU through PBF_SYS_CTRL. The image handles:
;   - PBF ready (PBF_SYS_CTRL = 0x80),
;   - the BBP agent: H2M_BBP_AGENT (0x7028) <-> BBP_CSR_CFG (0x101c),
;   - mailbox commands 0x72 (boot), 0x30 (sleep), 0x31 (wakeup),
;     0x80 (BBP agent) with a token response in H2M_MAILBOX_CID/STATUS.
;
; It does not implement the vendor MCU's RF calibration, power-save state
; machine, timers or interrupt handlers. The host firmware programs the
; BBP/RF calibration values itself.
;
; MCU XDATA addresses used here (same as in the vendor firmware):
;   0x0400 PBF_SYS_CTRL       0x0404 HOST_CMD_CSR
;   0x0418, 0x041a MCU setup  0x101c BBP_CSR_CFG
;   0x7010 H2M_MAILBOX_CSR    0x7012 mailbox token
;   0x7013 mailbox owner      0x7014 H2M_MAILBOX_CID (4 slots)
;   0x701c H2M_MAILBOX_STATUS 0x7028 H2M_BBP_AGENT

.module rt5392_mcu
.area CODE (ABS)

.org 0x0000
    ljmp start

.org 0x0040
start:
    mov sp,#0x5f
    ; Vendor boot path writes these two MCU setup registers before PBF ready.
    mov dptr,#0x0418
    mov a,#0x80
    movx @dptr,a
    mov dptr,#0x041a
    mov a,#0x08
    movx @dptr,a
    mov dptr,#0x0400
    mov a,#0x80
    movx @dptr,a

    ; The host clears H2M_BBP_AGENT right after starting the MCU. Wait for
    ; that before touching BBP_CSR_CFG, otherwise a stale busy bit at reset
    ; would trigger a BBP access before the MAC/BBP reset has finished.
wait_idle:
    mov dptr,#0x702a
    movx a,@dptr
    jb acc.1,wait_idle

main:
    ; Service the BBP agent: H2M_BBP_AGENT (0x7028) -> BBP_CSR_CFG (0x101c).
    mov dptr,#0x702a
    movx a,@dptr
    jnb acc.1,bp_done
    mov dptr,#0x7028
    movx a,@dptr
    mov dptr,#0x101c
    movx @dptr,a
    mov dptr,#0x7029
    movx a,@dptr
    mov dptr,#0x101d
    movx @dptr,a
    mov dptr,#0x702a
    movx a,@dptr
    mov dptr,#0x101e
    movx @dptr,a
bp_wait:
    mov dptr,#0x101e
    movx a,@dptr
    jb acc.1,bp_wait
    mov dptr,#0x101c
    movx a,@dptr
    mov dptr,#0x7028
    movx @dptr,a
    mov dptr,#0x101d
    movx a,@dptr
    mov dptr,#0x7029
    movx @dptr,a
    mov dptr,#0x101e
    movx a,@dptr
    mov dptr,#0x702a
    movx @dptr,a
    ; The mailbox owner byte was set by the 0x80 host command.
    mov dptr,#0x7013
    clr a
    movx @dptr,a
bp_done:

    ; Service one host mailbox command (owner byte at 0x7013).
    mov dptr,#0x7013
    movx a,@dptr
    jz main_done
    mov dptr,#0x0404
    movx a,@dptr
    mov r2,a
    cjne a,#0x72,chk30
    sjmp cmd_ack
chk30:
    cjne a,#0x30,chk31
    sjmp cmd_resp
chk31:
    cjne a,#0x31,chk80
    sjmp cmd_resp
chk80:
    cjne a,#0x80,cmd_ack
    sjmp cmd_ack

cmd_resp:
    ; Token is byte 2 of H2M_MAILBOX_CSR (0x7012). Put it into the first
    ; free H2M_MAILBOX_CID slot and write a zero status for that slot.
    mov dptr,#0x7012
    movx a,@dptr
    mov r3,a
    mov r4,#0
slot_loop:
    mov a,#0x14
    add a,r4
    mov dpl,a
    mov dph,#0x70
    movx a,@dptr
    cjne a,#0xff,next_slot
    mov a,r3
    movx @dptr,a
    mov a,#0x1c
    add a,r4
    mov dpl,a
    mov dph,#0x70
    clr a
    movx @dptr,a
    sjmp cmd_ack
next_slot:
    inc r4
    mov a,r4
    cjne a,#4,slot_loop
cmd_ack:
    ; Release the mailbox owner byte so the host can send the next command.
    mov dptr,#0x7013
    clr a
    movx @dptr,a
main_done:
    ljmp main
