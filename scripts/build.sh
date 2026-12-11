#!/usr/bin/env bash
# Configure and build. Default is the article's hello-python image.
# Usage: build.sh [defconfig]
set -euo pipefail
cd "$(dirname "$0")/../src/buildroot"
DEFCONFIG="${1:-espressif_esp32s31_function_core_board_nor_hello_python_defconfig}"

[ -f .config ] || make BR2_EXTERNAL=../esp-buildroot-external "$DEFCONFIG"
make
ls -l output/images/s31_full_flash.bin
