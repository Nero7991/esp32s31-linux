#!/bin/sh
# trafficloop.sh (runs on the board)
# trafficloop.sh <host:port> <seconds>: downloads and uploads back to back, nothing else.
PEER="$1"; END=$(( $(cut -d. -f1 /proc/uptime) + $2 ))
dd if=/dev/urandom bs=1024 count=384 2>/dev/null | base64 > /tmp/tl.up
n=0
while [ "$(cut -d. -f1 /proc/uptime)" -lt "$END" ]; do
	wget -q -T 20 -O /dev/null "http://$PEER/data/2000000" || echo "download failed"
	wget -q -T 20 -O /dev/null --post-file /tmp/tl.up "http://$PEER/sink" || echo "upload failed"
	n=$((n + 1))
done
echo "trafficloop done, $n rounds"
