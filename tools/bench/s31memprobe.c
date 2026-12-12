/*
 * s31memprobe: memory pattern tests for the ESP32-S31 PSRAM.
 *
 *   s31memprobe dev <phys-hex> <size-hex> [rounds]
 *       Maps a physical range from /dev/mem (meant for PSRAM that the kernel
 *       does not use, for example 0x51000000 0x01000000 while the device tree
 *       declares 16 MB) and runs, per round:
 *         1. every 32-bit word = its own physical address, then verify;
 *         2. every word = complement of its address, then verify;
 *         3. walking one and walking zero on one page per megabyte.
 *       Pass 1 is the aliasing check inside the range: two addresses that
 *       reach the same cell cannot both read back their own address.
 *       DO NOT point it at memory the kernel uses.
 *
 *   s31memprobe anon <MiB> [rounds]
 *       Allocates anonymous memory, and per round writes every word with its
 *       virtual address (xor the round number), verifies, writes the
 *       complement, verifies. Prints how many of its pages lie at or above
 *       physical 0x51000000 (from /proc/self/pagemap, needs root).
 *
 *   s31memprobe read <phys-hex> <size-hex> [reps]
 *       Maps the range read-only from /dev/mem and times a sequential
 *       word read of it (MB/s). Writes nothing, so it may be pointed at
 *       memory the kernel uses: it compares the read speed of the lower and
 *       the upper half of the die.
 *
 *   s31memprobe sum <phys-hex> <size-hex>
 *       Maps the range read-only from /dev/mem and prints one FNV-1a hash
 *       per 4 KiB page ("<phys> <hash>", paced for the USB console). With a
 *       non-XIP kernel, "sum 50000000 <image size>" can be compared with
 *       the same hashes of the Image file to see whether kernel text or
 *       read-only data changed in memory.
 *
 * The range is far larger than the 64 KB data cache, so the verify passes of
 * 1 and 2 read from the die. Pass 3 touches little memory; between writing
 * and verifying it reads 256 KB elsewhere to push the pages out of the cache
 * (assumed to work, not proven).
 *
 * Exit status 0 only if no word mismatched.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static unsigned long long errors;
static volatile uint32_t sink;

static uint64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void bad(const char *pass, uint32_t addr, uint32_t want, uint32_t got)
{
	if (errors++ < 16)
		printf("  MISMATCH %s at %08x: wrote %08x read %08x (xor %08x)\n",
		       pass, (unsigned)addr, (unsigned)want, (unsigned)got,
		       (unsigned)(want ^ got));
}

/* Word i of the buffer holds (base + 4*i) ^ x. */
static void fill_addr(volatile uint32_t *p, uint32_t words, uint32_t base, uint32_t x)
{
	for (uint32_t i = 0; i < words; i++)
		p[i] = (base + 4 * i) ^ x;
}

static void check_addr(const char *pass, volatile uint32_t *p, uint32_t words,
		       uint32_t base, uint32_t x)
{
	for (uint32_t i = 0; i < words; i++) {
		uint32_t got = p[i], want = (base + 4 * i) ^ x;

		if (got != want)
			bad(pass, base + 4 * i, want, got);
	}
}

static void evict(volatile uint32_t *p, uint32_t words)
{
	uint32_t s = 0, n = words < 65536 ? words : 65536;

	for (uint32_t i = 0; i < n; i++)
		s += p[words - 1 - i];
	sink = s;
}

static void walking(volatile uint32_t *p, uint32_t size, uint32_t base)
{
	uint32_t words = size / 4;

	for (int inv = 0; inv < 2; inv++) {
		for (int b = 0; b < 32; b++) {
			for (uint32_t off = 0; off + 4096 <= size; off += 1u << 20)
				for (uint32_t i = 0; i < 1024; i++) {
					uint32_t v = 1u << ((i + b) & 31);

					p[off / 4 + i] = inv ? ~v : v;
				}
			evict(p, words);
			for (uint32_t off = 0; off + 4096 <= size; off += 1u << 20)
				for (uint32_t i = 0; i < 1024; i++) {
					uint32_t v = 1u << ((i + b) & 31);
					uint32_t want = inv ? ~v : v;
					uint32_t got = p[off / 4 + i];

					if (got != want)
						bad(inv ? "walking0" : "walking1",
						    base + off + 4 * i, want, got);
				}
		}
	}
}

