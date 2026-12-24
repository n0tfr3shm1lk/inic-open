/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Self-contained WPA2-PSK cryptography for the iNIC firmware.
 * Reference: FIPS 180-4 (SHA-1), RFC 2104 (HMAC), RFC 2898 (PBKDF2),
 * IEEE 802.11i (PRF, CCMP), FIPS 197 (AES), RFC 3394 (key wrap).
 */
#include "crypto.h"
#include "util.h"

/* ---- SHA-1 ------------------------------------------------------------ */

static inic_u32 rol32(inic_u32 x, unsigned int n)
{
	return (x << n) | (x >> (32 - n));
}

struct sha1_ctx {
	inic_u32 h[5];
	inic_u32 len;
	inic_u8 buf[64];
	inic_u32 fill;
};

static void sha1_block(struct sha1_ctx *c, const inic_u8 *p)
{
	inic_u32 m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11, m12, m13, m14, m15;
	inic_u32 a, b, cc, d, e, t;
	m0 = ((inic_u32)p[0] << 24) | ((inic_u32)p[1] << 16) |
	     ((inic_u32)p[2] << 8) | (inic_u32)p[3];
	m1 = ((inic_u32)p[4] << 24) | ((inic_u32)p[5] << 16) |
	     ((inic_u32)p[6] << 8) | (inic_u32)p[7];
	m2 = ((inic_u32)p[8] << 24) | ((inic_u32)p[9] << 16) |
	     ((inic_u32)p[10] << 8) | (inic_u32)p[11];
	m3 = ((inic_u32)p[12] << 24) | ((inic_u32)p[13] << 16) |
	     ((inic_u32)p[14] << 8) | (inic_u32)p[15];
	m4 = ((inic_u32)p[16] << 24) | ((inic_u32)p[17] << 16) |
	     ((inic_u32)p[18] << 8) | (inic_u32)p[19];
	m5 = ((inic_u32)p[20] << 24) | ((inic_u32)p[21] << 16) |
	     ((inic_u32)p[22] << 8) | (inic_u32)p[23];
	m6 = ((inic_u32)p[24] << 24) | ((inic_u32)p[25] << 16) |
	     ((inic_u32)p[26] << 8) | (inic_u32)p[27];
	m7 = ((inic_u32)p[28] << 24) | ((inic_u32)p[29] << 16) |
	     ((inic_u32)p[30] << 8) | (inic_u32)p[31];
	m8 = ((inic_u32)p[32] << 24) | ((inic_u32)p[33] << 16) |
	     ((inic_u32)p[34] << 8) | (inic_u32)p[35];
	m9 = ((inic_u32)p[36] << 24) | ((inic_u32)p[37] << 16) |
	     ((inic_u32)p[38] << 8) | (inic_u32)p[39];
	m10 = ((inic_u32)p[40] << 24) | ((inic_u32)p[41] << 16) |
	     ((inic_u32)p[42] << 8) | (inic_u32)p[43];
	m11 = ((inic_u32)p[44] << 24) | ((inic_u32)p[45] << 16) |
	     ((inic_u32)p[46] << 8) | (inic_u32)p[47];
	m12 = ((inic_u32)p[48] << 24) | ((inic_u32)p[49] << 16) |
	     ((inic_u32)p[50] << 8) | (inic_u32)p[51];
	m13 = ((inic_u32)p[52] << 24) | ((inic_u32)p[53] << 16) |
	     ((inic_u32)p[54] << 8) | (inic_u32)p[55];
	m14 = ((inic_u32)p[56] << 24) | ((inic_u32)p[57] << 16) |
	     ((inic_u32)p[58] << 8) | (inic_u32)p[59];
	m15 = ((inic_u32)p[60] << 24) | ((inic_u32)p[61] << 16) |
	     ((inic_u32)p[62] << 8) | (inic_u32)p[63];

	a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3]; e = c->h[4];

