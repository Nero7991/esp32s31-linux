/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ESP32-S31 radio payload glue for Linux, stages 2 and 3.
 *
 * Sits between Espressif's Wi-Fi libraries (libnet80211, libpp, libcore,
 * libcoexist, libphy and the mask ROM) plus a few unmodified ESP-IDF sources
 * (phy_init.c, phy_common.c, modem_clock.c, periph_ctrl.c, ...) on one side
 * and the Linux kernel driver on the other (s31_kernel.h).
 *
 * It provides:
 *   - the Wi-Fi OS adapter (wifi_osi_funcs_t) and the coexistence adapter,
 *     written against the kernel imports instead of FreeRTOS. The table
 *     layout and the meaning of each entry follow ESP-IDF's
 *     components/esp_wifi/esp32s31/esp_adapter.c and
 *     components/esp_coex/esp32s31/esp_coex_adapter.c;
 *   - the small part of FreeRTOS, esp_timer, esp_log, NVS, libc and the
 *     supplicant that the compiled ESP-IDF sources and the libraries import,
 *     as stubs or thin wrappers;
 *   - the entry points the kernel calls (s31w_*), which follow the sequence
 *     of esp_wifi_init() in components/esp_wifi/src/wifi_init.c.
 *
 * Stage 3 adds what the cfg80211 driver needs for scanning: a scan that
 * returns at once, beacons and probe responses handed to the kernel, complete
 * scan records, station address and regulatory state.
 *
 * Stage 4 adds the station connection for open networks (esp_wifi_set_config,
 * esp_wifi_connect, esp_wifi_disconnect, the two station events) and the data
 * path (esp_wifi_internal_tx, esp_wifi_internal_reg_rxcb).
 *
 * Stage 5 replaces the placeholder supplicant table with ESP-IDF's supplicant
 * (WPA2-PSK). The step from "access point found" to authentication goes
 * through the join lock in supp/s31_supp.c, which refuses unless the kernel
 * allowed joining for this attempt.
 *
 * Nothing here transmits on its own: no soft AP, no automatic reconnect.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_private/wifi.h"
#include "esp_wifi_he.h"
#include "esp_private/esp_wifi_he_private.h"
#include "esp_private/wifi_os_adapter.h"
#include "esp_private/esp_modem_clock.h"
#include "esp_private/periph_ctrl.h"
#include "private/esp_coexist_adapter.h"
#include "private/esp_coexist_internal.h"
#include "esp_phy_init.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp32s31/rom/ets_sys.h"
#include "hal/efuse_ll.h"

#include "s31_kernel.h"

#define TICK_MS			10
#define OSI_BLOCK		0xffffffffu
#define ESP_ERR_NVS_NOT_INIT	0x1101

/* ---------------------------------------------------------------- logging */

static void glue_log(int level, const char *tag, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(level, tag, fmt, ap);
	va_end(ap);
}

#define GLOG(fmt, ...) glue_log(3, "glue", fmt, ##__VA_ARGS__)

#define LIB_PRINTF(name, tag)					\
	int name(const char *fmt, ...)				\
	{							\
		va_list ap;					\
		va_start(ap, fmt);				\
		s31k_vlog(3, tag, fmt, ap);			\
		va_end(ap);					\
		return 0;					\
	}

LIB_PRINTF(phy_printf, "phy")
LIB_PRINTF(pp_printf, "pp")
LIB_PRINTF(net80211_printf, "net80211")
LIB_PRINTF(coexist_printf, "coexist")
LIB_PRINTF(mesh_printf, "mesh")

void esp_log(esp_log_config_t config, const char *tag, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(config.opts.log_level, tag, fmt, ap);
	va_end(ap);
}

uint32_t esp_log_timestamp(void)
{
	return (uint32_t)(s31k_time_us() / 1000);
}

/* ---------------------------------------------------------------- esp_timer */

/* The kernel keys its timers by the address of this object. */
struct glue_timer {
	esp_timer_cb_t cb;
	void *arg;
	bool active, periodic;
	int64_t expiry_us;
};

static void glue_timer_fire(void *p)
{
	struct glue_timer *t = p;

	if (!t->periodic)
		t->active = false;
	t->cb(t->arg);
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
	struct glue_timer *t = s31k_zalloc(sizeof(*t), 0);

	if (!t)
		return ESP_ERR_NO_MEM;
	t->cb = args->callback;
	t->arg = args->arg;
	s31k_timer_setfn(t, glue_timer_fire, t);
	*out = (esp_timer_handle_t)t;
	return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t h, uint64_t period_us)
{
	struct glue_timer *t = (struct glue_timer *)h;

	t->periodic = true;
	t->active = true;
	t->expiry_us = s31k_time_us() + period_us;
	s31k_timer_arm_us(t, (uint32_t)period_us, 1);
	return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t timeout_us)
{
	struct glue_timer *t = (struct glue_timer *)h;

	t->periodic = false;
	t->active = true;
	t->expiry_us = s31k_time_us() + timeout_us;
	s31k_timer_arm_us(t, (uint32_t)timeout_us, 0);
	return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t h)
{
	struct glue_timer *t = (struct glue_timer *)h;

	t->active = false;
	s31k_timer_disarm(t);
	return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t t)
{
	s31k_timer_done(t);
	s31k_free(t);
	return ESP_OK;
}

/* Used by the Bluetooth porting layer (callouts). */
bool esp_timer_is_active(esp_timer_handle_t h)
{
	return ((struct glue_timer *)h)->active;
}

esp_err_t esp_timer_get_expiry_time(esp_timer_handle_t h, uint64_t *expiry)
{
	struct glue_timer *t = (struct glue_timer *)h;

	if (!t->active || t->periodic)
		return ESP_ERR_INVALID_STATE;
	*expiry = t->expiry_us;
	return ESP_OK;
}

int64_t esp_timer_get_time(void)
{
	return s31k_time_us();
}

/*
 * ETSTimer, as components/esp_timer/src/ets_timer_legacy.c handles it: the
 * library owns the structure and may hand it over uninitialised, so a magic
 * value in timer_expire marks "set up". The kernel keys the timer by the
 * address of the structure.
 */
#define ETS_TIMER_MAGIC 0x12121212

static void ets_timer_setfn_w(void *p, void *fn, void *arg)
{
	ETSTimer *t = p;

	if (t->timer_expire != ETS_TIMER_MAGIC) {
		memset(t, 0, sizeof(*t));
		t->timer_expire = ETS_TIMER_MAGIC;
	}
	t->timer_func = fn;
	t->timer_arg = arg;
	s31k_timer_setfn(t, fn, arg);
}

static void ets_timer_arm_us_w(void *p, uint32_t us, bool repeat)
{
	ETSTimer *t = p;

	if (t->timer_expire != ETS_TIMER_MAGIC)
		s31k_panic("timer armed before setfn", "glue", 0);
	s31k_timer_arm_us(t, us, repeat);
}

static void ets_timer_arm_w(void *p, uint32_t ms, bool repeat)
{
	ets_timer_arm_us_w(p, ms * 1000, repeat);
}

static void ets_timer_disarm_w(void *p)
{
	ETSTimer *t = p;

	if (t->timer_expire == ETS_TIMER_MAGIC)
		s31k_timer_disarm(t);
}

static void ets_timer_done_w(void *p)
{
	ETSTimer *t = p;

	if (t->timer_expire == ETS_TIMER_MAGIC) {
		s31k_timer_done(t);
		t->timer_expire = 0;
	}
}

static int nvs_fail(void) { return ESP_ERR_NVS_NOT_INIT; }
static void nvs_close_w(uint32_t h) { }

esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
	uint32_t lo = efuse_ll_get_mac0();
	uint32_t hi = efuse_ll_get_mac1();

	/* Same byte order as esp_efuse_mac_get_default(): most significant first. */
	mac[0] = hi >> 8;
	mac[1] = hi;
	mac[2] = lo >> 24;
	mac[3] = lo >> 16;
	mac[4] = lo >> 8;
	mac[5] = lo;
	return ESP_OK;
}

/* ----------------------------------------------------------- crypto, WPA */

/*
 * Since stage 5 the supplicant is ESP-IDF's own (supp-sources.txt): the crypto
 * callback table g_wifi_default_wpa_crypto_funcs comes from its crypto_ops.c
 * and the supplicant callback table from esp_supplicant_init(). The join lock,
 * the scan frame hook and the self-test are in supp/s31_supp.c.
 */
int esp_supplicant_init(void);
void s31s_join_allow(int allowed);
int s31s_scan_frames(int on);
void s31s_stat(uint32_t *out);
int s31s_eapol_flush(void);

/* ------------------------------------------------------- Wi-Fi OS adapter */

static bool env_is_chip_w(void) { return true; }

