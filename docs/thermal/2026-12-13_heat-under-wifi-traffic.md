# Heat under Wi-Fi traffic, and a thermal guard (2026-12-13)

Board: Waveshare ESP32-S31-Zero N32R32 (ESP32-S31NRV32, chip revision v0.0), bare, no heat
sink, lying in still air about a metre from the access point (signal -16 to -19 dBm, channel 6,
802.11ax, 20 MHz, WPA2-PSK). XIP radio kernel `#56` for the state measurements, `#58` and `#59`
for the guard. Peer: `scripts/soak-server.py` and `scripts/udp-peer.py` on a workstation that
is itself a Wi-Fi station of the same access point.

**There was no current meter and no ambient thermometer.** Every temperature here is the
on-chip sensor (`/sys/class/hwmon/hwmon0/temp1_input`). The room temperature is unknown and
was not controlled; the idle reading taken three times during the run is the only drift
control (53.3, 52.7 and 50.7 C). Power is inferred from temperature and from the datasheet's
current tables, never measured.

Capture: `docs/logs/2026-12-13_hw-thermal-states.txt` (state run, full 5 s series),
`docs/logs/2026-12-13_hw-thermal-guard.txt` (guard tests, range checks, regression, the
20 dBm against 5 dBm alternation) and `docs/logs/2026-12-13_hw-signal-baseline.txt`.

## The question

"The on-chip sensor reads about 50 C idle, 80 to 83 C under continuous Wi-Fi traffic and 87.3 C
after 110 s of uploads only (kernel #56, 20 dBm default transmit power, board about a metre
from the access point, signal -16 to -19 dBm). Is that safe, what burns the power, and what
should the system do about it?"

## The answer

1. **Safe or not cannot be read off a rated limit, because the datasheet gives none for the
   die.** The only temperature ratings are 85 C *ambient* for this part (datasheet v0.6,
   page 16, table 1-1; page 89, section 5.2) and 150 C storage (page 89, table 5-1). There
   is no junction temperature, no thermal resistance and no thermal shutdown in the
   datasheet or in the technical reference manual. 87 C on the die is therefore neither
   inside nor outside a published limit. It is 2 C above the highest ambient the part is
   rated for, and a part that may run in 85 C air has a die hotter than that, so 87 C by
   itself is not alarming (inference, not a rating). What is not acceptable is that
   **87 C was not a steady state**: a continuous upload at the default 20 dBm passed 90 C
   after 130 s and was still rising when the test stopped it (twice, TCP and UDP). Nothing
   limited it.
2. **What burns it, in the order of size** (steady readings, same hour):
   - The transmitter at full power: an upload at 20 dBm goes past 90 C; the same upload
     settles at 77 C at 15 dBm, 69 C at 8.5 dBm and 65 C at 5 dBm.
   - The receiver being on all the time: idle joined is 53 C, with `wlan0` down 37 C, with
     Wi-Fi power save on 43 C. Sixteen degrees of the idle reading are the radio listening.
   - The CPUs: two busy loops with the radio idle give 66 C, 13 C above idle. A download is
     the same 65 to 66 C: its heat is CPU work, not the radio.
3. **At this spot the default transmit power is never the fastest and often the slowest.**
   TCP upload at a 5 dBm limit: 8.0 to 8.8 Mbit/s in every one of 12 measurements. At the
   default 20 dBm: between 1.8 and about 8 Mbit/s, different from one boot and one half
   hour to the next, on the old and the new kernel alike; the cause was not found. Whether
   any of it holds away from the access point could not be tested (the board must not be
   moved), so the default stays at 20 dBm.
4. **The system now protects itself** (kernel `#59`): the sensor is a thermal zone with a
   passive trip at 80 C that lowers the Wi-Fi transmit power limit step by step, and a
   critical trip at 105 C that closes the radio and powers off. Under the same continuous
   upload the die now stays between 74 and 83.5 C (mean 77) instead of passing 90, at no
   cost in throughput here (5.9 Mbit/s over eight minutes).

## Limits and what the documents say

| Item | Value | Source |
|---|---|---|
| Ambient temperature, ESP32-S31NRV32 ("N", normal temperature) | -40 to 85 C, "the recommended temperature range of the environment outside an Espressif chip" | Datasheet v0.6, page 16, table 1-1 and note 2; referred to from page 89, section 5.2 |
| Storage temperature | -40 to 150 C | Datasheet page 89, table 5-1 (absolute maximum ratings) |
| Junction temperature, thermal resistance, power dissipation | not stated | searched datasheet and manual for junction, thermal, theta, dissipation |
| Thermal shutdown or over-temperature protection | none described | same search; the manual only offers a threshold interrupt of the sensor (chapter 35.4.4, page 1258) that software may use |
| Current, Wi-Fi transmit, 100 % duty | 377 mA (802.11b 1 Mbit/s at 21 dBm), 297 to 300 mA (g/n at 17 to 18 dBm), 265 mA (ax MCS9 at 15 dBm) | Datasheet page 91, table 5-5 |
| Current, Wi-Fi receive | 110 to 117 mA | same table |
| Current, radio off, 320 MHz | 25 mA both cores waiting, 91 mA both cores running CoreMark | Datasheet page 92, table 5-9 |
| Transmit power by rate | 21 dBm (11b), 20 (MCS0), 18 (HT20 MCS7), 15 (HE20 MCS9) | Datasheet page 94, table 6-2 |
| Sensor | 8-bit code, T = 0.4386 x code - 27.88 x offset - 20.52, five ranges: 50 to 125, 20 to 100, -10 to 80, -30 to 50, -40 to 20 C. "Each measurement range comes with specific measurement errors"; no figures | Manual pre-release v0.2, chapter 35.4.5 and 35.4.6, page 1259; datasheet pages 80 and 81 (features only) |
| Sensor error per range | below 1 C (-10 to 80), 2 C (20 to 100 and -30 to 50), 3 C (50 to 125 and -40 to 20) | ESP-IDF `components/esp_hal_ana_conv/esp32s31/temperature_sensor_periph.c`; not in the datasheet |

