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
 * path (esp_wifi_internal_tx, esp_wifi_internal_reg_rxcb). The step from
 * "access point found" to authentication goes through sta_connect_w() below,
 * which refuses unless the kernel allowed joining for this attempt.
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

static int crypto_unavailable(void)
{
	GLOG("crypto callback used, none is provided in stage 2");
	return -1;
}

#define NOCRYPTO(type) ((type)(void *)crypto_unavailable)

const wpa_crypto_funcs_t g_wifi_default_wpa_crypto_funcs = {
	.size = sizeof(wpa_crypto_funcs_t),
	.version = ESP_WIFI_CRYPTO_VERSION,
	.hmac_sha256_vector = NOCRYPTO(esp_hmac_sha256_vector_t),
	.pbkdf2_sha1 = NOCRYPTO(esp_pbkdf2_sha1_t),
	.aes_128_encrypt = NOCRYPTO(esp_aes_128_encrypt_t),
	.aes_128_decrypt = NOCRYPTO(esp_aes_128_decrypt_t),
	.omac1_aes_128 = NOCRYPTO(esp_omac1_aes_128_t),
	.ccmp_decrypt = NOCRYPTO(esp_ccmp_decrypt_t),
	.ccmp_encrypt = NOCRYPTO(esp_ccmp_encrypt_t),
	.aes_gmac = NOCRYPTO(esp_aes_gmac_t),
	.sha256_vector = NOCRYPTO(esp_sha256_vector_t),
	.aes_wrap = NOCRYPTO(esp_aes_wrap_t),
	.aes_unwrap = NOCRYPTO(esp_aes_unwrap_t),
};

/*
 * Supplicant callback table, same layout as struct wpa_funcs in ESP-IDF's
 * components/wpa_supplicant/esp_supplicant/src/esp_wifi_driver.h at 2ef4b3a9.
 * No supplicant runs in stage 2: station init succeeds, everything that would
 * start or continue an association fails. The information element parser is
 * the real one, so scan records get their authentication mode.
 */
struct s31_wpa_funcs {
	bool (*wpa_sta_init)(void);
	bool (*wpa_sta_deinit)(void);
	int (*wpa_sta_connect)(uint8_t *bssid);
	void (*wpa_sta_connected_cb)(uint8_t *bssid);
	void (*wpa_sta_disconnected_cb)(uint8_t reason_code);
	int (*wpa_sta_rx_eapol)(uint8_t *src_addr, uint8_t *buf, uint32_t len);
	bool (*wpa_sta_in_4way_handshake)(void);
	void *(*wpa_ap_init)(void);
	bool (*wpa_ap_deinit)(void *data);
	bool (*wpa_ap_join)(void *join);
	bool (*wpa_ap_remove)(uint8_t *bssid);
	uint8_t *(*wpa_ap_get_wpa_ie)(size_t *len);
	bool (*wpa_ap_rx_eapol)(void *hapd_data, void *sm, uint8_t *data, size_t data_len);
	void (*wpa_ap_get_peer_spp_msg)(void *sm, bool *spp_cap, bool *spp_req);
	char *(*wpa_config_parse_string)(const char *value, size_t *len);
	int (*wpa_parse_wpa_ie)(const uint8_t *wpa_ie, size_t wpa_ie_len, void *data);
	int (*wpa_config_bss)(uint8_t *bssid);
	int (*wpa_michael_mic_failure)(uint16_t is_unicast);
	uint8_t *(*wpa3_build_sae_msg)(uint8_t *bssid, uint32_t type, size_t *len);
	int (*wpa3_parse_sae_msg)(uint8_t *buf, size_t len, uint32_t type, uint16_t status);
	int (*wpa3_hostap_handle_auth)(uint8_t *buf, size_t len, uint32_t type, uint16_t status, uint8_t *bssid);
	int (*wpa_sta_rx_mgmt)(uint8_t type, uint8_t *frame, size_t len, uint8_t *sender, int8_t rssi, uint8_t channel, uint64_t current_tsf);
	void (*wpa_config_done)(void);
	uint8_t *(*owe_build_dhie)(uint16_t group);
	int (*owe_process_assoc_resp)(const uint8_t *rsn_ie, size_t rsn_len, const uint8_t *dh_ie, size_t dh_len);
	void (*wpa_sta_clear_curr_pmksa)(void);
	void (*wpa_config_reload)(void);
	int (*wpa_parse_wpa_ie_scan_only)(const uint8_t *wpa_ie, size_t wpa_ie_len, void *data);
};

static uint32_t s_wpa_ie_parse_calls, s_wpa_ie_parse_fails;

/* components/wpa_supplicant/esp_supplicant/src/esp_wpa_main.c, compiled in. */
int wpa_parse_wpa_ie_wrapper(const uint8_t *wpa_ie, size_t wpa_ie_len, void *data);
int wpa_parse_wpa_ie_scan_only_wrapper(const uint8_t *wpa_ie, size_t wpa_ie_len, void *data);