static void set_intr_w(int32_t cpu_no, uint32_t source, uint32_t num, int32_t prio)
{
	s31k_set_intr(cpu_no, source, num, prio);
}

static void clear_intr_w(uint32_t source, uint32_t num) { }
static void set_isr_w(int32_t n, void *f, void *arg) { s31k_set_isr(n, f, arg); }
static void ints_on_w(uint32_t mask) { s31k_ints_on(mask); }
static void ints_off_w(uint32_t mask) { s31k_ints_off(mask); }
static bool is_from_isr_w(void) { return s31k_in_isr(); }

/* The lock object is only a token: one global nesting lock in the kernel. */
static void *spin_lock_create_w(void) { return s31k_malloc(4, 0); }
static void spin_lock_delete_w(void *lock) { s31k_free(lock); }

static uint32_t int_disable_w(void *mux)
{
	s31k_crit_enter();
	return 0;
}

static void int_restore_w(void *mux, uint32_t tmp)
{
	s31k_crit_exit();
}

static void task_yield_from_isr_w(void) { }

static void *semphr_create_w(uint32_t max, uint32_t init) { return s31k_sem_create(max, init); }
static void semphr_delete_w(void *s) { s31k_sem_delete(s); }
static int32_t semphr_take_w(void *s, uint32_t ticks) { return s31k_sem_take(s, ticks); }
static int32_t semphr_give_w(void *s) { return s31k_sem_give(s); }
static int32_t semphr_take_isr_w(void *s, void *hptw) { return s31k_sem_take(s, 0); }
static int32_t semphr_give_isr_w(void *s, void *hptw) { return s31k_sem_give(s); }
static void *thread_semphr_get_w(void) { return s31k_thread_sem_get(); }

static void *mutex_create_w(void) { return s31k_mutex_create(); }
static void mutex_delete_w(void *m) { s31k_mutex_delete(m); }
static int32_t mutex_lock_w(void *m) { return s31k_mutex_lock(m); }
static int32_t mutex_unlock_w(void *m) { return s31k_mutex_unlock(m); }

static void *queue_create_w(uint32_t len, uint32_t item) { return s31k_queue_create(len, item); }
static void queue_delete_w(void *q) { s31k_queue_delete(q); }
static int32_t queue_send_w(void *q, void *item, uint32_t ticks) { return s31k_queue_send(q, item, ticks, 0); }
static int32_t queue_send_isr_w(void *q, void *item, void *hptw) { return s31k_queue_send(q, item, 0, 0); }
static int32_t queue_send_front_w(void *q, void *item, uint32_t ticks) { return s31k_queue_send(q, item, ticks, 1); }
static int32_t queue_recv_w(void *q, void *item, uint32_t ticks) { return s31k_queue_recv(q, item, ticks); }
static uint32_t queue_waiting_w(void *q) { return s31k_queue_waiting(q); }

static void *wifi_create_queue_w(int len, int item)
{
	wifi_static_queue_t *q = s31k_zalloc(sizeof(*q), 0);

	if (!q)
		return NULL;
	q->handle = s31k_queue_create(len, item);
	if (!q->handle) {
		s31k_free(q);
		return NULL;
	}
	return q;
}

static void wifi_delete_queue_w(void *p)
{
	wifi_static_queue_t *q = p;

	if (q) {
		s31k_queue_delete(q->handle);
		s31k_free(q);
	}
}

static void *evg_create_w(void) { return s31k_evg_create(); }
static void evg_delete_w(void *e) { s31k_evg_delete(e); }
static uint32_t evg_set_w(void *e, uint32_t bits) { return s31k_evg_set(e, bits); }
static uint32_t evg_clear_w(void *e, uint32_t bits) { return s31k_evg_clear(e, bits); }
static uint32_t evg_wait_w(void *e, uint32_t bits, int clear, int all, uint32_t ticks)
{
	return s31k_evg_wait(e, bits, clear, all, ticks);
}

static int32_t task_create_pinned_w(void *fn, const char *name, uint32_t stack, void *param,
				    uint32_t prio, void *handle, uint32_t core)
{
	return s31k_task_create(fn, name, stack, param, prio, handle, core);
}

static int32_t task_create_w(void *fn, const char *name, uint32_t stack, void *param,
			     uint32_t prio, void *handle)
{
	return s31k_task_create(fn, name, stack, param, prio, handle, 0xffffffff);
}

static void task_delete_w(void *h) { s31k_task_delete(h); }
static void task_delay_w(uint32_t ticks) { s31k_task_delay(ticks); }
static int32_t task_ms_to_tick_w(uint32_t ms) { return ms / TICK_MS; }
static void *task_current_w(void) { return s31k_task_current(); }
static int32_t task_max_prio_w(void) { return 25; }

static void *malloc_w(size_t size) { return s31k_malloc(size, 0); }
static void free_w(void *p) { s31k_free(p); }
static void *malloc_internal_w(size_t size) { return s31k_malloc(size, 1); }
static void *realloc_internal_w(void *p, size_t size) { return s31k_realloc(p, size, 1); }
static void *calloc_internal_w(size_t n, size_t size) { return s31k_zalloc(n * size, 1); }
static void *zalloc_internal_w(size_t size) { return s31k_zalloc(size, 1); }
static void *wifi_realloc_w(void *p, size_t size) { return s31k_realloc(p, size, 0); }
static void *wifi_calloc_w(size_t n, size_t size) { return s31k_zalloc(n * size, 0); }
static void *wifi_zalloc_w(size_t size) { return s31k_zalloc(size, 0); }
static uint32_t free_heap_w(void) { return s31k_free_heap(); }

/*
 * Events go to the kernel as (id, first data word); the two station events
 * also field by field, so that the kernel does not depend on ESP-IDF's
 * structure layouts.
 */
static int32_t event_post_w(const char *base, int32_t id, void *data, size_t size, uint32_t ticks)
{
	if (base && !strcmp(base, "WIFI_EVENT")) {
		if (id == WIFI_EVENT_STA_CONNECTED && data && size >= sizeof(wifi_event_sta_connected_t)) {
			wifi_event_sta_connected_t *e = data;

			s31k_sta_event(1, e->bssid, e->channel, 0, 0, e->aid);
		} else if (id == WIFI_EVENT_STA_DISCONNECTED && data &&
			   size >= sizeof(wifi_event_sta_disconnected_t)) {
			wifi_event_sta_disconnected_t *e = data;

			s31k_sta_event(0, e->bssid, 0, e->reason, e->rssi, 0);
		}
	}
	return s31k_event_post(base, id, data, size);
}

static uint32_t rand_w(void) { return s31k_rand(); }
static unsigned long random_w(void) { return s31k_rand(); }
static int get_random_w(uint8_t *buf, size_t len) { s31k_get_random(buf, len); return 0; }
static void empty_w(void) { }

static int get_time_w(void *t)
{
	long *tv = t;	/* struct os_time { os_time_t sec; os_time_t usec; } */
	int64_t us = s31k_time_us();

	tv[0] = (long)(us / 1000000);
	tv[1] = (long)(us % 1000000);
	return 0;
}

/*
 * RTC slow clock period, 12 fractional bits of microseconds, as
 * esp_coex_common_clk_slowclk_cal_get_wrapper() returns it. ESP-IDF measures
 * it at boot; nothing measures it here. Value for a 136 kHz RC_SLOW clock.
 * Light-sleep timing uses it. Modem sleep (s31w_set_ps) kept the association
 * and its beacon timing with this constant, so it was left unmeasured.
 */
static uint32_t slowclk_cal_get_w(void) { return 30117; }

static void log_writev_w(unsigned int level, const char *tag, const char *fmt, va_list ap)
{
	s31k_vlog(level, tag, fmt, ap);
}

static void log_write_w(unsigned int level, const char *tag, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(level, tag, fmt, ap);
	va_end(ap);
}

static uint32_t log_timestamp_w(void) { return esp_log_timestamp(); }

extern void set_bb_wdg(bool busy_chk, bool srch_chk, uint16_t max_busy, uint16_t max_srch,
		       bool rst_en, bool int_en, bool clr);

/*
 * Calls of the two PHY wrappers below. With modem sleep on, the library
 * calls them around every wake for a beacon; s31w_ps_stat() reports them.
 */
static uint32_t s_phy_enables, s_phy_disables;

static void phy_enable_w(void)
{
	s_phy_enables++;
	esp_phy_enable(PHY_MODEM_WIFI);
	phy_wifi_enable_set(1);
	set_bb_wdg(true, false, 0x18, 0xaa, false, false, false);
}

static void phy_disable_w(void)
{
	s_phy_disables++;
	phy_wifi_enable_set(0);
	esp_phy_disable(PHY_MODEM_WIFI);
}

