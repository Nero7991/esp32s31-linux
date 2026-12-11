#!/usr/bin/env bash
# Clone the two trees the article's build needs. Buildroot downloads the toolchain,
# kernel, U-Boot and OpenSBI itself during the build.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p src && cd src

[ -d esp-buildroot-external ] || git clone https://github.com/espressif/esp-buildroot-external.git \
    -b buildroot/v2025.02-esp32s31
[ -d buildroot ] || git clone --depth 1 https://gitlab.com/buildroot.org/buildroot.git -b 2025.02.19

echo "esp-buildroot-external: $(git -C esp-buildroot-external rev-parse HEAD)"
echo "buildroot:              $(git -C buildroot rev-parse HEAD)"
