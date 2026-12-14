/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ESP32-S31 radio payload for Linux: the libc, FreeRTOS, NVS and other
 * ESP-IDF service functions that Espressif's Wi-Fi libraries and the compiled
 * ESP-IDF sources import, as stubs or thin wrappers over the kernel imports.
 *
 * Kept apart from s31_glue.c so that no ESP-IDF header is included here:
 * several of these names are macros or have incompatible declarations there.
 * Only the calling convention matters (integer and pointer arguments).
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "s31_kernel.h"

typedef int esp_err_t;
#define ESP_OK			0
#define ESP_FAIL		-1
#define ESP_ERR_NVS_NOT_INIT	0x1101

char *strchr(const char *s, int c);	/* mask ROM */

static void stub_log(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(3, "lib", fmt, ap);
	va_end(ap);
}

int puts(const char *s)
{
	stub_log("%s", s);
	return 0;
}

int putchar(int c)
{
	return c;
}

int sprintf(char *out, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = s31k_vsnprintf(out, 0x7fffffff, fmt, ap);
	va_end(ap);
	return n;
}

int snprintf(char *out, size_t size, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = s31k_vsnprintf(out, size, fmt, ap);
	va_end(ap);
	return n;
}

/* ------------------------------------------------- libc and error handling */

void free(void *p)
{
	s31k_free(p);
}

void *calloc(size_t n, size_t size)
{
	return s31k_zalloc(n * size, 0);
}

void *malloc(size_t size)
{
	return s31k_malloc(size, 0);
}

char *strtok(char *s, const char *delim)
{
	static char *save;
	char *start;

	if (!s)
		s = save;
	if (!s)
		return NULL;
	while (*s && strchr(delim, *s))
		s++;
	if (!*s) {
		save = NULL;
		return NULL;
	}
	start = s;
	while (*s && !strchr(delim, *s))
		s++;
	if (*s) {
		*s = 0;
		save = s + 1;
	} else {
		save = NULL;
	}
	return start;
}

/* hexstr2bin() is the supplicant's own (utils/common.c) since stage 5. */

void abort(void)
{
	s31k_panic("abort", "", 0);
}

void __assert_func(const char *file, int line, const char *func, const char *expr)
{
	s31k_panic(expr ? expr : "assert", file ? file : func, line);
}

void _esp_error_check_failed(esp_err_t rc, const char *file, int line,
			     const char *function, const char *expression)
{
	s31k_panic(expression, file, line);
}

/* --------------------------------------------- FreeRTOS and newlib locking */

int xPortEnterCriticalTimeout(void *mux, int timeout)
{
	s31k_crit_enter();
	return 1;
}

void vPortExitCriticalMultiCore(void *mux)
{
	s31k_crit_exit();
}

int xPortInIsrContext(void)
{
	return s31k_in_isr();
}

void _lock_acquire(void **lock)
{
	if (!*lock)
		*lock = s31k_mutex_create();
	s31k_mutex_lock(*lock);
}

void _lock_release(void **lock)
{
	if (*lock)
		s31k_mutex_unlock(*lock);
}

/* ----------------------- what the supplicant's OS port imports (stage 5) */

/* port/os_xtensa.c: os_get_random() for the SNonce, os_get_time(), os_sleep(). */
void esp_fill_random(void *buf, size_t len)
{
	s31k_get_random(buf, len);
}

int gettimeofday(long long *tv, void *tz)	/* struct timeval: 64-bit seconds, then microseconds */
{
	int64_t us = s31k_time_us();

	tv[0] = us / 1000000;
	((long *)&tv[1])[0] = (long)(us % 1000000);
	return 0;
}

unsigned int sleep(unsigned int seconds)
{
	s31k_task_delay(seconds * 100);
	return 0;
}

int usleep(unsigned int us)
{
	s31k_task_delay((us + 9999) / 10000);
	return 0;
}

/* port/eloop.c waits with it; ticks are 10 ms as in the reference build. */
void vTaskDelay(uint32_t ticks)
{
	s31k_task_delay(ticks);
}

/* ------------------------------------------- stubs for unused IDF services */

/*
 * NVS as phy_init.c uses it: nothing can be read (so every PHY start is a full
 * calibration, as before), and the calibration data it wants to store after
 * the calibration is kept here, for "caldata" in /proc/s31radio
 * (docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md).
 */
#define ESP_ERR_NVS_NOT_FOUND	0x1102

int strcmp(const char *a, const char *b);	/* mask ROM */
void *memcpy(void *d, const void *s, size_t n);

static uint8_t s_cal[1904];
static uint32_t s_cal_len, s_cal_count;

esp_err_t nvs_open(const char *name, int mode, uint32_t *h) { *h = 1; return ESP_OK; }
void nvs_close(uint32_t h) { }
esp_err_t nvs_commit(uint32_t h) { return ESP_OK; }
esp_err_t nvs_erase_all(uint32_t h) { return ESP_OK; }
esp_err_t nvs_get_blob(uint32_t h, const char *k, void *v, size_t *l) { return ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_set_blob(uint32_t h, const char *k, const void *v, size_t l)
{
	if (!strcmp(k, "cal_data") && l <= sizeof(s_cal)) {
		memcpy(s_cal, v, l);
		s_cal_len = l;
		s_cal_count++;
	}
	return ESP_OK;
}
esp_err_t nvs_get_u32(uint32_t h, const char *k, uint32_t *v) { return ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_set_u32(uint32_t h, const char *k, uint32_t v) { return ESP_OK; }

/* Copies the last calibration data out; returns its length, *count how often it was stored. */
int s31w_caldata(uint8_t *out, int max, uint32_t *count)
{
	int n = (int)s_cal_len < max ? (int)s_cal_len : max;

	memcpy(out, s_cal, n);
	*count = s_cal_count;
	return n;
}

esp_err_t esp_sleep_pd_config(int domain, int option) { return ESP_OK; }
esp_err_t esp_deep_sleep_register_phy_hook(void *hook) { return ESP_OK; }
bool sleep_modem_phy_link_enabled(void) { return false; }
bool sleep_modem_phy_link_done(void) { return false; }
bool sleep_modem_wifi_modem_state_is_enabled(void) { return false; }
void sleep_modem_do_phy_retention(bool restore, bool sel, uint8_t flags) { }

/*
 * ESP-IDF reference-counts the PLL_F160M gate here. Our boot chain leaves the
 * gate open (PHY init worked in stage 1a without touching it).
 */
esp_err_t esp_clk_tree_manage_src(int clk_src, bool acquire, const void *config)
{
	return ESP_OK;
}

bool esp_gpio_is_reserved(uint64_t mask) { return false; }
esp_err_t gpio_config(const void *cfg) { return ESP_OK; }

void phy_i2c_enter_critical(void) { s31k_crit_enter(); }
void phy_i2c_exit_critical(void) { s31k_crit_exit(); }

/* Mesh and event-loop hooks that libmesh/libnet80211 reference. */
const char *const WIFI_EVENT = "WIFI_EVENT";
esp_err_t esp_event_handler_register(const char *b, int32_t id, void *h, void *a) { return ESP_OK; }
esp_err_t esp_event_handler_unregister(const char *b, int32_t id, void *h) { return ESP_OK; }
esp_err_t esp_mesh_send_event_internal(int32_t id, void *data, size_t size) { return ESP_OK; }
/* esp_wifi_connect() and esp_wifi_disconnect() are in s31_glue.c since stage 4. */

