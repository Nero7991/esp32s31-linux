#!/usr/bin/env bash
# Clone the two trees the build needs. Buildroot downloads the toolchain, kernel,
# U-Boot and OpenSBI itself during the build.
# The article uses upstream Buildroot 2025.02.19, but the external tree's README
# (commit 4e47793) says to use Espressif's fork, which carries extra patches.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p src && cd src

[ -d esp-buildroot-external ] || git clone https://github.com/espressif/esp-buildroot-external.git \
    -b buildroot/v2025.02-esp32s31
[ -d buildroot ] || git clone --depth 1 https://github.com/espressif/buildroot.git \
    -b integration/v2025.02

echo "esp-buildroot-external: $(git -C esp-buildroot-external rev-parse HEAD)"
echo "buildroot:              $(git -C buildroot rev-parse HEAD)"
