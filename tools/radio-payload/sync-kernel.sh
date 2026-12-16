#!/usr/bin/env bash
# Put the radio work into the Buildroot kernel build directory and rebuild.
#
# 1. Copies every file that differs between the base branch and the radio branch
#    of src/linux (committed or not) into the kernel build directory.
# 2. Copies the payload object (build.sh) next to the driver as
#    esp32s31-radio-payload.o_shipped (untracked, gitignored).
# 3. Applies kernel.config, runs olddefconfig, rebuilds the kernel and
#    the images. Fails if the kernel image was not rewritten: xipImage, or
#    fit_kernel.itb when the output builds a non-XIP kernel
#    (BR2_LINUX_KERNEL_IMAGE_TARGET_NAME="Image", see
#    configs/radio-nonxip-usb-console.fragment).
#
# Usage: sync-kernel.sh [--no-build]
# Environment: BR_OUT=<name> uses the Buildroot output directory src/<name>
# (as scripts/build.sh does) instead of src/buildroot/output. The radio image
# has two: out-radio (XIP) and out-radio-nonxip.
#
# This is the development path: the kernel that results depends on the local
# checkout. The image the board runs is built from pinned commits by
# scripts/build-radio-32m.sh, which does not use src/linux.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/linux"
BASE="${BASE:-esp32s31-zero/v6.18}"
BR="$ROOT/src/buildroot"
BRO="$BR/output"
[ -n "${BR_OUT:-}" ] && BRO="$ROOT/src/$BR_OUT"
# The output of scripts/build-radio-32m.sh is built from pinned commits only: no local
# kernel tree goes into it.
[ ! -e "$BRO/.s31-pinned" ] || { echo "$BRO is the pinned build (scripts/build-radio-32m.sh): use a development output" >&2; exit 1; }
KBUILD="$(ls -d "$BRO"/build/linux-[0-9a-f]*/ | head -1)"
KBUILD="${KBUILD%/}"
PAYLOAD="${PAYLOAD:-$ROOT/src/radio-payload/esp32s31-radio-payload.o}"
CROSS="$BRO/host/bin/riscv64-esp-linux-musl-"

export ESP_ESPTOOL="$ROOT/.venv/bin/esptool"
export CMAKE_POLICY_VERSION_MINIMUM=3.5

cd "$SRC"
# The second diff covers a file whose working copy was put back to the base
# branch's content: it no longer differs from the base, but the build directory
# still holds the branch's version.
{ git diff --name-only "$BASE"; git diff --name-only "$BASE" HEAD;
  git ls-files --others --exclude-standard; } | sort -u |
while read -r f; do
	if [ -e "$f" ]; then
		mkdir -p "$KBUILD/$(dirname "$f")"
		cmp -s "$f" "$KBUILD/$f" || { cp "$f" "$KBUILD/$f"; echo "synced $f"; }
	fi
done

[ -e "$PAYLOAD" ] || { echo "missing payload, run build.sh first" >&2; exit 1; }
DST="$KBUILD/drivers/platform/espressif/esp32s31-radio-payload.o_shipped"
cmp -s "$PAYLOAD" "$DST" || { cp "$PAYLOAD" "$DST"; echo "synced payload"; }

[ "${1:-}" = "--no-build" ] && exit 0

cd "$KBUILD"
while read -r opt; do
	case "$opt" in ''|'#'*) continue ;; esac
	name="${opt%%=*}"
	# NAME=n is written the way .config spells it.
	case "$opt" in *=n) opt="# $name is not set" ;; esac
	if grep -q -x "$opt" .config; then
		continue
	fi
	sed -i -E "/^$name=|^# $name is not set/d" .config
	echo "$opt" >> .config
	echo "config: $opt"
done < "$HERE/kernel.config"
make ARCH=riscv CROSS_COMPILE="$CROSS" olddefconfig < /dev/null > /dev/null
while read -r opt; do
	case "$opt" in ''|'#'*) continue ;; esac
	name="${opt%%=*}"
	case "$opt" in
	*=n)	# off, or not offered at all
		! grep -q "^$name=" .config || { echo "$name is still on" >&2; exit 1; } ;;
	*)	grep -q -x "$opt" .config || { echo "$opt did not stick" >&2; exit 1; } ;;
	esac
done < "$HERE/kernel.config"

case "$(sed -n 's/^BR2_LINUX_KERNEL_IMAGE_TARGET_NAME="\(.*\)"$/\1/p' "$BRO/.config")" in
Image)	IMGNAME=fit_kernel.itb
	# A non-XIP kernel must not have picked XIP up from a stale .config.
	! grep -q '^CONFIG_XIP_KERNEL=y' .config || { echo "CONFIG_XIP_KERNEL is on in a non-XIP output" >&2; exit 1; } ;;
*)	IMGNAME=xipImage ;;
esac
IMG="$BRO/images/$IMGNAME"
before="$(stat -c %Y "$IMG" 2>/dev/null || echo 0)"
make -C "$BR" O="$BRO" linux-rebuild < /dev/null > "$ROOT/src/radio-payload/linux-rebuild.log" 2>&1 ||
	{ tail -40 "$ROOT/src/radio-payload/linux-rebuild.log"; exit 1; }
make -C "$BR" O="$BRO" < /dev/null > "$ROOT/src/radio-payload/images.log" 2>&1 ||
	{ tail -40 "$ROOT/src/radio-payload/images.log"; exit 1; }
after="$(stat -c %Y "$IMG")"
[ "$after" -gt "$before" ] || { echo "$IMGNAME was not rebuilt" >&2; exit 1; }
ls -l "$IMG"
ls -l "$BRO/images/s31_full_flash.bin" "$BRO/images/"*.dtb
grep -E " s31w_| s31k_init" "$KBUILD/System.map" | head
# The kernel text is mapped with megapages (XIP, and non-XIP since the megapage
# linear mapping). An atomic instruction just before a megapage boundary inside
# the text is not atomic on this chip
# (docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md, 2026-12-14): fail the build.
"$ROOT/scripts/atomic-edge-scan.py" --objdump "${CROSS}objdump" --page 0x400000 "$KBUILD/vmlinux"
