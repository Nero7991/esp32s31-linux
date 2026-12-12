/* SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only */
/*
 * Functions the radio payload imports from the Linux kernel driver
 * (drivers/platform/espressif/esp32s31-radio-osal.c). Integer and pointer
 * arguments only: the payload is ILP32F code, the kernel is ILP32 soft-float,
 * and the two calling conventions agree as long as no float is passed.
 *
 * Ticks are 10 ms (the FreeRTOS tick ESP-IDF uses). 0xffffffff blocks forever.
 */
#ifndef S31_KERNEL_H
#define S31_KERNEL_H

#include <stdarg.h>
#include <stdint.h>

/* memory: internal != 0 means "must be internal SRAM" */
void *s31k_malloc(uint32_t size, uint32_t internal);
void *s31k_zalloc(uint32_t size, uint32_t internal);
void *s31k_realloc(void *p, uint32_t size, uint32_t internal);
void s31k_free(void *p);
uint32_t s31k_free_heap(void);

/* counting semaphores, recursive mutexes */
void *s31k_sem_create(uint32_t max, uint32_t init);
void s31k_sem_delete(void *sem);
int s31k_sem_take(void *sem, uint32_t ticks);
int s31k_sem_give(void *sem);
void *s31k_thread_sem_get(void);
void *s31k_mutex_create(void);
void s31k_mutex_delete(void *mutex);
int s31k_mutex_lock(void *mutex);
int s31k_mutex_unlock(void *mutex);

/* fixed-size message queues */
void *s31k_queue_create(uint32_t len, uint32_t item_size);
void s31k_queue_delete(void *q);
int s31k_queue_send(void *q, const void *item, uint32_t ticks, int to_front);
int s31k_queue_recv(void *q, void *item, uint32_t ticks);
uint32_t s31k_queue_waiting(void *q);

/* event groups */
void *s31k_evg_create(void);
void s31k_evg_delete(void *e);
uint32_t s31k_evg_set(void *e, uint32_t bits);
uint32_t s31k_evg_clear(void *e, uint32_t bits);
uint32_t s31k_evg_wait(void *e, uint32_t bits, int clear, int all, uint32_t ticks);

/* tasks */
int s31k_task_create(void *fn, const char *name, uint32_t stack, void *param,
		     uint32_t prio, void **handle, uint32_t core);
void s31k_task_delete(void *handle);
void s31k_task_delay(uint32_t ticks);
void *s31k_task_current(void);

/* timers: "t" is the caller's own key, callbacks run in a kernel thread */
void s31k_timer_setfn(void *t, void *fn, void *arg);
void s31k_timer_arm_us(void *t, uint32_t us, int repeat);
void s31k_timer_disarm(void *t);
void s31k_timer_done(void *t);
int64_t s31k_time_us(void);

/* critical sections (nest), interrupt context */
void s31k_crit_enter(void);
void s31k_crit_exit(void);
int s31k_in_isr(void);

/* interrupts: ESP-IDF style CPU interrupt numbers bound to matrix sources */
void s31k_set_intr(int cpu, uint32_t source, uint32_t num, int prio);
void s31k_set_isr(int num, void *fn, void *arg);
void s31k_ints_on(uint32_t mask);
void s31k_ints_off(uint32_t mask);

/* misc */
void s31k_vlog(int level, const char *tag, const char *fmt, va_list ap);
int s31k_vsnprintf(char *buf, uint32_t size, const char *fmt, va_list ap);
uint32_t s31k_rand(void);
void s31k_get_random(void *buf, uint32_t len);
int s31k_event_post(const char *base, int id, void *data, uint32_t size);
void s31k_panic(const char *what, const char *file, int line) __attribute__((noreturn));
void s31k_note(const char *what, uint32_t a, uint32_t b);

/*
 * A beacon (type 8) or probe response (type 5) heard during a scan: body from
 * the timestamp on, the sender's address, signal in dBm, channel, TSF.
 */
void s31k_scan_frame(uint32_t type, const uint8_t *frame, uint32_t len,
		     const uint8_t *sender, int rssi, uint32_t channel,
		     uint32_t tsf_lo, uint32_t tsf_hi);

/*
 * Stage 4. A station event: connected (bssid, channel, association id) or
 * disconnected (bssid, ESP-IDF reason code, signal in dBm).
 */
void s31k_sta_event(uint32_t connected, const uint8_t *bssid, uint32_t channel,
		    uint32_t reason, int rssi, uint32_t aid);

/* A received Ethernet frame; the kernel copies it before returning. */
void s31k_sta_rx(const uint8_t *frame, uint32_t len);

/*
 * Stage 6a. One H4 packet from the Bluetooth controller (type byte, then the
 * HCI event or data packet); the kernel copies it before returning. Called
 * from the controller task.
 */
void s31k_bt_rx(const uint8_t *pkt, uint32_t len);

#endif
