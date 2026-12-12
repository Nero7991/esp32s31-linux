# Radio stage 5 preparation: WPA2-PSK, built and tested without joining a network (2026-12-12)

## The question

"Stage 5 preparation: WPA2-PSK, built and tested as far as possible WITHOUT joining any network.
Option A of the design note: ESP-IDF's own supplicant compiled into the payload, the passphrase
or PSK delivered through cfg80211 connect. (1) The minimum set of supplicant sources for a
WPA2-PSK station, crypto from the supplicant's own C files or the kernel, not mbedTLS; WPA3,
enterprise, WPS and AP mode left out; the real wpa hooks instead of the stage 4 placeholders,
with the join lock still effective. (2) Kernel: cipher suites and AKM on the wiphy, a connect
with WPA2-PSK accepted, the key through NL80211_ATTR_PMK (4-way handshake offload) and through a
local test path; a passphrase never in dmesg or a log; rekey and disconnect handling designed.
(3) Test what needs no network: PMK derivation against the published vectors on the board, PTK,
MIC and key unwrap against a published or self-constructed handshake fed through the supplicant
code, 20 connects with a PSK to a name that does not exist without a leak or a WARN, and the
open connect path, the Wi-Fi scan and the BLE scan still working in the same boot. (4) Sizes and
RAM. (5) The real-join procedure for an open and for a WPA2-PSK network."

Rule for this work: never associate with or authenticate to any network. The only name given to
the library is `s31-no-such-network`, which does not exist. The join lock stays locked.

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: Linux 6.18 fork, local branch
`esp32s31-zero/radio-wip` at `37f9ba021` (one commit on top of stage 6b's `3c5fe7da4`), XIP
kernel `#24 SMP Sat Dec 12 03:17:48 MST 2026`, Buildroot output `src/out-radio`, `iw` 6.9,
busybox 1.37.0. Libraries and ESP-IDF as before (ESP-IDF `2ef4b3a9`, esp32-wifi-lib `b24ed8ad`).
SPL, U-Boot and OpenSBI on the board unchanged.

## The answer

Built, and working as far as it can be shown without an access point:

```
~ # echo "wpa selftest" > /proc/s31radio
[   17.489082] s31radio: wpa: selftest: 44 checks, 0 failed, PMK derivation 445 ms
~ # echo "cfg psk password" > /proc/s31radio      # the published test passphrase; a real one goes through s31psk
~ # iw dev wlan0 connect s31-no-such-network; echo rc=$?
rc=0
[   59.081124] s31radio: cfg80211: key for the next connect: set (passphrase)
[   59.282465] s31radio: glue: esp_wifi_connect 0 (0x0), WPA2-PSK (passphrase), join not allowed
[   59.285009] s31radio: cfg80211: connect: started, ssid_len 19, bssid any, channel hint 0, security WPA2-PSK, join locked
[   61.736472] s31radio: cfg80211: connect failed after 2469 ms: reason 201 (NO_AP_FOUND), reported to cfg80211 as connect timeout, NL80211_TIMEOUT_SCAN; 0 frames heard; wpa_sta_connect hook calls 0, refused 0
(iw event -t)   wlan0 (phy #0): timed out
```

- **The supplicant.** 33 source files of ESP-IDF's `components/wpa_supplicant` are compiled
  into the payload unmodified, with its own C crypto. `esp_supplicant_init()` registers the real
  callback table; the stage 4 placeholder table and the failing crypto table are gone. Payload
  text +50924 bytes, xipImage +57344 bytes (74.6 % of the 7 MiB slot). No mbedTLS, no new kernel
  import, no kernel crypto.
- **Test vectors, on the board.** 44 of 44 checks pass, before Wi-Fi is initialised, with it
  started, and after 65 connects in the same boot. They cover PBKDF2 (the three IEEE 802.11i
  passphrase vectors, among them "password" with SSID "IEEE", and four RFC 6070 vectors), the
  SHA1 PRF (IEEE 802.11i H.6.3), HMAC-SHA1 and HMAC-MD5 (RFC 2202), the EAPOL-Key MIC function in
  its three versions, AES key wrap and unwrap (RFC 3394), and a complete WPA2-PSK handshake run
  through the supplicant's state machine: message 1/4 in, 2/4 out, 3/4 in, 4/4 out, both keys
  installed, a group rekey, and four messages that must be dropped (damaged MIC, wrong
  passphrase, two replays). The access point's messages and the expected answers were computed
  on the host by code that shares nothing with the supplicant; the three frames the supplicant
  sent are byte for byte the expected ones. One PMK derivation takes 438 to 450 ms.
- **The key through cfg80211.** The wiphy announces TKIP, CCMP, BIP-CMAC and
  `4WAY_HANDSHAKE_STA_PSK`. A connect request with `NL80211_ATTR_PMK` is accepted and the PSK
  reaches the library (tested with a small nl80211 tool of our own, `s31nlconn`; `wpa_supplicant`
  is not in the image). For `iw`, which cannot carry a WPA key, `cfg psk` in `/proc/s31radio`
  (or the `s31psk` prompt) sets a passphrase or a 64 digit PSK for the next connect.
- **Connects with a key, no network.** Final image, one boot: 34 connects with a key (13
  passphrase, 10 PSK from `cfg psk`, 11 PSK in the nl80211 request) and 31 without; every
  attempt that ran to its end (58) ended with reason 201 after 2468 to 2484 ms and `timed out`
  in `iw event`; 7 were cancelled on purpose. SRAM pool 68624 bytes at every snapshot with the
  interface up, 66576 after the last down, kmalloc fallback 0, 0 lines with WARN, BUG, Oops,
  Call Trace or a payload abort. Another 38 connects with a key on the two earlier builds of
  the day, same result.
- **No key in a log.** `dmesg | grep -c "password\|f42c6fc5\|sixty"` is 0 after every run, `ps`
  never shows the key, the host's console log notes `sent a secret line (not logged)`. The
  supplicant's own debug output, which dumps keys, is compiled out.
- **Still working in the same boot:** the open connect path (stage 4's `s31conn 10 5`: 28
  connects, 15 scans with 13 to 15 BSS, 5 down/up cycles), `iw scan`, and a passive BLE scan
  (122 reports per second, 64 advertisers).
- **Not shown, because it needs an access point:** everything from "access point found"
  onwards. `wpa_sta_connect` was never called by the library (0 calls), so no PMK was derived
  from a station profile, no EAPOL frame came from or went to the library, no key was installed
  in it. The list is in "What remains untested"; the procedure for the real test is below it.

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local, not pushed):

| Commit | Content |
|---|---|
| `37f9ba021` | `esp32s31-radio-cfg80211.c`: cipher suites, AKM suite and extended features on the wiphy; `.connect` for WPA and WPA2 with a pre-shared key; the key from the request or from `cfg psk`; `cfg80211_port_authorized()`; counters. `esp32s31-radio.c`: `cfg psk`, `wpa selftest`. `esp32s31-radio.h`: connect request layout, `s31w_selftest`. `Kconfig` text |

Main repository, uncommitted:

- `tools/radio-payload/supp-sources.txt` (new): the supplicant sources and their redirects.
- `tools/radio-payload/glue/supp-config/sdkconfig.h` (new): the configuration the supplicant
  sources see.
- `tools/radio-payload/glue/supp/s31_supp.c` (new): join lock, frame hook, pass-through of the
  supplicant's library calls, self-test. `glue/supp/s31_supp_vectors.h` (new, generated).