Both documents are preliminary. The datasheet recommends nothing about heat sinking. The
current tables agree with the order found here: receive costs about 90 mA over an idle chip,
busy CPUs about 65 mA, a transmitter at full power another 150 to 265 mA while it is on the
air.

Other parts on the board share the heat and have their own limits, not checked here: the
flash (GD25Q256, grade not read off the part) and the buck converter. The PSRAM is inside
the chip's package and is covered by the chip's rating.

## The sensor at the high end

Asked: are readings of 80 to 90 C inside the selected range, does the range switch work, and
does the unexplained idle difference of the sensor record bear on accuracy?

- **The range moves by itself above about 85 C, and the driver follows.** The PHY's mask ROM
  code reads the range register before every conversion and selects another range when the
  result is outside the one in use (`phy_tsens_temp_read_local` and `phy_tsens_dac_cal`,
  disassembled from `esp32s31_rev0_rom.elf`: above 79 the range for 20 to 100, above 99 the
  one for 50 to 125, both before the eFuse correction). Seen on the board under the
  20 dBm upload: range register 15 (offset 0) up to a reading of 84.4 C, then 7 (offset -1),
  without the driver writing it:

  ```
  13:04:33 ul20 2168.90 84426 221 15 0 -67
  13:04:38 ul20 2175.15 83549 213 15 0 -67
  13:04:45 ul20 2181.14 84674 160 7 -1 -67
  13:04:51 ul20 2187.75 84674 165 7 -1 -67
  ```

  So the readings of 85 to 91 C in this record were taken in the range for 20 to 100 C
  (stated error 2 C), not in a saturating default range. The 87.3 C of the soak record was
  most likely read the same way.
- **The statement in the sensor record that the PHY "keeps its own idea of the range" was
  wrong**: it reads the register every time. The driver may therefore move the range too,
  and since `#58` it does, with the ROM's rule, like ESP-IDF's
  `temperature_sensor_hal_get_degree()`. That matters for a board whose radio is not
  running: nobody else would move the range, and the default range ends at code 255, which
  is 98 C with this chip's correction, below the critical trip.
- **The ranges agree with each other.** `echo <offset> > /sys/class/hwmon/hwmon0/raw` fixes a
  range for a test (`auto` gives it back). Kernel `#58`, readings seconds apart:

  | Condition | offset 0 (-10 to 80) | offset -1 (20 to 100) | offset -2 (50 to 125) | offset 1 (-30 to 50) |
  |---|---|---|---|---|
  | idle, joined | code 159, 55.9 C | code 95, 55.7 C | not held, see below | code 225, 57.0 C |
  | two busy loops | code 177 to 178, 63.8 to 64.3 C | code 113, 63.6 C | code 50, 63.9 C | not tried |
  | idle before and after the range moved (idle0, idle1 of the state run) | code 153 to 154, 53.3 C | code 88 to 89, 52.7 C | | |

  Within 0.6 C between the three upper ranges, 1.1 C for the range below. At idle the
  offset -2 setting was replaced by the default within the time of one shell command: the
  temperature (49 C before correction) is below that range, and the PHY put it back. That
  shows the PHY samples the sensor often, and it is the ROM rule at work.
- **With Wi-Fi power save on, the range returned to the default** between 13:51 and 13:55
  although the temperature was far above the 20 C at which the ROM rule goes back. The PHY
  is re-enabled at every wake in that mode; that it resets the range then is an inference.
  Harmless, since both sides read the register before they convert.
- **The idle difference of the sensor record (code 159 measured by hand on `#26`, 139 to 142
  from the driver on `#27` and `#28`) is the state of the radio, not the sensor.** Today,
  same boot, same range: code 116 (37.1 C) with `wlan0` down, 129 to 134 (43 C) joined with
  power save on, 147 to 154 (51 to 53 C) joined with power save off. The hand measurement
  was taken on a board that had been associated for a long time, the driver's on a board
  that was only scanning. The explanation offered there is confirmed in direction and size;
  the exact state "interface up, not associated" was not measured again.
- **Readings scatter while the transmitter works.** Two reads 50 ms apart differ by up to
  9 codes (4 C) during an upload at 20 dBm, by 2 to 3 C at 15 dBm, by less than 0.5 C at
  5 dBm and at idle. Whether the die near the sensor really moves that fast or the
  transmitter disturbs the conversion was not determined. Single readings under transmit
  are good to about 3 C; the figures below are medians over 60 s.
- **Absolute accuracy was not checked**: there was no thermometer. All of the above shows
  that the sensor is consistent with itself, not that it is right.

## State table

