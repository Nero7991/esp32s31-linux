// SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only
/*
 * The Bluetooth controller's wake from sleep: a missed low-power timer target
 * is noticed and written again.
 *
 * With controller sleep enabled (CONFIG_BT_CTRL_SLEEP_ENABLE) the controller
 * stops its clock while it has nothing to do and keeps time on the modem's
 * low-power timer: a 24-bit counter at 0x2010d048 (100 kHz with the crystal
 * as its source), a target register at 0x2010d064 and a flag at 0x2010d01c
 * that the hardware sets when the counter reaches the target. None of this is
 * in ESP-IDF's headers; it is read from the disassembly of libbtdm_common.a
 * (esp32s31-bt-lib 0db451f4) and measured on the board, see
 * docs/debugging/2026-12-13_bt-controller-stall.md.
 *
 * When the host starts something while the controller sleeps (a scan, for
 * one), the library clears the flag and then, with interrupts off, reads the
 * counter, writes "counter + 2" as the new target, programs the Bluetooth
 * clock for that instant, and waits for the flag in a loop without a time
 * limit. The timer only takes a target that is written half a tick (5 us)
 * or more before the counter reaches it (measured). The library therefore
 * has 5 to 15 us, depending on where in a tick it read the counter, to get
 * from the read to the write. When it takes longer the flag only comes once
 * the counter has wrapped, 2^24 ticks or 167.8 s later, and for that long the
 * controller task spins on the radio CPU with everything else there starved
 * (Wi-Fi drops off the network, RCU reports a stall).
 *
 * Under ESP-IDF that code runs from internal RAM. Run in place from flash,
 * its instructions between the read and the write have to be fetched through
 * the instruction cache, which took several microseconds whenever a line was
 * not in the cache, and that is what made it late. sections.lds now puts that one function into internal SRAM, which
 * removes the cause as far as it was measured. What is here remains as the
 * net under it, and as the counter that says whether it is ever needed:
 *
 * The library's last call before the wait is a log call with the id
 * 0x200c2092, which ESP-IDF compiles to an empty function unless controller
 * logging is configured (bt-sources.txt renames that one). Here it does the
 * wait itself, watching the counter as well: a counter two ticks past the
 * target with the flag still clear is a miss. Then the target is written
 * again the way the library does it (its code at r_sym_bt_aOsjk...+0x2dc),
 * three ticks ahead instead of two, until the flag comes. The library's own
 * loop then finds the flag set.
 */
#include <stdint.h>

#include "s31_kernel.h"
#include "s31_bt_lp.h"

/*
 * What the library calls after it has written a new target: the counter value
 * on the controller's 32-bit time line, and the Bluetooth clock programmed
 * for that instant, less an offset kept in the sleep state behind this
 * pointer. The names change with every library release, which fails the
 * payload link: read the disassembly again before changing them.
 */
uint32_t r_sym_bt_yY1dfN8QoW9MOFY74q1B(uint32_t count);
uint32_t r_sym_bt_HkSB5rY0aoJLnHldAOO9(uint32_t when);
extern void *r_sym_bt_sitBB3SrXn0IePgsPrBY;

static uint32_t s_stat[S31B_LP_WORDS];
static uint32_t s_rescue = 1;

/* 1: the flag came. 0: the counter is two ticks past the target without it. */
static int lp_wait(uint32_t target)
{
	for (;;) {
		if (LPT_REG(LPT_FIRED) & 0xff)
			return 1;
		if (lpt_sext24(LPT_REG(LPT_COUNT) - target) >= 2)
			return (LPT_REG(LPT_FIRED) & 0xff) != 0;
	}
}

static void lp_wake_wait(void)
{
	uint32_t target = LPT_REG(LPT_TARGET) & LPT_MASK, count, i;
	char *sleep_state;

	s_stat[LP_WAITS]++;
	s31b_lp_debug_wait(target, 0);
	if (lp_wait(target))
		return;

	count = LPT_REG(LPT_COUNT) & LPT_MASK;
	s_stat[LP_MISSED]++;
	s_stat[LP_LAST_TARGET] = target;
	s_stat[LP_LAST_COUNT] = count;
	s31b_lp_debug_wait(target, 1);
	if (!s_rescue) {
		/* The library now waits for the counter to wrap. */
		s31k_note("bt: low-power timer target missed, no rescue (target, counter)",
			  target, count);
		return;
	}

	sleep_state = ((char **)r_sym_bt_sitBB3SrXn0IePgsPrBY)[5];
	for (i = 0; i < 8; i++) {
		s_stat[LP_RESCUE_TRIES]++;
		s31k_crit_enter();
		target = (LPT_REG(LPT_COUNT) + 3) & LPT_MASK;
		LPT_REG(LPT_TARGET) = target;
		r_sym_bt_HkSB5rY0aoJLnHldAOO9(r_sym_bt_yY1dfN8QoW9MOFY74q1B(target) -
					      *(uint32_t *)(sleep_state + 56));
		s31k_crit_exit();
		if (lp_wait(target)) {
			s_stat[LP_RESCUED]++;
			return;
		}
	}
	s_stat[LP_RESCUE_FAILED]++;
	s31k_note("bt: low-power timer target missed and not rescued (target, counter)",
		  target, LPT_REG(LPT_COUNT) & LPT_MASK);
}

void wr_btdm_log_internal_x2(uint32_t id, uint32_t p1, uint32_t p2)
{
	if (id == LP_WAKE_WAIT_LOG_ID)
		lp_wake_wait();
}

/* out: S31B_LP_WORDS words, see s31_bt_lp.h. */
void s31b_lp_stat(uint32_t *out)
{
	uint32_t i;

	s_stat[LP_RESCUE_ON] = s_rescue;
	s31b_lp_debug_stat(s_stat + LP_DEBUG_FIRST);
	for (i = 0; i < S31B_LP_WORDS; i++)
		out[i] = s_stat[i];
}

/* 0, 1: rescue off, on. Other values: commands of the debug build. */
void s31b_lp_ctl(uint32_t what)
{
	if (what <= 1)
		s_rescue = what;
	else
		s31b_lp_debug_cmd(what);
}

/* Replaced by glue/bt/debug/s31_bt_lp_debug.c in a payload built with BT_LP_DEBUG=1. */
__attribute__((weak)) void s31b_lp_debug_wait(uint32_t target, uint32_t missed)
{
}

__attribute__((weak)) void s31b_lp_debug_stat(uint32_t *out)
{
}

__attribute__((weak)) void s31b_lp_debug_cmd(uint32_t what)
{
}
