# The Bluetooth controller task spins for 168 s at the start of a scan (2026-12-13)

**Status: root-caused, fixed, re-soaked.** Soak record: `docs/radio/soak-wifi-bt-2026-12-13.md`.
Raw captures: `docs/logs/2026-12-13_hw-bt-controller-stall.txt`.

## The question

From `docs/debugging/2026-12-12_wifi-throughput.md`, "What failed", and the task of
2026-12-13: "During a 25 s passive BLE scan (`s31bt lescan`) running over a TCP upload, the
BLE controller task (`s31r/btdm`) spun inside the library, waiting without a time limit on
baseband register `0x2010d01c`. RCU stall on CPU 1, Wi-Fi dropped, reset needed. It did not
recur in 30 further scans under traffic. Trigger unknown; SRAM radio heap exhaustion at that
moment is only a suspect." Does it recur, and why does it happen?

Hardware and build: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0, XIP radio kernel
`#47` (`esp32s31-zero/radio-wip` at `0da6e0239`), payload with ESP-IDF's Bluetooth controller
(`esp32s31-bt-lib` `0db451f4`, `CONFIG_BT_CTRL_SLEEP_ENABLE=y`, low-power clock from the main
crystal), joined to a WPA2 network, power save off.

Symptom numbers: on 2026-12-12 once in about 46 scan starts; on 2026-12-13 in the 8th scan of
the same soak pattern, 5 minutes into the run. Each time `Bluetooth: hci0: command tx
timeout` 2 s after the scan was started, `rcu_sched self-detected stall on CPU 1` in
`s31r/btdm` 21 s later, no answer to ping for 185 s, the access point drops the station
(reason 7).

## The answer

It recurs, and it is not a baseband register: `0x2010d01c` is the "target reached" flag of
the modem's low-power timer, which the Bluetooth controller uses as its clock while it sleeps
(controller sleep, enabled one build series before `#47`). When the host starts a scan while
the controller sleeps, the library reads the timer's counter, writes "counter + 2 ticks" as
the new target and waits for the flag in a loop with no time limit. The timer runs at 100 kHz
and only accepts a target that is written **half a tick (5 us) or more before the counter
reaches it** (measured on the board, see evidence 4), so the library has 5 to 15 us from the
read to the write. Under ESP-IDF that code is in internal RAM. In this port it ran in place
from flash, and when the instructions between the read and the write had to be fetched
through the instruction cache it was sometimes too late. The flag then only comes when the
24-bit counter has wrapped, **167.8 s** later; the controller task spins for that long with
interrupts on, starving every other thread on the radio CPU (the kernel has no preemption),
and then carries on as if nothing had happened. No reset was needed on any of the four
occasions; the board came back by itself after 167.75 to 167.78 s each time.

Fix, two parts, both in the payload (`tools/radio-payload`):

1. `sections.lds` puts the library function that does the read and the write into internal
   SRAM (`.s31iram`, 882 bytes of the 3528 that were free). That removes the cause: 0 missed
   targets in 2700 wakes on the test that gave 11 in 300 before, and none in the soak after.
2. `glue/bt/s31_bt_lp.c` watches the wait: a counter that is two ticks past the target with
   the flag still clear is counted, and the target is written again the way the library does
   it, three ticks ahead. That is the net under part 1 (19 of 19 misses rescued at the first
   try on the builds that still had the function in flash) and the counter that says whether
   it is ever needed: `echo "bt stat" > /proc/s31radio` prints `bt: lp timer: wake waits N,
   targets missed N, rescued N ...`.

Kernel `#55` (`74443a122`) carries both; `#56` is the same kernel commit with one more payload
fix (`2026-12-13_wifi-group-rekey-disconnect.md`). Soak on the two: 3,947 controller wakes in
4 h 54 min of traffic with scans, no target missed, the rescue never needed.

## Procedure

In the order it was done. What each step isolates is stated with it.

