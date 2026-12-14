# Wi-Fi upload at full transmit power varies from boot to boot: the crystal duty calibration

## The question

2026-12-14, Waveshare ESP32-S31-Zero N32R32 (ESP32-S31NRV32, chip revision v0.0), 32 MB flash
layout, XIP radio kernel `#1` of `src/out-radio-32m` (`radio-wip` at `b95c56c26` plus the
flash-32mb device tree commit) and the builds `#3` to `#18` made during this work. Board bare,
about a metre from the access point (signal -16 to -20 dBm, channel 6 = 2437 MHz, 802.11ax,
20 MHz, WPA2-PSK). PHY library `phy_version 102,c74ba24,Sep 24 2026` of ESP-IDF `2ef4b3a9`.

"TCP upload with the transmit power limit at 5 dBm gave 8.0 to 8.8 Mbit/s in all 12
measurements. At the default 20 dBm it gave anything from 1.8 to about 8 Mbit/s with nothing
moved: it changed within one boot (8, then 6.8, then 5) and between boots of the same kernel
(1.8 to 3.4), and on two different kernel builds. In the slow case aggregation collapses
(about one frame per burst, a retry per frame). The board sits about a metre from the access
point (signal -16 to -19 dBm). Die temperature was ruled out as the variable. Why does 20 dBm
vary, and what should the system do about it?"

## The answer

Root-caused for the variation between boots. Not root-caused: why the register that decides
it matters to the transmitter, and what is left of the power dependence when it is set well.

1. **The variable is one analog register of the chip: block 97 (0x61), register 10, the duty
   cycle setting of the crystal oscillator's output.** The PHY library calibrates it at every
   PHY start (`phy_xtal_duty_cal`, once at 2440 MHz and once at 2480 MHz, measured through
   the receiver) and writes the first result on every change to a channel between 2421 and
   2459 MHz. On this board the result came out at 39, 48, 50, 51, 52, 53, 54 or 55 in 22
   boots, and the upload rate at 20 dBm follows it: 1.9 to 2.9 Mbit/s for 52 to 55, 3.0 to
   3.9 for 50, 3.2 to 5.8 for 39, 6.2 to 7.4 for 48 and 51.
2. **Writing the register flips the outcome on demand**, in one boot, without a reconnect:
   52 gives 2.1, 45 gives 7.8, 52 again 2.2, 45 again 8.6 Mbit/s. A boot that calibrated to
   51 (7.3 Mbit/s) drops to 2.5 when 52 is written; a boot that calibrated to 55 (2.2) rises
   to 8.7 with 45. Over the whole range the register has good and bad bands (table below).
3. **In the slow case the rate control sits at MCS 0** (65 to 87 % of the frames; 8.6 Mbit/s
   on the air, 1.3 frames per burst), in the fast case at MCS 2 and 3, at 5 dBm at MCS 5
   and, after a few megabytes, at MCS 7 for every frame. That is the "aggregation collapse":
   the transmitter is not clean enough at full power for anything but the lowest rates, and
   how unclean depends on the register. The library's power table sends MCS 0 to 3 at 20 dBm
   and only MCS 8 and 9 at 15 to 16 dBm, so falling back to low rates raises the power
   again.
4. **A second, smaller effect remains at the best setting**: with the register at 45 the
   upload still falls from 9 to 10.9 Mbit/s at 2 to 11 dBm to 8.4 to 9.0 at 14 dBm and 6.9
   to 7.8 at 20 dBm, with a retry per frame. Whether that is the access point's receiver
   one metre away or the board's amplifier was not separated (it cannot be without moving
   the board).
5. **What the system does now** (kernel `#18`, `radio-wip` at `4282c65a5`):
   - While the access point is received at -30 dBm or more the driver caps the transmit
     power limit at 5 dBm (released at -40 dBm; `cfg near 0` switches it off). At this spot
     that gives 7.1 to 10.6 Mbit/s up in every boot and for every value of the register, at
     65 C instead of more than 90 C.
   - `echo "cfg xtalduty N" > /proc/s31radio` writes the register (kept across channel
     changes); `wifi stat` prints what the PHY calibrated. Not set by default: the right
     value for another board, channel or temperature is not known.
   - Away from the access point the cap is off and the lottery of the calibration remains.
     That is the open problem, and it is most likely Espressif's (see "Open").

