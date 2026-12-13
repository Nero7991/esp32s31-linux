# Idle stages 0 to 2: result on hardware (2026-12-12)

Board: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0, XIP radio kernel, 32 MB. Plan:
`docs/power/idle-and-light-sleep-plan.md` (stages 0, 1 and 2 of its section 5). Raw capture:
`docs/logs/2026-12-12_hw-power-idle-stage1-2.txt`. There is no current meter; everything
below is counters, registers and the die temperature sensor.

## Result in short

| Stage | What | Result |
|---|---|---|
| 0 | Baseline on kernel `#30` | recorded |
| 1a | `CONFIG_NO_HZ_IDLE`, radio OS layer waits in `TASK_IDLE` | **pass on function and counters, with a cost**: timer interrupts 500/s to 27/s, load average 3.0 to 0.1, radio regression passes; download throughput falls by about 15 %; no temperature change |
| 1b | `CONFIG_HIGH_RES_TIMERS` | **pass, no effect**: same counters, same throughput as 1a. Timer resolution is not what holds throughput at 2 Mbit/s |
| 2, Wi-Fi | Modem sleep through `iw dev wlan0 set power_save on\|off`, default off | **pass**: die temperature falls by 5 to 6 C with it on (8 C together with Bluetooth sleep, 49 to 41 C on the final image); the price is 220 to 270 ms average latency for traffic that arrives unasked and up to 10 % of throughput |
| 2, Bluetooth | Controller sleep (the controller releases the PHY between its events) | **pass**: needed for the second half of the saving; scans unchanged |
| 2, slow clock | Measured slow clock | not needed: modem sleep kept the association and its beacon timing with the constant in place |

The board runs kernel `#36` with all of it, joined to the stored network, power save off (the
default). A copy is in `src/known-good-36/`.

**The one decision left to the owner:** tickless idle costs download throughput and buys
nothing measurable today. It is kept because every deeper idle state needs it and because
the request was for the idle loop to stop ticking. Going back is three lines in
`tools/radio-payload/kernel.config` (see "Images and switching").

## What changed

Kernel, branch `esp32s31-zero/radio-wip` of `src/linux` (local, not pushed):

| Commit | Subject |
|---|---|
| `2b4ec705b` | platform: esp32s31-radio: wait in TASK_IDLE in the OS layer |
| `2ea9cc93e` | platform: esp32s31-radio: Wi-Fi modem sleep through cfg80211 power save |

Stage 1b has no kernel commit: the OS layer's timers were hrtimers already
(`esp32s31-radio-osal.c`, `s31k_timer_*`), so `CONFIG_HIGH_RES_TIMERS` alone changes them from
"next 4 ms tick" to "on time". The clockevent driver needed nothing either: it registers one
one-shot comparator per CPU (`CLOCK_EVT_FEAT_ONESHOT`), its counter runs from the crystal and
does not stop in `wfi`, and the clocksource is marked continuous, which is all that tickless
and high resolution mode ask for. `/proc/timer_list` shows `.nohz : 1` and
`.hres_active : 1` on both CPUs.

This repository:

- `tools/radio-payload/kernel.config`: `CONFIG_NO_HZ_IDLE=y`, `CONFIG_HZ_PERIODIC=n`,
  `CONFIG_HIGH_RES_TIMERS=y`. The kernel configuration of the radio image comes from this
  file (applied by `sync-kernel.sh`), not from the Buildroot fragment, so
  `configs/radio-xip-usb-console.fragment` is unchanged.
- `tools/radio-payload/glue/s31_glue.c`: `s31w_set_ps()` (maps on to `WIFI_PS_MIN_MODEM`, off
  to `WIFI_PS_NONE`, and keeps the mode over a stop and start of the library),
  `s31w_ps_stat()`, counters in the PHY enable and disable hooks. `exports.txt`: the two names.
- `tools/idf-bt-hci-ref/sdkconfig.defaults`: `CONFIG_BT_CTRL_SLEEP_ENABLE=y`,
  `CONFIG_BT_CTRL_LP_CLK_SRC_MAIN_XTAL=y`. The reference build in
  `src/idf-apps/bt-hci-ref` must be made again from it before `build.sh`
  (`docs/radio/stage6a-bt-controller-in-kernel.md` has the command).
