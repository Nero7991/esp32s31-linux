/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ESP32-S31 radio payload for Linux, stage 5: what sits between ESP-IDF's
 * supplicant (supp-sources.txt, compiled unmodified) and the Wi-Fi library.
 * Compiled with the supplicant's own include paths and configuration, so that
 * struct wpa_funcs and struct wpa_sm are the ones the supplicant uses.
 *
 * 1. The callback table. esp_supplicant_init() builds its table and registers
 *    it; that call is redirected here (supp-sources.txt), and three entries
 *    get a wrapper before the table goes to the library:
 *      wpa_sta_connect   the join lock: refuse unless the kernel driver
 *                        allowed joining for this attempt, so that nothing
 *                        after the search (authentication, association,
 *                        handshake) happens while joining is locked;
 *      wpa_sta_rx_mgmt   beacons and probe responses go to the kernel (the
 *                        cfg80211 scan results), everything else to the
 *                        supplicant;
 *      wpa_sta_rx_eapol, wpa_parse_wpa_ie*   counters only.
 *    The supplicant's management frame registration (association responses,
 *    authentication frames) is merged with the scan's (beacons, probe
 *    responses) instead of one replacing the other.
 *
 * 2. Four library calls of the supplicant pass through here: EAPOL transmit,
 *    key install, key read-back, "handshake done" and deauthenticate. Outside
 *    the self-test they are counted and passed on unchanged.
 *
 * 3. The self-test (s31w_selftest): published vectors through the
 *    supplicant's crypto, and a complete WPA2-PSK handshake (4-way, group
 *    rekey, three messages that must be rejected) through its state machine
 *    against prepared access point messages, with the calls of (2) captured
 *    instead of passed on. Nothing reaches the radio. Vectors and how they
 *    were made: s31_supp_vectors.h, gen-supp-vectors.py.
 *
 * Keys and passphrases are never logged. The self-test prints its own made-up
 * frames; the supplicant's debug output (which includes key dumps) is
 * compiled out (DEBUG_PRINT is not defined).
 */
#include "utils/includes.h"
#include "utils/common.h"
#include "common/defs.h"
#include "common/eapol_common.h"
#include "common/wpa_common.h"
#include "rsn_supp/wpa.h"
#include "rsn_supp/wpa_i.h"
#include "rsn_supp/wpa_ie.h"
#include "crypto/sha1.h"
#include "crypto/md5.h"
#include "crypto/aes_wrap.h"
#include "esp_wifi_driver.h"
#include "esp_private/wifi.h"
#include "esp_wifi_crypto_types.h"

#include "s31_kernel.h"
#include "s31_supp_vectors.h"

#ifdef DEBUG_PRINT
#error "the supplicant's debug output prints keys; it must stay compiled out"
#endif

#define STYPE_PROBE_RESP	5
#define STYPE_BEACON		8
#define SCAN_TYPES		((1u << STYPE_BEACON) | (1u << STYPE_PROBE_RESP))

static void slog(const char *tag, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	s31k_vlog(3, tag, fmt, ap);
	va_end(ap);
}

/* ------------------------------------------------------------ counters */

static bool s_join_allowed;
static uint32_t s_connect_calls, s_connect_refused, s_ie_calls, s_ie_fails;
static uint32_t s_eapol_rx, s_eapol_tx, s_keys, s_done, s_deauth;

void s31s_join_allow(int allowed)
{
	s_join_allowed = allowed;
}

void s31s_stat(uint32_t *out)
{
	out[0] = s_connect_calls;
	out[1] = s_connect_refused;
	out[2] = s_ie_calls;
	out[3] = s_ie_fails;
	out[4] = s_eapol_rx;
	out[5] = s_eapol_tx;
	out[6] = s_keys;
	out[7] = s_done;
}

/* ------------------------------------------- the supplicant's callbacks */

static int (*s_connect)(uint8_t *bssid);
static int (*s_rx_mgmt)(u8 type, u8 *frame, size_t len, u8 *sender, int8_t rssi, u8 channel,
			u64 tsf);
