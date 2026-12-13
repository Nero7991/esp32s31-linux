# Board: Waveshare ESP32-S31-Zero

Vendor documentation: https://docs.waveshare.com/ESP32-S31-Zero
(`waveshare-esp32-s31-zero.pdf` here is a print of that page taken 2026-12-11.)

Our unit is the N32R32 variant: ESP32-S31NRV32 rev v0.0, 32 MB flash (GigaDevice, JEDEC
`c8 40 19`), 32 MB PSRAM, 40 MHz crystal.

What matters for Linux:

- **This is not the Function-CoreBoard-1** that Espressif's images target. Since 2026-12-12 the
  radio image boots a device tree for this board (`esp32s31-zero.dts` on the kernel branch),
  see the pin map below.
- USB Type-C goes to the chip's USB Serial/JTAG. There is no USB-UART bridge. UART0 TX and RX
  are on castellated pins.
- No Ethernet PHY on the board, so the article's Ethernet steps do not apply.
- WS2812B RGB LED, BOOT and RESET buttons, 15 GPIOs on the edge, a 40-pin connector carrying
  RGB LCD, touch and SD signals, and USB Host D+/D- solder pads on the back.
- Storage variants exist with 16 or 32 MB flash and 16 or 32 MB PSRAM. The 32 MB flash needs
  the QE fix in our u-boot fork (`docs/debugging/2026-12-11_slow-boot-flash-dio.md`).
- Waveshare's own examples use ESP-IDF v6.1 with `--preview`.

## Heat (2026-12-13)

The board has no heat sink and the chip gets hot. On-chip sensor, still air, room
temperature, measured on our unit (`docs/thermal/2026-12-13_heat-under-wifi-traffic.md`):

| State | Die, C |
|---|---|
| `wlan0` down | 37 |
| Joined, idle, Wi-Fi power save on / off | 43 / 53 |
| Two busy CPUs, or a download | 66 |
| Upload, transmit power limit 5 / 8.5 / 15 dBm | 65 / 69 / 77 |
| Upload at the default 20 dBm, no guard | past 90 after two minutes, still rising |

- The datasheet rates the part for 85 C ambient and gives no limit for the die, no thermal
  resistance and no thermal shutdown.
- Since kernel `#59` the radio image protects itself: above 80 C the Wi-Fi transmit power
  limit is lowered step by step (20, 15, 8.5, 5, 2 dBm) and raised again below 75 C; at
  105 C the radio is closed and the system powers off (it stays off until a reset; poweroff
  does not cut the supply). State: `/sys/class/thermal/thermal_zone0/temp`,
  `/sys/class/thermal/cooling_device0/cur_state`, `iw dev wlan0 info`.
- Close to the access point, lower the transmit power yourself: it runs cooler and, at one
  metre, faster up (8 to 9 Mbit/s at 5 dBm every time, 1.8 to 8 at 20 dBm):
  `iw dev wlan0 set txpower limit 500`; the setting is lost at reboot.
- If the board is idle most of the time, `iw dev wlan0 set power_save on` takes 10 C off.
- In a case or in warm surroundings, fit a heat sink. A signal baseline taken before one was
  fitted is in the thermal record, with `tools/soak/signal-baseline.sh` to repeat it.
- The images other than the radio image have no guard.

## Pin map (2026-12-12)

Sources, all public:

- **Page**: https://docs.waveshare.com/ESP32-S31-Zero (pinout table of the page, read
  2026-12-12; the PDF print in this directory does not contain the table).
- **Schematic**: `ESP32-S31-Zero-schematic.pdf`, one sheet (Altium, dated 2026-10-20), from
  https://github.com/waveshareteam/ESP32-S31-Zero (`hardware/schematic/`, commit `8feb078`).
  Not copied here. The blocks of the sheet are named below (TYPE C, RGB LED, KEY, ESP32 S31,
  CONNECTOR).
- **Examples**: the pin defines in `examples/esp-idf/` of the same repository.

Confidence: "two sources" means schematic and page or example agree. Nothing here was probed
with a meter or a scope; what was exercised from Linux is in the last column.

