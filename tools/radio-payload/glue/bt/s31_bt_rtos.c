/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ESP32-S31 radio payload for Linux, Bluetooth part: the FreeRTOS, esp_timer,
 * interrupt allocation and heap functions that ESP-IDF's Bluetooth controller
 * porting layer imports, on top of the kernel imports (s31_kernel.h).
 *
 * ESP-IDF's components/bt/porting_btdm/controller/btdm_common/src/
 * btdm_osal_freertos.c is compiled into the payload unmodified. It implements
 * the controller library's OS interface (wr_btdm_osal_*) with FreeRTOS queues,
 * semaphores and recursive mutexes, esp_timer, esp_intr_alloc and
 * heap_caps_malloc. Those are provided here, with only the behaviour that
 * file uses.
 *
 * No ESP-IDF header is included (several of these names are macros there);
 * only the calling convention matters: integer and pointer arguments.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "s31_kernel.h"

typedef int esp_err_t;
#define ESP_OK			0
#define ESP_ERR_NO_MEM		0x101
#define ESP_ERR_INVALID_ARG	0x102

/* ------------------------------------------- queues, semaphores, mutexes */

/*
 * A FreeRTOS QueueHandle_t is a queue, a counting semaphore or a recursive
 * mutex. A semaphore is kept as a kernel queue of one-byte items so that the
 * count can be read and give works from interrupt handlers like a queue send.
 */
enum { H_QUEUE = 0x51, H_SEM, H_MUTEX };

struct handle {
	uint8_t kind;
	void *obj;
};

static struct handle *handle_new(uint8_t kind, void *obj)
{
	struct handle *h;

	if (!obj)
		return NULL;
	h = s31k_zalloc(sizeof(*h), 0);
	if (!h)
		return NULL;
	h->kind = kind;
	h->obj = obj;
	return h;
}

void *xQueueGenericCreate(uint32_t len, uint32_t item_size, uint8_t type)
{
	if (!item_size)
		return handle_new(H_SEM, s31k_queue_create(len, 1));
	return handle_new(H_QUEUE, s31k_queue_create(len, item_size));
}

void *xQueueCreateCountingSemaphore(uint32_t max, uint32_t init)
{
	struct handle *h = handle_new(H_SEM, s31k_queue_create(max, 1));
	uint8_t token = 0;

	while (h && init--)
		s31k_queue_send(h->obj, &token, 0, 0);
	return h;
}

void *xQueueCreateMutex(uint8_t type)
{
	return handle_new(H_MUTEX, s31k_mutex_create());
}

void vQueueDelete(void *q)
{
	struct handle *h = q;

	if (!h)
		return;
	if (h->kind == H_MUTEX)
		s31k_mutex_delete(h->obj);
	else
		s31k_queue_delete(h->obj);
	h->kind = 0;
	s31k_free(h);
}

/* pos: 0 back, 1 front. Also xSemaphoreGive (item NULL). */
int xQueueGenericSend(void *q, const void *item, uint32_t ticks, int pos)
{
	struct handle *h = q;
	uint8_t token = 0;

	if (h->kind == H_SEM)
		return s31k_queue_send(h->obj, &token, 0, 0);
	return s31k_queue_send(h->obj, item, ticks, pos == 1);
}

int xQueueGenericSendFromISR(void *q, const void *item, int *woken, int pos)
{
	if (woken)
		*woken = 0;
	return xQueueGenericSend(q, item, 0, pos);
}

int xQueueGiveFromISR(void *q, int *woken)
{
	if (woken)
		*woken = 0;
	return xQueueGenericSend(q, NULL, 0, 0);
}

int xQueueReceive(void *q, void *buf, uint32_t ticks)
{
	struct handle *h = q;

	return s31k_queue_recv(h->obj, buf, ticks);
}

/* Also xSemaphoreTakeFromISR (buf NULL). */
int xQueueReceiveFromISR(void *q, void *buf, int *woken)
{
	struct handle *h = q;
	uint8_t token;

	if (woken)
		*woken = 0;
	return s31k_queue_recv(h->obj, h->kind == H_SEM ? (void *)&token : buf, 0);
}

int xQueueSemaphoreTake(void *q, uint32_t ticks)
{
	struct handle *h = q;
	uint8_t token;

	return s31k_queue_recv(h->obj, &token, ticks);
}

uint32_t uxQueueMessagesWaiting(void *q)
{
	struct handle *h = q;

	return s31k_queue_waiting(h->obj);
}

uint32_t uxQueueMessagesWaitingFromISR(void *q)
{
	return uxQueueMessagesWaiting(q);
}

int xQueueIsQueueEmptyFromISR(void *q)
{
	return uxQueueMessagesWaiting(q) == 0;
}

/* The kernel mutex has no timeout; the porting layer always waits for ever. */
int xQueueTakeMutexRecursive(void *q, uint32_t ticks)
{
	struct handle *h = q;

	return s31k_mutex_lock(h->obj);
}

int xQueueGiveMutexRecursive(void *q)
{
	struct handle *h = q;

	return s31k_mutex_unlock(h->obj);
}

/* -------------------------------------------------------------- tasks */

int xTaskCreatePinnedToCore(void *fn, const char *name, uint32_t stack, void *param,
			    uint32_t prio, void **handle, int core)
{
	return s31k_task_create(fn, name, stack, param, prio, handle, (uint32_t)core);
}

void vTaskDelete(void *handle)
{
	s31k_task_delete(handle);
}

