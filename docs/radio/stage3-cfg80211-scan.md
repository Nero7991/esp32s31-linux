# Radio stage 3: standard Linux wireless interface, scan with iw (2026-12-12)

## The question

"The radio registers with cfg80211 as a fullmac device (a wiphy and a station netdev `wlan0`),
and from the shell `iw dev wlan0 scan` (or `iw wlan0 scan`) triggers a scan through the ESP-IDF
public API and prints the BSS list (frequency, signal, capabilities). `ip link set wlan0 up` /
`down` should start/stop the Wi-Fi stack cleanly. Scan results must be delivered to cfg80211
properly (cfg80211_inform_bss with real beacon/probe-response IEs if the ESP-IDF API provides
them, otherwise synthesised from the scan record: say which and what is lost), and repeated
scans plus link up/down cycles must not leak or crash (at least 20 scans and 5 up/down cycles;
report the SRAM pool statistics before and after)." Scan only: no connect, no soft AP.

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: Linux 6.18 fork, local
branch `esp32s31-zero/radio-wip` at `de70f182d` (three commits on top of stage 2's `234c0e025`),
XIP kernel `#11 SMP Fri Dec 11 23:25:18 MST 2026`, Buildroot output `src/out-radio`, `iw` 6.9,
libnl 3.x (`libnl-3.so.200.26.0`). SPL, U-Boot and OpenSBI on the board unchanged. Libraries as
in stage 2 (ESP-IDF `2ef4b3a9`, esp32-wifi-lib `b24ed8ad`).

## The answer

Milestone reached. `wlan0` exists from boot; `ip link set wlan0 up` initialises and starts the
Wi-Fi library, `iw dev wlan0 scan` lists 12 to 18 BSS (hidden ones included) with **real information elements**, `down`
stops the library.

```
(first boot of the stage 3 image)
[    2.317361] s31radio: cfg80211: wlan0 registered on phy0, station address from eFuse
~ # ip link set wlan0 up; echo rc=$?
rc=0
[   93.911842] s31radio: cfg80211: open: esp_wifi_get_mac 0, station address equals wlan0's
[   93.915420] s31radio: cfg80211: open: esp_wifi_get_country 0: "01" start channel 1, 11 channels, max tx power 20, policy auto
(last boot, final kernel; the 18 include the results of a passive scan 20 s earlier)
~ # iw dev wlan0 scan | grep -c '^BSS'
18
~ # iw wlan0 scan | grep 'freq:\|signal:\|capability:'
	freq: 2437.0
	capability: ESS Privacy ShortSlotTime RadioMeasure (0x1411)
	signal: -30.00 dBm
	freq: 2417.0
	capability: ESS Privacy ShortPreamble ShortSlotTime RadioMeasure (0x1431)
	signal: -44.00 dBm
	...
[   98.872966] s31radio: cfg80211: scan 4: done after 2477 ms (active, channels all): frames 10 beacon 5 presp (0 called beacon by the library), kept 15 (0 weaker, 0 dropped, 15 in atomic context), bss from frames 15, malformed 0, ds channel differs 0, no channel 0
[   98.873395] s31radio: cfg80211: scan 4: records 15 of 15, 15 also seen as frames (rssi differs by at most 0, channel differs 0), 0 synthesised; sram used 32240 peak 36320, kmalloc fallback 0
```

- **Real or synthesised:** real. The library hands the driver the beacon or probe response
  body of every BSS it puts into its scan list (the supplicant hook `wpa_sta_rx_mgmt`, enabled
  with `esp_wifi_register_mgmt_frame_internal`, the mechanism of Espressif's esp-hosted-ng).
  `iw` decodes RSN, HT, HE, WPS, country, BSS load and the rest from them. In every scan with
  the hook on whose driver lines were captured (187 scans, 2562 records) each scan record had
  its frame, so the synthesised path never ran on its own; it is kept for records without a frame and can be
  forced (`cfg synth 1`), see the table below for what it loses.
- **Leaks and crashes:** none seen. One boot: 179 scans, 17 up and 16 down, 2 scans aborted by
  `down`; SRAM pool use 32240 bytes at every snapshot (peak 36688 of 131072), kmalloc fallback
  0, frames held 0, Slab 1396 to 1412 kB without a trend. No oops, WARN or payload abort in any
  run.
- **One unrelated bug found and fixed on the way:** the USB console driver could replay its
  last 4 KiB forever on this two-core chip (`docs/debugging/2026-12-12_usb-console-replay-tx-race.md`).
- Not done, by design: connect and disconnect return -EOPNOTSUPP (stage 4 fills them in),
  frames given to `wlan0` are dropped, nothing but a station scan transmits.

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local, not pushed):

| Commit | Content |
|---|---|
| `4ef93a159` | `drivers/tty/serial/esp32_acm.c`: port lock in the transmit interrupt |
| `56c35c0ba` | `esp32s31-radio.c`, `-osal.c`, `.h`: library state shared between `/proc` and the interface (`s31r_wifi_up/down`, `s31r_lock`), `wifi stop` waits for STA_STOP, frame import `s31k_scan_frame`, abortable event wait, memory counters |
| `de70f182d` | `esp32s31-radio-cfg80211.c` (new, 1070 lines), `Kconfig` (`ESP32S31_RADIO_CFG80211`), `Makefile` |

Main repo, uncommitted:

- `tools/radio-payload/glue/s31_glue.c`: `wpa_sta_rx_mgmt` hook, entry points `s31w_efuse_mac`,
  `s31w_get_mac`, `s31w_get_country`, `s31w_scan_begin`, `s31w_scan_stop`, `s31w_scan_end`,
  `s31w_scan_records`; `glue/s31_kernel.h`, `exports.txt`, `imports.txt` (`s31k_scan_frame`).
- `tools/radio-payload/kernel.config` (cfg80211 options), `sync-kernel.sh` (understands `NAME=n`).
- `configs/radio-xip-usb-console.fragment` (`BR2_PACKAGE_IW=y`, third rootfs overlay).
- `board/radio/rootfs_overlay/usr/bin/`: `s31scan` (scan and print one line per BSS without
  names), `s31p` (paced print with addresses blanked), `s31stress` (the leak test).
- `docs/radio/stage3-cfg80211-scan.md` (this file), `docs/radio/README.md`,
  `docs/logs/2026-12-12_hw-radio-stage3-cfg80211-scan.txt`,
  `docs/debugging/2026-12-12_usb-console-replay-tx-race.md`.

Build and run (after the stage 2 steps):

```
BR_OUT=out-radio BR_FRAGMENT=configs/radio-xip-usb-console.fragment \
    scripts/build.sh espressif_esp32s31_function_core_board_1_xip_nor_defconfig   # builds iw, libnl
tools/radio-payload/build.sh
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
tools/radio-payload/flash-radio.sh <port>
# on the board
ip link set wlan0 up
iw dev wlan0 scan            # long; s31scan prints a summary without names
ip link set wlan0 down
```

### Kernel configuration

Added to `tools/radio-payload/kernel.config`:

| Option | Why |
|---|---|
| `CONFIG_CFG80211=y` | `NET`, `WIRELESS`, `FW_LOADER`, `CRC32` were already on; nl80211 is part of cfg80211 |
| `CONFIG_CFG80211_CERTIFICATION_ONUS=y`, `CONFIG_CFG80211_REQUIRE_SIGNED_REGDB=n` | the signature check selects the keyring, X.509, PKCS#7, RSA and SHA-256; with it off cfg80211 pulls in **no crypto at all** (`CONFIG_KEYS`, `CONFIG_CRYPTO` stay off). The first option only exists to make the second selectable |
| `CONFIG_CFG80211_CRDA_SUPPORT=n`, `CONFIG_CFG80211_DEFAULT_PS=n` | no CRDA helper in the image; power save is off in the library |
| `CONFIG_ESP32S31_RADIO_CFG80211=y` | the driver |

Not enabled: `RFKILL` (optional for cfg80211), `CFG80211_WEXT`, `MAC80211`, `WLAN` drivers.

### Regulatory

- The wiphy declares channels 1 to 11 at 20 dBm and nothing else. That is what the library
  reports as its own setting after start: `"01"`, start channel 1, 11 channels, max tx power
  20, policy auto (ESP-IDF's default, not changed by us). Channels 12 to 14 are not declared,
  so no regulatory domain can enable them, and the per-channel 20 dBm is a ceiling.
- cfg80211 runs on its built-in world domain `00` (`iw reg get`: 2402 to 2472 MHz, 20 dBm).
  There is no `regulatory.db` in the rootfs; the two boot messages about it are expected.
- cfg80211's view has no influence on the radio in this stage: channel list and power of a
  scan are decided inside the library by its country setting. The driver passes the request's
  channel list on only to narrow a scan.
- No custom regulatory domain, no regulatory notifier, no `iw reg set` test.

### Sizes

| | Stage 2 | Stage 3 | Limit |
|---|---|---|---|
| xipImage | 4572940 | 4757260 (+184320) | 7340032 (7 MiB slot), 64.8 % |
| vmlinux text / data / bss | 3978056 / 370794 / 183120 | 4159108 / 372362 / 183312 | |
| rootfs.cramfs | 2486272 | 3043328 (+557056) | 4194304 (4 MiB window), 72.6 % |
| payload text | 525372 | 527192 | |

`net/wireless/built-in.a` is 185597 bytes of text (nl80211 alone 100911), the driver object
9056. In the rootfs: `iw` 252192 bytes, `libnl-3` 124160, `libnl-genl-3` 22164, and four libnl
libraries `iw` does not use (route 504544, nf 89312, xfrm 72020, idiag 30428; Buildroot's libnl
package installs them all).

### Memory

| Fresh boot, `free` (kB) | used | free | available |
|---|---|---|---|
| before `ip link set wlan0 up` | 2480 | 11144 | 10712 |
| interface up (library initialised and started) | 2648 | 10936 | 10512 |
| after four scans with `iw` (its pages cached: buff/cache 1068) | 2812 | 10284 | 10076 |

- Boot line: `Memory: 13732K/16384K available (3412K kernel code, 302K rwdata, 553K rodata,
  145K init, 179K bss, 2244K reserved)`. Stage 2 image: the same 13732K, with 3252K code,
  301K rwdata, 536K rodata, 178K bss. The code is in flash (XIP), so cfg80211 costs about
  2 kB of static data at boot; what it allocates afterwards was not measured separately. A
  fresh-boot `free` of the stage 2 image was not taken, so there is no before/after pair.
- SRAM pool (131072 bytes): 30240 after init, 32240 after start and after every scan, peak
  36688. Same as stage 2. kmalloc fallback: 0 allocations.
- kmalloc use of the driver: the wiphy and netdev at boot; per scan one copy of one frame per
  BSS (55 to 518 bytes in the one scan logged frame by frame; at most 96 frames of at most
  1024 bytes) and a 48-record
  array (2112 bytes), all freed before the scan is reported. Stacks as in stage 2 plus the
  `s31r/cfg` thread (kernel stack, and a 32 KiB kmalloc stack only while a command runs).
- Slab (`/proc/meminfo`): 1288 kB before up, 1332 after up, 1380 to 1428 during the tests.

## How it works

### Scan results: ESP-IDF to cfg80211

Path used (real frames). One call of the hook per BSS and scan:

| cfg80211 field | Source |
|---|---|
| BSSID | hook argument `sender` |
| channel | hook argument `channel`, 1 to 11 mapped to 2412 + 5(n-1) MHz; cfg80211 also reads the DS element (never differed) |
| signal (mBm) | hook argument `rssi` (dBm, signed) times 100; equal to the record's `rssi` in every scan |
| TSF, beacon interval, capability | first 12 bytes of the frame body the hook delivers |
| information elements | the rest of the body, unchanged, after a check that the element chain ends exactly at the frame end (0 malformed) |
| frame type | beacon if the body has a TIM element, else probe response. **Not** the hook's `type` argument, which was 5 (probe response) for every frame, including all 18 of a passive scan |
| time of reception | `ktime_get_boottime_ns()` in the hook |

What this path still loses: the library calls the hook once per BSS and scan (the driver's
"weaker duplicate" counter stayed 0 in all 187 scans), so cfg80211 gets either the beacon or the probe response
of a BSS in one scan, not both; frames over 1024 bytes and more than 96 per scan would be
dropped (not seen: the largest was 518 bytes, the most 18); the hook's `current_tsf` argument is
ignored.

Fallback (record only), used for a `wifi_ap_record_t` whose BSSID had no frame, and for every
record with `echo "cfg synth 1" > /proc/s31radio`:

| Element | From the record | Invented or lost |
|---|---|---|
| SSID | `ssid` | |
| DS parameter | `primary` | |
| capability | ESS; Privacy if `authmode` is not open | every other bit lost (short preamble, short slot, QoS, radio measurement) |
| supported rates | `phy_11b`, `phy_11g` choose the sets | the rates themselves are the usual 11b and 11g sets, not the AP's |
| RSN, WPA | `authmode` chooses the AKM (PSK, 802.1X, SAE, OWE, mixed), `pairwise_cipher` and `group_cipher` the suites | RSN capability field invented (0, MFP capable or required by mode); PMKID, group management cipher lost; WAPI, DPP and "unknown" give no element |
| HT capability, HT operation | present if `phy_11n`; primary channel and `second` (40 MHz above or below) | all capability bits zero except MCS 0 to 7; the AP's real stream count, SGI, LDPC lost |
| beacon interval, TSF | | 100 and 0 |
| HE, WPS, country, BSS load, vendor elements, everything else | `phy_11ax` and `wps` are known but not expressed | lost |

Measured difference: the same neighbourhood gives 455 lines of `iw` output from records and
about 1700 to 2050 from frames.

### Scan request mapping

| nl80211 request | `wifi_scan_config_t` |
|---|---|
| wildcard SSID (plain `iw scan`) | active scan, no SSID |
| no SSID (`iw scan passive`) | `WIFI_SCAN_TYPE_PASSIVE` (5.1 s for 11 channels against 2.5 s active) |
| one SSID (`iw scan ssid NAME`) | `ssid` (wiphy advertises `max_scan_ssids = 1`) |
| channel list (`iw scan freq ...`) | `channel_bitmap.ghz_2_channels`; all 11 channels means "library default" (153 ms for one channel, 264 ms for two) |
| extra IEs | not supported (`max_scan_ie_len = 0`) |
| always | `show_hidden = true` (cfg80211 shows hidden networks; this is why the count is 12 to 18 here against 8 to 11 for `/proc/s31radio`'s `wifi scan`) |
| flush (`iw scan flush`) | cfg80211's own feature, works |

### MAC address

Read from eFuse at boot through the payload (`esp_efuse_mac_get_default` in the glue, the same
function the library's `_read_mac` uses) and given to `wlan0` and `wiphy->perm_addr`. At every
`up` the driver compares it with `esp_wifi_get_mac(WIFI_IF_STA)` and logs only "equals" or
"DIFFERS"; it was equal in all 18 opens whose log was captured. The address is never written to the kernel log; `ip link`
and `iw dev` show it, so console captures need the usual blanking (`s31p` does it on the board).

### Contexts and locking

- cfg80211 callbacks (`.scan`, `.abort_scan` under the wiphy mutex; `ndo_open`, `ndo_stop`
  under rtnl) never call the payload. They queue a command for one kernel thread, `s31r/cfg`,
  bound to the radio CPU (CPU 1). It runs each command as a radio task (`s31k_run`: F
  registers handled, 32 KiB stack) with `s31r_lock` held, the mutex `/proc/s31radio` commands
  also take. So the library sees one caller at a time.
- The command thread takes neither rtnl nor the wiphy mutex; `ndo_open` and `ndo_stop` wait
  for their command (30 s limit), `.scan` returns at once.
- Scan: `esp_wifi_scan_start(cfg, false)`, then the thread waits for `WIFI_EVENT_SCAN_DONE`
  (posted by the library's task through the OS adapter's event hook), the abort bit, or 15 s.
  Then it unregisters the frame hook, gives the collected frames to cfg80211, reads the scan
  records (which frees the library's list; done after an abort too), and calls
  `cfg80211_scan_done()`.
- Frames arrive in atomic context (all of them: "in atomic context" equals the frame count in
  every scan). The hook only copies the frame (`GFP_ATOMIC`) into a list under a spinlock, one
  entry per BSS and type, strongest kept.
- Abort (`iw dev wlan0 scan abort`): sets a bit and wakes the thread, which calls
  `esp_wifi_scan_stop()`. The library posts SCAN_DONE with status 1 from inside that call;
  what was found until then is delivered and the scan is reported as aborted (790 ms in the
  test, 11 BSS delivered).
- Interface down during a scan: `ndo_stop` sets the same bit, then queues the stop command
  behind the scan. cfg80211 gets the aborted scan before `ndo_stop` returns, so its own
  "scan not finished at NETDEV_DOWN" warning does not fire (tested twice: 834 and 827 ms).
- Second scan request while one runs: refused by cfg80211 before the driver is asked
  (`Resource busy (-16)`); the driver has the same check.
- `/proc/s31radio` keeps working. While `wlan0` is up it accepts `wifi scan` and `wifi stat`
  and refuses `wifi init/start/stop/all` with EBUSY; while down everything works as in stage 2,
  and a later `up` only does the steps not yet done. New: `cfg synth 0|1`, `cfg verbose 0|1`,
  and `wifi stat` prints two interface lines.
- Link down is `esp_wifi_stop()` only. `esp_wifi_deinit()` is still never called (task deletion
  is not implemented in the OS layer); `up` after `down` is `esp_wifi_start()` (71 to 76 ms from "stop returned"
  to "start returned" in the five cycles of the first stress run).

## Procedure

1. Read esp-hosted-ng (`legacy/fg-ng`): firmware `cmd.c` (`process_start_scan`,
   `sta_rx_probe`), host `esp_cmd.c` (`process_scan_result_event`), `esp_cfg80211.c`
   (`esp_add_wiphy`). Check with `nm` that the S31 `libnet80211.a` has
   `esp_wifi_register_mgmt_frame_internal`, and in ESP-IDF's `esp_wifi_driver.h` that
   `wpa_sta_rx_mgmt` has the signature the glue's table uses.
2. Build both result paths at once, with counters that compare them in every scan (records
   against frames: count, RSSI, channel), so the first run says whether the hook is complete.
3. Kernel config with `olddefconfig`, check that no crypto option appeared.
4. Boot, `iw phy`, `iw dev`, before touching the radio.
5. One step at a time with the log read back: `up`, scan with the driver's verbose option
   (one line per record and per frame, no names), then passive, one channel, a directed scan
   for a name that does not exist, connect stub, a second trigger, abort, down during a scan.
6. Compare frame types against scan type: a passive scan cannot produce probe responses.
   Count TIM elements in the `iw` output of a passive and of an active scan.
7. Stress (`s31stress`): 20 scans, 5 down/up cycles (one with a scan in flight), 20 scans,
   with `wifi stat`, `free` and `/proc/meminfo` between the rounds; then 60 / 10 / 60 in the
   same boot.
8. Records-only mode on a fresh boot (see the trap about stale entries).
9. `/proc/s31radio` regression with the interface up and down.

## Evidence

Driver lines and helper output of every step: `docs/logs/2026-12-12_hw-radio-stage3-cfg80211-scan.txt`.
Raw console captures, including one complete `iw` output with names: `out/stage3/` (not in git).

`iw phy` (shortened):

```
Wiphy phy0
	max # scan SSIDs: 1
	max scan IEs length: 0 bytes
	Supported interface modes:
		 * managed
	Band 1:
		Capabilities: 0x00
			HT20
		HT TX/RX MCS rate indexes supported: 0-7
		Bitrates (non-HT): 1.0 2.0 5.5 11.0 6.0 9.0 12.0 18.0 24.0 36.0 48.0 54.0 Mbps
		Frequencies:
			* 2412.0 MHz [1] (20.0 dBm)
			...
			* 2462.0 MHz [11] (20.0 dBm)
	Supported commands:
		 * connect
		 * disconnect
```

One BSS of an active scan as `iw` prints it (names and identifiers redacted, shortened):

```
BSS xx:xx:xx:xx:xx:xx(on wlan0)
	TSF: 2499571838161 usec (28d, 22:19:31)
	freq: 2412.0
	beacon interval: 100 TUs
	capability: ESS Privacy ShortSlotTime APSD RadioMeasure (0x1c11)
	signal: -47.00 dBm
	last seen: 20 ms ago
	Information elements from Probe Response frame:
	SSID: <redacted>
	Supported rates: 6.0* 9.0 12.0* 18.0 24.0* 36.0 48.0 54.0
	DS Parameter set: channel 1
	Country: US	Environment: bogus
		Channels [1 - 11] @ 30 dBm
	RSN:	 * Version: 1
		 * Group cipher: CCMP
		 * Pairwise ciphers: CCMP
		 * Authentication suites: PSK
		 * Capabilities: 16-PTKSA-RC 1-GTKSA-RC (0x000c)
	BSS Load:
		 * station count: 1
	HT capabilities:
		Capabilities: 0x11ed
		HT RX MCS rate indexes supported: 0-31
	HT operation:
		 * primary channel: 1
	HE capabilities:
		HE MAC Capabilities (0x000512181000):
		HE PHY Capabilities: (0x202002c00f03951800cc00):
	WMM:	 * Parameter version 1
	WPS:	 * Version: 1.0
```

The same kind of BSS from a record only (`cfg synth 1`, fresh boot):

```
	TSF: 0 usec (0d, 00:00:00)
	freq: 2437.0
	beacon interval: 100 TUs
	capability: ESS Privacy (0x0011)
	signal: -30.00 dBm
	Supported rates: 1.0* 2.0* 5.5* 11.0* 6.0* 9.0 12.0* 18.0
	DS Parameter set: channel 6
	Extended supported rates: 24.0* 36.0 48.0 54.0
	RSN:	 * Version: 1
		 * Group cipher: CCMP
		 * Pairwise ciphers: CCMP
		 * Authentication suites: PSK
		 * Capabilities: 1-PTKSA-RC 1-GTKSA-RC (0x0000)
	HT capabilities: (all zero, MCS 0-7)
	HT operation: primary channel: 6, no secondary
[   40.520595] s31radio: cfg80211: scan 1: records 12 of 12, 0 also seen as frames (...), 12 synthesised; sram used 32240 peak 35552, kmalloc fallback 0
```

Frame type against scan type (final kernel):

```
[   71.677369] ... scan 2: done after 5117 ms (passive, channels all): frames 18 beacon 0 presp (0 called beacon by the library), kept 18 ...
[   90.972640] ... scan 3: done after 2479 ms (active, channels all): frames 6 beacon 7 presp (0 called beacon by the library), kept 13 ...
```

and on the first build, which trusted the argument: passive scan "frames 0 beacon 18 presp",
while `iw` showed a TIM element in 17 of 17 BSS of a passive scan and in 8 of 15 of an active one.

Variants:

```
$ s31scan wlan0 freq 2437          scan 3: done after 153 ms (active, channels listed): ... records 3 of 3
$ s31scan wlan0 freq 2412 2462 ssid s31-no-such-network
                                   scan 4: done after 264 ms (directed, channels listed): ... records 0 of 0
$ iw dev wlan0 connect s31-no-such-network       command failed: Not supported (-95)
$ iw dev wlan0 scan trigger; iw dev wlan0 scan trigger
                                   command failed: Resource busy (-16)
$ iw dev wlan0 scan trigger; usleep 600000; iw dev wlan0 scan abort
[  230.197261] s31radio: event WIFI_EVENT id 1, 8 bytes, first word 00000001
[  230.229150] s31radio: glue: esp_wifi_scan_stop 0 (0x0)
[  230.243762] s31radio: cfg80211: scan 6: ABORTED after 790 ms (active, channels all): ... kept 11 ...
$ ip link set wlan0 down; iw dev wlan0 scan      command failed: Network is down (-100)
$ echo 'wifi stop' > /proc/s31radio  (wlan0 up)  sh: write error: Resource busy
$ echo 'wifi scan' > /proc/s31radio  (wlan0 up)  wifi: scan returned 0 (0x0) after 2480 ms, 11 access points
```

Stress, `s31stress 20 5` from a fresh boot (46 scans: 45 done in 2475 to 2484 ms, 1 aborted by
`down`; per scan 12 to 15 BSS; every `iw` exit 0):

| Snapshot | SRAM used / peak | kmalloc fallback | frames held | Slab kB | MemFree kB | MemAvailable kB |
|---|---|---|---|---|---|---|
| interface up, before | 32240 / 32560 | 0 | 0 | 1380 | 10604 | 10208 |
| after 20 scans | 32240 / 35936 | 0 | 0 | 1420 | 10140 | 9896 |
| after 5 down/up cycles | 32240 / 35936 | 0 | 0 | 1428 | 10268 | 10024 |
| after 20 more scans | 32240 / 36064 | 0 | 0 | 1412 | 10180 | 9936 |

`s31stress 60 10` in a boot that had already done 48 scans (131 more scans: 130 done in 2476 to
2484 ms, 1 aborted; 12 to 16 BSS):

| Snapshot | SRAM used / peak | kmalloc fallback | frames held | Slab kB | MemFree kB | MemAvailable kB | tmpfs (shared) kB |
|---|---|---|---|---|---|---|---|
| before | 32240 / 36688 | 0 | 0 | 1396 | 10048 | 9852 | 72 |
| after 60 scans | 32240 / 36688 | 0 | 0 | 1408 | 9972 | 9776 | 84 |
| after 10 down/up cycles | 32240 / 36688 | 0 | 0 | 1396 | 10004 | 9808 | 108 |
| after 60 more scans | 32240 / 36688 | 0 | 0 | 1412 | 9836 | 9640 | 136 |
| `free` once the script had printed its file and exited | | | | | 10016 | 9820 | 136 |

```
[  743.904592] s31radio: cfg80211: stat: wlan0 up, opens 17 stops 16, scans 179 (ok 177, aborted 2, not started 0), scan pending 0
[  743.904687] s31radio: cfg80211: stat: frames received 2429, held now 0, bss reported from frames 2429, synthesised 14, tx dropped 0
```

Reading of the free-memory columns: from first to last line MemFree fell 32 kB and
MemAvailable 32 kB while the test's own log file in tmpfs grew 64 kB. The SRAM pool and the
slab total show no growth. A leak smaller than a few kB per hundred scans would not be visible
in these numbers.

Records against frames, all 187 captured scans with the hook on (both builds, five boots, 2562
records): every record also seen as a frame, RSSI difference 0, channel difference 0, 0
malformed element chains, 0 frames dropped, 0 weaker duplicates, 0 synthesised. Two more scans
ran with the hook off (`cfg synth 1`: 14 and 12 records, all synthesised). Another 76 scans on
the final kernel (the console test) were only checked through `s31scan`'s summary, not through
the driver's lines.

## Measured and REJECTED (do not retry)

- "The public scan record is all ESP-IDF gives, so elements must be synthesised" (the study's
  stage 3 text left it open). The management frame hook delivers the complete body. Synthesis
  is only the fallback.
- "The hook's `type` argument tells beacons from probe responses." It was 5 for all frames;
  a passive scan then looks like 18 probe responses. Use the TIM element.
- "Promiscuous mode is needed to see beacons." Not used.
- "cfg80211 needs crypto (the study expected growth from it)." Only with the signed
  regulatory database, which is off: no `CRYPTO`, no `KEYS`.
- "The kernel slot or the rootfs window must grow." 64.8 % and 72.6 % used.
- "Scan completion needs polling." `WIFI_EVENT_SCAN_DONE` arrives through the adapter's event
  hook, also after `esp_wifi_scan_stop()` (status 1).
- "The frame hook changes what the library keeps." The two scans with the hook off returned
  14 and 12 records, inside the 12 to 16 seen with it on. Two scans only; the contents were
  not compared record by record.
- "Frames can be handed to cfg80211 from the hook." Every call came in atomic context; the
  driver copies and delivers later from its thread.
- "The console flood is a crash caused by the new driver." It was the serial driver's
  transmit race, see the debugging record.

## Measurement traps hit

- **Stale entries hide the records-only path.** cfg80211 keeps the probe response elements of
  a BSS when a later report of unknown type arrives, and `iw` prefers them, so after earlier
  real scans a `cfg synth 1` scan still printed HE and WPS for most BSS, even with
  `scan flush` (flush only drops entries the new scan did not refresh). The clean comparison
  needs a fresh boot with `cfg synth 1` set before the first scan.
- **A `/proc/s31radio` write pins the shell to CPU 0** for the rest of its life. The first
  three test runs began with one and therefore never hit the console race; the fourth did not
  and produced a 153 MB capture. `scripts/console-run.py` has no size limit.
- "Quiet for 1.5 s" is over while a scan (2.5 s, silent) still runs; the runner then types the
  next command into the running one. Commands are not lost, they run later, which shifts
  every later answer. Use explicit `quiet:N` or `wait:N` steps longer than the scan.
- `s31p dmesg | grep ...` paces all of dmesg before grep sees it and the step times out half
  way. Filter into a file first, then print the file with `s31p cat`.
- The scan counts are not comparable with stage 2 without care: `iw` scans include hidden
  networks (`show_hidden`), `/proc`'s `wifi scan` does not (9 to 11 in the same minutes).
- `iw` exit codes look odd in `echo rc=$?` (161 for -95, 240 for -16, 156 for -100): they are
  the low byte of the negative errno.
- `iw dev wlan0 disconnect` returns 0: cfg80211 answers itself when not connected, the stub
  is not reached. The connect stub is.
- MemFree moves by about 100 kB between identical snapshots (page cache of `iw`, the test's
  tmpfs file, transient processes). Read the trend, the SRAM pool and the slab line instead.
- Load average shows about 2.7 with the radio idle: the stage 2 timer and Wi-Fi tasks wait in
  uninterruptible sleep, which counts as load. It is not CPU use.
- The image is rebuilt by `sync-kernel.sh` before an overlay file created a moment later is
  in it; check the target directory for the file, not only the image time.

## Not determined, open

- Whether the frame hook, once other subtypes are registered for connecting (stage 4), still
  behaves like this, and whether cfg80211 needs both beacon and probe response of the BSS it
  connects to.
- A directed scan was only tried with a name that does not exist (0 results, as expected).
  Finding a hidden network by name was not tested.
- Environments with more than 48 records or 96 frames per scan, or frames over 1024 bytes:
  the limits were never reached; the excess would be dropped silently apart from a counter.
- The HT description of the wiphy (20 MHz, MCS 0 to 7, no SGI) is a cautious guess, HE is not
  declared at all, although the chip does 11ax. Nothing uses it yet.
- `iw reg set`, regulatory hints, country elements from access points: not tested. The
  library's policy is "auto", which only matters once connected.
- Error paths not exercised: command timeout (30 s), scan timeout (15 s), no SCAN_DONE after
  `esp_wifi_scan_stop`, allocation failures, `esp_wifi_scan_start` failing.
- A `/proc/s31radio` command that outlives its 45 s writer timeout (`wifi scan x25`) releases
  the mutex while its thread still runs; an interface command could then run in parallel.
  Pre-existing, now more exposed.
- `wlan0` up at the moment of a `/proc` stage 1a `phy` command: not tried, should not be.
- Whether anything is transmitted correctly: as in stage 2, nothing distinguishes probe
  responses provoked by our probe requests from ones other stations provoked. 5 to 7 probe
  responses per active scan and none in a passive scan is consistent with our requests being
  answered, not proof.
- Same-hour comparison with ESP-IDF, deinit, power save, calibration storage: unchanged from
  stage 2.
- The four unused libnl libraries (about 700 kB uncompressed) could be removed from the rootfs.
- rfkill, wireless extensions, scheduled scan, more than one interface: not provided.
- Licence question of the linked image: unchanged.

## State of the board

Running Linux from `src/out-radio/images` written with `flash-radio.sh`: device tree at
`0x300000`, xipImage at `0x500000` (4757260 bytes, sha256 `4ba26980e0a39496...`, `uname -v`
`#11 SMP Fri Dec 11 23:25:18 MST 2026`), rootfs.cramfs at `0xC00000` (3043328 bytes, sha256
`5d2497c5b4fd54b9...`), SPL and U-Boot untouched. Reset after the last test: shell on the USB
console, `wlan0` registered and down, radio idle until `ip link set wlan0 up` or a
`/proc/s31radio` command. The stage 2 images were overwritten in `src/out-radio/images`; the
hello-python image is still in `src/buildroot/output/images/s31_full_flash.bin`.
