/*
 * s31isatest: checks that the ESP32-S31 cores execute Zba, Zbb, Zbs, Zcb and Zcmp
 * correctly under Linux, against reference code in plain C.
 *
 * This file is compiled with -march=rv32imac_zicsr_zifencei: the reference must not
 * use the instructions it checks. isa-ops.S and zcmp-ops.S hold one function per
 * instruction; isa-cgen.c is compiled with the extensions so that the compiler's own
 * use of them is checked as well. Build: tools/isa/build.sh.
 *
 *   s31isatest              all checks once, then from a signal handler, then
 *                           threads on both CPUs (default 10 s)
 *   s31isatest <seconds>    the same with another duration for the thread part
 *   s31isatest misaligned   misaligned c.lhu, c.lh, c.sh and lw in a child process
 *
 * Exit status 0 when every check passed.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef uint32_t u32;
typedef int32_t s32;

/* isa-ops.S */
#define B(n) extern u32 t_##n(u32, u32);
#define U(n) extern u32 t_##n(u32);
B(sh1add) B(sh2add) B(sh3add)
B(andn) B(orn) B(xnor) B(min) B(minu) B(max) B(maxu) B(rol) B(ror)
U(clz) U(ctz) U(cpop) U(sext_b) U(sext_h) U(zext_h) U(orc_b) U(rev8)
U(rori_1) U(rori_13) U(rori_31)
B(bclr) B(bset) B(binv) B(bext)
U(bclri_0) U(bclri_31) U(bseti_5) U(bseti_31) U(binvi_17) U(bexti_0) U(bexti_31)
U(c_zext_b) U(c_sext_b) U(c_zext_h) U(c_sext_h) U(c_not) B(c_mul)
extern u32 t_c_lbu_0(const void *), t_c_lbu_1(const void *), t_c_lbu_2(const void *),
	t_c_lbu_3(const void *), t_c_lhu_0(const void *), t_c_lhu_2(const void *),
	t_c_lh_0(const void *), t_c_lh_2(const void *);
extern void t_c_sb_0(void *, u32), t_c_sb_1(void *, u32), t_c_sb_2(void *, u32),
	t_c_sb_3(void *, u32), t_c_sh_0(void *, u32), t_c_sh_2(void *, u32);
/* zcmp-ops.S */
extern void z_pp_all64(u32 *), z_pp_all112(u32 *), z_pp_s3_64(u32 *), z_pp_ra16(u32 *),
	z_pp_s0_32(u32 *);
extern u32 z_popret(u32, u32 *), z_popretz(u32 *);
extern void z_mv(u32, u32, u32 *);
/* isa-cgen.c */
extern u32 g_popcount(u32), g_clz(u32), g_ctz(u32), g_bswap(u32), g_rotl(u32, u32),
	g_min(u32, u32), g_maxu(u32, u32), g_andn(u32, u32), g_bset(u32, u32),
	g_bext(u32, u32), g_index(const u32 *, u32), g_index8(const uint64_t *, u32),
	g_zexth(u32), g_sextb(u32), g_not(u32);

/* Reference implementations, plain RV32IMAC code. */
static u32 r_rol(u32 a, u32 s) { s &= 31; return s ? (a << s) | (a >> (32 - s)) : a; }
static u32 r_ror(u32 a, u32 s) { s &= 31; return s ? (a >> s) | (a << (32 - s)) : a; }
static u32 r_clz(u32 a) { u32 n = 0; for (int i = 31; i >= 0 && !(a >> i & 1); i--) n++; return n; }
static u32 r_ctz(u32 a) { u32 n = 0; for (int i = 0; i < 32 && !(a >> i & 1); i++) n++; return n; }
static u32 r_cpop(u32 a) { u32 n = 0; for (int i = 0; i < 32; i++) n += a >> i & 1; return n; }
static u32 r_orcb(u32 a)
{
	u32 r = 0;
	for (int i = 0; i < 4; i++)
		if (a >> (8 * i) & 0xff)
			r |= 0xffu << (8 * i);
	return r;
}
static u32 r_rev8(u32 a)
{
	return (a >> 24) | (a >> 8 & 0xff00) | (a << 8 & 0xff0000) | (a << 24);
}
static u32 r_sextb(u32 a) { return (u32)(s32)(int8_t)(a & 0xff); }
static u32 r_sexth(u32 a) { return (u32)(s32)(int16_t)(a & 0xffff); }