## Procedure

Each probe and what it isolates, in the order run. Tool: `tools/soak/txpower-probe.py` (runs
on the board, Python): per step a transmit power limit, N uploads of 1 MiB by HTTP POST to
`scripts/soak-server.py` on the workstation, the library's transmit statistics around them,
and with every sample the signal of the access point, the die temperature, the thermal
cooling state, the state of `hci0`, uptime, seconds since association and three pings to the
gateway.

Controls used throughout:

- **The workstation is a station of the same access point** (its own hop is on another
  band). Every series alternates 20 dBm steps with 5 dBm steps seconds apart over the same
  path; the 72 steps at 5 dBm gave 7.1 to 10.6 Mbit/s, so the workstation's hop and
  the server never limited a 20 dBm step. The counters that carry the result (retries,
  frames per burst, rate distribution) are taken on the board's own radio hop.
- **Thermal guard**: the cooling state was read with every sample and was 0 in all 262;
  no measurement ran at a capped power. The highest die reading was 70.0 C.
- **Board not touched**: signal -16 to -20 dBm in every sample, mostly -17 or -18.

1. **Power sweep in one boot** (20, 17, 14, 11, 8, 5, 2 dBm, shuffled, twice), with retries
   and frames per burst. Looks for a monotonic dependence (receiver overload) and gives the
   baseline of that boot.
2. **Seven disconnect and reconnect cycles at 20 dBm** in the same boot. Isolates state set
   per association (rate control, block ACK window, 11ax parameters, the access point's own
   per-station state).
3. **`hci0` down, up and idle, up and scanning** in the same boot. Isolates Bluetooth and
   coexistence.
4. **Six reboots** (esptool resets the board over USB, nothing is written), 20 and 5 dBm
   alternated after each. Isolates state set per boot.
5. **Diagnostics added to the payload and the kernel** (`wifi txstat diag`): the library's
   failure matrix (in which state of the exchange a transmission failed), the receive
   counters with the access point's retransmissions, and the rate the rate control stands at
   for every frame handed over (read from the library's rate control block, layout taken
   from the disassembly of `libpp.a`). Tells "frames are lost" from "the rate is low".
6. **Calibration data of each boot** (`caldata`: the 1904 bytes ESP-IDF would store in NVS,
   captured from the NVS stub), compared between boots and with the ESP-IDF capture of
   stage 1a (`docs/radio/ref/idf-2ef4b3a9-phy-only.txt`). Looks for a calibration result
   that differs between slow and fast boots.
7. **A fast boot's calibration data injected** into every PHY start with
   `PHY_RF_CAL_NONE` (payload built with `CAL_INJECT=<file>`), five boots. Tests "the stored
   calibration decides".
8. **A slow boot watched for six minutes**, then three reconnects and an interface down and
   up in it. Isolates time since boot and anything redone at a PHY restart.
9. **The analog registers of each boot** (`anareg`: the blocks the PHY library writes
   through its internal I2C master, 32 registers each) and the register dump of
   `/proc/s31radio`, nine boots, ordered by the 20 dBm rate. Looks for hardware state
   outside the calibration data.
10. **A/B on the one register that followed the rate** (`anaw 97 1 10 <value>`), alternated
    in one boot, then the whole range of the register in shuffled order.
11. **Power sweep at a bad and at a good value of the register** (52 and 45). Separates the
    register's effect from what is left of the power dependence, and gives the level for a
    cap.
12. **Download, Bluetooth scan and Wi-Fi scan at 45 and 52.** Looks for a cost of moving the
    register on the receive side.
13. **The cap and the setting themselves**: on and off alternated, a reconnect with the
    setting in force, the regression list.

## Evidence

