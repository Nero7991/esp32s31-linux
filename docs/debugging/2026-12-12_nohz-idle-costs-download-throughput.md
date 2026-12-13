# Tickless idle (NO_HZ_IDLE) costs about 15 % of Wi-Fi download throughput

## The question

2026-12-12, Waveshare ESP32-S31-Zero N32R32 (chip revision v0.0), XIP radio kernel, 32 MB,
joined to a WPA2-PSK network (802.11ax access point, channel 6), `hci0` up.

Power stage 1a (`CONFIG_NO_HZ_IDLE=y` plus the `TASK_IDLE` waits in the radio OS layer, kernel
build `#31`) passed every functional test, but `s31soak` reported a lower download rate than the
baseline kernel `#30` measured an hour earlier: about 1790 kbit/s against about 2100 kbit/s.
Is that the kernel change, and which part of it?

## The answer

It is `CONFIG_NO_HZ_IDLE`. The same source tree built with the periodic tick downloads at
2027 to 2127 kbit/s and with the tick stopped in idle at 1707 to 1814 kbit/s, on the same
board, network and hour. The `TASK_IDLE` change and `CONFIG_HIGH_RES_TIMERS` have no effect on
the rate. Upload loses 5 to 10 %.

What inside tickless idle costs the time was not measured. The likely place is the work done
at every entry to and exit from idle (inference, see "Open").

## Procedure

Each probe is `bench.sh` of the session (two 10 s passive BLE scans, then
`s31soak <host>:<port> 4`: per cycle 10 pings to the gateway, a 2 MB HTTP download from
`scripts/soak-server.py`, a 531 kB upload). Same host, same server process, no BLE scan during
the transfers, power save off, another session's `top` on the board paused with `SIGSTOP`.

1. `#31` (tickless, no high resolution timers): the suspect.
2. `#30` flashed back (kernel slot only, `src/known-good-30`): is the baseline of an hour ago
   still valid? Controls for the network and the access point having changed in between.
3. `#32` (`#31` plus `CONFIG_HIGH_RES_TIMERS=y`): does timer resolution matter?
4. `#33` (tickless, high resolution, stage 2 code): the later code at the same configuration.
5. `#34`: the `#33` source tree, built with `CONFIG_HZ_PERIODIC=y`, `NO_HZ_IDLE` and
   `HIGH_RES_TIMERS` off. It still contains the `TASK_IDLE` change. This isolates the tick
   mode from every source change.
6. Cost of one clock read, because tickless idle adds several per idle period: a temporary
   command in `/proc/s31radio` that times 10000 calls of `ktime_get()`, `sched_clock()` and
   one register read (not committed).

## Evidence

Download and upload, kbit/s, four cycles each, as printed by `s31soak`:

| Build | Tick | High res | Download | mean | Upload | mean |
|---|---|---|---|---|---|---|
| `#30` (baseline) | periodic | no | 2124 2088 2025 2176 | 2103 | 1465 1534 1573 1545 | 1529 |
| `#31` | stops in idle | no | 1801 1744 1814 1803 | 1790 | 1384 1340 1388 1384 | 1374 |
| `#32` | stops in idle | yes | 1803 1781 1805 1807 | 1799 | 1411 1388 1416 1416 | 1408 |
| `#33`, power save off | stops in idle | yes | 1707 1805 1718 1777 | 1752 | 1238 1307 1379 1311 | 1309 |
| `#34` (= `#33` source) | periodic | no | 2027 2102 2127 2099 | 2089 | 1501 1416 1344 1455 | 1429 |

The earlier run on `#30`, with a BLE scan in every second cycle (`s31soak ... 4 ble`), gave
2352 2156 2225 2051 down and 1450 1283 1430 1336 up; the same on `#31` 1773 1799 1812 1621 and
1445 1246 1430 1026.

Clock read cost, `#33`, in the kernel:

```
s31radio: tbench: ktime_get 1948 ns, sched_clock 1754 ns, register read 112 ns each (0)
s31radio: tbench: ktime_get 2259 ns, sched_clock 2070 ns, register read 153 ns each (0)
```

Idle wakeups for comparison (60 s, per second): `#30` 250.0 timer interrupts on each hart;
`#31` 11.1 on hart 0 and 15.1 on hart 1. Function call interrupts at idle rose from 0.35 and
3.1 per second (`#30`) to 5.6 and 7.5 (`#31`).

## Measured and REJECTED (do not retry)

- **"The network changed between the two runs."** `#30` flashed back gave 2103 kbit/s, the
  same as its first run (2196 with BLE scans, 2119 in the morning's 8 cycle soak).
- **"The `TASK_IDLE` waits slow the radio threads down."** `#34` has them and runs at the
  baseline rate.
- **"Jiffy resolution timers hold the throughput at 2 Mbit/s."** The radio OS layer already
  used hrtimers; without `HIGH_RES_TIMERS` they expire on the 4 ms tick. With it (`#32`):
  1799 against 1790 kbit/s down, 1408 against 1374 up. No change. Timer resolution is not
  what limits throughput.
- **"A clock read costs 10 microseconds, so the extra reads of tickless idle explain it."**
  A user space loop gave 11.1 to 11.6 us per `clock_gettime(CLOCK_MONOTONIC)` against 1.7 us
  per `getppid`. In the kernel the read itself is 1.8 to 2.3 us. The other 9 us are the system
  call's own path on this 32-bit kernel, not the counter. Five more reads per idle period are
  about 10 us, too little on its own for 15 %.
- **"Modem sleep needs tickless idle or high resolution timers."** Not a throughput point,
  but measured on the same builds: with power save on, `#34` (periodic, 4 ms timers) kept the
  association through the whole run and reached the same die temperature as `#33`
  (`docs/power/2026-12-12_idle-stage1-2-result.md`).

## Measurement traps hit

- **Another session was using the board.** A `top` started over a second ssh login ran during
  the first two baseline windows. busybox `top` costs 4 to 9 % of system time here and its ssh
  traffic doubled or tripled the Wi-Fi MAC interrupt rate (29 and 42 per second against 14).
  The idle script now pauses any `top` with `SIGSTOP` for the window, continues it afterwards
  and prints the list of user processes.
- **`devmem` reads 0 for every peripheral register.** `devmem 0x20586118` and a `/dev/mem`
  mapping of the systimer block both returned zeros in user space, also for registers known to
  be non-zero (`0x20587000` reads 1 in the kernel). Writes through the mapping had no effect
  either (systimer `CONF` unchanged). Read registers with `echo "r <address> [count]" >
  /proc/s31radio` instead. A test program that polled the systimer's VALID bit through
  `/dev/mem` therefore spun for ever and had to be killed.
- **`hci0` is down after a boot** (the Bluetooth core powers it off again after two seconds),
  so `s31bt lescan` fails with "Network is down" until `s31bt up`. An earlier session had left
  it up on `#30`, which hid this.
- The 10 s BLE scan count (38 to 49 reports per second while associated with power save off)
  varies by 20 % between runs of the same kernel. It cannot resolve a difference of 15 %.
- Single host-to-board ping runs contain outliers of 600 to 700 ms on every build (one in 50);
  compare medians or repeat.

## Open, not answered

- Which part of tickless idle costs the time. Candidates, none measured: the tick stop and
  restart at each idle entry and exit (two comparator reprogrammings, each with a counter
  snapshot under a lock shared by both harts, about five clock reads in all, through kernel
  text that is fetched from flash); the extra function call interrupts between the harts.
- Whether a cpuidle governor (which keeps the tick for short idle periods) would win the
  rate back. It needs a cpuidle driver, which does not exist for this board yet.
- Whether the non-XIP kernel shows the same loss (it cannot be tested: it hangs).
- What limits throughput at 2 Mbit/s in the first place. Still not known.
