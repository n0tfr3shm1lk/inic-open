/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Userspace helper for the iNIC bootstrap (Boot ROM) protocol.
 *
 * It resets the iNIC through a GPIO, listens for BOOT_NOTIFY frames
 * (EtherType 0xFFFF, magic 0x18142880) and can upload a firmware image.
 * Useful for protocol experiments before the kernel driver exists.
 */
#include <arpa/inet.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define ETH_P_RACFG 0xFFFF
#define RACFG_MAGIC 0x18142880u
#define CMD_BOOT_NOTIFY 0x0001
#define CMD_BOOT_INITCFG 0x0002
#define CMD_BOOT_UPLOAD 0x0003
#define CMD_BOOT_STARTUP 0x0004
#define CHUNK_MAX 1024

struct racfghdr {
	uint32_t magic;
	uint16_t command_type;
	uint16_t command_id;
	uint16_t length;
	uint16_t sequence;
	uint16_t dev_id;
	uint16_t dev_type;
	uint16_t command_seq;
	uint16_t flags;
	int32_t status;
	uint32_t reserved[2];
} __attribute__((packed));

static const unsigned char boot_mac[6] = { 0x01, 0x0c, 0x43, 0x00, 0x00, 0x00 };

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int gpio_write(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0)
		return -1;
	int rc = write(fd, val, strlen(val));
	close(fd);
	return rc < 0 ? -1 : 0;
}

static int gpio_reset(int gpio)
{
	char path[64];
	struct stat st;
	snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d", gpio);
	if (stat(path, &st) < 0) {
		int fd = open("/sys/class/gpio/export", O_WRONLY);
		if (fd < 0)
			return -1;
		dprintf(fd, "%d", gpio);
		close(fd);
		usleep(100000);
	}
	snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d/direction", gpio);
	if (gpio_write(path, "out") < 0)
		return -1;
	snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d/value", gpio);
	if (gpio_write(path, "0") < 0)
		return -1;
	sleep(1);
	if (gpio_write(path, "1") < 0)
		return -1;
	/* Leave the pin driven high but release it for the kernel driver. */
	int fd = open("/sys/class/gpio/unexport", O_WRONLY);
	if (fd >= 0) {
		dprintf(fd, "%d", gpio);
		close(fd);
	}
	return 0;
}

static int open_raw(const char *ifname)
{
	int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (fd < 0) {
		perror("socket");
		return -1;
	}
	struct ifreq ifr;
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
		perror("SIOCGIFINDEX");
		close(fd);
		return -1;
	}
	struct sockaddr_ll sll;
	memset(&sll, 0, sizeof(sll));
	sll.sll_family = AF_PACKET;
	sll.sll_protocol = htons(ETH_P_ALL);
	sll.sll_ifindex = ifr.ifr_ifindex;
	if (bind(fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
		perror("bind");
		close(fd);
		return -1;
	}
	return fd;
}

static int send_boot_frame(int fd, int ifindex, const void *payload, size_t len)
{
	unsigned char frame[14 + 32 + CHUNK_MAX];
	if (len > sizeof(frame) - 14)
		return -1;
	memset(frame, 0xff, 6);
	memcpy(frame + 6, boot_mac, 6);
	frame[12] = 0xff;
	frame[13] = 0xff;
	memcpy(frame + 14, payload, len);
	struct sockaddr_ll sll;
	memset(&sll, 0, sizeof(sll));
	sll.sll_family = AF_PACKET;
	sll.sll_ifindex = ifindex;
	sll.sll_halen = 6;
	memset(sll.sll_addr, 0xff, 6);
	ssize_t n = sendto(fd, frame, 14 + len, 0,
			   (struct sockaddr *)&sll, sizeof(sll));
	if (n < 0)
		perror("sendto");
	return n < 0 ? -1 : 0;
}