static int (*s_rx_eapol)(u8 *src, u8 *buf, u32 len);
static int (*s_parse)(const u8 *ie, size_t len, wifi_wpa_ie_t *data);
static int (*s_parse_scan)(const u8 *ie, size_t len, wifi_wpa_ie_t *data);

/*
 * wpa_sta_connect: the library has found an access point for the configured
 * network and asks the supplicant to go on. ESP-IDF's wpa_sta_connect()
 * (esp_wpa_main.c) sets up key management, derives the PMK from the profile's
 * passphrase, sets the association request elements and calls
 * esp_wifi_sta_connect_internal(), which starts authentication. A refusal
 * here means no authentication frame is sent and no PMK is derived.
 */
static int sta_connect_w(uint8_t *bssid)
{
	int r;

	s_connect_calls++;
	if (!bssid || !s_join_allowed) {
		s_connect_refused++;
		slog("glue", "wpa_sta_connect refused: join not allowed");
		return -1;
	}
	r = s_connect(bssid);
	slog("glue", "wpa_sta_connect: %d (0x%x), profile auth mode %u", r, r,
	     esp_wifi_sta_get_prof_authmode_internal());
	return r;
}

/*
 * Management frames the library hands to the supplicant. Beacons and probe
 * responses are only registered while a cfg80211 scan or a connection search
 * runs (s31s_scan_frames); "frame" starts at the fixed fields of the frame
 * body. Same use as esp-hosted-ng's firmware (sta_rx_probe in cmd.c).
 */
static int sta_rx_mgmt_w(u8 type, u8 *frame, size_t len, u8 *sender, int8_t rssi, u8 channel,
			 u64 tsf)
{
	if (type == STYPE_BEACON || type == STYPE_PROBE_RESP) {
		if (!frame || !sender)
			return -1;
		s31k_scan_frame(type, frame, len, sender, rssi, channel,
				(uint32_t)tsf, (uint32_t)(tsf >> 32));
		return 0;
	}
	return s_rx_mgmt ? s_rx_mgmt(type, frame, len, sender, rssi, channel, tsf) : -1;
}

static int rx_eapol_w(u8 *src, u8 *buf, u32 len)
{
	s_eapol_rx++;
	return s_rx_eapol(src, buf, len);
}

static int parse_w(const u8 *ie, size_t len, wifi_wpa_ie_t *data)
{
	int r = s_parse(ie, len, data);

	s_ie_calls++;
	if (r)
		s_ie_fails++;
	return r;
}

static int parse_scan_w(const u8 *ie, size_t len, wifi_wpa_ie_t *data)
{
	int r = s_parse_scan(ie, len, data);

	s_ie_calls++;
	if (r)
		s_ie_fails++;
	return r;
}

/* Called by esp_supplicant_init() in place of the library's registration. */
int s31s_register_wpa_cb(struct wpa_funcs *cb)
{
	s_connect = cb->wpa_sta_connect;
	s_rx_mgmt = cb->wpa_sta_rx_mgmt;
	s_rx_eapol = cb->wpa_sta_rx_eapol;
	s_parse = cb->wpa_parse_wpa_ie;
	s_parse_scan = cb->wpa_parse_wpa_ie_scan_only;
	cb->wpa_sta_connect = sta_connect_w;
	cb->wpa_sta_rx_mgmt = sta_rx_mgmt_w;
	cb->wpa_sta_rx_eapol = rx_eapol_w;
	cb->wpa_parse_wpa_ie = parse_w;
	cb->wpa_parse_wpa_ie_scan_only = parse_scan_w;
	return esp_wifi_register_wpa_cb_internal(cb);
}

/* Which management frames go to wpa_sta_rx_mgmt: the supplicant's, plus the scan's. */
static uint32_t s_supp_types, s_supp_subtypes;
static bool s_scan_frames;

