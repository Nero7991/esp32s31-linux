# Radio stage 0, Bluetooth LE: passive scan and reference capture under plain ESP-IDF (2026-12-12)

## The question

"Does Bluetooth LE work on this board under plain ESP-IDF at the commit we use, and what does
bringing the controller up change: which registers in the blocks dumped for Wi-Fi, which
interrupt sources, how much heap, how long?" Receive only: a passive scan, no advertising, no
connection.

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: ESP-IDF master `2ef4b3a9`,
`idf.py --preview set-target esp32s31`, Bluetooth library `esp32s31-bt-lib` `0db451f4`, PHY
library `65cc4d05`, coexistence library `5c9ffdea`.

## The answer

It works. `tools/idf-ble-ref` (NimBLE host, observer role only) saw **70 advertisers in 15.1 s,
2558 advertising reports, RSSI from -95 to -45 dBm** (first run: 72 advertisers, 5733 reports
in about 33 s, -97 to -45 dBm).

- `esp_bt_controller_init()` 5.5 ms, `esp_bt_controller_enable()` 87 ms and 122 ms (it runs the
  full PHY calibration), host synchronised 3.3 ms after `esp_nimble_init()`.
- Internal heap used, cumulative: 26.8 KB after init, 31.3 KB after enable, 38.2 KB with the
  NimBLE host up, 41.3 KB at the scan peak.
- Interrupt sources: `MODEM_LP_TIMER` (127) allocated at init; `MODEM_BT_MAC` (124) and
  `MODEM_BT_MAC_INT1` (133) at enable. All three at level 3 on CPU 0.
- In the dumped blocks controller init changes six registers and enable five more (table
  below). Nothing in them changes between enable, a running scan and after the scan.
- Controller identification: `BTDM version [2857eac]`, `BLE controller compile version
  [fa8c337]`, `phy_version 102,c74ba24,Sep 24 2026`, `libbtbb version: c9cd63c`.

Not what the ESP32-C6 generation looks like: this chip uses a dual-mode controller
architecture (`CONFIG_BT_DUAL_MODE_ARCH`, sources in `components/bt/porting_btdm`, libraries
`libble_app.a`, `libbtdm_common.a`, `libbredr_app.a`). See `bt-port-study.md`.

## Procedure

1. `tools/idf-ble-ref`: a copy of `tools/idf-radio-ref` with the Wi-Fi calls replaced by
   `esp_bt_controller_init()`, `esp_bt_controller_enable(ESP_BT_MODE_BLE)`, `esp_nimble_init()`
   and `ble_gap_disc()` with `passive = 1`, `filter_duplicates = 0`, interval and window 100 ms.
   Same register blocks, same line format (`REG <phase> <block> <addr> <value>`), so the
   captures diff against the Wi-Fi one. Phases: `boot`, `bt_init`, `bt_enable`, `host_sync`,
   `scanning` (3 s into the scan), `after_scan`. The app keeps advertiser addresses in RAM only
   and prints an index, the address type, the report count and the RSSI range.
   `sdkconfig.defaults` turns the central, peripheral and broadcaster roles off.
2. Build in `src/idf-apps/ble-ref` (copy of the source directory; build output is not
   committed), flash bootloader, partition table and app (`0x2000`, `0x8000`, `0x10000`),
   `--after watchdog-reset`, capture with `scripts/capture.py`.
