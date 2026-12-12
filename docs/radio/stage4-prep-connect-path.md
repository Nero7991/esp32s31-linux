# Radio stage 4 preparation: connect path and data path, without joining a network (2026-12-12)

## The question

"Stage 4 preparation, everything that can be done WITHOUT joining any network. (1) cfg80211
`.connect` and `.disconnect` for an open network through the ESP-IDF public API
(`esp_wifi_set_config`, `esp_wifi_connect`, `esp_wifi_disconnect`), with
WIFI_EVENT_STA_CONNECTED / STA_DISCONNECTED translated to `cfg80211_connect_result` /
`cfg80211_disconnected` (map the IDF reason codes); requests with any cipher or AKM still
return -EOPNOTSUPP. (2) The data path: `ndo_start_xmit` to the library's transmit entry, the
receive callback to `netif_rx`, correct buffer ownership, carrier following the connection.
(3) Test only what does not join a network: `iw dev wlan0 connect s31-no-such-network` must
fail cleanly with the right cfg80211 result, at least 20 times, interleaved with scans and
up/down cycles, with no leak in the SRAM pool, no oops or WARN; transmit before association
must be dropped cleanly. (4) Write down what remains untested and the exact commands for the
real test; a design note for stage 5 (WPA2)."

Rule for this work: never associate with or authenticate to any network. The only name given
to the library is `s31-no-such-network`, which does not exist.

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: Linux 6.18 fork, local
branch `esp32s31-zero/radio-wip` at `7c60657fa` (two commits on top of stage 3's `de70f182d`),
XIP kernel `#13 SMP Sat Dec 12 00:16:04 MST 2026`, Buildroot output `src/out-radio`, `iw` 6.9,
busybox 1.37.0. SPL, U-Boot and OpenSBI on the board unchanged. Libraries as before (ESP-IDF
`2ef4b3a9`, esp32-wifi-lib `b24ed8ad`).

## The answer

Built and working as far as it can be shown without a network:

```
~ # iw dev wlan0 connect s31-no-such-network; echo rc=$?
rc=0
[   36.904511] s31radio: glue: esp_wifi_connect 0 (0x0), join not allowed
[   36.905005] s31radio: cfg80211: connect: started, ssid_len 19, bssid any, channel hint 0, join locked
[   39.362293] s31radio: cfg80211: connect failed after 2477 ms: reason 201 (NO_AP_FOUND), reported to cfg80211 as connect timeout, NL80211_TIMEOUT_SCAN; 0 frames heard; wpa_sta_connect hook calls 0, refused 0
(iw event -t)
39.307179: wlan0 (phy #0): timed out
~ # iw dev wlan0 link
Not connected.
```

- **Connect that finds nothing:** 93 of 93 attempts that ran to their end (three boots, two
  kernel builds) ended with ESP-IDF reason 201 after 2474 to 2504 ms and were reported as a
  cfg80211 connect timeout with `NL80211_TIMEOUT_SCAN`; `iw event` printed `timed out` for
  each. 25 more attempts were cancelled on purpose (by `iw disconnect` or by
  `ip link set wlan0 down` while the search ran); the library answered each with reason 36
  inside `esp_wifi_disconnect()`.
- **Leaks and crashes:** none seen. Final image, one boot: 83 connects, 91 scans, 22 up and 22
  down, 5112 injected receive frames, 3154 transmit attempts. SRAM pool 32240 bytes in use at
  every snapshot with the interface up (30240 after the last down, as in stage 2 after init),
  peak 36320 of 131072, kmalloc fallback 0, slab 1412 to 1488 kB without a trend,
  0 lines with WARN, BUG, Oops, Call Trace or a payload abort.
- **Transmit without association:** with no carrier the kernel drops the frame before the
  driver sees it (driver counter `tx queued 0`, `/proc/net/dev` drop column 3 after 3 ARP
  requests). With the carrier forced on (`cfg txforce 1`) every frame reaches
  `esp_wifi_internal_tx()`, which returns `0x3006` (ESP_ERR_WIFI_STATE); the frame is freed and
  counted as an error. 3154 of 3154.
- **Not shown, because it needs an association:** everything from "access point found"
  onwards. The library never called the `wpa_sta_connect` hook (0 calls), no frame was
  transmitted successfully, the receive callback never ran with a real frame. The list is in
  "What remains untested", the procedure for the real test below it.
- One problem found and fixed on the way: a scan requested while a connect ran made `iw scan`
  wait for ever (`docs/debugging/2026-12-12_iw-scan-hangs-on-immediate-abort.md`).
- One requirement is met differently from how it was worded: a connect request with a key
  never reaches the driver's -EOPNOTSUPP. cfg80211 refuses it first with -EINVAL, because the
  wiphy declares no cipher suites. See "Failures and their causes".

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local, not pushed):

| Commit | Content |
|---|---|
| `de485e7e8` | `esp32s31-radio-osal.c`, `esp32s31-radio.h`: imports `s31k_sta_event` and `s31k_sta_rx` with callback pointers for the cfg80211 driver; declarations of the payload's new entry points; the event log line no longer prints the first data word of events over 8 bytes (the station events start with the network name) |
| `7c60657fa` | `esp32s31-radio-cfg80211.c` (1070 to 1913 lines): `.connect`, `.disconnect`, station events, reason code mapping, data thread, transmit and receive, test knobs, counters; scan refused with -EBUSY while connecting; `Kconfig` text |

Main repo, uncommitted:

- `tools/radio-payload/glue/s31_glue.c`: `esp_wifi_connect()` and `esp_wifi_disconnect()` as in
  ESP-IDF's `wifi_init.c`, the `wpa_sta_connect` hook (`sta_connect_w`), station events passed
  field by field, entry points `s31w_connect`, `s31w_disconnect`, `s31w_conn_stat`,
  `s31w_ap_info`, `s31w_tx`, `s31w_rx_enable`, receive callback `sta_rx_w`.
- `tools/radio-payload/glue/s31_stubs.c` (the failing `esp_wifi_connect` stubs removed),
  `glue/s31_kernel.h`, `exports.txt` (6 names), `imports.txt` (2 names).
