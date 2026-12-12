#!/bin/sh
# First real Wi-Fi join: WPA2-PSK network, DHCP, ping the gateway, disconnect.
# Procedure from docs/radio/stage5-prep-wpa2.md.
#
# Usage: scripts/join-test.sh <port> <network name>
#
# Run it in a real terminal: it asks for the passphrase without echo and sends
# it to the board's no-echo prompt. The passphrase is not written to the log.
# The log goes to out/join/ (gitignored): it contains the network name and the
# access point's address, so redact it before any part goes into the repo.
set -eu
[ $# -eq 2 ] || { echo "usage: $0 <port> <network name>" >&2; exit 2; }
PORT="$1"
NAME="$2"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/out/join"
LOG="$ROOT/out/join/$(date +%Y-%m-%d_%H%M%S).log"
PY="$ROOT/.venv/bin/python"
[ -x "$PY" ] || PY=python3

echo "log: $LOG"
"$PY" "$ROOT/scripts/console-run.py" "$PORT" "$LOG" \
	"uname -v" \
	"dmesg -n 1" \
	"ip link set wlan0 up" \
	"wait:3" \
	"echo \"cfg verbose 1\" > /proc/s31radio" \
	"echo \"cfg join 1\" > /proc/s31radio" \
	"iw event -t > /tmp/ev.txt 2>&1 &" \
	"iw dev wlan0 scan | grep -c \"SSID: $NAME\"" \
	"wait:5" \
	"dmesg -c > /dev/null" \
	"s31psk" \
	"secret:WPA2 passphrase for the board (not shown, not logged): " \
	"iw dev wlan0 connect \"$NAME\"" \
	"wait:10" \
	"s31p cat /tmp/ev.txt" \
	"s31p iw dev wlan0 link | grep -v SSID" \
	"cat /sys/class/net/wlan0/carrier" \
	"udhcpc -i wlan0 -n -q -t 5" \
	"wait:12" \
	"ip addr show wlan0 | grep inet" \
	"ip route" \
	"ping -c 5 \$(ip route | awk '/default/{print \$3}')" \
	"wait:8" \
	"echo \"wifi stat\" > /proc/s31radio" \
	"dmesg | grep s31radio > /tmp/all.txt" \
	"s31p cat /tmp/all.txt" \
	"wait:5" \
	"iw dev wlan0 disconnect" \
	"wait:2" \
	"tail -n 1 /tmp/ev.txt" \
	"cat /sys/class/net/wlan0/carrier" \
	"ip link set wlan0 down" \
	"wait:2"
echo "done. log: $LOG"