1. **Capture before any reset.** One process holds the USB serial console for the whole run
   and logs it with host time (`scripts/serial-log.py`, which also sends commands dropped
   into a spool directory, so nothing else opens the port). The workstation pings the board
   once a second. A watchdog (`scripts/hang-capture.sh`) triggers on 12 s without a ping
   reply or on oops, stall or command timeout text on the console, and then, without
   resetting: halts both harts over the built-in USB JTAG three times 300 ms apart and
   records all integer registers, the trap CSRs, 256 words of each stack and the modem
   register blocks (`scripts/jtag-capture.sh`; `scripts/symstack.py` names the addresses);
   sends `dmesg`, `/proc/interrupts`, memory and process lists to the console; repeats the
   JTAG capture after 30 s and 120 s; and waits up to 240 s for the ping to come back.
   Isolates: nothing yet; it makes one recurrence enough. Dry-run on the healthy board first
   (a halt of under a second does not disturb the association).
2. **Read the wait loop before running anything** (`objdump -d vmlinux`, the function at the
   reported program counter and what it calls). Isolates: what the register is, and what
   would end the wait. Result: `0x2010d000` is `MODEM_PWR_BASE` in ESP-IDF's
   `soc/esp32s31/include/modem/reg_base.h`, not the Bluetooth baseband; offset `0x48` is a
   free-running 24-bit counter (read twice 1.14 s apart on the healthy board: 113953 counts,
   100 kHz), `0x64` a target, `0x1c` the flag the loop polls. The code is in evidence 1.
   Prediction from the reading alone: a missed target ends after one wrap of the counter,
   2^24 / 100 kHz = 167.77 s, and the capture will show the target behind the counter.
3. **Check the prediction against the log of the first occurrence** (2026-12-12, kept in the
   scratch directory of that session). Isolates: whether "needed a reset" was true. It was
   not: the Wi-Fi task ran again 167.78 s after the stall began (evidence 2).
4. **Soak in the pattern that hit it** (`s31soak` cycle: a 25 s passive scan started in
   every second cycle, then 10 pings, a 2 MB download, a 531 kB upload) on `#47`, unchanged.
   Isolates: recurrence. It stalled in cycle 16, at the start of the 8th scan; the watchdog
   captured it (evidence 2) and the board came back by itself.
5. **Count the event instead of waiting for it.** The library calls its porting layer just
   before the wait (a log call, empty in ESP-IDF, with a fixed id) and around the read and
   the write (critical section enter; the first nested enter comes from the library's time
   conversion right after the target write). Glue code at those points counts the waits,
   reads the counter, and detects a miss (counter two ticks past the target, flag clear).
   Kernel `#48`. Isolates: how often the path runs (once per scan start, not per HCI
   command: 1000 Read Local Version commands gave 0 waits, 1 scan gives 1), and the miss
   itself as an event that can be counted without a 168 s stall.
6. **A fast reproducer**: `s31bt scancycle COUNT ON_MS OFF_MS` switches passive scanning on
   and off; the controller goes back to sleep within 30 ms, so this gives 10 wakes a second
   instead of one every 40 s. Controls: idle board, with continuous TCP traffic
   (`trafficloop.sh`), with a loop of process starts (`execloop.sh`), with 1 s between scans.
7. **Validate the detector**: rescue off (`bt lp 0`), wait for a detected miss, and see
   whether the stall follows. It did, once, on `#49`: message at 29.967 s, the Wi-Fi task
   back at 197.75 s (evidence 3). Then rescue on: detected misses no longer stall.
