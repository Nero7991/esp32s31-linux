#!/usr/bin/env bash
# Build every image the ESP32-S31-Zero runs, from pinned commits, into one output:
# SPL (0x2000), boot FIT with OpenSBI and U-Boot (0x100000), device tree (0x300000),
# non-XIP kernel FIT with the radio payload (0x500000), root filesystem (0xC00000).
#
#   scripts/fetch.sh               # once: Buildroot and the external tree, pinned
#   scripts/build-radio-32m.sh     # everything, ends with the manifest
#
# Prerequisites, sequence and what is not reproducible:
# docs/build/2026-12-15_reproducible-radio-image.md.
#
# Steps (all of them without an argument; each can be named to run alone):
#   toolchain  Buildroot configuration from configs/radio-32m-nonxip.fragment, the
#              toolchain, and the kernel source of the pinned commit unpacked
#   payload    tools/radio-payload/prepare-idf.sh (ESP-IDF at its pinned commits, the
#              two reference apps) and tools/radio-payload/build.sh; the object goes
#              into the kernel build directory as esp32s31-radio-payload.o_shipped
#   images     the full Buildroot build: U-Boot with the 32 MB SPL, OpenSBI with the
#              flash functions, kernel, root filesystem, packaging
#   manifest   checks (kernel options, no atomic instruction before a megapage
#              boundary, the pinned commits were built) and images/MANIFEST.txt,
#              images/SHA256SUMS
#
# The kernel source is the pinned commit that Buildroot downloads, never the local
# src/linux checkout: a build must not depend on what happens to be checked out or
# uncommitted there, and a clean checkout has no src/linux at all. For work on the
# kernel use the development outputs and tools/radio-payload/sync-kernel.sh (which
# refuses to touch this output), push, then move the pin in the fragment.
#
# Environment:
#   BR_OUT             output directory under src/ (default out-radio-32m-pinned)
#   SOURCE_DATE_EPOCH  the build time written into U-Boot, the FIT images and the
#                      kernel (default: the commit time of this repository's HEAD)
#   IDF_PATH_S31       ESP-IDF tree (default ~/esp/s31-master)
#   S31_FRAGMENT       fragment files, applied in order (default
#                      configs/radio-32m-nonxip.fragment). A line "# make: VAR=value"
#                      in one of them is passed on every make command line, for what
#                      a fragment cannot set (configs/radio-32m-isa.fragment)
#   S31_UNPINNED=1     go on when Buildroot or the external tree are not at the
#                      pinned commits (the manifest says so)
# The root filesystem takes the stored Wi-Fi network and the SSH keys from out/ and
# ~/.ssh (board/radio/post-build.sh): the images stay under src/, never commit them.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export BR_OUT="${BR_OUT:-out-radio-32m-pinned}"
OUT="$ROOT/src/$BR_OUT"
IMG="$OUT/images"
FRAGMENT="${S31_FRAGMENT:-configs/radio-32m-nonxip.fragment}"
DEFCONFIG=espressif_esp32s31_function_core_board_1_xip_nor_defconfig
# Not settable from a fragment: the trees the fragment is applied to, and the BSP
# tools, which the external tree takes from a branch.
PIN_BUILDROOT=9bdc6fa4d46f96675e8264075de1162ad3f62739
PIN_EXTERNAL=a87fc32d29d383450fc92bce4357d45a258c183a
PIN_BSP=0b3cbe2324bee043c5dcf4b5d76f8a22357101fa
BSP_ARG="ESP_LINUX_BSP_VERSION=$PIN_BSP"

[ "$(id -u)" != 0 ] || { echo "do not build as root" >&2; exit 1; }
case "$ROOT" in *" "*) echo "the path must not contain spaces" >&2; exit 1 ;; esac