- `tools/radio-payload/gen-supp-vectors.py` (new): generates the vectors (needs Python's
  `cryptography` package for AES key wrap and CMAC).
- `tools/radio-payload/build.sh`, `idf-sources.txt`, `exports.txt` (`s31w_selftest`),
  `glue/s31_glue.c`, `glue/s31_stubs.c`.
- `tools/wifi/s31nlconn.c` (new), compiled into the rootfs by `board/radio/post-build.sh`.
- `board/radio/rootfs_overlay/usr/bin/s31psk`, `s31wpatest` (new).
- `scripts/console-run.py`: the `secret:` step.
- This file, `docs/radio/stage4-prep-connect-path.md` (pointer to the new procedure),
  `docs/radio/README.md`, `CLAUDE.md`, `docs/logs/2026-12-12_hw-radio-stage5-prep-wpa2.txt`.

No kernel configuration change, no new Buildroot package. The rootfs already had busybox
`udhcpc` and Buildroot's `/usr/share/udhcpc/default.script` (address, default route,
`/etc/resolv.conf` on tmpfs); nothing had to be added. The script was run by hand with made-up
values (192.0.2.2/24, router 192.0.2.1): address, route and resolver entry appear with `bound`
and are gone after `deconfig`.

Build and run:

```
tools/radio-payload/gen-supp-vectors.py            # only when the vectors change
tools/radio-payload/build.sh
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
tools/radio-payload/flash-radio.sh <port>
# on the board
echo "wpa selftest" > /proc/s31radio               # result line in dmesg; details: dmesg | grep selftest
ip link set wlan0 up
s31wpatest 21                                      # 21 connects with a key, never joins
```

### The supplicant in the payload

Compiled from the ESP-IDF checkout, unmodified, with the include paths of the reference build's
`rsn_supp/wpa.c` (`supp-sources.txt`):

| Part | Files |
|---|---|
| ESP-IDF side | `esp_supplicant/src/esp_wpa_main.c`, `esp_wpas_glue.c`, `esp_common.c` |
| State machine | `src/rsn_supp/wpa.c`, `wpa_ie.c`, `pmksa_cache.c`, `src/common/wpa_common.c` |
| Utilities, OS port | `src/utils/common.c`, `wpabuf.c`, `wpa_debug.c`, `port/os_xtensa.c`, `port/eloop.c` |
| Crypto table for the library | `src/crypto/crypto_ops.c` |
| Hashes | `sha1-internal.c`, `sha1.c`, `sha1-prf.c`, `sha1-pbkdf2.c`, `md5-internal.c`, `md5.c`, `sha256-internal.c`, `sha256.c`, `sha256-prf.c` |
| Ciphers | `aes-internal.c`, `aes-internal-enc.c`, `aes-internal-dec.c`, `aes-cbc.c`, `aes-wrap.c`, `aes-unwrap.c`, `aes-omac1.c`, `aes-ccm.c`, `aes-gcm.c`, `ccmp.c`, `rc4.c` |

The crypto is the supplicant's own C code (hostap's `*-internal.c`), the choice the design note
called (2). The kernel's library routines were not needed; mbedTLS is not linked.

What is needed for plain WPA2-PSK with CCMP: the first four rows, `sha1*`, `aes-internal*`,
`aes-unwrap.c`. The rest is there because something in those rows refers to it: MD5 and RC4 for
the WPA version 1 key descriptor (so TKIP networks come for free, untested), SHA-256, AES-CMAC,
CCMP and GCM because `crypto_ops.c`, the table the library gets for protected management
frames, lists them, and `wpa_common.c` for PSK-SHA256.

What leaving the other features out required:

| Left out | How |
|---|---|
| Soft AP side (hostapd) | `CONFIG_ESP_WIFI_SOFTAP_SUPPORT`, `_SOFTAP_SAE_SUPPORT`, `_ENABLE_WPA3_OWE_SOFTAP` undefined in `supp-config/sdkconfig.h` (found before the real file through `-iquote`); `-UCONFIG_SAE -UCONFIG_OWE_SOFTAP` |
| WPA3 (SAE, SAE-PK, H2E, OWE, compatibility mode) | `CONFIG_ESP_WIFI_ENABLE_WPA3_SAE`, `_SAE_H2E`, `_SAE_PK`, `_ENABLE_WPA3_OWE_STA`, `_WPA3_COMPATIBLE_SUPPORT` undefined; `-UCONFIG_WPA3_SAE -UCONFIG_SAE_H2E -UCONFIG_SAE_PK -UCONFIG_OWE_STA -UCONFIG_WPA3_COMPAT -UCONFIG_ECC` |
| Enterprise (EAP, TLS) | `CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT`, `_MBEDTLS_TLS_CLIENT` undefined; `-UEAP_PEER_METHOD -UEAP_GTC -UEAP_MSCHAPv2 -UEAP_PEAP -UEAP_TLS -UEAP_TTLS -UUSE_WPA2_TASK` |
| WPS | `-UCONFIG_WPS`, and one stub: `wps_get_wps_sm_cb()` returning NULL (the supplicant's disconnect callback asks for it unconditionally) |
| mbedTLS crypto | `CONFIG_ESP_WIFI_MBEDTLS_CRYPTO` undefined; `-UCONFIG_CRYPTO_MBEDTLS -UCONFIG_FAST_PSK -DCONFIG_CRYPTO_INTERNAL` |
| GMAC management frame ciphers | `CONFIG_ESP_WIFI_GMAC_SUPPORT` undefined; `-UCONFIG_GMAC` |
| The Wi-Fi library's view of all this | `s31w_init()` clears the feature bits WPA3-SAE, GMAC, enterprise, OWE soft AP and OWE station in `wifi_init_config_t.feature_caps` (they came from the reference build's sdkconfig through `WIFI_INIT_CONFIG_DEFAULT`); what is left is `0x100` |
| Key dumps | `-UDEBUG_PRINT`, and `s31_supp.c` refuses to compile with it defined: every `wpa_printf` and `wpa_hexdump_key` of the supplicant is compiled out |

One thing could not be left out: `IEEE8021X_EAPOL` stays defined. Without it
`rsn_supp/pmksa_cache.h` defines a non-inline function in the header and the link fails with
multiple definitions, so the PMKSA cache code (1950 bytes) is in.

New in the glue for the supplicant's OS port: `esp_fill_random` (on `s31k_get_random`, the
source of the SNonce), `gettimeofday`, `sleep`, `usleep`, `vTaskDelay`. The failing
`hexstr2bin` stub is gone; the supplicant's own is used. `imports.txt` is unchanged.

**Redirected calls.** Seven calls of the supplicant into the library are renamed at compile time
(`-Dname=s31s_name`) and land in `s31_supp.c`, which passes them on:

| Call | Why |
|---|---|
| `esp_wifi_register_wpa_cb_internal` | the callback table gets wrappers before the library sees it: `wpa_sta_connect` (the join lock), `wpa_sta_rx_mgmt` (beacons and probe responses to the kernel, the rest to the supplicant), `wpa_sta_rx_eapol` and the two element parsers (counters) |
| `esp_wifi_register_mgmt_frame_internal` (in `esp_common.c`) | the supplicant registers for association responses and authentication frames; a scan registers for beacons and probe responses. The glue keeps both sets and registers their union, where stage 4 would have replaced one by the other |
| `esp_wifi_internal_tx` (in `esp_wpas_glue.c`), `esp_wifi_set_sta_key_internal`, `esp_wifi_get_sta_key_internal`, `esp_wifi_auth_done_internal`, `esp_wifi_deauthenticate_internal` | counted; during the self-test captured instead of passed on, so that a handshake can run without the radio |

