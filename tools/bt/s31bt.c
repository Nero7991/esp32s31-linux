// SPDX-License-Identifier: GPL-2.0-only
/*
 * s31bt: a small Bluetooth test tool for images without BlueZ.
 *
 * It talks to the kernel's Bluetooth core the way hciconfig, hcitool and
 * btmgmt do (HCI ioctls, a raw HCI socket, the management socket), so it works
 * with any hci device, not only the ESP32-S31 one. It needs no library and no
 * daemon.
 *
 * It never prints a device address, a device name or advertising data: only
 * counts, signal strength and protocol fields. It never advertises, connects
 * or pairs. Scans are passive (receive only) unless "active" is given.
 *
 *   s31bt [-i N] up | down          HCIDEVUP / HCIDEVDOWN, as hciconfig
 *   s31bt [-i N] info               device flags, statistics, features; when
 *                                   up also version, address check, buffers
 *   s31bt [-i N] cmd OGF OCF [byte...]   one HCI command, as hcitool cmd
 *   s31bt [-i N] lescan [SECONDS] [active] [dup]
 *                                   LE scan through a raw HCI socket, as
 *                                   hcitool lescan --passive; counts only.
 *                                   "dup" turns the controller's duplicate
 *                                   filter on
 *   s31bt [-i N] scancycle COUNT [ON_MS [OFF_MS]]
 *                                   passive LE scan switched on for ON_MS and
 *                                   off for OFF_MS (default 100 each), COUNT
 *                                   times: every start wakes a controller
 *                                   that sleeps when idle. Prints the count,
 *                                   the failures and the slowest answer to a
 *                                   command
 *   s31bt [-i N] mgmt info          management interface: version, index
 *                                   list, controller information, settings
 *   s31bt [-i N] mgmt power on|off  Set Powered, as btmgmt power
 *   s31bt [-i N] mgmt watch SECONDS the kernel's own passive scan: registers
 *                                   an advertisement monitor, counts Device
 *                                   Found events, removes the monitor
 *
 * Build: riscv64-esp-linux-musl-gcc -Os -Wall -o s31bt s31bt.c
 * (board/radio/post-build.sh does that for the radio image).
 */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_HCI		1
#define SOL_HCI			0
#define HCI_FILTER		2
#define HCI_CHANNEL_RAW		0
#define HCI_CHANNEL_CONTROL	3
#define HCI_DEV_NONE		0xffff

#define HCIDEVUP	_IOW('H', 201, int)
#define HCIDEVDOWN	_IOW('H', 202, int)
#define HCIGETDEVINFO	_IOR('H', 211, int)

struct sockaddr_hci {
	sa_family_t hci_family;
	unsigned short hci_dev;
	unsigned short hci_channel;
};

struct hci_filter {
	uint32_t type_mask;
	uint32_t event_mask[2];
	uint16_t opcode;
};

struct hci_dev_stats {
	uint32_t err_rx, err_tx, cmd_tx, evt_rx, acl_tx, acl_rx, sco_tx, sco_rx, byte_rx, byte_tx;
};

struct hci_dev_info {
	uint16_t dev_id;
	char name[8];
	uint8_t bdaddr[6];
	uint32_t flags;
	uint8_t type;
	uint8_t features[8];
	uint32_t pkt_type, link_policy, link_mode;
	uint16_t acl_mtu, acl_pkts, sco_mtu, sco_pkts;
	struct hci_dev_stats stat;
};

static int dev_id;

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int hci_socket(int bind_dev)
{
	struct sockaddr_hci a = { .hci_family = AF_BLUETOOTH, .hci_dev = dev_id,
				  .hci_channel = HCI_CHANNEL_RAW };
	struct hci_filter f = { .type_mask = 1 << 4, .event_mask = { ~0u, ~0u } };
	int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);

	if (s < 0) {
		perror("socket(AF_BLUETOOTH, BTPROTO_HCI)");
		exit(1);
	}
	if (bind_dev) {
		if (setsockopt(s, SOL_HCI, HCI_FILTER, &f, sizeof(f)) < 0) {
			perror("HCI_FILTER");
			exit(1);
		}
		if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
			perror("bind hci");
			exit(1);
		}
	}
	return s;
}

static int get_info(int s, struct hci_dev_info *di)
{
	memset(di, 0, sizeof(*di));
	di->dev_id = dev_id;
	return ioctl(s, HCIGETDEVINFO, di);
}

