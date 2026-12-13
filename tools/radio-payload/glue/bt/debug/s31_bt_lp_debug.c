// SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only
/*
 * Measurements around the Bluetooth controller's wake wait, only in a payload
 * built with BT_LP_DEBUG=1 (build.sh). See glue/bt/s31_bt_lp.c for what is
 * watched and docs/debugging/2026-12-13_bt-controller-stall.md for what these
 * showed.
 *
 * 1. The library's critical section enter and exit go through here (build.sh
 *    renames ESP-IDF's). The library enters a critical section just before
 *    it reads the counter, and its time conversion enters a nested one just
 *    after it has written the target. The counter and the CPU's time CSR at
 *    those two points bracket the read and the write.
 * 2. "bt lp 2" (and 3): the timer itself. With interrupts off, wait for a
 *    counter tick, wait a chosen part of the tick, then do what the library
 *    does (enable, read the counter, write counter + k) and see whether the
 *    flag comes. Run it while the controller is awake, that is during a
 *    scan; it leaves the flag set as an awake controller has it.
 * 3. "bt lp 4" (off again: "bt lp 5"): before every critical section of the
 *    library, drop from the instruction cache the one line that holds the
 *    library's instructions between its counter read and its target write
 *    (OpenSBI's vendor call, the one the kernel uses for executable pages).
 *    That makes the fetch from flash in the wrong spot happen every time
 *    instead of now and then. It does nothing when that code is in SRAM.
 */
#include <stdarg.h>
#include <stdint.h>

#include "s31_kernel.h"
#include "s31_bt_lp.h"

uint32_t s31b_idf_hw_enter_critical(void);
void s31b_idf_hw_exit_critical(uint32_t ctx);
uint8_t wr_btdm_osal_hw_is_in_critical(void);

enum {
	D_REWRITES,	/* waits with the target rewritten inside the critical section */
	D_TICKS0,	/* counter ticks from the library's read to just after its write */
	D_TICKS1,
	D_TICKS2,
	D_TICKS3UP,
	D_TICKS_ODD,
	D_MISS_TICKS0,	/* the same for the waits that missed */
	D_MISS_TICKS1,
	D_MISS_TICKS2,
	D_MISS_TICKS3UP,
	D_US_LT1,	/* microseconds between the two critical section enters */
	D_US_LT2,
	D_US_LT4,
	D_US_LT8,
	D_US_LT16,
	D_US_MORE,
	D_MISS_US_LT1,
	D_MISS_US_LT2,
	D_MISS_US_LT4,
	D_MISS_US_LT8,
	D_MISS_US_LT16,
	D_MISS_US_MORE,
	D_TIME_PER_US,	/* time CSR counts per microsecond, measured against the counter */
	D_SPARE,
	D_WORDS
};

static uint32_t s_dbg[D_WORDS];
static uint32_t s_n2, s_nested, s_c0, s_c1;
static uint32_t s_snap_n2, s_snap_nested, s_snap_dc;
static uint32_t s_last_ticks, s_last_us;
static uint32_t s_per_us = 320;

/* The library's wake function; the target write is 0x2dc bytes in (0db451f4). */
void r_sym_bt_aOsjkDNQyOII2OseK6av(void);
#define WAKE_REWRITE_OFFSET	0x2dc
#define XIP_TEXT_VA		0xc0000000UL	/* kernel text, CONFIG_XIP_PHYS_ADDR below */
#define XIP_TEXT_PA		0x40400000UL
#define CACHE_LINE		64
#define SBI_EXT_BASE		0x10
#define SBI_BASE_GET_MVENDORID	4
#define SBI_EXT_VENDOR_START	0x09000000UL
#define S31_SBI_ICACHE_SYNC_RANGE	4

static uint32_t s_cold, s_cold_ext, s_cold_line, s_cold_calls;

static long sbi_call(unsigned long ext, unsigned long fid, unsigned long arg0,
		     unsigned long arg1, long *value)
{
	register unsigned long a0 __asm__("a0") = arg0;
	register unsigned long a1 __asm__("a1") = arg1;
	register unsigned long a6 __asm__("a6") = fid;
	register unsigned long a7 __asm__("a7") = ext;

	__asm__ volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a6), "r"(a7) : "memory");
	if (value)
		*value = a1;
	return a0;
}

static inline uint32_t rdtime(void)
{
	uint32_t v;

	__asm__ volatile("csrr %0, 0xc01" : "=r"(v));
	return v;
}

static void lp_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(3, "bt lp", fmt, ap);
	va_end(ap);
}