Raw capture: `docs/logs/2026-12-14_hw-wifi-upload-vs-tx-power.txt` (every step line of every
run; times are the workstation's clock, UTC-7). Rates are Mbit/s of TCP payload over a step
of two or three transfers of 1 MiB, timed on the board.

### 1. First boot of the session: a boot in which 20 dBm was "fast"

Kernel `#1`, uptime 6 to 16 minutes (the register was not read in this boot):

| Limit, dBm | 20 | 17 | 14 | 11 | 8 | 5 | 2 |
|---|---|---|---|---|---|---|---|
| Upload | 6.5, 7.0, 7.7 | 7.4, 7.8 | 8.7, 8.8 | 8.5, 8.6 | 9.3, 10.0 | 9.2, 9.6, 9.9 | 9.1, 9.2 |
| Retries per frame | 0.38 to 0.52 | 0.81, 0.85 | 0.39, 0.40 | 1.11, 1.14 | 0.16, 0.38 | 0.04 to 0.07 | 0.04, 0.06 |
| Frames per burst | 3.8 to 4.2 | 4.5, 4.6 | 5.9, 6.2 | 3.9, 4.0 | 4.4, 6.2 | 7.2 to 7.3 | 7.1, 7.4 |

Seven reconnects in that boot, 20 dBm then 5 dBm after each: 6.3, 7.2, 7.2, 7.3, 7.2, 6.7,
7.2, 6.5 at 20 dBm; 8.4 to 10.1 at 5 dBm.

`hci0` in that boot (20 dBm / 5 dBm): down 6.6 / 9.7; up and idle 6.6, 6.7 / 10.1, 9.7;
during a 40 s passive scan 2.9, 3.0 / 7.2; after the scan 6.9 / 9.1; down again 7.0 / 9.0.

### 2. Boots differ, and the register says how

All boots in which the calibration data or the register was read and an upload at 20 dBm
was measured at the calibrated value (kernels `#3`, `#9`, `#10`, `#12` to `#14`; "duty" is
the value the PHY calibrated for 2421 to 2459 MHz, read from the calibration data and, from
`#9` on, also from the register):

| Duty | Boots | Upload at 20 dBm | Rate control at 20 dBm (share of frames) | Upload at 5 dBm |
|---|---|---|---|---|
| 39 | kb3, nb2, nb3, nb5 | 5.3, 4.7; 4.7, 5.7; 5.5, 5.8; 4.5, 3.2 | MCS 2: 42 to 67 %, MCS 1: 9 to 23 %, MCS 3: 8 to 20 % | 8.9 to 10.4 |
| 48 | k2a | 6.2, 7.2 | MCS 2: 77 %, MCS 3: 22 % | 9.8 |
| 50 | kb6, n9a, nb4 | 3.5, 3.5; 3.9; 3.0, 3.5 | MCS 0: 27 to 48 %, MCS 1: 36 to 42 %, MCS 2: 5 to 31 % | 7.1 to 9.7 |
| 51 | pol2 (`#14`) | 7.3, 7.4 | MCS 2 and 3 | 9.4 to 10.5 |
| 52 | kb1, f12a, dutyA (`#10`) | 2.3, 2.6; 2.3; 2.1, 2.2 | MCS 0: 77 to 79 % | 10.5 |
| 53 | kb4, kb5, nb7, nb8 | 2.4, 2.5; 2.4, 2.3; 2.6, 2.9; 2.3, 2.5 | MCS 0: 67 to 75 % | 8.6 to 8.9 |
| 54 | kb2 | 2.1, 1.9 | MCS 0: 85 % | 8.6 |
| 55 | nb1, nb6, nb9, pol (`#13`) | 1.9, 2.1; 2.0, 2.2; 2.2, 2.2; 2.2, 2.1 | MCS 0: 65 to 87 % | 7.7 to 8.9 |

Six more reboots on kernel `#1` before the register could be read: 2.6 and 3.0, 5.0 and
6.0, 2.4 and 2.3, 6.2 and 6.7, 2.3 and 2.3, 2.5 and 3.0 at 20 dBm; 7.7 to 10.0 at 5 dBm.

The analog register dump, the registers that differ between the first four of nine boots,
ordered by the rate (`a97.10` is block 97 register 10, hexadecimal; the other five boots
are in the table above):

```
boot         nb1   nb4   nb2   nb3
20dBm        2.0   3.3   5.2   5.7
a97.04        66    64    64    65
a97.09        37    32    27    27
a97.10        37    32    27    27
a98.01         e     d     d     d
a98.05         e     d     d     d
a98.17        35    28    27    2b
```

Register 9 of block 97 reads back what register 10 holds. Registers 1 and 5 of block 98
move with the temperature within one boot (PLL tracking); register 17 is a transmit DC
calibration result and does not follow the rate (0x25 and 0x2c in two slow boots).

### 3. The same boot, the register written by hand

Kernel `#10`, one boot (calibrated 52), 20 dBm, two transfers per step, in the order run:

```
duty 52 mbit 2.08 fpb 1.16 rpf 0.95 T 59.9 cool 0
duty 45 mbit 7.83 fpb 3.98 rpf 0.81 T 59.9 cool 0
duty 52 mbit 2.23 fpb 1.23 rpf 1.00 T 62.9 cool 0
duty 45 mbit 8.63 fpb 4.41 rpf 0.57 T 62.5 cool 0
duty 55 mbit 2.01 fpb 1.13 rpf 0.99 T 65.1 cool 0
duty 39 mbit 3.39 fpb 1.81 rpf 0.44 T 66.0 cool 0
```

The whole range, same boot, shuffled (sorted here):

| Register | Upload at 20 dBm | | Register | Upload at 20 dBm |
|---|---|---|---|---|
| 0 | 7.0 | | 44 | 6.6, 7.1 |
| 8 | 2.6 | | 45 | 8.2 (7.8, 8.6 above) |
| 16 | 6.5 | | 46 | 5.8, 6.5 |
| 22 | 6.4 | | 47 | 6.9 |
| 26 | 7.2 | | 48 | 6.9 |
| 30 | 3.3 | | 49 | 7.3 |
| 33 | 2.6 | | 50 | 3.5 |
| 34 | 2.2 | | 51 | 7.3 |
| 36 | 3.1 | | 52 | 2.1 (2.1, 2.2 above) |
| 38 | 6.5 | | 54 | 2.2 |
| 39 | 3.4 (above) | | 55 | 2.0 (above) |
| 40 | 6.7 | | 56 | 2.6 |
| 41 | 6.9 | | 58 | 6.1 |
| 42 | 7.8 | | 60 | 6.9 |
| 43 | 6.7 | | 63 | 6.8 |

The values written by hand agree with the boots that calibrated to them (39, 48, 50, 51, 52
to 55). The register is not a monotonic scale: 49 and 51 are good, 50 between them is bad
in four out of four cases; 63, its reset value, is good.

Other boots, with `cfg xtalduty` (kernels `#12`, `#13`, `#14`):

```
calibrated 52: 2.21 | cfg xtalduty 45: 8.42 | after a reconnect (setting lost, see traps): 2.48
calibrated 55: 2.15, 2.08 | cfg xtalduty 45: 8.67
calibrated 51: 7.27, 7.41 | cfg xtalduty 52: 2.49 | after a reconnect, setting kept: 3.05
```

### 4. What "slow" is: the rate control at the lowest rates

`wifi txstat diag` after a step of three transfers, slow boot (kb1, duty 52) and fast boot
(k2a, duty 48), same kernel:

```
kb1 lim=2000 txp=20.00 mbit=2.32 each=2.2,2.4,2.3 txstat=2086/2086/2687/2184,494/1014/2193/6,4523 fpb=1.29 rpf=0.81
#d states: success 1508, fail-rts 0, wait-cts 84, fail-cts 0, fail-data 0, wait-ack 494
#d wait-cts timeout h00: 81
#d wait-ack timeout h00: 455
#d rx tid 0 (0): legacy 12, ht 0 retry 0, su 1207 retry 135 txbf 1207, ersu 0, mu 0 retry 0, isr 0, blocks 0
#d rate 0x10: 3426
#d rate 0x11: 379
#d rate 0x12: 179
kb1 lim=500 txp=5.00 mbit=10.53 each=10.1,11.1 txstat=184/184/1463/89,2/178/1461/19,3948 fpb=7.95 rpf=0.06
#d states: success 180, fail-rts 0, wait-cts 2, fail-cts 0, fail-data 0, wait-ack 2
#d rx tid 0 (0): legacy 3, ht 0 retry 0, su 221 retry 0 txbf 221, ersu 0, mu 0 retry 0, isr 0, blocks 0
#d rate 0x13: 135
#d rate 0x14: 619
#d rate 0x15: 426
#d rate 0x16: 291
kb1 lim=1400 txp=14.00 mbit=8.06 each=6.8,9.9 txstat=381/381/1514/1051,54/265/1460/12,3675 fpb=3.97 rpf=0.69
#d rate 0x13: 372
#d rate 0x14: 1005

k2a lim=2000 txp=20.00 mbit=6.19 each=5.3,6.1,7.6 txstat=538/538/2242/713,49/424/2193/7,4975 fpb=4.17 rpf=0.32
#d states: success 473, fail-rts 0, wait-cts 15, fail-cts 0, fail-data 0, wait-ack 50
#d rx tid 0 (0): legacy 31, ht 0 retry 0, su 632 retry 159 txbf 511, ersu 0, mu 0 retry 0, isr 0, blocks 0
#d rate 0x12: 1855
#d rate 0x13: 471
```

Rates are `wifi_phy_rate_t`: 0x10 is MCS 0, 0x13 MCS 3, 0x16 MCS 6. Slow: MCS 0 for 86 % of
the frames, a quarter of the bursts get no acknowledgement at all, 1.3 frames per burst
(the library shortens bursts at low rates). At 5 dBm the rate control climbs through MCS 3
to 6 within two megabytes; after 30 MiB at 5 dBm (default policy, kernel `#18`):

```
rxchk lim=0 txp=5.00 mbit=9.54 each=6.9,8.1,9.8,10.8,10.0,9.9,10.9,10.4,7.5,9.6,...
#d rate 0x21: 22133
```

0x21 is MCS 7 with the short guard interval: every frame.

The library's own power table at the 20 dBm limit (`dbg_read_tx_power`, printed with
`PWR=1`): 20 dBm for 1 to 18 Mbit/s and MCS 0 to 3, 19 for 24 and 36 Mbit/s and MCS 4 and 5,
18 for 48 and 54 Mbit/s and MCS 6 and 7, 16 for MCS 8, 15 for MCS 9.