static int all_zero(const uint8_t *p, int n)
{
	while (n--)
		if (*p++)
			return 0;
	return 1;
}

/*
 * Send one command and wait for its Command Complete or Command Status.
 * Returns the length of the event parameters after the status byte copied to
 * out (may be 0), or -1; *status gets the HCI status.
 */
static int hci_cmd(int s, uint16_t opcode, const uint8_t *params, int plen, uint8_t *out,
		   int outmax, uint8_t *status)
{
	uint8_t buf[260], ev[260];
	double end = now() + 3;
	int n;

	buf[0] = 1;
	buf[1] = opcode & 0xff;
	buf[2] = opcode >> 8;
	buf[3] = plen;
	if (plen)
		memcpy(buf + 4, params, plen);
	if (write(s, buf, 4 + plen) != 4 + plen) {
		fprintf(stderr, "command 0x%04x: write: %s\n", opcode, strerror(errno));
		return -1;
	}
	for (;;) {
		struct pollfd p = { .fd = s, .events = POLLIN };
		int ms = (int)((end - now()) * 1000);

		if (ms <= 0 || poll(&p, 1, ms) <= 0) {
			fprintf(stderr, "command 0x%04x: no answer\n", opcode);
			return -1;
		}
		n = read(s, ev, sizeof(ev));
		if (n < 7 || ev[0] != 4)
			continue;
		if (ev[1] == 0x0e && (ev[4] | ev[5] << 8) == opcode) {
			*status = ev[6];
			n -= 7;
			if (n > outmax)
				n = outmax;
			if (n > 0)
				memcpy(out, ev + 7, n);
			return n;
		}
		if (ev[1] == 0x0f && (ev[5] | ev[6] << 8) == opcode) {
			*status = ev[3];
			return 0;
		}
	}
}

static int cmd_ok(int s, const char *name, uint16_t opcode, const uint8_t *params, int plen,
		  uint8_t *out, int outmax)
{
	uint8_t status = 0xff;
	int n = hci_cmd(s, opcode, params, plen, out, outmax, &status);

	if (n < 0)
		return -1;
	if (status) {
		printf("%s (0x%04x): status 0x%02x\n", name, opcode, status);
		return -1;
	}
	return n;
}

/* ------------------------------------------------------------------ info */

static int do_updown(int up)
{
	int s = hci_socket(0);

	if (ioctl(s, up ? HCIDEVUP : HCIDEVDOWN, dev_id) < 0 && errno != EALREADY) {
		printf("hci%d %s: %s\n", dev_id, up ? "up" : "down", strerror(errno));
		return 1;
	}
	printf("hci%d %s: ok\n", dev_id, up ? "up" : "down");
	return 0;
}