**Join lock.** As in stage 4 it has two halves, and the second one now sits in front of the real
supplicant: `.connect` in the driver only accepts names starting with `s31-no-such` (-EPERM
otherwise), and `sta_connect_w()` in `s31_supp.c` returns -1 without calling ESP-IDF's
`wpa_sta_connect()` unless the kernel allowed joining for this attempt. A refusal there means
that no PMK is derived, no association request element is set and
`esp_wifi_sta_connect_internal()` is not called, so no authentication frame is sent.
`echo "cfg join 1" > /proc/s31radio` unlocks both until the next boot. Seen refusing: the driver
half (V11 below). The payload half still cannot fire without an access point that exists.

### The key: cfg80211 to ESP-IDF

| Source | What happens |
|---|---|
| `NL80211_ATTR_PMK` in the connect request (`sme->crypto.psk`, 32 bytes) | accepted because the wiphy has `NL80211_EXT_FEATURE_4WAY_HANDSHAKE_STA_PSK`; converted to 64 hex digits; this is the path `wpa_supplicant -D nl80211` takes with such a driver |
| `echo "cfg psk <key>" > /proc/s31radio`, or the `s31psk` prompt | 8 to 63 printable ASCII characters (a passphrase, spaces allowed) or 64 hex digits (the PSK); kept in the driver for the next connect request that is accepted, then wiped; `cfg psk` alone or `s31psk -c` forgets it, and so does `ip link set wlan0 down` |
| then | `wifi_config_t.sta.password` = the key, `threshold.authmode = WIFI_AUTH_WPA2_PSK` (`WIFI_AUTH_WPA_PSK` if the request allows WPA version 1), `pmf_cfg.capable = true` (ESP-IDF's default: protected management frames if the access point offers them), `pmf_cfg.required` from `NL80211_MFP_REQUIRED`, `esp_wifi_set_config`, `esp_wifi_connect` |
| later, inside the payload | when the library has found the access point: `wpa_sta_connect` -> `wpa_set_bss` -> `wpa_set_passphrase`: PBKDF2 for a passphrase (0.45 s), `hexstr2bin` for 64 digits |

What `.connect` accepts and refuses:

| Request | Result | Seen |
|---|---|---|
| no security attributes, no `cfg psk` key | open profile, as stage 4 | V1 |
| no security attributes (`iw connect`), `cfg psk` key set | WPA2-PSK with that key | V2, V3, V9, V13, V15 |
| WPA version 2, CCMP, AKM PSK, PMK attached | WPA2-PSK with the PSK | V4 |
| WPA version 1, TKIP, AKM PSK, PMK attached | threshold WPA-PSK | V6 |
| WPA attributes, no PMK, no `cfg psk` key | -EINVAL, logged | V5 |
| WEP key | -EINVAL from cfg80211 (WEP is not in the cipher list) | V10 |
| SAE password, an authentication type other than open or automatic, a cipher other than CCMP or TKIP, an AKM other than PSK or PSK-SHA256, WPA version 3 | -EOPNOTSUPP | not reachable with the tools in the image |
| any name not starting with `s31-no-such` while locked | -EPERM; a `cfg psk` key stays set | V11 |

The cipher and AKM suites of the request are only checked. The library picks pairwise cipher,
group cipher and key management from the access point's RSN element by itself, limited by the
threshold.

Where the key lives: in the kernel only between the request and the hand-over to the payload
(the command, the driver state and the `/proc` line buffer are wiped with `memzero_explicit` or
`kfree_sensitive`); in the payload in the library's station profile until the next
`esp_wifi_set_config` replaces it, and as PMK and PTK in the supplicant's state while a
connection lasts. A reboot clears all of it. There is no command yet that clears the profile
without a new connect.

Reporting: `WIFI_EVENT_STA_CONNECTED` leads to `cfg80211_connect_bss()` as in stage 4 and, when
the connection has a key, `cfg80211_port_authorized()` right after it, because in ESP-IDF the
event is posted when the handshake has finished. A failed handshake arrives as
`WIFI_EVENT_STA_DISCONNECTED` while connecting and is reported as
`cfg80211_connect_result(status 1)`; reasons 15 and 204 are the ones a wrong passphrase ends in.
Neither path has run.

### Rekey and disconnect handling (designed, not tested)

- **Group key rekey.** The access point sends group message 1/2; the library hands it to
  `wpa_sta_rx_eapol`; the supplicant verifies the MIC, unwraps the key, installs it with
  `esp_wifi_set_sta_key_internal()` and answers 2/2. Neither the driver nor cfg80211 takes part
  or needs to be told. The self-test runs exactly this against a prepared message (new key
  installed with index 2, replay dropped); the library side of it has not run.
- **Pairwise rekey.** A new 4-way handshake started by the access point takes the same path as
  the first one. The supplicant does not start one itself (`wpa_ptk_rekey` is 0).
- **Handshake failure while connecting.** `WIFI_EVENT_STA_DISCONNECTED`, reason 15, 204 or 202:
  `cfg80211_connect_result`, status 1; the log line names the reason and adds the supplicant's
  counters.
- **Failure while connected** (group key update timeout 16, Michael MIC failure 14, a
  deauthentication): `cfg80211_disconnected()` with the mapping of stage 4. Reasons below 200
  are passed on as "from the access point", although 14 to 17 can be the station's own verdict;
  left as it is until it has been observed.
- **Disconnect asked for.** `esp_wifi_disconnect()`; the library removes its keys; the
  supplicant's `wpa_sta_disconnected_cb` resets the replay counter and the state machine.
- **Interface down.** `esp_wifi_stop()` calls `wpa_sta_deinit` (PMKSA cache freed, transmit
  callback unregistered); the next up calls `wpa_sta_init` again. This part has run: 6 down/up
  cycles in the final boot, connects with a key before and after, SRAM pool unchanged.
- **TKIP countermeasures** use the supplicant's `eloop` timers (60 s). Compiled in, never run.
- **Roaming, PMKSA caching for PSK, station-initiated rekey:** not designed.

### Sizes

| | Before (stage 6b, build #21) | After (build #24) | Difference |
|---|---|---|---|
| xipImage | 5420812 | 5478156 | +57344, 74.6 % of the 7 MiB slot (1861876 bytes free) |
| vmlinux text | 4797450 | 4850894 | +53444 |
| vmlinux data | 383294 | 383162 | -132 |
| vmlinux bss | 193896 | 197928 | +4032 |
| rootfs.cramfs | 3059712 | 3063808 | +4096, 73.0 % of the 4 MiB window |
| payload text / data / bss | 816270 / 7328 / 18821 | 867194 / 7216 / 22853 | +50924 / -112 / +4032 |
| `esp32s31-radio-cfg80211.o` text | 18200 | 20454 | +2254 |

The 33 supplicant objects are 51028 bytes of text before the link discards unused functions;
`s31_supp.o` is 9459 bytes, most of it the self-test and its vectors. The largest: `wpa.c` 9067,
`sha1-internal.c` 5706, `wpa_common.c` 4973, `eloop.c` 3643, `aes-internal.c` 3224,
`md5-internal.c` 2786. The design note's estimate was 50 to 80 kB.

### Memory

- The kernel is XIP, so text costs no RAM. MemTotal went from 14144 to 14140 kB (the 4032 bytes
  of bss, mostly the supplicant's state machine, 1216 bytes, and the self-test's buffers, 2444).
- SRAM pool with `wlan0` up 68624 bytes, of which Bluetooth holds 36288 from boot: Wi-Fi 32336
  (stage 4: 32240, +96). After `wlan0` down 66576: Wi-Fi 30288
  (stage 4: 30240). Peak in the final boot 72480 of 131072. kmalloc fallback 0.
- Fresh boot, `free` as the first command, four boots of the stage 5 images: 2616, 2660, 2696
  and 2764 kB used, Slab 1448 to 1456 kB. No such figure was taken on build #21 before it was
  overwritten, so there is no same-day number to compare with; the differences between the four
  boots are larger than anything the supplicant could add.
- A connect with a key allocates what a connect without one does (one command, a 32 KiB stack
  while it runs), plus 300 bytes of `wifi_config_t` that are static in the payload.

## Procedure

1. Read ESP-IDF: `esp_wpa_main.c` (what `esp_supplicant_init` registers, what
   `wpa_sta_connect` does), `wpa.c` (where the PMK comes from, what the 4-way and group
   handshakes call in the library, when keys are installed), `esp_common.c` (management frame
   registration), the component's `CMakeLists.txt` (which define belongs to which feature).
2. Trial compile of a 32-file subset with the unwanted defines removed, then a trial link; the
   unresolved symbols name what is missing (8 on the first link: two AES-CBC functions, five
   libc and FreeRTOS calls, one WPS hook).
3. Put the join lock and the frame hook in front of the real table by redirecting the
   registration call, so that the ESP-IDF sources stay unmodified.
4. Self-test: generate the vectors on the host (`gen-supp-vectors.py` checks every published
   vector against Python's own implementations before it writes the header), redirect the five
   library calls of the handshake path, and drive the state machine the way the library does.
5. Kernel: declare the suites, accept the request, carry the key, wipe it.
6. On the board, console on for the first run of new payload code: self-test, then one variant
   at a time with `iw event -t` as the witness of what cfg80211 sent, then the stress scripts
   with memory snapshots, then the stage 4 and stage 6b tests as regression, then a reset and
   `free`.
7. After every run: search the kernel log and the process list for the test keys.

## Evidence

Complete captures of the final image and the one failing self-test of the first image:
`docs/logs/2026-12-12_hw-radio-stage5-prep-wpa2.txt` (raw: `out/stage5/`, not in git).

Self-test on the final image, before Wi-Fi was initialised (`echo "wpa selftest" >
/proc/s31radio`, 44 checks; the hex lines are the frames the supplicant sent, all made-up
data; 59 lines):

```
[   15.040974] s31radio: selftest: ok  : pbkdf2_sha1 IEEE 802.11i H.4.3 #1, 4096 iterations, 32 bytes, 445 ms
[   15.483580] s31radio: selftest: ok  : pbkdf2_sha1 IEEE 802.11i H.4.3 #2, 4096 iterations, 32 bytes, 442 ms
[   15.926069] s31radio: selftest: ok  : pbkdf2_sha1 IEEE 802.11i H.4.3 #3, 4096 iterations, 32 bytes, 442 ms
[   15.926563] s31radio: selftest: ok  : pbkdf2_sha1 RFC 6070 #1, 1 iterations, 20 bytes, 0 ms
[   15.927401] s31radio: selftest: ok  : pbkdf2_sha1 RFC 6070 #2, 2 iterations, 20 bytes, 0 ms
[   16.148183] s31radio: selftest: ok  : pbkdf2_sha1 RFC 6070 #3, 4096 iterations, 20 bytes, 220 ms
[   16.590649] s31radio: selftest: ok  : pbkdf2_sha1 RFC 6070 #5, 4096 iterations, 25 bytes, 442 ms
[   17.032525] s31radio: selftest: ok  : pbkdf2_sha1 through the library's crypto table
[   17.032762] s31radio: selftest: ok  : hexstr2bin of a 64 digit PSK
[   17.033180] s31radio: selftest: ok  : sha1_prf IEEE 802.11i H.6.3 #1, 64 bytes
[   17.033582] s31radio: selftest: ok  : sha1_prf IEEE 802.11i H.6.3 #2, 64 bytes
[   17.033823] s31radio: selftest: ok  : hmac_sha1 RFC 2202 case 2
[   17.034077] s31radio: selftest: ok  : hmac_md5 RFC 2202 case 2
[   17.034299] s31radio: selftest: ok  : wpa_eapol_key_mic version 2 (HMAC-SHA1-128), RFC 2202 case 2
[   17.034465] s31radio: selftest: ok  : wpa_eapol_key_mic version 1 (HMAC-MD5), RFC 2202 case 2
[   17.035350] s31radio: selftest: ok  : wpa_eapol_key_mic version 3 (AES-128-CMAC), RFC 4493 example 2
[   17.035766] s31radio: selftest: ok  : aes_unwrap RFC 3394 4.1
[   17.036036] s31radio: selftest: ok  : aes_wrap RFC 3394 4.1
[   17.036292] s31radio: selftest: ok  : aes_unwrap rejects a damaged key block
[   17.036519] s31radio: selftest: ok  : aes_unwrap through the library's crypto table
[   17.036967] s31radio: selftest: ok  : wpa_pmk_to_ptk: KCK, KEK and TK of the handshake vector
[   17.037200] s31radio: selftest: ok  : handshake: own RSN element generated
[   17.037329] s31radio: selftest: ok  : handshake: access point RSN element set
[   17.481214] s31radio: selftest: ok  : handshake: PMK from the passphrase
[   17.482010] s31radio: selftest: ok  : handshake: message 1/4 accepted
[   17.482200] s31radio: selftest: ok  : handshake: message 2/4 is the expected frame (SNonce, RSN element, MIC)
[   17.482338] s31radio: selftest:   sent 000: 020000000100020000000200888e0103007502010a0000000000000000000140
[   17.482448] s31radio: selftest:   sent 032: 4142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f00
[   17.482546] s31radio: selftest:   sent 064: 000000000000000000000000000000000000000000000000000000000000007e
[   17.482646] s31radio: selftest:   sent 096: 7e86042c03058d813a00b521e590d5001630140100000fac040100000fac0401
[   17.483238] s31radio: selftest:   sent 128: 00000fac020020
[   17.483411] s31radio: selftest: ok  : handshake: PTK derived (KCK, KEK, TK as computed on the host)
[   17.483772] s31radio: selftest: ok  : handshake: message 3/4 with one MIC bit flipped is dropped, nothing sent or installed
[   17.484100] s31radio: selftest: ok  : handshake: message 3/4 made with another passphrase is dropped, nothing sent or installed
[   17.484927] s31radio: selftest: ok  : handshake: message 3/4 accepted (MIC verified, key data unwrapped, RSN element matches)
[   17.485117] s31radio: selftest: ok  : handshake: message 4/4 is the expected frame
[   17.485242] s31radio: selftest:   sent 000: 020000000100020000000200888e0103005f02030a0000000000000000000200
[   17.485352] s31radio: selftest:   sent 032: 0000000000000000000000000000000000000000000000000000000000000000
[   17.485452] s31radio: selftest:   sent 064: 000000000000000000000000000000000000000000000000000000000000001c
[   17.485549] s31radio: selftest:   sent 096: 2da055cc2069dd1927ad2d0b4344730000
[   17.485641] s31radio: selftest: ok  : handshake: no key installed before 4/4 is on the air
[   17.485826] s31radio: selftest: ok  : handshake: two keys installed after the transmit callback
[   17.485949] s31radio: selftest: ok  : handshake: pairwise key is the TK, CCMP, index 0
[   17.486039] s31radio: selftest: ok  : handshake: group key is the GTK of message 3/4, CCMP, index 1
[   17.486140] s31radio: selftest: ok  : handshake: completed, the library is told once (esp_wifi_auth_done_internal)
[   17.486258] s31radio: selftest: ok  : handshake: replayed message 3/4 is dropped, no key reinstalled
[   17.487687] s31radio: selftest: ok  : group rekey: message 1/2 accepted
[   17.487927] s31radio: selftest: ok  : group rekey: message 2/2 is the expected frame
[   17.488052] s31radio: selftest:   sent 000: 020000000100020000000200888e0103005f0203020000000000000000000300
[   17.488161] s31radio: selftest:   sent 032: 0000000000000000000000000000000000000000000000000000000000000000
[   17.488263] s31radio: selftest:   sent 064: 0000000000000000000000000000000000000000000000000000000000000064
[   17.488360] s31radio: selftest:   sent 096: b0abc7311ef610a3c2a5f0b992e55d0000
[   17.488454] s31radio: selftest: ok  : group rekey: one more key installed
[   17.488552] s31radio: selftest: ok  : group rekey: new group key, CCMP, index 2
[   17.488649] s31radio: selftest: ok  : group rekey: state back to completed
[   17.488767] s31radio: selftest: ok  : group rekey: replayed message 1/2 is dropped
[   17.488884] s31radio: selftest: ok  : handshake: the supplicant never asked for a deauthentication
[   17.488999] s31radio: selftest: 44 checks, 0 failed; one PMK derivation 445 ms
[   17.489082] s31radio: wpa: selftest: 44 checks, 0 failed, PMK derivation 445 ms
```

The same command with Wi-Fi started: `44 checks, 0 failed; one PMK derivation 439 ms`; at the end of the boot,
after 65 connects: `44 checks, 0 failed; one PMK derivation 450 ms`; during a connect attempt:
`write error: Resource busy`.

What the handshake vector is: PMK of passphrase `ThisIsAPassword` and SSID `ThisIsASSID` (the
published `0dc0d6eb...`), access point `02:00:00:00:01:00`, station `02:00:00:00:02:00`, ANonce
bytes 0x20 to 0x3f, SNonce 0x40 to 0x5f (set by the test instead of drawn at random, so that
the answers are known in advance), access point RSN element WPA2-PSK with CCMP, group keys
0x60 to 0x6f (index 1) and 0x70 to 0x7f (index 2). From these the host computes KCK
`9fa01a12...`, KEK `77924774...`, TK `0d00de57...` with HMAC-SHA1 from Python's `hashlib`, wraps
the key data with AES key wrap from the `cryptography` package, and writes the six frames into
`s31_supp_vectors.h`.

The wiphy (`iw phy`):

```
	Supported Ciphers:
		* TKIP (00-0f-ac:2)
		* CCMP-128 (00-0f-ac:4)
		* CMAC (00-0f-ac:6)
	Supported extended features:
		* [ 4WAY_HANDSHAKE_STA_PSK ]: 4-way handshake with PSK in station mode
		* [ MFP_OPTIONAL ]: MFP_OPTIONAL value in ATTR_USE_MFP
```

Variants, final image (`PSK` stands for the 64 digits `f42c6fc5...10a12e`, the published PSK of
"password" and "IEEE"):

```
V1  iw dev wlan0 connect s31-no-such-network                         rc=0, security open, timed out
V2  echo "cfg psk password" > /proc/s31radio; iw ... connect ...     rc=0, rc=0
[   59.081124] s31radio: cfg80211: key for the next connect: set (passphrase)
[   61.736472] s31radio: cfg80211: connect failed after 2469 ms: reason 201 (NO_AP_FOUND), reported to cfg80211 as connect timeout, NL80211_TIMEOUT_SCAN; 0 frames heard; wpa_sta_connect hook calls 0, refused 0
V3  echo "cfg psk PSK" > /proc/s31radio; iw ... connect ...          key for the next connect: set (PSK); timed out
V4  echo PSK | s31nlconn wlan0 s31-no-such-network -                 connect request (WPA2, CCMP, PSK attached): accepted (0); timed out
V5  s31nlconn wlan0 s31-no-such-network nokey                        connect request (WPA2, CCMP, no PSK): Invalid argument (-22)
[   76.405019] s31radio: cfg80211: connect refused: the request asks for WPA but brings no PSK, and none was set with "cfg psk"
V6  s31nlconn wlan0 s31-no-such-network wpa1 PSK                     connect request (WPA, TKIP, PSK attached): accepted (0); security WPA or WPA2 PSK; timed out
V7  echo "cfg psk short" > /proc/s31radio                            write error: Invalid argument
V8  cfg psk with 64 characters that are not hex digits               write error: Invalid argument
V9  cfg psk with a 63 character passphrase with spaces, connect      rc=0, rc=0, timed out
V10 iw dev wlan0 connect s31-no-such-network key 0:abcde             command failed: Invalid argument (-22)
V11 cfg psk password; iw dev wlan0 connect not-allowed-name          command failed: Operation not permitted (-1)
[   96.601656] s31radio: cfg80211: connect refused: joining is locked ("cfg join 1" in /proc/s31radio unlocks it)
V12 s31psk -c                                                        key forgotten
[   99.243977] s31radio: cfg80211: key for the next connect: none
V13 s31psk, passphrase typed through the runner's secret: step       key set for the next connect; connect: WPA2-PSK, timed out
V14 cfg psk password; ip link set wlan0 down; up; connect            security open: the key was forgotten with the down
V15 cfg psk password; connect; 0.5 s; iw dev wlan0 disconnect        reason 36 event ignored, as in stage 4
V16 connect; 0.3 s; echo "wpa selftest" > /proc/s31radio             write error: Resource busy
dmesg | grep -c "password\|f42c6fc5\|sixty"                          0
ps | grep -c 'passw[o]rd'                                            0
```

Stress, final image, same boot, `s31wpatest 21` (each connect waits for cfg80211's answer; 21
of 21 `timed out`):

| Snapshot | SRAM used / peak | kmalloc fallback | Slab kB | MemFree kB | MemAvailable kB |
|---|---|---|---|---|---|
| interface up, before (after the 10 variant connects) | 68624 / 70752 | 0 | 1660 | 9692 | 9488 |
| after 7 connects with a key | 68624 / 70752 | 0 | 1656 | 9652 | 9448 |
| after 14 | 68624 / 70752 | 0 | 1644 | 9612 | 9408 |
| after 21 | 68624 / 70784 | 0 | 1644 | 9604 | 9400 |

Then `s31conn 10 5` (open profile; 22 `timed out`, 3 cut by down, 3 cancelled; 15 scans with 13
to 15 BSS; every `iw` and `ip` exit 0):

| Snapshot | SRAM used / peak | kmalloc fallback | Slab kB | MemFree kB | MemAvailable kB |
|---|---|---|---|---|---|
| before | 68624 / 70784 | 0 | 1656 | 9636 | 9436 |
| after 10 connects, each followed by a scan | 68624 / 72288 | 0 | 1668 | 9580 | 9400 |
| after 5 down/up cycles | 68624 / 72288 | 0 | 1676 | 9524 | 9344 |
| after 10 more connects, every third cancelled | 68624 / 72288 | 0 | 1668 | 9560 | 9380 |

Then, after those down/up cycles (each one a `wpa_sta_deinit` and `wpa_sta_init`):

```
s31wpatest 6      6 of 6 timed out; sram used 68624 before and after; Slab 1672 -> 1668 kB
~ # s31bt up; s31bt lescan 10
lescan passive extended 10 s: 1216 reports in 1216 events (122 per second), 64 advertisers (15 public, 49 random), rssi -93 to -44 dBm, 0 reports in the second after disable
~ # s31bt mgmt watch 5
mgmt watch 5 s: 215 Device Found events, 48 advertisers (13 public, 35 random), rssi -93 to -48 dBm, 0 other events
~ # s31scan | tail -n 2
s31scan: 13 bss
[  505.434129] s31radio: wpa: selftest: 44 checks, 0 failed, PMK derivation 450 ms
~ # ip link set wlan0 down
[  517.627803] s31radio: stat: sram pool 131072 bytes, used 66576, peak 72480, allocs 7036, misses 0; kmalloc overflow 0 allocs, 0 bytes live
[  517.629044] s31radio: cfg80211: stat: wlan0 down, opens 7 stops 7, scans 16 (ok 16, aborted 0, not started 0), scan pending 0
[  517.629223] s31radio: cfg80211: stat: connection state 0, library idle, carrier 0, join locked; connects 65 (ok 0, failed 58, cancelled 7, watchdog 0), refused: not open 0, locked 1; disconnects 7, reported 0
[  517.629339] s31radio: cfg80211: stat: events connected 0 disconnected 65 (stale 7, lost 0, pending 0), last reason 201, frames heard while connecting 0
[  517.629617] s31radio: cfg80211: stat: security: key for the next connect none; connects with a key 34 (PSK from the request 11), refused for want of a key 1, port authorized 0
[  517.629709] s31radio: cfg80211: stat: supplicant: wpa_sta_connect calls 0 (refused by the join lock 0), EAPOL-Key frames received 0, sent 0, keys installed 0, handshakes completed 0
~ # cat /tmp/s31conn.txt /tmp/s31wpa.txt /tmp/w6.txt | grep -c 'WARN\|BUG\|Oops\|Call Trace\|PAYLOAD\|bad header\|exhausted\|rcu'
0
```

Reading of the memory columns, as in stage 4: the SRAM pool returns to the same value after
every round; Slab moves within 1644 to 1676 kB in both directions; MemFree follows the test's
own files in tmpfs. A leak smaller than a few kB per hundred connects would not be visible.

The same sequence on build #23 (identical kernel source, the payload without the feature bit
change): 21 + 28 + 6 connects, SRAM 68624 throughout, Slab 1572 to 1608 kB, 44 of 44 at the
end, 0 WARN lines.

## Failures and their causes

- **One self-test check failed on the first image: message 2/4 carried a short RSN element.**
  The supplicant sent `30 06 01 00 00 0f ac 04` (version and group cipher only) where the test
  expected the 22-byte element. Cause: a test setup error that shows how ESP-IDF's supplicant
  works. `wpa_gen_wpa_ie_rsn()` writes the complete element only when
  `sm->ap_notify_completed_rsne` is set, which `wpa_set_bss()` copies from the library
  (`esp_wifi_sta_is_ap_notify_completed_rsne_internal()`: did the access point announce a
  complete RSN element). The test sets the state by hand and had left it clear. With it set the
  frame is the expected one. All other 43 checks passed on that first run.
- **`s31psk` reported "the driver refused the key".** The script wrote the command with the
  shell's `printf 'cfg psk %s\n' "$P"`. busybox's `printf` writes format pieces and arguments
  separately, the driver takes one command per `write()`, so it got `cfg psk ` (which forgets
  the key), then the bare passphrase (-EINVAL). `echo "cfg psk $P"` writes one piece.
- **`s31nlconn ... nokey` printed "accepted" although the driver had refused.** The tool read
  the acknowledgement of its own family lookup (a lookup gets a reply and an ack) as the answer
  to the connect. It now skips messages with another sequence number; the result is -22.
- **The library was told it could do WPA3.** Found by reading, not by a symptom:
  `WIFI_INIT_CONFIG_DEFAULT()` in the glue takes `feature_caps` from the reference build's
  sdkconfig (SAE, OWE, GMAC, enterprise on), while the supplicant in the payload has none of
  them. On a network that offers WPA2 and WPA3 the library could have chosen SAE and found no
  one to do it. The bits are cleared now. Whether it would have gone wrong is not known; scan,
  connect search and self-test behave the same with either value.
- **No console after the first flash of the day.** After `flash-radio.sh` (which ends with a
  watchdog reset) the board sent nothing for about 45 s and writes to the port timed out. The same
  image booted in `esp-emu`. `esptool --after watchdog-reset read-mac` then brought the board
  up on it, and the four later flashes booted directly. Not root-caused; the likeliest reading
  is that this one reset left the chip in download mode.

No bug of this work needed a file in `docs/debugging/`.

## Measured and REJECTED (do not retry)

- "Compile the supplicant without `IEEE8021X_EAPOL` to drop the PMKSA cache." The link fails:
  `pmksa_cache.h` then defines `pmksa_cache_remove()` in the header, once per including file.
- "The published IEEE 802.11i pairwise key vector (PMK `0dc0d6eb...`, KCK `379f9852...`) can be
  used for the handshake test." Its nonces could not be reconstructed from memory (32 nonce
  patterns tried in pairs on the host, none gives that KCK) and no copy of the standard's annex is on this
  machine. The handshake vector is self-constructed and host-verified instead; the published
  PRF vectors (H.6.3) cover the function underneath.
- "The self-test needs the Wi-Fi library initialised." It does not: it passes on a boot where
  `wlan0` was never up, because every library call on the handshake path is redirected.
- "A connect with a key behaves differently from one without when no access point answers."
  Same reason code, same 2.47 s, same memory. The key only sits in the profile.
- "`udhcpc` needs a script added to the rootfs." Buildroot's default script is there and works.

## Measurement traps hit

- `iw dev wlan0 connect` and `s31nlconn` return when the request is accepted; the outcome is an
  event. Without `iw event` a script cannot tell a refused key from a running attempt.
- A tool that prints "accepted" must have read the answer to the right request (see
  `s31nlconn` above). The kernel log line `connect refused` was what showed the disagreement.
- `free` right after boot differs by up to 150 kB between boots of one image. A single before
  and after pair says nothing about a change of a few kB.
- `grep -c "WARN\|BUG"` over a console capture counts the command line that contains the
  pattern. Count in files on the board, or exclude the echoed command.
- The first test string for "63 characters with spaces" had 65 and was rightly refused.
- `console-run.py` sends the next command after 1.5 s of silence; the stress scripts print
  nothing while they run and need an explicit `wait:N`.
- Python's `getpass` falls back to standard input when there is no terminal, with a warning.
  That is how the `secret:` step was tested here (`echo password | console-run.py ...`); on a
  terminal it prompts without echo.

## What remains untested until a real connection is allowed

Nothing below has run, on any build. Items 1 to 10 of the stage 4 list stand; in addition:

1. The library calling the real `wpa_sta_connect`: `wpa_config_profile`, `wpa_set_bss` with the
   library's getters (ciphers, the access point's RSN element, PMF state), `wpa_set_passphrase`
   reading the profile and writing the PMK back (`esp_wifi_sta_update_ap_info_internal`),
   the association request elements. Also the payload half of the join lock.
