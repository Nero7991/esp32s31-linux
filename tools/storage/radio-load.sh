#!/bin/sh
# radio-load.sh (runs on the board): what the radio does while a command works the flash.
#
#   radio-load.sh <host:port> <seconds> [command ...]
#
# For <seconds>: downloads of 2 MB from scripts/soak-server.py on <host:port>, back to
# back, and three passive BLE scans of 10 s. The command, if any, starts 5 s in and must
# end by itself. Afterwards one block of results: downloads and failures, BLE reports per
# second, the flash counters, the Bluetooth wake counters, disconnects, temperature,
# kernel trouble. Run "ping -i 0.2" to the board from the workstation alongside.
# Without a command it is the baseline. Passive scans only; nothing here transmits
# beyond the traffic of the link.
PEER="$1"; SECS="$2"; shift 2
up() { cut -d. -f1 /proc/uptime; }
s31bt up > /dev/null 2>&1
d0=$(dmesg | grep -c "disconnected: reason")
END=$(( $(up) + SECS ))
( n=0; f=0
  while [ "$(up)" -lt "$END" ]; do
	wget -q -T 20 -O /dev/null "http://$PEER/data/2000000" && n=$((n + 1)) || f=$((f + 1))
  done
  echo "downloads ok $n failed $f" > /tmp/rl.dl ) &
( for k in 1 2 3; do s31bt lescan 10 2>&1 | grep -o "[0-9]* per second"; sleep $(( (SECS - 30) / 3 )); done |
	tr '\n' ' ' > /tmp/rl.ble ) &
if [ $# -gt 0 ]; then
	sleep 5
	t0=$(cut -d' ' -f1 /proc/uptime)
	"$@"; rc=$?
	t1=$(cut -d' ' -f1 /proc/uptime)
	echo "command: $*: status $rc, $(echo "$t0 $t1" | awk '{printf "%.2f", $2 - $1}') s"
fi
wait
cat /tmp/rl.dl; echo "ble: $(cat /tmp/rl.ble)"
grep -E "^write: range|^write: interrupts|^mtd:|STOPPED" /proc/s31flash
echo "bt stat" > /proc/s31radio
dmesg | grep "lp timer" | tail -n 1 | sed "s/.*lp timer: //; s/; last.*//"
echo "disconnects $(( $(dmesg | grep -c "disconnected: reason") - d0 )), temperature $(cat /sys/class/hwmon/hwmon0/temp1_input), associated $(iw dev wlan0 link | grep -c signal)"
dmesg | grep -E "Oops|BUG:|WARNING:|rcu.*stall|assert" | tail -n 3
