#!/usr/bin/env bash
# Clone the two trees the build needs, at the commits the builds were made with.
# Buildroot downloads the toolchain, kernel, U-Boot and OpenSBI itself during the build
# (the commits are in the fragments under configs/).
# The article uses upstream Buildroot 2025.02.19, but the external tree's README
# (commit 4e47793) says to use Espressif's fork, which carries extra patches.
#
# An existing clone is left as it is; a commit other than the pinned one is reported
# (exit status 1). To move a pin, change it here and in scripts/build-radio-32m.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p src && cd src

# <directory> <url> <branch the commit is on> <commit>
get() {
    if [ ! -d "$1" ]; then
        git init -q "$1"
        git -C "$1" remote add origin "$2"
        git -C "$1" fetch -q --depth 1 origin "$4"
        git -C "$1" checkout -q -b "$3" FETCH_HEAD
    fi
    have="$(git -C "$1" rev-parse HEAD)"
    echo "$1: $have"
    [ "$have" = "$4" ] || { echo "$1: pinned is $4" >&2; return 1; }
}
rc=0
get esp-buildroot-external https://github.com/espressif/esp-buildroot-external.git \
    buildroot/v2025.02-esp32s31 a87fc32d29d383450fc92bce4357d45a258c183a || rc=1
get buildroot https://github.com/espressif/buildroot.git \
    integration/v2025.02 9bdc6fa4d46f96675e8264075de1162ad3f62739 || rc=1
exit $rc
