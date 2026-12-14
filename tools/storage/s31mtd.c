// SPDX-License-Identifier: MIT
/*
 * s31mtd: what the radio image needs to know about, and do with, the MTD
 * device "data" (the storage window of the flash, docs/storage/).
 *
 *   s31mtd dev                     print the device node, e.g. /dev/mtd1
 *   s31mtd info                    size, erase block size, writable or not
 *   s31mtd classify                one word on stdout, details on stderr:
 *                                    erased   every byte is ff
 *                                    jffs2    at least one erase block starts with
 *                                             a JFFS2 node (magic 0x1985)
 *                                    stage1   nothing but what the flash write tests
 *                                             of stage 1 left: the scratch sector and
 *                                             the two 64 KiB address patterns
 *                                    unknown  anything else
 *   s31mtd erase <off> <len>       erase blocks (hex, device offsets)
 *   s31mtd erase-used              erase every block that is not all ff
 *   s31mtd blank <off> <len>       exit 0 if the range reads ff
 *   s31mtd fill <off> <len> <seed>     write pseudo-random data (the range must be erased)
 *   s31mtd verify <off> <len> <seed>   compare with the same data
 *
 * A name other than "data" can be given with -n <name> before the command.
 * Nothing here decides what may be written: OpenSBI does, and a request it
 * refuses comes back as an I/O error.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <mtd/mtd-user.h>

/*
 * Where the tests of stage 1 wrote, as offsets inside the storage window
 * (flash 0x1c00000): the scratch sector at flash 0x1e00000 and the patterns
 * at flash 0x1f80000 and 0x1ff0000.
 */
static const struct { uint32_t off, len; } stage1_area[] = {
	{ 0x200000, 0x1000 },
	{ 0x380000, 0x10000 },
	{ 0x3f0000, 0x10000 },
};

static const char *name = "data";
static char devpath[32];
static struct mtd_info_user mi;

static int find_dev(void)
{
	char line[128], want[64];
	FILE *f = fopen("/proc/mtd", "r");
	int n;

	if (!f)
		return -1;
	snprintf(want, sizeof(want), "\"%s\"", name);
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "mtd%d:", &n) == 1 && strstr(line, want)) {
			fclose(f);
			snprintf(devpath, sizeof(devpath), "/dev/mtd%d", n);
			return 0;
		}
	}
	fclose(f);
	return -1;
}

static int open_dev(int flags)
{
	int fd;

	if (find_dev()) {
		fprintf(stderr, "s31mtd: no MTD device named \"%s\"\n", name);
		exit(2);
	}
	fd = open(devpath, flags);
	if (fd < 0 || ioctl(fd, MEMGETINFO, &mi)) {
		fprintf(stderr, "s31mtd: %s: %s\n", devpath, strerror(errno));
		exit(2);
	}
	return fd;
}

static void read_at(int fd, uint32_t off, uint8_t *buf, uint32_t len)
{
	if (pread(fd, buf, len, off) != (ssize_t)len) {
		fprintf(stderr, "s31mtd: read at %x: %s\n", off, strerror(errno));
		exit(2);
	}
}

static int all_ff(const uint8_t *p, uint32_t len)
{
	while (len--)
		if (*p++ != 0xff)
			return 0;
	return 1;
}

static int in_stage1_area(uint32_t off)
{
	unsigned int i;

	for (i = 0; i < sizeof(stage1_area) / sizeof(stage1_area[0]); i++)
		if (off >= stage1_area[i].off &&
		    off - stage1_area[i].off < stage1_area[i].len)
			return 1;
	return 0;
}

static int cmd_classify(void)
{
	int fd = open_dev(O_RDONLY);
	uint8_t *buf = malloc(mi.erasesize);
	uint32_t off, used = 0, jffs2 = 0, outside = 0, first_outside = 0;

	if (!buf)
		return 2;
	for (off = 0; off < mi.size; off += mi.erasesize) {
		read_at(fd, off, buf, mi.erasesize);
		if (all_ff(buf, mi.erasesize))
			continue;
		used++;
		if (buf[0] == 0x85 && buf[1] == 0x19)
			jffs2++;
		if (!in_stage1_area(off) && !outside++)
			first_outside = off;
	}
	fprintf(stderr, "s31mtd: %s: %u of %u blocks hold data, %u start with a JFFS2 node, %u lie outside the stage 1 test areas",
		devpath, used, mi.size / mi.erasesize, jffs2, outside);
	if (outside)
		fprintf(stderr, " (first at %x)", first_outside);
	fputc('\n', stderr);
	puts(!used ? "erased" : jffs2 ? "jffs2" : !outside ? "stage1" : "unknown");
	return 0;
}