### 5. What is left when the register is good

One boot (kernel `#14`), `cfg near 0`, limits shuffled, two rounds; retries per frame in
brackets:

| Limit, dBm | 2 | 5 | 8 | 11 | 14 | 15 | 17 | 20 |
|---|---|---|---|---|---|---|---|---|
| Register 45 | 9.3, 10.4 (0.1) | 10.1, 10.5 (0.1) | 9.0, 10.9 (0.1) | 9.3, 10.5 (0.0) | 8.4, 9.0 (0.2 to 0.5) | 8.4, 8.7 (0.8) | 7.7, 8.6 (0.6) | 6.9, 7.8 (1.0) |
| Register 52 | 9.6, 10.6 (0.1) | 8.4, 10.0 (0.1) | 9.3, 9.8 (0.0 to 0.3) | 7.8, 8.1 (0.8) | 7.0, 7.2 (0.5 to 0.8) | 7.1, 7.9 (0.9) | 6.6, 6.8 (0.8) | 2.6, 2.7 (0.8 to 1.1) |

With the good value the clean range ends above 11 dBm, with the bad one above 8 dBm; 5 dBm
is inside it for both.

### 6. The receive side does not see the register

Kernel `#18`, 20 dBm, three downloads of 4 MB each: calibrated 55: 8.4, 10.9, 9.6; written
45: 10.4, 10.3, 10.7 and 10.9, 11.3, 10.5; written 52: 9.6, 11.4, 10.0 and 9.5, 11.4, 9.7
Mbit/s. Passive BLE scan of 10 s: 387 reports and 50 advertisers at 45, 390 and 48 at 52,
358 and 49 at 55. Wi-Fi scan: 18 to 22 BSS at each. Signal of the access point -17 or -18
dBm at each.

