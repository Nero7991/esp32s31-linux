# Wi-Fi and Bluetooth port

Decision (2026-12-11, by the repo owner): run Espressif's radio libraries inside the Linux
kernel in supervisor mode, the architecture of GrieferPig's independent port
(https://github.com/GrieferPig/esp32-s31-linux), but built from Espressif's standard ESP-IDF
libraries and headers, as our own port on our kernel fork.

Background and the full technical map: `radio-port-study.md` (source reading only; nothing in
it was built or run).

## Libraries

Binary-only, Apache-2.0, fetched from Espressif at the commits ESP-IDF pins. Not committed
here, and neither are linked payloads or flash images that contain them.

| Repo | Contents | Commit pinned by ESP-IDF `2ef4b3a9` |
|---|---|---|
| `espressif/esp32-wifi-lib` | Wi-Fi MAC and stack | `b24ed8ad` |
| `espressif/esp-phy-lib` | PHY | `65cc4d05` |
| `espressif/esp-coex-lib` | Wi-Fi/BT coexistence | `5c9ffdea` |
| `espressif/esp32s31-bt-lib` | Bluetooth controller | `0db451f4` |

Whether a GPL-2.0 kernel image with these linked in may be distributed is an open legal
question. Until it is settled, publish source and fetch scripts only.

## Stages

0. Radio works on this board under plain ESP-IDF. **Wi-Fi done, see below. BLE not yet run.**
1. Payload links into the kernel; PHY calibration runs from a kernel thread.
2. Wi-Fi init and scan results in `dmesg`.
3. cfg80211 scan (`iw dev wlan0 scan`).
4. Connect to an open AP, data path.
5. WPA2-PSK.
6. Bluetooth controller with HCI.

Details, risks and size estimates per stage are in section 5 of the study.

## Stage 0 result (2026-12-11)

ESP-IDF master `2ef4b3a9` installed separately from the older trees (`install.sh esp32s31`),
`examples/wifi/scan` built with `idf.py --preview set-target esp32s31` and
`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`, flashed over the Linux image, then Linux restored.

- 12 access points found, RSSI from -31 to -83 dBm. The on-board antenna path works.
- `pp rom version: 395df10`, `net80211 rom version: 395df10`, `wifi firmware version: 7775782`,
  `phy_version 102,c74ba24,Sep 24 2026`, `mac_version: HAL_MAC_ESP32AX_764`.
- Chip revision v0.0. PHY init to station mode took about 90 ms (log timestamps 415 to 505).
- IDF heap at start: 372 KiB + 16 KiB of internal RAM, 31 KiB RTC RAM.
- Log (network names and addresses redacted): `docs/logs/2026-12-11_idf-wifi-scan-stage0.txt`.

Still to record for stage 0: BLE advertising, the interrupt sources IDF allocates
(`esp_intr_dump`), heap high-water marks, and a dump of the modem clock and power registers
after `esp_wifi_start()` as reference values for stage 1.
