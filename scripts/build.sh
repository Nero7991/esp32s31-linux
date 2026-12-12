#!/usr/bin/env bash
# Configure and build. Default is the article's hello-python image.
# Usage: build.sh [defconfig [make target...]]
# Set BR_FRAGMENT=<file> to merge a Buildroot config fragment (see configs/) on top.
# Several files, separated by spaces, are merged in the order given (a later one
# overrides an earlier one), for example the XIP radio fragment followed by the
# non-XIP differences.
# Make targets after the defconfig replace the default full build, for example
# "linux-extract" to unpack the kernel before tools/radio-payload/sync-kernel.sh
# copies the radio branch into it.
# Set BR_OUT=<name> to build in src/<name> instead of src/buildroot/output, so several
# configurations can coexist.
# After changing patches or the fragment, rebuild the affected packages first:
#   make -C src/buildroot linux-dirclean uboot-dirclean
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# The post-image step needs an esptool that knows esp32s31.
export ESP_ESPTOOL="${ESP_ESPTOOL:-$ROOT/.venv/bin/esptool}"
# Host CMake 4 refuses packages that declare cmake_minimum_required < 3.5 (host-lzo, pulled
# in by JFFS2). This is CMake's documented override.
export CMAKE_POLICY_VERSION_MINIMUM="${CMAKE_POLICY_VERSION_MINIMUM:-3.5}"
cd "$ROOT/src/buildroot"
DEFCONFIG="${1:-espressif_esp32s31_function_core_board_nor_hello_python_defconfig}"

OUT="$ROOT/src/buildroot/output"
CFG=.config
OARG=()
if [ -n "${BR_OUT:-}" ]; then
    OUT="$ROOT/src/$BR_OUT"
    CFG="$OUT/.config"
    OARG=("O=$OUT")
fi
[ -f "$CFG" ] || make "${OARG[@]}" BR2_EXTERNAL="$ROOT/src/esp-buildroot-external" "$DEFCONFIG"
if [ -n "${BR_FRAGMENT:-}" ]; then
    FRAGS=()
    for f in $BR_FRAGMENT; do FRAGS+=("$(cd "$ROOT" && realpath "$f")"); done
    support/kconfig/merge_config.sh -m -O "$(dirname "$CFG")" "$CFG" "${FRAGS[@]}"
    make "${OARG[@]}" olddefconfig
fi
if [ $# -gt 1 ]; then
    shift
    make "${OARG[@]}" -j"$(nproc)" "$@" < /dev/null
    exit 0
fi
make "${OARG[@]}" -j"$(nproc)" < /dev/null
ls -l "$OUT/images/s31_full_flash.bin"