static int read_mac_w(uint8_t *mac, unsigned int type)
{
	/* Station address is the base address; other types are not used here. */
	esp_efuse_mac_get_default(mac);
	if (type == 1)			/* ESP_MAC_WIFI_SOFTAP */
		mac[5] += 1;
	return ESP_OK;
}

static void wifi_reset_mac_w(void) { modem_clock_module_mac_reset(PERIPH_WIFI_MODULE); }
static void wifi_clock_enable_w(void) { wifi_module_enable(); }
static void wifi_clock_disable_w(void) { wifi_module_disable(); }

static int coex_init_w(void) { return coex_init(); }
static void coex_deinit_w(void) { coex_deinit(); }
static int coex_enable_w(void) { return coex_enable(); }
static void coex_disable_w(void) { coex_disable(); }
static uint32_t coex_status_get_w(void) { return coex_status_get(COEX_STATUS_GET_WIFI_BITMAP); }
static int coex_wifi_request_w(uint32_t e, uint32_t l, uint32_t d) { return coex_wifi_request(e, l, d); }
static int coex_wifi_release_w(uint32_t e) { return coex_wifi_release(e); }
static int coex_wifi_channel_set_w(uint8_t p, uint8_t s) { return coex_wifi_channel_set(p, s); }
static int coex_event_duration_get_w(uint32_t e, uint32_t *d) { return coex_event_duration_get(e, d); }
static int coex_pti_get_w(uint32_t e, uint8_t *pti) { return coex_pti_get(e, pti); }
static void coex_schm_status_bit_clear_w(uint32_t t, uint32_t s) { coex_schm_status_bit_clear(t, s); }
static void coex_schm_status_bit_set_w(uint32_t t, uint32_t s) { coex_schm_status_bit_set(t, s); }
static int coex_schm_interval_set_w(uint32_t i) { return coex_schm_interval_set(i); }
static uint32_t coex_schm_interval_get_w(void) { return coex_schm_interval_get(); }
static uint8_t coex_schm_curr_period_get_w(void) { return coex_schm_curr_period_get(); }
static void *coex_schm_curr_phase_get_w(void) { return coex_schm_curr_phase_get(); }
static int coex_register_start_cb_w(int (*cb)(void)) { return coex_register_start_cb(cb); }
static int coex_schm_process_restart_w(void) { return coex_schm_process_restart(); }
static int coex_schm_register_cb_w(int type, int (*cb)(int)) { return coex_schm_register_callback(type, cb); }
static int coex_schm_flexible_period_set_w(uint8_t p) { return 0; }
static uint8_t coex_schm_flexible_period_get_w(void) { return 1; }
static void *coex_schm_get_phase_by_idx_w(int idx) { return coex_schm_get_phase_by_idx(idx); }
static int coex_preemption_end_cb_w(bool is_register, int (*cb)(uint32_t)) { return 0; }

static void regdma_link_w(void *link, uint32_t a, uint32_t b) { }
static void *retention_find_link_w(int id) { return NULL; }
static bool disable_ac_ax_w(void) { return false; }
static int32_t retention_one_w(void) { return 1; }

wifi_osi_funcs_t g_wifi_osi_funcs = {
	._version = ESP_WIFI_OS_ADAPTER_VERSION,
	._env_is_chip = env_is_chip_w,
	._set_intr = set_intr_w,
	._clear_intr = clear_intr_w,
	._set_isr = set_isr_w,
	._ints_on = ints_on_w,
	._ints_off = ints_off_w,
	._is_from_isr = is_from_isr_w,
	._spin_lock_create = spin_lock_create_w,
	._spin_lock_delete = spin_lock_delete_w,
	._wifi_int_disable = int_disable_w,
	._wifi_int_restore = int_restore_w,
	._task_yield_from_isr = task_yield_from_isr_w,
	._semphr_create = semphr_create_w,
	._semphr_delete = semphr_delete_w,
	._semphr_take = semphr_take_w,
	._semphr_give = semphr_give_w,
	._wifi_thread_semphr_get = thread_semphr_get_w,
	._mutex_create = mutex_create_w,
	._recursive_mutex_create = mutex_create_w,
	._mutex_delete = mutex_delete_w,
	._mutex_lock = mutex_lock_w,
	._mutex_unlock = mutex_unlock_w,
	._queue_create = queue_create_w,
	._queue_delete = queue_delete_w,
	._queue_send = queue_send_w,
	._queue_send_from_isr = queue_send_isr_w,
	._queue_send_to_back = queue_send_w,
	._queue_send_to_front = queue_send_front_w,
	._queue_recv = queue_recv_w,
	._queue_msg_waiting = queue_waiting_w,
	._event_group_create = evg_create_w,
	._event_group_delete = evg_delete_w,
	._event_group_set_bits = evg_set_w,
	._event_group_clear_bits = evg_clear_w,
	._event_group_wait_bits = evg_wait_w,
	._task_create_pinned_to_core = task_create_pinned_w,
	._task_create = task_create_w,
	._task_delete = task_delete_w,
	._task_delay = task_delay_w,
	._task_ms_to_tick = task_ms_to_tick_w,
	._task_get_current_task = task_current_w,
	._task_get_max_priority = task_max_prio_w,
	._malloc = malloc_w,
	._free = free_w,
	._event_post = event_post_w,
	._get_free_heap_size = free_heap_w,
	._rand = rand_w,
	._dport_access_stall_other_cpu_start_wrap = empty_w,
	._dport_access_stall_other_cpu_end_wrap = empty_w,
	._wifi_pm_sleep_lock_acquire = empty_w,
	._wifi_pm_sleep_lock_release = empty_w,
	._phy_disable = phy_disable_w,
	._phy_enable = phy_enable_w,
	._phy_update_country_info = esp_phy_update_country_info,
	._read_mac = read_mac_w,
	._timer_arm = ets_timer_arm_w,
	._timer_disarm = ets_timer_disarm_w,
	._timer_done = ets_timer_done_w,
	._timer_setfn = ets_timer_setfn_w,
	._timer_arm_us = ets_timer_arm_us_w,
	._wifi_reset_mac = wifi_reset_mac_w,
	._wifi_clock_enable = wifi_clock_enable_w,
	._wifi_clock_disable = wifi_clock_disable_w,
	._wifi_rtc_enable_iso = empty_w,
	._wifi_rtc_disable_iso = empty_w,
	._esp_timer_get_time = esp_timer_get_time,
	._nvs_set_i8 = (void *)nvs_fail,
	._nvs_get_i8 = (void *)nvs_fail,
	._nvs_set_u8 = (void *)nvs_fail,
	._nvs_get_u8 = (void *)nvs_fail,
	._nvs_set_u16 = (void *)nvs_fail,
	._nvs_get_u16 = (void *)nvs_fail,
	._nvs_open = (void *)nvs_fail,
	._nvs_close = nvs_close_w,
	._nvs_commit = (void *)nvs_fail,
	._nvs_set_blob = (void *)nvs_fail,
	._nvs_get_blob = (void *)nvs_fail,
	._nvs_erase_key = (void *)nvs_fail,
	._get_random = get_random_w,
	._get_time = get_time_w,
	._random = random_w,
	._slowclk_cal_get = slowclk_cal_get_w,
	._log_write = log_write_w,
	._log_writev = log_writev_w,
	._log_timestamp = log_timestamp_w,
	._malloc_internal = malloc_internal_w,
	._realloc_internal = realloc_internal_w,
	._calloc_internal = calloc_internal_w,
	._zalloc_internal = zalloc_internal_w,
	._wifi_malloc = malloc_w,
	._wifi_realloc = wifi_realloc_w,
	._wifi_calloc = wifi_calloc_w,
	._wifi_zalloc = wifi_zalloc_w,
	._wifi_create_queue = wifi_create_queue_w,
	._wifi_delete_queue = wifi_delete_queue_w,
	._coex_init = coex_init_w,
	._coex_deinit = coex_deinit_w,
	._coex_enable = coex_enable_w,
	._coex_disable = coex_disable_w,
	._coex_status_get = coex_status_get_w,
	._coex_wifi_request = coex_wifi_request_w,
	._coex_wifi_release = coex_wifi_release_w,
	._coex_wifi_channel_set = coex_wifi_channel_set_w,
	._coex_event_duration_get = coex_event_duration_get_w,
	._coex_pti_get = coex_pti_get_w,
	._coex_schm_status_bit_clear = coex_schm_status_bit_clear_w,
	._coex_schm_status_bit_set = coex_schm_status_bit_set_w,
	._coex_schm_interval_set = coex_schm_interval_set_w,
	._coex_schm_interval_get = coex_schm_interval_get_w,
	._coex_schm_curr_period_get = coex_schm_curr_period_get_w,
	._coex_schm_curr_phase_get = coex_schm_curr_phase_get_w,
	._coex_register_start_cb = coex_register_start_cb_w,
	._regdma_link_set_write_wait_content = regdma_link_w,
	._sleep_retention_find_link_by_id = retention_find_link_w,
	._coex_schm_process_restart = coex_schm_process_restart_w,
	._coex_schm_register_cb = coex_schm_register_cb_w,
	._coex_schm_flexible_period_set = coex_schm_flexible_period_set_w,
	._coex_schm_flexible_period_get = coex_schm_flexible_period_get_w,
	._coex_schm_get_phase_by_idx = coex_schm_get_phase_by_idx_w,
	._coex_configure_preemption_end_cb = coex_preemption_end_cb_w,
	._wifi_disable_ac_ax = disable_ac_ax_w,
	._wifi_bb_sleep_retention_attach = retention_one_w,
	._wifi_bb_sleep_retention_detach = retention_one_w,
	._wifi_mac_sleep_retention_attach = retention_one_w,
	._wifi_mac_sleep_retention_detach = retention_one_w,
	._magic = ESP_WIFI_OS_ADAPTER_MAGIC,
};