FRAGFILES=()
for f in $FRAGMENT; do FRAGFILES+=("$ROOT/$f"); done
# The last fragment that sets an option wins, as in merge_config.sh.
pin() { sed -n "s/^$1=\"\\(.*\\)\"\$/\\1/p" "${FRAGFILES[@]}" | tail -1; }
MAKEVARS=()
while read -r v; do [ -n "$v" ] && MAKEVARS+=("$v"); done < <(sed -n 's/^# make: //p' "${FRAGFILES[@]}")
PIN_LINUX="$(pin BR2_LINUX_KERNEL_CUSTOM_REPO_VERSION)"
PIN_UBOOT="$(pin BR2_TARGET_UBOOT_CUSTOM_REPO_VERSION)"
PIN_OPENSBI="$(pin BR2_TARGET_OPENSBI_CUSTOM_REPO_VERSION)"
for h in "$PIN_LINUX" "$PIN_UBOOT" "$PIN_OPENSBI"; do
	[[ "$h" =~ ^[0-9a-f]{40}$ ]] || { echo "$FRAGMENT: a source is not pinned by a full commit hash" >&2; exit 1; }
done
KBUILD="$OUT/build/linux-$PIN_LINUX"
CROSS="$OUT/host/bin/riscv64-esp-linux-musl-"
PAYLOAD="$OUT/radio-payload/esp32s31-radio-payload.o"
SHIPPED="$KBUILD/drivers/platform/espressif/esp32s31-radio-payload.o_shipped"

export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --format=%ct)}"

UNPINNED=
check_tree() { # <directory> <commit> <name>
	local have
	have="$(git -C "$ROOT/src/$1" rev-parse HEAD 2>/dev/null || echo missing)"
	[ "$have" = "$2" ] && [ -z "$(git -C "$ROOT/src/$1" status --porcelain --untracked-files=no)" ] && return 0
	echo "src/$1 is at $have (or modified), pinned is $2" >&2
	[ "${S31_UNPINNED:-0}" = 1 ] || { echo "run scripts/fetch.sh, or S31_UNPINNED=1 to go on" >&2; exit 1; }
	UNPINNED="$UNPINNED $3=$have"
}
check_tree buildroot "$PIN_BUILDROOT" buildroot
check_tree esp-buildroot-external "$PIN_EXTERNAL" esp-buildroot-external

br() { BR_FRAGMENT="$FRAGMENT" "$ROOT/scripts/build.sh" "$DEFCONFIG" "$BSP_ARG" ${MAKEVARS[@]+"${MAKEVARS[@]}"} "$@"; }

step_toolchain() {
	mkdir -p "$OUT"
	# tools/radio-payload/sync-kernel.sh copies a local kernel tree into an
	# output; it refuses one that has this file.
	echo "built by scripts/build-radio-32m.sh from pinned commits" > "$OUT/.s31-pinned"
	br toolchain linux-extract
	[ -d "$KBUILD/drivers/platform/espressif" ] || { echo "no kernel source in $KBUILD" >&2; exit 1; }
}

step_payload() {
	[ -x "${CROSS}ld" ] && [ -d "$KBUILD" ] || { echo "run the toolchain step first" >&2; exit 1; }
	"$ROOT/tools/radio-payload/prepare-idf.sh" "$OUT/idf-apps"
	mkdir -p "$OUT/radio-payload"
	CROSS="$CROSS" LIBS= CAL_INJECT= BT=1 BT_LP_DEBUG=0 \
		IDF_BUILD="$OUT/idf-apps/radio-ref/build" IDF_BUILD_BT="$OUT/idf-apps/bt-hci-ref/build" \
		"$ROOT/tools/radio-payload/build.sh" "$PAYLOAD" > "$OUT/radio-payload/build.log" 2>&1 ||
		{ tail -30 "$OUT/radio-payload/build.log" >&2; exit 1; }
	if ! cmp -s "$PAYLOAD" "$SHIPPED"; then
		cp "$PAYLOAD" "$SHIPPED"
		# A kernel that was built with another payload is built again.
		rm -f "$KBUILD/.stamp_built" "$KBUILD/.stamp_target_installed" \
			"$KBUILD/.stamp_images_installed" "$KBUILD/.stamp_staging_installed"
		echo "payload: new object in the kernel build directory"
	fi
	sha256sum "$PAYLOAD" | sed "s|$OUT/||"
}

