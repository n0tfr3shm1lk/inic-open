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
		fprintf(stderr, "usage: %s ping [text] | hello | listen [count]\n",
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
