# Wi-Fi and Bluetooth soak, 2026-12-13

Board: Waveshare ESP32-S31-Zero N32R32, XIP radio kernel, joined to a WPA2-PSK/CCMP network
on channel 6 (signal -15 dBm, 802.11ax, 20 MHz), Wi-Fi power save off unless stated. Peer:
`scripts/soak-server.py` on a workstation on the same LAN (itself a Wi-Fi station of the
same access point, on 5 GHz; see "Not covered"). Bluetooth: passive LE scans through `hci0`
only.

Purpose: see whether the Bluetooth controller stall of 2026-12-12 comes back, and find out
why if it does.

## Result

- **The stall came back on kernel `#47`, 5 minutes into the soak** (the 8th scan), was
  captured over JTAG without a reset, and is root-caused and fixed:
  `docs/debugging/2026-12-13_bt-controller-stall.md`. With the fix (kernels `#55`, `#56`):
  **no missed timer target in 3,947 controller wakes** over 4 h 54 min of soak, against 2
  stalls in about 54 wakes on `#47`.
- **A second fault showed up and is fixed**: the station left the network at the access
  point's hourly group rekey when an upload was running (twice; 18.5 and 19 s without
  connectivity each time). `docs/debugging/2026-12-13_wifi-group-rekey-disconnect.md`.
  Fixed in `#56`; seen working at the next two rekeys under load.
- **Not explained**: four pauses of about 10 s in which nothing passes between the
  workstation and the board and nothing is lost (below).
- No kernel oops, warning or RCU stall, no failed transfer, no failed scan and no failed HCI
  command in any phase on `#55` or `#56`. Memory flat.

## Phases

All times UTC-7. One line per cycle was logged on the USB console
(`tools/soak/soak-cycle.sh`, `tools/soak/soak-harsh.sh`); the workstation pinged the board
once a second throughout.

| Phase | Kernel | Time | Pattern |
|---|---|---|---|
| a, first try | `#47` | 06:13 to 06:19 | The pattern of the first stall: every 15 s ten pings to the gateway, a 2 MB download, a 531 kB upload; a 25 s passive scan started first in every second cycle. Stalled in cycle 16. |
| (diagnosis) | `#48` to `#52` | 06:24 to 07:17 | Instrumented builds, see the debugging record. About 5,400 controller wakes in all. |
| a | `#55` | 07:19 to 09:24 (125 min) | As above, with the fix. |
| b1 | `#56` | 09:28 to 10:00 (32 min) | Downloads and uploads back to back; 25 s scans back to back. |
| b2 | `#56` | 10:00 to 10:34 (34 min) | Downloads and uploads back to back; per round `s31bt down`, `s31bt up`, 20 scans of 100 ms, one scan of 3 s. |
| c | `#56` | 10:35 to 11:40 (65 min) | As a, without Bluetooth (`hci0` down). An upload loop ran from 11:08:47 to 11:10:38 on top, to load the 11:09:40 rekey. |
| d | `#56` | 11:41 to 12:19 (38 min) | As a, with `iw dev wlan0 set power_save on`. An upload loop ran from 12:08:49 for 110 s on top, to load the 12:09:40 rekey. |

`#56` is `#55` with the group rekey fix; the kernel source is the same commit, only the
payload differs.

## Totals

