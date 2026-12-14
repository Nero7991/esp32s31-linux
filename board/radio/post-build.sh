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
"$CC" -Os -Wall -Werror -s -o "$TARGET/usr/bin/s31gpio" "$ROOT/tools/gpio/s31gpio.c"
# /data: the mount point for the JFFS2 filesystem on the storage window (the root
# filesystem is read only, so it has to exist in the image), and the tool that
# /usr/bin/s31data uses to look at the MTD device before it mounts anything.
mkdir -p "$TARGET/data"
"$CC" -Os -Wall -Werror -s -o "$TARGET/usr/bin/s31mtd" "$ROOT/tools/storage/s31mtd.c"
# Memory pattern test and the benchmarks of tools/bench (static, as in its README).
"$CC" -Os -Wall -Werror -static -s -o "$TARGET/usr/bin/s31memprobe" "$ROOT/tools/bench/s31memprobe.c"
for t in s31bench s31bench2 s31mm; do
	"$CC" -O2 -static -s -o "$TARGET/usr/bin/$t" "$ROOT/tools/bench/$t.c"
done

# SSH: a host key that stays the same across builds, and the builder's public
# keys as root's authorized_keys. Both come from outside the repository:
# the host key lives in out/ssh/ (gitignored), the public keys are taken from
# $S31_SSH_AUTHORIZED_KEYS or, if unset, from ~/.ssh/*.pub. With no public key
# the image has no authorized_keys and s31sshd does not start.
if [ -x "$TARGET/usr/sbin/dropbear" ]; then
	/usr/bin/python3 "$ROOT/tools/ssh/gen-hostkey.py" "$ROOT/out/ssh/dropbear_host_key" "$ROOT/out/ssh/dropbear_host_key.pub"
	install -m 600 "$ROOT/out/ssh/dropbear_host_key" "$TARGET/etc/dropbear_host_key"
	install -d -m 700 "$TARGET/root/.ssh"
	if [ -n "${S31_SSH_AUTHORIZED_KEYS:-}" ]; then
		cat "$S31_SSH_AUTHORIZED_KEYS" > "$TARGET/root/.ssh/authorized_keys"
	else
		cat "$HOME"/.ssh/*.pub > "$TARGET/root/.ssh/authorized_keys" 2>/dev/null || true
	fi
	chmod 600 "$TARGET/root/.ssh/authorized_keys"
	chmod 700 "$TARGET/root"
fi

# Wi-Fi at boot: the owner's stored network (scripts/wifi-creds.py writes
# out/wifi/wifi.conf, gitignored). Without the file the image joins nothing.
rm -f "$TARGET/etc/s31wifi.conf"
if [ -s "$ROOT/out/wifi/wifi.conf" ]; then
	install -m 600 "$ROOT/out/wifi/wifi.conf" "$TARGET/etc/s31wifi.conf"
fi

# CPython (configs/radio-flash32m.fragment): drop what a board with a read-only
# root filesystem cannot use. ensurepip is two bundled wheels (1.8 MB that do
# not compress); turtle needs tkinter; config-3.* is for building extensions.
# The rest of the standard library stays.
for PYLIB in "$TARGET"/usr/lib/python3.*; do
	[ -d "$PYLIB" ] || continue
	rm -rf "$PYLIB/ensurepip" "$PYLIB/turtledemo" "$PYLIB/turtle.pyc" \
	       "$PYLIB/__phello__" "$PYLIB"/config-3.*
done
