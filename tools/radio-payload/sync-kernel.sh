#!/usr/bin/env bash
# Put the radio work into the Buildroot kernel build directory and rebuild.
#
# 1. Copies every file that differs between the base branch and the radio branch
#    of src/linux (committed or not) into the kernel build directory.
# 2. Copies the payload object (build.sh) next to the driver as
#    esp32s31-radio-payload.o_shipped (untracked, gitignored).
# 3. Enables CONFIG_ESP32S31_RADIO, runs olddefconfig, rebuilds the kernel and
#    the images. Fails if xipImage was not rewritten.
#
# Usage: sync-kernel.sh [--no-build]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/linux"
BASE="${BASE:-esp32s31-zero/v6.18}"
BR="$ROOT/src/buildroot"
KBUILD="$(ls -d "$BR"/output/build/linux-[0-9a-f]*/ | head -1)"
KBUILD="${KBUILD%/}"
PAYLOAD="${PAYLOAD:-$ROOT/src/radio-payload/esp32s31-radio-payload.o}"
CROSS="$BR/output/host/bin/riscv64-esp-linux-musl-"

export ESP_ESPTOOL="$ROOT/.venv/bin/esptool"
export CMAKE_POLICY_VERSION_MINIMUM=3.5

cd "$SRC"
{ git diff --name-only "$BASE"; git ls-files --others --exclude-standard; } | sort -u |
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
if ! grep -q '^CONFIG_ESP32S31_RADIO=y' .config; then
	echo 'CONFIG_ESP32S31_RADIO=y' >> .config
fi
make ARCH=riscv CROSS_COMPILE="$CROSS" olddefconfig < /dev/null > /dev/null
grep -q '^CONFIG_ESP32S31_RADIO=y' .config || { echo "CONFIG_ESP32S31_RADIO did not stick" >&2; exit 1; }

IMG="$BR/output/images/xipImage"
before="$(stat -c %Y "$IMG" 2>/dev/null || echo 0)"
make -C "$BR" linux-rebuild < /dev/null > "$ROOT/src/radio-payload/linux-rebuild.log" 2>&1 ||
	{ tail -40 "$ROOT/src/radio-payload/linux-rebuild.log"; exit 1; }
make -C "$BR" < /dev/null > "$ROOT/src/radio-payload/images.log" 2>&1 ||
	{ tail -40 "$ROOT/src/radio-payload/images.log"; exit 1; }
after="$(stat -c %Y "$IMG")"
[ "$after" -gt "$before" ] || { echo "xipImage was not rebuilt" >&2; exit 1; }
ls -l "$IMG"
grep -E "s31r_|register_chipv7_phy" "$KBUILD/System.map" | head
