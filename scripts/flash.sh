#!/usr/bin/env bash
# Write the full image at 0x0. Needs an esptool release that knows --chip esp32s31.
# Usage: flash.sh <port> [image]
set -euo pipefail
PORT="${1:?usage: flash.sh <port> [image]}"
IMG="${2:-$(dirname "$0")/../src/buildroot/output/images/s31_full_flash.bin}"
ESPTOOL="${ESP_ESPTOOL:-esptool}"

"$ESPTOOL" --chip esp32s31 -p "$PORT" -b 921600 write-flash 0x0 "$IMG"