| | a, first try (`#47`) | a (`#55`) | b1 (`#56`) | b2 (`#56`) | c (`#56`) | d (`#56`) |
|---|---|---|---|---|---|---|
| Cycles or rounds | 15, then the stall | 354 | 65 scans | 131 rounds | 247 | 106 |
| Scans started (controller wakes) | 8 | 177 | 65 | 2,751 | 0 | 53 |
| Timer targets missed / rescued | 1 (the stall) | 0 / 0 | 0 / 0 | 0 / 0 | - | 0 / 0 |
| Scans or HCI commands failed | 1, then 3 until `hci0` was cycled | 0 | 0 | 0 | - | 0 |
| Transfers failed | 2 (in the stall) | 0 of 708 | 0 of 312 | 0 of 646 | 0 of 494 | 0 of 212 |
| Pings to the gateway, lost | 20 of 250 (in and just after the stall) | 0 of 3,540 | - | - | 0 of 2,470 | 0 of 1,060 |
| Disconnects | 1 (the stall, reason 7) | 1 (rekey, reason 1) | 0 | 0 | 0 | 0 |
| Download, kbit/s, median (min to max) | 7,090 without a scan, 5,387 with | 7,048 (1,287 to 8,743) without, 4,395 (1,084 to 6,274) with | 2 MB + 531 kB per 12.3 s | 2 MB + 531 kB per 6.3 s | 6,639 (1,257 to 8,205) | 6,584 (2,409 to 8,333) without, 3,990 (1,789 to 4,719) with |
| Upload, kbit/s, median (min to max) | 2,871 without, 1,694 with | 1,847 (744 to 3,013) without, 1,127 (189 to 1,720) with | (see download) | (see download) | 1,591 (532 to 2,284) | 1,603 (509 to 2,004) without, 997 (462 to 1,295) with |
| Gateway ping, ms, median of the cycle averages (worst single) | 17 (115) | 17 without (90), 33 with (121) | - | - | 17 (525) | 21 without (531), 38 with (1,206) |
| BLE reports per 25 s scan, median (min to max) | 902 (879 to 972) | 895 (652 to 1,418) | 821 (742 to 964) | 98 per 3 s scan | - | 1,316 (712 to 1,644) |
| Advertisers per scan | 59 to 68 | 53 to 72 | 55 to 70 | 23 to 44 | - | 53 to 76 |
| Radio heap in use, bytes (peak since boot) | 70,672 to 92,400 (131,024) | 70,096 to 70,976 (130,928) | 70,240 to 125,760 (130,928) | 70,464 to 125,968 (131,008) | 70,672 at every cycle end (131,008) | 70,624 to 122,816 (131,008) |
| DMA pool misses | +3,278 | +103,531 | +70,943 | +81,354 | +37,637 | +49,070 |
| Transmit frames / waits for a buffer / errors | 12,955 / 16,293 / 38 (in the stall) | 211,498 / 206,398 / 0 | 103,966 / 166,341 / 0 | 176,156 / 168,117 / 0 | 151,928 / 146,380 / 0 | 74,573 / 92,630 / 0 |
| Temperature, C | 55.9 to 59.9 | 56.8 to 61.6 | 59.9 to 80.0 | 66.0 to 82.7 | 61.2 to 64 (87.3 after the upload loop) | 59.0 to 62 (81.8 after the upload loop) |
| MemFree, kB | 20,812 to 23,288 | 23,096 to 24,536 | 22,632 to 24,308 | 21,656 to 23,996 | 21,764 to 24,424 | 22,024 to 24,276 |
| Slab, kB | 1,828 to 2,248 | 1,724 to 1,800 | 1,756 to 1,820 | 1,756 to 1,836 | 1,760 to 1,860 | 1,756 to 1,832 |
| Workstation ping: lost of sent | 181 of 574 | 22 of 7,497 | 17 of 1,931 | 0 of 2,050 | 0 of 3,902 | 0 of 2,308 |
| Workstation ping, ms: median / 99th percentile / max | 31 / 300 / 328 | 35 / 609 / 9,289 | 375 / 1,797 / 2,835 | 184 / 701 / 1,933 | 22 / 757 / 10,300 | 136 / 669 / 1,312 |

Notes on the table:

- The heap, pool and transmit counters are the driver's (`wifi stat`), read at the end of
  each cycle. "Radio heap in use" in b1 and b2 is a snapshot taken while an upload ran; it
  returns to 70,464 between transfers. The pool misses and the waits for a buffer are the
  normal state of an upload since the throughput work (frames wait instead of being dropped).
- Scans of phase a and d overlap the transfers of their cycle, which is why throughput with
  a scan is lower and the gateway ping slower.
- Workstation ping in b1 and b2 competes with back-to-back transfers in both directions; its
  latency there is queueing behind TCP, not a radio figure.
- Phase a's 22 lost workstation pings: 18 in the rekey disconnect, 4 single ones.

## What else the soak showed

1. **Group rekey disconnect** (fixed, see the result). Rekeys of the day and what happened
   at each are tabulated in the debugging record.
2. **Pauses of about 10 s, four times** (06:39:30 on `#48`, 07:35:23 on `#55`, 10:40:50 and
   11:19:31 on `#56`). The workstation's pings get no answer for 9.3 to 10.3 s and are then
   all answered at once (none lost, reply times 9,289, 8,266, 7,242 ... ms); the download of
   that cycle measures about 1,270 kbit/s instead of 6,600 (2 MB in 12.5 s). All four fell
   into the download of a cycle, which is 2 of every 15 s. No disconnect, no kernel message,
   no Wi-Fi library message. The watchdog caught the last two over JTAG: both CPUs idle in
   all six halts, so the board is waiting, not stuck in code. Bluetooth was down for both of
   those. Whether the frames wait in the access point, in the workstation or in the board's
   receive path is not determined; see "Not covered". None happened in phase d, where the
   watchdog was set to sample the driver's counters during a pause.
3. **Temperature**: 57 to 62 C in the 15 s cycle pattern; 80 to 83 C when downloads and
   uploads run back to back; **87.3 C after 110 s of uploads only**. The board has no heat
   sink and sat in still air. Nothing failed at those temperatures; no limit is enforced.
4. **Memory**: MemFree stayed between 21.7 and 24.5 MB and Slab between 1.72 and 1.86 MB
   over 4 h 20 min on `#55` and `#56`, without a trend. The radio heap returns to the same
   70 KB between transfers.