/* ------------------------------------------------------------ coex adapter */

static int coex_is_in_isr_w(void) { return s31k_in_isr(); }
static int coex_debug_matrix_init_w(int evt, int sig, bool rev) { return ESP_ERR_NOT_SUPPORTED; }
static int coex_xtal_freq_get_w(void) { return 40; }

/* Also imported directly by libphy and libcoexist: soc_xtal_freq_t, in MHz. */
int rtc_clk_xtal_freq_get(void) { return 40; }

coex_adapter_funcs_t g_coex_adapter_funcs = {
	._version = COEX_ADAPTER_VERSION,
	._task_yield_from_isr = task_yield_from_isr_w,
	._semphr_create = semphr_create_w,
	._semphr_delete = semphr_delete_w,
	._semphr_take_from_isr = semphr_take_isr_w,
	._semphr_give_from_isr = semphr_give_isr_w,
	._semphr_take = semphr_take_w,
	._semphr_give = semphr_give_w,
	._is_in_isr = coex_is_in_isr_w,
	._malloc_internal = malloc_internal_w,
	._free = free_w,
	._esp_timer_get_time = esp_timer_get_time,
	._env_is_chip = env_is_chip_w,
	._timer_disarm = ets_timer_disarm_w,
	._timer_done = ets_timer_done_w,
	._timer_setfn = ets_timer_setfn_w,
	._timer_arm_us = ets_timer_arm_us_w,
	._debug_matrix_init = coex_debug_matrix_init_w,
	._xtal_freq_get = coex_xtal_freq_get_w,
	._magic = COEX_ADAPTER_MAGIC,
};

#ifdef S31_CAL_INJECT
/*
 * Experiment (build.sh, CAL_INJECT): phy_init.c is compiled to call this in
 * place of the library's register_chipv7_phy. The calibration data of an
 * earlier boot goes in and the mode becomes PHY_RF_CAL_NONE, so the PHY starts
 * from that data instead of calibrating. Bytes 4 to 9 (the address, set by
 * phy_init.c) stay as they came.
 */
#include "s31_cal_inject.h"

extern int register_chipv7_phy(const esp_phy_init_data_t *init_data,
			       esp_phy_calibration_data_t *cal_data, int mode);

int s31_register_chipv7_phy(const esp_phy_init_data_t *init_data,
			    esp_phy_calibration_data_t *cal_data, int mode)
{
	uint8_t *c = (uint8_t *)cal_data;
	int r, same;

	memcpy(c, s31_cal_inject, 4);
	memcpy(c + 10, s31_cal_inject + 10, sizeof(s31_cal_inject) - 10);
	r = register_chipv7_phy(init_data, cal_data, PHY_RF_CAL_NONE);
	same = !memcmp(c + 10, s31_cal_inject + 10, sizeof(s31_cal_inject) - 10);
	GLOG("calibration data injected: mode asked %d, used %d (none), returned %d, data afterwards %s",
	     mode, PHY_RF_CAL_NONE, r, same ? "unchanged" : "changed");
	return r;
}
#endif

/* ---------------------------------------------------------- entry points */

/* ROM-owned pointers in internal SRAM (esp32s31.rom.coexist.ld). */
extern void *g_coa_funcs_p;
extern void *coexist_funcs;

static bool s_inited;
static bool s_system_inited;

/*
 * What ESP-IDF does once at system start, before any radio is initialised.
 * Shared by Wi-Fi (s31w_init) and Bluetooth (s31b_init in bt/s31_bt.c):
 * whichever comes first runs it.
 */
void s31_system_init(int cpu_mhz)
{
	int r;

	if (s_system_inited)
		return;
	s_system_inited = true;

	/* ROM delay loops count CPU cycles; ESP-IDF tells the ROM the CPU speed. */
	GLOG("rom cpu frequency %u MHz, setting %d", (unsigned)ets_get_cpu_frequency(), cpu_mhz);
	ets_update_cpu_frequency(cpu_mhz);

	/*
	 * These survive a reset and the ROM registration functions keep an
	 * adapter that is already there, so start from empty.
	 */
	s31k_note("stale rom coex pointers", (uint32_t)g_coa_funcs_p, (uint32_t)coexist_funcs);
	g_coa_funcs_p = NULL;
	coexist_funcs = NULL;

	/* What ESP-IDF does at system start (init_coexist, clk.c). */
	r = esp_coex_adapter_register(&g_coex_adapter_funcs);
	GLOG("esp_coex_adapter_register %d", r);
	r = coex_pre_init();
	GLOG("coex_pre_init %d", r);
}

/*
 * Stage: 0 full sequence; otherwise stop after that step (for bisecting a
 * failure from the kernel side). Returns the esp_err_t of the failing call.
 */
int s31w_init(int cpu_mhz, int static_rx, int dynamic_rx)
{
	wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
	int r;

	if (s_inited)
		return ESP_ERR_INVALID_STATE;

	s31_system_init(cpu_mhz);
	/* Also from ESP-IDF's system start (clk.c), for the Wi-Fi module. */
	modem_clock_select_lp_clock_source(PERIPH_WIFI_MODULE, MODEM_CLOCK_LPCLK_SRC_RC_SLOW, 0);

	/* esp_wifi_init(), without power management and NVS. */
	esp_wifi_internal_update_modem_sleep_default_params();
	esp_wifi_set_sleep_min_active_time(CONFIG_ESP_WIFI_SLP_DEFAULT_MIN_ACTIVE_TIME * 1000);
	esp_wifi_set_keep_alive_time(CONFIG_ESP_WIFI_SLP_DEFAULT_MAX_ACTIVE_TIME * 1000 * 1000);
	esp_wifi_set_sleep_wait_broadcast_data_time(CONFIG_ESP_WIFI_SLP_DEFAULT_WAIT_BROADCAST_DATA_TIME * 1000);
	r = coex_init();
	GLOG("coex_init %d", r);
	esp_wifi_internal_set_log_level(WIFI_LOG_INFO);
	esp_wifi_power_domain_on();

	cfg.nvs_enable = 0;
	/*
	 * WIFI_INIT_CONFIG_DEFAULT takes the feature bits from the reference
	 * build's sdkconfig, which has WPA3, OWE, GMAC and enterprise on. The
	 * supplicant in the payload has none of them (supp-config/sdkconfig.h),
	 * and the library must not choose what the supplicant cannot do, for
	 * example SAE on a network that offers WPA2 and WPA3. These are the bits
	 * ESP-IDF itself leaves out when the options are off.
	 */
	cfg.feature_caps &= ~(uint64_t)(CONFIG_FEATURE_WPA3_SAE_BIT | CONFIG_FEATURE_GMAC_BIT |
					CONFIG_FEATURE_WIFI_ENT_BIT | CONFIG_FEATURE_OWE_SOFTAP_BIT |
					CONFIG_FEATURE_WPA3_OWE_STA_BIT);
	GLOG("wifi feature caps 0x%x", (unsigned)cfg.feature_caps);
	if (static_rx > 0)
		cfg.static_rx_buf_num = static_rx;
	if (dynamic_rx > 0)
		cfg.dynamic_rx_buf_num = dynamic_rx;
	r = esp_wifi_init_internal(&cfg);
	GLOG("esp_wifi_init_internal %d (0x%x)", r, r);
	if (r != ESP_OK)
		return r;
	esp_phy_modem_init(0);
	/* As esp_wifi_init() does next: the supplicant registers its callbacks. */
	r = esp_supplicant_init();
	GLOG("esp_supplicant_init %d (0x%x)", r, r);
	if (r != ESP_OK)
		return r;
	modem_clock_configure_wifi_status(true);
	s_inited = true;
	return ESP_OK;
}