#define SHA1_STEP(f, kk, w) do { \
	t = rol32(a, 5) + (f) + e + (w) + (kk); \
	e = d; d = cc; cc = rol32(b, 30); b = a; a = t; \
} while (0)
#define SHA1_R0(w) SHA1_STEP(((b & cc) | (~b & d)), 0x5a827999u, w)
#define SHA1_R1(w) SHA1_STEP((b ^ cc ^ d), 0x6ed9eba1u, w)
#define SHA1_R2(w) SHA1_STEP(((b & cc) | (b & d) | (cc & d)), 0x8f1bbcdcu, w)
#define SHA1_R3(w) SHA1_STEP((b ^ cc ^ d), 0xca62c1d6u, w)
	SHA1_R0(m0);
	SHA1_R0(m1);
	SHA1_R0(m2);
	SHA1_R0(m3);
	SHA1_R0(m4);
	SHA1_R0(m5);
	SHA1_R0(m6);
	SHA1_R0(m7);
	SHA1_R0(m8);
	SHA1_R0(m9);
	SHA1_R0(m10);
	SHA1_R0(m11);
	SHA1_R0(m12);
	SHA1_R0(m13);
	SHA1_R0(m14);
	SHA1_R0(m15);
	m0 = rol32(m13 ^ m8 ^ m2 ^ m0, 1);
	SHA1_R0(m0);
	m1 = rol32(m14 ^ m9 ^ m3 ^ m1, 1);
	SHA1_R0(m1);
	m2 = rol32(m15 ^ m10 ^ m4 ^ m2, 1);
	SHA1_R0(m2);
	m3 = rol32(m0 ^ m11 ^ m5 ^ m3, 1);
	SHA1_R0(m3);
	m4 = rol32(m1 ^ m12 ^ m6 ^ m4, 1);
	SHA1_R1(m4);
	m5 = rol32(m2 ^ m13 ^ m7 ^ m5, 1);
	SHA1_R1(m5);
	m6 = rol32(m3 ^ m14 ^ m8 ^ m6, 1);
	SHA1_R1(m6);
	m7 = rol32(m4 ^ m15 ^ m9 ^ m7, 1);
	SHA1_R1(m7);
	m8 = rol32(m5 ^ m0 ^ m10 ^ m8, 1);
	SHA1_R1(m8);
	m9 = rol32(m6 ^ m1 ^ m11 ^ m9, 1);
	SHA1_R1(m9);
	m10 = rol32(m7 ^ m2 ^ m12 ^ m10, 1);
	SHA1_R1(m10);
	m11 = rol32(m8 ^ m3 ^ m13 ^ m11, 1);
	SHA1_R1(m11);
	m12 = rol32(m9 ^ m4 ^ m14 ^ m12, 1);
	SHA1_R1(m12);
	m13 = rol32(m10 ^ m5 ^ m15 ^ m13, 1);
	SHA1_R1(m13);
	m14 = rol32(m11 ^ m6 ^ m0 ^ m14, 1);
	SHA1_R1(m14);
	m15 = rol32(m12 ^ m7 ^ m1 ^ m15, 1);
	SHA1_R1(m15);
	m0 = rol32(m13 ^ m8 ^ m2 ^ m0, 1);
	SHA1_R1(m0);
	m1 = rol32(m14 ^ m9 ^ m3 ^ m1, 1);
	SHA1_R1(m1);
	m2 = rol32(m15 ^ m10 ^ m4 ^ m2, 1);
	SHA1_R1(m2);
	m3 = rol32(m0 ^ m11 ^ m5 ^ m3, 1);
	SHA1_R1(m3);
	m4 = rol32(m1 ^ m12 ^ m6 ^ m4, 1);
	SHA1_R1(m4);
	m5 = rol32(m2 ^ m13 ^ m7 ^ m5, 1);
	SHA1_R1(m5);
	m6 = rol32(m3 ^ m14 ^ m8 ^ m6, 1);
	SHA1_R1(m6);
	m7 = rol32(m4 ^ m15 ^ m9 ^ m7, 1);
	SHA1_R1(m7);
	m8 = rol32(m5 ^ m0 ^ m10 ^ m8, 1);
	SHA1_R2(m8);
	m9 = rol32(m6 ^ m1 ^ m11 ^ m9, 1);
	SHA1_R2(m9);
	m10 = rol32(m7 ^ m2 ^ m12 ^ m10, 1);
	SHA1_R2(m10);
	m11 = rol32(m8 ^ m3 ^ m13 ^ m11, 1);
	SHA1_R2(m11);
	m12 = rol32(m9 ^ m4 ^ m14 ^ m12, 1);
	SHA1_R2(m12);
	m13 = rol32(m10 ^ m5 ^ m15 ^ m13, 1);
	SHA1_R2(m13);
	m14 = rol32(m11 ^ m6 ^ m0 ^ m14, 1);
	SHA1_R2(m14);
	m15 = rol32(m12 ^ m7 ^ m1 ^ m15, 1);
	SHA1_R2(m15);
	m0 = rol32(m13 ^ m8 ^ m2 ^ m0, 1);
	SHA1_R2(m0);
	m1 = rol32(m14 ^ m9 ^ m3 ^ m1, 1);
	SHA1_R2(m1);
	m2 = rol32(m15 ^ m10 ^ m4 ^ m2, 1);
	SHA1_R2(m2);
	m3 = rol32(m0 ^ m11 ^ m5 ^ m3, 1);
	SHA1_R2(m3);
	m4 = rol32(m1 ^ m12 ^ m6 ^ m4, 1);
	SHA1_R2(m4);
	m5 = rol32(m2 ^ m13 ^ m7 ^ m5, 1);
	SHA1_R2(m5);
	m6 = rol32(m3 ^ m14 ^ m8 ^ m6, 1);
	SHA1_R2(m6);
	m7 = rol32(m4 ^ m15 ^ m9 ^ m7, 1);
	SHA1_R2(m7);
	m8 = rol32(m5 ^ m0 ^ m10 ^ m8, 1);
	SHA1_R2(m8);
	m9 = rol32(m6 ^ m1 ^ m11 ^ m9, 1);
	SHA1_R2(m9);
	m10 = rol32(m7 ^ m2 ^ m12 ^ m10, 1);
	SHA1_R2(m10);
	m11 = rol32(m8 ^ m3 ^ m13 ^ m11, 1);
	SHA1_R2(m11);
	m12 = rol32(m9 ^ m4 ^ m14 ^ m12, 1);
	SHA1_R3(m12);
	m13 = rol32(m10 ^ m5 ^ m15 ^ m13, 1);
	SHA1_R3(m13);
	m14 = rol32(m11 ^ m6 ^ m0 ^ m14, 1);
	SHA1_R3(m14);
	m15 = rol32(m12 ^ m7 ^ m1 ^ m15, 1);
	SHA1_R3(m15);
	m0 = rol32(m13 ^ m8 ^ m2 ^ m0, 1);
	SHA1_R3(m0);
	m1 = rol32(m14 ^ m9 ^ m3 ^ m1, 1);
	SHA1_R3(m1);
	m2 = rol32(m15 ^ m10 ^ m4 ^ m2, 1);
	SHA1_R3(m2);
	m3 = rol32(m0 ^ m11 ^ m5 ^ m3, 1);
	SHA1_R3(m3);
	m4 = rol32(m1 ^ m12 ^ m6 ^ m4, 1);
	SHA1_R3(m4);
	m5 = rol32(m2 ^ m13 ^ m7 ^ m5, 1);
	SHA1_R3(m5);
	m6 = rol32(m3 ^ m14 ^ m8 ^ m6, 1);
	SHA1_R3(m6);
	m7 = rol32(m4 ^ m15 ^ m9 ^ m7, 1);
	SHA1_R3(m7);
	m8 = rol32(m5 ^ m0 ^ m10 ^ m8, 1);
	SHA1_R3(m8);
	m9 = rol32(m6 ^ m1 ^ m11 ^ m9, 1);
	SHA1_R3(m9);
	m10 = rol32(m7 ^ m2 ^ m12 ^ m10, 1);
	SHA1_R3(m10);
	m11 = rol32(m8 ^ m3 ^ m13 ^ m11, 1);
	SHA1_R3(m11);
	m12 = rol32(m9 ^ m4 ^ m14 ^ m12, 1);
	SHA1_R3(m12);
	m13 = rol32(m10 ^ m5 ^ m15 ^ m13, 1);
	SHA1_R3(m13);
	m14 = rol32(m11 ^ m6 ^ m0 ^ m14, 1);
	SHA1_R3(m14);
	m15 = rol32(m12 ^ m7 ^ m1 ^ m15, 1);
	SHA1_R3(m15);
