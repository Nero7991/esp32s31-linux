#!/usr/bin/env bash
# Write the radio bring-up image: device tree, kernel and root filesystem
# only. The SPL and U-Boot already on the board stay as they are (same source
# commits; rewriting them would add risk for nothing).
#
# Usage: flash-radio.sh <port> [kernel-only|dtb-only]
# Environment: BR_OUT=<name> takes the images from src/<name>/images
# (default out-radio: the XIP kernel, xipImage; out-radio-nonxip: the non-XIP
# kernel, fit_kernel.itb). The kernel file is the one the output's flash_args
# lists for the kernel slot. U-Boot boots whichever kind it finds there, so
# "BR_OUT=out-radio flash-radio.sh <port> kernel-only" and
# "BR_OUT=out-radio-nonxip flash-radio.sh <port> kernel-only" switch between
# the two variants (same device tree and root filesystem contents).
set -euo pipefail
PORT="${1:?usage: flash-radio.sh <port> [kernel-only|dtb-only]}"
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
KERNEL="$(awk '$2 == "xipImage" || $2 == "fit_kernel.itb" {print $2}' "$IMG/flash_args")"
[ -f "$IMG/$KERNEL" ] || { echo "no kernel image in $IMG/flash_args" >&2; exit 1; }
[ "$(off "$KERNEL")" = 0x500000 ] && [ "$(off "$(basename "$DTB")")" = 0x300000 ] &&
	[ "$(off rootfs.cramfs)" = 0xC00000 ] || { echo "unexpected flash layout in $IMG/flash_args" >&2; exit 1; }
case "${2:-}" in
kernel-only)	args=("$(off "$KERNEL")" "$IMG/$KERNEL") ;;
dtb-only)	args=("$(off "$(basename "$DTB")")" "$DTB") ;;
"")		args=("$(off "$KERNEL")" "$IMG/$KERNEL" "$(off "$(basename "$DTB")")" "$DTB"
		      "$(off rootfs.cramfs)" "$IMG/rootfs.cramfs") ;;
*)		echo "usage: flash-radio.sh <port> [kernel-only|dtb-only]" >&2; exit 1 ;;
esac
echo "writing: ${args[*]}"
"$ESPTOOL" --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash "${args[@]}"