- `board/radio/rootfs_overlay/usr/bin/s31conn`: the connect stress test.
- `docs/radio/stage4-prep-connect-path.md` (this file), `docs/radio/README.md`,
  `docs/logs/2026-12-12_hw-radio-stage4-prep-connect.txt`,
  `docs/debugging/2026-12-12_iw-scan-hangs-on-immediate-abort.md`, `CLAUDE.md` (status lines).

No kernel configuration change, no new Buildroot package. Build and run as in stage 3:

```
tools/radio-payload/build.sh
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
tools/radio-payload/flash-radio.sh <port>
# on the board
ip link set wlan0 up
iw dev wlan0 connect s31-no-such-network     # ends after 2.5 s with "timed out" in iw event
s31conn 10 5                                 # 28 connects, 15 scans, 5 down/up cycles, memory snapshots
```

### Connection: cfg80211 to ESP-IDF

| cfg80211 | ESP-IDF |
|---|---|
| `.connect` SSID | `wifi_config_t.sta.ssid` |
| `sme->bssid` | `bssid_set = 1`, `bssid`, `scan_method = WIFI_FAST_SCAN` |
| no BSSID | `WIFI_ALL_CHANNEL_SCAN`, `WIFI_CONNECT_AP_BY_SIGNAL` (several access points with one name: the strongest) |
| `sme->channel`, else `channel_hint` | `sta.channel` (a hint for the library too) |
| always | no password, `threshold.authmode = WIFI_AUTH_OPEN`, PMF off, `failure_retry_cnt = 0` (one attempt, one event), storage RAM |
| then | `esp_wifi_set_config(WIFI_IF_STA)`, `esp_wifi_connect()` |
| `.disconnect` | `esp_wifi_disconnect()` |
| privacy, `wpa_versions`, pairwise or group cipher, AKM suite, PSK, SAE password, WEP key, MFP required, authentication type other than open or automatic | -EOPNOTSUPP in the driver (but see "Failures") |

`esp_wifi_connect()` and `esp_wifi_disconnect()` are the public functions; ESP-IDF defines them
in `components/esp_wifi/src/wifi_init.c`, which is not compiled into the payload (it drags in
NVS, PM and the event loop). The glue defines them the way that file does with
`CONFIG_ESP_WIFI_ENABLE_ROAMING_APP` off (it is off in the reference build): a call of the
library's `esp_wifi_connect_internal()` and `esp_wifi_disconnect_internal()`.

**The supplicant hook.** ESP-IDF's library does not go from "found the access point" to
authentication by itself. It calls `wpa_sta_connect(bssid)` in the supplicant callback table,
and ESP-IDF's supplicant (`esp_wpa_main.c`) then configures key management, adds its
association request elements and calls `esp_wifi_sta_connect_internal(bssid)`. The glue's
table had a failing stub there. It now has `sta_connect_w()`: if the profile is open
(`esp_wifi_sta_get_prof_authmode_internal() == NONE_AUTH`) and joining is allowed for this
attempt, it calls `esp_wifi_sta_connect_internal(bssid)`; otherwise it returns -1. The extra
association request elements ESP-IDF adds here (radio measurement, MBO) are not added.

**Join lock.** Because this work must not join anything, joining is locked by default, in two
places: `.connect` only accepts names that start with `s31-no-such` (-EPERM otherwise), and
`sta_connect_w()` refuses. `echo "cfg join 1" > /proc/s31radio` unlocks both until the next
boot. The lock is test scaffolding: remove it, or default it to open, once the real test has
passed.

### Events and reason codes

The payload's event hook hands the two station events to the kernel field by field
(`s31k_sta_event`), so the kernel does not depend on ESP-IDF structure layouts. They are
copied into an 8-entry ring in the Wi-Fi task and handled by the command thread `s31r/cfg`
before its next command.

WIFI_EVENT_STA_CONNECTED while connecting: frames collected during the search go to cfg80211,
`esp_wifi_internal_reg_rxcb(WIFI_IF_STA, cb)` (as ESP-IDF's `wifi_default.c` does on this
event), then the BSS is looked up with `cfg80211_get_bss()`; if cfg80211 does not know it, the
driver asks the library (`esp_wifi_sta_get_ap_info`) and reports a BSS synthesised from that
record (stage 3's fallback), because `cfg80211_connect_bss()` without a known BSS ends in a
WARN. Then `cfg80211_connect_bss(..., WLAN_STATUS_SUCCESS)`, carrier on.

WIFI_EVENT_STA_DISCONNECTED while connecting (`s31c_connect_failed()`):

| ESP-IDF reason | Reported to cfg80211 as | Seen |
|---|---|---|
| 201 NO_AP_FOUND, 210 (no compatible security), 211 (authmode threshold), 212 (RSSI threshold) | `cfg80211_connect_timeout(NL80211_TIMEOUT_SCAN)`; `iw event`: `timed out` | 201: 93 times |
| 2 AUTH_EXPIRE | `cfg80211_connect_timeout(NL80211_TIMEOUT_AUTH)` | no |
| 4 (association expired) | `cfg80211_connect_timeout(NL80211_TIMEOUT_ASSOC)` | no |
| 5 ASSOC_TOOMANY | `cfg80211_connect_result`, status 17 | no |
| everything else (202 AUTH_FAIL, 203 ASSOC_FAIL, 204, 205, 15, 802.11 reasons from a deauthentication during the attempt) | `cfg80211_connect_result`, status 1 | no |

A reason code is not a status code, so it cannot be passed on as such; it is in the kernel
log line. `iw` shows neither the timeout reason nor a reason code.

WIFI_EVENT_STA_DISCONNECTED while connected (`s31c_reason()`): reasons below 200 are 802.11
reason codes and go to `cfg80211_disconnected()` unchanged, "from the access point"; 200
(beacon timeout) becomes 4 (inactivity), other values from 200 up become 1, both "locally
generated". A disconnect asked for through cfg80211 is reported with the reason cfg80211 gave,
locally generated. Carrier off, transmit queue purged. None of this has run.

Other cases:

- `.disconnect` while the search runs: cfg80211 has already dropped the attempt, so nothing
  is reported; the library's event (reason 36, 26 of 26 times, posted before
  `esp_wifi_disconnect()` returns: 3.8 ms before, in the one case timed) is taken and
  ignored before the next command starts.