#undef SHA1_R3
#undef SHA1_R2
#undef SHA1_R1
#undef SHA1_R0
#undef SHA1_STEP
	c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(struct sha1_ctx *c)
{
	c->h[0] = 0x67452301u;
	c->h[1] = 0xefcdab89u;
	c->h[2] = 0x98badcfeu;
	c->h[3] = 0x10325476u;
	c->h[4] = 0xc3d2e1f0u;
	c->len = 0;
	c->fill = 0;
}

static void sha1_update(struct sha1_ctx *c, const inic_u8 *p, inic_u32 n)
{
	c->len += n;
	while (n) {
		inic_u32 k = 64 - c->fill;

		if (k > n)
			k = n;
		inic_memcpy(c->buf + c->fill, p, k);
		c->fill += k;
		p += k;
		n -= k;
		if (c->fill == 64) {
			sha1_block(c, c->buf);
			c->fill = 0;
		}
	}
}

static void sha1_final(struct sha1_ctx *c, inic_u8 out[20])
{
	inic_u32 hi = c->len >> 29, lo = c->len << 3;
	inic_u8 pad[72];
	inic_u32 padlen, i;

	pad[0] = 0x80;
	padlen = (c->fill < 56) ? (56 - c->fill) : (120 - c->fill);
	inic_memset(pad + 1, 0, padlen - 1);
	pad[padlen + 0] = (inic_u8)(hi >> 24);
	pad[padlen + 1] = (inic_u8)(hi >> 16);
	pad[padlen + 2] = (inic_u8)(hi >> 8);
	pad[padlen + 3] = (inic_u8)hi;
	pad[padlen + 4] = (inic_u8)(lo >> 24);
	pad[padlen + 5] = (inic_u8)(lo >> 16);
	pad[padlen + 6] = (inic_u8)(lo >> 8);
	pad[padlen + 7] = (inic_u8)lo;
	sha1_update(c, pad, padlen + 8);
	for (i = 0; i < 5; i++) {
		out[i * 4] = (inic_u8)(c->h[i] >> 24);
		out[i * 4 + 1] = (inic_u8)(c->h[i] >> 16);
		out[i * 4 + 2] = (inic_u8)(c->h[i] >> 8);
		out[i * 4 + 3] = (inic_u8)c->h[i];
	}
}