Each state was held until the median of the last 30 s differed by less than 0.5 C from the
median of the 30 s that ended a minute earlier, for at least 240 s (one sample every 5 s),
unless a reading reached 90 C, which stops the load (twice). "Temperature" is the median of
the last 60 s with the range of those readings. TCP rates are measured on the board (time
from one transfer's start to the next); UDP rates are what the workstation received, none
lost. In the order run, 12:50 to 14:13:

| State | Temperature, C | Throughput | CPU 0 / CPU 1 idle | Notes |
|---|---|---|---|---|
| Idle, joined, power save off (first) | 53.3 (52.8 to 53.3) | | 87 / 88 % | |
| CPU only: two busy loops, radio idle | 66.0 (65.6 to 66.0) | | 0 / 0 % | |
| TCP download, 20 dBm | 65.1 (65.1 to 66.0) | 9.2 Mbit/s | 3 / 5 % | |
| TCP upload, 20 dBm | **above 90.8, not steady**: 63 to 84 C in 60 s, 90.8 at 130 s, stopped | 1.8 Mbit/s | 12 / 21 % | 0.89 retries per frame delivered |
| TCP upload, limit 1500 mBm (15 dBm) | 77.0 (75.9 to 79.4) | 5.7 Mbit/s | 11 / 24 % | 0.75 |
| TCP upload, limit 1000 mBm (the library applies 8.5 dBm) | 68.9 (68.0 to 71.1) | 7.1 Mbit/s | | 0.72 |
| TCP upload, limit 500 mBm (5 dBm) | 64.9 (64.5 to 64.9) | 8.2 Mbit/s | | 0.15 |
| TCP download, 5 dBm | 63.2 (63.2 to 63.6) | 11.5 Mbit/s | | |
| Idle, joined (second) | 52.7 (52.7 to 53.1) | | | sensor now in the range for 20 to 100 C |
| UDP upload, as fast as it goes, 20 dBm | **above 90.4, not steady**, stopped at 129 s | 2.1 Mbit/s, 190 frames/s | | 26,456 retries for 25,255 transmissions |
| UDP upload, one 1400 byte datagram every 6 ms, 20 dBm | 75.7 (74.6 to 77.7) | 1.04 Mbit/s, 93 frames/s | | |
| UDP upload, one every 13 ms, 20 dBm | 66.0 (64.9 to 67.1) | 0.65 Mbit/s, 58 frames/s | | 11,914 retries for 25,821 transmissions |
| UDP upload, one every 13 ms, 5 dBm | 57.5 (57.0 to 57.5) | 0.66 Mbit/s, 59 frames/s | | 4,633 retries for 18,942 transmissions |
| UDP upload, as fast as it goes, 5 dBm | 62.5 (62.3 to 62.7) | 3.0 Mbit/s, 266 frames/s | | |
| Light traffic, power save off: every 15 s ten pings, a 2 MB download, a 531 kB upload | 57.9 (57.0 to 65.8), mean 59.3 | upload 3.0 Mbit/s | | |
| The same with power save on | 53.3 (51.1 to 63.8), mean 54.9 | upload 2.2 Mbit/s | | |
| Idle, joined, power save on | 43.2 (42.3 to 45.0) | | | |
| `wlan0` down, 8 minutes, logged on the board | 37.1 (36.6 to 37.1) | | | |
| Idle, joined (third) | 50.7 (50.2 to 51.1) | | | 4 minutes after the rejoin, from 44.5 C |

The 20 dBm rows are from one boot in which that power level was slow; see "Transmit power"
for how much that varies. The temperatures of those rows belong to that case.

Notes:

- "Limit 1000 mBm" is not 10 dBm: the library accepts only certain steps
  (`esp_wifi_set_max_tx_power`: 2, 5, 7, 8.5, 11, 13, 14, 15, 16.5, 18, 20 dBm) and rounds
  down. `iw` then prints 8 dBm.
- The retry figures are the library's counters (`wifi txstat`), reset for each state. Their
  field names are the driver's guess; "frames delivered" is the counter that follows the
  byte count. With aggregation the counter of completed transmissions counts bursts, not
  frames: 1.15 frames per burst at 20 dBm, 4.2 at 15 dBm, 7.4 at 5 dBm.
- The light traffic rates are the workstation's timing of the socket, comparable with each
  other only. The download of that pattern was not timed on the board.
- The idle readings fall from 53.3 to 50.7 C over 80 minutes. The third was taken only four
  minutes after eight minutes with the radio off; either it had not fully settled (the
  criterion is loose for the slow tail of a cool-down) or the room cooled. States are
  comparable to within that, about 2.5 C.
- Time behaviour: the 20 dBm upload heats the die by 21 C in the first minute. After a load
  ends the reading falls by 10 C in the first 25 s and takes four to five minutes to settle.

## What burns the power

Measured:

1. **Radio listening, 16 C.** 37.1 C with `wlan0` down, 53 C joined and idle with power save
   off. Modem sleep (power save on) gives back 10 of them at idle (43.2 C) and about 4.5 C
   under light traffic (mean 54.9 against 59.3), for the latency and the 10 to 25 % of
   throughput already recorded in `docs/power/2026-12-12_idle-stage1-2-result.md`.
2. **CPU, 13 C.** Two busy loops with the radio idle: 66.0 C. A TCP download at 9 Mbit/s,
   which keeps both CPUs 95 % busy in the kernel, reads the same 65 to 66 C. Receiving costs
   nothing beyond the CPU work and the receiver that is on anyway.
3. **Transmitter.** At 5 dBm an upload (CPUs 80 to 90 % busy) reads 64.9 C, the same as CPU
   work alone. At 15 dBm it adds 12 C, at 20 dBm more than 25 C with the end not reached.
4. **Duty cycle and power level both count, separately.** Same power (20 dBm), different
   frame rate: 58 frames/s gives 66 C, 93 give 76 C, 190 go past 90 C: about 0.25 C per
   frame per second over the idle reading, no sign of levelling off. Same frame rate (58/s),
   different power: 66.0 C at 20 dBm, 57.5 C at 5 dBm, so a frame at 20 dBm costs about
   three times the heat of one at 5 dBm (13 C against 4.5 C over idle). At 5 dBm even
   266 frames/s stay at 62.5 C.

Inferred:

- A frame at 20 dBm costs more for two reasons that the measurements do not separate: the
  amplifier draws more while it transmits, and the frame is on the air longer (more
  retries, lower rate, almost no aggregation: see the notes to the table). The earlier
  throughput work measured the frames to be in the hardware 4.8 of 5 s at 20 dBm and 2.2
  to 2.7 s at 5 dBm.
- The datasheet's currents fit: 377 mA at 100 % duty for the lowest rate at full power
  against 110 mA receiving.

## Transmit power

Measured at this spot (one metre, -17 dBm), TCP, 4 to 5 minutes each, kernel `#56`, one boot
(12:50 to 13:25):

| Limit | Upload, Mbit/s | Retries per frame delivered | Frames per burst | Die, C |
|---|---|---|---|---|
| 20 dBm (default) | 1.8 | 0.89 | 1.15 | above 90, rising |
| 15 dBm | 5.7 | 0.75 | 4.2 | 77.0 |
| 8.5 dBm | 7.1 | 0.72 | 4.8 | 68.9 |
| 5 dBm | 8.2 | 0.15 | 7.4 | 64.9 |

Download: 9.2 Mbit/s at 20 dBm, 11.5 at 5 dBm. UDP upload as fast as it goes: 2.1 Mbit/s at
20 dBm, 3.0 at 5 dBm. The upload at 20 dBm was slow from its first transfer, at 63 C.

**The rate at 20 dBm is not a constant of the spot.** After the guard tests the same upload
at 20 dBm ran several times faster, so 20 and 5 dBm were alternated on both kernels (five
transfers of 1 MB per step, timed on the board; `asis` is the limit the boot starts with):

| Time | Kernel and boot | 20 dBm, Mbit/s | 5 dBm, Mbit/s | Retries per frame at 20 / 5 dBm | Frames per burst at 20 / 5 dBm |
|---|---|---|---|---|---|
| 12:48 to 13:19 | `#56`, booted 12:28 | 1.8 (28 transfers; 12 more at 12:48 the same) | 8.2 (221 transfers) | 0.89 / 0.15 | 1.15 / 7.4 |
| 14:16 | `#58`, one minute after boot | 2.6 to 5.9 (9 transfers, workstation's timing, then the guard capped it) | | | |
| 14:36 to 14:38 | `#59`, boot A, one minute after boot | about 8 (80 transfers, workstation's timing, median 7.96) | | | |
| 14:53 | `#59`, boot A | 6.8 | 8.8 | 0.31 / 0.06 | 4.2 / 7.6 |
| 14:56 to 14:58 | `#59`, boot A | 5.1, 5.2, 5.6, 4.8 | 8.4, 8.6, 8.4, 8.7 | 0.7 to 0.9 / 0.05 to 0.15 | 2.6 to 3.1 / 6.6 to 7.6 |
| 15:00 to 15:03 | `#56`, new boot | 3.1 (asis), 2.7, 2.6, 2.5 | 8.3, 8.2, 8.1 | 0.7 to 0.8 / 0.1 | 1.4 to 1.7 / 6.5 to 7.0 |
| 15:04 to 15:07 | `#59`, boot B | 1.9 (asis), 1.8, 3.4 | 8.0, 8.7, 8.0 | 0.8 to 1.1 / 0.1 to 0.2 | 1.0 to 1.8 / 5.8 to 6.8 |

The workstation's timing of a transfer leaves out the time between transfers and reads
about 15 % higher than the board's.

- **5 dBm: 8.0 to 8.8 Mbit/s every time. 20 dBm: 1.8 to about 8, and it changes within one
  boot** (boot A of `#59`: 8, then 6.8, then 5 within twenty minutes) **and between boots of
  the same kernel** (`#59`: 5 to 8 in boot A, 1.8 to 3.4 in boot B). The kernel build is not
  the variable: `#56` and `#59` both show the slow and the less slow case. The die
  temperature is not either: fast at 49 to 77 C (14:36), slow at 63 C (13:03) and at 67 to
  75 C (15:04). What is: not found. The slow case is the one in which aggregation collapses
  (one frame per burst, a retry per frame).
- **This agrees with the earlier finding** (11.0 down / 6.75 up at 5 dBm against 8.8 / 4.65
  at 20 dBm in five second runs) and adds that the 20 dBm figure of any one session is not
  repeatable, which also explains the upload rates of the soak record that differed between
  sessions (1.6 to 2.9 Mbit/s) more than between builds.
- **Whether a lower default is right in general was not established, and cannot be from
  this spot.** Two explanations remain, as before: the access point's receiver is overdriven
  by a station one metre away, or this board's transmitter is not clean at its upper power
  steps (amplifier, matching, or the 3.3 V supply under 300 mA bursts). The first is a
  property of the spot, the second of the board and would hold everywhere. Telling them
  apart needs the board at several distances or a second access point; the board was not
  to be moved. Two observations lean toward the board without proving it: at the 20 dBm
  limit the high rates are sent at their own lower power anyway (15 to 18 dBm, datasheet
  table 6-2), yet aggregation collapses; and the rate at 20 dBm changes with nothing moved,
  which a fixed path loss to the access point does not explain. A calibration that the PHY
  redoes at every start and that comes out differently is a candidate (not examined).
- **ESP-IDF does not adapt the transmit power to the signal.** Its API has one static
  limit, `esp_wifi_set_max_tx_power()` (default from `CONFIG_ESP_PHY_MAX_WIFI_TX_POWER`,
  20 dBm; "actual transmit power for high data rates may be lower than this setting"), and
  no transmit power control by RSSI. The PHY library has temperature tracking of its own
  (`phy_temp_to_power_new`, `phy_track_temp_debug` in `libphy.a`), whose effect on the
  output power was not examined; it did not keep the die below 90 C.
- **Decision: the default stays at 20 dBm.** The user lowers it where the board sits close
  (`iw dev wlan0 set txpower limit 500`), and the thermal guard lowers it when the die gets
  hot. A policy that caps the power while the signal of
  the access point is very strong would be the next step; it needs the measurement at
  distance first.

## The thermal guard

### Design

- **Thermal zone** `chip-thermal` on the temperature sensor
  (`/sys/class/thermal/thermal_zone0`), from the board's device tree
  (`esp32s31-zero.dts`, `thermal-zones`). Polled every 5 s, every 2 s once the passive trip
  is crossed. Step-wise governor, the kernel's default.
- **Passive trip, 80 C, hysteresis 5 C**, mapped to a cooling device of the radio driver,
  `s31-wifi-txpower` (`/sys/class/thermal/cooling_device0`), whose states cap the Wi-Fi
  transmit power limit: 0 no cap (20 dBm), 1: 15 dBm, 2: 8.5 dBm, 3: 5 dBm, 4: 2 dBm. A
  limit set with `iw` stays in force below the cap and comes back when the state returns to
  0. The first three caps are the measured ones of the table above.
- **Why transmit power and not CPU frequency or a transmit duty cycle.** The transmitter is
  the largest term and the only one that reaches 90 C; capping it at 5 dBm brings a full
  upload down to the level of CPU work alone (65 C at room temperature), so the cooling
  device has about 25 C of authority. Throttling the frame rate works as well (the UDP
  states) but costs throughput one for one, while lowering the power cost none here. There
  is no CPU frequency driver; the CPU's 13 C are not controlled by the guard.
- **Why 80 C.** There is no published die limit to derive it from. 80 to 83 C is what the
  soak of the same day reached for an hour of traffic in both directions without any
  fault, and 87 C was reached without a fault for a short time; 80 C keeps the die inside
  what has been tested. With the hysteresis the guard regulates between 75 and 80 C. It
  costs nothing at room temperature except under sustained transmission, where it helps.
- **Critical trip, 105 C.** Reached only if the guard cannot hold the temperature: hot
  surroundings or CPU load in an enclosure. 105 C is 20 C above the highest rated ambient
  and 25 C above the passive trip, it lies inside the sensor range that takes over above
  80 C (20 to 100 C before this chip's correction of +6.7 C, stated error 2 C), and it is
  below the 125 C at which the sensor's highest range ends. It is a choice, not a datasheet
  value. With the radio off and the CPUs idle the die sat 16 C lower than joined and idle,
  so at 105 C switching the radio off is worth doing first.
- **What the critical trip does.** The kernel's default is an orderly poweroff, and on this
  board poweroff does not cut the supply. So, in this order: (1) the sensor driver calls
  the radio driver, which closes `wlan0` at once: the library stops, the PHY is disabled,
  and the interface cannot be opened again in this boot; (2) the default orderly poweroff
  runs (`/sbin/poweroff`, init stops everything); (3) the kernel powers down: OpenSBI
  refuses the request and both CPUs wait for an interrupt for good, which is the idle
  state of the chip with the radio off. If user space hangs, the kernel powers down by
  itself after 30 s (`CONFIG_THERMAL_EMERGENCY_POWEROFF_DELAY_MS`). The board stays like
  that until a reset or a power cycle. A reboot instead would heat it again.
- Bluetooth is not touched: the controller only listens in this port.

### Kernel

Four commits on `esp32s31-zero/radio-wip` after `74443a122` (local, not pushed):

| Commit | Subject |
|---|---|
| `d1a78c028` | hwmon: esp32s31-tsens: move the range when a reading leaves it |
| `87f8cd06d` | platform: esp32s31-radio: cooling device that lowers the transmit power limit |
| `38d89ab47` | hwmon: esp32s31-tsens: register a thermal zone |
| `b95c56c26` | riscv: dts: esp32s31-zero: thermal zone with a passive and a critical trip |

Configuration (`tools/radio-payload/kernel.config`): `THERMAL`, `THERMAL_OF`, step-wise
governor, emergency poweroff delay 30 s; no hwmon bridge, netlink or statistics.
Size: xipImage 5,614,412 bytes (`#56`) to 5,630,796 (`#59`), 16,384 bytes more, 76.7 % of the
7 MiB slot. Device tree 9,769 to 10,422 bytes. Images: `src/known-good-59/`.

`echo "wifi stat" > /proc/s31radio` prints the cooling state and how often it changed. The
transmit power changes of the guard are not logged one by one (80 in eight minutes).

### Tests

The trips were tested by lowering them in a copy of the device tree (flashed alone with
`flash-radio.sh <port> dtb-only`), not by heating the chip further.

**Passive trip lowered to 70 C, hysteresis 4 C** (`#58`, polled every second), continuous TCP
upload for 6 minutes, limit at the default 20 dBm, then 2.5 minutes without load. Seconds,
temperature, cooling state:

```
0:62.1/0 4:73.0/0 7:66.9/1 11:66.9/2 14:67.3/1 17:67.3/1 20:66.9/1 ... 54:70.4/2 57:68.2/1
... 127:69.5/3 130:70.4/2 ... 264:75.2/1 268:71.3/1 ... 336:75.7/1 339:72.1/1 ... 359:73.0/2
load stopped
362:71.3/1 367:69.5/1 ... 379:66.0/1 382:65.6/0 384:65.1/0 ... 511:56.4/0
```

Under load: 66.9 to 75.7 C, mean 70.4; states 1 and 2 nearly all the time, 3 a few times;
247 transfers, 5.8 Mbit/s. After the load the state returned to 0 at 65.6 C (below 70 minus
4) and `iw` showed 20 dBm again.

**Critical trip lowered to 62 C** (`#58`), two busy loops started from the shell, console
captured over USB:

```
[   54.966624] guardlog 54.60 61619 carrier 1
[   57.349566] guardlog 57.12 62057 carrier 1
[   57.897219] s31radio: wifi: state: run -> init (0x0)
[   57.961661] s31radio: cfg80211: disconnected: reason 8 (ASSOC_LEAVE), signal -16 dBm, reported to cfg80211 as reason 3, locally generated
[   58.020992] s31radio: glue: esp_wifi_stop 0 (0x0)
[   58.038702] s31radio: cfg80211: critical temperature: wlan0 closed until the next boot
[   58.042468] thermal thermal_zone0: chip-thermal: critical temperature reached
[   58.048791] reboot: HARDWARE PROTECTION shutdown (Temperature too high)
The system is going down NOW!
Sent SIGTERM to all processes
Sent SIGKILL to all processes
Requesting system poweroff
[   60.872957] reboot: Power down
[   60.874697] sbi_srst_reset: type=0x0 reason=0x0 failed
```

Radio off 0.7 s after the reading that crossed the trip, powered down 2.8 s later, no
output and no answer on the network afterwards. The halted board was brought back with
`flash-radio.sh` alone (esptool resets it over USB; nobody pressed a button).

**The real trips** (`#59`, 80 C and 105 C, polled every 2 s), the upload that had passed
90 C on `#56`: 8 minutes continuous, default limit, then 2.5 minutes without load.

```
0:49.3/0 ... 61:70.0/0 ... 122:77.4/0 125:76.5/1 128:77.4/1 132:74.8/2 135:75.7/0 138:80.5/1
142:75.2/1 145:81.8/0 148:83.5/0 152:78.7/0 ... 253:75.2/2 256:75.2/2 259:74.8/2 263:75.2/1
266:77.4/0 ... 460:83.1/0 463:78.7/0 466:78.3/0 469:76.5/1 473:77.0/2 476:75.7/2
load stopped
483:81.4/1 487:73.9/0 ... 631:57.7/0
```

From the first trip on: 74.3 to 83.5 C, mean 77.1; the highest single reading 83.5 C. The
state moved 80 times, between 0 and 2. 331 transfers in 480 s: 5.9 Mbit/s as the board
counts them. This boot was one in which 20 dBm was fast (see "Transmit power"): the
workstation timed the transfers at a median of 8.0 Mbit/s in the two minutes before the
first trip and 8.8 while the guard regulated, so the guard cost no throughput. The die rose
by 21 C in the first minute, as in the run without the guard, which was stopped at 90 C
after 130 s. One "tx power limit" line in the kernel log (the one of the interface start).

In the alternation of 15:04 (boot B, 20 dBm slow) the guard capped one of the 20 dBm steps
at 15 dBm after a reading of 80 C; that step ran at 4.3 Mbit/s against 1.8 and 3.4 for the
uncapped ones.

**Regression on `#59`**: 20 of 20 scans (16 to 31 BSS); after `iw dev wlan0 disconnect`
carrier and address back in 10 s, 5 of 5 pings to the gateway; `wpa selftest` 44 checks, 0
failed (run while disconnected: it is refused with "Resource busy" on a joined interface);
`s31bt up` and `s31bt lescan 10`: 364 reports, 42 advertisers; 300 runs of `/bin/true`, none
failed, 15.3 s. The kernel log lines matching `Oops|BUG:|WARNING:|stall` were read: only
lines containing "installed" (supplicant key counters and self-test results), no fault.
The regression ran in the boot of 14:35; the same image was flashed again at 15:03 (after
the comparison with `#56`) and that boot was only checked for the same log lines (none),
the join, the thermal zone and the signal baseline runs.

## Signal baseline before heatsink

Taken on the owner's request before a small heat sink is fitted, to see afterwards whether it
detunes the antenna. Kernel `#59`, 14:49 to 15:21, three runs of
`tools/soak/signal-baseline.sh` (raw output: `docs/logs/2026-12-13_hw-signal-baseline.txt`).

**Position.** The board lay as it was found; nobody was asked to touch it and nothing in
this work moved it. That it did not move during the day cannot be proven from here; the
signal of the access point read -17 dBm (median) in every measurement from 12:44 to 15:21,
which is what an unmoved board looks like. **For the repeat the board must be in the same
place and orientation, with the same cable.** A heat sink also changes the temperature, and
the readings below were taken at 55 to 68 C.

**Repeat** (workstation running `scripts/soak-server.py <addr> <port>` and
`scripts/udp-peer.py rx <addr> <port>`, board joined, limit at the default, nothing else
running on it; `s31udp` built from `tools/wifi/s31udp.c` and copied to `/tmp`):

```
scp tools/soak/signal-baseline.sh out/signal-baseline.map root@<addr>:/tmp/
ssh root@<addr> "NOW=$(date +%H:%M) sh /tmp/signal-baseline.sh <host>:<port>"
scp root@<addr>:/tmp/signal-baseline.map out/signal-baseline.map
```

`out/signal-baseline.map` (not in the repository) holds the addresses behind net01 to
net28, so that the same network keeps its number. Run it at least twice.

### 1. Wi-Fi receive, associated access point (`iw dev wlan0 link`, once a second for 60 s)

| | Run 1 (14:49, 55 C) | Run 2 (15:10, 61 to 56 C) | Run 3 (15:17, 58 to 55 C) |
|---|---|---|---|
| Idle, dBm, min / median / max | -20 / -17 / -16 | -20 / -17 / -16 | -20 / -17 / -16 |
| During a download | -20 / -17 / -16 | -20 / -17 / -16 | -20 / -17 / -16 |

### 2. Wi-Fi scan, 10 scans per run

Signal in dBm as min/median/max over the scans in which the network appeared. Run 1 has
only the totals (the script's first version lost the lines).

| Network | Channel | Run 2, seen | Run 2, signal | Run 3, seen | Run 3, signal |
|---|---|---|---|---|---|
| net15 (associated) | 6 | 10/10 | -18/-17/-16 | 10/10 | -20/-18/-17 |
| net03 | 2 | 10/10 | -44/-43/-43 | 10/10 | -44/-43/-43 |
| net05 | 2 | 10/10 | -45/-44/-44 | 10/10 | -45/-44/-43 |
| net16 | 2 | 10/10 | -49/-48/-48 | 10/10 | -48/-48/-48 |
| net02 | 1 | 10/10 | -51/-51/-47 | 10/10 | -52/-49/-48 |
| net21 | 1 | 10/10 | -51/-51/-47 | 10/10 | -52/-49/-48 |
| net22 | 1 | 10/10 | -51/-51/-47 | 10/10 | -52/-51/-47 |
| net10 | 7 | 10/10 | -59/-57/-55 | 10/10 | -59/-57/-55 |
| net01 | 7 | 10/10 | -59/-59/-58 | 10/10 | -60/-59/-58 |
| net26 | 7 | 10/10 | -61/-61/-59 | 10/10 | -61/-61/-59 |
| net04 | 11 | 10/10 | -78/-76/-73 | 9/10 | -80/-77/-74 |
| net18 | 1 | 10/10 | -81/-76/-71 | 10/10 | -78/-76/-74 |
| net11 | 11 | 10/10 | -79/-77/-74 | 10/10 | -79/-77/-74 |
| net25 | 9 | 8/10 | -84/-83/-80 | 10/10 | -83/-83/-81 |
| net09 | 11 | 7/10 | -84/-84/-83 | 9/10 | -86/-85/-83 |
| net07 | 10 | 7/10 | -85/-85/-84 | 10/10 | -85/-84/-83 |
| net13 | 8 | 10/10 | -86/-85/-84 | 10/10 | -88/-86/-85 |
| net14 | 8 | 10/10 | -87/-85/-84 | 10/10 | -88/-86/-83 |
| net24 | 11 | 9/10 | -86/-85/-84 | 10/10 | -84/-84/-82 |
| net17 | 1 | 7/10 | -85/-85/-85 | 0/10 | |
| net08 | 10 | 7/10 | -86/-86/-86 | 7/10 | -86/-84/-84 |
| net12 | 1 | 10/10 | -88/-86/-86 | 4/10 | -90/-90/-86 |
| net06 | 3 | 8/10 | -89/-87/-87 | 1/10 | -89/-89/-89 |
| net23 | 6 | 9/10 | -89/-87/-86 | 8/10 | -89/-88/-87 |
| net19 | 9 | 7/10 | -89/-89/-89 | 6/10 | -88/-84/-83 |
| net20 | 9 | 1/10 | -82/-82/-82 | 5/10 | -86/-83/-83 |
| net27 | 2 | 0/10 | | 1/10 | -87/-87/-87 |
| net28 | 9 | 0/10 | | 1/10 | -87/-87/-87 |

| | Run 1 | Run 2 | Run 3 |
|---|---|---|---|
| Networks seen in the 10 scans | 31 | 26 | 27 |
| Seen in every scan | 20 | 16 | 17 |

### 3. Wi-Fi transmit side

The board cannot see its own signal at the access point, and the workstation cannot either
without the router (not touched). What stands in for it: the library's transmit counters
and the rate, for a paced UDP upload (one 1400 byte datagram every 5 ms for 20 s, 2,240 to
2,384 datagrams) and a TCP upload (3 transfers of 1,062,374 bytes), at the limit found and
at 5 dBm. The counters give no rate distribution.

| | Run 1 | Run 2 | Run 3 |
|---|---|---|---|
| 5 dBm, TCP upload, Mbit/s | 8.8 | 8.4 | 8.8 |
| 5 dBm, TCP: retries / frames delivered | 132 / 2,220 | 254 / 2,221 | 352 / 2,225 |
| 5 dBm, TCP: bursts (frames per burst) | 292 (7.6) | 319 (7.0) | 354 (6.3) |
| 5 dBm, paced UDP: retries / frames delivered | 171 / 2,479 | 331 / 2,540 | 441 / 2,610 |
| 20 dBm, TCP upload, Mbit/s | 6.8 | 2.0 | 1.9 |
| 20 dBm, TCP: retries / frames delivered | 694 / 2,258 | 2,809 / 2,887 | 3,442 / 3,034 |
| 20 dBm, paced UDP: retries / frames delivered | 2,561 / 3,423 | 1,675 / 2,984 | 1,871 / 3,012 |

Run 1 is from the boot of 14:35, runs 2 and 3 from the boot of 15:03. **The 20 dBm rows are
not usable as an antenna indicator**: they changed by a factor of three with nothing moved
(see "Transmit power"). Use the 5 dBm rows.

### 4. Bluetooth receive (`s31bt lescan 30`, passive, three scans per run)

| | Run 1 | Run 2 | Run 3 |
|---|---|---|---|
| Reports per second | 36, 36, 35 | 34, 37, 37 | 35, 36, 37 |
| Advertisers | 48, 46, 48 | 48, 46, 50 | 46, 49, 50 |
| RSSI, weakest to strongest, dBm | -95 to -42, -95 to -41, -97 to -42 | -97 to -42, -95 to -42, -95 to -42 | -96 to -42, -95 to -42, -95 to -41 |
| Median over all reports, dBm | -72, -71, -71 | -71, -71, -71 | -71, -71, -71 |
| Median over the advertisers (each by its strongest report), dBm | -72, -71, -72 | -72, -72, -72 | -72, -72, -71 |
| Advertisers below -85 dBm | 8, 8, 8 | 7, 9, 10 | 8, 9, 7 |

`s31bt` prints the second line ("lescan signal") since this work; the image of `#59` has it.

### Run-to-run spread, for judging a later difference

- Associated access point: the median did not move (-17 dBm in six series of 60, -17 and
  -18 in the scans). A change of 3 dB or more in the median would be a real one.
- Strong and medium networks (stronger than -80 dBm, seen in every scan): medians within
  2 dB between runs, mostly within 1.
- Weak networks (-83 dBm and below): medians move by up to 5 dB and the number of scans a
  network appears in moves from 10 to 4, 8 to 1, 7 to 0 with nothing changed. A single weak
  network says nothing. The totals are steadier: 26 to 31 networks seen, 16 to 20 of them
  in every scan. A loss of sensitivity should show as fewer than about 24 networks and
  fewer than about 14 in every scan, in two runs.
- Transmit at 5 dBm: 8.4 to 8.8 Mbit/s TCP (8.0 to 8.8 over the whole day), 132 to 352
  retries for 2,220 frames. The retry count is too loose to judge by; the rate is usable.
- Bluetooth: 34 to 37 reports per second, 46 to 50 advertisers, 7 to 10 of them below
  -85 dBm, medians -71 to -72 dBm. A median shift of 3 dB, or fewer than 5 advertisers below
  -85 dBm in all three scans, would be a real change.
- The other networks and advertisers belong to other people and change with the time of
  day; a repeat hours later has that on top.

## What was not verified

- **Absolute temperature.** No thermometer on the package, no ambient reading. The room may
  have drifted by 2 to 3 C during the run.
- **Current.** No meter; power is inferred from temperature and the datasheet.
- **The steady state of an upload at 20 dBm without the guard.** Stopped at 90 C by rule.
- **Whether the transmit power finding holds away from the access point** (board not moved),
  **and why the rate at 20 dBm changes between 1.8 and 8 Mbit/s with nothing moved.**
- **The critical trip at its real 105 C**, and the range for 50 to 125 C above 64 C. The
  path was tested at 62 C; the sensor ranges were compared up to 64 C only.
- **That `wlan0` cannot be reopened after the critical trip**: the poweroff followed within
  three seconds, nothing tried.
- **The emergency poweroff after 30 s** (user space did not hang).
- **What the halted chip draws and how warm it stays**: nothing can read the sensor then.
  That it equals the 37 C of `wlan0` down is an inference.
- **The guard with the radio capped and still too hot** (states 3 and 4 were only visited
  for moments), **in a warm room, in an enclosure, with Bluetooth transmitting, or with a
  weak signal**, where lower power may cost throughput.
- The CoreBoard-1 device tree and the non-XIP image have no thermal zone. A kernel with
  `THERMAL` but without the radio driver was not built.
- No device tree binding document for the `esp,esp32s31-radio` node.
- Whether the scatter of readings under transmit is real temperature.
- Long runs: the guard regulated for 8 minutes, not hours.

## Reboots

Five, all by reflashing with `tools/radio-payload/flash-radio.sh`: `#58` with the test tree
(14:15), the tree with the lowered critical trip (14:31), which then powered the board off
on purpose (14:32), `#59` with the final tree (14:35), `#56` again for the transmit power
comparison (14:59) and `#59` for good (15:03). `wlan0` was also down for eight
minutes from 14:00 for the measurement. No session of the owner was seen on the board
before the first reflash.
