#!/bin/sh
# Buildroot post-build script of the radio image: compiles the small C test
# tools of this repository into the target tree. $1 is the target directory;
# Buildroot exports HOST_DIR.
set -eu
TARGET="$1"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CC="$HOST_DIR/bin/riscv64-esp-linux-musl-gcc"
"$CC" -Os -Wall -Werror -s -o "$TARGET/usr/bin/s31bt" "$ROOT/tools/bt/s31bt.c"
"$CC" -Os -Wall -Werror -s -o "$TARGET/usr/bin/s31nlconn" "$ROOT/tools/wifi/s31nlconn.c"