- `tools/radio-payload/glue/bt/s31_bt_rtos.c`: seven `sleep_retention_*` functions that
  succeed and keep nothing. The controller's baseband code asks for register retention when
  it is built with sleep; retention is for light sleep with the modem powered down, which
  Linux does not enter.

Payload: 869272 bytes of text (867506 without the Bluetooth sleep code). `xipImage`
5,572,364 (`#30`) to 5,602,124 bytes (`#36`), 76.3 % of the 7 MiB slot.

## Before and after

Idle means: joined, `hci0` up and not scanning, nothing running but the idle script itself,
60 s window after five minutes of settling (`#30`: two minutes, at 20 minutes of uptime).
Rates are per second. Temperatures are the range of the readings from the third minute on
(`#30`: of that window). Throughput is the mean of four `s31soak` cycles without a
BLE scan; the latency column is 50 pings from the workstation to the board.

| | `#30` baseline | `#31` 1a | `#32` 1b | `#36` final, power save off | `#36` final, power save on |
|---|---|---|---|---|---|
| Timer interrupts, hart 0 / hart 1 | 250.0 / 250.0 | 11.1 / 15.1 | 11.5 / 16.0 | 11.8 / 21.8 | 12.8 / 32.2 |
| Wi-Fi MAC interrupt (source 120), hart 1 | 13.7 | 14.3 | 16.1 | 25.5 | 21.2 |
| Wi-Fi interrupt, source 122, hart 1 | 9.8 | 9.8 | 9.8 | 9.8 | 15.6 |
| Bluetooth interrupt (source 124) | 0 | 0 | 0 | 0 | 0 |
| Idle share of `/proc/stat` | 98.0 % | 97.7 % | 97.4 % | 96.6 % | 95.4 % |
| Load average | 3.04 to 3.32 | 0.03 to 0.23 | 0.08 to 0.17 | 0.02 to 0.10 | 0.01 to 0.09 |
| Die temperature, C | 50.7 to 51.5 | 49.3 to 50.2 | 49.8 to 50.7 | 48.9 to 49.3 | 41.0 to 41.9 |
| Ping from the workstation, min/avg/max ms | 8.3 / 14.1 / 49.2 | 8.8 / 31.1 / 727.8 (one outlier) | 8.9 / 16.8 / 36.4 | 9.7 / 18.5 / 43.1 | 17.9 / 254.6 / 481.1 |
| Download, kbit/s | 2103 | 1790 | 1799 | 1668 | 1511 |
| Upload, kbit/s | 1529 | 1374 | 1408 | 1288 | 1258 |
| BLE passive scan, reports per second | 47, 49 | 41, 42 | 38, 41, 42 | 44, 45, 47 | 106, 112 |
| PHY enable calls by the Wi-Fi library | not counted | not counted | not counted | only around scans | 8.5 per second |

Notes on the table:

- The MAC interrupt rate follows the traffic on the network (broadcasts, and the ssh session
  of whoever measures). It was 14 to 16 per second in the afternoon and 21 to 26 in the
  evening with power save off and on alike; it is not a measure of the driver. Source 122
  is the better indicator: 9.8 per second (one per beacon) with the receiver always on, 15.6
  with modem sleep.
- The `#30` idle window is the third one taken; the first two had another session's `top`
  running on the board (see "What failed").
- The `#31` idle window was taken with `hci0` down (it is down after a boot until
  `s31bt up`). `#32` with `hci0` up reads the same, so the state of `hci0` does not show in
  these counters.
- The `#30` ping figure was taken while that `top` ran; a second run on `#30` gave
  8.2 / 26.1 / 608.4 with one outlier. One reply in 50 at 600 to 700 ms occurs on every
  build.

### Intermediate builds, power save on

These show which part of the saving comes from where. Same procedure, 5 minutes of settling.

| Build | Tick | Bluetooth controller sleep | Wi-Fi power save | Die temperature, C | hwmon code |
|---|---|---|---|---|---|
| `#32` | stops in idle | no | no such switch (off) | 49.8 to 50.7 | 146 |
| `#33` | stops in idle | no | on | 44.5 to 45.8 | 134 to 138 |
| `#33` | stops in idle | no | off, straight after | 50.2 to 51.1 | 147 to 150 |
| `#34` | periodic | no | on | 44.5 to 45.8 | 135 |
| `#35` | stops in idle | yes | on | 40.1 to 41.9 | 126 to 128 |