static const u32 edge[] = {
	0, 1, 2, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000,
	0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff, 0x12345678,
	0x9abcdef0, 0x00ff00ff, 0xff00ff00, 31, 32, 33, 63, 0x55555555, 0xaaaaaaaa,
};
#define NEDGE (sizeof(edge) / sizeof(edge[0]))

static inline u32 xs(u32 *s)
{
	u32 x = *s;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	return *s = x;
}

struct fail {
	const char *op;
	u32 a, b, got, want;
};

/* Where failures are reported. The thread and signal runs keep the first one each. */
struct result {
	unsigned long checks, fails;
	struct fail first;
};

static void bad(struct result *r, const char *op, u32 a, u32 b, u32 got, u32 want)
{
	if (!r->fails++)
		r->first = (struct fail){ op, a, b, got, want };
}

#define CK(op, a, b, got, want) do { u32 g_ = (got), w_ = (want); r->checks++; \
	if (g_ != w_) bad(r, op, a, b, g_, w_); } while (0)

static void check_pair(struct result *r, u32 a, u32 b)
{
	CK("sh1add", a, b, t_sh1add(a, b), (a << 1) + b);
	CK("sh2add", a, b, t_sh2add(a, b), (a << 2) + b);
	CK("sh3add", a, b, t_sh3add(a, b), (a << 3) + b);
	CK("andn", a, b, t_andn(a, b), a & ~b);
	CK("orn", a, b, t_orn(a, b), a | ~b);
	CK("xnor", a, b, t_xnor(a, b), ~(a ^ b));
	CK("min", a, b, t_min(a, b), (s32)a < (s32)b ? a : b);
	CK("minu", a, b, t_minu(a, b), a < b ? a : b);
	CK("max", a, b, t_max(a, b), (s32)a > (s32)b ? a : b);
	CK("maxu", a, b, t_maxu(a, b), a > b ? a : b);
	CK("rol", a, b, t_rol(a, b), r_rol(a, b));
	CK("ror", a, b, t_ror(a, b), r_ror(a, b));
	CK("bclr", a, b, t_bclr(a, b), a & ~(1u << (b & 31)));
	CK("bset", a, b, t_bset(a, b), a | (1u << (b & 31)));
	CK("binv", a, b, t_binv(a, b), a ^ (1u << (b & 31)));
	CK("bext", a, b, t_bext(a, b), a >> (b & 31) & 1);
	CK("c.mul", a, b, t_c_mul(a, b), a * b);
	/* compiler-generated code (isa-cgen.c) */
	CK("cc:rotl", a, b, g_rotl(a, b), r_rol(a, b));
	CK("cc:min", a, b, g_min(a, b), (s32)a < (s32)b ? a : b);
	CK("cc:maxu", a, b, g_maxu(a, b), a > b ? a : b);
	CK("cc:andn", a, b, g_andn(a, b), a & ~b);
	CK("cc:bset", a, b, g_bset(a, b), a | (1u << (b & 31)));
	CK("cc:bext", a, b, g_bext(a, b), a >> (b & 31) & 1);
}