/* Returns 1 if a RACFG frame was read. */
static int recv_boot_frame(int fd, int timeout_ms, struct racfghdr *hdr,
			   unsigned char *data, size_t data_size,
			   int *out_len)
{
	long long deadline = now_ms() + timeout_ms;
	while (1) {
		long long left = deadline - now_ms();
		if (left < 0)
			return 0;
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		struct timeval tv = { .tv_sec = left / 1000,
				      .tv_usec = (left % 1000) * 1000 };
		int rc = select(fd + 1, &rfds, NULL, NULL, &tv);
		if (rc <= 0)
			continue;
		unsigned char buf[2048];
		struct sockaddr_ll sll;
		socklen_t slen = sizeof(sll);
		ssize_t n = recvfrom(fd, buf, sizeof(buf), 0,
				     (struct sockaddr *)&sll, &slen);
		if (n < 14 + (ssize_t)sizeof(struct racfghdr))
			continue;
		if (sll.sll_pkttype == PACKET_OUTGOING)
			continue;
		if (buf[12] != 0xff || buf[13] != 0xff)
			continue;
		memcpy(hdr, buf + 14, sizeof(*hdr));
		if (le32toh(hdr->magic) != RACFG_MAGIC)
			continue;
		size_t len = le16toh(hdr->length);
		if (len > data_size)
			len = data_size;
		if (n < 14 + (ssize_t)sizeof(*hdr) + (ssize_t)len)
			len = n - 14 - sizeof(*hdr);
		memcpy(data, buf + 14 + sizeof(*hdr), len);
		*out_len = len;
		return 1;
	}
}

static void print_hdr(const char *prefix, const struct racfghdr *h)
{
	fprintf(stderr,
		"%s type=%04x id=%04x len=%u seq=%u cmd_seq=%u dev_type=%04x status=%d\n",
		prefix, le16toh(h->command_type), le16toh(h->command_id),
		le16toh(h->length), le16toh(h->sequence),
		le16toh(h->command_seq), le16toh(h->dev_type),
		le32toh((uint32_t)h->status));
}

static int wait_ack(int fd, int ifindex, uint16_t id, uint16_t seq,
		    const unsigned char *payload, size_t len, int timeout_ms,
		    int retries)
{
	for (int attempt = 0; attempt < retries; attempt++) {
		struct racfghdr h;
		unsigned char data[CHUNK_MAX + 32];
		int dlen = 0;
		long long deadline = now_ms() + timeout_ms;
		while (1) {
			int left = deadline - now_ms();
			if (left <= 0)
				break;
			if (!recv_boot_frame(fd, left, &h, data, sizeof(data), &dlen))
				break;
			print_hdr("rx", &h);
			if ((le16toh(h.command_id) == id) &&
			    (le16toh(h.sequence) == seq) &&
			    (le16toh(h.length) == (uint16_t)len) &&
			    (!len || memcmp(data, payload, len) == 0))
				return 0;
		}
		/* Re-send on timeout. */
		struct racfghdr out;
		memset(&out, 0, sizeof(out));
		out.magic = htole32(RACFG_MAGIC);
		out.command_type = htole16(0x0001);
		out.command_id = htole16(id);
		out.length = htole16(len);
		out.sequence = htole16(seq);
		unsigned char frame[sizeof(out) + CHUNK_MAX];
		memcpy(frame, &out, sizeof(out));
		if (len)
			memcpy(frame + sizeof(out), payload, len);
		fprintf(stderr, "retry id=%04x seq=%u try=%d\n", id, seq, attempt + 1);
		send_boot_frame(fd, ifindex, frame, sizeof(out) + len);
	}
	return -1;
}

static unsigned char *read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		perror(path);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	unsigned char *buf = malloc(n ? (size_t)n : 1);
	if (!buf || fread(buf, 1, n, f) != (size_t)n) {
		fprintf(stderr, "read failed: %s\n", path);
		free(buf);
		fclose(f);
		return NULL;
	}
	fclose(f);
	*size = (size_t)n;
	return buf;
}