void inic_sha1(const inic_u8 *data, inic_u32 len, inic_u8 out[20])
{
	struct sha1_ctx c;

	sha1_init(&c);
	sha1_update(&c, data, len);
	sha1_final(&c, out);
}

void inic_hmac_sha1(const inic_u8 *key, inic_u32 keylen,
		    const inic_u8 *data, inic_u32 len, inic_u8 out[20])
{
	struct sha1_ctx c;
	inic_u8 k[64], pad[64], inner[20];
	inic_u32 i;

	inic_memset(k, 0, sizeof(k));
	if (keylen > 64)
		inic_sha1(key, keylen, k);
	else if (keylen)
		inic_memcpy(k, key, keylen);

	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x36;
	sha1_init(&c);
	sha1_update(&c, pad, 64);
	sha1_update(&c, data, len);
	sha1_final(&c, inner);

	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x5c;
	sha1_init(&c);
	sha1_update(&c, pad, 64);
	sha1_update(&c, inner, 20);
	sha1_final(&c, out);
}

/* HMAC with pre-absorbed ipad/opad states (fast path for PBKDF2). */
static void hmac_seed(const inic_u8 *key, inic_u32 keylen,
		      struct sha1_ctx *inner, struct sha1_ctx *outer)
{
	inic_u8 k[64], pad[64];
	inic_u32 i;

	inic_memset(k, 0, sizeof(k));
	if (keylen > 64)
		inic_sha1(key, keylen, k);
	else if (keylen)
		inic_memcpy(k, key, keylen);
	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x36;
	sha1_init(inner);
	sha1_update(inner, pad, 64);
	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x5c;
	sha1_init(outer);
	sha1_update(outer, pad, 64);
}

static void hmac_seeded(const struct sha1_ctx *inner, const struct sha1_ctx *outer,
			const inic_u8 *data, inic_u32 len, inic_u8 out[20])
{
	struct sha1_ctx c = *inner;
	inic_u8 h[20];

	sha1_update(&c, data, len);
	sha1_final(&c, h);
	c = *outer;
	sha1_update(&c, h, 20);
	sha1_final(&c, out);
}