static void check_one(struct result *r, u32 a)
{
	CK("clz", a, 0, t_clz(a), r_clz(a));
	CK("ctz", a, 0, t_ctz(a), r_ctz(a));
	CK("cpop", a, 0, t_cpop(a), r_cpop(a));
	CK("sext.b", a, 0, t_sext_b(a), r_sextb(a));
	CK("sext.h", a, 0, t_sext_h(a), r_sexth(a));
	CK("zext.h", a, 0, t_zext_h(a), a & 0xffff);
	CK("orc.b", a, 0, t_orc_b(a), r_orcb(a));
	CK("rev8", a, 0, t_rev8(a), r_rev8(a));
	CK("rori 1", a, 0, t_rori_1(a), r_ror(a, 1));
	CK("rori 13", a, 0, t_rori_13(a), r_ror(a, 13));
	CK("rori 31", a, 0, t_rori_31(a), r_ror(a, 31));
	CK("bclri 0", a, 0, t_bclri_0(a), a & ~1u);
	CK("bclri 31", a, 0, t_bclri_31(a), a & 0x7fffffff);
	CK("bseti 5", a, 0, t_bseti_5(a), a | 32);
	CK("bseti 31", a, 0, t_bseti_31(a), a | 0x80000000);
	CK("binvi 17", a, 0, t_binvi_17(a), a ^ (1u << 17));
	CK("bexti 0", a, 0, t_bexti_0(a), a & 1);
	CK("bexti 31", a, 0, t_bexti_31(a), a >> 31);
	CK("c.zext.b", a, 0, t_c_zext_b(a), a & 0xff);
	CK("c.sext.b", a, 0, t_c_sext_b(a), r_sextb(a));
	CK("c.zext.h", a, 0, t_c_zext_h(a), a & 0xffff);
	CK("c.sext.h", a, 0, t_c_sext_h(a), r_sexth(a));
	CK("c.not", a, 0, t_c_not(a), ~a);
	CK("cc:popcount", a, 0, g_popcount(a), r_cpop(a));
	CK("cc:clz", a, 0, g_clz(a), r_clz(a));
	CK("cc:ctz", a, 0, g_ctz(a), r_ctz(a));
	CK("cc:bswap", a, 0, g_bswap(a), r_rev8(a));
	CK("cc:zexth", a, 0, g_zexth(a), a & 0xffff);
	CK("cc:sextb", a, 0, g_sextb(a), r_sextb(a));
	CK("cc:not", a, 0, g_not(a), ~a);

	/* Zcb loads and stores on a word-aligned buffer. */
	union { u32 w[2]; uint8_t b[8]; uint16_t h[4]; } m;
	m.w[0] = a;
	m.w[1] = ~a;
	CK("c.lbu 0", a, 0, t_c_lbu_0(m.b), m.b[0]);
	CK("c.lbu 1", a, 0, t_c_lbu_1(m.b), m.b[1]);
	CK("c.lbu 2", a, 0, t_c_lbu_2(m.b), m.b[2]);
	CK("c.lbu 3", a, 0, t_c_lbu_3(m.b), m.b[3]);
	CK("c.lhu 0", a, 0, t_c_lhu_0(m.b), m.h[0]);
	CK("c.lhu 2", a, 0, t_c_lhu_2(m.b), m.h[1]);
	CK("c.lh 0", a, 0, t_c_lh_0(m.b), r_sexth(m.h[0]));
	CK("c.lh 2", a, 0, t_c_lh_2(m.b), r_sexth(m.h[1]));
	u32 v = ~a * 2654435761u;
	for (int k = 0; k < 4; k++) {
		static void (*const sb[4])(void *, u32) = { t_c_sb_0, t_c_sb_1, t_c_sb_2, t_c_sb_3 };
		static const char *const nm[4] = { "c.sb 0", "c.sb 1", "c.sb 2", "c.sb 3" };
		m.w[0] = a;
		m.w[1] = 0x5a5a5a5a;
		sb[k](m.b, v);
		u32 want = (a & ~(0xffu << (8 * k))) | ((v & 0xff) << (8 * k));
		CK(nm[k], a, v, m.w[0], want);
		CK(nm[k], a, v, m.w[1], 0x5a5a5a5a);
	}
	m.w[0] = a;
	t_c_sh_0(m.b, v);
	CK("c.sh 0", a, v, m.w[0], (a & 0xffff0000) | (v & 0xffff));
	m.w[0] = a;
	t_c_sh_2(m.b, v);
	CK("c.sh 2", a, v, m.w[0], (a & 0xffff) | (v << 16));
	CK("c.sh 2", a, v, m.w[1], 0x5a5a5a5a);

	u32 arr[8];
	uint64_t arr8[8];
	for (int i = 0; i < 8; i++) {
		arr[i] = a + i * 0x01010101u;
		arr8[i] = ((uint64_t)a << 32) | (a ^ i);
	}
	CK("cc:index", a, 0, g_index(arr, a & 7), arr[a & 7]);
	CK("cc:index8", a, 0, g_index8(arr8, a & 7), (u32)(arr8[a & 7] >> 32) ^ (u32)arr8[a & 7]);
}