/* Called by esp_supplicant_common_init() and _deinit() (esp_common.c). */
esp_err_t s31s_register_mgmt_frames(uint32_t type, uint32_t subtype)
{
	s_supp_types = type;
	s_supp_subtypes = subtype;
	return esp_wifi_register_mgmt_frame_internal(type | (s_scan_frames ? SCAN_TYPES : 0),
						     subtype);
}

int s31s_scan_frames(int on)
{
	s_scan_frames = on;
	return esp_wifi_register_mgmt_frame_internal(s_supp_types | (on ? SCAN_TYPES : 0),
						     s_supp_subtypes);
}

/* WPS is left out; the supplicant's disconnect callback asks for its hooks. */
struct wps_sm_funcs;
struct wps_sm_funcs *wps_get_wps_sm_cb(void)
{
	return NULL;
}

/* ----------------------------- the supplicant's calls into the library */

#define T_FRAMES	4
#define T_KEYS		4

static struct {
	bool on;
	int ntx, nkeys, ndone, ndeauth;
	struct {
		uint16_t len;
		uint8_t data[160];
	} tx[T_FRAMES];
	struct {
		int alg, idx, set_tx, flag;
		uint8_t len, key[32];
	} key[T_KEYS];
} s_t;

/*
 * An EAPOL-Key frame that found no transmit buffer.
 *
 * esp_wifi_internal_tx() answers ESP_ERR_NO_MEM (0x101) when all of the
 * library's transmit buffers hold frames. The supplicant treats a frame it
 * could not send as fatal and leaves the network (reason 1). Under ESP-IDF
 * lwIP's frames are dropped in that state, so the buffers are rarely all in
 * use for long; here the kernel's data thread waits and retries, an upload
 * keeps the buffers full, and the answer to the access point's hourly group
 * rekey then has none (seen twice on 2026-12-13, the second time with this
 * error code logged; the station was back after 5 to 12 s each time).
 *
 * The supplicant runs in the Wi-Fi task, which is also what frees the
 * buffers, so it cannot wait here. Instead the frame is kept, the supplicant
 * is told it was sent, and s31w_tx(), which the data thread calls for every
 * frame and again every few hundred microseconds while it waits for a
 * buffer, sends it before any data frame. A frame nobody fetched within
 * EAPOL_HELD_US is dropped (the access point repeats its message).
 */
#define EAPOL_HELD_MAX	256
#define EAPOL_HELD_US	1000000
static struct {
	uint16_t len;			/* 0: nothing held */
	uint8_t ifx;
	int64_t since;
	uint32_t tries;
	uint8_t data[EAPOL_HELD_MAX];
} s_held;
static uint32_t s_held_n, s_held_sent, s_held_dropped;

/* Called by s31w_tx() before each data frame; 0 when nothing is held any more. */
int s31s_eapol_flush(void)
{
	static uint8_t copy[EAPOL_HELD_MAX];
	uint16_t len;
	uint8_t ifx;
	int64_t since;
	int r;

	if (!s_held.len)
		return ESP_OK;
	s31k_crit_enter();
	len = s_held.len;
	ifx = s_held.ifx;
	since = s_held.since;
	memcpy(copy, s_held.data, len);
	s31k_crit_exit();
	if (!len)
		return ESP_OK;
	r = esp_wifi_internal_tx(ifx, copy, len);
	s31k_crit_enter();
	if (s_held.len && s_held.since == since) {	/* not replaced meanwhile */
		s_held.tries++;
		if (r == ESP_OK) {
			s_held.len = 0;
			s_held_sent++;
		} else if (s31k_time_us() - since > EAPOL_HELD_US) {
			s_held.len = 0;
			s_held_dropped++;
			len = 0;
		}
	}
	s31k_crit_exit();
	if (r == ESP_OK)
		slog("glue", "held EAPOL-Key frame sent after %u us (%u held, %u sent late, %u dropped)",
		     (unsigned)(s31k_time_us() - since), s_held_n, s_held_sent, s_held_dropped);
	else if (!len)
		slog("glue", "held EAPOL-Key frame dropped, last error 0x%x", r);
	return r;
}

