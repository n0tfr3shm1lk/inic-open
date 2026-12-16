// SPDX-License-Identifier: GPL-2.0
/* Small debug client for /dev/inic_dbg. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
	case INIC_MSG_EEPROM: return "EEPROM";
	default: return "?";
	}
}

static int read_frame(int fd, int timeout_ms)
{
	unsigned char frame[2048];
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	int n;

	n = poll(&pfd, 1, timeout_ms);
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
	unsigned int magic = inic_get_le32(frame + 0);
	unsigned int type = frame[5];
	unsigned int flags = inic_get_le16(frame + 6);
	unsigned int seq = inic_get_le32(frame + 8);
	unsigned int len = inic_get_le32(frame + 12);
	unsigned int crc = inic_get_le32(frame + 16);
	const unsigned char *pay = frame + sizeof(struct inic_frame_hdr);

	if (magic != INIC_FRAME_MAGIC || frame[4] != INIC_PROTO_VERSION ||
	    len != (unsigned int)n - sizeof(struct inic_frame_hdr) ||
	    inic_crc32(pay, len) != crc) {
		fprintf(stderr, "bad frame\n");
		return 1;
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
	} else if (type == INIC_MSG_WIFI_CHANNEL &&
		   len >= sizeof(struct inic_wifi_channel_rsp)) {
		printf("  status: %d\n", (int)inic_get_le32(pay + 0));
		printf("  channel: %u\n", inic_get_le32(pay + 4));
		printf("  rfcsr8: 0x%02x\n", inic_get_le32(pay + 8));
		printf("  rfcsr9: 0x%02x\n", inic_get_le32(pay + 12));
		printf("  rfcsr1: 0x%02x\n", inic_get_le32(pay + 16));
		printf("  bbp66: 0x%02x\n", inic_get_le32(pay + 20));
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
			"usage: %s ping [text] | hello | wifi | wifi-init | channel <n> | rd <addr> [len] | wr <addr> <hex> | listen [count]\n",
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
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "wifi") == 0) {
		int rc;

		buf[0] = INIC_MSG_WIFI_INFO;
		if (write(fd, buf, 1) != 1) {
			perror("write");
			close(fd);
			return 1;
		}
		rc = read_frame(fd, 2000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "wifi-init") == 0) {
		int rc;

		buf[0] = INIC_MSG_WIFI_INIT;
		if (write(fd, buf, 1) != 1) {
			perror("write");
			close(fd);
			return 1;
		}
		rc = read_frame(fd, 5000);
		close(fd);
		return rc;
	}

	if (strcmp(cmd, "channel") == 0) {
		unsigned long ch;
		int rc;

		if (argc < 3) {
			fprintf(stderr, "usage: %s channel <n>\n", argv[0]);
			close(fd);
			return 2;
		}
		ch = strtoul(argv[2], NULL, 0);
		buf[0] = INIC_MSG_WIFI_CHANNEL;
		inic_put_le32(buf + 1, (unsigned int)ch);
		if (write(fd, buf, 5) != 5) {
			perror("write");
			close(fd);
			return 1;
		}
		rc = read_frame(fd, 5000);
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