static int do_info(void)
{
	static const char * const bus[] = { "virtual", "usb", "pccard", "uart", "rs232", "pci",
					    "sdio", "spi", "i2c", "smd", "virtio", "ipc" };
	struct hci_dev_info di;
	uint8_t r[80];
	int s = hci_socket(0), n, i, up;

	if (get_info(s, &di) < 0) {
		printf("hci%d: %s\n", dev_id, strerror(errno));
		return 1;
	}
	up = di.flags & 1;
	printf("%.8s: bus %s, flags 0x%x:%s%s%s%s\n", di.name,
	       (di.type & 0x0f) < 12 ? bus[di.type & 0x0f] : "?", di.flags,
	       up ? " UP" : " DOWN", di.flags & 2 ? " INIT" : "", di.flags & 4 ? " RUNNING" : "",
	       di.flags & 0x40 ? " RAW" : "");
	printf("address: %s\n", all_zero(di.bdaddr, 6) ? "00:00:00:00:00:00 (none read yet)" :
	       "xx:xx:xx:xx:xx:xx (set, not shown)");
	printf("features: %02x %02x %02x %02x %02x %02x %02x %02x (BR/EDR %s, LE %s)\n",
	       di.features[0], di.features[1], di.features[2], di.features[3], di.features[4],
	       di.features[5], di.features[6], di.features[7],
	       di.features[4] & 0x20 ? "not supported" : "supported",
	       di.features[4] & 0x40 ? "supported" : "not supported");
	printf("acl mtu %u:%u, sco mtu %u:%u\n", di.acl_mtu, di.acl_pkts, di.sco_mtu, di.sco_pkts);
	printf("rx bytes %u events %u acl %u errors %u; tx bytes %u commands %u acl %u errors %u\n",
	       di.stat.byte_rx, di.stat.evt_rx, di.stat.acl_rx, di.stat.err_rx, di.stat.byte_tx,
	       di.stat.cmd_tx, di.stat.acl_tx, di.stat.err_tx);
	close(s);
	if (!up)
		return 0;

	s = hci_socket(1);
	n = cmd_ok(s, "read local version", 0x1001, NULL, 0, r, sizeof(r));
	if (n >= 8)
		printf("version: hci 0x%02x rev 0x%04x, lmp 0x%02x subversion 0x%04x, manufacturer 0x%04x\n",
		       r[0], r[1] | r[2] << 8, r[3], r[6] | r[7] << 8, r[4] | r[5] << 8);
	n = cmd_ok(s, "read bd_addr", 0x1009, NULL, 0, r, sizeof(r));
	if (n >= 6)
		printf("read bd_addr: %s, %s the address the kernel holds, %s\n",
		       all_zero(r, 6) ? "all zero" : "not zero",
		       memcmp(r, di.bdaddr, 6) ? "DIFFERENT FROM" : "equal to",
		       r[5] & 0x03 ? "local or group bit set (not a universal address)" :
		       "universal address");
	n = cmd_ok(s, "le read buffer size", 0x2002, NULL, 0, r, sizeof(r));
	if (n >= 3)
		printf("le buffers: %u packets of %u bytes\n", r[2], r[0] | r[1] << 8);
	n = cmd_ok(s, "le read local supported features", 0x2003, NULL, 0, r, sizeof(r));
	if (n >= 8)
		printf("le features: %02x %02x %02x %02x %02x %02x %02x %02x\n", r[0], r[1], r[2],
		       r[3], r[4], r[5], r[6], r[7]);
	n = cmd_ok(s, "le read supported states", 0x201c, NULL, 0, r, sizeof(r));
	if (n >= 8)
		printf("le states: %02x %02x %02x %02x %02x %02x %02x %02x\n", r[0], r[1], r[2],
		       r[3], r[4], r[5], r[6], r[7]);
	n = cmd_ok(s, "read local supported commands", 0x1002, NULL, 0, r, sizeof(r));
	if (n >= 64) {
		printf("commands:");
		for (i = 0; i < 64; i++)
			printf("%s%02x", i % 16 ? " " : "\n  ", r[i]);
		printf("\n");
	}
	return 0;
}

static int do_cmd(int argc, char **argv)
{
	uint8_t params[255], out[255], status = 0xff;
	uint16_t opcode;
	int s, n, i, plen = 0;

	if (argc < 2)
		return 2;
	opcode = (strtoul(argv[0], NULL, 0) << 10) | (strtoul(argv[1], NULL, 0) & 0x3ff);
	for (i = 2; i < argc && plen < 255; i++)
		params[plen++] = strtoul(argv[i], NULL, 16);
	s = hci_socket(1);
	n = hci_cmd(s, opcode, params, plen, out, sizeof(out), &status);
	if (n < 0)
		return 1;
	printf("opcode 0x%04x status 0x%02x, %d bytes:", opcode, status, n);
	for (i = 0; i < n; i++) {
		/* The answer to Read BD_ADDR is the address. */
		if (opcode == 0x1009)
			printf(" xx");
		else
			printf(" %02x", out[i]);
	}
	printf("\n");
	return status ? 1 : 0;
}

/* ---------------------------------------------------------------- lescan */

#define WEAK_DBM (-85)

#define MAX_ADV 1024

static struct {
	uint8_t key[7];
	int8_t best;		/* strongest report, 127: none with a signal value */
} adv[MAX_ADV];
static int adv_count, adv_public, rssi_min = 127, rssi_max = -128;
static unsigned long reports, report_events, ext_reports;
static unsigned long rssi_hist[256];	/* reports by signal, index rssi + 128 */