int s31s_eapol_tx(wifi_interface_t ifx, void *buffer, uint16_t len)
{
	int r;

	if (s_t.on) {
		if (s_t.ntx < T_FRAMES && len <= sizeof(s_t.tx[0].data)) {
			s_t.tx[s_t.ntx].len = len;
			memcpy(s_t.tx[s_t.ntx].data, buffer, len);
		}
		s_t.ntx++;
		return ESP_OK;
	}
	s_eapol_tx++;
	/* An older held frame is superseded by this one. */
	s31k_crit_enter();
	s_held.len = 0;
	s31k_crit_exit();
	r = esp_wifi_internal_tx(ifx, buffer, len);
	if (r == ESP_ERR_NO_MEM && len && len <= EAPOL_HELD_MAX) {
		s31k_crit_enter();
		memcpy(s_held.data, buffer, len);
		s_held.ifx = ifx;
		s_held.since = s31k_time_us();
		s_held.tries = 0;
		s_held.len = len;
		s_held_n++;
		s31k_crit_exit();
		slog("glue", "EAPOL-Key frame of %u bytes found no transmit buffer, held for the data thread", len);
		return ESP_OK;
	}
	if (r != ESP_OK)
		slog("glue", "EAPOL-Key frame of %u bytes not sent: %d (0x%x)", len, r, r);
	return r;
}

int s31s_set_sta_key(int alg, u8 *addr, int key_idx, int set_tx, u8 *seq, size_t seq_len,
		     u8 *key, size_t key_len, enum key_flag key_flag)
{
	if (s_t.on) {
		if (s_t.nkeys < T_KEYS && key_len <= sizeof(s_t.key[0].key)) {
			s_t.key[s_t.nkeys].alg = alg;
			s_t.key[s_t.nkeys].idx = key_idx;
			s_t.key[s_t.nkeys].set_tx = set_tx;
			s_t.key[s_t.nkeys].flag = key_flag;
			s_t.key[s_t.nkeys].len = key_len;
			memcpy(s_t.key[s_t.nkeys].key, key, key_len);
		}
		s_t.nkeys++;
		return 0;
	}
	s_keys++;
	return esp_wifi_set_sta_key_internal(alg, addr, key_idx, set_tx, seq, seq_len, key,
					     key_len, key_flag);
}

int s31s_get_sta_key(uint8_t *ifx, int *alg, u8 *addr, int *key_idx, u8 *key, size_t key_len,
		     enum key_flag key_flag)
{
	if (s_t.on)
		return -1;	/* the test's station has no key installed in the library */
	return esp_wifi_get_sta_key_internal(ifx, alg, addr, key_idx, key, key_len, key_flag);
}

bool s31s_auth_done(void)
{
	if (s_t.on) {
		s_t.ndone++;
		return true;
	}
	s_done++;
	return esp_wifi_auth_done_internal();
}

void s31s_deauthenticate(u8 reason)
{
	if (s_t.on) {
		s_t.ndeauth++;
		return;
	}
	s_deauth++;
	s_held.len = 0;
	slog("glue", "supplicant deauthenticates, reason %u", reason);
	esp_wifi_deauthenticate_internal(reason);
}

/* ------------------------------------------------------------ self-test */

static int s_checks, s_fails;

static void check(bool ok, const char *what)
{
	s_checks++;
	if (!ok)
		s_fails++;
	slog("selftest", "%s: %s", ok ? "ok  " : "FAIL", what);
}

static void hexline(const char *what, const uint8_t *d, size_t len)
{
	static const char hex[] = "0123456789abcdef";
	char line[2 * 32 + 1];
	size_t off, i, n;

	for (off = 0; off < len; off += 32) {
		n = len - off > 32 ? 32 : len - off;
		for (i = 0; i < n; i++) {
			line[2 * i] = hex[d[off + i] >> 4];
			line[2 * i + 1] = hex[d[off + i] & 15];
		}
		line[2 * n] = 0;
		slog("selftest", "  %s %03u: %s", what, (unsigned)off, line);
	}
}

