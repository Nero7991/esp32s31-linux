#!/usr/bin/env bash
# Configure and build. Default is the article's hello-python image.
# Usage: build.sh [defconfig]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# The post-image step needs an esptool that knows esp32s31.
export ESP_ESPTOOL="${ESP_ESPTOOL:-$ROOT/.venv/bin/esptool}"
cd "$ROOT/src/buildroot"
DEFCONFIG="${1:-espressif_esp32s31_function_core_board_nor_hello_python_defconfig}"

[ -f .config ] || make BR2_EXTERNAL=../esp-buildroot-external "$DEFCONFIG"
make -j"$(nproc)"
ls -l output/images/s31_full_flash.bin
