#!/bin/bash
# Buildroot post-image script of the non-XIP radio image
# (configs/radio-nonxip-usb-console.fragment).
#
# The BSP's own post-image.sh packs a non-XIP kernel only together with a JFFS2
# root filesystem in its 3 MiB kernel slot layout. This one keeps the standard
# layout of the XIP radio image (kernel slot 0x500000, 7 MiB; cramfs at
# 0xC00000) and puts a FIT image with the kernel and the device tree into the
# kernel slot. U-Boot's "norboot" finds the FIT there and copies the kernel to
# 0x50000000; with an xipImage in the same slot it boots that in place.
#
# $1 is the images directory; Buildroot exports HOST_DIR and BR2_CONFIG.
set -euo pipefail

IMAGES_DIR="$1"
: "${HOST_DIR:=$IMAGES_DIR/../host}"
CONFIG_FILE="${BR2_CONFIG:-$IMAGES_DIR/../.config}"
BSP_DIR="$HOST_DIR/share/esp-linux-bsp"
BSP_TOOLS="$BSP_DIR/tools"
BASE_LAYOUT="$BSP_DIR/configs/esp32s31-layout.cfg"
# ESP_LAYOUT_CFG: another layout that sources the BSP's (board/radio/layout-32m.cfg,
# set by post-image-32m.sh).
LAYOUT="${ESP_LAYOUT_CFG:-$BASE_LAYOUT}"
export HOST_DIR
export PATH="$HOST_DIR/bin:$PATH"
export ESP_LAYOUT_BASE="$BASE_LAYOUT"

config_string() {
	sed -n "s/^$1=\"\\(.*\\)\"\$/\\1/p" "$CONFIG_FILE"
}

DTS_NAMES="$(config_string BR2_LINUX_KERNEL_INTREE_DTS_NAME)"
DTB_NAME="$(basename "${DTS_NAMES%% *}").dtb"
DTB="$IMAGES_DIR/$DTB_NAME"
IMAGE="$IMAGES_DIR/Image"
FIT="$IMAGES_DIR/fit_kernel.itb"
ROOTFS="$IMAGES_DIR/rootfs.cramfs"
SPL="$IMAGES_DIR/spl_app.bin"

# Merge the overlay(s) into the device tree, as the BSP script does. The root
# filesystem flash window comes from an overlay.
overlays=()
for overlay in $(config_string BR2_LINUX_KERNEL_INTREE_DTSO_NAMES); do
	overlay="$IMAGES_DIR/$(basename "$overlay").dtbo"
	[ -f "$overlay" ] || { echo "Error: device tree overlay not found: $overlay" >&2; exit 1; }
	overlays+=("$overlay")
done
if [ "${#overlays[@]}" -gt 0 ]; then
	fdtoverlay -i "$DTB" -o "$DTB.merged" "${overlays[@]}"
	mv "$DTB.merged" "$DTB"
fi

# The forced kernel command line names mtd:rootfs; without the node the kernel
# panics at mount, with nothing on the USB console.
found=0
for node in $(fdtget -l "$DTB" /soc 2>/dev/null | grep '^flash@' || true); do
	[ "$(fdtget "$DTB" "/soc/$node" linux,mtd-name 2>/dev/null)" = rootfs ] && found=1
done
[ "$found" = 1 ] || { echo "Error: $DTB_NAME has no flash node named rootfs" >&2; exit 1; }

"$BSP_TOOLS/gen_spl_img.sh" "$IMAGES_DIR/u-boot-spl-dtb.bin" "$SPL" "$LAYOUT"

# No -m: the device tree is staged at 0x50F00000, valid with 16 and 32 MB, and
# U-Boot moves it below bootm_low + bootm_size (16 MB) anyway.
"$BSP_TOOLS/gen_fit_kernel.sh" -c "$LAYOUT" -k "$IMAGE" -d "$DTB" -O "$FIT"

# The kernel slot ends where the root filesystem starts.
# shellcheck disable=SC1090
slot=$( . "$LAYOUT"; echo $((NOR_ROOTFS_OFFSET - NOR_KERNEL_OFFSET)) )
size=$(stat -c %s "$FIT")
[ "$size" -le "$slot" ] || { echo "Error: fit_kernel.itb ($size bytes) does not fit the kernel slot ($slot bytes)" >&2; exit 1; }
echo "fit_kernel.itb: $size of $slot bytes of the kernel slot"

for input in "$SPL" "$IMAGES_DIR/u-boot.itb" "$DTB" "$FIT" "$ROOTFS"; do
	[ -f "$input" ] || { echo "Error: required image not found: $input" >&2; exit 1; }
done

"$BSP_TOOLS/gen_nor_image.sh" \
	-c "$LAYOUT" \
	-O "$IMAGES_DIR/s31_full_flash.bin" \
	-s "$SPL" \
	-b "$IMAGES_DIR/u-boot.itb" \
	-d "$DTB" \
	-k "$FIT" \
	-r "$ROOTFS"
