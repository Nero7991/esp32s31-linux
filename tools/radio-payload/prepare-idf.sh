#!/usr/bin/env bash
# Prepare what tools/radio-payload/build.sh needs from ESP-IDF, and check that it is
# the pinned state.
#
# 1. Checks that the ESP-IDF tree and the four library submodules are at the commits
#    of idf-pins.txt. The libraries are Espressif's binaries (libcore, libnet80211,
#    libpp, libphy, libbtbb, libcoexist, libble_app, ...): they stay in the ESP-IDF
#    tree and are never copied into this repository.
# 2. Builds the two reference apps (tools/idf-radio-ref, tools/idf-bt-hci-ref) for
#    esp32s31 in <apps dir>/radio-ref and <apps dir>/bt-hci-ref. Only their
#    compile_commands.json and sdkconfig.h are used: build.sh compiles the ESP-IDF
#    sources of the payload with the include paths and defines of these builds. An
#    app is rebuilt when its sources here differ from the copy in <apps dir>.
#
# Usage: prepare-idf.sh [--check] [apps dir]     (default apps dir: src/idf-apps)
#   --check   only step 1
# Environment:
#   IDF_PATH_S31       ESP-IDF tree with esp32s31 support (default ~/esp/s31-master);
#                      its tools must be installed (install.sh esp32s31)
#   S31_IDF_UNPINNED=1 go on with other commits (the result is then not the pinned
#                      payload; the mismatch is still printed)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
IDF="${IDF_PATH_S31:-$HOME/esp/s31-master}"
CHECK=0
[ "${1:-}" = "--check" ] && { CHECK=1; shift; }
APPS="${1:-$ROOT/src/idf-apps}"

[ -f "$IDF/export.sh" ] || { echo "no ESP-IDF tree at $IDF (set IDF_PATH_S31)" >&2; exit 1; }
bad=0
while read -r name want path; do
	case "$name" in ''|'#'*) continue ;; esac
	have="$(git -C "$IDF/$path" rev-parse HEAD 2>/dev/null || echo missing)"
	if [ "$have" != "$want" ]; then
		echo "$name: $IDF/$path is at $have, pinned is $want" >&2
		bad=1
	fi
done < "$HERE/idf-pins.txt"
if [ "$bad" = 1 ]; then
	[ "${S31_IDF_UNPINNED:-0}" = 1 ] || { echo "ESP-IDF is not the pinned state (tools/radio-payload/idf-pins.txt); S31_IDF_UNPINNED=1 to go on" >&2; exit 1; }
	echo "going on with an unpinned ESP-IDF" >&2
fi
[ "$CHECK" = 1 ] && exit 0

mkdir -p "$APPS"
for app in radio-ref bt-hci-ref; do
	src="$HERE/../idf-$app"
	dst="$APPS/$app"
	need=0
	[ -f "$dst/build/compile_commands.json" ] && [ -f "$dst/build/config/sdkconfig.h" ] || need=1
	# Files of the build (sdkconfig, build/, logs) exist in the copy only.
	if [ "$need" = 0 ] && diff -rq "$src" "$dst" | grep -v "^Only in $dst" | grep -q .; then
		need=1
	fi
	if [ "$need" = 0 ]; then
		echo "$app: up to date in $dst"
		continue
	fi
	echo "$app: building in $dst (log: $dst/build.log)"
	rm -rf "$dst"
	mkdir -p "$dst"
	cp -r "$src/." "$dst/"
	(
		cd "$dst"
		# shellcheck disable=SC1091
		. "$IDF/export.sh" > /dev/null
		idf.py --preview set-target esp32s31
		idf.py build
	) > "$dst.build.log" 2>&1 < /dev/null || { tail -30 "$dst.build.log" >&2; exit 1; }
	mv "$dst.build.log" "$dst/build.log"
	[ -f "$dst/build/compile_commands.json" ] || { echo "$app: no compile_commands.json" >&2; exit 1; }
done