uint32_t wr_btdm_osal_hw_enter_critical(void)
{
	uint32_t r = s31b_idf_hw_enter_critical();

	if (wr_btdm_osal_hw_is_in_critical() == 1) {
		if (s_cold) {
			sbi_call(s_cold_ext, S31_SBI_ICACHE_SYNC_RANGE, s_cold_line, CACHE_LINE,
				 NULL);
			s_cold_calls++;
		}
		s_nested = 0;
		s_c0 = rdtime();
	} else if (!s_nested) {
		s_c1 = rdtime();
		s_n2 = LPT_REG(LPT_COUNT);
		s_nested = 1;
	}
	return r;
}

void wr_btdm_osal_hw_exit_critical(uint32_t ctx)
{
	if (wr_btdm_osal_hw_is_in_critical() == 1) {
		s_snap_n2 = s_n2;
		s_snap_nested = s_nested;
		s_snap_dc = s_c1 - s_c0;
	}
	s31b_idf_hw_exit_critical(ctx);
}

static uint32_t us_bucket(uint32_t us)
{
	return us < 1 ? 0 : us < 2 ? 1 : us < 4 ? 2 : us < 8 ? 3 : us < 16 ? 4 : 5;
}

/* Called before the wait (missed 0) and again when it missed (missed 1). */
void s31b_lp_debug_wait(uint32_t target, uint32_t missed)
{
	int32_t d;

	if (missed) {
		if (s_last_ticks != 0xff) {
			s_dbg[D_MISS_TICKS0 + s_last_ticks]++;
			s_dbg[D_MISS_US_LT1 + us_bucket(s_last_us)]++;
		}
		return;
	}
	s_last_ticks = 0xff;
	if (!s_snap_nested)
		return;
	s_dbg[D_REWRITES]++;
	d = lpt_sext24(s_snap_n2 - (target - 2));
	if (d < 0 || d > 100000) {
		s_dbg[D_TICKS_ODD]++;
		return;
	}
	s_last_ticks = d > 3 ? 3 : d;
	s_last_us = s_snap_dc / s_per_us;
	s_dbg[D_TICKS0 + s_last_ticks]++;
	s_dbg[D_US_LT1 + us_bucket(s_last_us)]++;
}

void s31b_lp_debug_stat(uint32_t *out)
{
	uint32_t i;

	s_dbg[D_TIME_PER_US] = s_per_us;
	for (i = 0; i < D_WORDS; i++)
		out[i] = s_dbg[i];
}

/* Wait for the flag, or for the counter to be two ticks past the target. */
static int probe_wait(uint32_t target)
{
	for (;;) {
		if (LPT_REG(LPT_FIRED) & 0xff)
			return 1;
		if (lpt_sext24(LPT_REG(LPT_COUNT) - target) >= 2)
			return (LPT_REG(LPT_FIRED) & 0xff) != 0;
	}
}

/*
 * One trial: the target is written "phase" time counts after a counter tick,
 * k ticks ahead of the counter value read just before. clear_late: the flag
 * is cleared just before, as the library does, instead of a tick earlier.
 * Returns 1 fired, 0 not, -1 the counter had moved on before the read.
 */
static int probe_trial(uint32_t k, uint32_t phase, int clear_late, uint32_t *wrote_at)
{
	uint32_t c, n, t_e, target;
	int fired;

	s31k_crit_enter();
	LPT_REG(LPT_ENA_CLR) = 0x10000;
	if (!clear_late)
		LPT_REG(LPT_FIRED) = 0;
	c = LPT_REG(LPT_COUNT);
	while (LPT_REG(LPT_COUNT) == c)
		;
	t_e = rdtime();
	while (rdtime() - t_e < phase)
		;
	if (clear_late)
		LPT_REG(LPT_FIRED) = 0;
	LPT_REG(LPT_ENA_SET) = 0x10000;
	n = LPT_REG(LPT_COUNT);
	target = (n + k) & LPT_MASK;
	LPT_REG(LPT_TARGET) = target;
	*wrote_at = rdtime() - t_e;
	fired = probe_wait(target);
	s31k_crit_exit();
	if (((n - c) & LPT_MASK) != 1)
		return -1;
	return fired;
}

#define PROBE_STEPS	20
#define PROBE_REPS	25

