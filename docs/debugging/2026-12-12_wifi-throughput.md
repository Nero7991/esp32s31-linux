# Wi-Fi throughput: 2 Mbit/s where ESP-IDF does tens

## The question

2026-12-12, Waveshare ESP32-S31-Zero N32R32 (chip revision v0.0), XIP radio kernel `#36`
(`radio-wip` at `2ea9cc93e`, tickless), 32 MB, joined to a WPA2-PSK/CCMP network (802.11ax
access point, channel 6, 20 MHz, signal -15 dBm), `hci0` registered.

"TCP over `wlan0` carries about 2.1 Mbit/s down and 1.4 to 1.5 Mbit/s up (1.7 / 1.3 on the
current tickless kernel #36). The same radio under plain ESP-IDF does tens of Mbit/s. Also,
the 128 KiB SRAM radio heap (0x2f050000) peaks at 130.7 of 131 KiB under traffic with 74 to
78 fallbacks to kmalloc, 19 no-memory retries and a few tx errors 0x101. Find the cause(s),
fix what is contained, and measure."

## The answer

Root-caused for the part that was fixed, not for all of the remaining gap.

1. **The board was CPU-bound, not link-bound.** The link is 802.11ax with block ACK in both
   directions. One CPU (the radio CPU) was saturated at 200 frames per second, because every
   frame walked alone through the library, the driver and the network stack, a path several
   times larger than the 32 KB instruction cache, with the code fetched from flash, and
   with two or more context switches per frame. Four changes took TCP from 1.7 down / 1.3 up
   to **8.8 down / 4.7 up Mbit/s** on the same spot (11.0 / 6.8 with the transmit power
   limited, see 2): frames go up in batches through NAPI and GRO, the transmit calls moved
   off the radio CPU and work in batches, the library's RAM-resident code runs from internal
   SRAM, and the driver waits for a transmit buffer instead of sleeping in 4 ms steps.
2. **At this distance from the access point the default 20 dBm transmit power costs
   retries.** With the limit at 5 dBm the same upload needs 261 retries instead of 1619 for
   about 2400 frames and TCP upload goes from 4.7 to 6.8 Mbit/s. Whether that is the access
   point's receiver being overdriven at -15 dBm or the board's own transmitter is not
   determined. `iw dev wlan0 set txpower limit 500` sets the limit; the default is unchanged.
3. **The radio heap was not what limited throughput.** It fills because the library queues
   up to 32 transmit and 32 receive buffers of 1.7 KB on top of 70 KB of idle use. The
   "no memory" answers were the library's own limit of 32 transmit buffers (2849 of 2882 in
   one count), which is flow control; the three 0x101 errors were the driver giving up after
   12 ms. It now waits up to 300 ms: 0 errors.

What still separates this from ESP-IDF's figures: the radio CPU is again the limit for
download (13.5 Mbit/s of UDP with the Wi-Fi task at 88 % of it), the kernel's own text is
still fetched from flash, and ESP-IDF was never measured on this board and spot.

**One failure during the final soak is not explained** (see "What failed"): the Bluetooth
controller task spun in the library during a BLE scan that overlapped an upload.

## Before and after

Same board, position, access point and host, 2026-12-12 evening. TCP figures are `bench.sh`
(wall clock on the board around busybox `wget`, 2 MB down, 531 kB up), kbit/s, mean and
range. "5 dBm" is `iw dev wlan0 set txpower limit 500`.

| | Before (`#36`/`#37`) | After (`#47`), 20 dBm | After (`#47`), 5 dBm |
|---|---|---|---|
| TCP download | 1744 (1707 to 1795) | 8800 (7111 to 9937) | 11000 (9876 to 12307) |
| TCP upload | 1.3 Mbit/s (`#36`); 1360 (1327 to 1397) with the old transmit path on `#38` | 4650 (3971 to 5311) | 6750 (6342 to 6966) |
| UDP upload, 1400 byte datagrams | 2245 received (0.3 % lost) | 3303, none lost | 3364, none lost |
| UDP download | not measured | 13486 with 29542 offered; 11820 with 12000 offered, none lost | not measured |
| Radio CPU during a TCP download | 97 % busy: Wi-Fi task 90 %, transmit thread 12 %, softirq 29 % | Wi-Fi task 66 %, 11 % idle | Wi-Fi task 56 %, 25 % idle |
| Other CPU during a TCP download | 60 % busy | 90 % busy (NAPI thread 33 %, transmit thread 12 %, `wget`) | 96 % busy |
| Radio CPU during a TCP upload | 90 % busy: Wi-Fi task 61 %, transmit thread 16 %, ksoftirqd 10 % | Wi-Fi task 39 %, 21 % idle | Wi-Fi task 33 %, 42 % idle |
| Wi-Fi task CPU per transmitted 1400 byte frame (UDP) | 3.0 to 4.0 ms | 1.6 to 1.8 ms | 1.8 ms |
| Radio interrupt handlers | 174 us per call on average, longest 553 us | 111 us on average, longest about 600 us | |
| Radio heap peak, of 131072 | 130704 (soak), 129296 | 130960 | |
| Requests the pool could not serve | 74 to 78 (soak), 35 | 190 in the measurement set (174 went to kernel memory) | |
| Transmit waits for a buffer | 19 retries of 4 ms (soak) | 400 waits of 0.5 to 1 ms | |
| Transmit errors 0x101 | 3 of 38564 (soak) | 0 of 14078 | |
| Ping to the host, average | 22 ms | 24 ms | 14 ms |

