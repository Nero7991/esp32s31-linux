#!/bin/sh
# soak-harsh.sh <host:port> <minutes> <part>
# Runs on the board (push it to /tmp), against scripts/soak-server.py on a host.
# Continuous downloads and uploads in the background, and in the foreground
# part 1: passive BLE scans of 25 s back to back;
# part 2: hci0 down, up, 20 short scans (100 ms on, 100 ms off), one 3 s scan, repeated.
# One line per scan (part 1) or per round (part 2).
PEER="$1"; MIN="${2:-30}"; PART="${3:-1}"
now() { cut -d. -f1 /proc/uptime; }
out() { echo "$*"; echo "$*" > /dev/ttyGS1; }
stat() {
	echo "bt stat" > /proc/s31radio
	echo "wifi stat" > /proc/s31radio
	dmesg | tail -n 75 | awk '{gsub(/[,;]/,"")}
	/lp timer: wake waits/ {for(i=1;i<=NF;i++){if($i=="waits")lw=$(i+1);if($i=="missed")lm=$(i+1);if($i=="rescued"&&$(i-1)!="not")lr=$(i+1)}}
	/stat: sram pool/ {for(i=1;i<=NF;i++){if($i=="used")u=$(i+1);if($i=="peak")p=$(i+1);if($i=="misses")m=$(i+1);if($i=="overflow")o=$(i+1)}}
	/stat: tx queued/ {for(i=1;i<=NF;i++){if($i=="sent")s=$(i+1);if($i=="errors")e=$(i+1);if($i=="buffer")w=$(i+1);if($i=="stops")q=$(i+1)}}
	/stat: rx frames/ {for(i=1;i<=NF;i++){if($i=="frames")r=$(i+1)}}
	/source 124/ {b=$NF} /source 127/ {l=$NF}
	/stat: events connected/ {for(i=1;i<=NF;i++){if($i=="disconnected")d=$(i+1)}}
	END{printf "sram %s/%s miss %s kmo %s tx %s err %s wait %s stop %s rx %s i124 %s i127 %s disc %s lp %s/%s/%s", u,p,m,o,s,e,w,q,r,b,l,d,lw,lm,lr}'
}
END=$(( $(now) + MIN * 60 ))
dd if=/dev/urandom bs=1024 count=384 2>/dev/null | base64 > /tmp/pb.up
(
	n=0; f=0; t0=$(now)
	while [ "$(now)" -lt "$END" ]; do
		wget -q -T 20 -O /dev/null "http://$PEER/data/2000000" || f=$((f + 1))
		wget -q -T 20 -O /dev/null --post-file /tmp/pb.up "http://$PEER/sink" || f=$((f + 1))
		n=$((n + 1))
		[ $((n % 20)) -eq 0 ] && out "traffic: $n rounds (2 MB down, 531 kB up each) in $(( $(now) - t0 )) s, $f transfers failed"
	done
	out "traffic done: $n rounds in $(( $(now) - t0 )) s, $f transfers failed"
) &
s31bt up >/dev/null 2>&1
out "pb start part $PART minutes $MIN $(uname -v) up $(now) $(stat)"
i=1
while [ "$(now)" -lt "$END" ]; do
	if [ "$PART" = 1 ]; then
		r=$(s31bt lescan 25 2>&1 | sed -n 's/.*: \([0-9]* reports\).*, \([0-9]* advertisers\).*/\1 \2/p')
		line="scan $i t $(now) ble ${r:-FAILED}"
	else
		a=$(s31bt down 2>&1 | tr -d '\n'); b=$(s31bt up 2>&1 | tr -d '\n')
		c=$(s31bt scancycle 20 100 100 2>&1 | sed -n 's/.*: \([0-9]* commands failed\).*/\1/p')
		r=$(s31bt lescan 3 2>&1 | sed -n 's/.*: \([0-9]* reports\).*, \([0-9]* advertisers\).*/\1 \2/p')
		line="round $i t $(now) [$a] [$b] scancycle ${c:-FAILED} ble ${r:-FAILED}"
	fi
	out "$line carrier $(cat /sys/class/net/wlan0/carrier) free $(awk '/MemFree/{print $2}' /proc/meminfo) slab $(awk '/^Slab/{print $2}' /proc/meminfo) temp $(cat /sys/class/hwmon/hwmon0/temp1_input) $(stat)"
	i=$((i + 1))
done
wait
rm -f /tmp/pb.up
out "pb done part $PART items $((i - 1)) $(stat)"