/*
 * Wi-Fi power save: 0 is WIFI_PS_NONE (the receiver stays on), 1 is
 * WIFI_PS_MIN_MODEM (modem sleep, the station wakes for every DTIM beacon).
 * Kept here so that a stop and start of the library keeps the mode.
 */
static int s_ps;

static wifi_ps_type_t ps_type(void)
{
	return s_ps ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE;
}

int s31w_start(void)
{
	int r;

	r = esp_wifi_set_storage(WIFI_STORAGE_RAM);
	GLOG("esp_wifi_set_storage %d", r);
	r = esp_wifi_set_mode(WIFI_MODE_STA);
	GLOG("esp_wifi_set_mode(STA) %d (0x%x)", r, r);
	if (r != ESP_OK)
		return r;
	r = esp_wifi_set_ps(ps_type());
	GLOG("esp_wifi_set_ps(%s) %d", s_ps ? "MIN_MODEM" : "NONE", r);
	r = esp_wifi_start();
	GLOG("esp_wifi_start %d (0x%x)", r, r);
	return r;
}

/* For cfg80211's set_power_mgmt. The library must be initialised. */
int s31w_set_ps(int on)
{
	int r;

	s_ps = !!on;
	r = esp_wifi_set_ps(ps_type());
	GLOG("esp_wifi_set_ps(%s) %d (0x%x)", s_ps ? "MIN_MODEM" : "NONE", r, r);
	return r;
}

/*
 * out[0]: the mode the library reports (wifi_ps_type_t, -1 if it gave none);
 * out[1], out[2]: calls of the library's PHY enable and disable hooks.
 */
void s31w_ps_stat(uint32_t *out)
{
	wifi_ps_type_t t = WIFI_PS_NONE;

	out[0] = esp_wifi_get_ps(&t) == ESP_OK ? (uint32_t)t : 0xffffffffU;
	out[1] = s_phy_enables;
	out[2] = s_phy_disables;
}

int s31w_stop(void)
{
	int r = esp_wifi_stop();

	GLOG("esp_wifi_stop %d (0x%x)", r, r);
	return r;
}

/* Blocking scan of all channels with the default (active) configuration. */
int s31w_scan(int *count)
{
	uint16_t n = 0;
	uint32_t st[8];
	int r;

	r = esp_wifi_scan_start(NULL, true);
	GLOG("esp_wifi_scan_start %d (0x%x)", r, r);
	if (r != ESP_OK)
		return r;
	r = esp_wifi_scan_get_ap_num(&n);
	s31s_stat(st);
	GLOG("esp_wifi_scan_get_ap_num %d, %u found, IE parse callbacks %u, failed %u", r, n,
	     (unsigned)st[2], (unsigned)st[3]);
	*count = n;
	return r;
}

/* What the kernel prints. Network names and addresses stay in the payload. */
struct s31w_ap {
	uint8_t channel;
	int8_t rssi;
	uint8_t authmode;
	uint8_t ssid_len;
	uint8_t second;
	uint8_t phy_11b : 1, phy_11g : 1, phy_11n : 1, phy_11ax : 1;
};

int s31w_scan_get(struct s31w_ap *out, int max)
{
	uint16_t n = max, i;
	wifi_ap_record_t *rec;
	int r;

	if (max <= 0)
		return 0;
	rec = s31k_zalloc(max * sizeof(*rec), 0);
	if (!rec)
		return -ESP_ERR_NO_MEM;
	r = esp_wifi_scan_get_ap_records(&n, rec);
	if (r != ESP_OK) {
		s31k_free(rec);
		return -r;
	}
	for (i = 0; i < n; i++) {
		out[i].channel = rec[i].primary;
		out[i].rssi = rec[i].rssi;
		out[i].authmode = rec[i].authmode;
		out[i].ssid_len = strnlen((const char *)rec[i].ssid, 32);
		out[i].second = rec[i].second;
		out[i].phy_11b = rec[i].phy_11b;
		out[i].phy_11g = rec[i].phy_11g;
		out[i].phy_11n = rec[i].phy_11n;
		out[i].phy_11ax = rec[i].phy_11ax;
	}
	s31k_free(rec);
	return n;
}

/* PHY only, the complete esp_phy_enable() of ESP-IDF (milestone a). */
int s31w_phy_enable(int cpu_mhz)
{
	ets_update_cpu_frequency(cpu_mhz);
	esp_phy_enable(PHY_MODEM_WIFI);
	return 0;
}

int s31w_phy_disable(void)
{
	esp_phy_disable(PHY_MODEM_WIFI);
	return 0;
}

/* ------------------------------------------- stage 3: cfg80211 entry points */

/* Station address as the library would read it, from eFuse. No Wi-Fi init needed. */
int s31w_efuse_mac(uint8_t *mac)
{
	return esp_efuse_mac_get_default(mac);
}

/* Station address the started library uses. */
int s31w_get_mac(uint8_t *mac)
{
	return esp_wifi_get_mac(WIFI_IF_STA, mac);
}

/* Regulatory state of the library: out[0..1] code, start channel, count, power, policy. */
int s31w_get_country(uint8_t *out)
{
	wifi_country_t c;
	int r;

	memset(&c, 0, sizeof(c));
	r = esp_wifi_get_country(&c);
	out[0] = c.cc[0];
	out[1] = c.cc[1];
	out[2] = c.schan;
	out[3] = c.nchan;
	out[4] = (uint8_t)c.max_tx_power;
	out[5] = c.policy;
	return r;
}

/* Layout shared with the kernel driver (esp32s31-radio.h). */
struct s31w_scan_req {
	uint8_t ssid[33];	/* NUL terminated; empty: wildcard */
	uint8_t passive;
	uint8_t frames;		/* deliver beacons and probe responses to s31k_scan_frame */
	uint8_t pad;
	uint32_t chan_bitmap;	/* bit n: channel n (1..14); 0: every allowed channel */
};

/*
 * Start a scan and return; WIFI_EVENT_SCAN_DONE follows. The caller must
 * finish with s31w_scan_end() and s31w_scan_records() (which frees the
 * library's result list) whether the scan completed or was stopped.
 */
int s31w_scan_begin(const struct s31w_scan_req *req)
{
	static uint8_t ssid[33];
	wifi_scan_config_t cfg;
	int r;

	memset(&cfg, 0, sizeof(cfg));
	if (req->ssid[0]) {
		memcpy(ssid, req->ssid, sizeof(ssid));
		ssid[32] = 0;
		cfg.ssid = ssid;
	}
	cfg.show_hidden = true;
	cfg.scan_type = req->passive ? WIFI_SCAN_TYPE_PASSIVE : WIFI_SCAN_TYPE_ACTIVE;
	cfg.channel_bitmap.ghz_2_channels = req->chan_bitmap & 0x7ffe;
	if (req->frames) {
		r = s31s_scan_frames(1);
		if (r != ESP_OK)
			GLOG("esp_wifi_register_mgmt_frame_internal %d (0x%x)", r, r);
	}
	r = esp_wifi_scan_start(&cfg, false);
	if (r != ESP_OK) {
		GLOG("esp_wifi_scan_start %d (0x%x)", r, r);
		if (req->frames)
			s31s_scan_frames(0);
	}
	return r;
}

int s31w_scan_stop(void)
{
	int r = esp_wifi_scan_stop();

	GLOG("esp_wifi_scan_stop %d (0x%x)", r, r);
	return r;
}

int s31w_scan_end(void)
{
	return s31s_scan_frames(0);
}

/* A scan record with what the kernel needs to describe a BSS to cfg80211. */
struct s31w_rec {
	uint8_t bssid[6];
	uint8_t ssid[32];
	uint8_t ssid_len;
	uint8_t channel;
	uint8_t second;		/* 0 none, 1 above, 2 below */
	int8_t rssi;
	uint8_t authmode;
	uint8_t pairwise;
	uint8_t group;
	uint8_t phy;		/* bit 0 11b, 1 11g, 2 11n, 3 11ax, 4 WPS */
};

/*
 * Copy up to max records and free the library's list. Returns the number
 * copied, or a negative esp_err_t; *total is the number the library held.
 */