2. EAPOL frames between library and supplicant: `wpa_sta_rx_eapol` being called, message 2/4
   and 4/4 through `esp_wifi_internal_tx`, the transmit-done callback
   (`esp_wifi_register_eapol_txdonecb_internal`) that triggers the key installation.
3. `esp_wifi_set_sta_key_internal()` and `esp_wifi_auth_done_internal()` with real arguments:
   keys in the MAC hardware, encrypted data frames in both directions.
4. That `WIFI_EVENT_STA_CONNECTED` comes after the handshake (the driver's "port authorized"
   and its failure reporting rest on it), and which reason code a wrong passphrase gives.
5. A PSK given as 64 hex digits through the profile (the library must pass a 64-byte password
   field without a terminator on to the supplicant).
6. `cfg80211_port_authorized()`, and `wpa_supplicant` on top of the offload (not in the image).
7. Protected management frames (the library's use of the crypto table: AES-CMAC, CCMP for
   management frames; IGTK installation), WPA version 1 and TKIP, PSK-SHA256, a WPA2/WPA3
   mixed network with the feature bits as they are now.
8. Group and pairwise rekey against a real access point, TKIP countermeasures, the `eloop`
   timers on our OS layer.
9. Timing: 0.45 s of PBKDF2 inside the Wi-Fi task before authentication starts (ESP-IDF with
   hardware SHA is faster), the handshake on one CPU without preemption.