- `.disconnect` when idle: cfg80211 answers itself, the driver is not called.
- A second `.connect` for the same name while one runs (cfg80211 passes it on): the first
  attempt is ended, then the new one starts. Seen once, worked.
- A connect for another name while one runs: cfg80211 refuses, -EALREADY (-114).
- No event within 20 s of `esp_wifi_connect()`: the command thread ends the attempt and
  reports a timeout. Never triggered.
- Interface down: cfg80211 calls `.disconnect` first; the stop command then stops the
  library and, should a connection still be recorded, reports its end.
- Scan while connecting: -EBUSY (the library does not scan then).

### Data path

Both directions carry Ethernet frames (destination, source, type, payload), as between
ESP-IDF's Wi-Fi library and lwIP (`components/esp_wifi/src/wifi_netif.c`).

Transmit: `ndo_start_xmit` (atomic context) puts the skb on a queue of at most 32 and stops
the netdev queue when it is full. The data thread `s31r/data`, a radio task on the radio CPU
(32 KiB stack, F registers handled like the other radio tasks), takes one frame at a time and
calls `esp_wifi_internal_tx(WIFI_IF_STA, data, len)` under `tx_mutex`. The library copies the
frame, so the skb is freed right after the call whatever the result. ESP_ERR_NO_MEM (no
transmit buffer free) is retried three times, one tick apart; ESP-IDF's lwIP glue drops at
once. The thread wakes the netdev queue when it is half empty. `esp_wifi_internal_tx()` is
called without `s31r_lock`, as ESP-IDF calls it from the lwIP task while other tasks use the
API; the stop command takes `tx_mutex` and clears `tx_ok` before `esp_wifi_stop()`.

Receive: the callback registered with `esp_wifi_internal_reg_rxcb()` gets `(buffer, len, eb)`
in the library's Wi-Fi task. The glue passes `buffer` to the kernel (`s31k_sta_rx`), which
copies it into a new skb, and then returns the library's buffer with
`esp_wifi_internal_free_rx_buffer(eb)`; this is what `wlanif_input()`
(`components/esp_netif/lwip/netif/wlanif.c`) does with `CONFIG_LWIP_L2_TO_L3_COPY`. The skb goes to `netif_rx()`. If the callback runs in interrupt context or with
interrupts off (the scan frame hook always does), `netif_rx()` is not allowed from a task, so
the skb goes on a second queue and the data thread delivers it. Which of the two happens with
real frames is not known yet; the counter `deferred` will tell.

Frames are only accepted in either direction while the driver's state is "connected"
(carrier on). Not done: `esp_wifi_internal_set_sta_ip()`, which ESP-IDF calls when DHCP has an
address; `.get_station` (signal and rate for `iw link`).

Test knobs (`/proc/s31radio`):

| Command | Effect |
|---|---|
| `cfg join 0\|1` | lock or unlock joining (default locked) |
| `cfg txforce 0\|1` | carrier on and frames go to the library although not associated; only while the interface is up, cleared by down |
| `cfg rxinject N` | N synthetic ARP requests (who has 192.0.2.2, tell 192.0.2.1, from a made-up station) into the receive function, alternately the direct and the deferred way |
| `cfg verbose 1` | also logs the start of every connect |
| `wifi stat` | four more lines: connection, events, tx, rx |

### Sizes

| | Stage 3 | Stage 4 preparation | Limit |
|---|---|---|---|
| xipImage | 4757260 | 4777740 (+20480) | 7340032 (7 MiB slot), 65.1 % |
| vmlinux text / data / bss | 4159108 / 372362 / 183312 | 4178500 / 372370 / 183312 | |
| rootfs.cramfs | 3043328 | 3043328 | 4194304, 72.6 % |
| payload text / data / bss | 527192 / 7080 / 18237 | 537856 / 7080 / 18309 (+10664 text) | |
| `esp32s31-radio-cfg80211.o` text | 9056 | 18200 | |

The payload grew because the connect, transmit and receive entry points keep library code
alive that the scan-only link discarded.

### Memory

| Fresh boot, `free` as the first command (kB) | used | free | available |
|---|---|---|---|
| stage 3 image | 2480 | 11144 | 10712 |
| this image | 2484 | 11152 | 10680 |

- Slab at that moment 1328 kB (stage 3: 1288). The new cost at boot is the data thread: a
  32 KiB stack and a kernel thread. With the interface up: slab 1372 kB (stage 3: 1332).
- SRAM pool: 32240 bytes with the library started, before and after every test round; a
  connect attempt raises the peak no higher than a scan does (36320 of 131072 over the whole
  boot). kmalloc fallback: 0 allocations.
- Per connect attempt the driver allocates one command (about 100 bytes) and a 32 KiB stack
  for the time the command runs; per station event batch another 32 KiB stack for
  milliseconds. Per received frame one skb. Nothing is kept.
- Boot line unchanged: `Memory: 13732K/16384K available (3426K kernel code, 302K rwdata,
  558K rodata, 145K init, 179K bss, 2244K reserved)`.

## Procedure

1. Read ESP-IDF: `wifi_init.c` (what the public connect is), `wifi_netif.c` and
   `wifi_default.c` (transmit, receive callback, when it is registered), `esp_netif`'s
   `wlanif.c` (who frees the receive buffer), `esp_wpa_main.c` (`wpa_sta_connect`); the
   esp-hosted-ng firmware (`sta_connection`, the event handler); `net/wireless/sme.c` of the
   kernel (what `cfg80211_connect_result` needs, what `cfg80211_disconnect` does to an attempt
   that is still running).
2. `nm` on the S31 archives for every library function the plan needs (11 of 11 present).
3. Build with counters for everything that cannot be observed otherwise (hook calls, frames
   heard, stale events, deferred receive) and a join lock in two places.