/* cm.push / cm.pop with a register list of ra and s0..s(n-1). */
static void check_pp(struct result *r, const char *op, void (*fn)(u32 *), int n, u32 adj)
{
	u32 out[43];
	memset(out, 0xee, sizeof(out));
	fn(out);
	CK(op, adj, 0, out[0], adj);	/* sp moved by adj */
	CK(op, adj, 1, out[1], 0);	/* and back */
	u32 top = adj / 4;		/* word index of the old sp, counted from the new sp */
	for (int j = 1; j <= n; j++)	/* s(n-1) at old sp - 4, ... s0 at old sp - 4n */
		CK(op, adj, 100 + j, out[2 + top - j], 0x5010 + 16 * (n - j));
	CK(op, adj, 200, out[2 + top - (n + 1)], 0x1110);	/* ra lowest */
	for (int i = 0; i < 12; i++)
		CK(op, adj, 300 + i, out[30 + i], i < n ? 0x5010 + 16 * i : 0);
	CK(op, adj, 400, out[42], 0x1110);
}

static void check_zcmp(struct result *r, u32 x, u32 y)
{
	check_pp(r, "cm.push/pop {ra,s0-s11},64", z_pp_all64, 12, 64);
	check_pp(r, "cm.push/pop {ra,s0-s11},112", z_pp_all112, 12, 112);
	check_pp(r, "cm.push/pop {ra,s0-s3},64", z_pp_s3_64, 4, 64);
	check_pp(r, "cm.push/pop {ra},16", z_pp_ra16, 0, 16);
	check_pp(r, "cm.push/pop {ra,s0},32", z_pp_s0_32, 1, 32);
	u32 o[8];
	CK("cm.popret", x, 0, z_popret(x, o), x + 1);
	CK("cm.popret s0", x, 0, o[0], 0x5010);
	CK("cm.popret s1", x, 0, o[1], 0x5020);
	CK("cm.popret s2", x, 0, o[2], 0x5030);
	CK("cm.popret back", x, 0, o[3], 1);
	CK("cm.popretz", 0, 0, z_popretz(o), 0);
	CK("cm.popretz s0", 0, 0, o[0], 0x5010);
	z_mv(x, y, o);
	CK("cm.mvsa01 s0", x, y, o[0], x);
	CK("cm.mvsa01 s1", x, y, o[1], y);
	CK("cm.mva01s a0", x, y, o[2], y);
	CK("cm.mva01s a1", x, y, o[3], x);
	CK("cm.mvsa01 s2", x, y, o[4], x);
	CK("cm.mvsa01 s7", x, y, o[5], y);
	CK("cm.mva01s a0 (s7)", x, y, o[6], y);
	CK("cm.mva01s a1 (s2)", x, y, o[7], x);
}

/* One round: every edge value pair plus nrand random values. */
static void run_all(struct result *r, u32 seed, int nrand)
{
	u32 s = seed | 1;
	for (unsigned i = 0; i < NEDGE; i++) {
		check_one(r, edge[i]);
		for (unsigned j = 0; j < NEDGE; j++)
			check_pair(r, edge[i], edge[j]);
	}
	for (int i = 0; i < nrand; i++) {
		u32 a = xs(&s), b = xs(&s);
		check_one(r, a);
		check_pair(r, a, b);
		if (!(i & 15))
			check_zcmp(r, a, b);
	}
	check_zcmp(r, seed, ~seed);
}

static void report(const char *what, const struct result *r)
{
	printf("%-28s checks %lu, failures %lu", what, r->checks, r->fails);
	if (r->fails)
		printf("  first: %s a=%08x b=%08x got %08x want %08x", r->first.op, r->first.a,
		       r->first.b, r->first.got, r->first.want);
	printf("\n");
}

/* Signal part: the handler runs a round while the main thread runs rounds too. */
static struct result sig_r;
static volatile unsigned long sig_n;
static void on_alarm(int sig)
{
	(void)sig;
	run_all(&sig_r, 0x9e3779b9u + (u32)sig_n, 8);
	sig_n++;
}

/* Thread part. */
struct th {
	pthread_t t;
	int cpu, idx;
	double secs;
	struct result r;
	unsigned long rounds, wrong_cpu;
	long nvcsw, nivcsw;
};