8. **Measure the timer itself, without the library** (`bt lp 2` in a payload built with
   `BT_LP_DEBUG=1`, during a scan so that the controller is awake and not using the target):
   with interrupts off, wait for a counter tick, wait a chosen part of the tick (timed with
   the CPU's `time` CSR, 320 counts per us, 5 counts per read), then enable, read the
   counter, write counter + k, and see whether the flag comes. 25 trials at each of 20
   phases for k = 1, 2, 3; once with the flag cleared a tick earlier and once just before
   the write, as the library does. Isolates: the hardware's rule from everything the library
   and the kernel do around it. Result in evidence 4.
9. **Time the library's own read-to-write stretch** as closely as it can be done from
   outside: the `time` CSR at the critical section enter before the read and at the nested
   enter after the write, with a histogram of that span for all waits and for the missed
   ones (`#50`, `#51`). Isolates: whether misses are the long spans.
10. **Move the function to SRAM and repeat 9** (`#52`, same debug glue). Isolates: whether
    the long spans are instruction fetches from flash for this function, as opposed to
    anything else that could hold the CPU for 5 us with interrupts off. Evidence 5.
11. **Compare the builds**: every build links the function at a different address, so the
    number of 64-byte cache lines that hold the instructions from the read to the write
    changes. Tabulate that against the miss rate (evidence 6).
12. **Final build and soak**: production payload with both parts of the fix, kernels `#55`
    and `#56`, the soak phases of `docs/radio/soak-wifi-bt-2026-12-13.md`.

## Evidence

### 1. The code (kernel `#47`, `objdump -d vmlinux`)

`r_sym_bt_aOsjkDNQyOII2OseK6av` (`libbtdm_common.a`, member `19.o`, section `.iram1.9`,
882 bytes; names in this library are obfuscated). `s4` is `0x2010d000`.

```
c02e6f74:  li    a0,0
c02e6f76:  jalr  r_sym_bt_ubZu...          old target, read from 0x2010d064, on a 32-bit time line -> s0
c02e6f88:  jalr  r_sym_bt_HkSB...          program the Bluetooth clock for that instant
c02e6f90:  sw    zero,28(s4)               flag (0x1c) = 0
c02e6f94:  jalr  wr_btdm_osal_hw_enter_critical
c02e6f9c:  sw    s5,64(s4)                 0x40 = 0x10000 (enable)
c02e6fa0:  lw    a4,72(s4)                 a4 = counter (0x48)              <- the read
c02e6fa4:  li    a3,2
c02e6fa6:  sub   a5,s0,a4
c02e6faa:  slli  a5,a5,0x8
c02e6fac:  srli  a5,a5,0x8                 (old target - counter), 24 bits
c02e6fae:  bltu  a3,a5,c02e7064            more than 2 ticks away: rewrite the target
c02e6fb2:  beqz  a5,c02e705a
c02e6fb4:  li    a0,0
c02e6fb6:  jalr  wr_btdm_osal_hw_exit_critical
c02e6fca:  jalr  wr_btdm_log_internal_x2   (id 0x200c2092; empty function in ESP-IDF)
c02e6fd2:  lui   a4,0x2010d
c02e6fd6:  lw    a5,28(a4)                 flag
c02e6fd8:  zext.b a5,a5
c02e6fdc:  beqz  a5,c02e6fd6               <- the wait, no time limit; the stall's program counter
...
c02e7064:  addi  a0,a4,2                   counter + 2
c02e7068:  slli  a0,a0,0x8
c02e706a:  lui   a5,0x2010d
c02e706e:  srli  a0,a0,0x8
c02e7070:  sw    a0,100(a5)                target (0x64) = counter + 2      <- the write
c02e7076:  jalr  r_sym_bt_yY1d...          to the 32-bit time line (enters a nested critical section)
c02e7082:  jalr  r_sym_bt_HkSB...          program the Bluetooth clock again
c02e7086:  j     c02e6fb4
```

The function is the controller's wake from sleep (it calls the porting layer's wake hook,
re-enables the timer's capture, checks the modem timer, and takes this branch when the
controller's own wake target is not due). Only this function reads `0x2010d01c`, so this is
the only wait on that flag in the payload.

### 2. The stall, captured (kernel `#47`, 2026-12-13, soak cycle 16)

Console (board time in brackets; the last cycle line before it carries the counters):

```
06:18:41.217 cycle 15 t 35718 ping 10/10 avg/max 16.539/25.111 down rc=0 8648kbit/s up rc=0 2871kbit/s carrier 1 ... sram 70672/131024 miss 8905 ... i124 36362 i127 212 disc 0
[35718.096230] s31radio: internal SRAM exhausted (1702 bytes asked)
[35722.599772] Bluetooth: hci0: command tx timeout
[35888.422220] s31radio: wifi: state: run -> init (0x7c0)
[35888.450177] s31radio: cfg80211: disconnected: reason 7 (802.11 reason code), signal -15 dBm, ... from the access point
[35900.068380] s31radio: cfg80211: connected: supplicant totals: EAPOL-Key frames received 14, sent 14, keys installed 14, handshakes completed 12
```

The command that timed out was sent at 35720.60 (the HCI core waits 2 s). The Wi-Fi task
ran again at 35888.35 (its own stamp inside the message): **167.75 s**. Host ping: last
reply 06:18:40.8, next 06:21:46.3, 185.4 s (the stall plus the rejoin).

JTAG, first halt at 06:18:54 (13 s into the stall), hart 1, named with `System.map`:

```
pc   0xc02e6fdc  r_sym_bt_aOsjkDNQyOII2OseK6av+0x254      (the same in all three halts, and 30 s and 120 s later)
ra   0xc02e6fd2  r_sym_bt_aOsjkDNQyOII2OseK6av+0x24a
priv 1  sstatus 0x00002022 (interrupts on)  a0 0x200c2092  a4 0x2010d000  a5 0  s4 0x2010d000  s5 0x00010000
fp (s0) 0xd4a55a4d   old target on the 32-bit time line (212 wraps, 0xa55a4d)
stack:  r_sym_bt_NWi3...+0xe8, r_sym_bt_Ceh2...+0x40, r_sym_ble_aQLj...+0xfe, r_sym_ble_aAg5...+0x1be,
        r_sym_bt_ipys...+0x78, r_sym_bt_WRgd...+0x5c, r_sym_bt_UcYE...+0x7a, s31k_task_body, s31r_call_on_stack, s31k_task_main
hart 0: pc arch_cpu_idle+0x8 (idle)
```

Low-power timer block at the three captures (`0x2010d000`, words at `0x18 0x1c`, `0x30`,
`0x3c`, `0x48`, `0x64`, `0x78`):

```
time      0x18 0x1c  0x30  0x3c      counter 0x48  target 0x64  0x78
06:18:54   2    0     1    00010001  00f7a713      00e458af     06f7a72d
06:19:24   2    0     1    00010001  0026aeba      00e458af     0626aed3
06:20:55   2    0     1    00010001  00b05459      00e458af     06b05473
healthy, controller asleep:
           2    1     0    00010000  (counting)    0014a1f7     021c4ce1
healthy, scanning:
           2    1     1    00010001  (counting)    00396575     0639cc28
```

The flag is 0 and the target is **behind** the counter: `0xf7a713 - 0xe458af` = 1,265,252
ticks = 12.65 s at the first capture, which puts the miss at 06:18:41.9, the second after
the last ping reply. The counter keeps counting (wrapped between the first two captures);
it reaches `0xe458af` again 2^24 ticks after the miss. Interrupt source 127 (the timer's
wrap) went from 212 to 213 during the stall: the timer's interrupt works, the loop does not
use it.

Modem clocks at the first capture: `MODEM_SYSCON` `00000100 7e601002 00000000 64646400
00000000 003fe7ff 10003802`, `MODEM_LPCON` `00000000 000018f4 00000314 00000001 00000000
00000000 0000000f 00000004 66660000`: the values of an awake controller (the idle board with
the controller asleep reads `clk_conf 10601002`, `clk_conf1 003de7ff`). Radio heap: 70672 of
131072 bytes in use (peak 131024), 8905 pool misses before the stall and the same number
after it.

The first occurrence (2026-12-12, console log of that session), same arithmetic:

```
[  353.926855] Bluetooth: hci0: command tx timeout          (command sent at 351.93)
[  372.946090] rcu: INFO: rcu_sched self-detected stall on CPU
[  498.975209]  s1 : 2f050c40 a0 : 200c2092 ...  s0 : 028dfc24
[  519.708636] s31radio: cfg80211: disconnected: reason 7 ...
[  528.199810] s31radio: cfg80211: connected: ...
```

519.71 - 351.93 = **167.78 s**. The board had recovered and rejoined when it was reset.

### 3. Detected miss, rescue off (kernel `#49`)

```
[   29.966921] s31radio: bt: low-power timer target missed (target, counter): 0028bc02 0028bc06
[   31.977723] Bluetooth: hci0: command tx timeout
[   51.960846] rcu: INFO: rcu_sched self-detected stall on CPU
[  114.972836] rcu: INFO: rcu_sched self-detected stall on CPU
[  197.788530] s31radio: wifi: state: run -> init (0x7c0)     (the Wi-Fi task's stamp inside: 197746)
[  197.803063] s31radio: cfg80211: disconnected: reason 7 ...
[  202.237923] s31radio: cfg80211: connected: ...
```

197.75 - 29.97 = **167.78 s**. JTAG during it: the same program counter, target `0028bc02`,
counter ahead. With the rescue on, on the same build: `wake waits 345, targets missed 6,
rescued 5 in 5 tries` (the sixth is the one above), 0 commands failed in 300 scans, and a
normal scan afterwards.

### 4. The timer's rule (kernel `#50`, `bt lp 2`, 25 trials per cell)

"written N tenths of a us after a tick" is the time from the counter's last change to just
after the target write; the target is the counter value read just before, plus k.

```
bt lp: probe: time CSR 3190 counts per counter tick (319 per us), one read of it costs 5 counts; flag was 1, ..., clear a tick before
bt lp: probe: target = counter + 1, written 4 9 14 20 24 tenths of a us after a tick: flag came 25/25 25/25 25/25 25/25 25/25
bt lp: probe: target = counter + 1, written 30 34 39 45 49 tenths of a us after a tick: flag came 25/25 25/25 25/25 25/25 0/25
bt lp: probe: target = counter + 1, written 54 59 64 69 74 tenths of a us after a tick: flag came 0/25 0/25 0/25 0/25 0/25
bt lp: probe: target = counter + 1, written 79 84 89 94 99 tenths of a us after a tick: flag came 0/25 0/25 0/25 0/25 0/25
bt lp: probe: target = counter + 2, written 5 9 14 19 25 tenths of a us after a tick: flag came 25/25 25/25 25/25 25/25 25/25
   (counter + 2 and counter + 3: 25/25 at all 20 phases)
```

With the flag cleared just before the write instead (`bt lp 3`): the same, the last phase
that works is 4.6 us and the first that fails 5.1 us (one trial of 25 failed at 2.1 us).
So: a target one tick ahead is taken when it is written in the first half of the tick and
lost when it is written in the second half. A target must be in the register about 5 us
(half a period of the 100 kHz clock) before the counter reaches it. Counter + 2 written in
the same tick as the read always has 10 us or more; written one tick later it is in the
position of "counter + 1", and written later than that it is behind.

### 5. Flash against SRAM (same debug glue, `s31bt scancycle N 30 30`)

Microseconds between the critical section enter before the counter read and the nested
enter after the target write, all waits and the missed ones:

```
#50 (flash)  idle, 602 waits      <1:89   <2:2    <4:83  <8:387  <16:41  more:0   missed 1:  <16:1
#51 (flash)  idle, 300 waits      <1:0    <2:0    <4:19  <8:252  <16:29  more:0   missed 11: <8:1 <16:10
#52 (SRAM)   idle, 600 waits      <1:537  <2:57   <4:4   <8:2    <16:0   more:0   missed 0
#52 (SRAM)   TCP traffic and a process start loop, 1500 more waits
                                  <1:1225 <2:221  <4:39  <8:11   <16:4   more:0   missed 0
```

Counter ticks from the library's read to the nested enter, `#51`: `0:153 1:145 2:2`, of
the missed ones `1:9 2:2`; `#52`: `0:551 1:49 2:0`.

With the function in SRAM the span is under 1 us nine times in ten; in flash it is 4 to
16 us, and 10 of the 11 misses of `#51` are in the 8 to 16 us class (a third of that class).

### 6. Miss rate against where the linker put the function

Addresses from each build's `System.map`; a cache line is 64 bytes
(`CONFIG_CACHE_L1_ICACHE_LINE_SIZE`). "Lines" are the lines, after the one that holds the
read, that hold instructions executed before the write.

| Kernel | Function at | Read, write at | Lines | Missed targets |
|---|---|---|---|---|
| `#47` | `c02e6d88` (flash) | `c02e6fa0`, `c02e7070` | 1 | 2 stalls in about 54 scan starts of the soak pattern (2026-12-12 and -13); `scancycle` not run |
| `#48` | `c02e70be` (flash) | `c02e72d6`, `c02e73a6` | 1 | 0 of 1784 (`scancycle` idle, under traffic, with process starts, 1 s apart; 10 scans of the soak pattern) |
| `#50` | `c02e7664` (flash) | `c02e787c`, `c02e794c` | 2 | 1 of 602 |
| `#49` | `c02e72e2` (flash) | `c02e74fa`, `c02e75ca` | 3 | 6 of 345 |
| `#51` | `c02e775e` (flash) | `c02e7976`, `c02e7a46` | 3 | 11 of 300 |
| `#52` | `2f04f238` (SRAM) | `2f04f450`, `2f04f520` | no cache | 0 of 2100 |
| `#55` | `2f04f238` (SRAM) | `2f04f450`, `2f04f520` | no cache | 0 of 778 (600 `scancycle`, 177 scans of soak phase a) |
| `#56` | `2f04f238` (SRAM) | `2f04f450`, `2f04f520` | no cache | 0 of 3,169 (300 `scancycle`, soak phases b and d: back-to-back scans, 131 `hci0` down/up rounds of 21 scans, power save on) |

`#48` to `#51` differ in debug code only; the Bluetooth library and the kernel driver are
the same.

## Measured and REJECTED (do not retry)

- **"The radio heap or the DMA pool ran out at that moment and an allocation failed."** The
  pool misses are the same number before and after the stall of `#47` (8905), every soak
  cycle with an upload has pool misses, and `#51` missed 11 targets in 300 wakes on an idle
  board with 0 failed allocations since boot. The "SRAM exhausted" lines before both
  stalls are the upload that ends just before every scan of that pattern.
- **"A modem clock was gated while the controller expected it"** (controller sleep against
  Wi-Fi modem sleep, coexistence). The clock registers at the stall are those of an awake
  controller, the low-power counter runs at 100 kHz throughout, Wi-Fi power save was off,
  and the timer alone reproduces the loss with nothing else running (evidence 4).
- **"A missed interrupt (source 124, 127 or 133) with the handler masked."** The wait is a
  polling loop in thread context with interrupts on (`sstatus` 0x2022); source 127 fired
  during the stall. No interrupt is involved in ending it.
- **"The wait is on a PHY or baseband state that Wi-Fi changed."** The register belongs to
  the low-power timer; only `libbtdm_common.a` touches `0x2010d000..0x2010dfff` (the Wi-Fi
  libraries use `0x2010e000` and `0x2010f000`).
- **"Every HCI command wakes the controller, so a command loop reproduces it."** 1000 Read
  Local Version commands 2 and 20 ms apart: 0 waits. Only starting radio activity (a scan)
  takes this path. The first reproducer written (`s31bt wake`) was removed again.
- **"TCP traffic, or process starts on the other CPU, cause it."** On `#48`: 0 of 800 under
  continuous download and upload, 0 of 500 with a loop of process starts, 0 of 120 with
  both and 1 s between scans. The misses of `#49` to `#51` came on an idle board. Load
  matters only through what it does to the instruction cache; it is not needed.
- **"A cache operation in OpenSBI on the other CPU blocks the fetch"** (the kernel asks
  OpenSBI to write back and invalidate cache lines for executable pages). A flag around
  those calls, sampled in the window: 0 of 345 windows had one running, including the 6
  missed ones; 282 such calls in all since boot, none in steady state.
- **"The Bluetooth clock is programmed too late"** (the library programs it after the
  target write, and that code is in flash too). `#49` had two calls of 8 us and more
  between the target write and that programming in every wake: 339 of 345 waits were fine.
  Only the read-to-write stretch matters.
- **"Clearing the flag races with the timer setting it."** The probe gives the same
  threshold with the flag cleared a tick before the write and just before it.
- **"An edge of the timer clock between the read and the write always loses the target."**
  No: counter + 2 written anywhere in the following tick's first half still works; the
  rule is the 5 us in evidence 4.
- **"Emptying the cache line that holds the write makes it miss every time"** (`bt lp 4`:
  OpenSBI's range invalidate for that one line before every critical section). 2 misses in
  300 against 11 in 300 without it on the same build. The call changes more than that line
  (the span histogram moved towards shorter, not longer). Not usable as evidence either
  way; the SRAM build is the test that worked.
- **A build with controller sleep off** as an A/B was not made: the path does not exist
  without sleep (the function is the sleep module's), and the cause was shown directly.

## Measurement traps hit

- **"Reset needed" was an assumption.** Both the first report and the task repeated it.
  The log of the first occurrence already showed the board rejoining 177 s later. Wait
  three minutes before resetting a board that spins.
- **"Baseband register"** came from the address being near the Bluetooth MAC. Look the
  base address up (`reg_base.h`) before naming a register.
- **The watchdog fired on my own reflash** (no ping for 14 s) and halted the board over
  JTAG while it booted. Nothing broke, but the "hang" directory it wrote is not a hang.
  Stop the watchdog before flashing.
- **`pkill -f sk.sh` over ssh killed the ssh session's own shell**, whose command line
  contains the pattern (exit 255, looked like the board had gone). Kill by pid from `ps`.
- **The console log level differs after a reboot.** On the long-running `#47` it was
  `1 4 1 7` (set by an earlier session); a fresh boot has `7 4 1 7`, and then every
  `pr_info` of the statistics goes to the USB console from the radio CPU. Set it before
  comparing runs. With level 1 an RCU stall is not on the console: the watchdog has to
  rely on ping, and `dmesg` has to be asked for.
- **`echo stat > /proc/s31radio` is not a command** (`Invalid argument`); it is `wifi stat`
  or `bt stat`. The first version of the soak script printed empty statistics.
- **OpenOCD read zeros for kernel virtual addresses** (stacks, text) in all three of its
  translation modes. Read the physical address: data and stacks at `va - 0xc0800000 +
  0x50000000`, XIP text at `va - 0xc0000000 + 0x40400000` (`scripts/jtag-capture.sh` does).
- **Timing with the kernel's clock from inside the path is too slow to be a measurement**:
  `s31k_time_us()` costs 8 us and more per call here, which is the size of the effect. Its
  histogram (`#49`) showed nothing; it also moved the code and raised the miss rate. The
  `time` CSR costs 16 ns.
- **Parsing `dmesg | tail -n 32` after `r <addr> 32`** shifts by one register whenever
  another message lands in between; two of eight samples looked like a different timer
  state. Match on the address, not the position.
- **A miss rate belongs to one build.** `#48` gave 0 of 1784 and would have "shown" that
  the problem was gone. Adding or removing debug code moves the function across cache line
  boundaries (evidence 6).

## Open, not yet answered

- How long one instruction cache refill from flash takes on this board, and why. The span
  histograms say "several microseconds"; the flash runs in quad mode. A refill that took
  under 1 us would have made this bug invisible. It also bears on throughput.
- Whether ESP-IDF itself can lose the target. With the code in RAM the read-to-write
  stretch is tens of nanoseconds, so only something that holds the CPU there for 5 us
  would do it. Not tested under ESP-IDF.
- Other code of the Bluetooth libraries that ESP-IDF keeps in RAM and this port runs from
  flash: 7.5 KB more of `libbtdm_common.a` and 45 KB of `libble_app.a` (advertising,
  connection and sleep paths). Passive scanning does not use most of it. The same kind of
  deadline may exist there; nothing was measured. There is 2.6 KB of SRAM left in the
  window.
- The rescue programs the Bluetooth clock the way the library does, with library functions
  called by their obfuscated names and one offset into the library's sleep state. A new
  library release changes the names and fails the link, which is intended; the offset
  would have to be read again from the disassembly.
- The rescue has not run on a build that has the function in SRAM (there were no misses to
  rescue). It ran 19 times on `#49` and `#51`.
- What `0x2010d030`, `0x3c` bit 0 and the high byte of `0x78` are exactly (they follow the
  controller being awake).
- After a stall without rescue, `hci0` was left scanning (the scan's enable took effect
  when the controller came back, the tool had given up), and later scans failed with
  status 0x0c until `s31bt down; s31bt up`. Not a fault of its own; it cannot happen with
  the rescue.