### 7. The cap

Kernel `#14`, one boot (calibrated 51), three transfers per step:

```
(kernel log, prefix removed)
[   52.593014] cap close to the access point off
[   52.600900] tx power limit 20.00 dBm
[   64.552976] cap close to the access point on
[   68.588915] access point close (signal -17 dBm): transmit power limit capped
[   68.592317] tx power limit 5.00 dBm (access point close)

cap on (5 dBm): 9.40 | cfg near 0 (20 dBm): 7.27 | cfg near 1 (5 dBm): 9.92
```

Kernel `#13`, a boot that calibrated to 55: cap on 8.02, `cfg near 0` 2.15. After a boot the
cap is in force 6 s after the connection (three readings two seconds apart).

### 8. Where the register comes from (read from `libphy.a`, not measured)

- `phy_rf_init` calls `phy_xtal_duty_cal_init`: it reads register 9 of block 97 (reset value,
  63 here) into `phy_param[414]`, then runs `phy_xtal_duty_cal(2440)` and
  `phy_xtal_duty_cal(2480)` into `phy_param[415]` and `[416]` (bytes 427 and 428 of the
  calibration data).
- `phy_xtal_duty_cal` tunes to the frequency, starts a transmit tone with the receive path
  on, and for one candidate value after another writes register 10, waits 20 us and reads
  `phy_get_rx_sig_pwr`. So the result is a measurement through the receiver at 2440 MHz,
  3 MHz from the centre of channel 6.
