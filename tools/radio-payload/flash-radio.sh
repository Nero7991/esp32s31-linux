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
# BR_OUT=out-radio-32m is the image for the whole 32 MB flash (root filesystem of up to
# 16 MiB at the same offset); it needs FLASH32=1, see below.
# BR_OUT=out-radio-32m-nonxip is the same image with the non-XIP kernel in the kernel
# slot (made by pack-nonxip-32m.sh from out-radio-nonxip and out-radio-32m).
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
# A root filesystem of more than 4 MiB ends beyond flash 0x1000000. The cache reads that
# only with the SPL that maps the whole 32 MB flash (U-Boot branch esp32s31-zero/flash-32mb,
# docs/boot/2026-12-13_flash-32mb.md); with the 16 MB SPL the kernel would read flash
# 0x000000 again there and the board would not boot. Say FLASH32=1 once that SPL is on the
# board. The 32 MB layout keeps every offset, so nothing else changes here.
ROOTFS_BYTES="$(stat -c %s "$IMG/rootfs.cramfs")"
if [ -z "${2:-}" ] && [ "$ROOTFS_BYTES" -gt $((0x400000)) ] && [ "${FLASH32:-0}" != 1 ]; then
	echo "rootfs.cramfs is $ROOTFS_BYTES bytes, more than the 4 MiB the 16 MB SPL maps;" >&2
	echo "set FLASH32=1 if the board has the SPL that maps the whole flash" >&2
	exit 1
fi
[ "$ROOTFS_BYTES" -le $((0x1000000)) ] || { echo "rootfs.cramfs does not fit the 16 MiB slot" >&2; exit 1; }
case "${2:-}" in
kernel-only)	args=("$(off "$KERNEL")" "$IMG/$KERNEL") ;;
dtb-only)	args=("$(off "$(basename "$DTB")")" "$DTB") ;;
"")		args=("$(off "$KERNEL")" "$IMG/$KERNEL" "$(off "$(basename "$DTB")")" "$DTB"
		      "$(off rootfs.cramfs)" "$IMG/rootfs.cramfs") ;;
*)		echo "usage: flash-radio.sh <port> [kernel-only|dtb-only]" >&2; exit 1 ;;
esac
echo "writing: ${args[*]}"
"$ESPTOOL" --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash "${args[@]}"
