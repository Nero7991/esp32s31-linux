#!/usr/bin/env bash
# Pack the non-XIP radio kernel for the 32 MB flash layout from two development
# outputs. scripts/build-radio-32m.sh builds the same image in one output from pinned
# commits; this stays for trying a kernel from the local src/linux.
#
# The non-XIP and the XIP radio image differ only in the kernel slot (0x500000):
# a FIT image (kernel Image plus device tree) that U-Boot copies to PSRAM instead
# of an xipImage. This takes the Image of the non-XIP output (src/out-radio-nonxip,
# built by sync-kernel.sh with BR_OUT=out-radio-nonxip) and the device tree and root
# filesystem of the 32 MB layout output (src/out-radio-32m, same kernel branch) and
# writes an images directory that flash-radio.sh understands:
#
#   tools/radio-payload/pack-nonxip-32m.sh
#   FLASH32=1 BR_OUT=out-radio-32m-nonxip tools/radio-payload/flash-radio.sh <port> kernel-only
#
# (All three slots without "kernel-only"; device tree and root filesystem are the
# files of src/out-radio-32m.) Back to XIP:
#   FLASH32=1 BR_OUT=out-radio-32m tools/radio-payload/flash-radio.sh <port> kernel-only
#
# Fails if the kernel has an atomic instruction just before a megapage boundary
# (scripts/atomic-edge-scan.py; docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
NX="$ROOT/src/${NONXIP_OUT:-out-radio-nonxip}"
L32="$ROOT/src/${LAYOUT_OUT:-out-radio-32m}"
OUT="$ROOT/src/${PACK_OUT:-out-radio-32m-nonxip}/images"
KBUILD="$(ls -d "$NX"/build/linux-[0-9a-f]*/ | head -1)"; KBUILD="${KBUILD%/}"
BSP="$NX/host/share/esp-linux-bsp"
IMAGE="$KBUILD/arch/riscv/boot/Image"
DTB="$L32/images/esp32s31-zero.dtb"
ROOTFS="$L32/images/rootfs.cramfs"
for f in "$IMAGE" "$KBUILD/vmlinux" "$DTB" "$ROOTFS"; do
	[ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done
grep -q '^# CONFIG_XIP_KERNEL is not set' "$KBUILD/.config" ||
	{ echo "$KBUILD is not a non-XIP kernel build" >&2; exit 1; }
[ "$IMAGE" -nt "$KBUILD/vmlinux" ] || [ ! "$KBUILD/vmlinux" -nt "$IMAGE" ] ||
	{ echo "Image is older than vmlinux: build the kernel first" >&2; exit 1; }
"$ROOT/scripts/atomic-edge-scan.py" --objdump "$NX/host/bin/riscv64-esp-linux-musl-objdump" \
	--page 0x400000 "$KBUILD/vmlinux"
mkdir -p "$OUT"
cp "$IMAGE" "$OUT/Image"
cp "$KBUILD/System.map" "$OUT/System.map"
cp "$DTB" "$OUT/esp32s31-zero.dtb"
cp "$ROOTFS" "$OUT/rootfs.cramfs"
PATH="$NX/host/bin:$PATH" "$BSP/tools/gen_fit_kernel.sh" -c "$BSP/configs/esp32s31-layout.cfg" \
	-k "$OUT/Image" -d "$OUT/esp32s31-zero.dtb" -O "$OUT/fit_kernel.itb" > /dev/null
size=$(stat -c %s "$OUT/fit_kernel.itb")
[ "$size" -le $((0x700000)) ] || { echo "fit_kernel.itb ($size bytes) does not fit the 7 MiB kernel slot" >&2; exit 1; }
cat > "$OUT/flash_args" <<ARGS
--flash-mode dio --flash-freq 80m --flash-size 32MB
0x300000 esp32s31-zero.dtb
0x500000 fit_kernel.itb
0xC00000 rootfs.cramfs
ARGS
echo "fit_kernel.itb: $size of $((0x700000)) bytes of the kernel slot"
strings "$OUT/Image" | grep "Linux version" | head -1 | sed 's/.*) #/kernel build #/' || true
ls -l "$OUT"