- `phy_get_xtal_duty(frequency)` returns `[415]` for 2421 to 2459 MHz and `[416]` for every
  other frequency. `phy_get_rf_freq_init` folds the value into a per-channel register table
  at PHY start; the table is written at every channel change.
- 2440 MHz and 2480 MHz are the 61st and 62nd harmonic of the 40 MHz crystal.
- The second result (`[416]`, the other channels) came out at 40 to 62 in the same boots.

## What was changed

Kernel, local branch `esp32s31-zero/radio-wip` of `src/linux` (not pushed);
`esp32s31-zero/flash-32mb` rebased on top (`6acb7230e`):

| Commit | What |
|---|---|
| `17a215300` | `wifi txstat diag`, `caldata`, `anareg`, `anaw` in `/proc/s31radio` |
| `aae4552d0` | The transmit power cap close to the access point; `cfg near 0|1`; a line in `wifi stat` |
| `4282c65a5` | `cfg xtalduty N`; the calibrated values in `wifi stat` |

Payload (`tools/radio-payload`): `s31_glue.c` gains the diagnostics (`txdiag`, the rate
histogram sampled in `s31w_tx`), `s31w_i2cdump`, `s31w_i2cwrite`, `s31w_xtalduty` and, only
with `CAL_INJECT`, the wrapper around `register_chipv7_phy`; `s31_stubs.c` keeps the
calibration data that `phy_init.c` hands to NVS (reading still fails, so every start
calibrates as before); `exports.txt`; `build.sh` gains `CAL_INJECT`.

The cap (`s31c_do_near` in `esp32s31-radio-cfg80211.c`): every two seconds while connected
the driver reads the library's signal figure; three readings in a row at -30 dBm or more
cap the limit at 5 dBm, three at -40 dBm or less, or the end of the connection, lift it.
The cap combines with the thermal cap and with `iw dev wlan0 set txpower` by taking the
lowest. It never raises anything. Why 5 dBm and -30 dBm: 5 dBm is inside the clean range
for the worst value of the register (table 5); at -30 dBm of received signal the path loss
is some 50 dB if the access point sends with 20 dBm, so it still receives a 5 dBm station
near -45 dBm, 20 dB above what its highest rates need.

## Regression (kernel `#18`)

20 of 20 scans (17 to 32 BSS), the cap still in force after them; `iw dev wlan0 disconnect`,
carrier 0, `selftest: 44 checks, 0 failed`, carrier and route back after 11 s, 5 of 5 pings
to the gateway, cap back 8 s later; `s31bt up`, `s31bt lescan 10`: 366 reports, 48
advertisers; 300 times `/bin/true`, none failed, 16.6 s; `python3 -c pass` returns 0; the
kernel log lines matching `Oops|BUG:|WARNING:|stall` were read: nine, all containing
"installed" (supplicant counters and self-test results), no fault. `ssh` and
`curl http://<addr>/cgi-bin/status` answer. Images: `src/known-good-32m-2/`.

The intermediate commits `17a215300` and `aae4552d0` were built, not run.

## Measured and REJECTED (do not retry)

- **"Die temperature."** Rejected before; again here: slow at 59 to 70 C, fast at 56 to 68 C
  in the same boot seconds apart (section 3).