5. **Upload throughput was lower than in the first try on `#47`**: 1,847 kbit/s median in
   phase a and 1,591 in phase c, against 2,871 in the 15 cycles on `#47` an hour earlier
   (download unchanged at about 7,000). Checked at the end, back to
   back, 26 cycles of the phase c pattern after a fresh boot of each: `#47` 9,090 down
   (8,000 to 9,937) and 2,260 up (1,847 to 3,319); `#56` 8,465 down (7,692 to 9,580) and
   2,000 up (1,673 to 3,195). So 7 and 12 % apart with overlapping ranges, while the same
   `#56` measured 6,639 and 1,591 an hour earlier: the variation between sessions is
   larger than the difference between the builds. A cost of the order of 10 % is not
   excluded; the code moved (every build links the libraries at other addresses) and this
   data path is sensitive to that. Not pursued.
6. **Bluetooth reception**: 895 reports per 25 s scan (36 per second) under the transfers
   of phase a, 821 with transfers back to back. With Wi-Fi power save on (phase d) a scan
   reports 1,316, half as many again: the radio is free for Bluetooth while Wi-Fi sleeps.
7. **After a stall without the fix**, `hci0` was left scanning and refused new scan
   parameters (status 0x0c) until `s31bt down; s31bt up`. Cannot happen with the fix.
8. **Reconnect behaviour**: after each of the three disconnects (one stall, two rekeys)
   `s31wifi` rejoined without help: 10 and 12 s after the event for the rekeys, 12 s after
   the controller came back for the stall. TCP transfers in progress survived the rekey
   disconnects (the cycle's upload measured 189 kbit/s) and failed in the stall.

## How the capture was set up

Written down because the first stall, on 2026-12-12, was lost to a reset.

- `scripts/serial-log.py <port> serial.log tx/`: the only process on the USB serial port.
  Logs every console line with host time; sends files dropped into `tx/` as commands.
- `ping -D -i 1 <addr>` on the workstation, into a file.
- `scripts/hang-capture.sh <dir> <adapter serial>`: triggers on 12 s without a ping reply
  (7 s, later 4 s, in the later phases) or on oops, stall or command timeout text on the
  console. Then, without resetting anything: `scripts/jtag-capture.sh` (both harts halted
  three times 300 ms apart; program counter, privilege, trap registers, all integer
  registers, 256 words of stack; the low-power timer block `0x2010d000`, `MODEM_SYSCON`,
  `MODEM_LPCON`, the modem timer block, the Bluetooth MAC's clock registers, the driver's
  allocator counters), `dmesg`, `/proc/interrupts`, memory, temperature and the process list
  on the console, the JTAG capture again after 30 s and 120 s, and up to 240 s of waiting
  for the board to answer again. `scripts/symstack.py` turns the program counters and
  stack words into kernel symbols.
- Collected for the stall on `#47`: all of the above (three JTAG captures of three halts
  each, at 13, 43 and 134 s into the stall; console dump at 14 s and after recovery). The
  heap and pool figures at the stall are from the cycle line 1 s before it and from the
  console dump; the `/proc/s31radio` commands sent during the stall did not run until it
  ended (they need the radio CPU).
- The watchdog fired five times: the stall (`#47`), a reflash done with it armed (not a
  hang), the 09:09:40 rekey disconnect, and two of the 10 s pauses. The stall provoked on
  `#49` with the rescue off was captured by hand with the same script.

## Reboots

Nine, all by reflashing (`tools/radio-payload/flash-radio.sh`, kernel at 0x500000, with
device tree and root filesystem for `#55` and `#56`): `#48`, `#49`, `#50`, `#51`, `#52`,
`#55`, `#56`, then `#47` and `#56` again for the upload comparison. No reset was needed for any fault. An ssh session of the owner (a
`top`) was open when the first reflash happened and ended with it.

## Not covered

- **The peer was a Wi-Fi station too** (5 GHz, same access point). Throughput figures
  include that hop, and the 10 s pauses cannot be assigned to the board, the access point
  or the workstation from this data. A wired peer, or a continuous ping from the board to
  the gateway next to the workstation's, would separate them.
- One access point, one channel, signal -15 dBm (1 to 2 m). No weak-signal, roaming or
  loss-of-access-point case; no open network, PMF or WPA3.
- Bluetooth: passive scanning only. No advertising, connection, pairing or active scan, so
  none of the controller code those use ran (it is also executed from flash, see the open
  items of the stall record).
- Power save on: 38 minutes of the cycle pattern only (modem sleep was really in use:
  33,683 PHY enable calls). No long idle stretch, no other DTIM setting, no Bluetooth
  activity other than the scans.
- The rescue path of the stall fix did not run on `#55` or `#56` (no target was missed). It
  ran 19 times on the instrumented builds.
- The held EAPOL-Key frame path ran twice (11:09:40 and 12:09:40).
- The non-XIP kernel was not soaked.
- Nothing ran longer than 2 h 5 min without a reboot; the longest uptime of a fixed build
  was 2 h 52 min (`#56`).