void inic_pbkdf2_sha1(const inic_u8 *pass, inic_u32 passlen,
		      const inic_u8 *salt, inic_u32 saltlen,
		      inic_u32 iters, inic_u8 out[32])
{
	struct sha1_ctx inner, outer;
	inic_u8 block[20], u[20], tmp[64];
	inic_u32 blk, i, j;

	hmac_seed(pass, passlen, &inner, &outer);
	for (blk = 0; blk < 2; blk++) {
		inic_u32 n = blk + 1;

		/* Salt || INT_32_BE(block index). */
		for (i = 0; i < saltlen && i < sizeof(tmp) - 4; i++)
			tmp[i] = salt[i];
		tmp[i++] = (inic_u8)(n >> 24);
		tmp[i++] = (inic_u8)(n >> 16);
		tmp[i++] = (inic_u8)(n >> 8);
		tmp[i++] = (inic_u8)n;
		hmac_seeded(&inner, &outer, tmp, i, u);
		inic_memcpy(block, u, 20);
		for (j = 1; j < iters; j++) {
			hmac_seeded(&inner, &outer, u, 20, u);
			for (i = 0; i < 20; i++)
				block[i] ^= u[i];
		}
		inic_memcpy(out + blk * 20, block, blk ? 12 : 20);
	}
}

void inic_sha1_prf(const inic_u8 *key, inic_u32 keylen, const char *label,
		   const inic_u8 *data, inic_u32 datalen,
		   inic_u8 *out, inic_u32 outlen)
{
	inic_u8 buf[1100], hash[20];
	inic_u32 llen = 0, pos = 0;
	inic_u8 counter = 0;

	while (label[llen])
		llen++;
	llen++; /* include the NUL, as wpa_supplicant does */

	while (pos < outlen) {
		inic_u32 n = 0, plen = outlen - pos;
		inic_u32 i;

		/* label | data | counter */
		for (i = 0; i < llen && n < sizeof(buf); i++)
			buf[n++] = (inic_u8)label[i];
		if (datalen && datalen <= sizeof(buf) - n - 1) {
			inic_memcpy(buf + n, data, datalen);
			n += datalen;
		}
		buf[n++] = counter;
		inic_hmac_sha1(key, keylen, buf, n, hash);
		if (plen > 20)
			plen = 20;
		inic_memcpy(out + pos, hash, plen);
		pos += plen;
		counter++;
	}
}

/* ---- AES-128 ---------------------------------------------------------- */

