#!/usr/bin/env bash
# Configure and build. Default is the article's hello-python image.
# Usage: build.sh [defconfig]
# Set BR_FRAGMENT=<file> to merge a Buildroot config fragment (see configs/) on top.
# After changing patches or the fragment, rebuild the affected packages first:
#   make -C src/buildroot linux-dirclean uboot-dirclean
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# The post-image step needs an esptool that knows esp32s31.
export ESP_ESPTOOL="${ESP_ESPTOOL:-$ROOT/.venv/bin/esptool}"
cd "$ROOT/src/buildroot"
DEFCONFIG="${1:-espressif_esp32s31_function_core_board_nor_hello_python_defconfig}"

[ -f .config ] || make BR2_EXTERNAL=../esp-buildroot-external "$DEFCONFIG"
if [ -n "${BR_FRAGMENT:-}" ]; then
    support/kconfig/merge_config.sh -m .config "$(cd "$ROOT" && realpath "$BR_FRAGMENT")"
    make olddefconfig
fi
make -j"$(nproc)"
ls -l output/images/s31_full_flash.bin