int s31w_scan_records(struct s31w_rec *out, int max, int *total)
{
	uint16_t n = 0, i;
	wifi_ap_record_t *rec;
	int r;

	*total = 0;
	r = esp_wifi_scan_get_ap_num(&n);
	if (r != ESP_OK) {
		esp_wifi_clear_ap_list();
		return -r;
	}
	*total = n;
	if (n > max)
		n = max;
	if (!n) {
		esp_wifi_clear_ap_list();
		return 0;
	}
	rec = s31k_zalloc(n * sizeof(*rec), 0);
	if (!rec) {
		esp_wifi_clear_ap_list();
		return -ESP_ERR_NO_MEM;
	}
	r = esp_wifi_scan_get_ap_records(&n, rec);
	esp_wifi_clear_ap_list();
	if (r != ESP_OK) {
		s31k_free(rec);
		return -r;
	}
	for (i = 0; i < n; i++) {
		memset(&out[i], 0, sizeof(out[i]));
		memcpy(out[i].bssid, rec[i].bssid, 6);
		out[i].ssid_len = strnlen((const char *)rec[i].ssid, 32);
		memcpy(out[i].ssid, rec[i].ssid, out[i].ssid_len);
		out[i].channel = rec[i].primary;
		out[i].second = rec[i].second;
		out[i].rssi = rec[i].rssi;
		out[i].authmode = rec[i].authmode;
		out[i].pairwise = rec[i].pairwise_cipher;
		out[i].group = rec[i].group_cipher;
		out[i].phy = rec[i].phy_11b | rec[i].phy_11g << 1 | rec[i].phy_11n << 2 |
			     rec[i].phy_11ax << 3 | rec[i].wps << 4;
	}
	s31k_free(rec);
	return n;
}

/* ------------------------------ stage 4: station connection and data path */

/*
 * esp_wifi_connect() and esp_wifi_disconnect() as in ESP-IDF's
 * components/esp_wifi/src/wifi_init.c (which is not compiled into the
 * payload) with CONFIG_ESP_WIFI_ENABLE_ROAMING_APP off: the public functions
 * are the library's *_internal ones. libmesh refers to them too.
 */
esp_err_t esp_wifi_connect(void)
{
	return esp_wifi_connect_internal();
}

esp_err_t esp_wifi_disconnect(void)
{
	return esp_wifi_disconnect_internal();
}

/* Layout shared with the kernel driver (esp32s31-radio.h). */
struct s31w_conn_req {
	uint8_t ssid[32];
	uint8_t ssid_len;
	uint8_t bssid_set;
	uint8_t bssid[6];
	uint8_t channel;	/* hint, 0: none */
	uint8_t join;		/* 0: look for the network only, never authenticate */
	uint8_t frames;		/* deliver beacons and probe responses of the search */
	uint8_t auth;		/* S31W_AUTH_* */
	uint8_t pmf_required;
	uint8_t key_len;	/* 8..63: passphrase; 64: the PSK as hex digits */
	uint8_t key[64];
};

#define S31W_AUTH_OPEN		0
#define S31W_AUTH_WPA2_PSK	1	/* WPA2-PSK, or better if the access point offers it */
#define S31W_AUTH_WPA_PSK	2	/* also accept WPA (version 1, TKIP) */

/*
 * Configure the station and start connecting. Returns at once;
 * WIFI_EVENT_STA_CONNECTED or WIFI_EVENT_STA_DISCONNECTED follows.
 * No retry inside the library (failure_retry_cnt 0): one attempt, one event.
 *
 * Open: no password, authentication threshold open, no protected management
 * frames. WPA2-PSK: the passphrase or the PSK goes into the station profile,
 * from where ESP-IDF's supplicant takes it when the library has found the
 * access point (wpa_sta_connect -> wpa_set_bss -> wpa_set_passphrase: PBKDF2
 * for a passphrase, hexstr2bin for 64 hex digits); the threshold keeps the
 * library from joining a network with weaker security under the same name.
 * Protected management frames are used when the access point offers them,
 * which is ESP-IDF's default.
 *
 * The key is never logged. The local copy is wiped before returning; the
 * library keeps the profile until the next s31w_connect() replaces it.
 */
int s31w_connect(const struct s31w_conn_req *req)
{
	static wifi_config_t cfg;	/* 300 bytes, kept off the 32 KiB stack */
	int r;

	memset(&cfg, 0, sizeof(cfg));
	memcpy(cfg.sta.ssid, req->ssid, req->ssid_len > 32 ? 32 : req->ssid_len);
	if (req->bssid_set) {
		cfg.sta.bssid_set = true;
		memcpy(cfg.sta.bssid, req->bssid, 6);
		cfg.sta.scan_method = WIFI_FAST_SCAN;
	} else {
		/* Several access points with one name: take the strongest. */
		cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
		cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
	}
	cfg.sta.channel = req->channel;
	cfg.sta.failure_retry_cnt = 0;
	if (req->auth == S31W_AUTH_OPEN) {
		cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
		cfg.sta.pmf_cfg.capable = false;
		cfg.sta.pmf_cfg.required = false;
	} else {
		if (req->key_len < 8 || req->key_len > 64)
			return ESP_ERR_INVALID_ARG;
		memcpy(cfg.sta.password, req->key, req->key_len);
		cfg.sta.threshold.authmode = req->auth == S31W_AUTH_WPA_PSK ?
					     WIFI_AUTH_WPA_PSK : WIFI_AUTH_WPA2_PSK;
		cfg.sta.pmf_cfg.capable = true;
		cfg.sta.pmf_cfg.required = req->pmf_required;
	}

	s31s_join_allow(req->join);
	r = esp_wifi_set_config(WIFI_IF_STA, &cfg);
	memset(&cfg, 0, sizeof(cfg));
	if (r != ESP_OK) {
		GLOG("esp_wifi_set_config %d (0x%x)", r, r);
		s31s_join_allow(0);
		return r;
	}
	if (req->frames) {
		r = s31s_scan_frames(1);
		if (r != ESP_OK)
			GLOG("esp_wifi_register_mgmt_frame_internal %d (0x%x)", r, r);
	}
	r = esp_wifi_connect();
	GLOG("esp_wifi_connect %d (0x%x), %s, join %s", r, r,
	     req->auth == S31W_AUTH_OPEN ? "open" : req->key_len == 64 ? "WPA2-PSK (psk)" :
	     "WPA2-PSK (passphrase)", req->join ? "allowed" : "not allowed");
	if (r != ESP_OK) {
		s31s_join_allow(0);
		if (req->frames)
			s31s_scan_frames(0);
	}
	return r;
}

int s31w_disconnect(void)
{
	int r;

	s31s_join_allow(0);
	r = esp_wifi_disconnect();
	GLOG("esp_wifi_disconnect %d (0x%x)", r, r);
	return r;
}

/*
 * out[0], out[1]: calls of the library's wpa_sta_connect hook, and how many
 * were refused by the join lock; [2], [3]: element parser calls and failures;
 * [4]: EAPOL-Key frames received; [5]: EAPOL frames sent; [6]: keys installed;
 * [7]: handshakes completed.
 */
void s31w_conn_stat(uint32_t *out)
{
	s31s_stat(out);
}

/* The access point the station is associated with, as a scan record. */
int s31w_ap_info(struct s31w_rec *out)
{
	wifi_ap_record_t rec;
	int r;

	memset(&rec, 0, sizeof(rec));
	r = esp_wifi_sta_get_ap_info(&rec);
	if (r != ESP_OK)
		return r;
	memset(out, 0, sizeof(*out));
	memcpy(out->bssid, rec.bssid, 6);
	out->ssid_len = strnlen((const char *)rec.ssid, 32);
	memcpy(out->ssid, rec.ssid, out->ssid_len);
	out->channel = rec.primary;
	out->second = rec.second;
	out->rssi = rec.rssi;
	out->authmode = rec.authmode;
	out->pairwise = rec.pairwise_cipher;
	out->group = rec.group_cipher;
	out->phy = rec.phy_11b | rec.phy_11g << 1 | rec.phy_11n << 2 |
		   rec.phy_11ax << 3 | rec.wps << 4;
	return ESP_OK;
}

/* Signal strength of the access point's frames as the library averages it, dBm. */
int s31w_rssi(int *rssi)
{
	return esp_wifi_sta_get_rssi(rssi);
}

/*
 * Probes for throughput work (docs/debugging/2026-12-12_wifi-throughput.md).
 * s31w_statis_dump: the library prints its own counters through the log
 * (modules: WIFI_STATIS_BUFFER 1, RXTX 2, HW 4, DIAG 8, PS 16).
 * s31w_txstat: the library's transmit statistics for best effort traffic.
 * op 1 starts them (and clears), op 0 stops, op 2 reads into out[0..15]:
 * enable, complete, success, EDCA retries, collisions, timeouts, ACKs, block
 * ACKs, sum of the bits set in the block ACK bitmaps, round trip min, max and
 * total (microseconds from handing a frame to the hardware to its completion),
 * no memory, failures counted, error a0, widest block ACK bitmap.
 */
/*
 * Transmit power limit in units of 0.25 dBm (8 to 84), as
 * esp_wifi_set_max_tx_power takes it; 0 only reads. *now gets the limit in
 * force afterwards. Only ever used to lower the power for a measurement.
 */
int s31w_txpower(int quarter_dbm, int *now)
{
	int8_t p = 0;
	int r = ESP_OK;

	if (quarter_dbm)
		r = esp_wifi_set_max_tx_power((int8_t)quarter_dbm);
	esp_wifi_get_max_tx_power(&p);
	*now = p;
	return r;
}