int main(int argc, char **argv)
{
	const char *ifname = "wlan";
	const char *profile_path = NULL;
	const char *firmware_path = NULL;
	int gpio = -1;
	int listen_ms = 0;
	int do_upload = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-i") && i + 1 < argc)
			ifname = argv[++i];
		else if (!strcmp(argv[i], "-g") && i + 1 < argc)
			gpio = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-p") && i + 1 < argc)
			profile_path = argv[++i];
		else if (!strcmp(argv[i], "-f") && i + 1 < argc)
			firmware_path = argv[++i];
		else if (!strcmp(argv[i], "-t") && i + 1 < argc)
			listen_ms = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-u"))
			do_upload = 1;
		else {
			fprintf(stderr, "usage: %s [-i if] [-g gpio] [-t ms] [-u -f fw [-p profile]]\n", argv[0]);
			return 2;
		}
	}

	int fd = open_raw(ifname);
	if (fd < 0)
		return 1;
	struct ifreq ifr;
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
		perror("SIOCGIFINDEX");
		return 1;
	}
	int ifindex = ifr.ifr_ifindex;

	if (gpio >= 0) {
		fprintf(stderr, "resetting iNIC via GPIO %d\n", gpio);
		if (gpio_reset(gpio) < 0) {
			perror("gpio reset");
			return 1;
		}
	}

	/* Wait for BOOT_NOTIFY (or just dump frames in listen mode). */
	long long deadline = now_ms() + (listen_ms > 0 ? listen_ms : 5000);
	int notify = 0;
	while (now_ms() < deadline) {
		struct racfghdr h;
		unsigned char data[CHUNK_MAX + 32];
		int dlen = 0;
		int left = deadline - now_ms();
		if (left <= 0)
			break;
		if (!recv_boot_frame(fd, left, &h, data, sizeof(data), &dlen))
			break;
		print_hdr("rx", &h);
		if (le16toh(h.command_type) == 0x0001 &&
		    le16toh(h.command_id) == CMD_BOOT_NOTIFY) {
			notify = 1;
			if (!do_upload && listen_ms > 0)
				continue;
			break;
		}
	}
	if (!do_upload)
		return 0;
	if (!notify) {
		fprintf(stderr, "no BOOT_NOTIFY received\n");
		return 1;
	}

	unsigned char *profile = NULL, *firmware = NULL;
	size_t profile_len = 0, firmware_len = 0;
	if (profile_path) {
		profile = read_file(profile_path, &profile_len);
		if (!profile)
			return 1;
	}
	if (!firmware_path) {
		fprintf(stderr, "no firmware file (-f)\n");
		return 1;
	}
	firmware = read_file(firmware_path, &firmware_len);
	if (!firmware)
		return 1;

	/* Upload profile (BOOT_INITCFG), sequence starts at 0. */
	if (profile) {
		uint16_t seq = 0;
		size_t off = 0;
		while (off < profile_len) {
			size_t len = profile_len - off;
			if (len > CHUNK_MAX)
				len = CHUNK_MAX;
			struct racfghdr out;
			memset(&out, 0, sizeof(out));
			out.magic = htole32(RACFG_MAGIC);
			out.command_type = htole16(0x0001);
			out.command_id = htole16(CMD_BOOT_INITCFG);
			out.length = htole16(len);
			out.sequence = htole16(seq);
			unsigned char frame[sizeof(out) + CHUNK_MAX];
			memcpy(frame, &out, sizeof(out));
			memcpy(frame + sizeof(out), profile + off, len);
			fprintf(stderr, "tx INITCFG seq=%u len=%zu\n", seq, len);
			send_boot_frame(fd, ifindex, frame, sizeof(out) + len);
			if (wait_ack(fd, ifindex, CMD_BOOT_INITCFG, seq,
				     profile + off, len, 1000, 10) < 0) {
				fprintf(stderr, "INITCFG seq=%u failed\n", seq);
				return 1;
			}
			off += len;
			seq++;
		}
	}

	/* Upload firmware (BOOT_UPLOAD), sequence starts at 0. */
	{
		uint16_t seq = 0;
		size_t off = 0;
		while (off < firmware_len) {
			size_t len = firmware_len - off;
			if (len > CHUNK_MAX)
				len = CHUNK_MAX;
			struct racfghdr out;
			memset(&out, 0, sizeof(out));
			out.magic = htole32(RACFG_MAGIC);
			out.command_type = htole16(0x0001);
			out.command_id = htole16(CMD_BOOT_UPLOAD);
			out.length = htole16(len);
			out.sequence = htole16(seq);
			unsigned char frame[sizeof(out) + CHUNK_MAX];
			memcpy(frame, &out, sizeof(out));
			memcpy(frame + sizeof(out), firmware + off, len);
			if ((seq & 0x3f) == 0)
				fprintf(stderr, "tx UPLOAD seq=%u off=%zu len=%zu/%zu\n",
					seq, off, len, firmware_len);
			send_boot_frame(fd, ifindex, frame, sizeof(out) + len);
			if (wait_ack(fd, ifindex, CMD_BOOT_UPLOAD, seq,
				     firmware + off, len, 1000, 10) < 0) {
				fprintf(stderr, "UPLOAD seq=%u failed\n", seq);
				return 1;
			}
			off += len;
			seq++;
		}
		fprintf(stderr, "firmware uploaded: %zu bytes\n", firmware_len);
	}

	/* Start firmware (BOOT_STARTUP). */
	struct racfghdr out;
	memset(&out, 0, sizeof(out));
	out.magic = htole32(RACFG_MAGIC);
	out.command_type = htole16(0x0001);
	out.command_id = htole16(CMD_BOOT_STARTUP);
	fprintf(stderr, "tx STARTUP\n");
	send_boot_frame(fd, ifindex, &out, sizeof(out));
	return 0;
}
