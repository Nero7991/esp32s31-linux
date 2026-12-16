#!/usr/bin/env bash
# Write the radio image: device tree, kernel and root filesystem. The boot chain
# (SPL at 0x2000, OpenSBI and U-Boot at 0x100000) is only written with --bootchain.
#
# Usage: flash-radio.sh <port> [kernel-only|dtb-only] [--bootchain] [--dry-run]
#   --dry-run    print what would be written (offset, bytes, sha256, file) and stop;
#                the port is not opened
#   --bootchain  also write spl_app.bin and u-boot.itb of the same output. Off by
#                default: a board keeps its boot chain across kernel and root
#                filesystem updates, and a bad SPL or boot FIT leaves a board that
#                only the ROM loader can recover (BOOT button, then
#                src/known-good-bootchain/RESTORE.txt). Without it the two files are
#                listed as "not written".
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
# BR_OUT=out-radio-32m-pinned is the output of scripts/build-radio-32m.sh: the same
# layout, every slot built from pinned commits, with a manifest. It is refused
# without its SHA256SUMS (written last, after the checks of that script), and the
# files are compared with it before anything is written.
set -euo pipefail
USAGE="usage: flash-radio.sh <port> [kernel-only|dtb-only] [--bootchain] [--dry-run]"
PORT="${1:?$USAGE}"
shift
MODE= BOOTCHAIN=0 DRY=0
for a in "$@"; do
	case "$a" in
	kernel-only|dtb-only)	MODE="$a" ;;
	--bootchain)		BOOTCHAIN=1 ;;
	--dry-run)		DRY=1 ;;
	*)			echo "$USAGE" >&2; exit 1 ;;
	esac
done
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
if [ -z "$MODE" ] && [ "$ROOTFS_BYTES" -gt $((0x400000)) ] && [ "${FLASH32:-0}" != 1 ]; then
	echo "rootfs.cramfs is $ROOTFS_BYTES bytes, more than the 4 MiB the 16 MB SPL maps;" >&2
	echo "set FLASH32=1 if the board has the SPL that maps the whole flash" >&2
	exit 1
fi
[ "$ROOTFS_BYTES" -le $((0x1000000)) ] || { echo "rootfs.cramfs does not fit the 16 MiB slot" >&2; exit 1; }
case "$MODE" in
kernel-only)	args=("$(off "$KERNEL")" "$IMG/$KERNEL") ;;
dtb-only)	args=("$(off "$(basename "$DTB")")" "$DTB") ;;
"")		args=("$(off "$(basename "$DTB")")" "$DTB" "$(off "$KERNEL")" "$IMG/$KERNEL"
		      "$(off rootfs.cramfs)" "$IMG/rootfs.cramfs") ;;
esac
# The boot chain: listed by flash_args of every output, written only on request.
boot=()
for f in spl_app.bin u-boot.itb; do
	o="$(off "$f")"
	[ -n "$o" ] && [ -f "$IMG/$f" ] && boot+=("$o" "$IMG/$f")
done
if [ "$BOOTCHAIN" = 1 ]; then
	[ "${#boot[@]}" = 4 ] && [ "$(off spl_app.bin)" = 0x002000 ] && [ "$(off u-boot.itb)" = 0x100000 ] ||
		{ echo "--bootchain: $IMG has no spl_app.bin at 0x002000 and u-boot.itb at 0x100000" >&2; exit 1; }
	# The development outputs for the 32 MB layout build the 16 MB SPL; that SPL
	# with this root filesystem is a board that does not boot.
	if [ "$ROOTFS_BYTES" -gt $((0x400000)) ] && ! grep -q -a 'flash-4b:' "$IMG/spl_app.bin"; then
		echo "--bootchain: $IMG/spl_app.bin is not the SPL that maps the whole flash," >&2
		echo "and this root filesystem needs it" >&2
		exit 1
	fi
	args=("${boot[@]}" "${args[@]}")
fi
# An output of scripts/build-radio-32m.sh passed its checks only if the sums exist.
if [ -e "$IMG/../.s31-pinned" ] && [ ! -f "$IMG/SHA256SUMS" ]; then
	echo "$IMG has no SHA256SUMS: scripts/build-radio-32m.sh did not finish" >&2
	exit 1
fi
list() { # <heading> <offset file>...
	echo "$1"
	shift
	while [ $# -gt 0 ]; do
		printf '  %-9s %9d  %s  %s\n' "$1" "$(stat -c %s "$2")" "$(sha256sum "$2" | cut -d' ' -f1)" "${2#"$ROOT/"}"
		if [ -f "$IMG/SHA256SUMS" ]; then
			grep -q -x "$(sha256sum "$2" | cut -d' ' -f1)  $(basename "$2")" "$IMG/SHA256SUMS" ||
				{ echo "$(basename "$2") is not the file of $IMG/SHA256SUMS" >&2; exit 1; }
		fi
		shift 2
	done
}
list "writing:" "${args[@]}"
if [ "$BOOTCHAIN" != 1 ] && [ "${#boot[@]}" -gt 0 ]; then
	list "boot chain, NOT written (--bootchain would write it):" "${boot[@]}"
fi
[ "$DRY" = 0 ] || { echo "dry run: nothing written"; exit 0; }
# "keep": the files are written as they are, the SPL image's header included.
"$ESPTOOL" --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash \
	--flash-mode keep --flash-freq keep --flash-size keep "${args[@]}"
