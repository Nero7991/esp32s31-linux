# Board: Waveshare ESP32-S31-Zero

Vendor documentation: https://docs.waveshare.com/ESP32-S31-Zero
(`waveshare-esp32-s31-zero.pdf` here is a print of that page taken 2026-12-11.)

Our unit is the N32R32 variant: ESP32-S31NRV32 rev v0.0, 32 MB flash (GigaDevice, JEDEC
`c8 40 19`), 32 MB PSRAM, 40 MHz crystal.

What matters for Linux:

- **This is not the Function-CoreBoard-1** that Espressif's images target. We still boot the
  CoreBoard-1 device tree; it has no Zero-specific pin assignments yet.
- USB Type-C goes to the chip's USB Serial/JTAG. There is no USB-UART bridge. UART0 TX and RX
  are on castellated pins.
- No Ethernet PHY on the board, so the article's Ethernet steps do not apply.
- WS2812B RGB LED, BOOT and RESET buttons, 15 GPIOs on the edge, a 40-pin connector carrying
  RGB LCD, touch and SD signals, and USB Host D+/D- solder pads on the back.
- Storage variants exist with 16 or 32 MB flash and 16 or 32 MB PSRAM. The 32 MB flash needs
  the QE fix in our u-boot fork (`docs/debugging/2026-12-11_slow-boot-flash-dio.md`).
- Waveshare's own examples use ESP-IDF v6.1 with `--preview`.

Not yet extracted: the GPIO numbers for the LED, buttons, SD and UART0 pins (the page's pinout
is interactive and only partly captured in the PDF; use the schematic under Resources).