The CPU percentages are tick samples (`s31cpu`), see the traps. The SRAM figures of the
"before" column are from `docs/radio/soak-wifi-2026-12-12.md` and from `#36` after 52
minutes of the owner's use.

## Procedure

Each probe and what it isolates, in the order run. Tools: `scripts/soak-server.py` and
`scripts/udp-peer.py` on the host, `tools/wifi/s31udp.c`, `tools/bench/s31cpu.c`,
`tools/bench/s31prof-report.py`, and the debug kernel branch
`esp32s31-zero/debug-radio-prof` (`/proc/s31prof`).

1. **What the link negotiated**, from the library's own connect lines in `dmesg`: PHY mode,
   bandwidth, block ACK agreements. Separates "the radio fell back to 11b" from everything
   else. Compared `WIFI_INIT_CONFIG_DEFAULT` as the payload builds it with the reference
   application's `sdkconfig`: stage 5 only cleared WPA3, GMAC, enterprise and OWE bits.
2. **Per-thread CPU during a transfer** (`s31cpu <command>`: `/proc/stat` and every
   `/proc/<pid>/stat` before and after). Separates link rate from host cost: a saturated CPU
   means the link is not what limits.
3. **UDP flood upload** (`s31udp tx`, host counts with `udp-peer.py rx`). The raw transmit
   path without TCP, its ACKs and its congestion control. ICMP alongside as the radio
   control.
4. **Sampling profile of both CPUs** (debug kernel: an hrtimer per CPU records pc, ra and
   pid; `s31prof-report.py` maps them with `System.map`). Shows whether the time is in one
   function (a bug) or spread thin over everything (a slow path). Together with a count of
   the OS services the payload calls (semaphores, queues, timers, critical sections,
   allocations) and the time spent inside the radio interrupt handlers, which a sampling
   profile cannot see because they run with interrupts off.
