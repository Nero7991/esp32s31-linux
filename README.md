# esp32s31-linux

Notes, scripts and logs for running Linux on the Espressif ESP32-S31, reproducing
Espressif's preview port and then going past it.

Reference: [Linux on a Microcontroller: The ESP32-S31](https://developer.espressif.com/blog/2026/12/linux-on-esp32-s31/)
(Espressif Developer Portal, 2026-12-10).

This repo holds no kernel or bootloader source. The upstream trees are cloned into `src/`
(gitignored) by `scripts/fetch.sh`.

## Status

Nothing built or flashed yet. See `docs/upstream-notes.md` for what the article states and
`CLAUDE.md` for the working plan.

## Quick start

```bash
bash scripts/fetch.sh          # clone buildroot + esp-buildroot-external into src/
bash scripts/build.sh          # configure and build the hello-python image
bash scripts/flash.sh <port>   # write s31_full_flash.bin at 0x0
```

Console is 115200 baud.

The image for the Waveshare ESP32-S31-Zero (32 MB flash, Wi-Fi, Bluetooth, writable `/data`)
is built from pinned commits with `scripts/build-radio-32m.sh`; prerequisites and the
manifest are in `docs/build/2026-12-15_reproducible-radio-image.md`.

## Layout

| Path | Contents |
|---|---|
| `docs/upstream-notes.md` | Facts extracted from the Espressif article (hardware, repos, flash layout, boot log) |
| `docs/debugging/` | Dated root-cause write-ups |
| `scripts/` | fetch, build, flash helpers |
| `src/` | Upstream clones and build output (gitignored) |