10. Every -EOPNOTSUPP branch of the security check, `pmf_required`.

## The pending test: join a network and ping

Two variants, one procedure. Needs an access point of your own, 2.4 GHz, channel 1 to 11, with
DHCP: for variant O an open one (a phone hotspot without a password, or a spare router), for
variant W one with WPA2-PSK and AES/CCMP (WPA2/WPA3 mixed should work and is worth noting if it
does). Do O first if both are at hand: it separates "the radio can associate" from "the
handshake works". `<NAME>` is the network's name, `<GW>` its router address.

Board on the final image: `uname -v` shows `#24 SMP Sat Dec 12 03:17:48 MST 2026`; if not,
`tools/radio-payload/flash-radio.sh <port>`.

**Keeping the passphrase out of logs and histories.**

- Enter it only at the `s31psk` prompt. The prompt does not echo, the passphrase is not a
  command argument (not in the shell's history, not in `ps`), the driver does not log it, and
  the supplicant's debug output is compiled out. The root filesystem is read-only, so the shell
  cannot save a history file in any case.
- Through `scripts/console-run.py`, follow the step `"s31psk"` with `"secret:WPA2 passphrase: "`:
  the script asks on your terminal without echo and writes `sent a secret line (not logged)`
  to its log. Do not type `echo "cfg psk ..."` with a real passphrase through the script: its
  log records every command.
- Never give a real PSK to `s31nlconn` as an argument; `-` reads it from standard input.
- The capture of a real join contains the network's name and the access point's address
  (`iw event`, the connect command). Print through `s31p` (it blanks addresses), leave the name
  out of what you print, and redact the name in the capture before anything goes into the
  repository. No passphrase and no PSK belongs in any file.
- Afterwards the key is still in the library's station profile in RAM. `ip link set wlan0
  down` and a reset end that.

On the board's console (interactive; or as steps of `console-run.py` with `wait:10` after the
connect and `wait:12` after `udhcpc`):

```
dmesg -n 1
ip link set wlan0 up
echo "cfg verbose 1" > /proc/s31radio
echo "cfg join 1" > /proc/s31radio          # unlocks joining until the next boot
iw event -t > /tmp/ev.txt 2>&1 &
iw dev wlan0 scan | grep -c "SSID: <NAME>"  # 1 or more: the access point is heard
dmesg -c > /dev/null
s31psk                                      # variant W only: type the passphrase at the prompt
iw dev wlan0 connect "<NAME>"
sleep 8
s31p cat /tmp/ev.txt                        # expect: wlan0 (phy #0): connected to xx:xx:xx:xx:xx:xx
s31p iw dev wlan0 link | grep -v SSID       # expect: Connected to ..., freq
cat /sys/class/net/wlan0/carrier            # expect: 1
udhcpc -i wlan0 -n -q -t 5                  # expect: lease of <address> obtained
ip addr show wlan0 | grep inet
ip route
ping -c 5 <GW>                              # expect: 5 packets received
echo "wifi stat" > /proc/s31radio
dmesg | grep "glue: \(wpa_sta\|esp_wifi_conn\|supplicant\)\|cfg80211: \(key\|connect\|disconn\|tx:\|stat: \(conn\|events\|tx\|rx\|sec\|supp\)\)" > /tmp/d.txt
s31p cat /tmp/d.txt
iw dev wlan0 disconnect
sleep 1
tail -n 1 /tmp/ev.txt                       # expect: disconnected (local request)
cat /sys/class/net/wlan0/carrier            # expect: 0
ip link set wlan0 down
```

What each step looks like when it worked:

| Step | Line | Variant |
|---|---|---|
| Key taken | `cfg80211: key for the next connect: set (passphrase)` | W |
| Request accepted | `glue: esp_wifi_connect 0 (0x0), WPA2-PSK (passphrase), join allowed` (O: `open`), `cfg80211: connect: started, ..., security WPA2-PSK, join allowed` | both |
| Access point found, PMK derived, authentication started | `glue: wpa_sta_connect: 0 (0x0), profile auth mode 5` (O: `auth mode 1`) | both |
| Association, and for W the 4-way handshake and key install | `cfg80211: connected after N ms: channel C, association id A, F frames heard, bss from the search, security WPA, port authorized` (O: `security none`) | both |
| Handshake counters | `cfg80211: connected: supplicant totals: EAPOL-Key frames received 2, sent 2, keys installed 2, handshakes completed 1` (O: all 0) | W |
| cfg80211 | `iw event`: `connected to <address>`; `iw link`: `Connected to <address>`; carrier 1 | both |
| DHCP | `udhcpc: lease of <address> obtained from <server>`, then `deleting routers`, `adding dns <address>` from the script; `inet <address>` on `wlan0`; `default via <GW> dev wlan0` | both |
| Data path | `5 packets transmitted, 5 packets received`; `stat: tx queued T, sent T, errors 0`; `stat: rx frames R (deferred D, injected 0), not connected 0, bad length 0, no memory 0` | both |
| Leaving | `cfg80211: disconnected: reason R (...), signal S dBm, reported to cfg80211 as reason 3, locally generated` | both |

(The counters are totals since boot. "Keys installed 2" is the pairwise and the group key; a
network with protected management frames adds an IGTK, which is installed through another call
and not counted. N for W is the search, 0.45 s of PMK derivation, association and handshake.)

Worth writing down from that run: `bss from the search` or `from the station's access point
record (synthesised)`; `deferred` against `rx frames`; the connect time; ping times;
`no-memory retries`; for W the supplicant totals and whether the access point used protected
management frames; whether a second connect to the same network works after the disconnect.

If it fails, the first thing to look at:

| Symptom | Look at |
|---|---|
| `connect failed ... reason 201` | the scan count for the name; channel 12 or 13 is outside the declared range |
| `reason 210` or `211` | the access point's security does not fit the profile: O against a protected network (no key was set), W against a WPA3-only network, or a WPA/TKIP-only network (the threshold is WPA2 unless the request allows version 1) |
| `wpa_sta_connect refused: join not allowed` | `cfg join 1` was not given in this boot |
| `wpa_sta_connect: -1` | the supplicant rejected the access point in `wpa_set_bss` (cipher or PMF settings it cannot serve) |
| no `wpa_sta_connect` line and a failure other than 201 | the library did not come to the supplicant at all |
| `reason 2`, `202`, `203`, `4` | authentication or association did not complete: the first real transmit test. Compare with ESP-IDF on the same board (`examples/wifi/getting_started/station`, stage 0 procedure) |
| `reason 15` or `204`, totals `received 1, sent 1` | the access point did not accept message 2/4: a wrong passphrase first of all; if the passphrase is right, the MIC or the RSN element in 2/4 |
| `reason 15` or `204`, totals `received 0` | message 1/4 never reached the supplicant (the library's `wpa_sta_rx_eapol` path), or the access point never sent it |
| `reason 15` or `204`, totals `received 1, sent 0` | message 1/4 was rejected, or `esp_wifi_internal_tx` refused 2/4 |
| totals `received 2, sent 2, keys installed 0` | the transmit-done callback for message 4/4 did not come (`esp_wifi_register_eapol_txdonecb_internal`) |
| `connected`, then at once `disconnected: reason 15` | the connected event came before the handshake; the driver's assumption about the event order is wrong |
| `connect refused: the request asks for WPA but brings no PSK` | the tool sent WPA attributes without a key; with `iw`, run `s31psk` first |
| a WARN from `net/wireless/sme.c` | the BSS lookup before `cfg80211_connect_bss`, or `cfg80211_port_authorized` |
| connected, `udhcpc` gets nothing, `tx sent` grows, `rx frames` 0 | the receive callback (registration result, `not connected` counter); for W also the group key: DHCP offers are often broadcast |
| connected, ping to `<GW>` works, broadcast does not | the group key installation |
| connected, `tx errors` grow | the error code in the `tx:` line (0x101 no memory, 0x3016 transmit disallowed) |
| console stops answering | Ctrl-C, then `echo "wifi stat" > /proc/s31radio`; a reset is `esptool --after watchdog-reset` on the board's port |

What to capture when it fails, before anything is changed: the complete radio log of the
attempt (`dmesg | grep s31radio > /tmp/all.txt; s31p cat /tmp/all.txt`), `/tmp/ev.txt`,
`echo "wifi stat" > /proc/s31radio` and its lines, the access point's security as the board
sees it (`iw dev wlan0 scan | grep -A 25 "SSID: <NAME>" | grep -i "RSN\|cipher\|Authentication\|Capabilities\|WPA"`),
`echo "wpa selftest" > /proc/s31radio` (is the supplicant itself still sound), and, if the cause
is not plain, the same join with ESP-IDF's station example on this board as the reference.

After a passing run: decide the fate of the join lock, add the redacted capture to `docs/logs/`,
and update the "untested" lists of this file and of stage 4.

## Not determined, open

- Everything in "What remains untested".
- Whether clearing the feature bits changes how the library treats a WPA2/WPA3 mixed network
  (the reason for clearing them is source reading, not an observation).
- Whether `cfg80211_connect_result(status 1)` is the best report of a wrong passphrase for
  `wpa_supplicant` (it may retry instead of asking for a new one).
- Whether the supplicant's `eloop` timers and the PMKSA cache behave on our OS layer; neither
  was exercised.
- The key stays in the library's station profile until the next connect; a way to clear it
  without connecting is not there.
- The first-flash boot failure of the day (see "Failures").
- Stage 4's open points are unchanged.

## State of the board

Running Linux from `src/out-radio/images`, written once more after the last test: device tree
at `0x300000`, xipImage at `0x500000` (5478156 bytes, sha256 `44bce268be84321b...`, `uname -v`
`#24 SMP Sat Dec 12 03:17:48 MST 2026`), rootfs.cramfs at `0xC00000` (3063808 bytes, sha256
`f7615e403c7fbb74...`), SPL and U-Boot untouched. Reset after the write: shell on the USB
console, `wlan0` down, `hci0` DOWN, the Wi-Fi library not initialised in this boot, joining
locked, no key set, no address on `wlan0`. The Bluetooth controller is enabled and in standby,
as at every boot since stage 6b.

