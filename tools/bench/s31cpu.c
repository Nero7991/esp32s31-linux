/*
 * s31cpu: run a command and print where the CPU time went meanwhile:
 * per CPU (user, system, irq, softirq, idle, from /proc/stat) and per thread
 * (every thread that used at least one tick, from /proc/<pid>/stat), plus the
 * change of every line of /proc/interrupts and /proc/softirqs that moved.
 *
 *   s31cpu <command> [args...]
 *   s31cpu -s <seconds>            just watch
 *
 * Tick sampling (HZ=250): a handler that runs with interrupts off is charged
 * to whatever runs when the delayed tick is finally taken, not to "irq".
 *
 * Build (static, for the radio image):
 *   src/out-radio/host/bin/riscv64-esp-linux-musl-gcc -O2 -static \
 *       -o s31cpu tools/bench/s31cpu.c
 */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAXT 256
#define MAXL 64

struct thr { int pid; char name[20]; unsigned long ut, st; };
struct snap {
	unsigned long long cpu[4][8];
	int ncpu;
	struct thr t[MAXT];
	int nt;
	char iname[MAXL][40];
	unsigned long long ival[MAXL][2];
	int ni;
	double when;
};

static void take(struct snap *s)
{
	char line[512], path[64];
	struct dirent *de;
	struct timespec ts;
	FILE *f;
	DIR *d;

	memset(s, 0, sizeof(*s));
	clock_gettime(CLOCK_MONOTONIC, &ts);
	s->when = ts.tv_sec + ts.tv_nsec / 1e9;
	f = fopen("/proc/stat", "r");
	while (f && fgets(line, sizeof(line), f)) {
		int c;
		unsigned long long *v;

		if (strncmp(line, "cpu", 3) || !isdigit((unsigned char)line[3]))
			continue;
		c = atoi(line + 3);
		if (c >= 4)
			continue;
		v = s->cpu[c];
		sscanf(strchr(line, ' '), "%llu %llu %llu %llu %llu %llu %llu",
		       &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
		if (c + 1 > s->ncpu)
			s->ncpu = c + 1;
	}
	if (f)
		fclose(f);
	d = opendir("/proc");
	while (d && (de = readdir(d)) && s->nt < MAXT) {
		char *p, *q;
		struct thr *t = &s->t[s->nt];

		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		snprintf(path, sizeof(path), "/proc/%s/stat", de->d_name);
		f = fopen(path, "r");
		if (!f)
			continue;
		if (fgets(line, sizeof(line), f) && (p = strchr(line, '(')) && (q = strrchr(line, ')'))) {
			*q = 0;
			t->pid = atoi(de->d_name);
			snprintf(t->name, sizeof(t->name), "%s", p + 1);
			/* after ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime */
			sscanf(q + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &t->ut, &t->st);
			s->nt++;
		}
		fclose(f);
	}
	if (d)
		closedir(d);
	for (int k = 0; k < 2; k++) {
		f = fopen(k ? "/proc/softirqs" : "/proc/interrupts", "r");
		if (f && fgets(line, sizeof(line), f)) {	/* header */
			while (fgets(line, sizeof(line), f) && s->ni < MAXL) {
				char *p = strchr(line, ':'), *e;

				if (!p)
					continue;
				*p++ = 0;
				s->ival[s->ni][0] = strtoull(p, &e, 10);
				s->ival[s->ni][1] = strtoull(e, &e, 10);
				while (*e == ' ')
					e++;
				e[strcspn(e, "\n")] = 0;
				/* keep the last word of the description */
				if (strrchr(e, ' '))
					e = strrchr(e, ' ') + 1;
				snprintf(s->iname[s->ni], sizeof(s->iname[0]), "%s%s %s",
					 k ? "softirq " : "irq ", line + strspn(line, " "), k ? "" : e);
				s->ni++;
			}
		}
		if (f)
			fclose(f);
	}
}

int main(int argc, char **argv)
{
	static struct snap a, b;
	static const char *col[] = { "user", "nice", "sys", "idle", "iowait", "irq", "softirq" };
	long hz = sysconf(_SC_CLK_TCK);
	double dt;
	int st = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: s31cpu <command> [args...] | s31cpu -s <seconds>\n");
		return 2;
	}
	take(&a);
	if (!strcmp(argv[1], "-s") && argc > 2) {
		sleep(atoi(argv[2]));
	} else {
		pid_t pid = fork();

		if (!pid) {
			execvp(argv[1], argv + 1);
			perror(argv[1]);
			_exit(127);
		}
		waitpid(pid, &st, 0);
	}
	take(&b);
	dt = b.when - a.when;
	printf("s31cpu: %.2f s\n", dt);
	for (int c = 0; c < b.ncpu; c++) {
		printf("s31cpu: cpu%d", c);
		for (int k = 0; k < 7; k++) {
			if (k == 1 || k == 4)
				continue;
			printf(" %s %.1f%%", col[k], 100.0 * (b.cpu[c][k] - a.cpu[c][k]) / hz / dt);
		}
		printf("\n");
	}
	for (int i = 0; i < b.nt; i++) {
		unsigned long ut = b.t[i].ut, stt = b.t[i].st;

		for (int j = 0; j < a.nt; j++)
			if (a.t[j].pid == b.t[i].pid) {
				ut -= a.t[j].ut;
				stt -= a.t[j].st;
				break;
			}
		if (ut + stt)
			printf("s31cpu: thread %-16s pid %-5d user %.1f%% sys %.1f%%\n", b.t[i].name,
			       b.t[i].pid, 100.0 * ut / hz / dt, 100.0 * stt / hz / dt);
	}
	for (int i = 0; i < b.ni && i < a.ni; i++) {
		unsigned long long d0 = b.ival[i][0] - a.ival[i][0], d1 = b.ival[i][1] - a.ival[i][1];

		if (d0 + d1 >= 10)
			printf("s31cpu: %-28s cpu0 %.0f/s cpu1 %.0f/s\n", b.iname[i], d0 / dt, d1 / dt);
	}
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}