static const inic_u8 sbox[256] = {
	0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
	0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
	0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
	0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
	0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
	0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
	0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
	0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
	0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
	0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
	0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
	0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
	0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
	0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
	0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
	0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const inic_u8 rsbox[256] = {
	0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
	0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
	0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
	0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
	0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
	0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
	0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
	0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
	0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
	0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
	0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
	0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
	0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
	0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
	0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
	0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const inic_u8 rcon[11] = {
	0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

static inic_u8 xtime(inic_u8 x)
{
	return (inic_u8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

static inic_u8 gmul(inic_u8 a, inic_u8 b)
{
	inic_u8 r = 0;

	while (b) {
		if (b & 1)
			r ^= a;
		a = xtime(a);
		b >>= 1;
	}
	return r;
}

static void aes_expand(struct inic_aes *a, const inic_u8 key[16])
{
	unsigned int i;
	inic_u8 t[4];

	inic_memcpy(a->rk, key, 16);
	for (i = 4; i < 44; i++) {
		inic_u8 *p = a->rk + i * 4;
		const inic_u8 *q = a->rk + (i - 1) * 4;

		if (i % 4 == 0) {
			t[0] = (inic_u8)(sbox[q[1]] ^ rcon[i / 4]);
			t[1] = sbox[q[2]];
			t[2] = sbox[q[3]];
			t[3] = sbox[q[0]];
		} else {
			inic_memcpy(t, q, 4);
		}
		p[0] = a->rk[(i - 4) * 4] ^ t[0];
		p[1] = a->rk[(i - 4) * 4 + 1] ^ t[1];
		p[2] = a->rk[(i - 4) * 4 + 2] ^ t[2];
		p[3] = a->rk[(i - 4) * 4 + 3] ^ t[3];
	}
}

void inic_aes128_set_enc(struct inic_aes *a, const inic_u8 key[16])
{
	aes_expand(a, key);
}

void inic_aes128_set_dec(struct inic_aes *a, const inic_u8 key[16])
{
	aes_expand(a, key);
}

static void add_round_key(inic_u8 s[16], const inic_u8 *rk)
{
	unsigned int i;

	for (i = 0; i < 16; i++)
		s[i] ^= rk[i];
}

static void sub_shift_rows(inic_u8 s[16])
{
	inic_u8 t[16];
	unsigned int r, c;

	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			t[r + 4 * c] = sbox[s[r + 4 * ((c + r) & 3)]];
	inic_memcpy(s, t, 16);
}

static void inv_sub_shift_rows(inic_u8 s[16])
{
	inic_u8 t[16];
	unsigned int r, c;

	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			t[r + 4 * ((c + r) & 3)] = rsbox[s[r + 4 * c]];
	inic_memcpy(s, t, 16);
}

static void mix_columns(inic_u8 s[16])
{
	unsigned int c;

	for (c = 0; c < 4; c++) {
		inic_u8 *p = s + 4 * c;
		inic_u8 a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];

		p[0] = (inic_u8)(gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3);
		p[1] = (inic_u8)(a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3);
		p[2] = (inic_u8)(a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3));
		p[3] = (inic_u8)(gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2));
	}
}

static void inv_mix_columns(inic_u8 s[16])
{
	unsigned int c;

	for (c = 0; c < 4; c++) {
		inic_u8 *p = s + 4 * c;
		inic_u8 a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];

		p[0] = (inic_u8)(gmul(a0, 14) ^ gmul(a1, 11) ^
				 gmul(a2, 13) ^ gmul(a3, 9));
		p[1] = (inic_u8)(gmul(a0, 9) ^ gmul(a1, 14) ^
				 gmul(a2, 11) ^ gmul(a3, 13));
		p[2] = (inic_u8)(gmul(a0, 13) ^ gmul(a1, 9) ^
				 gmul(a2, 14) ^ gmul(a3, 11));
		p[3] = (inic_u8)(gmul(a0, 11) ^ gmul(a1, 13) ^
				 gmul(a2, 9) ^ gmul(a3, 14));
	}
}

void inic_aes128_encrypt(const struct inic_aes *a, const inic_u8 in[16],
			 inic_u8 out[16])
{
	inic_u8 s[16];
	unsigned int i;

	inic_memcpy(s, in, 16);
	add_round_key(s, a->rk);
	for (i = 1; i < 10; i++) {
		sub_shift_rows(s);
		mix_columns(s);
		add_round_key(s, a->rk + i * 16);
	}
	sub_shift_rows(s);
	add_round_key(s, a->rk + 160);
	inic_memcpy(out, s, 16);
}

void inic_aes128_decrypt(const struct inic_aes *a, const inic_u8 in[16],
			 inic_u8 out[16])
{
	inic_u8 s[16];
	unsigned int i;

	inic_memcpy(s, in, 16);
	add_round_key(s, a->rk + 160);
	for (i = 9; i > 0; i--) {
		inv_sub_shift_rows(s);
		add_round_key(s, a->rk + i * 16);
		inv_mix_columns(s);
	}
	inv_sub_shift_rows(s);
	add_round_key(s, a->rk);
	inic_memcpy(out, s, 16);
}

/* ---- RFC 3394 key wrap/unwrap ----------------------------------------- */

int inic_aes_unwrap(const inic_u8 kek[16], const inic_u8 *in, inic_u32 inlen,
		    inic_u8 *out)
{
	struct inic_aes dec;
	inic_u8 a[8], b[16];
	inic_u32 n, i, t;
	int j;

	if (inlen < 16 || inlen % 8)
		return -1;
	n = inlen / 8 - 1;
	inic_aes128_set_dec(&dec, kek);
	inic_memcpy(a, in, 8);
	inic_memcpy(out, in + 8, n * 8);
	for (j = 5; j >= 0; j--) {
		for (i = n; i > 0; i--) {
			inic_u8 *r = out + (i - 1) * 8;

			inic_memcpy(b, a, 8);
			t = n * j + i;
			b[7] ^= (inic_u8)t;
			b[6] ^= (inic_u8)(t >> 8);
			b[5] ^= (inic_u8)(t >> 16);
			b[4] ^= (inic_u8)(t >>24);
			inic_memcpy(b + 8, r, 8);
			inic_aes128_decrypt(&dec, b, b);
			inic_memcpy(a, b, 8);
			inic_memcpy(r, b + 8, 8);
		}
	}
	for (i = 0; i < 8; i++)
		if (a[i] != 0xa6)
			return -1;
	return 0;
}

int inic_aes_wrap(const inic_u8 kek[16], const inic_u8 *in, inic_u32 inlen,
		  inic_u8 *out)
{
	struct inic_aes enc;
	inic_u8 a[8], b[16];
	inic_u32 n, i, t;
	int j;

	if (inlen < 16 || inlen % 8)
		return -1;
	n = inlen / 8;
	inic_aes128_set_enc(&enc, kek);
	inic_memset(a, 0xa6, 8);
	inic_memcpy(out + 8, in, inlen);
	for (j = 0; j < 6; j++) {
		for (i = 0; i < n; i++) {
			inic_u8 *r = out + (i + 1) * 8;

			inic_memcpy(b, a, 8);
			inic_memcpy(b + 8, r, 8);
			inic_aes128_encrypt(&enc, b, b);
			t = n * j + i + 1;
			inic_memcpy(a, b, 8);
			a[7] ^= (inic_u8)t;
			a[6] ^= (inic_u8)(t >> 8);
			a[5] ^= (inic_u8)(t >> 16);
			a[4] ^= (inic_u8)(t >> 24);
			inic_memcpy(r, b + 8, 8);
		}
	}
	inic_memcpy(out, a, 8);
	return 0;
}

/* ---- CCMP (AES-CCM, M=8, L=2) ----------------------------------------- */

/*
 * AAD for CCMP (as mac80211 ccmp_special_blocks): masked FC, A1, A2, A3,
 * masked sequence control and (for QoS frames) the QoS control field.
 * Its length is hdrlen - 2.
 */
static void ccmp_aad_build(const inic_u8 *hdr, inic_u32 hdrlen, inic_u8 *aad,
			   inic_u32 *aad_len)
{
	inic_u8 fc0 = (inic_u8)(hdr[0] & ~0x70u); /* clear subtype b4..b6 */
	inic_u8 fc1 = (inic_u8)((hdr[1] & ~0x38u) | 0x40u); /* set Protected */
	inic_u32 n = 0;
	inic_u32 i;

	aad[n++] = fc0;
	aad[n++] = fc1;
	for (i = 0; i < 18; i++)
		aad[n++] = hdr[4 + i];
	aad[n++] = (inic_u8)(hdr[22] & 0x0f);
	aad[n++] = 0;
	if (hdrlen > 24) {
		aad[n++] = hdr[24]; /* QoS control low byte (TID) */
		aad[n++] = hdr[25];
	}
	*aad_len = n; /* 22 non-QoS, 24 QoS */
}

/* CCM with M=8 (MIC) and L=2; aad_len <= 30. */
static void ccm_auth_start(const struct inic_aes *aes, const inic_u8 nonce[13],
			   const inic_u8 *aad, inic_u32 aad_len,
			   inic_u32 plain_len, inic_u8 x[16])
{
	inic_u8 b[16], buf[32];

	inic_memset(b, 0, sizeof(b));
	b[0] = (aad_len ? 0x40 : 0) | (3u << 3) | 1u; /* M'=3, L'=1 */
	inic_memcpy(b + 1, nonce, 13);
	b[14] = (inic_u8)(plain_len >> 8);
	b[15] = (inic_u8)plain_len;
	inic_aes128_encrypt(aes, b, x);

	if (!aad_len)
		return;
	inic_memset(buf, 0, sizeof(buf));
	buf[0] = (inic_u8)(aad_len >> 8);
	buf[1] = (inic_u8)aad_len;
	inic_memcpy(buf + 2, aad, aad_len);
	{
		unsigned int i;

		for (i = 0; i < 16; i++)
			buf[i] ^= x[i];
	}
	inic_aes128_encrypt(aes, buf, x);
	if (aad_len > 14) {
		unsigned int i;

		for (i = 0; i < 16; i++)
			buf[16 + i] ^= x[i];
		inic_aes128_encrypt(aes, buf + 16, x);
	}
}

static void ccm_auth(const struct inic_aes *aes, const inic_u8 *data,
		     inic_u32 len, inic_u8 x[16])
{
	inic_u32 i, j;

	for (i = 0; i + 16 <= len; i += 16) {
		for (j = 0; j < 16; j++)
			x[j] ^= data[i + j];
		inic_aes128_encrypt(aes, x, x);
	}
	if (i < len) {
		for (j = 0; i + j < len; j++)
			x[j] ^= data[i + j];
		inic_aes128_encrypt(aes, x, x);
	}
}

static void ccm_ctr(const struct inic_aes *aes, const inic_u8 nonce[13],
		    const inic_u8 *in, inic_u32 len, inic_u8 *out)
{
	inic_u8 a[16], s[16];
	inic_u32 i, j, ctr = 1;

	inic_memset(a, 0, sizeof(a));
	a[0] = 1; /* L'=1 */
	inic_memcpy(a + 1, nonce, 13);

	for (i = 0; i < len; i += 16) {
		inic_u32 n = (len - i > 16) ? 16 : len - i;

		a[14] = (inic_u8)(ctr >> 8);
		a[15] = (inic_u8)ctr;
		inic_aes128_encrypt(aes, a, s);
		for (j = 0; j < n; j++)
			out[i + j] = in[i + j] ^ s[j];
		ctr++;
	}
}

static void ccmp_nonce(const inic_u8 *hdr, const inic_u8 pn[6],
		       inic_u8 nonce[13])
{
	/* Nonce: priority 0 | A2 | PN5..PN0 */
	nonce[0] = 0;
	inic_memcpy(nonce + 1, hdr + 10, 6);
	inic_memcpy(nonce + 7, pn, 6);
}

int inic_ccmp_encrypt(const inic_u8 tk[16], const inic_u8 pn[6],
		      const inic_u8 *hdr, inic_u32 hdrlen, inic_u8 qos_tid,
		      const inic_u8 *in, inic_u32 len, inic_u8 *out)
{
	struct inic_aes aes;
	inic_u8 aad[32], nonce[13], x[16], s0[16], mic[8];
	inic_u32 aad_len, i;

	(void)qos_tid;
	inic_memset(aad, 0, sizeof(aad));
	{
		/* Nonce priority byte includes QoS TID for QoS data. */
		qos_tid = (hdrlen > 24) ? (inic_u8)(hdr[24] & 0x0f) : 0;
	}
	inic_aes128_set_enc(&aes, tk);
	ccmp_nonce(hdr, pn, nonce);
	nonce[0] = qos_tid;
	ccmp_aad_build(hdr, hdrlen, aad, &aad_len);

	ccm_auth_start(&aes, nonce, aad, aad_len, len, x);
	ccm_auth(&aes, in, len, x);

	/* S_0 and MIC = T XOR S_0. */
	{
		inic_u8 a[16];

		inic_memset(a, 0, sizeof(a));
		a[0] = 1;
		inic_memcpy(a + 1, nonce, 13);
		inic_aes128_encrypt(&aes, a, s0);
		for (i = 0; i < 8; i++)
			mic[i] = (inic_u8)(x[i] ^ s0[i]);
	}
	ccm_ctr(&aes, nonce, in, len, out);
	inic_memcpy(out + len, mic, 8);
	return 0;
}

int inic_ccmp_decrypt(const inic_u8 tk[16], const inic_u8 pn[6],
		      const inic_u8 *hdr, inic_u32 hdrlen, inic_u8 qos_tid,
		      const inic_u8 *in, inic_u32 inlen, inic_u8 *out,
		      inic_u32 *outlen)
{
	struct inic_aes aes;
	inic_u8 aad[32], nonce[13], x[16], t[8];
	inic_u32 aad_len, len, i;

	if (inlen < 16) /* at least 8 bytes data + 8 bytes MIC */
		return -1;
	len = inlen - 8;
	inic_aes128_set_enc(&aes, tk);
	ccmp_nonce(hdr, pn, nonce);
	nonce[0] = (hdrlen > 24) ? (inic_u8)(hdr[24] & 0x0f) : qos_tid;
	inic_memset(aad, 0, sizeof(aad));
	ccmp_aad_build(hdr, hdrlen, aad, &aad_len);

	ccm_ctr(&aes, nonce, in, len, out);
	ccm_auth_start(&aes, nonce, aad, aad_len, len, x);
	ccm_auth(&aes, out, len, x);
	{
		inic_u8 a[16], s0[16];

		inic_memset(a, 0, sizeof(a));
		a[0] = 1;
		inic_memcpy(a + 1, nonce, 13);
		inic_aes128_encrypt(&aes, a, s0);
		for (i = 0; i < 8; i++)
			t[i] = (inic_u8)(in[len + i] ^ s0[i]);
	}
	{
		inic_u8 diff = 0;

		for (i = 0; i < 8; i++)
			diff |= (inic_u8)(x[i] ^ t[i]);
		if (diff)
			return -1;
	}
	*outlen = len;
	return 0;
}
