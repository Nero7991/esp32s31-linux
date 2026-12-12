# A passive BLE scan through hci0 reports 15 % fewer packets than the raw /proc scan (2026-12-12)

## The question

"While testing the new HCI device (radio stage 6b): `s31bt lescan 10` through hci0 gives 110 to
125 advertising reports per second. `echo bt scan 10 > /proc/s31radio`, the stage 6a raw path
with the same scan interval and window (100 ms, 100 ms, passive, no duplicate filter), gives
132 to 154 per second in the same minutes. Is the HCI driver losing packets?"

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0, 2 cores). Software: Linux 6.18 fork,
branch `esp32s31-zero/radio-wip`, kernel builds #18 to #20 of the radio image (XIP kernel,
`PREEMPT_NONE`, `HZ=250`), the Bluetooth controller of ESP-IDF `2ef4b3a9` in the kernel payload,
radio threads and interrupts on CPU 1. Symptom numbers: 914 to 986 reports per 8 s through
hci0 against 1059 to 1236 per 8 s raw, alternating, three rounds each, twice.

## The answer

No packet is lost in the driver or in the Bluetooth core: every event the controller hands
over reaches the socket. The controller itself receives fewer advertising packets whenever the
other CPU (CPU 0) does work that touches memory, and a scan through the stack is such work
(receive thread, Bluetooth core work queue, the tool reading the socket). A raw scan drops the
same way, by 8 to 37 %, when CPU 0 runs an unrelated load; a loop on CPU 0 that stays in
registers costs nothing. The mechanism below the observation (shared cache or the shared
flash and PSRAM bus slowing the controller's code on CPU 1, which runs from flash here) was
not determined.

## The procedure that produced it

Each step alternates the variants inside one shell script on the board so that the
surroundings (who advertises at that minute) are the same for all of them; the raw scan is the
control in every round.

1. Count on both ends: events counted by the driver (`bt stat`, "rx events") against reports
   counted by the tool. Isolates "lost between driver and socket".
2. Legacy scan commands against extended ones. The kernel's init sends extended advertising
   commands, after which the controller refuses the legacy scan commands (status `0x0c`), so
   `s31bt lescan` falls back to LE Set Extended Scan Parameters/Enable. To get a legacy scan
   through the stack: HCI Reset, Set Event Mask and LE Set Event Mask by hand (`s31bt cmd`),
   then `s31bt lescan`. Isolates "extended scanning spends time on secondary channels".
3. Bluetooth core work on CPU 0 only: `echo 1 > /sys/devices/virtual/workqueue/cpumask`
   against `3`. Isolates "the core's receive work competes with the controller task for CPU 1".
4. Time spent in the driver's receive call, measured with `ktime_get_ns()` around it and
   printed by `bt stat`; then the call made cheaper (copy into a FIFO, the skb and
   `hci_recv_frame()` moved to a thread on CPU 0) and the rate measured again. Isolates "the
   controller task is held up per packet".
5. The raw scan with a load on CPU 0 and no Bluetooth host activity at all: a shell loop, a
   loop of `cat /proc/meminfo`, and a small C program with three modes (register-only loop,
   `memcpy` of 256 KiB buffers, `getppid()` loop). Isolates "it is the stack" from "it is
   anything on the other CPU", and memory traffic from mere CPU activity.

## The evidence

Step 1 (build #18, two 10 s scans): tool 1102 + 1124 = 2226 reports; `HCIGETDEVINFO` event
counter 43 before, 2285 after, difference 2242 = 2226 reports + 16 command answers.

Step 2 (build #18, 10 s each, same boot, in this order):

```
lescan passive extended 10 s: 1187 reports in 1187 events (119 per second), 65 advertisers
lescan passive legacy 10 s: 1186 reports in 1186 events (119 per second), 62 advertisers
lescan passive extended 10 s: 1122 reports in 1122 events (112 per second), 63 advertisers
s31radio: bt: passive scan 10 s: 1341 advertising reports in 1341 events, 66 advertisers     (raw, wlan0 up)
s31radio: bt: passive scan 10 s: 1349 advertising reports in 1349 events, 66 advertisers     (raw, wlan0 down)
lescan passive extended 10 s: 1139 reports in 1139 events (114 per second), 61 advertisers
```

Step 3 (build #18, 8 s each, three rounds; "both" is work queue mask 3, "cpu0" is mask 1):

```
both 914   cpu0 916   raw 1059
both 915   cpu0 949   raw 1099
both 986   cpu0 927   raw 1093
```

Step 4. Build #19, `hci_recv_frame()` called from the controller task:

```
s31radio: hci: stat: ... rx events 2456 ...
s31radio: hci: stat: time in the receive call: 1037061 us in all, 2071 us longest      (422 us per event)
```

Build #20, FIFO and a receive thread on CPU 0, 8 s each:

```
stack 940   raw 1236
stack 947   raw 1165
stack 949   raw 1139
s31radio: hci: stat: ... rx events 2934 ...
s31radio: hci: stat: time in the receive call: 622239 us in all, 1861 us longest       (212 us per event)
```

Step 5 (build #20, raw scan 8 s, hci0 down, two rounds each):

```
idle: 1152                       idle: 1187
cat /proc/meminfo loop: 790      882          (45 and 47 advertisers instead of 64 to 67)
shell "while :; do :; done": 794 742          (44 and 41 advertisers)

idle: 1153                       idle: 1239
C, register-only loop: 1173      1182
C, memcpy 256 KiB loop: 959      999
C, getppid() loop: 1093          1060
```

## Measured and REJECTED (do not retry)

- "The driver or the core drops events." Counters match to the event (step 1).
- "Extended scanning is slower than legacy scanning." 119 against 119 per second (step 2).
- "The Bluetooth core's work queue takes CPU 1 away from the controller task." Restricting
  unbound work queues to CPU 0 changes nothing beyond the noise: 914, 915, 986 against 916,
  949, 927 (step 3).
- "The time the receive call holds the controller task explains it." Halving it (422 to
  212 us per event) left the rate where it was, 117 to 119 per second (step 4). The FIFO was
  kept anyway: less time taken from the link layer's task.
- "CPU 0 merely being busy (not idle in WFI) hurts reception." A register-only loop: 1173
  and 1182 against 1153 and 1239 idle.
- "Wi-Fi being up matters." Raw 1341 with `wlan0` up, 1349 with it down.

## Measurement traps hit

- Single scans differ by up to 8 % with nothing changed (914 against 986 for the same
  variant). Only alternating rounds in one script separate an effect from that.
- The load processes were started from a shell that had written to `/proc/s31radio`, which
  pins the writer to CPU 0, and children inherit that. Their CPU was not read back with
  `taskset`; "load on CPU 0" rests on that inheritance.
- `ktime_get_ns()` itself is inside the measured time of the receive call.
- The work queue mask was changed with the device up; whether existing workers moved at once
  was not checked. The second and third rounds agree with the first.
- One raw scan printed an RSSI minimum of -123 dBm. One report, not followed up.
- The stage 6a comparison "140 per second under Linux, 170 under ESP-IDF" was made with an
  idle shell. It is the idle figure, and the difference to ESP-IDF is still not explained.

## Open, not yet answered

- The mechanism. Candidates: the controller's code on CPU 1 runs from flash through the
  instruction cache (ESP-IDF keeps the interrupt paths in internal RAM), and memory traffic
  from CPU 0 (PSRAM data, flash code) shares the cache or the bus with it. Not measured:
  cache miss counts, interrupt-to-handler latency under load, the same test with the
  controller's interrupt path in SRAM.
- Whether the remaining difference to ESP-IDF's 170 per second has the same cause.
- What this means for connections, where a late link layer loses the connection event
  instead of one advertising report (stage 6e).
- Where the 212 us per event in the receive call go (suspected: the cross-CPU wake-up).
