/* SPDX-License-Identifier: GPL-2.0 */
#ifndef INIC_FW_CRYPTO_H
#define INIC_FW_CRYPTO_H

#include "inic_types.h"

/*
 * Small self-contained cryptography for WPA2-PSK (CCMP): SHA-1, HMAC-SHA1,
 * PBKDF2, the 802.11i PRF, AES-128, AES key unwrap (RFC 3394) and CCMP
 * (AES-CCM with M=8, L=2). No external dependencies; testable on a host.
 */

void inic_sha1(const inic_u8 *data, inic_u32 len, inic_u8 out[20]);
void inic_hmac_sha1(const inic_u8 *key, inic_u32 keylen,
		    const inic_u8 *data, inic_u32 len, inic_u8 out[20]);
/* WPA2 passphrase -> PMK: PBKDF2-HMAC-SHA1, 4096 iterations, 32 bytes. */
void inic_pbkdf2_sha1(const inic_u8 *pass, inic_u32 passlen,
		      const inic_u8 *salt, inic_u32 saltlen,
		      inic_u32 iters, inic_u8 out[32]);
/* IEEE 802.11i PRF-SHA1 (label is NUL-terminated and includes the NUL). */
void inic_sha1_prf(const inic_u8 *key, inic_u32 keylen, const char *label,
		   const inic_u8 *data, inic_u32 datalen,
		   inic_u8 *out, inic_u32 outlen);

struct inic_aes {
	inic_u8 rk[176];
};

void inic_aes128_set_enc(struct inic_aes *a, const inic_u8 key[16]);
void inic_aes128_set_dec(struct inic_aes *a, const inic_u8 key[16]);
void inic_aes128_encrypt(const struct inic_aes *a, const inic_u8 in[16],
			 inic_u8 out[16]);
void inic_aes128_decrypt(const struct inic_aes *a, const inic_u8 in[16],
			 inic_u8 out[16]);

/* RFC 3394 key unwrap; inlen is the wrapped length (multiple of 8). */
int inic_aes_unwrap(const inic_u8 kek[16], const inic_u8 *in, inic_u32 inlen,
		    inic_u8 *out);
/* RFC 3394 key wrap; inlen is the plaintext length (multiple of 8). */
int inic_aes_wrap(const inic_u8 kek[16], const inic_u8 *in, inic_u32 inlen,
		  inic_u8 *out);

/*
 * CCMP. hdr is the 802.11 header of hdrlen bytes (24, or 26 with QoS),
 * qos_tid is the TID (0 for non-QoS), pn is 6 bytes (PN5..PN0, as in the
 * CCMP header).
 *
 * Encrypt: writes ciphertext (len bytes) followed by the 8-byte MIC into
 * out (needs len + 8 bytes). The caller builds the CCMP header.
 * Decrypt: in points after the CCMP header; inlen includes the 8-byte MIC.
 * Returns 0 on success (MIC ok), -1 on failure.
 */
int inic_ccmp_encrypt(const inic_u8 tk[16], const inic_u8 pn[6],
		      const inic_u8 *hdr, inic_u32 hdrlen, inic_u8 qos_tid,
		      const inic_u8 *in, inic_u32 len, inic_u8 *out);
int inic_ccmp_decrypt(const inic_u8 tk[16], const inic_u8 pn[6],
		      const inic_u8 *hdr, inic_u32 hdrlen, inic_u8 qos_tid,
		      const inic_u8 *in, inic_u32 inlen, inic_u8 *out,
		      inic_u32 *outlen);

#endif
