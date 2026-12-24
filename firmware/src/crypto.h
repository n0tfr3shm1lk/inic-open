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

void inic_sha256(const inic_u8 *data, inic_u32 len, inic_u8 out[32]);
void inic_hmac_sha256(const inic_u8 *key, inic_u32 keylen,
		      const inic_u8 *data, inic_u32 len, inic_u8 out[32]);
/* IEEE 802.11 SHA-256 KDF (sha256_prf_bits), outlen in bytes. */
void inic_sha256_prf(const inic_u8 *key, inic_u32 keylen, const char *label,
		     const inic_u8 *data, inic_u32 datalen,
		     inic_u8 *out, inic_u32 outlen);

/*
 * SAE (WPA3-Personal): group 19 (P-256), hunting-and-pecking.
 * The AP stores one state per station. rnd supplies random bytes for the
 * private scalar and mask (at least 64 bytes are consumed in practice).
 */
struct inic_sae {
	inic_u8 pwe_x[32], pwe_y[32];
	inic_u8 own_scalar[32];
	inic_u8 own_x[32], own_y[32];
	inic_u8 rand[32];
	inic_u8 peer_scalar[32];
	inic_u8 peer_x[32], peer_y[32];
	inic_u8 kck[32];
	inic_u8 pmk[32];
	inic_u16 send_confirm;
};

int inic_sae_start(struct inic_sae *sae, const inic_u8 *addr1,
		   const inic_u8 *addr2, const inic_u8 *pass, inic_u32 passlen,
		   const inic_u8 *rnd, inic_u32 rndlen);
int inic_sae_derive(struct inic_sae *sae, const inic_u8 *peer_scalar,
		    const inic_u8 *peer_x, const inic_u8 *peer_y);
void inic_sae_confirm(const struct inic_sae *sae, inic_u8 out[32]);
int inic_sae_check_confirm(const struct inic_sae *sae, const inic_u8 *p,
			   inic_u32 len);

struct inic_aes {
	inic_u8 rk[176];
};

void inic_aes128_set_enc(struct inic_aes *a, const inic_u8 key[16]);
void inic_aes128_set_dec(struct inic_aes *a, const inic_u8 key[16]);
void inic_aes128_encrypt(const struct inic_aes *a, const inic_u8 in[16],
			 inic_u8 out[16]);
void inic_aes128_decrypt(const struct inic_aes *a, const inic_u8 in[16],
			 inic_u8 out[16]);
/* AES-128-CMAC (RFC 4493); len is arbitrary, out is 16 bytes. */
void inic_aes_cmac(const inic_u8 key[16], const inic_u8 *data, inic_u32 len,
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
