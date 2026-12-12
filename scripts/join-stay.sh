#!/bin/sh
# Join a WPA2-PSK network, get an address by DHCP and stay connected.
#
# Usage: scripts/join-stay.sh <port> <network name>
#
# Run it in a real terminal: it asks for the passphrase without echo. The log
# goes to out/join/ (gitignored); it contains the network name and addresses.
# To leave the network: ip link set wlan0 down on the board, or reset it.
set -eu
[ $# -eq 2 ] || { echo "usage: $0 <port> <network name>" >&2; exit 2; }
PORT="$1"
NAME="$2"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/out/join"
LOG="$ROOT/out/join/$(date +%Y-%m-%d_%H%M%S)_stay.log"
PY="$ROOT/.venv/bin/python"
[ -x "$PY" ] || PY=python3

"$PY" "$ROOT/scripts/console-run.py" "$PORT" "$LOG" \
	"dmesg -n 1" \
	"ip link set wlan0 down; ip addr flush dev wlan0; ip link set wlan0 up" \
	"wait:3" \
	"echo \"cfg join 1\" > /proc/s31radio" \
	"s31psk" \
	"secret:WPA2 passphrase for the board (not shown, not logged): " \
	"iw dev wlan0 connect \"$NAME\"" \
	"wait:6" \
	"cat /sys/class/net/wlan0/carrier" \
	"udhcpc -i wlan0 -n -q -t 5" \
	"wait:8" \
	"ip addr show wlan0 | grep inet"
echo "board address:"
grep -a "inet " "$LOG" | tail -n 1