static void probe(int clear_late)
{
	uint32_t old_target = LPT_REG(LPT_TARGET), old_fired = LPT_REG(LPT_FIRED) & 0xff;
	uint32_t c, t0, t1, k, step, rep, at, per_tick;
	uint8_t fired[PROBE_STEPS], valid[PROBE_STEPS];
	uint32_t at_sum[PROBE_STEPS];
	int r;

	/* The time CSR against the counter: 100 ticks are 1 ms at 100 kHz. */
	s31k_crit_enter();
	c = LPT_REG(LPT_COUNT);
	while (LPT_REG(LPT_COUNT) == c)
		;
	t0 = rdtime();
	c = LPT_REG(LPT_COUNT);
	while (((LPT_REG(LPT_COUNT) - c) & LPT_MASK) < 100)
		;
	t1 = rdtime();
	s31k_crit_exit();
	per_tick = (t1 - t0) / 100;
	s_per_us = per_tick / 10 ? per_tick / 10 : 1;
	t0 = rdtime();
	for (rep = 0; rep < 1000; rep++)
		(void)rdtime();
	t1 = rdtime();
	lp_printf("probe: time CSR %u counts per counter tick (%u per us), one read of it costs %u counts; flag was %u, target %06x, counter %06x, clear %s",
		  per_tick, s_per_us, (t1 - t0) / 1000, old_fired, old_target,
		  LPT_REG(LPT_COUNT), clear_late ? "just before the write" : "a tick before");

	for (k = 1; k <= 3; k++) {
		for (step = 0; step < PROBE_STEPS; step++) {
			fired[step] = valid[step] = 0;
			at_sum[step] = 0;
			for (rep = 0; rep < PROBE_REPS; rep++) {
				r = probe_trial(k, per_tick * step / PROBE_STEPS, clear_late, &at);
				if (r < 0)
					continue;
				valid[step]++;
				fired[step] += r;
				at_sum[step] += at;
			}
		}
		for (step = 0; step < PROBE_STEPS; step += 5)
			lp_printf("probe: target = counter + %u, written %u %u %u %u %u tenths of a us after a tick: flag came %u/%u %u/%u %u/%u %u/%u %u/%u",
				  k,
				  valid[step] ? at_sum[step] * 10 / valid[step] / s_per_us : 0,
				  valid[step + 1] ? at_sum[step + 1] * 10 / valid[step + 1] / s_per_us : 0,
				  valid[step + 2] ? at_sum[step + 2] * 10 / valid[step + 2] / s_per_us : 0,
				  valid[step + 3] ? at_sum[step + 3] * 10 / valid[step + 3] / s_per_us : 0,
				  valid[step + 4] ? at_sum[step + 4] * 10 / valid[step + 4] / s_per_us : 0,
				  fired[step], valid[step], fired[step + 1], valid[step + 1],
				  fired[step + 2], valid[step + 2], fired[step + 3], valid[step + 3],
				  fired[step + 4], valid[step + 4]);
	}
	/* Leave the timer as an awake controller has it: old target, flag set. */
	for (rep = 0; rep < 8; rep++)
		if (probe_trial(3, 0, 0, &at) == 1)
			break;
	LPT_REG(LPT_TARGET) = old_target;
	lp_printf("probe: done, flag %u, target %06x", LPT_REG(LPT_FIRED) & 0xff,
		  LPT_REG(LPT_TARGET));
}

void s31b_lp_debug_cmd(uint32_t what)
{
	uint32_t va = (uint32_t)r_sym_bt_aOsjkDNQyOII2OseK6av + WAKE_REWRITE_OFFSET;
	long vendor = 0, err;

	if (what == 2) {
		probe(0);
	} else if (what == 3) {
		probe(1);
	} else if (what == 4) {
		if (va < XIP_TEXT_VA) {
			lp_printf("cold: the wake code is at %08x, not in flash; nothing to do", va);
			return;
		}
		err = sbi_call(SBI_EXT_BASE, SBI_BASE_GET_MVENDORID, 0, 0, &vendor);
		s_cold_ext = SBI_EXT_VENDOR_START + ((uint32_t)vendor & 0x00ffffffU);
		s_cold_line = (va - XIP_TEXT_VA + XIP_TEXT_PA) & ~(CACHE_LINE - 1U);
		err = sbi_call(s_cold_ext, S31_SBI_ICACHE_SYNC_RANGE, s_cold_line, CACHE_LINE, NULL);
		lp_printf("cold: target write at %08x, cache line %08x, vendor extension %08x, first call returned %d",
			  va, s_cold_line, s_cold_ext, (int)err);
		s_cold = err == 0;
	} else if (what == 5) {
		s_cold = 0;
		lp_printf("cold: off after %u calls", s_cold_calls);
	}
}