/* components/wpa_supplicant/esp_supplicant/src/esp_wifi_driver.h */
#define S31_NONE_AUTH	0x01
uint8_t esp_wifi_sta_get_prof_authmode_internal(void);
esp_err_t esp_wifi_sta_connect_internal(const uint8_t *bssid);

static bool s_join_allowed;
static uint32_t s_sta_connect_calls, s_sta_connect_refused;

/*
 * wpa_sta_connect: the library has chosen a BSS for the configured network
 * and asks the supplicant to go on. ESP-IDF's wpa_sta_connect() (esp_wpa_main.c)
 * sets up the key management for the profile, adds its association request
 * elements (radio measurement, MBO) and calls esp_wifi_sta_connect_internal(),
 * which starts authentication. Here: open profiles only, no extra elements,
 * and only when the kernel driver allowed joining for this attempt. A refusal
 * means no authentication frame is sent.
 */
static int sta_connect_w(uint8_t *bssid)
{
	uint8_t mode = esp_wifi_sta_get_prof_authmode_internal();
	int r;

	s_sta_connect_calls++;
	if (!bssid || !s_join_allowed || mode != S31_NONE_AUTH) {
		s_sta_connect_refused++;
		GLOG("wpa_sta_connect refused: join %s, profile auth mode %u (open is %u)",
		     s_join_allowed ? "allowed" : "not allowed", mode, S31_NONE_AUTH);
		return -1;
	}
	r = esp_wifi_sta_connect_internal(bssid);
	GLOG("wpa_sta_connect: esp_wifi_sta_connect_internal %d (0x%x)", r, r);
	return r;
}

static bool wpa_true(void) { return true; }
static bool wpa_false(void) { return false; }
static int wpa_fail(void) { return -1; }
static void wpa_void(void) { }
static void *wpa_null(void) { return NULL; }
static int wpa_parse_ie_w(const uint8_t *ie, size_t len, void *data)
{
	int r = wpa_parse_wpa_ie_wrapper(ie, len, data);

	s_wpa_ie_parse_calls++;
	if (r)
		s_wpa_ie_parse_fails++;
	return r;
}

static int wpa_parse_ie_scan_w(const uint8_t *ie, size_t len, void *data)
{
	int r = wpa_parse_wpa_ie_scan_only_wrapper(ie, len, data);

	s_wpa_ie_parse_calls++;
	if (r)
		s_wpa_ie_parse_fails++;
	return r;
}

/*
 * Beacons and probe responses, while a cfg80211 scan runs (stage 3). The
 * library calls this for the management subtypes registered with
 * esp_wifi_register_mgmt_frame_internal(); "frame" starts at the fixed fields
 * of the frame body (timestamp, beacon interval, capability) and is followed
 * by the information elements. Same use as esp-hosted-ng's firmware
 * (esp_hosted_ng/esp/esp_driver/network_adapter/main/cmd.c, sta_rx_probe).
 */
static int sta_rx_mgmt_w(uint8_t type, uint8_t *frame, size_t len, uint8_t *sender,
			 int8_t rssi, uint8_t channel, uint64_t tsf)
{
	if (!frame || !sender)
		return -1;
	s31k_scan_frame(type, frame, len, sender, rssi, channel,
			(uint32_t)tsf, (uint32_t)(tsf >> 32));
	return 0;
}

static struct s31_wpa_funcs s_wpa_cb = {
	.wpa_sta_init = wpa_true,
	.wpa_sta_deinit = wpa_true,
	.wpa_sta_connect = sta_connect_w,
	.wpa_sta_connected_cb = (void *)wpa_void,
	.wpa_sta_disconnected_cb = (void *)wpa_void,
	.wpa_sta_rx_eapol = (void *)wpa_fail,
	.wpa_sta_in_4way_handshake = wpa_false,
	.wpa_ap_init = wpa_null,
	.wpa_ap_deinit = (void *)wpa_true,
	.wpa_ap_join = (void *)wpa_false,
	.wpa_ap_remove = (void *)wpa_true,
	.wpa_ap_get_wpa_ie = (void *)wpa_null,
	.wpa_ap_rx_eapol = (void *)wpa_false,
	.wpa_ap_get_peer_spp_msg = (void *)wpa_void,
	.wpa_config_parse_string = (void *)wpa_null,
	.wpa_parse_wpa_ie = wpa_parse_ie_w,
	.wpa_config_bss = NULL,
	.wpa_michael_mic_failure = (void *)wpa_fail,
	.wpa3_build_sae_msg = (void *)wpa_null,
	.wpa3_parse_sae_msg = (void *)wpa_fail,
	.wpa3_hostap_handle_auth = (void *)wpa_fail,
	.wpa_sta_rx_mgmt = sta_rx_mgmt_w,
	.wpa_config_done = wpa_void,
	.owe_build_dhie = (void *)wpa_null,
	.owe_process_assoc_resp = (void *)wpa_fail,
	.wpa_sta_clear_curr_pmksa = wpa_void,
	.wpa_config_reload = wpa_void,
	.wpa_parse_wpa_ie_scan_only = wpa_parse_ie_scan_w,
};