static void *worker(void *p)
{
	struct th *t = p;
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(t->cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set))
		perror("sched_setaffinity");
	struct timespec t0, now;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	do {
		run_all(&t->r, 0x1234567u * (t->idx + 1) + t->rounds, 64);
		t->rounds++;
		if (sched_getcpu() != t->cpu)
			t->wrong_cpu++;
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while ((now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec) / 1e9 < t->secs);
	struct rusage ru;
	getrusage(RUSAGE_THREAD, &ru);
	t->nvcsw = ru.ru_nvcsw;
	t->nivcsw = ru.ru_nivcsw;
	return NULL;
}

static void (*volatile mis_fn)(void);
static void on_fault(int sig)
{
	static const char m[] = "  -> signal ";
	char c[4] = { '0' + sig / 10, '0' + sig % 10, '\n', 0 };
	write(1, m, sizeof(m) - 1);
	write(1, c, 3);
	_exit(2);
}

static int misaligned(void)
{
	static union { u32 w[4]; uint8_t b[16]; } m = { { 0x44332211, 0x88776655, 0xccbbaa99, 0 } };
	static const char *const nm[] = { "c.lhu at +1", "c.lh at +3", "c.sh at +1", "lw at +1" };
	int bad = 0;
	for (int k = 0; k < 4; k++) {
		fflush(stdout);
		pid_t p = fork();
		if (!p) {
			signal(SIGBUS, on_fault);
			signal(SIGSEGV, on_fault);
			signal(SIGILL, on_fault);
			u32 v = 0, want = 0;
			switch (k) {
			case 0: v = t_c_lhu_0(m.b + 1); want = 0x3322; break;
			case 1: v = t_c_lh_0(m.b + 3); want = 0x5544; break;
			case 2: t_c_sh_0(m.b + 1, 0xbeef); v = m.w[0]; want = 0x44beef11; break;
			case 3: v = *(volatile u32 *)(void *)(m.b + 1); want = 0x55443322; break;
			}
			printf("%-14s got %08x want %08x %s\n", nm[k], v, want, v == want ? "ok" : "WRONG");
			_exit(v == want ? 0 : 1);
		}
		int st;
		waitpid(p, &st, 0);
		if (!WIFEXITED(st) || WEXITSTATUS(st))
			bad++;
	}
	return bad;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "misaligned"))
		return misaligned() ? 1 : 0;
	double secs = argc > 1 ? atof(argv[1]) : 10;
	int failed = 0;

	struct result r = { 0 };
	run_all(&r, 1, 2000);
	report("main thread", &r);
	failed |= r.fails != 0;

	/* Signal handler, every 2 ms, for 2 s, while the main thread runs rounds. */
	struct result rm = { 0 };
	signal(SIGALRM, on_alarm);
	struct itimerval it = { { 0, 2000 }, { 0, 2000 } };
	setitimer(ITIMER_REAL, &it, NULL);
	struct timespec t0, now;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	unsigned long rounds = 0;
	do {
		run_all(&rm, 77 + rounds++, 32);
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while (now.tv_sec - t0.tv_sec < 2);
	struct itimerval off = { { 0, 0 }, { 0, 0 } };
	setitimer(ITIMER_REAL, &off, NULL);
	signal(SIGALRM, SIG_IGN);
	report("main, interrupted", &rm);
	char buf[64];
	snprintf(buf, sizeof(buf), "signal handler (%lu runs)", sig_n);
	report(buf, &sig_r);
	failed |= rm.fails || sig_r.fails || !sig_n;

	/* Two threads per CPU, so that they preempt each other on both CPUs. */
	struct th th[4];
	for (int i = 0; i < 4; i++) {
		memset(&th[i], 0, sizeof(th[i]));
		th[i].cpu = i & 1;
		th[i].idx = i;
		th[i].secs = secs;
		pthread_create(&th[i].t, NULL, worker, &th[i]);
	}
	for (int i = 0; i < 4; i++) {
		pthread_join(th[i].t, NULL);
		snprintf(buf, sizeof(buf), "thread %d on CPU %d", i, th[i].cpu);
		report(buf, &th[i].r);
		printf("%-28s rounds %lu, not on its CPU %lu, context switches %ld voluntary %ld involuntary\n",
		       "", th[i].rounds, th[i].wrong_cpu, th[i].nvcsw, th[i].nivcsw);
		failed |= th[i].r.fails || th[i].wrong_cpu || !th[i].nivcsw;
	}
	printf("%s\n", failed ? "FAIL" : "PASS");
	return failed;
}