## RESULT 2026-12-12: first real join passed (appended; the "untested" lists above predate it)

Run by the owner with `scripts/join-test.sh <port> <network name>` on kernel build #26, one
WPA2-PSK network (CCMP pairwise and group, no PMF, 802.11ax access point, channel 6, -30 dBm).
Redacted capture: `docs/logs/2026-12-12_hw-radio-first-wpa2-join.txt`.

```
s31radio: glue: wpa_sta_connect: 0 (0x0), profile auth mode 5
s31radio: wifi: state: init -> auth (0xb0)
s31radio: wifi: state: auth -> assoc (0x0)
s31radio: wifi: state: assoc -> run (0x10)
s31radio: wifi: security: WPA2-PSK, phy: ax, rssi: -30, cipher(pairwise:CCMP, group:CCMP), pmf:0
s31radio: cfg80211: connected after 2969 ms: channel 6, association id 41, 1 frames heard, bss from the search, security WPA, port authorized
s31radio: cfg80211: connected: supplicant totals: EAPOL-Key frames received 2, sent 2, keys installed 2, handshakes completed 1
udhcpc: lease of a.b.c.d obtained from a.b.c.d, lease time 86400
5 packets transmitted, 5 packets received, 0% packet loss
round-trip min/avg/max = 23.469/28.235/34.528 ms
s31radio: cfg80211: stat: tx queued 10, sent 10, errors 0 (last 0x0), no-memory retries 0, queue stops 0, purged 0, in queue 0, txforce 0
s31radio: cfg80211: stat: rx frames 92 (deferred 0, injected 0), not connected 0, bad length 0, no memory 0, in queue 0
```

Now exercised once: the library calling `wpa_sta_connect`, PMK derivation from the profile,
EAPOL in both directions, key install, the connected event after the handshake,
`cfg80211_port_authorized`, the real receive callback, transmit, broadcast reception (DHCP),
and a local disconnect (carrier went to 0). The board had been up for about 2.9 hours and had
run 48 scans and BLE scans before the join.

Seen in this run and not yet looked at:
- `iw dev wlan0 link` prints `command failed: Not supported (-95)` after the "Connected to"
  line: `get_station` is not implemented.
- The script's `tail -n 1 /tmp/ev.txt` showed a regulatory domain line, not the
  "disconnected" line, so the disconnect event text was not captured (carrier 0 was).
- `iw event` printed `unknown event 125 (port_authorized)`: the `iw` in the image is older
  than that event.

Still untested: an open network, a wrong passphrase, PMF, WPA2/WPA3 mixed, TKIP, group
rekey against a real access point, a second join in the same boot, loss of the access point
and reconnect, throughput, runs longer than a minute, Wi-Fi traffic together with BLE scans.
