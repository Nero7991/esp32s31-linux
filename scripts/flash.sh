#!/usr/bin/env bash
# Write the full image at 0x0. Needs an esptool release that knows --chip esp32s31.
# Usage: flash.sh <port> [image]
set -euo pipefail
PORT="${1:?usage: flash.sh <port> [image]}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${2:-$ROOT/src/buildroot/output/images/s31_full_flash.bin}"
ESPTOOL="${ESP_ESPTOOL:-$ROOT/.venv/bin/esptool}"

# watchdog-reset: over USB Serial/JTAG a plain hard reset leaves a chip that was put in
# download mode with the BOOT button in download mode (boot:0x6e), so the image never starts.
"$ESPTOOL" --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash 0x0 "$IMG"