/* The frame the supplicant just sent: must be there, alone, and equal to want. */
static void check_tx(const char *what, int n_before, const uint8_t *want, size_t len)
{
	bool ok = s_t.ntx == n_before + 1 && n_before < T_FRAMES &&
		  s_t.tx[n_before].len == len && !memcmp(s_t.tx[n_before].data, want, len);

	check(ok, what);
	if (s_t.ntx > n_before && n_before < T_FRAMES)
		hexline("sent", s_t.tx[n_before].data, s_t.tx[n_before].len);
	if (!ok)
		hexline("want", want, len);
}

static void check_key(const char *what, int i, int alg, int idx, const uint8_t *key, size_t len)
{
	check(i < s_t.nkeys && i < T_KEYS && s_t.key[i].alg == alg && s_t.key[i].idx == idx &&
	      s_t.key[i].len == len && !memcmp(s_t.key[i].key, key, len), what);
}

static int rx(const uint8_t *frame, size_t len)
{
	static uint8_t buf[256];	/* the supplicant decrypts the key data in place */
	static uint8_t src[ETH_ALEN];

	memcpy(buf, frame, len);
	memcpy(src, s31v_hs_aa, ETH_ALEN);
	return wpa_sm_rx_eapol(src, buf, len);
}

static void test_crypto(uint32_t *pbkdf2_us)
{
	const wpa_crypto_funcs_t *cf = &g_wifi_default_wpa_crypto_funcs;
	uint8_t out[64], mic[20];
	struct wpa_ptk ptk;
	char what[96];
	int64_t t0, t1;
	unsigned int i;
	int r;

	for (i = 0; i < ARRAY_SIZE(s31v_pbkdf2); i++) {
		const struct s31v_pbkdf2 *v = &s31v_pbkdf2[i];

		memset(out, 0, sizeof(out));
		t0 = s31k_time_us();
		r = pbkdf2_sha1(v->pass, (const u8 *)v->salt, strlen(v->salt), v->iterations,
				out, v->len);
		t1 = s31k_time_us();
		snprintf(what, sizeof(what), "pbkdf2_sha1 %s, %u iterations, %u bytes, %u ms",
			 v->name, v->iterations, v->len, (unsigned)((t1 - t0) / 1000));
		check(!r && !memcmp(out, v->out, v->len), what);
		if (i == 0)
			*pbkdf2_us = (uint32_t)(t1 - t0);
	}
	/* The same function as the Wi-Fi library reaches it, through its crypto table. */
	memset(out, 0, sizeof(out));
	r = cf->pbkdf2_sha1(s31v_pbkdf2[0].pass, s31v_pbkdf2[0].salt, strlen(s31v_pbkdf2[0].salt),
			    4096, out, 32);
	check(!r && !memcmp(out, s31v_pbkdf2[0].out, 32),
	      "pbkdf2_sha1 through the library's crypto table");
	/* A PSK given as 64 hex digits (what cfg80211's PMK attribute becomes). */
	memset(out, 0, sizeof(out));
	r = hexstr2bin("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", out, 32);
	check(!r && !memcmp(out, s31v_pbkdf2[0].out, 32), "hexstr2bin of a 64 digit PSK");

	for (i = 0; i < ARRAY_SIZE(s31v_prf); i++) {
		const struct s31v_prf *v = &s31v_prf[i];

		memset(out, 0, sizeof(out));
		r = sha1_prf((const u8 *)v->key, strlen(v->key), v->label, (const u8 *)v->data,
			     strlen(v->data), out, 64);
		snprintf(what, sizeof(what), "sha1_prf %s, 64 bytes", v->name);
		check(!r && !memcmp(out, v->out, 64), what);
	}

	r = hmac_sha1((const u8 *)S31V_HMAC_KEY, strlen(S31V_HMAC_KEY), (const u8 *)S31V_HMAC_DATA,
		      strlen(S31V_HMAC_DATA), mic);
	check(!r && !memcmp(mic, s31v_hmac_sha1, 20), "hmac_sha1 RFC 2202 case 2");
	r = hmac_md5((const u8 *)S31V_HMAC_KEY, strlen(S31V_HMAC_KEY), (const u8 *)S31V_HMAC_DATA,
		     strlen(S31V_HMAC_DATA), mic);
	check(!r && !memcmp(mic, s31v_hmac_md5, 16), "hmac_md5 RFC 2202 case 2");

	/* The EAPOL-Key MIC function, per key descriptor version. */
	r = wpa_eapol_key_mic((const u8 *)S31V_HMAC_KEY, strlen(S31V_HMAC_KEY), WPA_KEY_MGMT_PSK,
			      WPA_KEY_INFO_TYPE_HMAC_SHA1_AES, (const u8 *)S31V_HMAC_DATA,
			      strlen(S31V_HMAC_DATA), mic);
	check(!r && !memcmp(mic, s31v_hmac_sha1, 16),
	      "wpa_eapol_key_mic version 2 (HMAC-SHA1-128), RFC 2202 case 2");
	r = wpa_eapol_key_mic((const u8 *)S31V_HMAC_KEY, strlen(S31V_HMAC_KEY), WPA_KEY_MGMT_PSK,
			      WPA_KEY_INFO_TYPE_HMAC_MD5_RC4, (const u8 *)S31V_HMAC_DATA,
			      strlen(S31V_HMAC_DATA), mic);
	check(!r && !memcmp(mic, s31v_hmac_md5, 16),
	      "wpa_eapol_key_mic version 1 (HMAC-MD5), RFC 2202 case 2");
	r = wpa_eapol_key_mic(s31v_cmac_key, 16, WPA_KEY_MGMT_PSK_SHA256,
			      WPA_KEY_INFO_TYPE_AES_128_CMAC, s31v_cmac_data, 16, mic);
	check(!r && !memcmp(mic, s31v_cmac_out, 16),
	      "wpa_eapol_key_mic version 3 (AES-128-CMAC), RFC 4493 example 2");

	memset(out, 0, sizeof(out));
	r = aes_unwrap(s31v_kw_kek, 16, 2, s31v_kw_wrapped, out);
	check(!r && !memcmp(out, s31v_kw_plain, 16), "aes_unwrap RFC 3394 4.1");
	memset(out, 0, sizeof(out));
	r = aes_wrap(s31v_kw_kek, 16, 2, s31v_kw_plain, out);
	check(!r && !memcmp(out, s31v_kw_wrapped, 24), "aes_wrap RFC 3394 4.1");
	memcpy(out, s31v_kw_wrapped, 24);
	out[23] ^= 1;
	r = aes_unwrap(s31v_kw_kek, 16, 2, out, out + 32);
	check(r != 0, "aes_unwrap rejects a damaged key block");
	r = cf->aes_unwrap(s31v_kw_kek, 16, 2, s31v_kw_wrapped, out);
	check(!r && !memcmp(out, s31v_kw_plain, 16),
	      "aes_unwrap through the library's crypto table");

	memset(&ptk, 0, sizeof(ptk));
	r = wpa_pmk_to_ptk(s31v_hs_pmk, 32, "Pairwise key expansion", s31v_hs_spa, s31v_hs_aa,
			   s31v_hs_snonce, s31v_hs_anonce, &ptk, WPA_KEY_MGMT_PSK,
			   WPA_CIPHER_CCMP);
	check(!r && ptk.kck_len == 16 && ptk.kek_len == 16 && ptk.tk_len == 16 &&
	      !memcmp(ptk.kck, s31v_hs_kck, 16) && !memcmp(ptk.kek, s31v_hs_kek, 16) &&
	      !memcmp(ptk.tk, s31v_hs_tk, 16),
	      "wpa_pmk_to_ptk: KCK, KEK and TK of the handshake vector");
	memset(&ptk, 0, sizeof(ptk));
}