/*
 * The analog registers behind the PHY's internal I2C master, the blocks the
 * PHY library itself reads and writes (found in libphy.a: block and host
 * number in front of every phy_i2c_writeReg call), 32 registers each, for a
 * comparison between boots. Read only. out: S31W_I2C_BLOCKS * 32 bytes.
 */
extern uint8_t phy_i2c_readReg(uint8_t block, uint8_t host, uint8_t reg);
extern uint32_t phy_enter_critical(void);
extern void phy_exit_critical(uint32_t level);

static const uint8_t s_i2c_blocks[][2] = {
	{ 97, 1 }, { 98, 1 }, { 99, 1 }, { 103, 1 }, { 106, 1 }, { 107, 1 },
	{ 102, 0 }, { 105, 0 }, { 109, 0 },
};

int s31w_i2cdump(uint8_t *out, uint8_t *blocks)
{
	int n = sizeof(s_i2c_blocks) / sizeof(s_i2c_blocks[0]);

	for (int b = 0; b < n; b++) {
		uint32_t level = phy_enter_critical();

		for (int r = 0; r < 32; r++)
			out[b * 32 + r] = phy_i2c_readReg(s_i2c_blocks[b][0], s_i2c_blocks[b][1], r);
		phy_exit_critical(level);
		blocks[b] = s_i2c_blocks[b][0];
	}
	return n;
}

/*
 * Write one analog register through the PHY's internal I2C master. A probe for
 * an A/B on a register that a comparison between boots singled out; the PHY
 * writes many of them again on a channel change. Returns the value read back.
 */
extern void phy_i2c_writeReg(uint8_t block, uint8_t host, uint8_t reg, uint8_t val);

int s31w_i2cwrite(int block, int host, int reg, int val)
{
	uint32_t level = phy_enter_critical();
	int back;

	phy_i2c_writeReg(block, host, reg, val);
	back = phy_i2c_readReg(block, host, reg);
	phy_exit_critical(level);
	return back;
}

/*
 * The duty cycle setting of the crystal oscillator's output (analog block 97,
 * register 10). The PHY library calibrates it at every PHY start
 * (phy_xtal_duty_cal_init: once at 2440 MHz, once at 2480 MHz), keeps the two
 * results in its calibration data (phy_param[415] and [416]; [414] is the
 * register's reset value) and writes one of them at every channel change:
 * the first for 2421 to 2459 MHz, the second elsewhere (phy_get_xtal_duty;
 * the values are folded into a per-channel register table when the PHY
 * starts, so changing phy_param later has no effect).
 * On the board this was found on, the first result came out between 39 and 55
 * from one boot to the next and decided how clean the transmitter is at full
 * power (docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md).
 *
 * val > 0: write val to the register if it holds the calibrated value for
 * 2421 to 2459 MHz (or an earlier val) now, that is if the radio is on one of
 * those channels; the library writes its own value again at the next channel
 * change, so the caller repeats this. val == 0 puts the calibrated value
 * back, val < 0 only reads. out: reset value, calibrated result for 2421 to
 * 2459 MHz, result for the other channels, the value set here (0: none),
 * register now. Only after the PHY has started.
 */
extern uint8_t phy_param[];

int s31w_xtalduty(int val, uint8_t *out)
{
	static uint8_t set;
	uint8_t cal = phy_param[415], reg;
	uint32_t level;

	if (val > 63)
		return ESP_ERR_INVALID_ARG;
	level = phy_enter_critical();
	reg = phy_i2c_readReg(97, 1, 10);
	if (val >= 0) {
		uint8_t want = val ? val : cal;

		if (reg != want && (reg == cal || (set && reg == set))) {
			phy_i2c_writeReg(97, 1, 10, want);
			reg = phy_i2c_readReg(97, 1, 10);
		}
		set = val;
	}
	out[0] = phy_param[414];
	out[1] = cal;
	out[2] = phy_param[416];
	out[3] = set;
	out[4] = reg;
	phy_exit_critical(level);
	return ESP_OK;
}

int s31w_statis_dump(uint32_t modules)
{
	return esp_wifi_statis_dump(modules);
}

/*
 * "wifi txstat diag": where transmissions fail (the library's failure matrix:
 * state of the exchange, what came back, hardware error code), trigger based
 * transmissions, the receive counters by frame format (which include the
 * access point's retransmissions to us) and the library's own print of the
 * transmit power per rate and of the power of immediate responses. For
 * docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md. The
 * receive counters are cleared by every call.
 */
extern void dbg_read_tx_power(void);
extern void dbg_read_imrsp_power(void);
extern const void *phy_debug_get_track_result(void);

/*
 * The rate the library's rate control stands at, sampled once per frame handed
 * to the library (s31w_tx). Read from the library's own state, whose layout
 * is not documented: rc_get_sta_trc(interface) returns the rate control block
 * of the station's connection, the word at offset 100 points at the current
 * entry of the rate schedule (rc11AXSchedTbl and its relatives, 12 bytes per
 * entry: rate and tries, four times), bytes 0 and 1 are the signal of the last
 * acknowledgement and its average. Found by disassembling libpp.a of ESP-IDF
 * 2ef4b3a9 (rcUpSched, rcLowerSched, rcUpdateAckSnr); a debug probe, valid for
 * that library only. Rates are wifi_phy_rate_t.
 */
extern void *rc_get_sta_trc(int ifx);
extern int read_hw_noisefloor(void);

#define RATE_HIST 48
static uint32_t s_rate_hist[RATE_HIST], s_rate_other;
static bool s_rate_on;

static void rate_sample(void)
{
	const uint8_t *trc, *e;

	if (!s_rate_on)
		return;
	trc = rc_get_sta_trc(WIFI_IF_STA);
	if (!trc)
		return;
	memcpy(&e, trc + 100, sizeof(e));
	if (e && e[0] < RATE_HIST)
		s_rate_hist[e[0]]++;
	else
		s_rate_other++;
}

static void rate_report(void)
{
	const uint8_t *trc = rc_get_sta_trc(WIFI_IF_STA), *e = NULL;

	for (int i = 0; i < RATE_HIST; i++)
		if (s_rate_hist[i])
			GLOG("txdiag: rate 0x%02x: %u", i, (unsigned)s_rate_hist[i]);
	if (s_rate_other)
		GLOG("txdiag: rate unknown: %u", (unsigned)s_rate_other);
	if (!trc)
		return;
	memcpy(&e, trc + 100, sizeof(e));
	GLOG("txdiag: rc: ack signal last %d average %d, noise floor %d (quarter dB), bytes 2..7 %02x %02x %02x %02x %02x %02x, schedule entry %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
	     (int8_t)trc[0], (int8_t)trc[1], read_hw_noisefloor(),
	     trc[2], trc[3], trc[4], trc[5], trc[6], trc[7],
	     e ? e[0] : 0, e ? e[1] : 0, e ? e[2] : 0, e ? e[3] : 0, e ? e[4] : 0, e ? e[5] : 0,
	     e ? e[6] : 0, e ? e[7] : 0, e ? e[8] : 0, e ? e[9] : 0, e ? e[10] : 0, e ? e[11] : 0);
}