4. Boot, then one step at a time with `iw event -t` running in the background as the
   independent witness of what cfg80211 sent: first connect; connect then disconnect;
   connect with a key; a name the lock refuses; two connects in a row; scan while connecting;
   address and channel given; down while connecting; disconnect when idle; connect while down.
5. Data path without a network: ping with no carrier (does the driver see anything),
   `cfg txforce 1` and ping (what does the library answer), `cfg rxinject` (receive function,
   both ways into the stack, the stack's ARP answers coming back through transmit), a flood
   to fill the transmit queue, down with `txforce` still on.
6. Stress: `s31conn` (connects each followed by a scan; down/up cycles, every second one with
   a connect in flight; connects of which every third is cancelled), with `wifi stat`,
   `/proc/net/dev`, `free` and `/proc/meminfo` between the rounds. Twice on the final image
   (10/5 and 20/10), with stage 3's `s31stress 20 5` between them as regression.
7. Reset, `free` as the first command, for a memory figure comparable with stage 3.

## Evidence

Complete captures of every step: `docs/logs/2026-12-12_hw-radio-stage4-prep-connect.txt`
(raw: `out/stage4/`, not in git).

Variants (final kernel unless noted):

```
$ iw dev wlan0 connect s31-no-such-network; usleep 500000; iw dev wlan0 disconnect      rc=0, rc=0
[   44.049983] s31radio: cfg80211: connect: started, ssid_len 19, bssid any, channel hint 0, join locked
[   44.646889] s31radio: event WIFI_EVENT id 5, 41 bytes, first word 00000000
[   44.650678] s31radio: glue: esp_wifi_disconnect 0 (0x0)
[   44.650961] s31radio: cfg80211: disconnected event with no connection (reason 36, 802.11 reason code): ignored
$ iw dev wlan0 connect s31-no-such-network 2437 <made-up address>
[   38.216129] s31radio: cfg80211: connect: started, ssid_len 19, bssid given, channel hint 6, join locked
[   40.671527] s31radio: cfg80211: connect failed after 2477 ms: reason 201 (NO_AP_FOUND), ...
$ iw dev wlan0 connect not-allowed-name                 command failed: Operation not permitted (-1)
[   83.898760] s31radio: cfg80211: connect refused: joining is locked ("cfg join 1" in /proc/s31radio unlocks it)
$ iw dev wlan0 connect s31-no-such-network key 0:abcde  command failed: Invalid argument (-22)
$ iw dev wlan0 connect s31-no-such-network; iw dev wlan0 connect s31-no-such-net2
                                                        command failed: Operation already in progress (-114)
$ iw dev wlan0 connect s31-no-such-network; usleep 300000; iw dev wlan0 scan trigger
                                                        command failed: Resource busy (-16)
$ iw dev wlan0 connect s31-no-such-network; usleep 500000; ip link set wlan0 down       rc=0, rc=0
$ ip link set wlan0 down; iw dev wlan0 connect s31-no-such-network
                                                        command failed: Network is down (-100)
$ iw dev wlan0 disconnect   (idle)                      rc=0
```

Data path, final boot (`/proc/net/dev` columns: receive bytes, packets, errors, drops, ...,
then transmit bytes, packets, errors, drops, ...):

```
T1 no carrier: ping -c 3 192.0.2.1          3 packets transmitted, 0 packets received
  stat: tx queued 0, sent 0, errors 0 (last 0x0), ...
  wlan0:       0       0    0    0    0     0          0         0        0       0    0    3    0 ...
T2 cfg txforce 1 (carrier 1), ping -c 3
[  249.053873] s31radio: cfg80211: tx: frame of 42 bytes not sent, esp_wifi_internal_tx 0x3006
  stat: tx queued 3, sent 0, errors 3 (last 0x3006), no-memory retries 0, queue stops 0, purged 0, in queue 0, txforce 1
  wlan0:       0       0    0    0    0     0          0         0        0       0    3    3    0 ...
T3 cfg rxinject 10, ip neigh, ping -c 3
  192.0.2.1 lladdr xx:xx:xx:xx:xx:xx used 7/60/0 probes 6 STALE
  stat: tx queued 16, sent 0, errors 16 (last 0x3006), ...
  stat: rx frames 10 (deferred 5, injected 10), not connected 0, bad length 0, no memory 0, in queue 0
  wlan0:     420      10    0    0    0     0          0         0        0       0   16    3    0 ...
T5 cfg txforce 0: carrier 0, ping -c 2      tx queued unchanged, /proc/net/dev transmit drops 3 -> 6
T6 txforce 1, down, up:                     carrier 0 after up, txforce 0
```

T3 reads: 10 injected ARP requests arrived in the stack (5 directly, 5 through the data
thread), the stack learned the made-up neighbour and answered each request, and the 10
answers plus the 3 echo requests of the ping came back through `ndo_start_xmit` (3 + 10 + 3 =
16). Injected floods, one command at a time: 1000 requests in, exactly 1000 answers out, three
times, then 100 for 100; the queue stop counter went from 43 to 127.

Stress, `s31conn 10 5` from a fresh boot of the final image (28 connects: 22 ran to their end,
all `timed out` in `iw event`; 3 cut by down; 3 cancelled by disconnect; 15 scans with 13 to
15 BSS; every `iw` and `ip` exit 0):

| Snapshot | SRAM used / peak | kmalloc fallback | Slab kB | MemFree kB | MemAvailable kB |
|---|---|---|---|---|---|
| interface up, before | 32240 / 32560 | 0 | 1420 | 10208 | 9924 |
| after 10 connects, each followed by a scan | 32240 / 35936 | 0 | 1472 | 9924 | 9692 |
| after 5 down/up cycles | 32240 / 36064 | 0 | 1464 | 10008 | 9776 |
| after 10 more connects, every third cancelled | 32240 / 36064 | 0 | 1464 | 10020 | 9788 |

Same boot, after the data path tests: `s31stress 20 5` (stage 3's test: 45 scans, 5 down/up
cycles, 1 scan aborted by down), then `s31conn 20 10` (55 connects: 44 `timed out`, 5 cut by
down, 6 cancelled; 30 scans):

| Snapshot | SRAM used / peak | kmalloc fallback | Slab kB | MemFree kB | MemAvailable kB |
|---|---|---|---|---|---|
| s31stress: before | 32240 / 36064 | 0 | 1460 | 10044 | 9836 |
| s31stress: end | 32240 / 36096 | 0 | 1456 | 10200 | 9996 |
| s31conn: before | 32240 / 36096 | 0 | 1488 | 10124 | 9920 |
| after 20 connects, each followed by a scan | 32240 / 36320 | 0 | 1472 | 10048 | 9844 |
| after 10 down/up cycles | 32240 / 36320 | 0 | 1476 | 10008 | 9804 |
| after 20 more connects, every third cancelled | 32240 / 36320 | 0 | 1476 | 10076 | 9872 |

End of that boot, after `ip link set wlan0 down`:

```
[  895.968631] s31radio: stat: sram pool 131072 bytes, used 30240, peak 36320, allocs 9920, misses 0; kmalloc overflow 0 allocs, 0 bytes live
[  895.970592] s31radio: cfg80211: stat: wlan0 down, opens 22 stops 22, scans 91 (ok 90, aborted 1, not started 0), scan pending 0
[  895.970693] s31radio: cfg80211: stat: frames received 1226, held now 0, bss reported from frames 1226, synthesised 0, tx dropped 0
[  895.970788] s31radio: cfg80211: stat: connection state 0, library idle, carrier 0, join locked; connects 83 (ok 0, failed 66, cancelled 17, watchdog 0), refused: not open 0, locked 0; disconnects 17, reported 0
[  895.970914] s31radio: cfg80211: stat: events connected 0 disconnected 83 (stale 17, lost 0, pending 0), last reason 201, frames heard while connecting 0
[  895.971009] s31radio: cfg80211: stat: tx queued 3154, sent 0, errors 3154 (last 0x3006), no-memory retries 0, queue stops 127, purged 0, in queue 0, txforce 0
[  895.971118] s31radio: cfg80211: stat: rx frames 5112 (deferred 2556, injected 5112), not connected 0, bad length 0, no memory 0, in queue 0
~ # dmesg | grep -c "WARN\|BUG\|Oops\|Call Trace\|PAYLOAD\|bad header\|exhausted"
0
```

Reading of the memory columns: the SRAM pool returns to the same value after every round;
the slab total moves within 1412 to 1488 kB in both directions (1412 after the data path
tests); MemFree moves with the test's
own log files in tmpfs. A leak smaller than a few kB per hundred connects would not be
visible in these numbers.

Totals over all captures: 93 connect attempts ran to their end (3 on the first build, 24 and
66 in the two boots of the final one), all with reason 201, 2474 to 2504 ms; 25 were cancelled
and one was replaced by a second connect; 26 reason 36 events.

## Failures and their causes

- **`iw scan` blocked for ever** when a scan was requested during a connect (first build).
  Cause: the driver accepted the request and aborted it 9 ms later; `iw scan` starts listening
  after it has sent the trigger and misses an abort that fast (its source says so). Fixed by
  returning -EBUSY from `.scan` while a connect runs or is queued. Record:
  `docs/debugging/2026-12-12_iw-scan-hangs-on-immediate-abort.md`.
- **A connect with a key returns -EINVAL, not -EOPNOTSUPP.** cfg80211 checks the request
  against the wiphy's cipher suite list before it calls the driver, and the wiphy declares
  none, so a WEP key from `iw ... key 0:abcde` is refused there. The driver's own check
  (counter `refused: not open`) stayed at 0 in every run: nothing in the image can send a
  request that passes cfg80211 and still carries privacy, a cipher or an AKM suite
  (`wpa_supplicant` could, with the privacy flag alone). The result the task asked for,
  "no encrypted connection is attempted", holds; the error code differs and the driver's
  branch is untested.
- **The network name fragment in the kernel log.** The OS layer logged the first data word of
  every event; for the station events that is the first four characters of the network name
  (`first word 2d313373` on the first build). Harmless with the made-up name, wrong for a
  real one. Events over 8 bytes now log 0.
- **The stress script's first version printed a wrong delay** ("event after about 1100 ms").
  It counted polls of 100 ms and ignored that each poll starts three processes on this board.
  The column is gone; the kernel line has the real time.

## Measured and REJECTED (do not retry)

- "A scan request during a connect can be accepted and reported as aborted." It hangs `iw`.
  Refuse it.
- "An address and a channel hint make the search shorter." 2477 ms with both given, the same
  as without: the library still goes through all channels when it finds nothing.
- "The frame hook delivers beacons and probe responses during a connect search." 0 frames in
  118 attempts for a name nobody answers to. Says nothing about a name that exists.
- "`esp_wifi_disconnect()` during the search is silent, so a stale event cannot follow." It
  posts WIFI_EVENT_STA_DISCONNECTED with reason 36 before it returns, 26 of 26. The driver
  takes that event before the next command.
- "`esp_wifi_internal_tx()` returns ESP_ERR_WIFI_NOT_ASSOC (0x3015) when not associated" (its
  header comment). It returned 0x3006, ESP_ERR_WIFI_STATE, 3154 times.
- "With no carrier, frames reach `ndo_start_xmit` and the driver must drop them." They do not
  reach it: the kernel has no queue attached while the carrier is off and counts the drop
  itself. The driver's own drop branch (`tx dropped`) stayed at 0.
- "The data path needs its own SRAM or DMA memory." Not for anything exercised here: skbs
  are ordinary kernel memory and the library copies on transmit.
- "The fresh-boot memory use grew by 300 kB." An artefact: `free` after three other commands
  (2792 kB used) against stage 3's `free` as the first command (2480). Measured the same
  way it is 2484.

## Measurement traps hit

- `iw dev wlan0 connect` returns 0 as soon as the request is accepted. The result comes
  later as an event; without `iw event` (or `iw dev wlan0 connect -w`) a script cannot tell
  a failed attempt from a running one. `s31conn` keeps `iw event -t` running and counts lines.
- Three `cfg rxinject 1000` commands in one shell loop produced only about 1036 answers in
  total, while the same command given three times with a pause produced 1000 each. The
  injecting command thread and the data thread share the radio CPU of a kernel without
  preemption; back to back, the data thread hardly runs, the driver's queue (32) stays
  stopped, and the answers pile up in the netdev queue (length 1000), which drops the rest.
  That place for the drops is an inference from the arithmetic (32 + 1000 + a few); busybox
  has no `tc` to read the qdisc counter. The driver lost nothing: receive 3010 of 3010, no
  frame left in a queue, memory unchanged.
- `ip -s link` does not exist in busybox. `/proc/net/dev` has the counters.
- The transmit drop column of `/proc/net/dev` counts the kernel's own drops with the carrier
  off; the driver's counters are in `wifi stat`.
- `/sys/class/net/wlan0/carrier` cannot be read while the interface is down (`Invalid
  argument`); that is the kernel's behaviour for every interface.
- `pgrep -f console-run.py` matches the shell that runs it. A wait loop built on it never
  ended and looked like a second process on the serial port; it was not.
- The first data-path run printed a usage text instead of counters (`ip -s`), so the "no
  carrier" case had to be repeated with a counter read before the forced-carrier test.

## What remains untested until a real connection is allowed

Nothing below has run, on any build:

1. The library calling `wpa_sta_connect` for an open network, and
   `esp_wifi_sta_connect_internal()` called from that hook (0 hook calls so far). Also what
   the library reports when the hook refuses (join locked and the access point exists).
2. Authentication and association frames; whether this board's transmit path works for
   anything but probe requests.
3. WIFI_EVENT_STA_CONNECTED: registering the receive callback, the BSS lookup, whether the
   frame hook delivers the access point's frame during the search, the synthesised fallback
   from `esp_wifi_sta_get_ap_info`, `cfg80211_connect_bss`, carrier on, `iw dev wlan0 link`.
4. Transmit success: `esp_wifi_internal_tx()` returning 0, the ESP_ERR_NO_MEM retry, real
   back-pressure, throughput.
5. Receive: the callback's context (direct or deferred), the buffer return, that the buffer
   really is an Ethernet frame, broadcast and multicast, large frames, aggregates.
6. Disconnect of an association: asked for locally, by the access point (deauthentication),
   beacon loss (reason 200); reconnect afterwards; interface down while connected.
7. DHCP, ARP, ICMP, TCP end to end. `esp_wifi_internal_set_sta_ip()` is not called.
8. Scan while connected. The regulatory "auto" policy taking the access point's country.
9. Every reason code except 201 and 36 (the mapping is a table, not an observation); the 20 s
   watchdog; the paths for a failing `esp_wifi_set_config` or `esp_wifi_connect`; the
   driver's -EOPNOTSUPP branch; event ring overflow; allocation failures.
10. F register handling and timing under traffic (everything on one CPU, no preemption);
    library code that ESP-IDF keeps in RAM executing from flash under load.

## The pending test: join an open network and ping (five minutes)

**Superseded (2026-12-12, stage 5 preparation).** The current procedure, for an open network
and for a WPA2-PSK network, on the image the board runs now (kernel #24), is in
`stage5-prep-wpa2.md`, "The pending test: join a network and ping". The text below is the
stage 4 version, kept as it was written; its image check (`#13`) and its `dmesg` filter no
longer fit the board. The test itself has still not been run.

Needs: an open access point of your own (a phone hotspot without a password, or a spare
router), 2.4 GHz, channel 1 to 11, with DHCP. `<NAME>` is its name, `<GW>` its address.
Board on the final image (`uname -v` shows `#13 SMP Sat Dec 12 00:16:04 MST 2026`); if not:
`tools/radio-payload/flash-radio.sh <port>`.

On the board's console (interactive, or as steps of `scripts/console-run.py <port> <log>`
with a `wait:6` after the connect and a `wait:12` after `udhcpc`):

```
dmesg -n 1
ip link set wlan0 up
echo "cfg verbose 1" > /proc/s31radio
echo "cfg join 1" > /proc/s31radio          # unlocks joining until the next boot
iw event -t > /tmp/ev.txt 2>&1 &
iw dev wlan0 scan | grep -c "SSID: <NAME>"  # 1 or more: the access point is heard
dmesg -c > /dev/null
iw dev wlan0 connect "<NAME>"
sleep 5
cat /tmp/ev.txt                             # expect: wlan0 (phy #0): connected to <address>
iw dev wlan0 link                           # expect: Connected to ..., SSID, freq
cat /sys/class/net/wlan0/carrier            # expect: 1
udhcpc -i wlan0 -n -q -t 5                  # expect: lease of <address> obtained
ip addr show wlan0
ping -c 5 <GW>                              # expect: 5 packets received
echo "wifi stat" > /proc/s31radio
dmesg | grep "glue: wpa_sta\|cfg80211: \(connect\|disconn\|tx:\|stat: \(conn\|events\|tx\|rx\)\)" > /tmp/d.txt
s31p cat /tmp/d.txt
iw dev wlan0 disconnect
sleep 1
tail -n 1 /tmp/ev.txt                       # expect: disconnected (local request)
cat /sys/class/net/wlan0/carrier            # expect: 0
ip link set wlan0 down
```

Lines that say it worked:

```
s31radio: glue: wpa_sta_connect: esp_wifi_sta_connect_internal 0 (0x0)
s31radio: cfg80211: connected after N ms: channel C, association id A, F frames heard, bss from the search
s31radio: cfg80211: stat: tx queued T, sent T, errors 0 ...
s31radio: cfg80211: stat: rx frames R (deferred D, injected 0), not connected 0, bad length 0, no memory 0 ...
s31radio: cfg80211: disconnected: reason R (...), signal S dBm, reported to cfg80211 as reason 3, locally generated
```

(R is whatever the library reports for its own leaving; 8, ASSOC_LEAVE, is the guess. 3 is
the reason `iw disconnect` gives cfg80211.)

Worth writing down from that run: `bss from the search` or `from the station's access point
record (synthesised)`; `deferred` against `rx frames` (the callback's context); the connect
time; ping times; `no-memory retries`.

If it fails, the first thing to look at:

| Symptom | Look at |
|---|---|
| `connect failed ... reason 201` | the scan count for the name; channel 12 or 13 is outside the declared range |
| `reason 210` or `211` | the access point is not open |
| `wpa_sta_connect hook calls 0` and a failure other than 201 | the library does not use the hook for open networks; the join logic in `sta_connect_w()` needs rethinking |
| `wpa_sta_connect refused` | `cfg join 1` was not given in this boot |
| `reason 2`, `202`, `203`, `4` | authentication or association did not complete: the first real transmit test. Compare with ESP-IDF on the same board (`examples/wifi/getting_started/station`, stage 0 procedure) |
| a WARN from `net/wireless/sme.c` | the BSS lookup before `cfg80211_connect_bss` |
| connected, `udhcpc` gets nothing, `tx sent` grows, `rx frames` 0 | the receive callback: registration result, `not connected` counter |
| connected, `tx errors` grow | the error code in the `tx:` line (0x101 no memory, 0x3016 transmit disallowed) |
| console stops answering | Ctrl-C, then `echo "wifi stat" > /proc/s31radio`; a reset is `esptool --after watchdog-reset` on the board's port |

After a passing run: decide the fate of the join lock, add the capture to `docs/logs/`, and
update this file's "untested" list.

## Design note for stage 5 (WPA2-PSK). Not implemented.

**Update (2026-12-12).** Option A was built and tested without a network:
`stage5-prep-wpa2.md`. Measured against the estimates below: 33 supplicant sources instead of
the 12 named here plus crypto, 51 kB of payload text (estimate 50 to 80 kB), no import beyond
five libc and FreeRTOS calls, no NVS. The note is kept as it was written.

Common to both options: the pairwise and group data encryption (CCMP) is done by the MAC
hardware and `libpp` once keys are installed with `esp_wifi_set_sta_key_internal()`; the
difference is who runs the 4-way handshake and where the passphrase lives. The crypto
callback table the library gets at init (`wpa_crypto_funcs_t`, all entries failing today) is
needed for protected management frames (AES-CMAC, CCMP for management frames) in both
options, and not for WPA2 without PMF as far as the source reading goes.

### Option A: ESP-IDF's supplicant inside the payload, PSK through cfg80211 connect

How it would work: `.connect` accepts WPA2-PSK requests (the wiphy declares CCMP and the PSK
AKM, and the extended feature `NL80211_EXT_FEATURE_4WAY_HANDSHAKE_STA_PSK`). The 256-bit PSK
arrives in `sme->crypto.psk` and goes into `wifi_config_t.sta.password` as 64 hex characters
(`wpa.c` and `libnet80211` convert that form with `hexstr2bin`; our stub of it fails and has to
be replaced by the real one in `utils/common.c`), with
`threshold.authmode = WIFI_AUTH_WPA2_PSK`. The library calls ESP-IDF's real `wpa_sta_connect`,
EAPOL frames stay inside the library (`wpa_sm_rx_eapol`), keys are installed by the
supplicant, WIFI_EVENT_STA_CONNECTED comes after the handshake. The kernel driver changes
little: the request check, the PSK, the reason codes 15, 204 and 202.

Needs from the payload:

- ESP-IDF sources compiled as stage 2 does it: `esp_supplicant/src/esp_wpa_main.c`,
  `src/rsn_supp/wpa.c`, `wpa_ie.c`, `src/common/wpa_common.c` (these four are compiled today,
  only the element parser survives the link), plus `esp_wpas_glue.c`, `esp_common.c`,
  `rsn_supp/pmksa_cache.c`, `utils/common.c`, `utils/wpabuf.c`, `utils/wpa_debug.c`,
  `port/os_xtensa.c`, `port/eloop.c`; the real callback table instead of the glue's.
- Crypto for WPA2-PSK: HMAC-SHA1 and the SHA1 PRF, PBKDF2 only if a passphrase is passed
  instead of a PSK, AES key unwrap, AES-128; for PMF also AES-CMAC and SHA-256. Three ways to
  get it: (1) ESP-IDF's default, `crypto_mbedtls.c` over mbedTLS/PSA, which is large and has
  many dependencies of its own; (2) hostap's own C implementations, which are in the ESP-IDF
  tree (`src/crypto/sha1-internal.c`, `sha1-prf.c`, `sha1-pbkdf2.c`, `aes-internal*.c`,
  `aes-unwrap.c`, `aes-omac1.c`, `sha256-internal.c`); (3) the kernel's library routines
  through a few new imports (`CONFIG_CRYPTO_LIB_SHA256` is already on, SHA1 and AES library
  code can be enabled without the crypto API).
- Size estimate, not measured: in the ESP-IDF reference build of this repo
  (`src/idf-apps/radio-ref`, default configuration with WPA3 and enterprise compiled in) the
  linked supplicant is 152 kB of text and read-only data, `libtfpsacrypto` 154 kB, `libmbedtls`
  84 kB, `libmbedx509` 20 kB. A PSK-only subset with crypto from (2) or (3) should be 50 to
  80 kB of payload text; with mbedTLS 250 kB or more. The kernel slot has 2.5 MB free either
  way. SRAM: the supplicant's state is a few kB; the pool has 95 kB free.
- Unknown until tried: the complete import list of those sources (ESP-IDF's `os.h` port,
  `eloop` on timers and the Wi-Fi task, NVS for the PMK cache), and whether the handshake's
  timers behave on our OS layer. A trial link like stage 2's first step answers the first in
  an hour.

Needs from userspace: nothing in the image can send a PSK today. `iw connect` only knows WEP
keys. Either `wpa_supplicant` (it uses the PSK offload by itself when the driver declares the
feature, and then only selects the network and passes the PSK), or a small tool of our own
(about 100 lines with the libnl that `iw` already brought in; PBKDF2 has to run somewhere), or
a private `/proc/s31radio` command taking the passphrase, which is the quickest and the least
standard.

For: the configuration Espressif ships and tests in every ESP-IDF application; EAPOL never
crosses the kernel boundary; smallest footprint at run time (no supplicant process on a
14 MB system); no private library functions beyond what ESP-IDF's own supplicant calls.
Against: two supplicants once `wpa_supplicant` is also wanted; WPA3-SAE and enterprise in
the payload need big-number and elliptic-curve code (the mbedTLS weight comes back);
roaming and policy sit in the library, outside Linux's view.

### Option B: external `wpa_supplicant`, keys installed through cfg80211

How it would work (the design of esp-hosted-ng): `wpa_supplicant` with its nl80211 driver
runs the handshake. `.connect` passes its association request elements to the library
(`esp_wifi_set_appie_internal(WIFI_APPIE_ASSOC_REQ, ...)`) and configures the station with a
dummy passphrase so that the library treats the network as protected. EAPOL frames from the
access point come out of the library through the `wpa_sta_rx_eapol` hook and go to `wlan0` as
ordinary frames of type 0x888e; `wpa_supplicant` answers through `wlan0`'s transmit path.
`.add_key`, `.del_key`, `.set_default_key` install the keys
(`esp_wifi_set_sta_key_internal`, `esp_wifi_set_igtk_internal`, then
`esp_wifi_auth_done_internal`). esp-hosted-ng's host driver goes further and implements
`.auth` and `.assoc` instead of `.connect`, with the management frames forwarded both ways;
that is needed for SAE in userspace, not for WPA2-PSK.

Needs from the payload: glue only, 2 to 4 kB: the EAPOL hook, key entry points, element
setting. All of it through private `_internal` functions of the library; the eight checked
are present in the S31 `libnet80211.a` (`esp_wifi_set_sta_key_internal`,
`esp_wifi_set_igtk_internal`, `esp_wifi_send_mgmt_frm_internal`,
`esp_wifi_set_appie_internal`, `esp_wifi_get_sta_key_internal`,
`esp_wifi_deauthenticate_internal`, `esp_wifi_get_assoc_bssid_internal`,
`esp_wifi_register_eapol_txdonecb_internal`). The reference for how to call them is the
esp-hosted-ng firmware (`src/ref/analysis/esp_hosted_ng_cmd.c`), written for other chips and
an older library; whether the S31 library behaves the same with a dummy passphrase and an
outside supplicant is unknown.

Needs from the kernel and rootfs: the cfg80211 key operations and cipher suites in the
driver (a guess: about 300 lines), `CONFIG_PACKET` (already on), no kernel crypto. Buildroot's
`wpa_supplicant` with its internal crypto: the size was not measured; expect 0.6 to 1 MB
uncompressed. The rootfs has 1.15 MB of its 4 MiB window free and four unused libnl
libraries (0.7 MB) to give back. At run time one more process, 1 to 2 MB of the 10 MB that
are free.

For: the standard Linux model (`wpa_supplicant.conf`, `wpa_cli`), WPA3 and enterprise come
from userspace later without growing the payload, the payload stays small.
Against: depends on undocumented library behaviour; EAPOL plumbing in both directions is
new and timing sensitive code; the handshake cannot be tested without the data path of
stage 4 working first; the biggest userspace addition so far.

### Recommendation

Option A for stage 5, with the crypto from hostap's own C files or the kernel library
(not mbedTLS), the PSK taken from `cfg80211`'s `crypto.psk`, and a private `/proc` passphrase
command only as the first test vehicle. Reasons: it is the path the library was built and
tested for, so the unknowns are on our side (imports, OS layer) where stage 2 showed we can
resolve them, not in private library behaviour; it reuses four source files and a callback
table the payload already carries; its payload cost is bounded and fits; and it does not
close the door on `wpa_supplicant`, which can drive it unchanged through the PSK offload when
a full supplicant is wanted. Option B becomes the better choice the day WPA3 or enterprise is
required, because doing those inside the payload means carrying mbedTLS in the kernel.

First step of stage 5 either way: the trial link of the supplicant sources, to replace the
size and import estimates above with numbers before any code is written.

## Not determined, open

- Everything in "What remains untested".
- Whether the library calls the `wpa_sta_connect` hook for open networks at all. ESP-IDF's
  supplicant handles the open case inside that hook, which suggests it does; the esp-hosted-ng
  firmware continues every connection from it. Not observed here.
- Whether `cfg80211_connect_timeout` is the best report for "no access point found" from
  `wpa_supplicant`'s point of view (it will retry on its own schedule). Only `iw` was used.
- Where exactly the answers of the back-to-back injected flood were dropped (see the traps).
- Counter updates in the data path are plain increments from two contexts; under real traffic
  some could be lost. They are diagnostics, not accounting.
- Throughput and latency of the queue-and-thread transmit design. ESP-IDF calls
  `esp_wifi_internal_tx()` directly from the network stack's task; here one more thread
  switch sits in between.
- The join lock's two halves were each seen refusing only in the driver (`-EPERM`); the
  payload half (`wpa_sta_connect refused`) cannot fire without an existing access point.
- Stage 3's open points are unchanged (hidden networks by name, more than 48 records,
  regulatory, HT and HE description of the wiphy, deinit, power save, licence).

## State of the board

Running Linux from `src/out-radio/images`: device tree at `0x300000`, xipImage at `0x500000`
(4777740 bytes, sha256 `623c0311d5e94384...`, `uname -v` `#13 SMP Sat Dec 12 00:16:04 MST
2026`), rootfs.cramfs at `0xC00000` (3043328 bytes, sha256 `33a8f3489825cbab...`), SPL and
U-Boot untouched. Reset after the last test (the kernel image was written once more for
that): shell on the USB console, `wlan0` registered and down, the Wi-Fi library not
initialised in this boot, joining locked, no address on `wlan0`.