static int do_dev(uint32_t phys, uint32_t size, int rounds)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	volatile uint32_t *p;
	uint32_t words = size / 4;

	if (fd < 0) {
		perror("/dev/mem");
		return 2;
	}
	p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, phys);
	if (p == MAP_FAILED) {
		perror("mmap /dev/mem");
		return 2;
	}
	printf("dev: physical %08x..%08x (%u KiB), %d round(s)\n", (unsigned)phys,
	       (unsigned)(phys + size - 1), (unsigned)(size >> 10), rounds);
	for (int r = 0; r < rounds; r++) {
		uint64_t t0 = now_ms(), t1, t2, t3;
		unsigned long long e0 = errors;

		fill_addr(p, words, phys, 0);
		check_addr("address", p, words, phys, 0);
		t1 = now_ms();
		fill_addr(p, words, phys, 0xffffffffu);
		check_addr("complement", p, words, phys, 0xffffffffu);
		t2 = now_ms();
		walking(p, size, phys);
		t3 = now_ms();
		printf("round %d: address %u ms, complement %u ms, walking %u ms, mismatches %llu\n",
		       r + 1, (unsigned)(t1 - t0), (unsigned)(t2 - t1),
		       (unsigned)(t3 - t2), errors - e0);
		fflush(stdout);
	}
	munmap((void *)p, size);
	close(fd);
	return 0;
}

static int do_read(uint32_t phys, uint32_t size, int reps)
{
	int fd = open("/dev/mem", O_RDONLY);
	volatile uint32_t *p;
	uint32_t words = size / 4;

	if (fd < 0) {
		perror("/dev/mem");
		return 2;
	}
	p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, phys);
	if (p == MAP_FAILED) {
		perror("mmap /dev/mem");
		return 2;
	}
	for (int r = 0; r < reps; r++) {
		struct timespec a, b;
		uint32_t s = 0;
		uint64_t ns;

		clock_gettime(CLOCK_MONOTONIC, &a);
		for (uint32_t i = 0; i < words; i++)
			s += p[i];
		clock_gettime(CLOCK_MONOTONIC, &b);
		sink = s;
		ns = (uint64_t)(b.tv_sec - a.tv_sec) * 1000000000ull + b.tv_nsec - a.tv_nsec;
		printf("read %08x..%08x: %u us, %u ns/word, %u.%u MB/s\n", (unsigned)phys,
		       (unsigned)(phys + size - 1), (unsigned)(ns / 1000),
		       (unsigned)(ns / words),
		       (unsigned)((uint64_t)size * 1000 / ns),
		       (unsigned)((uint64_t)size * 10000 / ns % 10));
	}
	munmap((void *)p, size);
	close(fd);
	return 0;
}

static int do_sum(uint32_t phys, uint32_t size)
{
	int fd = open("/dev/mem", O_RDONLY);
	const uint8_t *p;

	if (fd < 0) {
		perror("/dev/mem");
		return 2;
	}
	p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, phys);
	if (p == MAP_FAILED) {
		perror("mmap /dev/mem");
		return 2;
	}
	for (uint32_t off = 0; off + 4096 <= size; off += 4096) {
		uint32_t h = 2166136261u;

		for (uint32_t i = 0; i < 4096; i++)
			h = (h ^ p[off + i]) * 16777619u;
		printf("%08x %08x\n", (unsigned)(phys + off), (unsigned)h);
		if ((off & 0x7fff) == 0x7000) {
			fflush(stdout);
			usleep(20000);
		}
	}
	printf("sum-end\n");
	return 0;
}