`#33` is the stage 2 kernel before Bluetooth sleep, `#34` the same source with the periodic
tick, `#35` the same as `#36` plus a temporary benchmark command.

## Stage 0: baseline

Kernel `#30`, uptime 20 to 28 minutes.

- Tick: 250.0 timer interrupts per second on each hart, as configured.
- Radio: source 120 (Wi-Fi MAC) 13.7 per second, source 122 9.8 per second (one per beacon:
  the beacon interval is 102.4 ms), both on hart 1. Bluetooth sources 124, 127 and 133: none
  while not scanning.
- Load average 3.0: the three radio threads in `TASK_UNINTERRUPTIBLE`, as the plan said.
- Temperature after five minutes: 50.7 to 51.5 C (codes 147 to 149). The same board read 47
  to 48.5 C in the morning; the room was not measured.
- `HP_SYSTEM_CPU_WAITI_CONF` (`0x20586118`) reads `0x00000001` in the kernel: the force-on
  bit is set, the delay field is 0. The plan's `devmem` would have read 0 (see "What failed").
- Throughput and latency: table above. With a 25 s BLE scan in every second cycle
  (`s31soak ... 4 ble`): download 2352 2156 2225 2051, upload 1450 1283 1430 1336 kbit/s,
  947 and 965 advertising reports per scan.

The plan's "same with `wlan0` down" was done at the end, on `#36` (see "The final image").
Not done from the plan's stage 0 list: clearing the WAITI force-on bit to see whether `wfi`
then gates the core clock (a write that can hang the board; left for a session with the
owner present), and a dump of the PMU state.

## Stage 1a: tickless idle and the load average

- Timer interrupts: 250 per second and hart to 11 (hart 0) and 15 (hart 1). What remains on
  hart 1 is the radio (10 beacons, the PHY tracking timer, library timers), on hart 0 the
  shell loop of `s31wifi` and kernel housekeeping.
- Load average: 0.03 to 0.23 at idle.
- Function call interrupts between the harts rose from 0.4 and 3.1 to 5.6 and 7.5 per
  second.
- Temperature: 49.3 to 50.2 C against 50.7 to 51.5 C. That is within what the room and the
  preceding activity move it; the comparison with the periodic tick under power save
  (`#33` against `#34`, table above) shows no difference at all. The plan predicted "under
  1 mA, 0 codes".
- Regression: 20 of 20 scans while associated (18 to 24 BSS), reconnect 7 s after
  `iw dev wlan0 disconnect` (the driver reports `connected after 2543 ms`), 5 of 5 pings,
  WPA self-test `44 checks, 0 failed`, 300 times `/bin/true` in 15.3 s, BLE scan 408 reports
  in 10 s. The kernel log lines that match oops, bug, warn, abort, assert, panic, stall or
  fail were read: RCU start-up messages, the missing `regulatory.db`, `rdinit`, the PHY
  calibration data notice and the self-test's own lines. No oops, BUG or WARNING.
- **Throughput fell:** download 2103 to 1790 kbit/s, upload 1529 to 1374. Shown to be the
  tick mode and not the `TASK_IDLE` change by building the same source with the periodic
  tick (2089 and 1429). Record:
  `docs/debugging/2026-12-12_nohz-idle-costs-download-throughput.md`.

## Stage 1b: high resolution timers

- Same idle counters as 1a (11.5 and 16.0 timer interrupts per second).
- Regression: 20 of 20 scans, reconnect in 7 s, self-test 44 of 44, BLE scan 425 reports in
  10 s, no oops, BUG or WARNING.
- Throughput: 1799 down, 1408 up, against 1790 and 1374 without. With BLE scans alongside:
  1754 1661 1760 1720 down and 1349 673 1327 981 up (1a: 1773 1799 1812 1621 and 1445 1246
  1430 1026); the two low upload cycles coincide with the radio heap running out (74
  fallbacks to kmalloc in that run, none in the 1a run). One run each, so this is not
  evidence of a difference.
- Kept: it does no measurable harm and the plan wants it under modem sleep. Modem sleep
  turned out to work without it as well (`#34`).

## Stage 2: Wi-Fi modem sleep

