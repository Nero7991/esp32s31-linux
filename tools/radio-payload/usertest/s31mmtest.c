// SPDX-License-Identifier: GPL-2.0-only
/*
 * User-space checks for the ESP32-S31 radio kernel changes:
 *  - the identity windows cannot be mapped by a process (fixed or hinted),
 *  - they are not readable from user mode (SIGSEGV, not data),
 *  - F instructions are not available to user processes (SIGILL), which is
 *    what lets the radio driver own the F registers,
 *  - processes still fork and exit normally with the extra page table entries.
 *
 *
 * "s31mmtest spin SECONDS CPU" instead keeps user-mode code and a stream of
 * short-lived child processes (new page tables) running on one CPU, as
 * background load while the radio works, so that radio interrupts hit user
 * mode and many different page tables.
 *
 * Build: riscv64-esp-linux-musl-gcc -static -O1 -o s31mmtest s31mmtest.c
 */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <stdlib.h>
#include <time.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static const unsigned long win[] = {
	0x20000000, 0x20400000, 0x20800000, 0x2c000000, 0x2f000000, 0x2f800000,
};

static sigjmp_buf env;
static volatile int got;

static void on_sig(int sig)
{
	got = sig;
	siglongjmp(env, 1);
}

static int fails;

static void check(int ok, const char *what)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		fails++;
}

static int probe_read(unsigned long addr)
{
	got = 0;
	if (!sigsetjmp(env, 1)) {
		volatile unsigned int v = *(volatile unsigned int *)addr;
		(void)v;
	}
	return got;
}

static int spin(int seconds, int cpu)
{
	time_t end = time(NULL) + seconds;
	unsigned long loops = 0, kids = 0;
	volatile unsigned int x = 1;
	cpu_set_t set;

	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set))
		perror("sched_setaffinity");
	while (time(NULL) < end) {
		unsigned int i;
		pid_t pid;

		for (i = 0; i < 2000000; i++)
			x = x * 1664525u + 1013904223u;
		loops++;
		pid = fork();
		if (pid == 0) {
			for (i = 0; i < 200000; i++)
				x = x * 1664525u + 1013904223u;
			_exit(0);
		}
		if (pid > 0) {
			waitpid(pid, NULL, 0);
			kids++;
		}
	}
	printf("spin: cpu%d, %lu loops, %lu children\n", cpu, loops, kids);
	return 0;
}

int main(int argc, char **argv)
{
	char msg[96];
	unsigned int i;
	void *p;
	int n;

	if (argc == 4 && !strcmp(argv[1], "spin"))
		return spin(atoi(argv[2]), atoi(argv[3]));

	signal(SIGSEGV, on_sig);
	signal(SIGILL, on_sig);
	signal(SIGBUS, on_sig);

	for (i = 0; i < sizeof(win) / sizeof(win[0]); i++) {
		errno = 0;
		p = mmap((void *)win[i], 4096, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		snprintf(msg, sizeof(msg), "mmap MAP_FIXED at %08lx refused (%s)", win[i],
			 p == MAP_FAILED ? strerror(errno) : "MAPPED");
		check(p == MAP_FAILED, msg);

		errno = 0;
		p = mmap((void *)(win[i] + 0x3ff000), 8192, PROT_READ,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		snprintf(msg, sizeof(msg), "mmap MAP_FIXED across the end of %08lx refused (%s)",
			 win[i], p == MAP_FAILED ? strerror(errno) : "MAPPED");
		check(p == MAP_FAILED, msg);

		errno = 0;
		p = mmap((void *)(win[i] + 0x1000), 4096, PROT_READ,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		snprintf(msg, sizeof(msg), "mmap hint inside %08lx not honoured (%s)", win[i],
			 p == MAP_FAILED ? strerror(errno) : "got another address or the hint");
		check(p == MAP_FAILED || (unsigned long)p < win[i] ||
		      (unsigned long)p >= win[i] + 0x400000, msg);

		n = probe_read(win[i] + 0x10);
		snprintf(msg, sizeof(msg), "user read at %08lx faults (signal %d)", win[i] + 0x10, n);
		check(n == SIGSEGV, msg);
	}

	/* Just below a window still works. */
	p = mmap((void *)(0x20000000 - 0x2000), 4096, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	check(p != MAP_FAILED && (*(int *)p = 1), "mmap MAP_FIXED just below the first window works");

	got = 0;
	if (!sigsetjmp(env, 1))
		__asm__ volatile(".word 0xf0000053");	/* fmv.w.x ft0, zero */
	snprintf(msg, sizeof(msg), "F instruction in user mode traps (signal %d)", got);
	check(got == SIGILL, msg);

	for (i = 0, n = 0; i < 40; i++) {
		pid_t pid = fork();
		int st;

		if (pid == 0)
			_exit(probe_read(0x2f000010) == SIGSEGV ? 0 : 1);
		if (pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && !WEXITSTATUS(st))
			n++;
	}
	snprintf(msg, sizeof(msg), "40 forked children fault on the window and exit cleanly (%d ok)", n);
	check(n == 40, msg);

	printf("s31mmtest: %d failures\n", fails);
	return fails ? 1 : 0;
}