5. **Samples grouped by where the code lives** (payload, driver, kernel, and the payload
   split by the input section of Espressif's archives). Answers how much of the hot path
   ESP-IDF would have had in RAM.
6. **Receive packet steering to the other CPU** (`rps_cpus`, no kernel change), alternated
   with off. Isolates "the radio CPU is the limit" without touching the driver.
7. **A/B by run-time switches** in `/proc/s31radio`, alternated in one script so that the
   channel is the same for both: `cfg rxcpu N` (NAPI thread), `cfg datacpu N` (transmit
   thread), `cfg txbatch N`, `cfg tsqshift N`, and `gro_flush_timeout` in sysfs.
8. **UDP upload with 200, 700 and 1400 byte datagrams.** Frames per second constant means a
   per-frame cost (CPU); bits per second constant means air time.
9. **The library's transmit statistics** (`wifi txstat on|get`): completions, retries, ACKs,
   block ACKs and the time from handing a frame to the hardware to its completion. Tells air
   time from CPU time directly.
10. **Transmit power limit** 20, 15, 10, 5 and 2 dBm, alternated, with the statistics of 9.
    Isolates the retries from everything on the host side.
11. **The library's buffer statistics** (`wifi dump 1`): for each buffer type the failures
    for "all buffers in use" and for "no memory". Separates flow control from an exhausted
    heap. Plus the size classes of the requests the SRAM pool refused (debug kernel).

## Evidence

Raw output: `docs/logs/2026-12-12_hw-wifi-throughput.txt`.

### 1. The link is not the limit

```
wifi: ifidx:0, rssi:-15, nf:-87, phytype(0x3, CBW20-SGI), phymode(0x7, 11ax), max_rate:172, he:1, vht:0, ht:1
wifi: connected with <network>, aid = 32, channel 6, BW20, bssid = xx:xx:xx:xx:xx:xx
wifi: security: WPA2-PSK, phy: ax, rssi: -15, cipher(pairwise:CCMP, group:CCMP), pmf:0
wifi: [ADDBA]RX addba response, status:0, tid:0/tb:1(0xa1), bufsize:32, batimeout:0, txa_wnd:32
```

### 2. Kernel `#36`: one CPU full, the other half idle

```
== down (wget, 2 MB)
s31cpu: cpu0 user 2.0% sys 32.6% idle 40.4% irq 0.0% softirq 0.0%
s31cpu: cpu1 user 0.1% sys 66.9% idle 2.4% irq 0.0% softirq 29.2%
s31cpu: thread s31r/data        pid 36    user 0.0% sys 12.5%
s31cpu: thread s31r/wifi        pid 52    user 0.0% sys 89.6%
== udp tx
tx: 2128 datagrams of 1400 bytes in 10.17 s, 2343 kbit/s offered to the stack, ENOBUFS 0, other errors 0
s31cpu: cpu1 user 0.0% sys 81.0% idle 7.7% irq 0.0% softirq 0.3%
s31cpu: thread s31r/data        pid 36    user 0.0% sys 24.2%
s31cpu: thread s31r/wifi        pid 52    user 0.0% sys 62.1%
host: rx 2121 datagrams 2969400 bytes 10.58 s 2245 kbit/s, span 2128, lost 7 (0.3 %)
```

209 frames per second with the Wi-Fi task at 62 %: 3 ms of CPU per frame, about a million
cycles at 320 MHz.

### 3. Where the time goes (`#37`, UDP upload, radio CPU, 13453 samples at 700 us)

```
cpu1: 13453 samples, 1053 distinct 64-byte text lines hit
    40.1 %  payload (libraries+glue)
    24.8 %  kernel: finish_task_switch (irq-off end of a switch)
    12.7 %  kernel other
     8.3 %  kernel: spin_unlock_irq* (irq-off end)
     6.5 %  driver s31k/s31c
     6.4 %  idle
  by function (after the three above and idle, nothing reaches 2 %):
      1.7 %  s31k_crit_exit
      1.7 %  ieee80211_encap_esfbuf
      1.5 %  hal_mac_get_txq_complete
      1.2 %  ppResortTxAMPDU
      0.9 %  ieee80211_output_process
stat: handlers: 2566 calls, 446065 us in all
stat: os calls since the profile started: malloc 1431 free 1431 sem_take 0 mutex_lock 7131 queue_send 4806
      queue_recv 4806 queue_recv_wait 2180 timer_arm 1043 timer_disarm 2450 time_us 1192 crit 10393
```

For 1392 frames: 5 mutex locks, 3.5 queue operations, 7.5 critical sections, one allocation
and 1.8 interrupts per frame. That is not a heavy use of the OS layer. The profile is flat:
the samples hit 1053 different cache lines (67 KB of code at least) on a CPU whose
instruction cache holds 32 KB, and a quarter of the time ends at the point where a context
switch turns interrupts back on, which is the scheduler's own code running cold.

The payload's samples by the archive section they come from:

```
   16.9 %  libpp.a .wifi0iram                 65 functions sampled, 21474 bytes of them
    5.3 %  libpp.a .text                      76 functions sampled, 12278 bytes of them
    4.9 %  libpp.a .wifiextrairam             22 functions sampled, 4952 bytes of them
    3.1 %  libnet80211.a .wifi0iram           5 functions sampled, 2966 bytes of them
    2.6 %  libnet80211.a .text                33 functions sampled, 16496 bytes of them
    2.0 %  libnet80211.a .wifiextrairam       7 functions sampled, 1544 bytes of them
```

30 of the 40 % are in sections ESP-IDF places in internal RAM.

### 4. Steering receive work to the other CPU (`#37`, no driver change)

```
rps_cpus=0  down kbit/s: 1773 1795 1716
rps_cpus=1  down kbit/s: 2560 2605 2862
rps_cpus=0  down kbit/s: 1764 1709 1707
rps_cpus=1  down kbit/s: 2693 2631 2580
```

### 5. NAPI with GRO, and where the threads run (`#38`, switches alternated)

```
rxcpu 1 datacpu 1: down kbit/s: 7692 6722 7207 | up kbit/s: 1327 1397 1357
rxcpu 0 datacpu 1: down kbit/s: 3470 2946 2308 | up kbit/s: 1221 1221 1279
rxcpu 1 datacpu 0: down kbit/s: 8421 8465 8743 | up kbit/s: 2777 2795 2260
rxcpu 0 datacpu 0: down kbit/s: 7804 7373 6400 | up kbit/s: 2387 2347 2322
```

The first line has every thread where it was before: the fourfold gain in download is the
batching (the NAPI thread runs when the Wi-Fi task sleeps, GRO merges the batch, TCP sends
one ACK for it), not the placement.

### 6. Radio code in internal SRAM (`#41` against `#40`)

```
#40  tx: 1616 datagrams of 1400 bytes in 8.02 s, 2256 kbit/s    s31r/wifi 71.7 %  (4.0 ms per frame)
#41  tx: 2288 datagrams of 1400 bytes in 8.01 s, 3198 kbit/s    s31r/wifi 41.9 %  (1.6 ms per frame)
iram: 62008 bytes of radio code in internal SRAM at (ptrval) (window 65536 bytes)
```

### 7. TCP upload: TCP small queues (`#41`, other CPU, 14397 samples)

```
     50.5 %  pid 36 [s31r/data]
     10.6 %  pid 11 [ksoftirqd/0]
  by function:
     25.4 %  tcp_wfree
     19.1 %  finish_task_switch.isra.0
s31cpu: thread ksoftirqd/0      pid 11    user 0.0% sys 23.5%
s31cpu: thread s31r/data        pid 36    user 0.0% sys 49.6%
```

After the frames are freed in batches with bottom halves off (`#42`): `ksoftirqd/0` 0.6 %,
`s31r/data` 25.5 %, and that CPU 52 % idle.

### 8. Air time: datagram size, transmit statistics, transmit power

```
1400 bytes: 1280 datagrams in 6.16 s (208 per second), 2329 kbit/s; neither CPU full
 700 bytes: 2176 datagrams in 6.06 s (359 per second), 2012 kbit/s
 200 bytes: 1920 datagrams in 6.00 s (320 per second),  512 kbit/s; the sending CPU full

txpower 0 (20 dBm):  5.01 s, 2755 kbit/s
txstat: enable 1275 complete 1274 success 1491, edca retries 1390
txstat: acks 302, block acks 549 (frames acknowledged in them 1189, widest 6), round trip us min 33 max 14978 total 4786965 (mean 3757)
txpower 20 (5 dBm):  5.02 s, 3287 kbit/s
txstat: enable 1269 complete 1269 success 1670, edca retries 620
txstat: acks 193, block acks 877 (frames acknowledged in them 1477, widest 15), round trip us min 21 max 49489 total 2704212 (mean 2130)
txpower 8 (2 dBm):   5.03 s, 3204 kbit/s
txstat: enable 1073 complete 1073 success 1509, edca retries 201
txstat: acks 64, block acks 943 (frames acknowledged in them 1445, widest 10), round trip us min 19 max 16056 total 2180680 (mean 2032)
txpower 80 (20 dBm): 5.11 s, 2593 kbit/s
txstat: enable 1315 complete 1314 success 1488, edca retries 1897
txstat: acks 327, block acks 544 (frames acknowledged in them 1161, widest 6), round trip us min 27 max 15318 total 4937086 (mean 3757)
```

At 20 dBm the frames were in the hardware for 4.8 to 4.9 of 5 seconds: the air was the
limit. At 5 dBm and below 2.2 to 2.7 seconds: it no longer was.

TCP, alternated (`#46`):

```
limit 500 mBm:  txpower 5.00 dBm  down kbit/s: 12307 12598 13913 13008 | up kbit/s: 7082 6537 5985 5821
limit 2000 mBm: txpower 20.00 dBm down kbit/s: 6896 9039 9756 9090    | up kbit/s: 3601 3483 4047 3934
limit 500 mBm:  txpower 5.00 dBm  down kbit/s: 13559 14035 13793 12213 | up kbit/s: 6070 6854 7202 6966
limit 2000 mBm: txpower 20.00 dBm down kbit/s: 6299 10062 8421 10062   | up kbit/s: 3663 3760 3794 3399
```

### 9. The heap

```
stat: sram pool 131072 bytes, used 71680, peak 130144, allocs 48377, misses 747; kmalloc overflow 714 allocs, 0 bytes live
stat: pool misses by size (<256, <1024, <2048, more): any memory 0 0 714 0, internal only 0 0 33 0
cfg80211: stat: tx queued 19128, sent 19128 (13148 in batches), errors 0 (last 0x0), waits for a buffer 2882
wifi:  BUFFER:
wifi:  t  max alloc total_alloc total_free fail_fc  fail_oom
wifi:  1  32  1     19198       19131      2849     33
wifi:  7  32  0     29486       29486      100      0
wifi:  8  5   5     417         417        0        0
```

Type 1 (transmit, at most 32) failed 2849 times because all 32 were in use and 33 times for
want of memory; the driver counted 2882 waits. Type 7 (receive copies, at most 32) never
failed for memory: when the pool is full those requests, which do not insist on internal
memory, are served from kernel memory (714 times), and the hardware never touches them.

Internal SRAM, 512 KiB at `0x2f000000`, as it is used now:

| Range | Size | Use |
|---|---|---|
| `0x2f000000..0x2f02f000` | 188 KiB | OpenSBI (code, stacks, heap); from the source, not probed |
| `0x2f02f000..0x2f030000` | 4 KiB | free |
| `0x2f030000..0x2f040000` | 64 KiB | DMA pool (was 128 KiB); 32 KiB of it were free when probed |
| `0x2f040000..0x2f050000` | 64 KiB | radio code in SRAM, 62008 bytes used (new) |
| `0x2f050000..0x2f070000` | 128 KiB | radio heap: 70 KiB idle with both radios, the rest transmit and receive buffers |
| `0x2f070000..0x2f07a600` | 42 KiB | scratch of the `phy` test command of stage 1a |
| above | 22 KiB | mask ROM stack and data |

There is no SRAM left to give the heap without taking it from one of these. It did not need
more.

## What was changed

Kernel, local branch `esp32s31-zero/radio-wip` of `src/linux` (not pushed):

| Commit | What |
|---|---|
| `35272df77` | Receive through a threaded NAPI instance with GRO |
| `b90165848` | Transmit calls and the NAPI thread off the radio CPU; frames freed in batches with bottom halves off; TCP may queue 1/32 s below itself; wait for a transmit buffer in 0.5 ms steps for up to 300 ms |
| `fcae8c102` | The radio's RAM-resident code (`.s31iram`, 62 KB) linked and copied into internal SRAM at `0x2f040000`; DMA pool cut to 64 KiB in `esp32s31.dtsi`; the radio does not start with a device tree that still hands the range out |
| `2ddd5605b` | `get_station` (signal, frame and byte counts) and `iw dev wlan0 set txpower` |
| `0da6e0239` | `wifi txstat on|off|get`, `wifi dump N`, total time in the radio interrupt handlers |
| `11e6da7fb` | The non-XIP linker script lacked the include for the SRAM address (build fix; that kernel was built, not run) |

Kernel build `#47`, the one on the board, was built at `0da6e0239`.

Debug only, branch `esp32s31-zero/debug-radio-prof` (`af84ab0b3`, on top): the sampling
profiler `/proc/s31prof`, the OS call counters, the pool miss size classes and the DMA pool
probe.

Payload (`tools/radio-payload`): `sections.lds` keeps `.wifi0iram`, `.wifirxiram`,
`.wifiextrairam`, `.wifislpiram`, `.wifislprxiram`, `.wifiorslpiram` and `.coexiram` apart as
`.s31iram`; `build.sh` accepts that section; `s31_glue.c` and `exports.txt` gain `s31w_rssi`,
`s31w_txpower`, `s31w_statis_dump`, `s31w_txstat`.

The kernel and the device tree now belong together: flash both (`flash-radio.sh <port>`
without `kernel-only`).

## Regression and soak (kernel `#47`)

- 20 of 20 Wi-Fi scans while associated (14 to 29 BSS); 300 times `/bin/true` in 15.2 s;
  `s31bt up` and a 10 s passive BLE scan: 541 reports, 63 advertisers; `iw dev wlan0
  disconnect`, carrier 0, `wpa: selftest: 44 checks, 0 failed`, `s31wifi` rejoined and the
  gateway answered 8.5 s later, 5 of 5 pings; power save off. No line in `dmesg` matched
  Oops, BUG:, WARNING:, "Unable to handle", "PAYLOAD ABORT", "Call Trace" or an RCU stall.
- `s31soak <host>:<port> 4 ble`: **failed in the second cycle**, see "What failed". The
  board was reset.
- After the reset: `s31soak ... 8 ble` 8 of 8 cycles and `s31soak ... 16 ble` 16 of 16,
  every ping answered, carrier 1 throughout, free memory 21.8 to 23.2 MB, 12 BLE scans of
  25 s with 1101 to 1204 reports each, 0 transmit errors of 33371 frames, no oops or stall.
  Download 7.8 to 8.8 Mbit/s and upload 2.8 to 3.7 without a BLE scan, 5.5 to 6.5 and 1.6
  to 2.0 with one running.

## Measured and REJECTED (do not retry)

- **"The radio fell back to 11b/g, or A-MPDU got disabled in stage 5."** The library reports
  11ax, 20 MHz, short guard interval, block ACK agreements with a window of 32 on three
  TIDs, and block ACKs covering up to 15 frames arrive. The feature bits stage 5 cleared are
  WPA3, GMAC, enterprise and OWE only.
- **"The OS layer is expensive: too many semaphore, queue or timer calls per frame."** 5
  mutex locks, 3.5 queue operations, 7.5 critical sections, 1 allocation, 0.75 timer arms
  per frame; no function of the OS layer above 1.7 % of the samples.
- **"The heap limits throughput, enlarge it."** 2849 of 2882 "no memory" answers were the
  library's limit of 32 transmit buffers, 33 were memory. Receive copies overflow into
  kernel memory by design. See evidence 9.
- **"Move the receive work to the other CPU and that is the fix."** RPS alone gave 2.65
  against 1.74 Mbit/s. NAPI with GRO on the radio CPU, nothing moved, gave 7.2. Batching is
  the larger effect by far.
- **"`gro_flush_timeout` and `napi_defer_hard_irqs` get the batches back when the NAPI
  thread runs on the other CPU."** 0, 1, 3 and 8 ms: 7.4, 7.7, 7.4, 7.7 Mbit/s down. No
  effect.
- **"A larger transmit batch or a larger TCP small queue limit raises the upload"**, once
  the frees happen with bottom halves off: batch 1 or 8, pacing shift 0 (TCP's default), 3,
  5 or 7 all gave 1.6 to 1.9 Mbit/s on `#42`, because that kernel was then limited by the
  4 ms wait for a transmit buffer and by the air. They are kept (8 and 5) because they
  remove context switches (10143 of 14078 frames went in batches), not because a rate
  difference was measured.
- **"Timer resolution"** and **"16 against 32 MB"**: rejected before this work
  (`2026-12-12_nohz-idle-costs-download-throughput.md`), not retried.

## Measurement traps hit

- **`rxcpu 1` was better, then `rxcpu 0` was.** On `#38` the NAPI thread on the radio CPU
  gave 8.5 Mbit/s down against 7.4 on the other CPU, and the first version of the commit
  said so. Once the transmit thread worked in batches (`#42` and later) it turned around:
  11.1 down and 4.6 up on the other CPU, 9.4 and 3.5 on the radio CPU (at 5 dBm no
  difference: 13.3 and 13.9 down, 6.9 and 7.1 up). The placement was measured again after
  every other change; the committed default is the other CPU. Do not carry an A/B result
  across a change of the path around it.
- **The debug probe I added crashed the kernel twice, and both looked like "the new kernel
  does not boot".** `dma_alloc_from_global_coherent(NULL, ...)` dereferences the device
  (`#39`: oops in `s31r/bt`, then `ip link set wlan0 up` timed out and the board never
  joined). And `esp_wifi_get_tx_statistics` writes an array of `TEST_TX_FAIL_MAX` (6)
  failure records; with room for one it overwrote the payload's data and the next call
  oopsed at an address in the SRAM code (`#43`), which killed the transmit thread and took
  the board off the network. The ESP-IDF example passes an array. Read the console before
  blaming the change under test.
- **`s31cpu` percentages are tick samples.** An interrupt handler that runs with interrupts
  off is charged to whatever the delayed tick finds, never to "irq" (0.0 % in every run
  while the handlers took 5 % of the time by their own clock). On the tickless kernel the
  columns of one CPU do not add up to 100. The time `s31cpu` prints is longer than the
  transfer, because reading every `/proc/<pid>/stat` twice takes more than a second here.
- **The sampling profile charges interrupts-off time to the place that turns them on**:
  `finish_task_switch`, `_raw_spin_unlock_irqrestore` and `s31k_crit_exit` stand for the
  scheduler, the code under the lock and the library's critical sections.
- **Host-side and board-side rates differ.** `soak-server.py` times the socket only (2559
  kbit/s for the transfer the board timed at 1.75 Mbit/s including `wget`'s start and the
  connection). All TCP figures here are the board's, as in the earlier documents.
- **A UDP flood from the host does not show loss in the sequence numbers at the receiver.**
  With 30 Mbit/s offered the board saw a contiguous sequence at 13.5 Mbit/s: the access
  point queues and the test ends before the queue drains. The ceiling is the received rate.
- **`flash.sh` after a failed build flashed the previous image again** and the benchmark
  that followed measured the old kernel. Chain the flash to the build with `&&` and check
  `uname -v`.
- **A direct `make` in the Buildroot kernel directory** (to compile one object) reruns
  Kconfig with the host's `rustc` in the path and rewrites five `CONFIG_RUSTC_*` lines of
  `.config`. `sync-kernel.sh` puts them back; nothing functional changed.
- **`busybox` has no `pgrep`**, and `grep -c "[s]31httpd"` counts the `sh -c` line that
  carries the pattern.
- Upload figures vary by 20 % between runs of 531 kB; use at least four and alternate.

## What failed

- **The Bluetooth controller task spun for good during the final soak** (`#47`, `s31soak
  <host> 4 ble`, second cycle, a 25 s passive BLE scan over pings, a download and an
  upload). `Bluetooth: hci0: command tx timeout`, then `rcu_sched self-detected stall on
  CPU 1` in `s31r/btdm`, the Wi-Fi task starved and the access point dropped the station
  (reason 7) after 170 s. The board needed a reset.

  ```
  [  351.264823] s31radio: internal SRAM exhausted (1702 bytes asked)
  [  351.377797] s31radio: internal SRAM exhausted (1702 bytes asked)
  [  353.926855] Bluetooth: hci0: command tx timeout
  [  372.946090] rcu: INFO: rcu_sched self-detected stall on CPU
  [  372.947044] CPU: 1 UID: 0 PID: 46 Comm: s31r/btdm Not tainted 6.18.0 #47 NONE
  [  372.947210] epc : c02e6fdc ra : c02e6fd2 sp : c0e67ef0
  epc  r_sym_bt_aOsjkDNQyOII2OseK6av +0x254   (libble_app.a, name obfuscated)
       r_sym_bt_NWi3dF5sWH7BJHkO8AlH +0xe4
       r_sym_bt_Ceh2khbCcopEBybBO6Z5 +0x3c
       r_sym_ble_aQLjUHo25zeoHGKf9dby +0xfa
       r_sym_ble_aAg5PASU4pZoEWJE6dZF +0x1ba
  c02e6fca:  jalr  wr_btdm_log_internal_x2      (a message, id 0x200c2092)
  c02e6fd2:  lui   a4,0x2010d
  c02e6fd6:  lw    a5,28(a4)                    (register 0x2010d01c)
  c02e6fd8:  zext.b a5,a5
  c02e6fdc:  beqz  a5,c02e6fd6                  (loop until its low byte is not 0)
  ```

  The controller compares two clock values, finds them 1 or 2 apart, logs and then waits
  for a register of the Bluetooth baseband with no time limit. The register never changed.
  What that register is and why it stayed 0 is not known. It did not come back in four
  scans of 20 s (idle, TCP download, TCP upload, UDP upload), 6 scans of 3 s during a UDP
  upload, 8 scans of 3 s during TCP uploads with the heap exhausted 69 times, and the
  later soak runs (see "Regression and soak"). One small internal request (184 bytes) failed in those runs without any
  consequence, so "an allocation failed" is not shown to be the trigger. Whether kernel
  `#36` can do the same is not known: its soak runs with BLE passed, at a quarter of the
  traffic.
- **The first boot of kernel `#38` hung** (no answer on the console, `Write timeout`); the
  reset after it booted and joined. `#38` was the first kernel with NAPI and with the
  transmit thread on the other CPU, without the later changes. Not reproduced in the
  later boots (`#40` to `#47`, ten or more); not explained.

## Open, not answered

- Why 20 dBm costs retries here: the access point's receiver at -15 dBm, or the board's
  transmitter (PHY calibration under Linux against ESP-IDF's). A test at a few metres, and
  ESP-IDF's iperf on the same spot, would tell. Not done: the ESP-IDF application overwrites
  the SPL slot, which was out of bounds for this work.
- The ESP-IDF figure on this board and network. "Tens of Mbit/s" is still an expectation.
- What limits now. Download: the Wi-Fi task at 56 to 88 % of the radio CPU and the other
  CPU nearly full with NAPI, the transmit thread and `wget`. Upload at 5 dBm: the other CPU
  (sender, TCP, transmit thread) at 99 %. The kernel's text is still fetched from flash;
  the non-XIP kernel that would remove that hangs
  (`2026-12-12_nonxip-radio-kernel-hangs.md`). A UDP sender costs more than TCP here (3.3
  Mbit/s against 4.7 to 6.8), one system call and one switch to the transmit thread per
  datagram.
- Mean time of a frame in the hardware is 2.0 ms even at 2 dBm with few retries (1.5 frames
  per block ACK). Channel contention on a busy 2.4 GHz channel, coexistence with the
  Bluetooth controller, or a low rate chosen by the rate control: not separated. The
  library has no call for the current rate.
- **What inside tickless idle costs the 15 %** was not isolated. One observation: on the
  radio CPU the idle exit shows up as `tick_nohz_idle_exit` (0.4 to 0.9 % of the samples)
  and in the interrupts-off share charged to `finish_task_switch` (17 to 25 % with the
  Wi-Fi task sleeping once or twice per frame), which fits the inference of the earlier
  document (work at every idle entry and exit, through cold kernel text). The periodic tick
  was not tried on the new kernels.
- The Bluetooth sections ESP-IDF keeps in RAM (`.iram1` of `libble_app.a` and others, 100
  KB) still run from flash; there is no SRAM for them. Whether that matters for
  connections is the existing open question.
- `.s31iram` fills 62008 of 65536 bytes. A library update that adds 3.5 KB to those
  sections fails the kernel link (an assertion in the linker script says so).
- The DMA pool is 64 KiB now and half of it was in use. Who uses it was not looked up (the
  USB host controller is the candidate). A USB device that needs more than 32 KiB of
  coherent memory was not tried.
- Radio code on two CPUs at once (the transmit thread calls the library on CPU 0 while the
  Wi-Fi task and the interrupts run on CPU 1) is new with this work. It passed the tests
  here; the F register handling in that arrangement was not stressed on purpose.
- Open network, PMF, WPA3-mixed, rekey, hours of traffic, weak signal: as before.

## Board state at the end

Kernel `#47` with its device tree and the unchanged root filesystem (`src/known-good-47/`,
`RESTORE.txt` there), joined to the stored network through `s31wifi`, power save off,
transmit power limit at the default 20 dBm, `hci0` up. The board was rebooted about 17
times during this work (14 flashes, two of them to replace a kernel that a debug probe had
crashed, and resets after the `#38` boot hang and after the Bluetooth stall). `/tmp/s31httpd 8080 /tmp/www` was started again after each boot; at the end it was
found not running (cause not looked into) and was started once more, detached, and answers.
`s31udp`, `s31cpu` and a few scripts are left in `/tmp` on the board.


## CORRECTION 2026-12-13: the Bluetooth controller stall

The first entry under "What failed" ("The Bluetooth controller task spun for good during the
final soak") is superseded by `2026-12-13_bt-controller-stall.md`. What is withdrawn, and why:

- **"spun for good" and "The board needed a reset": withdrawn.** The console log of that run
  shows `disconnected: reason 7` at 519.71 s and `connected:` at 528.20 s, 167.78 s after
  the command that timed out was sent (351.93 s). The controller task had come back by
  itself and the board had rejoined when it was reset. The same happened three more times
  on 2026-12-13, after 167.75 to 167.78 s each time.
- **"waits for a register of the Bluetooth baseband": withdrawn.** `0x2010d01c` is the
  "target reached" flag of the modem's low-power timer (`MODEM_PWR_BASE`), the Bluetooth
  controller's clock while it sleeps.
- **"What that register is and why it stayed 0 is not known": answered.** The library, on a
  wake from sleep, writes a timer target two ticks (10 to 20 us) ahead and waits for it
  without a time limit; the timer wants the target half a tick before the counter reaches
  it; the code between reading the counter and writing the target ran from flash and was
  sometimes too slow. The flag then comes one wrap of the 24-bit, 100 kHz counter later.
- **"an allocation failed is not shown to be the trigger": confirmed as not the trigger**
  (missed targets on an idle board with no failed allocation since boot).
- **"Whether kernel `#36` can do the same is not known"**: it can in principle (controller
  sleep is in `#36`, the function was in flash); not tested.

The stall recurred on `#47` on 2026-12-13, 5 minutes into the same soak pattern. It is fixed
in kernel `#55` (the function is in internal SRAM, and a missed target is written again);
soak record in `docs/radio/soak-wifi-bt-2026-12-13.md`.