step_images() {
	[ -f "$SHIPPED" ] || { echo "run the payload step first" >&2; exit 1; }
	br all
}

step_manifest() {
	local f opt name bad=0
	for f in spl_app.bin u-boot.itb esp32s31-zero.dtb fit_kernel.itb rootfs.cramfs flash_args Image; do
		[ -f "$IMG/$f" ] || { echo "missing $IMG/$f: run the images step" >&2; exit 1; }
	done
	# What was built is what is pinned: Buildroot names a build directory after the
	# version, and a bare "make" in this output would take the BSP tools from a branch.
	for f in "linux-$PIN_LINUX" "uboot-$PIN_UBOOT" "opensbi-$PIN_OPENSBI" "host-esp-linux-bsp-$PIN_BSP"; do
		[ -f "$OUT/build/$f/.stamp_built" ] || [ -f "$OUT/build/$f/.stamp_host_installed" ] ||
			{ echo "not built: $f" >&2; bad=1; }
	done
	[ "$(ls -d "$OUT"/build/linux-[0-9a-f]* "$OUT"/build/uboot-[0-9a-f]* "$OUT"/build/opensbi-[0-9a-f]* \
		"$OUT"/build/host-esp-linux-bsp-* | wc -l)" = 4 ] ||
		{ echo "$OUT/build holds more than one version of a pinned package" >&2; bad=1; }
	cmp -s "$PAYLOAD" "$SHIPPED" || { echo "the kernel was not built with $PAYLOAD" >&2; bad=1; }
	[ "$SHIPPED" -ot "$KBUILD/vmlinux" ] || { echo "the payload is newer than vmlinux" >&2; bad=1; }
	# The kernel configuration holds every option of tools/radio-payload/kernel.config
	# and of the other kernel fragments of this repository that the configuration names.
	local kfrags
	kfrags="$(sed -n 's/^BR2_LINUX_KERNEL_CONFIG_FRAGMENT_FILES="\(.*\)"$/\1/p' "$OUT/.config" |
		tr ' ' '\n' | sed -n 's|^$(TOPDIR)/../../|'"$ROOT"'/|p')"
	echo "$kfrags" | grep -qx "$ROOT/tools/radio-payload/kernel.config" ||
		{ echo "kernel: tools/radio-payload/kernel.config is not a fragment" >&2; bad=1; }
	cat $kfrags | { rc=0; while read -r opt; do
		case "$opt" in ''|'#'*) continue ;; esac
		name="${opt%%=*}"
		case "$opt" in
		*=n)	! grep -q "^$name=" "$KBUILD/.config" || { echo "kernel: $name is on" >&2; rc=1; } ;;
		*)	grep -q -x "$opt" "$KBUILD/.config" || { echo "kernel: $opt did not stick" >&2; rc=1; } ;;
		esac
	done; exit $rc; } || bad=1
	! grep -q '^CONFIG_XIP_KERNEL=y' "$KBUILD/.config" || { echo "kernel: XIP is on" >&2; bad=1; }
	cmp -s "$KBUILD/arch/riscv/boot/Image" "$IMG/Image" || { echo "images/Image is not the kernel in the build directory" >&2; bad=1; }
	[ "$bad" = 0 ] || exit 1
	# The kernel text is mapped with megapages. An atomic instruction just before a
	# megapage boundary inside the text is not atomic on this chip
	# (docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md, 2026-12-14): no manifest,
	# and flash-radio.sh does not write an output of this script without one.
	rm -f "$IMG/MANIFEST.txt" "$IMG/SHA256SUMS"
	"$ROOT/scripts/atomic-edge-scan.py" --objdump "${CROSS}objdump" --page 0x400000 "$KBUILD/vmlinux"

	cp "$KBUILD/System.map" "$IMG/System.map"
	cp "$KBUILD/.config" "$IMG/kernel.config"
	local dirty=
	[ -z "$(git -C "$ROOT" status --porcelain)" ] || dirty=" plus uncommitted changes"
	{
		echo "ESP32-S31-Zero radio image: 32 MB flash layout, non-XIP kernel"
		echo "scripts/build-radio-32m.sh, output src/$BR_OUT/images"
		echo
		printf '%-10s %9s  %-64s  %s\n' offset bytes sha256 file
		while read -r off f; do
			case "$off" in 0x*) ;; *) continue ;; esac
			printf '%-10s %9d  %s  %s\n' "$off" "$(stat -c %s "$IMG/$f")" \
				"$(sha256sum "$IMG/$f" | cut -d' ' -f1)" "$f"
		done < "$IMG/flash_args"
		for f in Image s31_full_flash.bin; do
			printf '%-10s %9d  %s  %s\n' - "$(stat -c %s "$IMG/$f")" \
				"$(sha256sum "$IMG/$f" | cut -d' ' -f1)" "$f"
		done
		printf '%-10s %9d  %s  %s\n' - "$(stat -c %s "$PAYLOAD")" \
			"$(sha256sum "$PAYLOAD" | cut -d' ' -f1)" "../radio-payload/$(basename "$PAYLOAD")"
		echo
		echo "kernel: $(strings "$IMG/Image" | grep -m1 '^Linux version' | sed 's/.*) #/#/')"
		echo "SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH ($(date -u -d "@$SOURCE_DATE_EPOCH" '+%Y-%m-%d %H:%M:%S UTC'))"
		echo
		echo "sources:"
		echo "  esp32s31-linux (this repository)  $(git -C "$ROOT" rev-parse HEAD)$dirty"
		echo "  $(sed -n 's/^BR2_LINUX_KERNEL_CUSTOM_REPO_URL="\(.*\)"$/\1/p' "$OUT/.config")  $PIN_LINUX"
		echo "  $(sed -n 's/^BR2_TARGET_UBOOT_CUSTOM_REPO_URL="\(.*\)"$/\1/p' "$OUT/.config")  $PIN_UBOOT"
		echo "  $(sed -n 's/^BR2_TARGET_OPENSBI_CUSTOM_REPO_URL="\(.*\)"$/\1/p' "$OUT/.config")  $PIN_OPENSBI"
		echo "  https://github.com/espressif/buildroot.git  $(git -C "$ROOT/src/buildroot" rev-parse HEAD)"
		echo "  https://github.com/espressif/esp-buildroot-external.git  $(git -C "$ROOT/src/esp-buildroot-external" rev-parse HEAD)"
		echo "  https://github.com/espressif/esp-linux-bsp.git  $PIN_BSP"
		echo "fragments: $FRAGMENT"
		[ ${#MAKEVARS[@]} = 0 ] || echo "make variables: ${MAKEVARS[*]}"
		echo "  toolchain  $(sed -n 's/^BR2_TOOLCHAIN_EXTERNAL_URL="\(.*\)"$/\1/p' "$OUT/.config" | sed 's/\$(HOSTARCH)/'"$(uname -m)"'/')"
		while read -r name want path; do
			case "$name" in ''|'#'*) continue ;; esac
			echo "  $name  $(git -C "${IDF_PATH_S31:-$HOME/esp/s31-master}/$path" rev-parse HEAD)"
		done < "$ROOT/tools/radio-payload/idf-pins.txt"
		[ -z "$UNPINNED" ] || echo "  NOT PINNED:$UNPINNED"
		echo
		echo "Not from a pinned source: the Wi-Fi settings, the SSH host key and the login"
		echo "keys in rootfs.cramfs (out/ and ~/.ssh of the build machine)."
	} > "$IMG/MANIFEST.txt"
	( cd "$IMG" && sha256sum spl_app.bin u-boot.itb esp32s31-zero.dtb fit_kernel.itb rootfs.cramfs > SHA256SUMS )
	cat "$IMG/MANIFEST.txt"
}

[ $# -gt 0 ] || set -- toolchain payload images manifest
for step in "$@"; do
	case "$step" in
	toolchain|payload|images|manifest) echo "== build-radio-32m: $step"; "step_$step" ;;
	*) echo "usage: build-radio-32m.sh [toolchain] [payload] [images] [manifest]" >&2; exit 1 ;;
	esac
done