int esp_wifi_register_wpa_cb_internal(struct s31_wpa_funcs *cb);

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
 * Only light-sleep timing uses it and power save is off in stage 2.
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

static void phy_enable_w(void)
{
	esp_phy_enable(PHY_MODEM_WIFI);
	phy_wifi_enable_set(1);
	set_bb_wdg(true, false, 0x18, 0xaa, false, false, false);
}

static void phy_disable_w(void)
{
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
	if (static_rx > 0)
		cfg.static_rx_buf_num = static_rx;
	if (dynamic_rx > 0)
		cfg.dynamic_rx_buf_num = dynamic_rx;
	r = esp_wifi_init_internal(&cfg);
	GLOG("esp_wifi_init_internal %d (0x%x)", r, r);
	if (r != ESP_OK)
		return r;
	esp_phy_modem_init(0);
	r = esp_wifi_register_wpa_cb_internal(&s_wpa_cb);
	GLOG("esp_wifi_register_wpa_cb_internal %d", r);
	modem_clock_configure_wifi_status(true);
	s_inited = true;
	return ESP_OK;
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
	r = esp_wifi_set_ps(WIFI_PS_NONE);
	GLOG("esp_wifi_set_ps(NONE) %d", r);
	r = esp_wifi_start();
	GLOG("esp_wifi_start %d (0x%x)", r, r);
	return r;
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
	int r;

	r = esp_wifi_scan_start(NULL, true);
	GLOG("esp_wifi_scan_start %d (0x%x)", r, r);
	if (r != ESP_OK)
		return r;
	r = esp_wifi_scan_get_ap_num(&n);
	GLOG("esp_wifi_scan_get_ap_num %d, %u found, IE parse callbacks %u, failed %u", r, n,
	     (unsigned)s_wpa_ie_parse_calls, (unsigned)s_wpa_ie_parse_fails);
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

int esp_wifi_register_mgmt_frame_internal(uint32_t type, uint32_t subtype);

#define STYPE_PROBE_RESP	5
#define STYPE_BEACON		8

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
		r = esp_wifi_register_mgmt_frame_internal((1u << STYPE_BEACON) | (1u << STYPE_PROBE_RESP), 0);
		if (r != ESP_OK)
			GLOG("esp_wifi_register_mgmt_frame_internal %d (0x%x)", r, r);
	}
	r = esp_wifi_scan_start(&cfg, false);
	if (r != ESP_OK) {
		GLOG("esp_wifi_scan_start %d (0x%x)", r, r);
		if (req->frames)
			esp_wifi_register_mgmt_frame_internal(0, 0);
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
	return esp_wifi_register_mgmt_frame_internal(0, 0);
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
	uint8_t pad;
};

/*
 * Configure the station for an open network and start connecting. Returns at
 * once; WIFI_EVENT_STA_CONNECTED or WIFI_EVENT_STA_DISCONNECTED follows.
 * No password, authentication threshold open, no protected management frames,
 * no retry inside the library (failure_retry_cnt 0): one attempt, one event.
 */
int s31w_connect(const struct s31w_conn_req *req)
{
	wifi_config_t cfg;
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
	cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
	cfg.sta.pmf_cfg.capable = false;
	cfg.sta.pmf_cfg.required = false;
	cfg.sta.failure_retry_cnt = 0;

	s_join_allowed = req->join;
	r = esp_wifi_set_config(WIFI_IF_STA, &cfg);
	if (r != ESP_OK) {
		GLOG("esp_wifi_set_config %d (0x%x)", r, r);
		s_join_allowed = false;
		return r;
	}
	if (req->frames) {
		r = esp_wifi_register_mgmt_frame_internal((1u << STYPE_BEACON) | (1u << STYPE_PROBE_RESP), 0);
		if (r != ESP_OK)
			GLOG("esp_wifi_register_mgmt_frame_internal %d (0x%x)", r, r);
	}
	r = esp_wifi_connect();
	GLOG("esp_wifi_connect %d (0x%x), join %s", r, r, req->join ? "allowed" : "not allowed");
	if (r != ESP_OK) {
		s_join_allowed = false;
		if (req->frames)
			esp_wifi_register_mgmt_frame_internal(0, 0);
	}
	return r;
}

int s31w_disconnect(void)
{
	int r;

	s_join_allowed = false;
	r = esp_wifi_disconnect();
	GLOG("esp_wifi_disconnect %d (0x%x)", r, r);
	return r;
}

/* out[0], out[1]: calls of the library's wpa_sta_connect hook, and how many were refused. */
void s31w_conn_stat(uint32_t *out)
{
	out[0] = s_sta_connect_calls;
	out[1] = s_sta_connect_refused;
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

/*
 * Transmit one Ethernet frame (destination, source, type, payload) on the
 * station interface. The library copies it, so the caller keeps its buffer.
 * This is what ESP-IDF's wifi_netif.c (wifi_transmit) calls for lwIP.
 */
int s31w_tx(const void *frame, uint32_t len)
{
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