static void seen(uint8_t addr_type, const uint8_t *addr, int8_t rssi)
{
	uint8_t key[7];
	int i;

	reports++;
	if (rssi != 127) {
		if (rssi < rssi_min)
			rssi_min = rssi;
		if (rssi > rssi_max)
			rssi_max = rssi;
		rssi_hist[rssi + 128]++;
	}
	key[0] = addr_type;
	memcpy(key + 1, addr, 6);
	for (i = 0; i < adv_count; i++)
		if (!memcmp(adv[i].key, key, 7)) {
			if (rssi != 127 && (adv[i].best == 127 || rssi > adv[i].best))
				adv[i].best = rssi;
			return;
		}
	if (adv_count < MAX_ADV) {
		adv[adv_count].best = rssi;
		memcpy(adv[adv_count++].key, key, 7);
		if ((addr_type & 1) == 0)
			adv_public++;
	}
}

/* ev: the event after the H4 type byte: code, length, parameters. */
static void le_meta(const uint8_t *ev, int len)
{
	const uint8_t *p, *end = ev + len;
	int n, i;

	if (len < 4 || ev[0] != 0x3e)
		return;
	p = ev + 4;
	n = ev[3];
	if (ev[2] == 0x02) {			/* LE Advertising Report */
		report_events++;
		for (i = 0; i < n && p + 9 <= end; i++) {
			int dlen = p[8];

			if (p + 9 + dlen + 1 > end)
				break;
			seen(p[1], p + 2, (int8_t)p[9 + dlen]);
			p += 9 + dlen + 1;
		}
	} else if (ev[2] == 0x0d) {		/* LE Extended Advertising Report */
		report_events++;
		for (i = 0; i < n && p + 24 <= end; i++) {
			int dlen = p[23];

			if (p + 24 + dlen > end)
				break;
			ext_reports++;
			seen(p[2], p + 3, (int8_t)p[13]);
			p += 24 + dlen;
		}
	}
}

static void collect(int s, double seconds)
{
	double end = now() + seconds;
	uint8_t ev[300];

	for (;;) {
		struct pollfd p = { .fd = s, .events = POLLIN };
		int ms = (int)((end - now()) * 1000), n;

		if (ms <= 0)
			return;
		if (poll(&p, 1, ms) <= 0)
			continue;
		n = read(s, ev, sizeof(ev));
		if (n > 3 && ev[0] == 4)
			le_meta(ev + 1, n - 1);
	}
}

/* Scan on and off in quick succession; passive, nothing is transmitted. */
static int do_scancycle(int argc, char **argv)
{
	uint8_t legacy[7] = { 0, 0xa0, 0x00, 0xa0, 0x00, 0x00, 0x00 };
	uint8_t extp[8] = { 0x00, 0x00, 0x01, 0, 0xa0, 0x00, 0xa0, 0x00 };
	uint8_t en[6] = { 1, 0, 0, 0, 0, 0 }, status = 0xff, out[8];
	long count, on = 100, off = 100, i, failed = 0;
	double t, slowest = 0, t0;
	int s, ext = 0, k;

	if (argc < 1)
		return 2;
	count = atol(argv[0]);
	if (argc >= 2)
		on = atol(argv[1]);
	if (argc >= 3)
		off = atol(argv[2]);
	s = hci_socket(1);
	if (hci_cmd(s, 0x200b, legacy, sizeof(legacy), out, sizeof(out), &status) < 0)
		return 1;
	if (status == 0x0c || status == 0x01) {
		ext = 1;
		if (cmd_ok(s, "le set extended scan parameters", 0x2041, extp, sizeof(extp), out,
			   sizeof(out)) < 0)
			return 1;
	} else if (status) {
		printf("le set scan parameters: status 0x%02x\n", status);
		return 1;
	}
	t0 = now();
	for (i = 0; i < count && failed < 3; i++) {
		for (k = 1; k >= 0; k--) {
			en[0] = k;
			status = 0xff;
			t = now();
			if (hci_cmd(s, ext ? 0x2042 : 0x200c, en, ext ? 6 : 2, out, sizeof(out),
				    &status) < 0 || status)
				failed++;
			t = now() - t;
			if (t > slowest)
				slowest = t;
			collect(s, (k ? on : off) / 1000.0);
		}
	}
	printf("scancycle: %ld scans of %ld ms, %ld ms apart, in %.1f s: %ld commands failed, slowest answer %.0f ms, %lu reports\n",
	       i, on, off, now() - t0, failed, slowest * 1000, reports);
	return failed ? 1 : 0;
}

