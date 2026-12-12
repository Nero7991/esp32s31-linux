# USB Serial/JTAG console bring-up on the ESP32-S31 (2026-12-11)

## The question

"Linux prints only on UART0 and we have no UART bridge. Can the console run over the board's
USB Serial/JTAG port, and why did the first attempts after flashing show no Linux output?"

Hardware: ESP32-S31NRV32 rev v0.0, 32 MB flash, 32 MB PSRAM, connected only through its USB
Serial/JTAG port (via a hub). Build: hello-python defconfig, esp-buildroot-external `a87fc32`,
Espressif Buildroot fork `9bdc6fa`, linux `122cae9`, u-boot `f3763a5`, opensbi `0a3ea69`.
Symptoms: after flashing, 290 bytes captured, ending in `waiting for download`; later, the
board rebooted every time the capture script opened the port.

## The answer

Yes. The kernel already carries a USB Serial/JTAG serial driver (`esp32_acm.c`); it only needed
a Kconfig dependency, a device tree binding (interrupt source 2) and `console=ttyGS1`. The two
"no output" symptoms were host-side reset problems, not kernel problems: a plain esptool hard
reset keeps a BOOT-button download-mode chip in download mode, and clearing DTR before RTS when
opening the port resets the chip.

## Procedure

1. Read the image's console setup: `inittab` and `esp-example-target.conf` use `ttyS0`;
   U-Boot's `include/configs/esp32s31.h` sets `console=ttyS0`.
2. Look for an existing driver: `drivers/tty/serial/esp32_acm.c`, compatible `esp,esp32s3-acm`,
   device name `ttyGS`, gated on `XTENSA_PLATFORM_ESP32`.
3. Get the S31 interrupt source for USB Serial/JTAG from ESP-IDF master
   `components/soc/esp32s31/include/soc/interrupts.h`: source 2. Cross-check of the method:
   UART0 is 9 and systimer target 0 is 33 in that file, matching the kernel's `esp32s31.dtsi`.
4. Patch, rebuild, run in `esp-emu --console usb-jtag` (shows only the USB endpoint). Output
   appeared; this isolates the TX path and the device tree binding from hardware effects.
5. Flash with `--after no-reset`, reset, capture the port with `scripts/capture.py`.
6. Run shell commands over USB and read `/proc/interrupts` to confirm the RX interrupt counts.

## Evidence

Reset with `--after hard-reset` (stays in download mode):

```
rst:0x17 (CHIP_USB_UART_RESET),boot:0x6e (DOWNLOAD(USB/UART0/SPI))
waiting for download
```

Reset with `--after watchdog-reset` (boots flash):

```
rst:0x17 (CHIP_USB_UART_RESET),boot:0x58 (SPI_FAST_FLASH_BOOT)
load:0x2f040000,len:0x9444
entry 0x2f040000
[    3.561311] printk: legacy console [ttyGS1] enabled
...
Hello, ESP Linux! This is Python 3.12.9 on riscv32
~ #
```

Shell over USB on hardware:

```
/dev/ttyGS1
ttyGS1               -W- (EC     )  250:1
ttyS0                -W- (E   p  )  251:0
 14:          0          0 esp-intmtx   9 Level     esp32-uart
 15:         14          0 esp-intmtx   2 Level     esp32s3-acm
```

Full captures: `docs/logs/2026-12-11_hw-first-boot-usb-console.txt`,
`docs/logs/2026-12-11_hw-shell-usb-console.txt`, `docs/logs/2026-12-11_emu-usb-console.txt`.

## Measured and REJECTED (do not retry)

- "The RX interrupt wiring is wrong." Suspected because typed input was never echoed in the
  emulator and the ACM interrupt count stayed 0. Rejected: on hardware the count rose to 14 and
  commands ran. In the emulator the receive count register (`0x2039103c`) read 0 and INT_RAW
  bit 2 was clear, so esp-emu 1.5.0 never delivered stdin to the endpoint in that mode.
- "The image does not boot on a 32 MB flash / 32 MB PSRAM board." Rejected: it boots; it just
  uses 16 MB of each.
- `esptool --after hard-reset` to leave download mode. Does not work here: boot stays `0x6e`.

## Measurement traps hit

- Running `capture.py` and esptool on the same port at once: the capture swallowed esptool's
  reply, esptool failed with a pySerial error, and no reset happened. The banner in that
  capture was stale buffered output. One process per port.
- `capture.py` originally set `dtr = False` then `rts = False` before opening. The kernel
  asserts both on open, so lowering DTR first passes through DTR=0, RTS=1, which resets the
  chip. Every capture restarted the board, and commands sent a second later were lost in the
  boot log. Now both lines are left asserted.
- Commands sent before the shell prompt are echoed by the tty but discarded when getty starts.
  Wait for `~ #`.
- The factory `board_test` firmware drops off USB about 1 s after boot, which looked like a
  bad cable or hub. It only stays enumerated in download mode.
- A `pkill -f` pattern that matched its own shell command line killed the test run (exit 144).

## Open, not yet answered

- Why boot is slower than the article (greeting about 20 s after reset; kernel log jumps from
  0.36 s to 3.53 s before the USB console comes up).
- Long output over USB relies on the TX-empty interrupt; a 10-line `dmesg | grep` worked, large
  transfers were not stress tested.
- Behaviour with no USB host reading: the patch drops console output after a 50 ms stall
  instead of the stock 1 s wait per character. Not tested: the host had the port open during
  every boot so far.
- SPL, OpenSBI and U-Boot output over USB.

## CORRECTION (2026-12-11, later the same day)

- The open item "why boot is slower than the article" is answered in
  `2026-12-11_slow-boot-flash-dio.md`: the flash was stuck in DIO at 40 MHz.
- The board is a Waveshare ESP32-S31-Zero, not a Function-CoreBoard-1.
- The patches described here now live in our linux and u-boot forks, not in `patches/`.
- esptool can enter download mode by itself while Linux is running; the BOOT button is only
  needed with firmware that drops off USB (the factory `board_test` app).
