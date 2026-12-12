# CLAUDE.md

Goal: get Linux running on an ESP32-S31 board, first by reproducing Espressif's preview
(https://developer.espressif.com/blog/2026/12/linux-on-esp32-s31/), then extending it.

**This repo is public.** Keep host names, LAN addresses, serial numbers, MACs and credentials
out of committed files. Host-specific facts go in `CLAUDE.local.md` (gitignored).

## Read first

- `docs/upstream-notes.md`: everything the article states (repos, branches, build commands,
  flash layout, expected boot log, limitations) and what it leaves out.
- `CLAUDE.local.md`: which serial ports the boards are on, disk constraints, local tooling.

## Current state (2026-12-11)

- S31 board identified: ESP32-S31NRV32 rev v0.0 with **32 MB flash and 32 MB PSRAM**, not the
  16 MB + 16 MB the article's image assumes. Board model (CoreBoard-1 or Korvo-1) not yet
  confirmed. Port and download-mode notes are in `CLAUDE.local.md`. The two other attached
  devices are ESP32-S3 and are not part of this project.
- esptool 5.7.0 in `.venv/` supports `--chip esp32s31`; the scripts default to it.
- Trees fetched: `esp-buildroot-external` at `a87fc32`, Espressif Buildroot fork
  `integration/v2025.02` at `9bdc6fa`. The external tree's README says to use the fork, not
  upstream Buildroot as the article does; we follow the README.
- hello-python image built (`src/buildroot/output/images/s31_full_flash.bin`, 16 MB layout,
  about 35 minutes, 17 GB in `src/buildroot`). Branch heads at build time: linux `122cae9`,
  u-boot `f3763a5`, opensbi `0a3ea69`, esp-linux-bsp `0b3cbe2`.
- Emulator dry run passes: `esp-emu` v1.5.0 boots it to the Python greeting and a shell with
  2 CPUs and 13964K/16384K memory. Log: `docs/logs/2026-12-11_emu-hello-python.txt`.
- Factory flash backed up and verified against the chip. The factory firmware is an ESP-IDF
  `board_test` app.
- **Linux boots on the real S31 with the console on USB Serial/JTAG** (`ttyGS1`), no UART
  bridge needed. Built with `BR_FRAGMENT=configs/hello-python-usb-console.fragment`
  (patches in `patches/linux` and `patches/uboot`, overlay in `board/usb-console`). Shell
  input and output both work; 2 CPUs, 13964K/16384K memory, machine model
  Function-CoreBoard-1 device tree. Logs: `docs/logs/2026-12-11_hw-*.txt`. Bring-up traps
  are in `docs/debugging/2026-12-11_usb-console-bringup.md`.
- SPL, OpenSBI and U-Boot still print on UART0 only, so nothing is visible over USB between
  the ROM banner and the kernel's `console [ttyGS1] enabled` line (about 3.5 s of kernel time).
- The image uses 16 MB of the board's 32 MB flash and 16 MB of its 32 MB PSRAM.
- Images kept in `out/images/`: `s31_hello_python_stock.bin`, `s31_hello_python_usb_console.bin`.
  The stock image has not been flashed.

## Plan

1. Identify the board. Confirm which attached port is the S31, that the chip reports as
   ESP32-S31, and the flash and PSRAM sizes (the article's image assumes 16 MB each). Confirm
   it is the Function-CoreBoard-1 or find the matching device tree.
2. Get an esptool that supports `--chip esp32s31`. Use a venv in the repo; do not upgrade the
   system-wide esptool, other projects use it.
3. **Back up the flash before the first write** (`esptool read-flash 0 ALL`), stored outside git.
4. `scripts/fetch.sh`, then `scripts/build.sh`. Record the commit hashes built from: the
   article gives branches only.
5. Optional dry run in `esp-emu` before touching hardware.
6. `scripts/flash.sh <port>`, console at 115200, compare against the expected boot log.
7. After that: the standard image, Ethernet, then whatever the user picks (writable rootfs,
   SD, USB, kernel from PSRAM).

## Open questions

- Boot is slower than the article: the Python greeting appears roughly 20 s after reset
  (article: 8.5 s to prompt), and the kernel log jumps from 0.36 s to 3.53 s before the USB
  console is enabled. Not investigated.
- Whether Ethernet works on this board (not cabled yet).
- Using the full 32 MB flash and PSRAM.
- Early boot output (SPL, OpenSBI, U-Boot) over USB.
- Whether the user's S31 board is a Function-CoreBoard-1 or a Korvo-1. The CoreBoard-1 image
  boots on it, which does not prove the model; check the silkscreen.

Answered: esptool 5.7.0 has S31 support. The standard images are
`espressif_esp32s31_function_core_board_1_defconfig` (and `_1_xip_nor`, `_nonxip`,
`_nor_sd_rootfs`); the second board is `espressif_esp32s31_korvo_1`.

## Conventions

- Upstream trees and build output live in `src/` (gitignored). Never commit them. Local kernel
  or U-Boot changes are kept as patches under `patches/<component>/`, or as a fork if they grow.
- Scripts in `scripts/` take the serial port as an argument; no hardcoded ports.
- Root-caused problems get `docs/debugging/YYYY-MM-DD_<slug>.md`: question, answer, procedure,
  raw evidence, rejected hypotheses, measurement traps, open items.
- Save serial captures of each first boot under `docs/logs/` (trimmed of anything private).
- No emojis and no em-dashes anywhere. Stage files by explicit path, never `git add -A`.
- Buildroot must not be built as root, and its path must not contain spaces.
