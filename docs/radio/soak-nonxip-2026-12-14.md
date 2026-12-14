# Soak of the non-XIP radio kernel, 2026-12-14

Board: Waveshare ESP32-S31-Zero N32R32 (chip revision v0.0), non-XIP radio kernel
`#35 SMP Mon Dec 14 01:39:19 MST 2026` (kernel in PSRAM, megapage linear mapping; images in
`src/known-good-32m-nonxip-1/`), 32 MB flash layout. Joined by the stored network at boot:
WPA2-PSK/CCMP, 2437 MHz, signal -17 to -20 dBm, so the driver's cap close to the access
point held the transmit power at 5 dBm for the whole run. Wi-Fi power save off. Peer:
`scripts/soak-server.py` on a workstation that is itself a Wi-Fi station of the same access
point. Bluetooth: passive LE scans through `hci0` only.

Purpose: the kernel had a 30 minute acceptance run only
(`docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md`, section of 2026-12-14). This is
the mix of the soak of 2026-12-13 (`soak-wifi-bt-2026-12-13.md`) on it, with a fork/exec
load added, for 2 h 49 min of load in one boot.

Raw record: `docs/logs/2026-12-14_hw-soak-nonxip.txt` (every line the scripts printed, the
driver's counters before and after). Times are the logging host's, UTC-7.

## Result

- **No hang, oops, BUG, warning or RCU stall.** The console (log level 7, logged for the
  whole run) carries no kernel message other than the driver's own. The hang watchdog
  (`scripts/hang-capture.sh`, 12 s without a ping reply or fault text) never fired; no
  reset, no JTAG capture, nothing flashed. Uptime at the end 3 h 02 min.
- **No failed transfer** (5,524 of 5,524, every one full length), **no disconnect**
  (`disconnected 0`, carrier 1 in all 168 samples), three group rekeys under load survived,
  **no missed Bluetooth wake target** (3,819 wakes, 0 missed, 0 rescued), no failed BLE
  scan, HCI command, Wi-Fi scan or `python3` start.
- **One thing that is not clean: 76 frames were dropped by the driver on transmit** (out of
  1.42 million) in the two phases with transfers back to back, each after the 150 to 300 ms
  wait for a library transmit buffer ran out (`esp_wifi_internal_tx` 0x101). TCP repaired
  all of them. Same cause as the notices of question 2.
- **No pause of about 10 s.** The longest silence seen from any side is 3.8 s (a Wi-Fi scan).
- MemAvailable does not trend down; idle after the run equals idle before it within 20 kB.

## What ran

One script on the board, `tools/soak/soak-mixed.sh` (new; it runs the existing
`soak-cycle.sh`, `soak-harsh.sh` and `execloop.sh` and adds the sampling), started over ssh;
`scripts/serial-log.py` as the only process on the USB console; `ping -D -i 1` from the
workstation; the watchdog with a copy of `scripts/jtag-capture.sh` whose stack translation is
set for this kernel (physical = virtual - 0x70000000; one test halt before the run worked).

| Phase | Time | Pattern |
|---|---|---|
| a | 02:35:22 to 04:05:31 (90 min) | `soak-cycle.sh` mode a: per cycle ten pings to the gateway, a 2 MB download, a 531 kB upload; a 25 s passive BLE scan started first in every second cycle |
| b1 | 04:05:33 to 04:38:38 (33 min) | `soak-harsh.sh` part 1: downloads and uploads back to back, 25 s BLE scans back to back |
| b2 | 04:38:39 to 05:11:39 (33 min) | `soak-harsh.sh` part 2: transfers back to back; per round `s31bt down`, `s31bt up`, 20 scans of 100 ms, one scan of 3 s |
| closing | 05:15:09 to 05:27:48 (12 min) | as a, to compare the end of the run with its start |

Next to the phases, all the time:

- fork/exec load: `execloop.sh` (`/bin/true` back to back), 5 minutes on and 5 minutes off,
  so that throughput is measured with and without it;
- every 49 to 53 s: `python3 -c pass`, then `iw dev wlan0 scan`;
- once a minute a sample line: die temperature, cooling state, MemAvailable, MemFree, Slab,
  Shmem, use of `/tmp`, signal, carrier, the driver's counters (`bt stat`, `wifi stat`);
  the temperature was looked at every 5 s with a stop above 90 C (never reached);
- a ping to the gateway every second from the board (see "Not covered" for its gap).

A three minute dry run of the script (one minute per phase) ran in the same boot before the
soak, from uptime 311 s; the soak started at uptime 557 s. Counters below are differences
over the soak unless they say "since boot".

## Totals

| | a | b1 | b2 | closing | all |
|---|---|---|---|---|---|
| Cycles, scans or rounds | 279 cycles | 70 scans | 171 rounds | 38 cycles | |
| Downloads + uploads (2 MB + 531 kB each pair) | 279 + 279 | 1,229 + 1,229 | 1,216 + 1,216 | 38 + 38 | 5,524 |
| Transfers failed | 0 | 0 | 0 | 0 | 0 |
| Data moved, MB (10^6 bytes, server's count) | 706 | 3,111 | 3,078 | 96 | 6,991 |
| Pings to the gateway in the cycles, lost | 13 of 2,790 | - | - | 0 of 380 | |
| BLE scans (controller wakes) | 139 of 25 s | 70 of 25 s | 3,420 of 100 ms, 171 of 3 s | 19 of 25 s | 3,819 wakes |
| Wake targets missed / rescued | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| BLE scans or HCI commands failed | 0 | 0 | 0 | 0 | 0 |
| BLE reports per scan, median (min to max) | 1,106 (807 to 1,375) | 930 (782 to 1,042) | 110 per 3 s (37 to 179) | 1,161 (862 to 1,235) | |
| Advertisers per scan | 36 to 66 | 35 to 61 | 20 to 47 | 39 to 60 | |
| Disconnects | 0 | 0 | 0 | 0 | 0 |
| Transmit frames dropped (`errors`) | 0 | 57 | 19 | 0 | 76 of 1,421,442 |
| Waits for a transmit buffer | 15,777 | 117,152 | 117,492 | 2,066 | 252,487 |
| Pool misses (`misses`) | 2,839 | 42,220 | 33,523 | 544 | 79,126 |
| of them served by `kmalloc` (`overflow`) | 1,832 | 12,385 | 16,526 | 343 | 31,086 |
| of them refused (the notice of question 2) | 1,007 | 29,835 | 16,997 | 201 | 48,040 |
| Die temperature, C, median (min to max) | 58.1 (54.2 to 60.7) | 63.4 (59.9 to 66.0) | 64.7 (62.9 to 66.4) | 56.6 (54.2 to 61.2) | 54.2 to 66.4 |
| Cooling state | 0 | 0 | 0 | 0 | 0, never set |
| MemAvailable, kB, median (min to max) | 16,872 (14,900 to 17,904) | 16,140 (15,444 to 16,800) | 16,002 (14,732 to 16,624) | 16,336 (15,144 to 17,500) | |
| Slab, kB, median (min to max) | 2,020 (1,992 to 2,132) | 2,088 (2,032 to 2,192) | 2,084 (2,052 to 2,216) | 2,040 (2,004 to 2,100) | |
| Signal, dBm | -20 to -17 | -20 to -17 | -19 to -17 | -18 to -17 | |

Other counts over the whole run:

- Fork/exec load: 17 bursts of 300 s, 174,730 processes (about 13,000 per burst in phase a
  and the closing phase, about 6,300 in b1 and b2 where both CPUs were already busy).
- `python3 -c pass`: 193 runs, all exit 0; 1.1 to 7.3 s (median 2.2 s in phase a; slower
  when it competes with the exec loop and the transfers).
- Wi-Fi scans: 193 from the script, all with results (9 to 26 BSS, 2.3 to 4.3 s each);
  driver since boot: `scans 204 (ok 204, aborted 0, not started 0)`.
- `hci0` down and up: 171 times each, all ok.
- Group rekeys: 03:09:4x (phase a), 04:09:4x (b1, uploads back to back), 05:09:4x (b2):
  `EAPOL-Key frames received 5, sent 5, keys installed 5` since boot, no disconnect. This is
  the case that disconnected the station on 2026-12-13 before its fix.
- Radio heap: back to 70,672 bytes in use at the end of every phase (70,464 before the run),
  peak 130,976 of 131,072; `kmalloc overflow ... 0 bytes live` at the end.
- Workstation ping: 10,371 replies, 2 missing (04:52:05, 05:00:10, single ones in b2);
  median 18 ms, 99th percentile 2,516 ms, maximum 3,841 ms.
- Wi-Fi library messages on the console in the whole run: six (one `m f null`, one
  `<ba-del>idx:2, tid:2`, four `m f probe req l=0` within a second at 04:55:35). No
  consequence seen.

## The four questions

### 1. Hang, oops, warning, RCU stall, failed transfer, disconnect, missed wake target

None. Raw, since boot, at the end:

```
s31radio: bt: lp timer: wake waits 3950, targets missed 0, rescued 0 in 0 tries, not rescued 0, rescue on
s31radio: cfg80211: stat: connection state 2, library active, carrier 1, join allowed; connects 1 (ok 1, failed 0, cancelled 0, watchdog 0) ...; disconnects 0, reported 0
s31radio: cfg80211: stat: events connected 1 disconnected 0 (stale 0, lost 0, pending 0), last reason 0
s31radio: cfg80211: stat: tx queued 1469472, sent 1469395 (1227362 in batches), errors 77 (last 0x101), waits for a buffer 263181, queue stops 30249, purged 0, in queue 0
s31radio: cfg80211: stat: rx frames 4260274 (polls 828517, injected 0), not connected 0, bad length 0, no memory 0, queue full 0, in queue 0
```

The console log of the run has 46,563 lines; apart from the scripts' lines they are all from
`s31radio` plus the kernel's rate limit notices for it. A search for `Oops`, `BUG`,
`WARNING`, `rcu`, `stall`, `Unable to handle`, `panic`, `Call Trace`, `lockup`,
`allocation failure`, `Out of memory` and `segfault` finds nothing.

What did fail: 76 frames dropped on transmit (57 in b1, 19 in b2, 1 more in the dry run
before the soak, which is the one logged as
`tx: frame of 1514 bytes not sent, esp_wifi_internal_tx 0x101`). The driver retries a frame
for 150 to 300 ms while the library has no transmit buffer and then gives up
(`s31c_tx_one()`, `S31C_TX_RETRIES`). No transfer failed or was short because of it. The
30 minute acceptance run on this kernel had `errors 0` with the same transfers back to back
but with a 10 s BLE scan once every 28 s; here b1 kept a BLE scan running all the time.

The 13 lost gateway pings of phase a are in 8 cycles, and in each of them a Wi-Fi scan of
the side loop ended 1 s before the end of the cycle: the scan (2.3 to 4.3 s away from the
channel) fell on the last pings and the download. The board's own gateway ping lost 2 in
a row once (04:09:06, b1), and the 2 missing workstation pings are single ones in b2.

### 2. `internal SRAM exhausted` notices

Rate over the soak: **48,040 refused allocations in 6,991 MB, 6.9 per MB**, very uneven by
phase:

| | a | b1 | b2 | closing | all | acceptance run of `#35` (30 min) |
|---|---|---|---|---|---|---|
| Refused allocations | 1,007 | 29,835 | 16,997 | 201 | 48,040 | 1,598 |
| MB moved | 706 | 3,111 | 3,078 | 96 | 6,991 | 3,171 |
| Refused per MB | 1.4 | 9.6 | 5.5 | 2.1 | 6.9 | 0.5 |

The count is the driver's (`misses` minus `kmalloc overflow` in `wifi stat`), not the number
of lines in `dmesg`: the message is rate limited (`pr_err_ratelimited`, 10 lines per 5 s).
The console shows 4,996 lines (0.71 per MB) and 366 `s31k_malloc: N callbacks suppressed`
notices that add up to 43,223, together 48,219, which agrees with the counter (48,040 plus
what the dry run left to be reported). The count of such lines in `dmesg` on the board, as
sampled once a minute, is of no use over hours: the ring buffer holds 64 KB and the sample
read 0 to 225. The acceptance record's "570 lines" is the rate limited figure too; its
counters give the 1,598 in the table.

What the notice means, from `s31k_malloc()` in
`drivers/platform/espressif/esp32s31-radio-osal.c`: the radio libraries allocate from a
131,072 byte pool in internal SRAM. When the pool cannot serve a request (`misses`), an
ordinary request falls over to `kmalloc` (`kmalloc overflow`, harmless, and 0 bytes of it
were live at the end), but a request that the library marked as internal-only
(`malloc_internal`, `calloc_internal`, `zalloc_internal` of the Wi-Fi OS adapter in
`tools/radio-payload/glue/s31_glue.c`, and every `heap_caps_malloc` of the Bluetooth
controller in `glue/bt/s31_bt_rtos.c`) gets NULL and this line. So the notice is a refused
allocation, not the overflow into `kmalloc`; the acceptance record describes it as the
overflow, which the source does not bear out.

4,957 of the 4,996 lines ask for 1,702 bytes, which is the size of one Wi-Fi frame buffer;
the others ask for 260 (29 lines), 1,633 (4), 236 (3), 1,614 (2) and 184 bytes (1), all in
b1 and b2. The library is closed, so which call asks is inferred: the counter rises with
uploads, the driver's `waits for a buffer` rises with it (252,487), and when the wait runs
out the frame is dropped with 0x101 (no memory). So the usual consequence is a transmit
frame that waits 0.5 to 1 ms and is offered again, and the rare one (76 times) a dropped
frame. `rx frames ... no memory 0`: nothing was counted as lost on receive. The pool is
70 KB in use at rest (36 KB of it the Bluetooth controller's) and peaks at 130,976: it is
simply full while a transfer runs, and fuller when a BLE scan runs at the same time, which
is why b1 has seven times the rate of phase a.

Not measured, as instructed: the same figure on the XIP kernel `#18`.

### 3. Throughput and the 10 s pauses

Phase a, 279 cycles, timed on the board (kbit/s; a download is 2 MB, an upload 531 kB, so
one upload lasts 0.3 to 1.3 s):

| Condition | n | Download: median (p10 to p90; min to max) | Upload: median (p10 to p90; min to max) |
|---|---|---|---|
| all cycles | 279 | 18,823 (13,559 to 30,188; 5,063 to 32,653) | 8,672 (5,665 to 14,164; 3,171 to 16,344) |
| no BLE scan, exec load off | 69 | 30,188 (18,390 to 31,372; 9,523 to 32,653) | 13,708 (9,041 to 15,176; 4,426 to 16,344) |
| no BLE scan, exec load on | 71 | 21,333 (18,181 to 22,857; 7,920 to 26,229) | 8,017 (6,438 to 9,238; 5,665 to 9,882) |
| BLE scan, exec load off | 72 | 18,181 (15,094 to 19,753; 8,839 to 21,621) | 9,041 (5,902 to 10,117; 3,171 to 10,896) |
| BLE scan, exec load on | 67 | 14,814 (13,008 to 15,686; 5,063 to 16,494) | 5,985 (4,426 to 6,854; 4,125 to 7,326) |

By half hour (all cycles): download 19,050, 18,181, 19,277; upload 8,853, 8,335, 8,332.
Closing phase, 38 cycles: download 19,756 (8,938 to 30,188), upload 9,657 (5,311 to
15,176); without scan and exec load 28,571 and 12,877. No drift over the run.

b1 and b2 (transfers back to back, both directions counted together, per window of 20
rounds): b1 median 12.3 Mbit/s (9.9 to 17.6), b2 median 12.7 Mbit/s (10.1 to 15.6); that is
2.53 MB per 1.61 s on average for 33 minutes each. Uploads as the server timed them:
b1 median 12,807 kbit/s (p10 7,896, p90 17,808), b2 9,850 (7,093 to 14,559).

For scale, phase a of 2026-12-13 on the XIP kernel `#55` (no exec load, no per-minute Wi-Fi
scan, transmit power 20 dBm): download 7,048 without a BLE scan and 4,395 with, upload 1,847
and 1,127. The upload figures differ in transmit power as well as in the kernel
(the cap: `docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md`).

The lows of each row (downloads of 5 to 10 Mbit/s) are cycles on which the per-minute Wi-Fi
scan fell.

**Pauses of about 10 s: 0.** Evidence from three sides:

- workstation ping, once a second for the whole run: longest reply 3,841 ms; 42 replies of
  3 s or more, each a single reply at a Wi-Fi scan; the earlier pauses were 9.3 to 10.3 s
  with ten replies arriving at once;
- the board's ping to the gateway, once a second for 113 of the 172 minutes: longest reply
  3,688 ms, 174 replies over 1 s (the Wi-Fi scans), one gap of two;
- transfers: no download of phase a or the closing phase under 5,063 kbit/s (the earlier
  pauses read about 1,270), and no transfer of b1 or b2 longer than 4.43 s at the server.

That does not show the pauses are gone: on 2026-12-13 there were four in about six hours,
so about two would be expected in this run and none by chance about one time in seven.

### 4. Memory

No downward trend that survives the load pattern:

- phase a, three thirds of 30 minutes: MemAvailable median 16,702, 16,840, 16,892 kB;
- b1 and b2 sit 0.7 to 0.9 MB lower (16,140 and 16,002) while both directions run back to
  back and Slab is 60 kB higher; the closing phase is back at 16,336 over all its samples
  and at 16,920 to 17,082 in its last four, which is the level of phase a;
- a least squares line through all 168 samples falls by 375 kB per hour (300 with the
  script's own log in `/tmp` added back), and that is the step into b1 and b2, not a slope:
  within phase a alone the line rises by 233 kB per hour;
- idle, the direct comparison: MemAvailable 19,608 kB at uptime 269 s before the run and
  19,588 kB at uptime 3 h 02 min after it, both with `/tmp` holding 20 kB and `hci0` down.
  Slab 1,900 kB after it.

The samples scatter by 1 to 3 MB within a phase because each one is a snapshot with
transfers, a Python start or the exec loop in progress.

## Not covered

- **The peer was a Wi-Fi station again** (the workstation has no wired path to that
  network), so throughput includes its hop and a pause could still not be assigned.
- The board's gateway ping ran from 02:35:23 to 03:11:10 and from 04:09:02 to 05:27:10. In
  between there was none: busybox `ping -w` ends after 2,147 s when given a larger value
  (2^31 microseconds). `soak-mixed.sh` uses `-c` since (changed after the run, not run
  again). The cycles' own ten pings and the workstation's ping cover the gap.
- Per-transfer download rates exist for phase a and the closing phase only. In b1 and b2
  the board logs rounds per time, and the server's timing of a download is useless (2 MB
  largely fit into socket buffers; it shows 60 to 130 Mbit/s).
- One access point, one channel, -17 to -20 dBm, 5 dBm transmit power throughout. Nothing
  at 20 dBm, at a distance, with power save on, on an open or PMF network, with the access
  point lost.
- Bluetooth passive scanning only.
- The die stayed at or below 66.4 C, so the thermal guard never acted and was not tested.
- 2 h 49 min of load in one boot of 3 h 02 min; the soak of 2026-12-13 totals 4 h 54 min on
  its fixed builds. Not a multi-day run.
- The dropped transmit frames and the refused allocations were counted, not examined: no
  measurement of what a larger pool, fewer Bluetooth buffers or a longer wait would change,
  and no comparison with the XIP kernel.
- User space atomics at page ends (open item of the hang record) were not aimed at; nothing
  in the run misbehaved.

## State left

Board running `#35`, never reset or flashed, joined, ssh answering, `GET /cgi-bin/status`
200, `hci0` down as after a boot, `/tmp` cleared of the soak's files. Workstation: the
soak server, the serial logger, the ping and the watchdog are stopped.