/*
 * A WPA2-PSK handshake through the supplicant's state machine, the way the
 * library drives it: wpa_sm_rx_eapol() for every EAPOL-Key frame from the
 * access point, eapol_txcb() when message 4/4 has gone out. The state the
 * library sets up before (wpa_sta_connect: profile, ciphers, addresses, the
 * access point's RSN element, own RSN element, PMK from the passphrase) is
 * set up here by hand, with the supplicant's own functions where they do not
 * need the library. The SNonce is fixed instead of random so that the
 * answers are known in advance.
 */
static void test_handshake(void)
{
	static struct wpa_sm saved;
	static uint8_t own_ie[64];
	struct wpa_sm *sm = &gWpaSm;
	uint8_t pmk[32];
	int r, n;

	memcpy(&saved, sm, sizeof(saved));
	memset(sm, 0, sizeof(*sm));
	memset(&s_t, 0, sizeof(s_t));
	s_t.on = true;

	sm->eapol_version = DEFAULT_EAPOL_VERSION;
	wpa_set_profile(WPA_PROTO_RSN, WPA2_AUTH_PSK);
	sm->pairwise_cipher = WPA_CIPHER_CCMP;
	sm->group_cipher = WPA_CIPHER_CCMP;
	sm->mgmt_group_cipher = WPA_CIPHER_NONE;
	memcpy(sm->own_addr, s31v_hs_spa, ETH_ALEN);
	memcpy(sm->bssid, s31v_hs_aa, ETH_ALEN);
	/* The access point of the test announces a complete RSN element; the
	 * library tells the supplicant so (wpa_set_bss), and only then does the
	 * station send a complete one itself. */
	sm->ap_notify_completed_rsne = true;
	memcpy(sm->snonce, s31v_hs_snonce, WPA_NONCE_LEN);
	sm->renew_snonce = 0;
	r = wpa_gen_wpa_ie(sm, own_ie, sizeof(own_ie));
	check(r > 0, "handshake: own RSN element generated");
	sm->assoc_wpa_ie = own_ie;
	sm->assoc_wpa_ie_len = r > 0 ? r : 0;
	r = wpa_sm_set_ap_rsn_ie(sm, s31v_hs_ap_rsn_ie, sizeof(s31v_hs_ap_rsn_ie));
	check(!r, "handshake: access point RSN element set");
	r = pbkdf2_sha1(S31V_HS_PASS, (const u8 *)S31V_HS_SSID, strlen(S31V_HS_SSID), 4096, pmk, 32);
	check(!r && !memcmp(pmk, s31v_hs_pmk, 32), "handshake: PMK from the passphrase");
	memcpy(sm->pmk, pmk, 32);	/* as wpa_set_passphrase() does */
	sm->pmk_len = 32;
	memset(pmk, 0, sizeof(pmk));
	wpa_sm_set_state(WPA_ASSOCIATED);

	/* 1/4 in, 2/4 out. */
	n = s_t.ntx;
	r = rx(s31v_hs_m1, sizeof(s31v_hs_m1));
	check(r == 1 && sm->wpa_state == WPA_FIRST_HALF_4WAY_HANDSHAKE,
	      "handshake: message 1/4 accepted");
	check_tx("handshake: message 2/4 is the expected frame (SNonce, RSN element, MIC)", n,
		 s31v_hs_m2, sizeof(s31v_hs_m2));
	check(sm->tptk_set && !memcmp(sm->tptk.kck, s31v_hs_kck, 16) &&
	      !memcmp(sm->tptk.kek, s31v_hs_kek, 16) && !memcmp(sm->tptk.tk, s31v_hs_tk, 16),
	      "handshake: PTK derived (KCK, KEK, TK as computed on the host)");

	/* 3/4 with a damaged MIC, and from an access point with another passphrase. */
	n = s_t.ntx;
	r = rx(s31v_hs_m3_badmic, sizeof(s31v_hs_m3_badmic));
	check(r != 1 && s_t.ntx == n && !s_t.nkeys && !s_t.ndone,
	      "handshake: message 3/4 with one MIC bit flipped is dropped, nothing sent or installed");
	r = rx(s31v_hs_m3_wrongkey, sizeof(s31v_hs_m3_wrongkey));
	check(r != 1 && s_t.ntx == n && !s_t.nkeys && !s_t.ndone,
	      "handshake: message 3/4 made with another passphrase is dropped, nothing sent or installed");

	/* 3/4 in, 4/4 out; keys only after the transmit callback. */
	r = rx(s31v_hs_m3, sizeof(s31v_hs_m3));
	check(r == 1 && sm->wpa_state == WPA_LAST_HALF_4WAY_HANDSHAKE,
	      "handshake: message 3/4 accepted (MIC verified, key data unwrapped, RSN element matches)");
	check_tx("handshake: message 4/4 is the expected frame", n, s31v_hs_m4, sizeof(s31v_hs_m4));
	check(!s_t.nkeys && !s_t.ndone, "handshake: no key installed before 4/4 is on the air");
	if (s_t.ntx == n + 1)
		eapol_txcb(s_t.tx[n].data + 14, s_t.tx[n].len - 14, false);
	check(s_t.nkeys == 2, "handshake: two keys installed after the transmit callback");
	check_key("handshake: pairwise key is the TK, CCMP, index 0", 0, WIFI_WPA_ALG_CCMP, 0,
		  s31v_hs_tk, 16);
	check_key("handshake: group key is the GTK of message 3/4, CCMP, index 1", 1,
		  WIFI_WPA_ALG_CCMP, 1, s31v_hs_gtk1, 16);
	check(s_t.ndone == 1 && sm->wpa_state == WPA_COMPLETED,
	      "handshake: completed, the library is told once (esp_wifi_auth_done_internal)");

	/* The same 3/4 again: replay counter not increased. */
	n = s_t.ntx;
	r = rx(s31v_hs_m3, sizeof(s31v_hs_m3));
	check(r != 1 && s_t.ntx == n && s_t.nkeys == 2,
	      "handshake: replayed message 3/4 is dropped, no key reinstalled");

	/* Group key handshake: new GTK. */
	r = rx(s31v_hs_g1, sizeof(s31v_hs_g1));
	check(r == 1, "group rekey: message 1/2 accepted");
	check_tx("group rekey: message 2/2 is the expected frame", n, s31v_hs_g2,
		 sizeof(s31v_hs_g2));
	check(s_t.nkeys == 3, "group rekey: one more key installed");
	check_key("group rekey: new group key, CCMP, index 2", 2, WIFI_WPA_ALG_CCMP, 2,
		  s31v_hs_gtk2, 16);
	check(sm->wpa_state == WPA_COMPLETED, "group rekey: state back to completed");
	n = s_t.ntx;
	r = rx(s31v_hs_g1, sizeof(s31v_hs_g1));
	check(r != 1 && s_t.ntx == n && s_t.nkeys == 3,
	      "group rekey: replayed message 1/2 is dropped");
	check(!s_t.ndeauth, "handshake: the supplicant never asked for a deauthentication");

	/* Give the supplicant its state back; nothing of the test stays behind. */
	os_free(sm->ap_rsn_ie);
	os_free(sm->ap_rsnxe);
	os_free(sm->assoc_rsnxe);
	memcpy(sm, &saved, sizeof(saved));
	memset(&saved, 0, sizeof(saved));
	memset(&s_t, 0, sizeof(s_t));
}

/*
 * Run from the kernel ("wpa selftest" in /proc/s31radio) while no connection
 * attempt runs. out[0]: checks, out[1]: failures, out[2]: microseconds one
 * PMK derivation took (4096 iterations, 32 bytes).
 */
int s31w_selftest(uint32_t *out)
{
	uint32_t us = 0;

	s_checks = s_fails = 0;
	test_crypto(&us);
	test_handshake();
	out[0] = s_checks;
	out[1] = s_fails;
	out[2] = us;
	slog("selftest", "%d checks, %d failed; one PMK derivation %u ms", s_checks, s_fails,
	     (unsigned)(us / 1000));
	return s_fails;
}
