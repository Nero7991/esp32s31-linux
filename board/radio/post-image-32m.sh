#!/bin/bash
# Buildroot post-image script of the radio image for a 32 MB flash
# (configs/radio-flash32m.fragment, configs/radio-32m-nonxip.fragment).
#
# Runs the packager with the layout board/radio/layout-32m.cfg: the BSP's
# post-image.sh for an XIP kernel, board/radio/post-image-nonxip.sh for a
# non-XIP one (kernel target "Image": a FIT in the kernel slot, cramfs root).
# Then checks what the BSP tools do not: that kernel and root filesystem fit
# their slots, that the image ends inside the flash, and that the device tree's
# rootfs window is as large as the root filesystem image.
#
# $1 is the images directory; Buildroot exports HOST_DIR, BR2_CONFIG and
# BR2_EXTERNAL_ESP_LINUX_BSP_PATH.
set -euo pipefail

IMAGES_DIR="$1"
HERE="$(cd "$(dirname "$0")" && pwd)"
: "${HOST_DIR:=$IMAGES_DIR/../host}"
: "${BR2_EXTERNAL_ESP_LINUX_BSP_PATH:?not set (run from Buildroot)}"

export ESP_LAYOUT_CFG="$HERE/layout-32m.cfg"
case "$(sed -n 's/^BR2_LINUX_KERNEL_IMAGE_TARGET_NAME="\(.*\)"$/\1/p' "${BR2_CONFIG:-$IMAGES_DIR/../.config}")" in
Image)	"$HERE/post-image-nonxip.sh" "$@" ;;
*)	"$BR2_EXTERNAL_ESP_LINUX_BSP_PATH/board/espressif/esp32s31/post-image.sh" "$@" ;;
esac

export ESP_LAYOUT_BASE="$HOST_DIR/share/esp-linux-bsp/configs/esp32s31-layout.cfg"
# shellcheck disable=SC1090
source "$ESP_LAYOUT_CFG"

fail() { echo "post-image-32m: $*" >&2; exit 1; }
size() { stat -c %s "$1"; }

KERNEL="$IMAGES_DIR/$(awk -v o="$NOR_KERNEL_OFFSET" '$1 == o {print $2}' "$IMAGES_DIR/flash_args")"
ROOTFS="$IMAGES_DIR/rootfs.cramfs"
[ "$(size "$KERNEL")" -le $((SLOT_KERNEL_SIZE)) ] ||
	fail "kernel $(size "$KERNEL") bytes does not fit the $((SLOT_KERNEL_SIZE)) byte slot"
[ "$(size "$ROOTFS")" -le $((SLOT_ROOTFS_SIZE)) ] ||
	fail "root filesystem $(size "$ROOTFS") bytes does not fit the $((SLOT_ROOTFS_SIZE)) byte slot"
[ $((NOR_ROOTFS_OFFSET + SLOT_ROOTFS_SIZE)) -le $((NOR_FLASH_SIZE)) ] ||
	fail "root filesystem slot ends beyond the flash"
[ "$(size "$IMAGES_DIR/s31_full_flash.bin")" -le $((NOR_FLASH_SIZE)) ] ||
	fail "s31_full_flash.bin is larger than the flash"

# Device tree: the mtd-rom node named rootfs must start where the SPL maps the
# slot (flash 0x100000 is at 0x40000000) and cover the image.
DTB="$IMAGES_DIR/$(awk -v o="$NOR_DTB_OFFSET" '$1 == o {print $2}' "$IMAGES_DIR/flash_args")"
want=$((0x40000000 + NOR_ROOTFS_OFFSET - 0x100000))
found=
for node in $("$HOST_DIR/bin/fdtget" -l "$DTB" /soc | grep '^flash@'); do
	[ "$("$HOST_DIR/bin/fdtget" "$DTB" "/soc/$node" linux,mtd-name 2>/dev/null)" = rootfs ] || continue
	read -r base len < <("$HOST_DIR/bin/fdtget" -t u "$DTB" "/soc/$node" reg)
	[ "$base" -eq "$want" ] || fail "rootfs window starts at $base, the slot is mapped at $want"
	[ "$len" -ge "$(size "$ROOTFS")" ] || fail "rootfs window ($len bytes) is smaller than the image"
	[ "$len" -le $((SLOT_ROOTFS_SIZE)) ] || fail "rootfs window ($len bytes) is larger than the slot"
	found=1
done
[ -n "$found" ] || fail "no rootfs flash node in $(basename "$DTB")"
printf 'post-image-32m: kernel %d of %d bytes, root filesystem %d of %d bytes, image %d bytes\n' \
	"$(size "$KERNEL")" $((SLOT_KERNEL_SIZE)) "$(size "$ROOTFS")" $((SLOT_ROOTFS_SIZE)) \
	"$(size "$IMAGES_DIR/s31_full_flash.bin")"