`iw dev wlan0 set power_save on` reaches the library as `esp_wifi_set_ps(WIFI_PS_MIN_MODEM)`
on the command thread; `off` is `WIFI_PS_NONE`. cfg80211 keeps the state per interface and
repeats it at every `ip link set wlan0 up`; a reconnect keeps it (the library logs
`pm start, type: 1` at the next association). `iw dev wlan0 get power_save` reads it back.
The default is off.

With it on (`#33`, Bluetooth controller enabled and not sleeping):

- The library calls its PHY disable and enable hooks once per beacon: 3540 calls each in
  426 s, 8.3 per second.
- Source 120 falls from 13.5 to 9.1 interrupts per second, source 122 rises from 9.8 to
  15.6. Timer interrupts on hart 1 rise from 17 to 22 per second (the library's sleep
  timers).
- Die temperature 44.5 to 45.8 C, against 49.8 to 50.7 C on the build before and 50.2 to
  51.1 C when switched off again in the same boot.
- Ping from the workstation: 37 / 261 / 521 ms (min/avg/max) against 9 / 16 / 40. A frame
  for a sleeping station waits at the access point for a beacon. Pings from the board to the
  gateway are unchanged (16 to 22 ms): the board is awake when it has just sent.
- Throughput: 1576 down and 1241 up against 1752 and 1309 (10 and 5 % less). On the periodic
  tick kernel `#34`: 1961 and 1443 against 2089 and 1429.
- BLE scans see more while Wi-Fi sleeps: 99 to 125 reports per second against 41 to 47, and
  about 1300 per 25 s scan under traffic against 900. The two radios share one receiver.
- Regression with power save on: 20 of 20 scans (13 to 30 BSS), reconnect in 9 s, self-test
  44 of 44, BLE scan 1165 reports in 10 s, no oops, BUG or WARNING. The association held
  whenever power save was on (carrier 1, no disconnect event): 12 minutes in one stretch on
  this build, 13 on `#34`, 14 on `#35`.
