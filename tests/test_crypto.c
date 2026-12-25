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

	/*
	 * QoS and 4-address AAD rules, matching mac80211 ccmp_gcmp_aad.
	 * Vectors generated with pycryptodome using the mac80211 masks:
	 * QC masked to TID, QC high byte zero, Order bit cleared for QoS Data,
	 * A4 included in AAD, TID read from QC at offset 30 with A4.
	 */
	{
		unsigned char hdr[32], pn[6], enc[96], dec[96];
		unsigned char tk[16];
		unsigned int n;
		const unsigned char aa[6] = { 2, 0, 0, 0, 0, 1 };
		const unsigned char sa[6] = { 0, 0x11, 0x22, 0x33, 0x44, 0x55 };
		const unsigned char a4[6] = { 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb };
		const unsigned char plain[25] =
			"\xaa\xaa\x03\x00\x00\x00\x08\x00qos-ccmp-frame!!";

		puthex(tk, "000102030405060708090a0b0c0d0e0f");
		puthex(pn, "000000000001");

		/* QoS Data FromDS, QC No-Ack 0x0025, Retry+PM set. */
		memset(hdr, 0, sizeof(hdr));
		hdr[0] = 0x88;
		hdr[1] = 0x02 | 0x08 | 0x10;
		memcpy(hdr + 4, aa, 6);
		memcpy(hdr + 10, sa, 6);
		memcpy(hdr + 16, aa, 6);
		hdr[22] = 0x35;
		hdr[24] = 0x25;
		if (inic_ccmp_encrypt(tk, pn, hdr, 26, 0, plain, 24, enc) != 0)
			return 30;
		if (!hexeq(enc, "04e217e95f99b7020287becddc3fcf81"
				"05fa2e81ce911061a8b382f8a94c5bc3", 32))
			return 31;

		/* QoS Data, QC 0x0005, Order bit set with HT control. */
		memset(hdr, 0, sizeof(hdr));
		hdr[0] = 0x88;
		hdr[1] = 0x02 | 0x80;
		memcpy(hdr + 4, aa, 6);
		memcpy(hdr + 10, sa, 6);
		memcpy(hdr + 16, aa, 6);
		hdr[24] = 0x05;
		hdr[26] = 0xde; hdr[27] = 0xad; hdr[28] = 0xbe; hdr[29] = 0xef;
		if (inic_ccmp_encrypt(tk, pn, hdr, 30, 0, plain, 24, enc) != 0)
			return 32;
		if (!hexeq(enc, "04e217e95f99b7020287becddc3fcf81"
				"05fa2e81ce9110614805ec1f9f27c572", 32))
			return 33;

		/* QoS Data 4-address: A4 in AAD, QC at 30 = 0x0167. */
		memset(hdr, 0, sizeof(hdr));
		hdr[0] = 0x88;
		hdr[1] = 0x03;
		memcpy(hdr + 4, aa, 6);
		memcpy(hdr + 10, sa, 6);
		memcpy(hdr + 16, aa, 6);
		memcpy(hdr + 24, a4, 6);
		hdr[30] = 0x67;
		hdr[31] = 0x01;
		if (inic_ccmp_encrypt(tk, pn, hdr, 32, 0, plain, 24, enc) != 0)
			return 34;
		if (!hexeq(enc, "31093895c116979bcae141f99f6756ce"
				"a73ebc75320fceb08c15df6aaf3fc28c", 32))
			return 35;
		if (inic_ccmp_decrypt(tk, pn, hdr, 32, 0, enc, 32, dec,
				      &n) != 0 || n != 24 ||
		    memcmp(dec, plain, 24) != 0)
			return 36;

		/* Non-QoS 4-address: A4 in AAD, no QC, TID 0. */
		memset(hdr, 0, sizeof(hdr));
		hdr[0] = 0x08;
		hdr[1] = 0x03;
		memcpy(hdr + 4, aa, 6);
		memcpy(hdr + 10, sa, 6);
		memcpy(hdr + 16, aa, 6);
		memcpy(hdr + 24, a4, 6);
		if (inic_ccmp_encrypt(tk, pn, hdr, 30, 0, plain, 24, enc) != 0)
			return 37;
		if (!hexeq(enc, "f9376d0e637a2aa397c0089c5e964aac"
				"9bd007cd860c35fd2825888e9e3d541a", 32))
			return 38;
		if (inic_ccmp_decrypt(tk, pn, hdr, 30, 0, enc, 32, dec,
				      &n) != 0 || n != 24 ||
		    memcmp(dec, plain, 24) != 0)
			return 39;
	}

	/* AES-128-CMAC (RFC 4493 examples). */
	{
		static const unsigned char cmac_in[64] = {
			0x6b,0xc1,0xbe,0xe2,0x2e,0x40,0x9f,0x96,
			0xe9,0x3d,0x7e,0x11,0x73,0x93,0x17,0x2a,
			0xae,0x2d,0x8a,0x57,0x1e,0x03,0xac,0x9c,
			0x9e,0xb7,0x6f,0xac,0x45,0xaf,0x8e,0x51,
			0x30,0xc8,0x1c,0x46,0xa3,0x5c,0xe4,0x11,
			0xe5,0xfb,0xc1,0x19,0x1a,0x0a,0x52,0xef,
			0xf6,0x9f,0x24,0x45,0xdf,0x4f,0x9b,0x17,
			0xad,0x2b,0x41,0x7b,0xe6,0x6c,0x37,0x10
		};

		puthex(in, "2b7e151628aed2a6abf7158809cf4f3c");
		inic_aes_cmac(in, cmac_in, 0, out);
		if (!hexeq(out, "bb1d6929e95937287fa37d129b756746", 16))
			return 50;
		inic_aes_cmac(in, cmac_in, 16, out);
		if (!hexeq(out, "070a16b46b4d4144f79bdd9dd04a287c", 16))
			return 51;
		inic_aes_cmac(in, cmac_in, 40, out);
		if (!hexeq(out, "dfa66747de9ae63030ca32611497c827", 16))
			return 52;
		inic_aes_cmac(in, cmac_in, 64, out);
		if (!hexeq(out, "51f0bebf7e3b9d92fc49741779363cfe", 16))
			return 53;
	}

	/* SHA-256 and HMAC-SHA256 (FIPS 180-4, RFC 4231 case 2). */
	inic_sha256((const unsigned char *)"abc", 3, out);
	if (!hexeq(out, "ba7816bf8f01cfea414140de5dae2223"
			"b00361a396177a9cb410ff61f20015ad", 32))
		return 15;
	inic_hmac_sha256((const unsigned char *)"Jefe", 4,
			 (const unsigned char *)"what do ya want for nothing?",
			 28, out);
	if (!hexeq(out, "5bdcc146bf60754e6a042426089575c7"
			"5a003f089d2739839dec58b964ec3843", 32))
		return 16;

	/* SHA-256 KDF and SAE group 19 against a Python reference. */
	{
		struct inic_sae sae;
		unsigned char rnd[96], psc[32], px[32], py[32];
		unsigned char conf[32], sc_conf[34];

		memset(rnd, 0x11, 32);
		memset(rnd + 32, 0x22, 32);
		memset(rnd + 64, 0, 32);
		if (inic_sae_start(&sae, (const unsigned char *)"\x02\xaa\xaa\xaa\xaa\x01",
				   (const unsigned char *)"\x00\x11\x22\x33\x44\x55",
				   (const unsigned char *)"testpass1", 9,
				   rnd, sizeof(rnd)) != 0)
			return 17;
		if (!hexeq(sae.pwe_x, "6de64e2fea2026ded6a48a43f18d735b"
				    "77f21a75b77ae8d73f479a7309c7f517", 32))
			return 18;
		if (!hexeq(sae.pwe_y, "e93384b3135897782846ba036589fa62"
				    "e8cd7537f560e48183556e987322a5e3", 32))
			return 19;
		if (!hexeq(sae.own_scalar, "33333333333333333333333333333333"
				       "33333333333333333333333333333333", 32))
			return 20;
		if (!hexeq(sae.own_x, "46699a311dfd218495a46801260bfd0a"
				 "04271e093c5ffa2eb70bec8d1d29dc76", 32))
			return 21;
		if (!hexeq(sae.own_y, "52ea9a98493c1f650532789181c13928"
				 "b7bda242fcad1e5657128aa6b03da8ea", 32))
			return 22;
		puthex(psc, "77777777777777777777777777777777"
			    "77777777777777777777777777777777");
		puthex(px, "b3fe397e37ac3a90cadfb089b4eabd3b"
			   "7873da505525c78c54032d2c97fcc625");
		puthex(py, "b813cbc786ccec6cd28002800dc21160"
			   "684dbe04323dc953aa7e4b39e776f0e6");
		if (inic_sae_derive(&sae, psc, px, py) != 0)
			return 23;
		if (!hexeq(sae.kck, "00c67c82afc41e59408f88e827c6ffd2"
				  "905434e9de8ba08bf5b7a69e1f43a599", 32))
			return 24;
		if (!hexeq(sae.pmk, "7963b767f8bdef2d7a55151f96c587b2"
				  "15d9277cd8e439c8e14a3f87b72d5924", 32))
			return 25;
		inic_sae_confirm(&sae, conf);
		if (!hexeq(conf, "96288a58a774a861ed16d7ff2f1bd90f"
				  "c7d4d268f186faa8fa83e9f08f677ebf", 32))
			return 26;
		puthex(sc_conf + 2, "e021a2b4aa25b799bfaa3860c6307a0b"
				   "9615eff86654175f0a9783ad473e129b");
		sc_conf[0] = 2; sc_conf[1] = 0;
		if (inic_sae_check_confirm(&sae, sc_conf, 34) != 0)
			return 27;
		sc_conf[2] ^= 1;
		if (inic_sae_check_confirm(&sae, sc_conf, 34) == 0)
			return 28;
		/* SAE PMK -> PTK with the SHA-256 KDF. */
		{
			unsigned char data[76], ptk[48];
			const unsigned char apm[6] = { 0, 0x11, 0x22, 0x33, 0x44, 0x55 };
			const unsigned char stam[6] = { 2, 0xaa, 0xaa, 0xaa, 0xaa, 0x01 };
			unsigned int i;

			memcpy(data, apm, 6);
			memcpy(data + 6, stam, 6);
			for (i = 0; i < 32; i++) {
				data[12 + i] = (unsigned char)i;
				data[44 + i] = (unsigned char)(32 + i);
			}
			inic_sha256_prf(sae.pmk, 32, "Pairwise key expansion",
					data, 76, ptk, 48);
			if (!hexeq(ptk, "389e9e032a62f5015d8efc52c9c65cf0"
					  "6a980cfc87edb125bd4ea888956c8ec4"
					  "cff37ce63126a25b4e431463b2013c8d", 48))
				return 29;
		}
	}

	printf("test_crypto: ok\n");
	return 0;
}