| Function | GPIO | Source | Checked on the board |
|---|---|---|---|
| USB Type-C D- / D+ (USB Serial/JTAG) | 33 / 34 | Schematic ESP32 S31 (nets USB_N, USB_P) and TYPE C; page ("J2 pin 32/34 shares USB D-/D+") | yes, it is the console |
| BOOT button S1, to ground, 10 kOhm pull-up R28 | 61 | Schematic KEY; example `04_boot_button` | line reads released; never pressed |
| RESET button S2 | none: CHIP_PU (net EN), 10 kOhm R27, 1 uF C32 | Schematic KEY | no |
| WS2812B-1010 LED data in, through level shifter Q1 to 5 V; R16 10 kOhm pull-up on the GPIO | 60 | Schematic RGB LED; example `02_blink_rgb` | no (no driver) |
| UART0 TX (499 Ohm series R14) / RX, castellated pins TX and RX | 58 / 59 | Schematic ESP32 S31 (nets TXD0, RXD0) and H2; page; example `05_uart_loopback` | driver probes; pins not probed |
| I2C (touch panel) SDA / SCL, J2 pins 21 / 23; pull-ups R7, R29 not fitted | 52 / 53 | Schematic CONNECTOR and the resistor group; page; example `06_i2c_scan` | bus scans empty; pins not probed |
| Touch interrupt / reset, J2 pins 25 / 27 | 7 / 38 | Schematic CONNECTOR; page | no |
| SD card D0, D1, D2, D3, CLK, CMD, J2 pins 29, 31, 33, 35, 37, 39 (D0, CLK, CMD shared with the resistive touch SPI) | 20, 21, 22, 23, 24, 25 | Schematic CONNECTOR; page | no (no socket on the board) |
| LCD PCLK, RESET, VDD_EN, PWM, H_EN (DE), HSYNC, VSYNC, J2 pins 5, 9, 11, 13, 15, 17, 19 | 40, 37, 39, 42, 43, 44, 45 | Schematic CONNECTOR; page | no |
| LCD B3..B7, J2 pins 8, 10, 12, 14, 16 | 8..12 | same | no |
| LCD G2..G7, J2 pins 18, 20, 22, 24, 26, 28 | 13..18 | same | no |
| LCD R3..R7, J2 pins 30, 32, 34, 36, 38 | 19, 33, 34, 35, 36 | same | no |
| J2 pin 40 | 54 | same | no |
| Castellated pads (schematic header H2, pins 18 down to 2): 5V, GND, 3V3, then | 0, 1, 2, 3, 4, 5, 6 (LP GPIOs), 46, 47, 48, 49, 50, 51, 59 (RX), 58 (TX) | Schematic CONNECTOR (H2); page | no |
| USB OTG high-speed D- / D+ on rear pads P8 / P9, 0 Ohm R19 / R20 | dedicated pins USB_DM / USB_DP | Schematic ESP32 S31; page | controller probes; pads not used |
| Flash (GD25Q256) and PSRAM | dedicated pins | Schematic ESP32 S31 | yes, it boots |

Details that matter:

- **GPIO36** (LCD_R7) has a 10 kOhm pull-up R15, marked "1: 3V3 flash" on the schematic: a
  strapping pin, do not pull it low during reset. **GPIO61** (BOOT) is the download mode strap.
  GPIO37 and GPIO60 have places for strap resistors (R6/R30 not fitted, R16 10 kOhm up, R18
  not fitted or 10 kOhm down).
- GPIO33 and GPIO34 are the USB console and also LCD_R4 and LCD_R5 on J2: an RGB panel on J2
  and the USB console exclude each other.
- GPIO0 and GPIO1 can carry a 32 kHz crystal, GPIO4 and GPIO5 the two DAC outputs, GPIO6 a
  touch channel, GPIO46 to GPIO51 ADC inputs (page).
- The JTAG pins MTMS, MTDI, MTCK, MTDO are GPIO57, 56, 55, 54 (schematic net names IO57 to
  IO54); only GPIO54 leaves the chip, on J2 pin 40.
- Power: USB VBUS through diode D1 to the 5V net, MP1605 buck converter to 3.3 V (2 A max by
  the schematic note). No battery circuit.
- Not confirmed: where each pad sits on the physical board. The page's table puts 5V, GND,
  3V3 and GPIO0 to GPIO5 on one side and TX, RX, GPIO51 down to GPIO46 and GPIO6 on the other;
  its pictures were not read. Also not confirmed: whether our unit has the antenna or the IPEX connector fitted
  (not looked at; radio reception works).

What the device tree does with this is in `docs/peripherals/2026-12-12_tsens-and-zero-dt.md`.

## Chip documents

Copies of Espressif's public documents, identical (SHA-256) to the files on
documentation.espressif.com when checked on 2026-12-11; no newer release existed then.

- `esp32-s31_technical_reference_manual_en.pdf`: Technical Reference Manual, Pre-release v0.2
  (2026-11-18, 1332 pages). No HP CPU, MMU or TLB chapter yet.
  https://documentation.espressif.com/esp32-s31_technical_reference_manual_en.pdf
- `esp32-s31_datasheet_en.pdf`: Datasheet, Pre-release v0.6 (2026-11-19, 112 pages).
  https://documentation.espressif.com/esp32-s31_datasheet_en.pdf

Facts used so far: each HP core has a private 32 KB instruction cache and the two cores share
one 64 KB data cache, both two-way set associative with 64-byte lines (TRM 5.3.3.2).