static int erase_block(int fd, uint32_t off)
{
	struct erase_info_user ei = { .start = off, .length = mi.erasesize };

	if (ioctl(fd, MEMERASE, &ei)) {
		fprintf(stderr, "s31mtd: erase at %x: %s\n", off, strerror(errno));
		return -1;
	}
	return 0;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int cmd_erase(uint32_t start, uint32_t len, int used_only)
{
	int fd = open_dev(O_RDWR);
	uint8_t *buf = malloc(mi.erasesize);
	uint32_t off, n = 0;
	double t0 = now();

	if (!buf)
		return 2;
	if (used_only) {
		start = 0;
		len = mi.size;
	}
	if (start % mi.erasesize || len % mi.erasesize || start > mi.size ||
	    len > mi.size - start) {
		fprintf(stderr, "s31mtd: range not whole blocks inside the device\n");
		return 2;
	}
	for (off = start; off < start + len; off += mi.erasesize) {
		if (used_only) {
			read_at(fd, off, buf, mi.erasesize);
			if (all_ff(buf, mi.erasesize))
				continue;
		}
		if (erase_block(fd, off))
			return 1;
		n++;
	}
	fprintf(stderr, "s31mtd: %u blocks erased in %.2f s\n", n, now() - t0);
	return 0;
}

/* Byte i of the stream for a seed: one multiply and shift per byte. */
static uint8_t pattern(uint32_t off, uint32_t seed)
{
	uint32_t x = (off ^ (seed * 0x9e3779b9U)) * 2654435761U;

	x ^= x >> 15;
	x *= 2246822519U;
	return x >> 24;
}

static int cmd_data(const char *what, uint32_t start, uint32_t len, uint32_t seed)
{
	int wr = !strcmp(what, "fill"), blank = !strcmp(what, "blank");
	int fd = open_dev(wr ? O_RDWR : O_RDONLY);
	uint8_t buf[4096], want[4096];
	uint32_t off, n, i;
	double t0 = now();

	if (start > mi.size || len > mi.size - start) {
		fprintf(stderr, "s31mtd: range outside the device\n");
		return 2;
	}
	for (off = start; off < start + len; off += n) {
		n = start + len - off;
		if (n > sizeof(buf))
			n = sizeof(buf);
		for (i = 0; i < n; i++)
			want[i] = blank ? 0xff : pattern(off + i, seed);
		if (wr) {
			if (pwrite(fd, want, n, off) != (ssize_t)n) {
				fprintf(stderr, "s31mtd: write at %x: %s\n", off,
					strerror(errno));
				return 1;
			}
			continue;
		}
		read_at(fd, off, buf, n);
		for (i = 0; i < n; i++)
			if (buf[i] != want[i]) {
				fprintf(stderr, "s31mtd: %s: first difference at %x: %02x, expected %02x\n",
					what, off + i, buf[i], want[i]);
				return 1;
			}
	}
	fprintf(stderr, "s31mtd: %s %x bytes at %x: ok, %.2f s\n", what, len, start,
		now() - t0);
	return 0;
}

static uint32_t hex(const char *s)
{
	return strtoul(s, NULL, 16);
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "-n")) {
		name = argv[2];
		argv += 2;
		argc -= 2;
	}
	if (argc == 2 && !strcmp(argv[1], "dev")) {
		if (find_dev())
			return 1;
		puts(devpath);
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "info")) {
		close(open_dev(O_RDONLY));
		printf("%s \"%s\" size %x erase block %x %s\n", devpath, name,
		       mi.size, mi.erasesize,
		       mi.flags & MTD_WRITEABLE ? "writable" : "read only");
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "classify"))
		return cmd_classify();
	if (argc == 2 && !strcmp(argv[1], "erase-used"))
		return cmd_erase(0, 0, 1);
	if (argc == 4 && !strcmp(argv[1], "erase"))
		return cmd_erase(hex(argv[2]), hex(argv[3]), 0);
	if (argc == 4 && !strcmp(argv[1], "blank"))
		return cmd_data("blank", hex(argv[2]), hex(argv[3]), 0);
	if (argc == 5 && (!strcmp(argv[1], "fill") || !strcmp(argv[1], "verify")))
		return cmd_data(argv[1], hex(argv[2]), hex(argv[3]),
				strtoul(argv[4], NULL, 0));
	fprintf(stderr, "usage: s31mtd [-n name] dev | info | classify | erase-used |\n"
		"       erase <off> <len> | blank <off> <len> |\n"
		"       fill <off> <len> <seed> | verify <off> <len> <seed>   (hex offsets)\n");
	return 2;
}
