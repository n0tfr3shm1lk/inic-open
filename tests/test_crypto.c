/* SPDX-License-Identifier: GPL-2.0 */
/* Host test for the WPA2 crypto helpers (firmware/src/crypto.c). */
#include <stdio.h>
#include <string.h>
#include "crypto.h"

static int hexeq(const unsigned char *a, const char *hex, unsigned int n)
{
	unsigned int i;

	for (i = 0; i < n; i++) {
		unsigned int hi = hex[i * 2], lo = hex[i * 2 + 1];

		hi = (hi <= '9') ? hi - '0' : (hi | 32) - 'a' + 10;
		lo = (lo <= '9') ? lo - '0' : (lo | 32) - 'a' + 10;
		if (a[i] != (unsigned char)((hi << 4) | lo))
			return 0;
	}
	return hex[n * 2] == 0;
}

static void puthex(unsigned char *b, const char *hex)
{
	unsigned int i, n = (unsigned int)strlen(hex) / 2;

	for (i = 0; i < n; i++) {
		unsigned int hi = hex[i * 2], lo = hex[i * 2 + 1];

		hi = (hi <= '9') ? hi - '0' : (hi | 32) - 'a' + 10;
		lo = (lo <= '9') ? lo - '0' : (lo | 32) - 'a' + 10;
		b[i] = (unsigned char)((hi << 4) | lo);
	}
}

int main(void)
{
	unsigned char out[120], in[120], buf[120];
	struct inic_aes aes;

	/* SHA-1("abc") FIPS 180-4. */
	inic_sha1((const unsigned char *)"abc", 3, out);
	if (!hexeq(out, "a9993e364706816aba3e25717850c26c9cd0d89d", 20))
		return 1;

	/* HMAC-SHA1 RFC 2202 case 2. */
	inic_hmac_sha1((const unsigned char *)"Jefe", 4,
		       (const unsigned char *)"what do ya want for nothing?",
		       28, out);
	if (!hexeq(out, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79", 20))
		return 2;

	/* PBKDF2-HMAC-SHA1 passphrase "password", SSID "IEEE" (WPA2). */
	inic_pbkdf2_sha1((const unsigned char *)"password", 8,
			 (const unsigned char *)"IEEE", 4, 4096, out);
	if (!hexeq(out, "f42c6fc52df0ebef9ebb4b90b38a5f90"
			"2e83fe1b135a70e23aed762e9710a12e", 32))
		return 3;

	/* PRF-384 against a Python reference. */
	{
		unsigned char data[76];
		const unsigned char aa[6] = { 2, 0, 0, 0, 0, 1 };
		const unsigned char sa[6] = { 0, 0x11, 0x22, 0x33, 0x44, 0x55 };
		unsigned int i;

		for (i = 0; i < 32; i++) {
			data[12 + i] = (unsigned char)i;
			data[44 + i] = (unsigned char)(32 + i);
		}
		/* Min(AA,SA) || Max(AA,SA): SA sorts before AA here. */
		memcpy(data, sa, 6);
		memcpy(data + 6, aa, 6);
		inic_pbkdf2_sha1((const unsigned char *)"password", 8,
				 (const unsigned char *)"IEEE", 4, 4096, in);
		inic_sha1_prf(in, 32, "Pairwise key expansion", data, 76,
			      out, 48);
		if (!hexeq(out, "71f0e7cd4de5afa1d16aab4dd929a42e"
				"91c214d9908c7a8feb84ce1bedc6fc0c"
				"7d776e7068433976b28a2d240b7c1f2f", 48))
			return 4;
	}

	/* AES-128 FIPS 197 vector. */
	puthex(in, "000102030405060708090a0b0c0d0e0f");
	puthex(buf, "00112233445566778899aabbccddeeff");
	inic_aes128_set_enc(&aes, in);
	inic_aes128_encrypt(&aes, buf, out);
	if (!hexeq(out, "69c4e0d86a7b0430d8cdb78070b4c55a", 16))
		return 5;
	inic_aes128_set_dec(&aes, in);
	inic_aes128_decrypt(&aes, out, out);
	if (memcmp(out, buf, 16) != 0)
		return 6;

	/* RFC 3394 wrap/unwrap. */
	{
		unsigned char key[16], wrap[24], un[16], kek[16];

		for (int i = 0; i < 16; i++) {
			key[i] = (unsigned char)(i * 0x11); /* 001122..ff */
			kek[i] = (unsigned char)i; /* 000102..0f */
		}
		if (inic_aes_wrap(kek, key, 16, wrap) != 0)
			return 7;
		if (!hexeq(wrap, "1fa68b0a8112b447aef34bd8fb5a7b82"
				"9d3e862371d2cfe5", 24))
			return 8;
		if (inic_aes_unwrap(kek, wrap, 24, un) != 0 ||
		    memcmp(un, key, 16) != 0)
			return 9;
		wrap[0] ^= 1;
		if (inic_aes_unwrap(kek, wrap, 24, un) == 0)
			return 10;
	}

	/* CCMP vector from an independent implementation (pycryptodome). */
	{
		unsigned char hdr[24], pn[6], plain[24], enc[80];
		unsigned int n;
		const unsigned char aa[6] = { 2, 0, 0, 0, 0, 1 };
		const unsigned char sa[6] = { 0, 0x11, 0x22, 0x33, 0x44, 0x55 };
		unsigned char tk[16], dec[80];

		puthex(tk, "000102030405060708090a0b0c0d0e0f");
		puthex(pn, "000000000001");
		memset(hdr, 0, sizeof(hdr));
		hdr[0] = 0x08;
		hdr[1] = 0x01; /* ToDS */
		memcpy(hdr + 4, aa, 6);
		memcpy(hdr + 10, sa, 6);
		memcpy(hdr + 16, aa, 6);
		memcpy(plain, "\xaa\xaa\x03\x00\x00\x00\x08\x00"
		       "hello-ccmp-world", 24);
		if (inic_ccmp_encrypt(tk, pn, hdr, 24, 0, plain, 24, enc) != 0)
			return 11;
		if (!hexeq(enc, "f9376d0e637a2aa38eca17dd52d844bf"
				"dbc658db841b78b870f999038df007ca", 32))
			return 12;
		if (inic_ccmp_decrypt(tk, pn, hdr, 24, 0, enc, 32, dec,
				      &n) != 0 || n != 24 ||
		    memcmp(dec, plain, 24) != 0)
			return 13;
		enc[0] ^= 0x80;
		if (inic_ccmp_decrypt(tk, pn, hdr, 24, 0, enc, 32, dec,
				      &n) == 0)
			return 14;
	}

	printf("test_crypto: ok\n");
	return 0;
}
