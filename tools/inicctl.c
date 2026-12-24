// SPDX-License-Identifier: GPL-2.0
/* Small debug client for /dev/inic_dbg. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "inic_proto.h"

static const char *msg_name(unsigned int type)
{
	switch (type) {
	case INIC_MSG_HELLO: return "HELLO";
	case INIC_MSG_PING: return "PING";
	case INIC_MSG_PONG: return "PONG";
	case INIC_MSG_LOG: return "LOG";
	case INIC_MSG_MEM_READ: return "MEM_READ";
	case INIC_MSG_MEM_WRITE: return "MEM_WRITE";
	case INIC_MSG_IMG_START: return "IMG_START";
	case INIC_MSG_IMG_DATA: return "IMG_DATA";
	case INIC_MSG_IMG_END: return "IMG_END";
	case INIC_MSG_WIFI_INFO: return "WIFI_INFO";
	case INIC_MSG_WIFI_INIT: return "WIFI_INIT";
	case INIC_MSG_WIFI_CHANNEL: return "WIFI_CHANNEL";
	case INIC_MSG_WIFI_TX: return "WIFI_TX";
	case INIC_MSG_WIFI_RX: return "WIFI_RX";
	case INIC_MSG_EEPROM: return "EEPROM";
	case INIC_MSG_FW53: return "FW53";
	case INIC_MSG_STA_START: return "STA_START";
	case INIC_MSG_STA_STOP: return "STA_STOP";
	case INIC_MSG_STA_STATUS: return "STA_STATUS";
	case INIC_MSG_STA_DATA: return "STA_DATA";
	default: return "?";
	}
}

static int last_rx_empty;
static unsigned int want_type;

/* "radio0" / "radio1" argument; returns INIC_AP_RADIO_AUTO when not given. */
static unsigned int ap_radio_arg(const char *s, int *given)
{
	if (strcmp(s, "radio0") == 0) {
		*given = 1;
		return INIC_AP_RADIO0;
	}
	if (strcmp(s, "radio1") == 0) {
		*given = 1;
		return INIC_AP_RADIO1;
	}
	*given = 0;
	return INIC_AP_RADIO_AUTO;
}

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int read_frame(int fd, int timeout_ms)
{
	unsigned char frame[2048];
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	int n;
	unsigned int magic, type, flags, seq, len, crc;
	const unsigned char *pay = frame + sizeof(struct inic_frame_hdr);
	long long deadline = now_ms() + timeout_ms;

	for (;;) {
		int left = (int)(deadline - now_ms());
		if (left <= 0) {
			fprintf(stderr, "timeout\n");
			return 1;
		}
		n = poll(&pfd, 1, left);
		if (n <= 0) {
			if (n == 0)
				fprintf(stderr, "timeout\n");
			else
				perror("poll");
			return 1;
		}
		n = (int)read(fd, frame, sizeof(frame));
		if (n < 0) {
			perror("read");
			return 1;
		}
		if (n < (int)sizeof(struct inic_frame_hdr)) {
			fprintf(stderr, "short frame (%d bytes)\n", n);
			return 1;
		}
		magic = inic_get_le32(frame + 0);
		type = frame[5];
		flags = inic_get_le16(frame + 6);
		seq = inic_get_le32(frame + 8);
		len = inic_get_le32(frame + 12);
		crc = inic_get_le32(frame + 16);

		if (magic != INIC_FRAME_MAGIC || frame[4] != INIC_PROTO_VERSION ||
		    len != (unsigned int)n - sizeof(struct inic_frame_hdr) ||
		    inic_crc32(pay, len) != crc) {
			fprintf(stderr, "bad frame\n");
			return 1;
		}
		if (want_type && type != want_type)
			continue;
		break;
	}

	if (type == INIC_MSG_WIFI_RX &&
	    len == sizeof(struct inic_wifi_rx_rsp) &&
	    inic_get_le32(pay) != 0) {
		last_rx_empty = 1;
		return 0;
	}

	printf("%s flags=0x%04x seq=%u len=%u\n",
	       msg_name(type), flags, seq, len);
	if (type == INIC_MSG_HELLO && len >= sizeof(struct inic_hello)) {
		char name[17];
		memcpy(name, pay, 16);
		name[16] = 0;
		printf("  name: %s\n", name);
		printf("  proto_version: %u\n", inic_get_le32(pay + 16));
		printf("  features: 0x%08x\n", inic_get_le32(pay + 20));
	} else if (type == INIC_MSG_MEM_READ && len > 0) {
		for (unsigned int i = 0; i < len; i += 16) {
			printf("  %04x:", i);
			for (unsigned int j = i; j < len && j < i + 16; j++)
				printf(" %02x", pay[j]);
			putchar('\n');
		}
	} else if ((type == INIC_MSG_WIFI_INFO || type == INIC_MSG_WIFI_INIT) &&
		   len >= sizeof(struct inic_wifi_info)) {
		printf("  chipset: 0x%04x\n", inic_get_le32(pay + 0));
		printf("  revision: 0x%04x\n", inic_get_le32(pay + 4));
		printf("  mac_csr0: 0x%08x\n", inic_get_le32(pay + 8));
		printf("  mac_sys_ctrl: 0x%08x\n", inic_get_le32(pay + 12));
		printf("  mac: %02x:%02x:%02x:%02x:%02x:%02x\n",
		       pay[16], pay[17], pay[18], pay[19], pay[20], pay[21]);
		printf("  eeprom_loaded: %u\n", inic_get_le32(pay + 24));
		printf("  bbp_version: 0x%02x\n", inic_get_le32(pay + 28));
		printf("  rf_type: 0x%04x\n", inic_get_le32(pay + 32));
		printf("  rfcsr0: 0x%02x\n", inic_get_le32(pay + 36));
		printf("  rfcsr1: 0x%02x\n", inic_get_le32(pay + 40));
		printf("  init_status: %d\n", (int)inic_get_le32(pay + 44));
		printf("  mac_status: 0x%08x\n", inic_get_le32(pay + 48));
		printf("  channel: %u\n", inic_get_le32(pay + 52));
		printf("  rfcsr8: 0x%02x\n", inic_get_le32(pay + 56));
		printf("  rfcsr9: 0x%02x\n", inic_get_le32(pay + 60));
		printf("  bbp66: 0x%02x\n", inic_get_le32(pay + 64));
	} else if (type == INIC_MSG_WIFI_TX &&
		   len >= sizeof(struct inic_wifi_tx_rsp)) {
		printf("  status: %d\n", (int)inic_get_le32(pay + 0));
		printf("  dtx: %u\n", inic_get_le32(pay + 4));
		printf("  tx_fifo: 0x%08x\n", inic_get_le32(pay + 8));
	} else if (type == INIC_MSG_WIFI_RX &&
		   len >= sizeof(struct inic_wifi_rx_rsp)) {
		unsigned int flen = inic_get_le32(pay + 4);
		const unsigned char *f = pay + sizeof(struct inic_wifi_rx_rsp);

		printf("  status: %d\n", (int)inic_get_le32(pay + 0));
		printf("  len: %u\n", flen);
		printf("  rxwi: %08x %08x %08x %08x %08x\n",
		       inic_get_le32(pay + 8), inic_get_le32(pay + 12),
		       inic_get_le32(pay + 16), inic_get_le32(pay + 20),
		       inic_get_le32(pay + 24));
		if (!inic_get_le32(pay + 0)) {
			for (unsigned int i = 0; i < flen && i < len - sizeof(struct inic_wifi_rx_rsp); i++) {
				if ((i & 15) == 0)
					printf("  %04x:", i);
				printf(" %02x", f[i]);
				if ((i & 15) == 15 || i + 1 == flen)
					putchar('\n');
			}
		}
	} else if (type == INIC_MSG_WIFI_CHANNEL &&
		   len >= sizeof(struct inic_wifi_channel_rsp)) {
		printf("  status: %d\n", (int)inic_get_le32(pay + 0));
		printf("  channel: %u\n", inic_get_le32(pay + 4));
		printf("  rfcsr8: 0x%02x\n", inic_get_le32(pay + 8));
		printf("  rfcsr9: 0x%02x\n", inic_get_le32(pay + 12));
		printf("  rfcsr1: 0x%02x\n", inic_get_le32(pay + 16));
		printf("  bbp66: 0x%02x\n", inic_get_le32(pay + 20));
		printf("  rfcsr3: 0x%02x  rfcsr6: 0x%02x  rfcsr17: 0x%02x  rfcsr33: 0x%02x  rfcsr36: 0x%02x  rfcsr57: 0x%02x\n",
		       inic_get_le32(pay + 24), inic_get_le32(pay + 28),
		       inic_get_le32(pay + 32), inic_get_le32(pay + 36),
		       inic_get_le32(pay + 40), inic_get_le32(pay + 44));
		printf("  bbp3: 0x%02x  bbp4: 0x%02x  bbp49: 0x%02x  bbp70: 0x%02x  bbp105: 0x%02x\n",
		       inic_get_le32(pay + 48), inic_get_le32(pay + 52),
		       inic_get_le32(pay + 56), inic_get_le32(pay + 60),
		       inic_get_le32(pay + 64));
		printf("  tx_band_cfg: 0x%08x  tx_pin_cfg: 0x%08x  mac_sys_ctrl: 0x%08x\n",
		       inic_get_le32(pay + 68), inic_get_le32(pay + 72),
		       inic_get_le32(pay + 76));
	} else if (type == INIC_MSG_AP_START &&
		   len >= sizeof(struct inic_ap_start_rsp)) {
		printf("  status: %d\n", (int)inic_get_le32(pay + 0));
		printf("  channel: %u\n", inic_get_le32(pay + 4));
		printf("  bssid: %02x:%02x:%02x:%02x:%02x:%02x\n", pay[8],
		       pay[9], pay[10], pay[11], pay[12], pay[13]);
		printf("  beacon_int: %u TU\n", inic_get_le32(pay + 16));
	} else if (type == INIC_MSG_AP_STATUS &&
		   len >= sizeof(struct inic_ap_status_hdr)) {
		unsigned int nsta = inic_get_le32(pay + 20);
		const unsigned char *st = pay + sizeof(struct inic_ap_status_hdr);

		printf("  running: %u\n", inic_get_le32(pay + 0));
		printf("  channel: %u\n", inic_get_le32(pay + 4));
		printf("  bssid: %02x:%02x:%02x:%02x:%02x:%02x\n", pay[8],
		       pay[9], pay[10], pay[11], pay[12], pay[13]);
		printf("  beacon_int: %u TU\n", inic_get_le32(pay + 16));
		printf("  rx_mgmt: %u  rx_data: %u  tx_data: %u  dropped: %u\n",
		       inic_get_le32(pay + 24), inic_get_le32(pay + 28),
		       inic_get_le32(pay + 32), inic_get_le32(pay + 36));
		printf("  wpa: %u  eapol_tx: %u  eapol_rx: %u\n",
		       inic_get_le32(pay + 40), inic_get_le32(pay + 44),
		       inic_get_le32(pay + 48));
		printf("  stations: %u\n", nsta);
		for (unsigned int i = 0; i < nsta &&
		     (i + 1) * sizeof(struct inic_ap_sta_info) <=
		     len - sizeof(struct inic_ap_status_hdr); i++, st += sizeof(struct inic_ap_sta_info))
			printf("    %02x:%02x:%02x:%02x:%02x:%02x aid=%u %s rx=%u tx=%u\n",
			       st[0], st[1], st[2], st[3], st[4], st[5],
			       st[6] | (st[7] << 8),
			       inic_get_le32(st + 8) == INIC_AP_STA_ASSOC ? "assoc" : "auth",
			       inic_get_le32(st + 12), inic_get_le32(st + 16));
	} else if (type == INIC_MSG_AP_DATA && len == 4) {
		printf("  status: %d\n", (int)inic_get_le32(pay));
	} else if (type == INIC_MSG_AP_DATA && len >= 18) {
		const unsigned char *eth = pay + 4;

		printf("  radio %u eth %02x:%02x:%02x:%02x:%02x:%02x <- %02x:%02x:%02x:%02x:%02x:%02x type 0x%04x, %u bytes\n",
		       inic_get_le32(pay),
		       eth[0], eth[1], eth[2], eth[3], eth[4], eth[5], eth[6],
		       eth[7], eth[8], eth[9], eth[10], eth[11],
		       (eth[12] << 8) | eth[13], len - 4);
	} else if (type == INIC_MSG_STA_START &&
		   len >= sizeof(struct inic_sta_start_rsp)) {
		printf("  status: %d\n", (int)inic_get_le32(pay + 0));
		printf("  channel: %u\n", inic_get_le32(pay + 4));
		printf("  bssid: %02x:%02x:%02x:%02x:%02x:%02x\n", pay[8],
		       pay[9], pay[10], pay[11], pay[12], pay[13]);
	} else if (type == INIC_MSG_STA_STATUS &&
		   len >= sizeof(struct inic_sta_status_hdr)) {
		unsigned int st = inic_get_le32(pay + 16);
		const char *name = st == INIC_STA_STATE_SCAN ? "scan" :
			st == INIC_STA_STATE_AUTH ? "auth" :
			st == INIC_STA_STATE_ASSOC ? "assoc" :
			st == INIC_STA_STATE_CONNECTED ? "connected" :
			st == INIC_STA_STATE_WPA ? "wpa" : "idle";
		unsigned int ws = inic_get_le32(pay + 40);
		const char *wname = ws == INIC_STA_WPA_WAIT_M1 ? "wait-m1" :
			ws == INIC_STA_WPA_WAIT_M3 ? "wait-m3" :
			ws == INIC_STA_WPA_READY ? "ready" : "off";

		printf("  running: %u\n", inic_get_le32(pay + 0));
		printf("  channel: %u\n", inic_get_le32(pay + 4));
		printf("  bssid: %02x:%02x:%02x:%02x:%02x:%02x\n", pay[8],
		       pay[9], pay[10], pay[11], pay[12], pay[13]);
		printf("  state: %s (%u)\n", name, st);
		printf("  rx_mgmt: %u  rx_data: %u  tx_data: %u  dropped: %u\n",
		       inic_get_le32(pay + 20), inic_get_le32(pay + 24),
		       inic_get_le32(pay + 28), inic_get_le32(pay + 32));
		printf("  wpa: %u (%s)  eapol_tx: %u  eapol_rx: %u\n",
		       inic_get_le32(pay + 36), wname, inic_get_le32(pay + 44),
		       inic_get_le32(pay + 48));
		printf("  last_status: %u  last_reason: 0x%08x\n",
		       inic_get_le32(pay + 52), inic_get_le32(pay + 56));
		printf("  dhcp: state %u  ip %u.%u.%u.%u  mask %u.%u.%u.%u\n",
		       inic_get_le32(pay + 60), pay[64], pay[65], pay[66],
		       pay[67], pay[68], pay[69], pay[70], pay[71]);
		printf("        gw %u.%u.%u.%u  dns %u.%u.%u.%u  tx %u  rx %u  lease %u\n",
		       pay[72], pay[73], pay[74], pay[75], pay[76], pay[77],
		       pay[78], pay[79], inic_get_le32(pay + 80),
		       inic_get_le32(pay + 84), inic_get_le32(pay + 88));
	} else if (type == INIC_MSG_STA_DATA && len == 4) {
		printf("  status: %d\n", (int)inic_get_le32(pay));
	} else if (type == INIC_MSG_STA_DATA && len >= 18) {
		const unsigned char *eth = pay + 4;

		printf("  radio %u eth %02x:%02x:%02x:%02x:%02x:%02x <- %02x:%02x:%02x:%02x:%02x:%02x type 0x%04x, %u bytes\n",
		       inic_get_le32(pay),
		       eth[0], eth[1], eth[2], eth[3], eth[4], eth[5], eth[6],
		       eth[7], eth[8], eth[9], eth[10], eth[11],
		       (eth[12] << 8) | eth[13], len - 4);
	} else if (len > 0) {
		printf("  ");
		for (unsigned int i = 0; i < len; i++) {
			unsigned char c = pay[i];
			if (c >= 32 && c < 127)
				putchar(c);
			else
				printf("\\x%02x", c);
		}
		putchar('\n');
	}
	return 0;
}