/* A wake-up from an interrupt handler takes effect when the handler returns. */
void vPortYieldFromISR(void)
{
}

/* ------------------------------------------------------------ interrupts */

/*
 * esp_intr_alloc() as the Bluetooth porting layer uses it: one handler per
 * interrupt matrix source, enabled at once. Each source gets its own number
 * in the kernel's table (the Wi-Fi library uses number 1).
 */
#define BT_INTR_FIRST	8
#define BT_INTR_COUNT	8

static struct bt_intr {
	int source;
	bool used;
} s_bt_intr[BT_INTR_COUNT];

esp_err_t esp_intr_alloc(int source, int flags, void *handler, void *arg, void **ret_handle)
{
	int i;

	for (i = 0; i < BT_INTR_COUNT; i++)
		if (!s_bt_intr[i].used)
			break;
	if (i == BT_INTR_COUNT)
		return ESP_ERR_NO_MEM;
	s_bt_intr[i].used = true;
	s_bt_intr[i].source = source;
	s31k_note("bt esp_intr_alloc source, flags", (uint32_t)source, (uint32_t)flags);
	s31k_set_intr(0, (uint32_t)source, BT_INTR_FIRST + i, 3);
	s31k_set_isr(BT_INTR_FIRST + i, handler, arg);
	s31k_ints_on(1u << (BT_INTR_FIRST + i));
	if (ret_handle)
		*ret_handle = &s_bt_intr[i];
	return ESP_OK;
}

esp_err_t esp_intr_free(void *handle)
{
	struct bt_intr *b = handle;
	int i = b - s_bt_intr;

	if (i < 0 || i >= BT_INTR_COUNT || !b->used)
		return ESP_ERR_INVALID_ARG;
	s31k_ints_off(1u << (BT_INTR_FIRST + i));
	s31k_set_isr(BT_INTR_FIRST + i, NULL, NULL);
	/* The source stays bound to the number; the slot is not reused. */
	return ESP_OK;
}

/* ESP-IDF allocates the interrupt on the controller's core through an IPC call. */
esp_err_t esp_ipc_call_blocking(uint32_t cpu, void (*fn)(void *), void *arg)
{
	fn(arg);
	return ESP_OK;
}

/* ------------------------------------------------------------- memory */

/*
 * The controller asks for MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT |
 * MALLOC_CAP_DMA. Some of these buffers are handed to the Bluetooth MAC by
 * address, so they must come from internal SRAM, which the kernel maps at
 * its physical address. No fallback to kernel memory.
 */
void *heap_caps_malloc(size_t size, uint32_t caps)
{
	return s31k_malloc(size, 1);
}

void heap_caps_free(void *p)
{
	s31k_free(p);
}

/* ----------------------------------------------------------------- misc */

uint32_t esp_random(void)
{
	return s31k_rand();
}

void srand(unsigned int seed)
{
}

esp_err_t esp_register_shutdown_handler(void *handler)
{
	return ESP_OK;
}

esp_err_t esp_unregister_shutdown_handler(void *handler)
{
	return ESP_OK;
}

void esp_log_buffer_hex_internal(const char *tag, const void *buf, uint16_t len, int level)
{
}

void esp_panic_handler_feed_wdts(void)
{
}

/*
 * ESP-IDF's ROM printf wrapper: the porting layer prints its assertion text
 * through it.
 */
int esp_rom_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(1, "bt", fmt, ap);
	va_end(ap);
	return 0;
}

/*
 * Slow clock, for btdm_lp.c. ESP-IDF selects RC_SLOW (136 kHz nominal) as the
 * RTC slow clock by default and hands the controller a fifth of its calibrated
 * frequency. Our boot chain does not calibrate it; the nominal value is used.
 * Only the controller's sleep timing would depend on it, and the build with
 * controller sleep takes its low-power clock from the main crystal instead
 * (CONFIG_BT_CTRL_LP_CLK_SRC_MAIN_XTAL), so these are not what times it.
 */
int rtc_clk_slow_src_get(void)
{
	return 0;	/* SOC_RTC_SLOW_CLK_SRC_RC_SLOW, the default */
}

uint32_t esp_clk_tree_lp_slow_get_freq_hz(int precision)
{
	return 136000;
}

esp_err_t esp_clk_tree_src_get_freq_hz(int clk_src, int precision, uint32_t *freq)
{
	if (freq)
		*freq = 136000;
	return ESP_OK;
}

/*
 * Register retention for light sleep with the modem domain powered down.
 * esp_btbb_enable() asks for it when the controller is built with sleep
 * (CONFIG_BT_CTRL_SLEEP_ENABLE). Linux never enters that state: the modem
 * keeps its power, so there is nothing to save or restore. The calls succeed
 * and keep no list. Unused, and discarded at link time, when the controller
 * is built without sleep.
 */
esp_err_t sleep_retention_entries_create(const void *entries, int num, int priority, int module)
{
	return ESP_OK;
}

esp_err_t sleep_retention_module_init(int module, void *param) { return ESP_OK; }
esp_err_t sleep_retention_module_deinit(int module) { return ESP_OK; }
esp_err_t sleep_retention_module_allocate(int module) { return ESP_OK; }
esp_err_t sleep_retention_module_free(int module) { return ESP_OK; }
esp_err_t sleep_retention_module_attach(int module) { return ESP_OK; }
esp_err_t sleep_retention_module_detach(int module) { return ESP_OK; }
