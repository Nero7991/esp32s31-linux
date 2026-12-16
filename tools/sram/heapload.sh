#!/bin/sh
# Runs on the board, with scripts/soak-server.py on <host:port>.
# Record: docs/perf/2026-12-16_sram-for-radio-heap.md.
# heapload.sh <host:port> <seconds> [ble]: downloads and uploads back to back, with a
# passive BLE scan running all the time when "ble" is given; samples the radio heap
# counters every 5 s; stops early above 90 C. Prints counters before and after.
PEER="$1"; SECS="$2"; BLE="$3"
up() { cut -d. -f1 /proc/uptime; }
st() { echo "wifi stat" > /proc/s31radio; dmesg | grep "stat: sram pool" | tail -n 1 | sed 's/.*stat: //'; }
tx() { dmesg | grep "cfg80211: stat: tx queued" | tail -n 1 | sed 's/.*stat: //'; }
echo "before: $(st)"; echo "before: $(tx)"
dd if=/dev/urandom bs=1024 count=384 2>/dev/null | base64 > /tmp/hl.up
END=$(( $(up) + SECS ))
( n=0; f=0
  while [ "$(up)" -lt "$END" ] && [ ! -e /tmp/hl.stop ]; do
	wget -q -T 20 -O /dev/null "http://$PEER/data/2000000" && n=$((n + 1)) || f=$((f + 1))
	wget -q -T 20 -O /dev/null --post-file /tmp/hl.up "http://$PEER/sink" && n=$((n + 1)) || f=$((f + 1))
  done
  echo "transfers ok $n failed $f" > /tmp/hl.dl ) &
if [ "$BLE" = ble ]; then
	s31bt up > /dev/null 2>&1
	( while [ "$(up)" -lt "$END" ] && [ ! -e /tmp/hl.stop ]; do s31bt lescan 20 2>&1 | grep -o "[0-9]* per second"; done | tr '\n' ' ' > /tmp/hl.ble ) &
fi
maxt=0
while [ "$(up)" -lt "$END" ]; do
	sleep 5
	t=$(cat /sys/class/hwmon/hwmon0/temp1_input)
	[ "$t" -gt "$maxt" ] && maxt=$t
	if [ "$t" -gt 90000 ]; then echo "STOP: $t mC"; touch /tmp/hl.stop; break; fi
	echo "$(up) $t $(st | sed 's/sram pool [0-9]* bytes, //')"
done
wait
rm -f /tmp/hl.stop
cat /tmp/hl.dl; [ "$BLE" = ble ] && echo "ble: $(cat /tmp/hl.ble)"
echo "after: $(st)"; echo "after: $(tx)"; echo "max temperature $maxt"
dmesg | grep -E "Oops|BUG:|WARNING:|rcu.*stall" | tail -n 3