static int do_lescan(int argc, char **argv)
{
	int secs = 10, active = 0, dup = 0, ext = 0, i, s;
	uint8_t legacy[7] = { 0, 0xa0, 0x00, 0xa0, 0x00, 0x00, 0x00 };
	uint8_t extp[8] = { 0x00, 0x00, 0x01, 0, 0xa0, 0x00, 0xa0, 0x00 };
	uint8_t en[6] = { 1, 0, 0, 0, 0, 0 }, status = 0xff, out[8];
	unsigned long after;
	double t0, t1;

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "active"))
			active = 1;
		else if (!strcmp(argv[i], "dup"))
			dup = 1;
		else
			secs = atoi(argv[i]);
	}
	if (secs < 1 || secs > 600)
		return 2;
	legacy[0] = extp[3] = active;
	en[1] = dup;
	s = hci_socket(1);

	/*
	 * Legacy commands first, as hcitool. A controller that has been given
	 * extended advertising commands since its reset refuses them
	 * (Command Disallowed, 0x0c); then the extended ones are used.
	 */
	if (hci_cmd(s, 0x200b, legacy, sizeof(legacy), out, sizeof(out), &status) < 0)
		return 1;
	if (status == 0x0c || status == 0x01) {
		ext = 1;
		if (cmd_ok(s, "le set extended scan parameters", 0x2041, extp, sizeof(extp), out,
			   sizeof(out)) < 0)
			return 1;
		if (cmd_ok(s, "le set extended scan enable", 0x2042, en, 6, out, sizeof(out)) < 0)
			return 1;
	} else if (status) {
		printf("le set scan parameters: status 0x%02x\n", status);
		return 1;
	} else if (cmd_ok(s, "le set scan enable", 0x200c, en, 2, out, sizeof(out)) < 0) {
		return 1;
	}
	t0 = now();
	collect(s, secs);
	t1 = now();
	en[0] = 0;
	if (hci_cmd(s, ext ? 0x2042 : 0x200c, en, ext ? 6 : 2, out, sizeof(out), &status) < 0 ||
	    status)
		printf("scan disable: status 0x%02x\n", status);
	collect(s, 0.2);
	after = reports;
	collect(s, 1.0);
	after = reports - after;
	if (!reports) {
		printf("lescan %s %s %d s: no advertising report\n", active ? "active" : "passive",
		       ext ? "extended" : "legacy", secs);
		return 1;
	}
	printf("lescan %s %s %d s: %lu reports in %lu events (%.0f per second), %d advertisers (%d public, %d random), rssi %d to %d dBm, %lu reports in the second after disable\n",
	       active ? "active" : "passive", ext ? "extended" : "legacy", secs, reports,
	       report_events, reports / (t1 - t0), adv_count, adv_public, adv_count - adv_public,
	       rssi_min, rssi_max, after);
	/*
	 * The signal distribution, for comparing two antenna situations: the
	 * median over all reports, and per advertiser its strongest report
	 * (the weak ones are the first to go when reception gets worse).
	 */
	{
		unsigned long n = 0, half = 0, hist[256] = { 0 };
		int i, with = 0, weak = 0, rep_med = 127, adv_med = 127;

		for (i = 0; i < 256; i++)
			n += rssi_hist[i];
		for (i = 0; i < 256 && n; i++) {
			half += rssi_hist[i];
			if (2 * half >= n) {
				rep_med = i - 128;
				break;
			}
		}
		for (i = 0; i < adv_count; i++) {
			if (adv[i].best == 127)
				continue;
			with++;
			hist[adv[i].best + 128]++;
			if (adv[i].best < WEAK_DBM)
				weak++;
		}
		for (i = 0, half = 0; i < 256 && with; i++) {
			half += hist[i];
			if (2 * half >= (unsigned long)with) {
				adv_med = i - 128;
				break;
			}
		}
		printf("lescan signal: median of the reports %d dBm; advertisers by their strongest report: median %d dBm, %d of %d below %d dBm\n",
		       rep_med, adv_med, weak, with, WEAK_DBM);
	}
	return 0;
}

/* ------------------------------------------------------------------ mgmt */

static int mgmt_socket(void)
{
	struct sockaddr_hci a = { .hci_family = AF_BLUETOOTH, .hci_dev = HCI_DEV_NONE,
				  .hci_channel = HCI_CHANNEL_CONTROL };
	int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);

	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
		perror("management socket");
		exit(1);
	}
	return s;
}

