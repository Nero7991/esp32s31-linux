/* SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only */
/*
 * The modem's low-power timer as the Bluetooth controller uses it for its
 * sleep, and the statistics of glue/bt/s31_bt_lp.c. Register meanings are
 * inferred, see docs/debugging/2026-12-13_bt-controller-stall.md.
 */
#ifndef S31_BT_LP_H
#define S31_BT_LP_H

#include <stdint.h>

#define LPT_REG(off)	(*(volatile uint32_t *)(0x2010d000UL + (off)))
#define LPT_FIRED	0x1c	/* low byte: the counter reached the target */
#define LPT_ENA_SET	0x40	/* bit 16 set by the library before it reads the counter */
#define LPT_ENA_CLR	0x44
#define LPT_COUNT	0x48	/* 24 bits */
#define LPT_TARGET	0x64
#define LPT_MASK	0x00ffffffU

/* Log ids of the library on its wake path: start, and the last call before the wait. */
#define LP_WAKE_START_LOG_ID	0x200c2090U
#define LP_WAKE_WAIT_LOG_ID	0x200c2092U

static inline int32_t lpt_sext24(uint32_t v)
{
	return (int32_t)(v << 8) >> 8;
}

/* s31b_lp_stat(): the kernel driver prints these ("bt stat"). */
enum {
	LP_WAITS,		/* times the library reached the wait */
	LP_MISSED,		/* target passed with the flag clear */
	LP_RESCUED,
	LP_RESCUE_TRIES,
	LP_RESCUE_FAILED,
	LP_LAST_TARGET,		/* of the last miss */
	LP_LAST_COUNT,
	LP_RESCUE_ON,
	LP_DEBUG_FIRST,		/* 24 words of the debug build, zero otherwise */
	S31B_LP_WORDS = 32
};

void s31b_lp_stat(uint32_t *out);
void s31b_lp_ctl(uint32_t what);

void s31b_lp_debug_wait(uint32_t target, uint32_t missed);
void s31b_lp_debug_stat(uint32_t *out);
void s31b_lp_debug_cmd(uint32_t what);

#endif