3. Restore Linux: only the SPL at `0x2000` had been overwritten (the app ends at `0x98600`,
   U-Boot starts at `0x100000`). Written back from `src/buildroot/output/images/spl_app.bin`
   (the hello-python build's SPL, which the earlier records say was on the board; the
   `src/out-radio` one differs in 39 bytes and has never been tried). Linux booted to a shell
   (kernel build #13).
4. Diff the phases (a few lines of Python over the `REG` lines).

## Evidence

Captures: `docs/radio/ref/idf-2ef4b3a9-ble-regs.txt` (registers, heap, interrupt tables,
results), `docs/logs/2026-12-12_idf-ble-scan-stage0.txt` (console without the register lines,
70 `ADV` lines). Addresses redacted.

```
I (3316) BTDM_INIT: BTDM version [2857eac]
I (3316) BTDM_SLEEP: Using 136 kHz RC as clock source
I (3316) BLE_CTRL_INIT: BLE controller compile version [fa8c337]
I (3316) BTDM_INIT: BTDM controller init OK
RESULT esp_bt_controller_init 0x0
I (3416) phy_init: phy_version 102,c74ba24,Sep 24 2026,10:10:07
W (3416) phy_init: failed to load RF calibration data (0x1102), falling back to full calibration
I (3506) phy: libbtbb version: c9cd63c, Sep 24 2026, 10:10:11
RESULT esp_bt_controller_enable 0x0
TIME bt_init_us 5565 bt_enable_us 87050
RESULT esp_nimble_init 0x0
TIME host_sync_us 3351
RESULT ble_gap_disc 0 (passive, 10000 ms)
SCAN no completion event from the host, ble_gap_disc_cancel 0
TIME scan_us 15091723
SCAN reports in the second after the stop: 0
SCAN complete reason -1 advertisers 70 reports 2558 table_overflow 0 rssi_min -95 rssi_max -45
SCAN report types adv_ind 1939 adv_direct_ind 0 adv_scan_ind 0 adv_nonconn_ind 619 scan_rsp 0
```

Registers that change (all other registers of the seven blocks keep their boot value; the boot
values are identical to the Wi-Fi capture's):

| Step | Register | Before | After |
|---|---|---|---|
| init | `modem_syscon+0x04` (clk_conf) | `00201002` | `7e601002` |
| init | `modem_syscon+0x0c` (power state) | `00000000` | `64646400` |
| init | `modem_syscon+0x14` (clk_conf1) | `00000000` | `00070080` |
| init | `modem_lpcon+0x04` | `00000000` | `00000041` |
| init | `modem_lpcon+0x18` (clk_conf) | `00000001` | `0000000b` |
| init | `modem_lpcon+0x20` (power state) | `00000000` | `66660000` |
| init | interrupt matrix, source 127 | 0 | CPU line 23 |
| enable | `hp_sys_clkrst+0x174` | `0000004c` | `0000044c` |
| enable | `pmu+0x184` | `00000000` | `ffff0000` |
| enable | `modem_syscon+0x14` | `00070080` | `003fe080` |
| enable | `modem_syscon+0x18` | `00000000` | `10003802` |
| enable | `modem_lpcon+0x18` | `0000000b` | `0000000f` |
| enable | interrupt matrix, sources 124 and 133 | 0 | CPU lines 24 and 25 |

Interrupt table of CPU 0 during the scan (`esp_intr_dump`): line 7 level 3 `MODEM_LP_TIMER`,
line 8 level 3 `MODEM_BT_MAC`, line 9 level 3 `MODEM_BT_MAC_INT1`; the rest is what every
ESP-IDF app has (system timer, watchdog, inter-CPU). No shared interrupts.

Heap (`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`):

| Phase | Free | Used since boot |
|---|---|---|
| boot | 429528 | |
| bt_init | 402740 | 26788 |
| bt_enable | 398192 | 31336 |
| host_sync | 391288 | 38240 |
| scanning | 388344 (minimum 388208) | 41184 (peak 41320) |
| after_scan | 391288 | 38240 |

Sizes in the ESP-IDF image (`idf_size --archives`): `libble_app.a` 221.8 KB, `libbtdm_common.a`
22.2 KB, `libbt.a` (NimBLE host, observer only, and the porting layer) 30.3 KB, `libbtbb.a`
4.3 KB.

## Measured and REJECTED (do not retry)

- "ESP-IDF at this commit has no Bluetooth for the S31, or needs an extra option." It builds
  with `CONFIG_BT_ENABLED=y` and `CONFIG_BT_NIMBLE_ENABLED=y` alone; `SOC_BT_SUPPORTED`,
  `SOC_BLE_SUPPORTED` and `SOC_BT_CLASSIC_SUPPORTED` are set for the chip.
- "A scan with a duration ends by itself" (in this configuration). `ble_gap_disc()` with
  `duration_ms = 10000` never delivered `BLE_GAP_EVENT_DISC_COMPLETE`: the first run was still
  receiving 33 s later, the second was cancelled by the app after waiting 12 s past the dump.
  `ble_gap_disc_cancel()` returns 0 and no report arrives afterwards. The cause was not
  looked for (see open items); the app cancels explicitly.
- "The restore after an ESP-IDF app needs the whole Linux image." Only the SPL region is
  overwritten by these apps.

## Measurement traps hit

- The scan lasted 15.1 s, not 10: 3 s wait, the register dump, then 12 s waiting for the
  completion event that did not come. Rates: 170 reports per second in both runs.
- `esp_bt_controller_init()` prints the Bluetooth address (`BLE_CTRL_INIT: Bluetooth MAC`).
  The captures are filtered; the app itself prints no address.
- A first look at the interrupt dump through a `grep ... | head` cut off the two lines that
  matter (lines 8 and 9); read the whole table.
- The advertiser count depends on how long the scan runs and on the hour. Compare rates and
  the RSSI range, not counts.
- The workstation clock is not in the time zone of the commit dates; file dates in `src/` are
  local machine time.

## Not determined, open

- Why NimBLE's discovery timer does not end the scan in an observer-only build at this commit.
- Whether anything can be transmitted: no advertising, no active scan, no connection was tried
  (by instruction).
- Bluetooth Classic (`libbredr_app.a`): not built, not run.
- PHY and analog register state (not in the dumped blocks), as for Wi-Fi.
- The 1 dB to 2 dB spread between runs at the weak end is environment; no reference
  transmitter was used.

## State of the board

Linux radio image restored and booted after the capture (see `stage6a-bt-controller-in-kernel.md`
for the image it runs now).