/* Returns the length of the return parameters, or -1; *status: mgmt status. */
static int mgmt_cmd(int s, uint16_t op, uint16_t index, const void *params, int plen,
		    uint8_t *out, int outmax, uint8_t *status)
{
	uint8_t buf[600];
	double end = now() + 5;
	int n;

	buf[0] = op & 0xff;
	buf[1] = op >> 8;
	buf[2] = index & 0xff;
	buf[3] = index >> 8;
	buf[4] = plen & 0xff;
	buf[5] = plen >> 8;
	if (plen)
		memcpy(buf + 6, params, plen);
	if (write(s, buf, 6 + plen) != 6 + plen) {
		fprintf(stderr, "mgmt 0x%04x: write: %s\n", op, strerror(errno));
		return -1;
	}
	for (;;) {
		struct pollfd p = { .fd = s, .events = POLLIN };
		int ms = (int)((end - now()) * 1000), ev;

		if (ms <= 0 || poll(&p, 1, ms) <= 0) {
			fprintf(stderr, "mgmt 0x%04x: no answer\n", op);
			return -1;
		}
		n = read(s, buf, sizeof(buf));
		if (n < 9)
			continue;
		ev = buf[0] | buf[1] << 8;
		if ((ev != 1 && ev != 2) || (buf[6] | buf[7] << 8) != op)
			continue;
		*status = buf[8];
		n -= 9;
		if (n > outmax)
			n = outmax;
		if (n > 0)
			memcpy(out, buf + 9, n);
		return n;
	}
}

static void print_settings(const char *what, uint32_t v)
{
	static const char * const name[] = {
		"powered", "connectable", "fast-connectable", "discoverable", "bondable",
		"link-security", "ssp", "br/edr", "hs", "le", "advertising", "secure-conn",
		"debug-keys", "privacy", "configuration", "static-addr", "phy-configuration",
		"wide-band-speech", "cis-central", "cis-peripheral", "iso-broadcaster",
		"sync-receiver", "ll-privacy",
	};
	unsigned int i;

	printf("%s 0x%08x:", what, v);
	for (i = 0; i < sizeof(name) / sizeof(name[0]); i++)
		if (v & (1u << i))
			printf(" %s", name[i]);
	printf("\n");
}

static uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static int mgmt_info(int s, int verbose)
{
	uint8_t r[300], st = 0xff;
	int n, i;

	if (verbose) {
		n = mgmt_cmd(s, 0x0001, HCI_DEV_NONE, NULL, 0, r, sizeof(r), &st);
		if (n >= 3 && !st)
			printf("mgmt version %u.%u\n", r[0], r[1] | r[2] << 8);
		n = mgmt_cmd(s, 0x0003, HCI_DEV_NONE, NULL, 0, r, sizeof(r), &st);
		if (n >= 2 && !st) {
			printf("index list: %u controller%s:", r[0] | r[1] << 8,
			       (r[0] | r[1] << 8) == 1 ? "" : "s");
			for (i = 0; i < (r[0] | r[1] << 8) && 2 + 2 * i + 1 < n; i++)
				printf(" hci%u", r[2 + 2 * i] | r[3 + 2 * i] << 8);
			printf("\n");
		}
	}
	n = mgmt_cmd(s, 0x0004, dev_id, NULL, 0, r, sizeof(r), &st);
	if (n < 0 || st) {
		printf("mgmt read controller information: status 0x%02x\n", st);
		return 1;
	}
	if (n >= 20) {
		if (verbose)
			printf("hci%d: address %s, version 0x%02x, manufacturer 0x%04x, class %02x%02x%02x, name %s\n",
			       dev_id, all_zero(r, 6) ? "00:00:00:00:00:00" : "xx:xx:xx:xx:xx:xx (set)",
			       r[6], r[7] | r[8] << 8, r[19], r[18], r[17],
			       n > 20 && r[20] ? "set (not shown)" : "empty");
		if (verbose)
			print_settings("supported settings", le32(r + 9));
		print_settings("current settings", le32(r + 13));
	}
	return 0;
}

/*
 * The kernel scans by itself, passively and without an accept list, while
 * an advertisement monitor is registered, and reports what it hears as
 * Device Found events. That is the receive-only counterpart of "btmgmt find".
 */