- The modem clock gate registers that `wifi stat` prints read the same as with power save
  off in this build (`clk_conf 7e601002`, `clk_conf1 003fe7ff`): with the Bluetooth
  controller holding the PHY, the Wi-Fi library's PHY disable does not close the RF
  (ESP-IDF's `esp_phy_disable` only does that when the last modem leaves). The 5 C therefore
  come from what the Wi-Fi MAC and baseband gate themselves.
- The temperature sensor keeps working: the hwmon reading follows the modes in both
  directions and its codes are plausible (126 to 150). The plan's concern about
  `phy_xpd_tsens()` did not materialise.
- The slow clock constant (`slowclk_cal_get_w`, 30117) was left as it is. No beacon timeout
  and no disconnect occurred, with 4 ms timers (`#34`) or exact ones.

## Stage 2: Bluetooth controller sleep

Chosen over "leave the controller disabled until `hci0` is opened". That alternative is not
contained: registering `hci0` makes the Bluetooth core power it on once to read the
controller's features, a failed first open leaves the device in its set-up state where the
management interface does not list it, and once enabled the controller still could not be
disabled (no task deletion in the OS layer).

Controller sleep needed no kernel change: two options in the reference build, and seven
stub functions in the glue. At boot the controller logs `Using main XTAL as clock source` and
`Bluetooth modem sleep is enabled`. Its sleep and wake callbacks are ESP-IDF's unmodified
`btdm_lp.c` (`esp_phy_disable(PHY_MODEM_BT)` and `esp_phy_enable`), with the 400 us lead that
ESP-IDF uses without light sleep. The low-power clock is the 40 MHz crystal divided to
100 kHz, so no calibration of the RC oscillator is involved.

- With Wi-Fi power save on as well (`#35`): 40.1 to 41.9 C, another 4 C below Wi-Fi modem
  sleep alone, and the modem clock gates are now seen closed in `wifi stat`:
  `clk_conf 10601002` (was `7e601002`), `clk_conf1 003de7ff` (was `003fe7ff`).
- BLE scans: 40 and 43 reports per second with Wi-Fi power save off, 100 to 106 with it on,
  the same as without controller sleep.
- Regression (power save on): 20 of 20 Wi-Fi scans, reconnect in 8 s, self-test 44 of 44,
  BLE scan 1039 reports in 10 s, no oops, BUG or WARNING, no "mutex lock would block" from
  the OS layer.
- Throughput with power save on: 1627 down, 1311 up (without controller sleep 1576, 1241).

## The final image, `#36`

Kernel `2ea9cc93e`, payload with controller sleep, power save off after boot.

- Default state (power save off): 20 of 20 scans, reconnect in 9 s, self-test 44 of 44, 300
  times `/bin/true` in 17.1 s, BLE scan 442 reports in 10 s, no oops, BUG or WARNING. During
  this run the access point also rekeyed the group key once (supplicant totals went from 2
  frames, 2 keys, 1 handshake to 5, 5, 3 across one rekey and the reconnect), without a
  disconnect.
- Die temperature with power save off: 48.9 to 49.3 C (code 144), about 1 C below `#32`.
  With the Wi-Fi receiver always on, Bluetooth sleep alone has little to release.
- Download 1668, upload 1288 kbit/s with power save off: 5 to 7 % below `#32` and `#33`
  (1799 and 1752 down). Runs of one build agree within 3 %, so this may be a small cost of
  the controller's sleep and wake calls; it was not isolated.
- Power save on: 41.0 to 41.9 C (codes 127 to 129), modem clock gates closed in `wifi stat`,
  11 minutes without a disconnect or a beacon timeout, the only disconnect in the log being
  the one the regression asks for.
- With `wlan0` down for five minutes (library stopped, `s31wifi` paused, Bluetooth
  controller enabled and asleep): 34.9 C (code 111) and still falling slowly, no radio
  interrupt at all, 3.4 timer interrupts per second on hart 0 and 2.1 on hart 1. That is
  the floor the idle loop itself reaches today, and it puts the radio's share of the idle
  temperature rise at 14 C or more out of the 49 C reading. Modem sleep recovers a little
  over half of it.
- After `ip link set wlan0 up`, cfg80211 applied power save again by itself
  (`power save on` in the log, `pm start, type: 1` at the association); `s31wifi` rejoined
  in 7 s.
- Left with power save off and `hci0` down, as after a boot.

## Exact commands

All on the workstation; `<addr>` is the board, `<host>` the workstation, `<port>` the board's
serial port. The scripts are small wrappers written for this session around the commands
shown.

```
# idle counters, on the board (ssh root@<addr> 'sh -s 300 60' < idle.sh)
s31bt up                                   # hci0 is down after a boot
killall -STOP top                          # another session's, continued afterwards
sleep 300                                  # temperature and load printed every 60 s
cat /proc/uptime; grep -E 'systimer|s31radio|acm|IPI0|IPI1' /proc/interrupts; grep '^cpu' /proc/stat
sleep 60
(the same three again; the rates are the differences divided by the uptime difference)
cat /sys/class/hwmon/hwmon0/temp1_input /sys/class/hwmon/hwmon0/raw /proc/loadavg

# latency and throughput
scripts/soak-server.py <host> 8731 &       # on the workstation
ping -c 50 -q <addr>
ssh root@<addr> 's31soak <host>:8731 4 ble'
ssh root@<addr> 's31bt up; s31bt lescan 10; sleep 2; s31bt lescan 10; s31soak <host>:8731 4'

# regression, detached on the board (it drops its own ssh connection)
20 x: iw dev wlan0 scan > /tmp/sc.txt; grep -c '^BSS ' /tmp/sc.txt
300 x /bin/true
s31bt up; s31bt lescan 10
killall -STOP s31wifi; iw dev wlan0 disconnect
echo "wpa selftest" > /proc/s31radio; dmesg | grep 'selftest:' | tail -1
killall -CONT s31wifi                      # s31wifi joins the stored network again
ping -c 5 -q <gateway>
dmesg | grep -iE 'oops|bug|warn|abort|assert|panic|stall|fail|unable|rcu:'    # read, not counted

# power save
iw dev wlan0 set power_save on; iw dev wlan0 get power_save
echo "wifi stat" > /proc/s31radio; dmesg | grep -E 'stat: power save|wifi stat:' | tail -3
iw dev wlan0 set power_save off

# a register, read in the kernel
echo "r 20586118" > /proc/s31radio; dmesg | tail -1

# build and flash
(cd src/idf-apps/bt-hci-ref && . <esp-idf>/export.sh && idf.py --preview set-target esp32s31 && idf.py build)
tools/radio-payload/build.sh
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
BR_OUT=out-radio tools/radio-payload/flash-radio.sh <port> kernel-only
```

Only the kernel slot (`0x500000`) was written, seven times (`#31`, `#30` again, `#32` to
`#36`); the device tree and root
filesystem on the board are still those of `#30`. Every flash went through esptool's own
reset; BOOT was never needed.

## What failed, and why

- **Tickless idle costs throughput** (above, and the debugging record). Not fixed.
- **The first two baseline windows were spoiled by another session.** A second ssh login ran
  `top` and later a test web server on the board while this work measured. Its `top` put the
  idle share at 88 to 91 % and the MAC interrupt rate at 29 to 42 per second. One instance was
  killed before it was understood not to be ours; later windows pause it with `SIGSTOP` and
  continue it. Each kernel flash rebooted the board under that session and emptied its
  `/tmp` (its files were copied back once, after the first flash).
- **`devmem` cannot read peripheral registers.** In user space every peripheral address reads
  0 and writes do nothing, so the plan's `devmem 0x20586118` would have answered "0, not
  forced on", the opposite of the truth. Use the `r` command of `/proc/s31radio`. A test
  program that polled the systimer through `/dev/mem` spun until killed; it changed nothing.
- **The first BLE scan of the 1a regression failed** with "Network is down": `hci0` is down
  after a boot. Repeated after `s31bt up`; the script now does that first.
- `iw dev wlan0 get power_save` on `#30` to `#32` answers `Not supported (-95)`: the
  operation did not exist before stage 2.

## Not verified

- **Current.** Everything about power is the die temperature: 0.44 C per code, a room that
  was not measured, a calibration against the datasheet that the plan itself calls weak
  (0.12 to 0.15 C per mA). By that calibration 5 C is 35 to 45 mA, 8 C (the final image, on
  against off) 55 to 70 mA and 14 C (`wlan0` down) 95 to 120 mA. That is inference, not
  measurement.
- Whether the Bluetooth controller really sleeps between events when a host stack keeps it
  busy (advertising, connections). Only standby and passive scanning ran; nothing was
  transmitted over Bluetooth.
- What Bluetooth controller sleep costs or saves on its own with Wi-Fi power save off: the
  final image reads about 1 C lower and 5 to 7 % slower than the builds before it, one run
  each, not isolated.
- Modem sleep over hours, at weak signal, with the access point lost and found, with a DTIM
  period other than this network's, on an open network, with PMF. One access point, about
  an hour in all.
- The maximum modem sleep mode (`WIFI_PS_MAX_MODEM`, listen interval) is not reachable; `on`
  is always the minimum mode.
- Whether the latency of 220 to 270 ms is one DTIM period of this access point or several
  beacons missed; the DTIM period was not read.
- The slow clock period. The constant was never measured because nothing needed it.
- A cpuidle driver, residency counters, anything in M-mode: later stages.
- The non-XIP kernel, the hello-python image: not built with these options.

## Images and switching

On the board: SPL and U-Boot untouched; `0x300000` and `0xC00000` as in `src/known-good-30`;
`0x500000` `xipImage` `#36`.

| Directory | Kernel | Contents |
|---|---|---|
| `src/known-good-30/` | `#30` | before this work |
| `src/known-good-31/` | `#31` | stage 1a |
| `src/known-good-32/` | `#32` | stages 1a and 1b |
| `src/known-good-36/` | `#36` | stages 1a, 1b and 2 (on the board) |

Each has a `RESTORE.txt` with the esptool command.

Back to the periodic tick with everything else kept: in `tools/radio-payload/kernel.config`
set `CONFIG_HZ_PERIODIC=y`, `CONFIG_NO_HZ_IDLE=n`, `CONFIG_HIGH_RES_TIMERS=n`, then
`BR_OUT=out-radio tools/radio-payload/sync-kernel.sh` and
`flash-radio.sh <port> kernel-only`. That configuration was measured as `#34` (without
Bluetooth controller sleep): baseline throughput, modem sleep works, same temperatures.

Without Bluetooth controller sleep: remove the two options from
`tools/idf-bt-hci-ref/sdkconfig.defaults`, rebuild the reference app, the payload and the
kernel.
