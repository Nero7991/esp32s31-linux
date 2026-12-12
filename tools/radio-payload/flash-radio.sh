#!/usr/bin/env bash
# Write the radio bring-up image: device tree, XIP kernel and root filesystem
# only. The SPL and U-Boot already on the board stay as they are (same source
# commits; rewriting them would add risk for nothing).
#
# Usage: flash-radio.sh <port> [kernel-only]
# Environment: BR_OUT=<name> takes the images from src/<name>/images
# (default out-radio).
set -euo pipefail
PORT="${1:?usage: flash-radio.sh <port> [kernel-only]}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
IMG="$ROOT/src/${BR_OUT:-out-radio}/images"
ESPTOOL="${ESP_ESPTOOL:-$ROOT/.venv/bin/esptool}"

# Offsets from the image's own flash_args.
off() { awk -v f="$1" '$2 == f {print $1}' "$IMG/flash_args"; }
# The device tree is the *.dtb that flash_args names (U-Boot reads it from a
# fixed flash address, whatever the file is called); older ones may lie around.
DTB="$IMG/$(awk '$2 ~ /^esp32s31-.*\.dtb$/ {print $2}' "$IMG/flash_args")"
[ -f "$DTB" ] || { echo "no device tree in $IMG/flash_args" >&2; exit 1; }
args=("$(off xipImage)" "$IMG/xipImage")
if [ "${2:-}" != "kernel-only" ]; then
	args+=("$(off "$(basename "$DTB")")" "$DTB" "$(off rootfs.cramfs)" "$IMG/rootfs.cramfs")
fi
echo "writing: ${args[*]}"
"$ESPTOOL" --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash "${args[@]}"