static int mgmt_watch(int s, int secs)
{
	/* One pattern: AD type 0x01 (Flags), offset 0, length 1, value 0x06. */
	uint8_t mon[1 + 34] = { 1, 0x01, 0, 1, 0x06 }, rm[2], r[600], st = 0xff;
	unsigned long found = 0, other = 0;
	double end;
	int n, handle;

	n = mgmt_cmd(s, 0x0052, dev_id, mon, sizeof(mon), r, sizeof(r), &st);
	if (n < 2 || st) {
		printf("mgmt add advertisement patterns monitor: status 0x%02x\n", st);
		return 1;
	}
	handle = r[0] | r[1] << 8;
	end = now() + secs;
	for (;;) {
		struct pollfd p = { .fd = s, .events = POLLIN };
		int ms = (int)((end - now()) * 1000), ev;

		if (ms <= 0)
			break;
		if (poll(&p, 1, ms) <= 0)
			continue;
		n = read(s, r, sizeof(r));
		if (n < 6)
			continue;
		ev = r[0] | r[1] << 8;
		/* Device Found: address[6], type, rssi, flags[4], eir_len[2], eir. */
		if ((ev == 0x0012 || ev == 0x002f) && n >= 6 + 14) {
			const uint8_t *d = r + 6 + (ev == 0x002f ? 2 : 0);

			found++;
			/* Management address types: 1 LE public, 2 LE random. */
			seen(d[6] == 1 ? 0 : 1, d, (int8_t)d[7]);
		} else {
			other++;
		}
	}
	rm[0] = handle & 0xff;
	rm[1] = handle >> 8;
	n = mgmt_cmd(s, 0x0053, dev_id, rm, 2, r, sizeof(r), &st);
	if (n < 0 || st)
		printf("mgmt remove advertisement monitor: status 0x%02x\n", st);
	if (!found) {
		printf("mgmt watch %d s: no Device Found event (%lu other events)\n", secs, other);
		return 1;
	}
	printf("mgmt watch %d s: %lu Device Found events, %d advertisers (%d public, %d random), rssi %d to %d dBm, %lu other events\n",
	       secs, found, adv_count, adv_public, adv_count - adv_public, rssi_min, rssi_max,
	       other);
	return 0;
}

static int do_mgmt(int argc, char **argv)
{
	uint8_t r[16], st = 0xff, on;
	int s = mgmt_socket(), n;

	if (argc >= 1 && !strcmp(argv[0], "info"))
		return mgmt_info(s, 1);
	if (argc >= 2 && !strcmp(argv[0], "power")) {
		on = !strcmp(argv[1], "on");
		n = mgmt_cmd(s, 0x0005, dev_id, &on, 1, r, sizeof(r), &st);
		if (n < 0 || st) {
			printf("mgmt set powered %s: status 0x%02x\n", argv[1], st);
			return 1;
		}
		printf("mgmt set powered %s: ok\n", argv[1]);
		if (n >= 4)
			print_settings("current settings", le32(r));
		return 0;
	}
	if (argc >= 2 && !strcmp(argv[0], "watch"))
		return mgmt_watch(s, atoi(argv[1]));
	return 2;
}

int main(int argc, char **argv)
{
	int r = 2;

	argc--;
	argv++;
	if (argc >= 2 && !strcmp(argv[0], "-i")) {
		dev_id = atoi(argv[1]);
		argc -= 2;
		argv += 2;
	}
	if (argc >= 1) {
		if (!strcmp(argv[0], "up"))
			r = do_updown(1);
		else if (!strcmp(argv[0], "down"))
			r = do_updown(0);
		else if (!strcmp(argv[0], "info"))
			r = do_info();
		else if (!strcmp(argv[0], "cmd"))
			r = do_cmd(argc - 1, argv + 1);
		else if (!strcmp(argv[0], "scancycle"))
			r = do_scancycle(argc - 1, argv + 1);
		else if (!strcmp(argv[0], "lescan"))
			r = do_lescan(argc - 1, argv + 1);
		else if (!strcmp(argv[0], "mgmt"))
			r = do_mgmt(argc - 1, argv + 1);
	}
	if (r == 2)
		fprintf(stderr,
			"usage: s31bt [-i N] up | down | info | cmd OGF OCF [hex byte...] |\n"
			"       lescan [SECONDS] [active] [dup] | scancycle COUNT [ON_MS [OFF_MS]] |\n"
			"       mgmt info | mgmt power on|off |\n"
			"       mgmt watch SECONDS\n");
	return r;
}