/* Pages of [p, p+size) whose frame is at or above physical 0x51000000. */
static void where(void *p, uint32_t size)
{
	int fd = open("/proc/self/pagemap", O_RDONLY);
	uint32_t pages = size / 4096, present = 0, high = 0, lo = ~0u, hi = 0;

	if (fd < 0) {
		printf("pagemap: not available\n");
		return;
	}
	for (uint32_t i = 0; i < pages; i++) {
		uint64_t e;
		off_t off = (off_t)(((uintptr_t)p / 4096 + i) * 8);

		if (pread(fd, &e, 8, off) != 8)
			break;
		if (!(e >> 63))
			continue;
		present++;
		uint32_t pfn = (uint32_t)(e & ((1ull << 55) - 1));
		if (!pfn)
			continue;
		if (pfn >= 0x51000)
			high++;
		if (pfn < lo)
			lo = pfn;
		if (pfn > hi)
			hi = pfn;
	}
	close(fd);
	printf("pagemap: %u of %u pages present, %u at or above 0x51000000, frames %05x000..%05x000\n",
	       (unsigned)present, (unsigned)pages, (unsigned)high, (unsigned)lo, (unsigned)hi);
}

static int do_anon(uint32_t mib, int rounds)
{
	uint32_t size = mib << 20, words = size / 4;
	volatile uint32_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE,
				    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (p == MAP_FAILED) {
		perror("mmap");
		return 2;
	}
	printf("anon: %u MiB at virtual %08x, %d round(s)\n", (unsigned)mib,
	       (unsigned)(uintptr_t)p, rounds);
	for (int r = 0; r < rounds; r++) {
		uint64_t t0 = now_ms();
		unsigned long long e0 = errors;
		uint32_t x = (uint32_t)r * 0x01010101u;

		fill_addr(p, words, (uint32_t)(uintptr_t)p, x);
		if (r == 0)
			where((void *)p, size);
		check_addr("address", p, words, (uint32_t)(uintptr_t)p, x);
		fill_addr(p, words, (uint32_t)(uintptr_t)p, ~x);
		check_addr("complement", p, words, (uint32_t)(uintptr_t)p, ~x);
		printf("round %d: %u ms, mismatches %llu\n", r + 1,
		       (unsigned)(now_ms() - t0), errors - e0);
		fflush(stdout);
	}
	munmap((void *)p, size);
	return 0;
}

int main(int argc, char **argv)
{
	int rc = 1;

	if (argc >= 4 && !strcmp(argv[1], "dev"))
		rc = do_dev(strtoul(argv[2], NULL, 16), strtoul(argv[3], NULL, 16),
			    argc > 4 ? atoi(argv[4]) : 1);
	else if (argc >= 4 && !strcmp(argv[1], "read"))
		return do_read(strtoul(argv[2], NULL, 16), strtoul(argv[3], NULL, 16),
			       argc > 4 ? atoi(argv[4]) : 1);
	else if (argc >= 4 && !strcmp(argv[1], "sum"))
		return do_sum(strtoul(argv[2], NULL, 16), strtoul(argv[3], NULL, 16));
	else if (argc >= 3 && !strcmp(argv[1], "anon"))
		rc = do_anon(strtoul(argv[2], NULL, 0), argc > 3 ? atoi(argv[3]) : 1);
	else
		fprintf(stderr, "usage: s31memprobe dev <phys-hex> <size-hex> [rounds]\n"
				"       s31memprobe read <phys-hex> <size-hex> [reps]\n"
				"       s31memprobe sum <phys-hex> <size-hex>\n"
				"       s31memprobe anon <MiB> [rounds]\n");
	if (rc)
		return rc;
	printf("RESULT: %s, %llu mismatched words\n", errors ? "FAIL" : "PASS", errors);
	return errors ? 1 : 0;
}