int main(int argc, char **argv)
{
	const char *dev = "/dev/inic_dbg";
	const char *cmd;
	unsigned char buf[INIC_MAX_PAYLOAD + 1];
	size_t len;
	int fd;

	if (argc < 2) {
		fprintf(stderr,
							"usage: %s ping [text] | hello | wifi [radio] | wifi-init [radio] | channel <n> [radio] [ht40|ht40-] | eeprom2 <file> | tx <hex> [rate] [flags] | rx [tries] | ap-start <ch> <ssid> [hidden] [wpa3] [ht40|ht40-] [tu] [radio0|radio1] [pass <passphrase>] [rekey <sec>] | ap-stop [radio0|radio1] | ap-status [radio0|radio1] | ap-data [radio0|radio1] <hex_eth> | sta-start <ch> <ssid> [radio0|radio1] [passphrase] | sta-stop [radio0|radio1] | sta-status [radio0|radio1] | sta-data [radio0|radio1] <hex_eth> | rd <addr> [len] | wr <addr> <hex> | listen [count]\n",
			argv[0]);
		return 2;
	}
	cmd = argv[1];
	fd = open(dev, O_RDWR);
	if (fd < 0) {
		perror(dev);
		return 1;
	}

	if (strcmp(cmd, "hello") == 0) {
		int rc;

		buf[0] = INIC_MSG_HELLO;
		if (write(fd, buf, 1) != 1) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_HELLO;
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "rd") == 0) {
		unsigned long addr, count;
		int rc;

		if (argc < 3) {
			fprintf(stderr, "usage: %s rd <addr> [len]\n", argv[0]);
			close(fd);
			return 2;
		}
		addr = strtoul(argv[2], NULL, 0);
		count = argc >= 4 ? strtoul(argv[3], NULL, 0) : 16;
		if (count == 0 || count > INIC_MAX_PAYLOAD) {
			fprintf(stderr, "bad length\n");
			close(fd);
			return 2;
		}
		buf[0] = INIC_MSG_MEM_READ;
		inic_put_le32(buf + 1, (unsigned int)addr);
		inic_put_le32(buf + 5, (unsigned int)count);
		if (write(fd, buf, 9) != 9) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_MEM_READ;
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "wr") == 0) {
		unsigned long addr;
		size_t hlen, nbytes;
		int rc;

		if (argc < 4) {
			fprintf(stderr, "usage: %s wr <addr> <hex>\n", argv[0]);
			close(fd);
			return 2;
		}
		addr = strtoul(argv[2], NULL, 0);
		hlen = strlen(argv[3]);
		if ((hlen & 1) || hlen == 0 ||
		    hlen / 2 > INIC_MAX_PAYLOAD - 8) {
			fprintf(stderr, "bad hex data\n");
			close(fd);
			return 2;
		}
		nbytes = hlen / 2;
		buf[0] = INIC_MSG_MEM_WRITE;
		inic_put_le32(buf + 1, (unsigned int)addr);
		inic_put_le32(buf + 5, (unsigned int)nbytes);
		for (size_t i = 0; i < nbytes; i++) {
			unsigned int v;
			if (sscanf(argv[3] + 2 * i, "%2x", &v) != 1) {
				fprintf(stderr, "bad hex data\n");
				close(fd);
				return 2;
			}
			buf[9 + i] = (unsigned char)v;
		}
		if (write(fd, buf, 9 + nbytes) != (ssize_t)(9 + nbytes)) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_MEM_WRITE;
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "fw2") == 0) {
		FILE *f;
		unsigned char *data;
		size_t size = 8192, off = 0;
		int rc = 0;

		if (argc < 3) {
			fprintf(stderr, "usage: %s fw2 <file>\n", argv[0]);
			close(fd);
			return 2;
		}
		f = fopen(argv[2], "rb");
		if (!f) {
			perror(argv[2]);
			close(fd);
			return 1;
		}
		data = malloc(size);
		if (!data || fread(data, 1, size, f) != size) {
			fprintf(stderr, "%s must be %zu bytes\n", argv[2], size);
			fclose(f);
			free(data);
			close(fd);
			return 1;
		}
		fclose(f);
		while (off < size) {
			size_t clen = size - off;
			int tries;

			if (clen > INIC_MAX_PAYLOAD - 4)
				clen = INIC_MAX_PAYLOAD - 4;
			buf[0] = INIC_MSG_FW53;
			inic_put_le32(buf + 1, (unsigned int)off);
			memcpy(buf + 5, data + off, clen);
			want_type = INIC_MSG_FW53;
			rc = 1;
			for (tries = 0; tries < 5 && rc; tries++) {
				if (tries)
					usleep(20000);
				if (write(fd, buf, 5 + clen) !=
				    (ssize_t)(5 + clen)) {
					perror("write");
					rc = 1;
					break;
				}
				rc = read_frame(fd, 2000);
			}
			if (rc)
				break;
			usleep(2000);
			off += clen;
		}
		free(data);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "eeprom2") == 0) {
		FILE *f;
		unsigned char data[INIC_WIFI_EEPROM_SIZE];
		int rc;

		if (argc < 3) {
			fprintf(stderr, "usage: %s eeprom2 <file>\n", argv[0]);
			close(fd);
			return 2;
		}
		f = fopen(argv[2], "rb");
		if (!f) {
			perror(argv[2]);
			close(fd);
			return 1;
		}
		if (fread(data, 1, sizeof(data), f) != sizeof(data)) {
			fprintf(stderr, "%s must be %u bytes\n", argv[2],
				INIC_WIFI_EEPROM_SIZE);
			fclose(f);
			close(fd);
			return 1;
		}
		fclose(f);
		buf[0] = INIC_MSG_EEPROM;
		inic_put_le32(buf + 1, 1u);
		memcpy(buf + 5, data, sizeof(data));
		if (write(fd, buf, 5 + sizeof(data)) !=
		    (ssize_t)(5 + sizeof(data))) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_EEPROM;
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "wifi") == 0) {
		int rc;
		unsigned int radio = argc >= 3 ? strtoul(argv[2], NULL, 0) : 0;

		buf[0] = INIC_MSG_WIFI_INFO;
		inic_put_le32(buf + 1, radio);
		if (write(fd, buf, 5) != 5) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_WIFI_INFO;
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "wifi-init") == 0) {
		int rc;
		unsigned int radio = argc >= 3 ? strtoul(argv[2], NULL, 0) : 0;

		buf[0] = INIC_MSG_WIFI_INIT;
		inic_put_le32(buf + 1, radio);
		if (write(fd, buf, 5) != 5) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_WIFI_INIT;
		rc = read_frame(fd, 30000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "channel") == 0) {
		unsigned long ch, width = INIC_WIFI_WIDTH_20;
		unsigned int radio;
		int rc;

		if (argc < 3) {
			fprintf(stderr, "usage: %s channel <n> [radio] [ht40|ht40-]\n", argv[0]);
			close(fd);
			return 2;
		}
		ch = strtoul(argv[2], NULL, 0);
		radio = argc >= 4 ? strtoul(argv[3], NULL, 0) : 0;
		if (argc >= 5) {
			if (strcmp(argv[4], "ht40") == 0)
				width = INIC_WIFI_WIDTH_40_ABOVE;
			else if (strcmp(argv[4], "ht40-") == 0)
				width = INIC_WIFI_WIDTH_40_BELOW;
			else
				width = strtoul(argv[4], NULL, 0);
		}
		if (width > INIC_WIFI_WIDTH_40_BELOW) {
			fprintf(stderr, "width must be ht40, ht40- or 0..2\n");
			close(fd);
			return 2;
		}
		buf[0] = INIC_MSG_WIFI_CHANNEL;
		inic_put_le32(buf + 1, (unsigned int)ch);
		inic_put_le32(buf + 5, radio);
		inic_put_le32(buf + 9, (unsigned int)width);
		if (write(fd, buf, 13) != 13) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_WIFI_CHANNEL;
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "ap-start") == 0) {
		unsigned long ch, bi = 0, flags = 0;
		unsigned int radio = INIC_AP_RADIO_AUTO;
		size_t slen, pass_len = 0;
		unsigned long rekey = 0;
		const char *pass = NULL;
		int rc;

		if (argc < 4) {
			fprintf(stderr,
				"usage: %s ap-start <channel> <ssid> [hidden] [wpa3] [ht40|ht40-] [beacon_tu] [radio0|radio1] [pass <passphrase>] [rekey <sec>]\n",
				argv[0]);
			close(fd);
			return 2;
		}
		ch = strtoul(argv[2], NULL, 0);
		slen = strlen(argv[3]);
		if (slen == 0 || slen > INIC_AP_MAX_SSID) {
			fprintf(stderr, "ssid must be 1..%u bytes\n", INIC_AP_MAX_SSID);
			close(fd);
			return 2;
		}
		for (int i = 4; i < argc; i++) {
			int given;
			unsigned int r;

			if (strcmp(argv[i], "hidden") == 0) {
				flags |= INIC_AP_F_HIDDEN;
				continue;
			}
			if (strcmp(argv[i], "wpa3") == 0) {
				flags |= INIC_AP_F_WPA3;
				continue;
			}
			if (strcmp(argv[i], "ht40") == 0) {
				flags |= INIC_AP_F_HT40;
				continue;
			}
			if (strcmp(argv[i], "ht40-") == 0) {
				flags |= INIC_AP_F_HT40_MINUS;
				continue;
			}
			if (strcmp(argv[i], "pass") == 0) {
				if (i + 1 >= argc) {
					fprintf(stderr, "pass needs a passphrase\n");
					close(fd);
					return 2;
				}
				pass = argv[++i];
				pass_len = strlen(pass);
				if (pass_len < 8 || pass_len > INIC_AP_PASS_MAX) {
					fprintf(stderr, "passphrase must be 8..%u bytes\n",
						INIC_AP_PASS_MAX);
					close(fd);
					return 2;
				}
				continue;
			}
			if (strcmp(argv[i], "rekey") == 0) {
				if (i + 1 >= argc) {
					fprintf(stderr, "rekey needs seconds\n");
					close(fd);
					return 2;
				}
				rekey = strtoul(argv[++i], NULL, 0);
				continue;
			}
			r = ap_radio_arg(argv[i], &given);
			if (given)
				radio = r;
			else
				bi = strtoul(argv[i], NULL, 0);
		}
		memset(buf, 0, sizeof(struct inic_ap_start_req) + 1);
		buf[0] = INIC_MSG_AP_START;
		inic_put_le32(buf + 1, (unsigned int)ch);
		inic_put_le32(buf + 5, (unsigned int)bi);
		inic_put_le32(buf + 9, (unsigned int)flags);
		inic_put_le32(buf + 13, (unsigned int)slen);
		memcpy(buf + 17, argv[3], slen);
		inic_put_le32(buf + 49, radio);
		inic_put_le32(buf + 53, (unsigned int)pass_len);
		if (pass_len)
			memcpy(buf + 57, pass, pass_len);
		inic_put_le32(buf + 121, (unsigned int)rekey);
		if (write(fd, buf, 1 + sizeof(struct inic_ap_start_req)) !=
		    (ssize_t)(1 + sizeof(struct inic_ap_start_req))) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_AP_START;
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "ap-data") == 0) {
		const char *hex;
		size_t hlen, nbytes;
		unsigned int radio = INIC_AP_RADIO_AUTO;
		int rc, ai = 2, given = 0;

		if (argc >= 3)
			radio = ap_radio_arg(argv[2], &given);
		if (given)
			ai = 3;
		if (argc <= ai) {
			fprintf(stderr, "usage: %s ap-data [radio0|radio1] <hex_eth_frame>\n", argv[0]);
			close(fd);
			return 2;
		}
		hex = argv[ai];
		hlen = strlen(hex);
		if ((hlen & 1) || hlen == 0 || hlen / 2 > INIC_MAX_PAYLOAD - 4) {
			fprintf(stderr, "bad hex frame\n");
			close(fd);
			return 2;
		}
		nbytes = hlen / 2;
		for (size_t i = 0; i < nbytes; i++) {
			unsigned int v;
			if (sscanf(hex + 2 * i, "%2x", &v) != 1) {
				fprintf(stderr, "bad hex frame\n");
				close(fd);
				return 2;
			}
			buf[1 + 4 + i] = (unsigned char)v;
		}
		buf[0] = INIC_MSG_AP_DATA;
		inic_put_le32(buf + 1, radio);
		if (write(fd, buf, 1 + 4 + nbytes) != (ssize_t)(1 + 4 + nbytes)) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_AP_DATA;
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "ap-stop") == 0 || strcmp(cmd, "ap-status") == 0) {
		unsigned int radio = INIC_AP_RADIO_AUTO;
		int rc, given = 0;

		if (argc >= 3)
			radio = ap_radio_arg(argv[2], &given);
		buf[0] = strcmp(cmd, "ap-stop") == 0 ? INIC_MSG_AP_STOP :
							 INIC_MSG_AP_STATUS;
		if (given)
			inic_put_le32(buf + 1, radio);
		len = given ? 5 : 1;
		if (write(fd, buf, len) != (ssize_t)len) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = buf[0];
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "sta-start") == 0) {
		unsigned long ch;
		unsigned int radio = INIC_AP_RADIO_AUTO;
		size_t slen, plen = 0;
		const char *pass = NULL;
		int rc, given = 0, ai = 4;

		if (argc < 4) {
			fprintf(stderr, "usage: %s sta-start <channel> <ssid> [radio0|radio1] [passphrase]\n", argv[0]);
			close(fd);
			return 2;
		}
		ch = strtoul(argv[2], NULL, 0);
		slen = strlen(argv[3]);
		if (slen == 0 || slen > INIC_AP_MAX_SSID) {
			fprintf(stderr, "ssid must be 1..%u bytes\n", INIC_AP_MAX_SSID);
			close(fd);
			return 2;
		}
		if (argc >= 5) {
			radio = ap_radio_arg(argv[4], &given);
			if (given)
				ai = 5;
			else
				pass = argv[4]; /* passphrase without an explicit radio */
		}
		if (pass && argc >= 6) {
			fprintf(stderr, "usage: %s sta-start <channel> <ssid> [radio0|radio1] [passphrase]\n", argv[0]);
			close(fd);
			return 2;
		}
		if (argc > ai) {
			pass = argv[ai];
			if (argc > ai + 1) {
				fprintf(stderr, "usage: %s sta-start <channel> <ssid> [radio0|radio1] [passphrase]\n", argv[0]);
				close(fd);
				return 2;
			}
		}
		if (pass) {
			plen = strlen(pass);
			if (plen < 8 || plen > INIC_STA_PASS_MAX) {
				fprintf(stderr, "passphrase must be 8..%u bytes\n", INIC_STA_PASS_MAX);
				close(fd);
				return 2;
			}
		}
		memset(buf, 0, sizeof(struct inic_sta_start_req) + 1);
		buf[0] = INIC_MSG_STA_START;
		inic_put_le32(buf + 1, (unsigned int)ch);
		inic_put_le32(buf + 5, (unsigned int)slen);
		memcpy(buf + 9, argv[3], slen);
		inic_put_le32(buf + 41, radio);
		inic_put_le32(buf + 45, (unsigned int)plen);
		if (plen)
			memcpy(buf + 49, pass, plen);
		if (write(fd, buf, 1 + sizeof(struct inic_sta_start_req)) !=
		    (ssize_t)(1 + sizeof(struct inic_sta_start_req))) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_STA_START;
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "sta-data") == 0) {
		const char *hex;
		size_t hlen, nbytes;
		unsigned int radio = INIC_AP_RADIO_AUTO;
		int rc, ai = 2, given = 0;

		if (argc >= 3)
			radio = ap_radio_arg(argv[2], &given);
		if (given)
			ai = 3;
		if (argc <= ai) {
			fprintf(stderr, "usage: %s sta-data [radio0|radio1] <hex_eth_frame>\n", argv[0]);
			close(fd);
			return 2;
		}
		hex = argv[ai];
		hlen = strlen(hex);
		if ((hlen & 1) || hlen == 0 || hlen / 2 > INIC_MAX_PAYLOAD - 4) {
			fprintf(stderr, "bad hex frame\n");
			close(fd);
			return 2;
		}
		nbytes = hlen / 2;
		for (size_t i = 0; i < nbytes; i++) {
			unsigned int v;

			if (sscanf(hex + 2 * i, "%2x", &v) != 1) {
				fprintf(stderr, "bad hex frame\n");
				close(fd);
				return 2;
			}
			buf[1 + 4 + i] = (unsigned char)v;
		}
		buf[0] = INIC_MSG_STA_DATA;
		inic_put_le32(buf + 1, radio);
		if (write(fd, buf, 1 + 4 + nbytes) != (ssize_t)(1 + 4 + nbytes)) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_STA_DATA;
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "sta-stop") == 0 || strcmp(cmd, "sta-status") == 0) {
		unsigned int radio = INIC_AP_RADIO_AUTO;
		int rc, given = 0;

		if (argc >= 3)
			radio = ap_radio_arg(argv[2], &given);
		buf[0] = strcmp(cmd, "sta-stop") == 0 ? INIC_MSG_STA_STOP :
							 INIC_MSG_STA_STATUS;
		if (given)
			inic_put_le32(buf + 1, radio);
		len = given ? 5 : 1;
		if (write(fd, buf, len) != (ssize_t)len) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = buf[0];
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "tx") == 0) {
		const char *hex;
		size_t hlen, nbytes;
		unsigned long rate = 0, flags;
		int rc;

		if (argc < 3) {
			fprintf(stderr, "usage: %s tx <hexframe> [rate] [flags]\n", argv[0]);
			close(fd);
			return 2;
		}
		hex = argv[2];
		hlen = strlen(hex);
		if ((hlen & 1) || hlen == 0 || hlen / 2 > 512 ||
		    hlen / 2 + 8 > INIC_MAX_PAYLOAD) {
			fprintf(stderr, "bad hex frame\n");
			close(fd);
			return 2;
		}
		nbytes = hlen / 2;
		for (size_t i = 0; i < nbytes; i++) {
			unsigned int v;
			if (sscanf(hex + 2 * i, "%2x", &v) != 1) {
				fprintf(stderr, "bad hex frame\n");
				close(fd);
				return 2;
			}
			buf[9 + i] = (unsigned char)v;
		}
		if (argc >= 4)
			rate = strtoul(argv[3], NULL, 0);
		if (argc >= 5)
			flags = strtoul(argv[4], NULL, 0);
		else
			flags = (buf[9 + 4] & 1) ? 0 : 1;
		buf[0] = INIC_MSG_WIFI_TX;
		inic_put_le32(buf + 1, (unsigned int)rate);
		inic_put_le32(buf + 5, (unsigned int)flags);
		if (write(fd, buf, 9 + nbytes) != (ssize_t)(9 + nbytes)) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_WIFI_TX;
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "rx") == 0) {
		int tries = argc >= 3 ? atoi(argv[2]) : 1;
		int rc = 0;

		if (tries < 1)
			tries = 1;
		for (int i = 0; i < tries; i++) {
			buf[0] = INIC_MSG_WIFI_RX;
			if (write(fd, buf, 1) != 1) {
				perror("write");
				rc = 1;
				break;
			}
			last_rx_empty = 0;
			want_type = INIC_MSG_WIFI_RX;
			rc = read_frame(fd, 2000);
			if (rc)
				break;
			if (!last_rx_empty)
				break;
			usleep(5000);
		}
		if (rc == 0 && last_rx_empty) {
			fprintf(stderr, "no frame\n");
			rc = 1;
		}
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "ping") == 0) {
		const char *text = argc >= 3 ? argv[2] : "ping";
		int rc;

		len = strlen(text);
		if (len > INIC_MAX_PAYLOAD)
			len = INIC_MAX_PAYLOAD;
		buf[0] = INIC_MSG_PING;
		memcpy(buf + 1, text, len);
		if (write(fd, buf, len + 1) != (ssize_t)(len + 1)) {
			perror("write");
			close(fd);
			return 1;
		}
		want_type = INIC_MSG_PONG;
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "listen") == 0) {
		int count = argc >= 3 ? atoi(argv[2]) : 1;
		int rc = 0;

		close(fd);
		fd = open(dev, O_RDONLY);
		if (fd < 0) {
			perror(dev);
			return 1;
		}
		for (int i = 0; i < count; i++) {
			rc = read_frame(fd, 10000);
			if (rc)
				break;
		}
		close(fd);
		return rc;
	}

	fprintf(stderr, "unknown command: %s\n", cmd);
	close(fd);
	return 2;
}
