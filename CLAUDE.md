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

Repo created. Nothing cloned, built or flashed. Every fact in `docs/upstream-notes.md` comes
from the article and is unverified here.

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

- Which UART or USB interface carries the Linux console on this board (the article flashes
  through `/dev/ttyUSB0`, a UART bridge; our boards enumerate as USB Serial/JTAG).
- Minimum esptool version with S31 support.
- Name of the standard, non-Python defconfig.
- Whether the user's board matches the article's board and memory sizes.

## Conventions

- Upstream trees and build output live in `src/` (gitignored). Never commit them. Local kernel
  or U-Boot changes are kept as patches under `patches/<component>/`, or as a fork if they grow.
- Scripts in `scripts/` take the serial port as an argument; no hardcoded ports.
- Root-caused problems get `docs/debugging/YYYY-MM-DD_<slug>.md`: question, answer, procedure,
  raw evidence, rejected hypotheses, measurement traps, open items.
- Save serial captures of each first boot under `docs/logs/` (trimmed of anything private).
- No emojis and no em-dashes anywhere. Stage files by explicit path, never `git add -A`.
- Buildroot must not be built as root, and its path must not contain spaces.
