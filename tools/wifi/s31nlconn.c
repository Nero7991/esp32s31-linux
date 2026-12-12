// SPDX-License-Identifier: GPL-2.0-only
/*
 * s31nlconn: one nl80211 connect request that carries a WPA2-PSK key, the way
 * wpa_supplicant's nl80211 driver sends it to a driver that offloads the
 * 4-way handshake (NL80211_EXT_FEATURE_4WAY_HANDSHAKE_STA_PSK): the 256-bit
 * PSK in NL80211_ATTR_PMK next to the WPA version, cipher and key management
 * attributes. "iw connect" cannot send that. Works with any such driver; it
 * was written to test the ESP32-S31 one without wpa_supplicant in the image.
 * No library, plain netlink.
 *
 *   s31nlconn IFACE SSID -          PSK (64 hex digits) read from standard
 *                                   input, so that it is not on a command line
 *   s31nlconn IFACE SSID HEX        PSK given as an argument: for published
 *                                   test keys only, "ps" shows arguments
 *   s31nlconn IFACE SSID nokey      the WPA attributes without a PSK (the
 *                                   driver must refuse)
 *   s31nlconn IFACE SSID wpa1 -|HEX the same with WPA version 1 and TKIP
 *
 * It prints the kernel's answer to the request (0, or the error) and never
 * the key. The result of the connection attempt comes as an nl80211 event
 * ("iw event").
 *
 * Build: riscv64-esp-linux-musl-gcc -Os -Wall -o s31nlconn s31nlconn.c
 * (board/radio/post-build.sh does that for the radio image).
 */
#include <errno.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>

#define SUITE(oui, id)	(((uint32_t)(oui) << 8) | (id))
#define CIPHER_TKIP	SUITE(0x000fac, 2)
#define CIPHER_CCMP	SUITE(0x000fac, 4)
#define AKM_PSK		SUITE(0x000fac, 2)

static uint8_t msg[1024];
static size_t msg_len;

static void put(uint16_t type, const void *data, size_t len)
{
	struct nlattr *a = (struct nlattr *)(msg + msg_len);

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	memcpy((uint8_t *)a + NLA_HDRLEN, data, len);
	msg_len += NLA_ALIGN(a->nla_len);
}

static void put_u32(uint16_t type, uint32_t v)
{
	put(type, &v, sizeof(v));
}

static uint32_t seq;

static void start(uint16_t family, uint8_t cmd)
{
	struct nlmsghdr *nh = (struct nlmsghdr *)msg;
	struct genlmsghdr *gh = (struct genlmsghdr *)(msg + NLMSG_HDRLEN);

	memset(msg, 0, sizeof(msg));
	nh->nlmsg_type = family;
	nh->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
	nh->nlmsg_seq = ++seq;
	gh->cmd = cmd;
	gh->version = 1;
	msg_len = NLMSG_HDRLEN + GENL_HDRLEN;
}

/* Send the message; return the error code of the ack, or the reply in msg. */
static int talk(int fd, int want_reply)
{
	struct nlmsghdr *nh = (struct nlmsghdr *)msg;
	ssize_t n;

	nh->nlmsg_len = msg_len;
	if (send(fd, msg, msg_len, 0) < 0)
		return -errno;
	/* The request may have held a key. */
	memset(msg, 0, sizeof(msg));
	for (;;) {
		n = recv(fd, msg, sizeof(msg), 0);
		if (n < 0)
			return -errno;
		if (n < NLMSG_HDRLEN)
			return -EIO;
		/* The ack of an earlier request (the family lookup gets a reply and an ack). */
		if (nh->nlmsg_seq != seq)
			continue;
		if (nh->nlmsg_type == NLMSG_ERROR)
			return ((struct nlmsgerr *)NLMSG_DATA(nh))->error;
		if (want_reply) {
			msg_len = n;
			return 0;
		}
	}
}