- **"The thermal guard capped some measurements."** Cooling state 0 in every sample.
- **"State set per association"** (rate control history, block ACK window, 11ax parameters,
  the access point's per-station state). Seven reconnects in a fast boot: 6.3 to 7.3 every
  time. Three reconnects and an interface down and up in a slow boot: 2.7, 2.5, 2.5, 2.3.
- **"Time since boot."** A slow boot stayed at 2.5 to 3.6 for six minutes (ten steps); the
  first boot stayed at 6.3 to 7.7 from minute 6 to minute 16.
- **"Bluetooth or coexistence state."** `hci0` up and idle: 6.6, 6.7 against 6.6 down. A
  running passive scan costs both power levels (20 dBm 2.9, 5 dBm 7.2) and goes away with
  the scan. `hci0` was down in every boot of the series.
- **"The workstation's own Wi-Fi hop."** The 5 dBm steps between the 20 dBm steps: 7.1 to
  11.1 in all series.
- **"The PHY configuration differs from ESP-IDF's."** Same `phy_init_data.c`, same
  `sdkconfig` (full calibration at every start is ESP-IDF's default for this chip too:
  `CONFIG_ESP_PHY_RF_CAL_FULL`, and its Kconfig says partial and full are equivalent), same
  maximum power (20 dBm), no country setting beyond the library's.
- **"A transmit IQ calibration that lands on a mirror solution."** Bytes 224 and 242 of the
  calibration data flip bit 7 between boots (121 or 250, 19 or 147; ESP-IDF's capture has
  119 and 146). They do not follow the rate: (121, 147) fast, (122, 19) 5.0 and 2.4, (250,
  147) 2.4.
- **"The transmit power control calibration."** Bytes 253 to 262 differ from ESP-IDF's
  capture (15, 8, 0 there; 8 to 12, 2 to 5, -2 to -5 here) but follow the temperature byte
  of the calibration (34 C there, 41 to 57 C here), not the rate.
- **"The stored calibration data as a whole decides; inject a good one."** Five boots with
  the data of the fastest boot injected: 2.2, 3.0, 2.7, 2.1, 2.5. But this test did not
  test what it was meant to, see the traps: the duty calibration runs in every mode. What
  it does show: storing calibration data, as ESP-IDF does with NVS, would not fix this.
- **"`clk_disable_unused` gates a modem clock while the PHY starts."** The message appears
  within milliseconds of the PHY start, but the clock driver knows no modem clock (read,
  not tested).
- **"Receiver overload at the access point is the whole story."** An analog register of the
  board flips the rate fourfold at an unchanged distance and power limit. What is left at
  the best setting (section 5) may still be the access point; not separated.
- **"Patch the library's calibration result"** (`phy_param[415]`) to make a setting stick:
  no effect after the next channel change, the value was folded into a table at PHY start.

## Measurement traps hit

- **The injected calibration data did not control the register.** With `PHY_RF_CAL_NONE`
  the library takes most of the data as given, but `phy_xtal_duty_cal_init` still runs, so
  each of those boots had its own duty value (52 in the one where it was read) while
  `caldata` printed the injected 48. A calibration mode does not tell which calibrations
  run. Read the hardware, not the data that was handed in.
- **Two runs overlapped three times** (a series started before the previous one had
  finished its last step, because a shell wait loop matched its own command line, or
  because the tool put a long command into the background). The affected steps are the last
  of `sweepA`, the first of `recon` and `bt`, and the first 20 dBm step of `stay`; none
  carries a conclusion. Wait for the end of a run by its own exit, not by `pgrep`.
- **`wifi txstat diag` clears the library's hardware counters**, so the differences of
  `wifi dump 4` over a step, which the first version of the script printed (`hw=`), are
  wrong once both are used. The script leaves them out with `DIAG=1`.
- **Several of the library's hardware counters are 10 bits wide** and stand at 1023 after a
  few seconds of traffic (`pwrdrop`, `brx`, `nrx`, `restart`). Not usable.
- **"Retries" is not a per-burst count.** `retry_edca` was 2184 for 2193 frames in a step
  with 2086 bursts of which 539 failed; it counts frames sent again, not exchanges. Use the
  failure states for exchanges.
- **The rate histogram samples the rate control when a frame is handed to the library**,
  not when it is sent, and reads an undocumented structure of `libpp.a` of ESP-IDF
  `2ef4b3a9` (offset 100 of the block `rc_get_sta_trc()` returns points at the current entry
  of the rate schedule). It fits everything else seen, but it is not the hardware's word.
- **The Python uploader is faster than busybox `wget`** (9 to 11 Mbit/s at 5 dBm against the
  8.0 to 8.8 of the earlier records). Rates here compare with each other, not with the
  thermal record.
- **The kernel log lost the "connected" line** once the diagnostics had filled it; the
  script now remembers the time (`assoc=?` in a few early lines).
- **A step text with spaces or quotes** was split by the remote shell twice (`anaw` without
  arguments is refused with "Invalid argument", which looked like a driver fault).
- **Driver mistakes of mine, found by the tests**: the first cap never looked at the signal
  in the first five minutes after boot (a deadline of 0 compared with `jiffies`, which
  starts negative), and `cfg near 1` did not take effect (`wake_up` on a wait whose
  condition was false). Both fixed before the kept build.
- **One boot in about forty did not come up** (kernel `#3`, the seventh reset of a series):
  no answer on the network or on the console ("Write timeout"), the next reset booted. The
  console was not captured. The same was seen once on 2026-12-12 with kernel `#38`.

## Open, not answered

- **Why the crystal duty setting changes the transmitter at full power**, and only there
  (5 dBm is clean for every value, the receive side does not see it). Inference only: the
  transmit signal couples into the crystal oscillator or its buffer, and how much of that
  turns into jitter of the reference depends on where the buffer slices. Channel 6 lies
  3 MHz from the 61st harmonic of the crystal. Nothing here tests that.
- **Other channels.** One access point, channel 6. Channels 1, 2 and 11 to 13 use the
  second calibration result (40 to 62 here), which nothing exercised. Whether the bad bands
  are the same there is unknown.
- **Why the calibration result differs between boots** (39, 48, 50 to 55). It is measured
  through the receiver at 2440 MHz with an access point transmitting on that channel a
  metre away; that the surrounding traffic disturbs it is a guess. ESP-IDF's own capture on
  this board (stage 1a) has 52, a value that is slow here.
- **Whether plain ESP-IDF shows the same variation at 20 dBm.** Very likely (same library,
  same calibration, its capture has a bad value), not measured: an ESP-IDF application needs
  its own bootloader at flash `0x2000`, the SPL slot, which was out of bounds, and nothing
  was found that runs it from another slot. So the comparison the task asked for was
  skipped.
- **What is left at the best setting** (table 5: a retry per frame at 20 dBm, clean below
  11 dBm): the access point's receiver at a metre, or the board's amplifier. Needs the board
  at a few metres or a second access point.
- **At a distance**, where the cap is off: the calibration lottery decides whether 20 dBm
  runs at MCS 0 or MCS 2 and 3, and probably the range. Not measured. `cfg xtalduty 45` (or
  another good value of table 3) is the workaround on this board and channel; it is not
  the default because nothing says it holds for another board, channel or temperature.
- **The drift within one boot of 2026-12-13** (8, then 6.8, then 5 Mbit/s in twenty
  minutes) was not seen again: within a boot the rate stayed put here for 6 and 10 minutes.
  A scan or a reconnect writes the same calibrated value again, so they do not explain it.
- The value of register 17 of block 98 and the other calibration bytes that differ between
  boots were not examined further.
- The register's coding (why 50 is bad between 49 and 51) is not known.
- The cap was tested at one distance. The release at -40 dBm, and a station that moves
  between -30 and -40 dBm, were not exercised (nothing could move).
- This should go to Espressif with the tables of sections 2 and 3.

## Reproduce

Workstation: `scripts/soak-server.py <addr> 8731`. Board (kernel `#18` or later):

```
scp tools/soak/txpower-probe.py root@<board>:/tmp/
ssh root@<board> 'echo "wifi stat" > /proc/s31radio; dmesg | grep "stat: xtal" | tail -1'
ssh root@<board> "python3 /tmp/txpower-probe.py <addr>:8731 ab 'cmd:cfg near 0' sleep3 \
    2000x2 'cmd:cfg xtalduty 52' keepx2 'cmd:cfg xtalduty 45' keepx2 \
    'cmd:cfg xtalduty 0' 'cmd:cfg near 1'"
```

Reboots without writing flash: `.venv/bin/esptool --chip esp32s31 -p <port> --after
watchdog-reset read-mac`.

## Board state at the end

Kernel `#18` with the device tree and root filesystem of `known-good-32m-1` unchanged
(`src/known-good-32m-2/`), joined through `s31wifi`, power save off, `hci0` down (as after
every boot of this image), the cap in force (limit 5 dBm at this spot), `cfg xtalduty` not
set (this boot calibrated 55). 27 resets in the boot series and about a dozen kernel writes
(not counted exactly) during the work; nothing but the kernel slot at `0x500000` was written.