static void txdiag(void)
{
	static const char *const state[TEST_TX_FAIL_MAX] = {
		"success", "fail-rts", "wait-cts", "fail-cts", "fail-data", "wait-ack" };
	static const char *const match[TEST_TX_WAIT_MAX] = {
		"match", "not-to-self", "mismatch", "timeout" };
	static const char *const err[TEST_TX_FAIL_ERROR_MAX] = {
		"h00", "h53", "h63", "h75", "h41", "h42", "h47", "h80", "h5a", "hxx" };
	static esp_test_tx_statistics_t st;
	static esp_test_tx_fail_statistics_t fail[TEST_TX_FAIL_MAX];
	static esp_test_tx_tb_statistics_t tb;
	static esp_test_hw_tb_statistics_t hwtb;
	static esp_test_hw_rx_statistics_t hw;
	static esp_test_rx_statistics_t rx;
	int r;

	memset(&st, 0, sizeof(st));
	memset(fail, 0, sizeof(fail));
	r = esp_wifi_get_tx_statistics(ESP_WIFI_ACI_BE, &st, fail);
	GLOG("txdiag: get %d, enable %u, complete %u, tb_times %u, tb_last %u, retry_tb %u, tb_rx_ba %u, rx_dump_ba %u, muedca enable %u times %u",
	     r, (unsigned)st.tx_enable, (unsigned)st.tx_complete, (unsigned)st.tb_times,
	     (unsigned)st.tb_last, (unsigned)st.retry_tb, (unsigned)st.tb_rx_ba,
	     (unsigned)st.rx_dump_ba, (unsigned)st.tx_muedca_enable, (unsigned)st.muedca_times);
	GLOG("txdiag: states: success %u, fail-rts %u, wait-cts %u, fail-cts %u, fail-data %u, wait-ack %u",
	     (unsigned)fail[0].count, (unsigned)fail[1].count, (unsigned)fail[2].count,
	     (unsigned)fail[3].count, (unsigned)fail[4].count, (unsigned)fail[5].count);
	for (int h = 0; h < TEST_TX_FAIL_MAX; h++)
		for (int j = 0; j < TEST_TX_WAIT_MAX; j++)
			for (int k = 0; k < TEST_TX_FAIL_ERROR_MAX; k++)
				if (fail[h].match[j][k])
					GLOG("txdiag: %s %s %s: %u", state[h], match[j], err[k],
					     (unsigned)fail[h].match[j][k]);
	memset(&tb, 0, sizeof(tb));
	esp_wifi_get_tx_tb_statistics(ESP_WIFI_ACI_BE, &tb);
	memset(&hwtb, 0, sizeof(hwtb));
	esp_test_get_hw_tb_statistics(&hwtb);
	GLOG("txdiag: tb: suc %u ack %u err %u, frames suc %u ack %u err %u tot %u sent %u; hw: triggers %u, tb_times %u, qos null %u, cca cancel %u, sifs abort %u, power out of range %u",
	     (unsigned)tb.complete_suc_tb, (unsigned)tb.complete_ack_tb, (unsigned)tb.complete_err_tb,
	     (unsigned)tb.complete_tb_suc_count, (unsigned)tb.complete_tb_ack_count,
	     (unsigned)tb.complete_tb_err_count, (unsigned)tb.complete_tb_tot_count,
	     (unsigned)tb.complete_tb_pack_sent, hwtb.rx_trig, hwtb.tb_times, hwtb.tb_qos_null,
	     hwtb.tb_cca_cancel, hwtb.tb_sifs_abort, hwtb.tb_pwr_outof_range);
	memset(&hw, 0, sizeof(hw));
	esp_test_get_hw_rx_statistics(&hw);
	GLOG("txdiag: hw rx: fcs %u abort %u abort_fcs_pass %u pwrdrop %u samebm %u mpdu %u end %u datasuc %u lastunmatch %u other_ucast %u btblock %u freqhop %u ack_int %u rts_int %u",
	     hw.rx_fcs_err, hw.rx_abort, hw.rx_abort_fcs_pass, hw.nrx_err_pwrdrop, hw.rx_samebm_errcnt,
	     hw.rx_mpdu, hw.rx_end_cnt, hw.rx_datasuc, hw.rx_lastunmatch_err, hw.rx_other_ucast,
	     hw.rx_btblock_err, hw.rx_freqhop_err, hw.rx_ack_int_cnt, hw.rx_rts_int_cnt);
	GLOG("txdiag: hw rx errors: brx_agc %u brx %u nrx %u abort %u agcexit %u bboff %u fdm_wdg %u restart %u serv %u txover %u unsupport %u htsig %u hesiga_crc %u rxhung %u txhung %u",
	     hw.brx_err_agc, hw.brx_err, hw.nrx_err, hw.nrx_err_abort, hw.nrx_err_agcexit,
	     hw.nrx_err_bboff, hw.nrx_err_fdm_wdg, hw.nrx_err_restart, hw.nrx_err_serv,
	     hw.nrx_err_txover, hw.nrx_err_unsupport, hw.nrx_htsig_err, hw.nrx_hesiga_crc,
	     hw.rxhung_statis, hw.txhung_statis);
	esp_test_clr_hw_statistics();
	memset(&rx, 0, sizeof(rx));
	r = esp_wifi_get_rx_statistics(0, &rx);
	GLOG("txdiag: rx tid 0 (%d): legacy %u, ht %u retry %u, su %u retry %u txbf %u, ersu %u, mu %u retry %u, isr %u, blocks %u",
	     r, (unsigned)rx.legacy, (unsigned)rx.ht, (unsigned)rx.ht_retry, (unsigned)rx.su,
	     (unsigned)rx.su_retry, (unsigned)rx.su_txbf, (unsigned)rx.ersu, (unsigned)rx.mu,
	     (unsigned)rx.mu_retry, (unsigned)rx.rx_isr, (unsigned)rx.rx_nblks);
	GLOG("txdiag: rx rssi min/max by class: %d/%d %d/%d %d/%d %d/%d",
	     rx.rx_min_rssi[0], rx.rx_max_rssi[0], rx.rx_min_rssi[1], rx.rx_max_rssi[1],
	     rx.rx_min_rssi[2], rx.rx_max_rssi[2], rx.rx_min_rssi[3], rx.rx_max_rssi[3]);
	esp_wifi_clr_rx_statistics(8);
	rate_report();
	{
		/* What the PHY's once-a-second tracking last did, and at which temperature. */
		const struct {
			int16_t temp_curr, temp_rfpll, temp_wifi_power, temp_bt_power, temp_rxcal, temp_txcal;
			uint16_t flag;
		} *t = (const void *)phy_debug_get_track_result();

		if (t)
			GLOG("txdiag: phy track: now %d, rfpll %d, wifi power %d, bt power %d, rxcal %d, txcal %d, flag 0x%x",
			     t->temp_curr, t->temp_rfpll, t->temp_wifi_power, t->temp_bt_power,
			     t->temp_rxcal, t->temp_txcal, t->flag);
	}
	dbg_read_tx_power();
	dbg_read_imrsp_power();
}

int s31w_txstat(int op, uint32_t *out)
{
	static esp_test_tx_statistics_t st;
	/* One entry per failure state: the library fills TEST_TX_FAIL_MAX of them. */
	static esp_test_tx_fail_statistics_t fail[TEST_TX_FAIL_MAX];
	int r;

	if (op == 1) {
		r = esp_wifi_enable_tx_statistics(ESP_WIFI_ACI_BE, true);
		if (r == ESP_OK)
			r = esp_wifi_clr_tx_statistics(ESP_WIFI_ACI_BE);
		esp_wifi_enable_rx_statistics(true, false);
		esp_wifi_clr_rx_statistics(8);
		memset(s_rate_hist, 0, sizeof(s_rate_hist));
		s_rate_other = 0;
		s_rate_on = true;
		return r;
	}
	if (op == 0) {
		s_rate_on = false;
		return esp_wifi_enable_tx_statistics(ESP_WIFI_ACI_BE, false);
	}
	if (op == 3) {
		txdiag();
		return ESP_OK;
	}
	memset(&st, 0, sizeof(st));
	memset(fail, 0, sizeof(fail));
	r = esp_wifi_get_tx_statistics(ESP_WIFI_ACI_BE, &st, fail);
	out[0] = st.tx_enable;
	out[1] = st.tx_complete;
	out[2] = st.tx_succ;
	out[3] = st.retry_edca;
	out[4] = st.collision;
	out[5] = st.timeout;
	out[6] = st.rx_ack;
	out[7] = st.rx_ba;
	out[8] = st.rx_tot_bitmap;
	out[9] = st.tx_min_rtt;
	out[10] = st.tx_max_rtt;
	out[11] = st.tx_tot_rtt;
	out[12] = st.tx_no_mem;
	out[13] = 0;
	for (int i = 0; i < TEST_TX_FAIL_MAX; i++)
		out[13] += fail[i].count;
	out[14] = st.tx_error_a0;
	out[15] = st.rx_max_bitmap;
	return r;
}

/*
 * Transmit one Ethernet frame (destination, source, type, payload) on the
 * station interface. The library copies it, so the caller keeps its buffer.
 * This is what ESP-IDF's wifi_netif.c (wifi_transmit) calls for lwIP.
 */
int s31w_tx(const void *frame, uint32_t len)
{
	int r;

	/* An EAPOL-Key frame that found no buffer goes first (s31_supp.c). */
	r = s31s_eapol_flush();
	if (r != ESP_OK)
		return r;
	rate_sample();
	return esp_wifi_internal_tx(WIFI_IF_STA, (void *)frame, (uint16_t)len);
}

/*
 * Receive callback, as wifi_sta_receive() in wifi_netif.c: "buffer" is an
 * Ethernet frame inside the library's receive buffer "eb", which belongs to
 * the callee and goes back with esp_wifi_internal_free_rx_buffer(). The
 * kernel copies the frame into its own buffer before this returns.
 */
static esp_err_t sta_rx_w(void *buffer, uint16_t len, void *eb)
{
	if (buffer && len)
		s31k_sta_rx(buffer, len);
	if (eb)
		esp_wifi_internal_free_rx_buffer(eb);
	return ESP_OK;
}

int s31w_rx_enable(int on)
{
	return esp_wifi_internal_reg_rxcb(WIFI_IF_STA, on ? sta_rx_w : NULL);
}