static int family_id(int fd)
{
	struct nlattr *a;
	size_t off;
	int r;

	start(GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
	put(CTRL_ATTR_FAMILY_NAME, NL80211_GENL_NAME, sizeof(NL80211_GENL_NAME));
	r = talk(fd, 1);
	if (r)
		return r;
	for (off = NLMSG_HDRLEN + GENL_HDRLEN; off + NLA_HDRLEN <= msg_len;
	     off += NLA_ALIGN(a->nla_len)) {
		a = (struct nlattr *)(msg + off);
		if (a->nla_len < NLA_HDRLEN)
			break;
		if (a->nla_type == CTRL_ATTR_FAMILY_ID)
			return *(uint16_t *)((uint8_t *)a + NLA_HDRLEN);
	}
	return -ENOENT;
}

static int hex(const char *s, uint8_t *out, size_t n)
{
	size_t i;
	unsigned int v;

	if (strlen(s) != 2 * n)
		return -1;
	for (i = 0; i < n; i++) {
		if (sscanf(s + 2 * i, "%2x", &v) != 1)
			return -1;
		out[i] = v;
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
	uint8_t psk[32];
	char line[80];
	const char *key;
	int fd, fam, r, wpa1 = 0, have_key = 1;
	unsigned int ifindex;

	if (argc >= 5 && !strcmp(argv[3], "wpa1")) {
		wpa1 = 1;
		argv[3] = argv[4];
		argc--;
	}
	if (argc != 4) {
		fprintf(stderr, "usage: s31nlconn IFACE SSID [wpa1] -|HEX|nokey\n");
		return 2;
	}
	ifindex = if_nametoindex(argv[1]);
	if (!ifindex) {
		fprintf(stderr, "no interface %s\n", argv[1]);
		return 2;
	}
	key = argv[3];
	if (!strcmp(key, "nokey")) {
		have_key = 0;
	} else {
		if (!strcmp(key, "-")) {
			if (!fgets(line, sizeof(line), stdin))
				return 2;
			line[strcspn(line, "\r\n")] = 0;
			key = line;
		}
		r = hex(key, psk, sizeof(psk));
		memset(line, 0, sizeof(line));
		if (r) {
			fprintf(stderr, "the PSK must be 64 hex digits\n");
			return 2;
		}
	}

	fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("netlink");
		return 1;
	}
	fam = family_id(fd);
	if (fam < 0) {
		fprintf(stderr, "nl80211 family: %s\n", strerror(-fam));
		return 1;
	}

	start(fam, NL80211_CMD_CONNECT);
	put_u32(NL80211_ATTR_IFINDEX, ifindex);
	put(NL80211_ATTR_SSID, argv[2], strlen(argv[2]));
	put_u32(NL80211_ATTR_AUTH_TYPE, NL80211_AUTHTYPE_OPEN_SYSTEM);
	put(NL80211_ATTR_PRIVACY, NULL, 0);
	put_u32(NL80211_ATTR_WPA_VERSIONS, wpa1 ? NL80211_WPA_VERSION_1 : NL80211_WPA_VERSION_2);
	put_u32(NL80211_ATTR_CIPHER_SUITES_PAIRWISE, wpa1 ? CIPHER_TKIP : CIPHER_CCMP);
	put_u32(NL80211_ATTR_CIPHER_SUITE_GROUP, wpa1 ? CIPHER_TKIP : CIPHER_CCMP);
	put_u32(NL80211_ATTR_AKM_SUITES, AKM_PSK);
	if (have_key)
		put(NL80211_ATTR_PMK, psk, sizeof(psk));
	memset(psk, 0, sizeof(psk));
	r = talk(fd, 0);
	printf("connect request (%s, %s): %s (%d)\n", wpa1 ? "WPA, TKIP" : "WPA2, CCMP",
	       have_key ? "PSK attached" : "no PSK", r ? strerror(-r) : "accepted", r);
	close(fd);
	return r ? 1 : 0;
}
