// SPDX-License-Identifier: GPL-2.0-only
/*
 * s31gpio: look at GPIO lines and input keys without libgpiod or evtest
 * (neither fits the image comfortably).
 *
 *   s31gpio info [chip] <line>...   name, consumer and flags of lines
 *   s31gpio get  [chip] <line>...   request lines as inputs and print values
 *   s31gpio key  <event device> <key code>
 *                                   current state of a key (EVIOCGKEY)
 *
 * chip is a /dev/gpiochipN path, default /dev/gpiochip0. "get" fails with
 * EBUSY on a line that a kernel driver holds (for example the BOOT button
 * under gpio-keys); use "key" for those.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/gpio.h>
#include <linux/input.h>

static int usage(void)
{
	fprintf(stderr,
		"usage: s31gpio info|get [/dev/gpiochipN] <line>...\n"
		"       s31gpio key <event device> <key code>\n");
	return 2;
}

static int cmd_key(const char *dev, const char *code_s)
{
	unsigned char keys[KEY_MAX / 8 + 1];
	char name[64] = "?";
	int code = atoi(code_s);
	int fd = open(dev, O_RDONLY);

	if (fd < 0 || code < 0 || code > KEY_MAX) {
		perror(dev);
		return 1;
	}
	ioctl(fd, EVIOCGNAME(sizeof(name)), name);
	memset(keys, 0, sizeof(keys));
	if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0) {
		perror("EVIOCGKEY");
		return 1;
	}
	printf("%s (%s): key %d is %s\n", dev, name, code,
	       keys[code / 8] & (1 << (code % 8)) ? "pressed" : "released");
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	const char *chip = "/dev/gpiochip0";
	struct gpiochip_info ci;
	int i, fd, first = 2, get;

	if (argc < 3)
		return usage();
	if (!strcmp(argv[1], "key"))
		return argc == 4 ? cmd_key(argv[2], argv[3]) : usage();
	get = !strcmp(argv[1], "get");
	if (!get && strcmp(argv[1], "info"))
		return usage();
	if (argv[2][0] == '/') {
		chip = argv[2];
		first = 3;
	}
	fd = open(chip, O_RDONLY);
	if (fd < 0 || ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &ci) < 0) {
		perror(chip);
		return 1;
	}
	printf("%s: %s, %u lines\n", ci.name, ci.label, ci.lines);

	for (i = first; i < argc; i++) {
		struct gpio_v2_line_info li;

		memset(&li, 0, sizeof(li));
		li.offset = atoi(argv[i]);
		if (ioctl(fd, GPIO_V2_GET_LINEINFO_IOCTL, &li) < 0) {
			printf("line %s: %s\n", argv[i], strerror(errno));
			continue;
		}
		printf("line %u: name \"%s\" consumer \"%s\"%s%s%s%s%s%s", li.offset,
		       li.name, li.consumer,
		       li.flags & GPIO_V2_LINE_FLAG_USED ? " used" : " free",
		       li.flags & GPIO_V2_LINE_FLAG_INPUT ? " input" : "",
		       li.flags & GPIO_V2_LINE_FLAG_OUTPUT ? " output" : "",
		       li.flags & GPIO_V2_LINE_FLAG_ACTIVE_LOW ? " active-low" : "",
		       li.flags & GPIO_V2_LINE_FLAG_BIAS_PULL_UP ? " pull-up" : "",
		       li.flags & GPIO_V2_LINE_FLAG_OPEN_DRAIN ? " open-drain" : "");
		if (get) {
			struct gpio_v2_line_request req;
			struct gpio_v2_line_values val;

			memset(&req, 0, sizeof(req));
			req.offsets[0] = li.offset;
			req.num_lines = 1;
			req.config.flags = GPIO_V2_LINE_FLAG_INPUT;
			strcpy(req.consumer, "s31gpio");
			if (ioctl(fd, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
				printf(" value: %s\n", strerror(errno));
				continue;
			}
			memset(&val, 0, sizeof(val));
			val.mask = 1;
			if (ioctl(req.fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &val) < 0)
				printf(" value: %s", strerror(errno));
			else
				printf(" value %d", (int)(val.bits & 1));
			close(req.fd);
		}
		printf("\n");
	}
	close(fd);
	return 0;
}
