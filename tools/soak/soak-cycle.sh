#!/bin/sh
# soak-cycle.sh <host:port> <minutes> <mode>
# Runs on the board (push it to /tmp), against scripts/soak-server.py on a host.
# One line per cycle, to stdout and to the USB console (/dev/ttyGS1), so that a host
# logging the console keeps the record when Wi-Fi is gone.
# mode a: the s31soak pattern: 10 pings, 2 MB download, 531 kB upload, and in every
#         second cycle a 25 s passive BLE scan started first. hci0 stays up.
# mode c: the same without Bluetooth, hci0 down.
# mode d: as a, with a scan in every cycle.
PEER="$1"; MIN="${2:-10}"; MODE="${3:-a}"
GW=$(ip route | awk '/default/{print $3}')
now() { awk '{printf "%d", $1*100}' /proc/uptime; }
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
dd if=/dev/urandom bs=1024 count=384 2>/dev/null | base64 > /tmp/soak.up
UPN=$(wc -c < /tmp/soak.up)
case "$MODE" in c) s31bt down >/dev/null 2>&1;; *) s31bt up >/dev/null 2>&1;; esac
END=$(( $(now) + MIN * 6000 ))
out "sk start mode $MODE minutes $MIN $(uname -v) up $(cut -d' ' -f1 /proc/uptime) $(stat)"
i=1
while [ "$(now)" -lt "$END" ]; do
	b=""
	if [ "$MODE" = d ] || { [ "$MODE" = a ] && [ $((i % 2)) -eq 0 ]; }; then
		s31bt lescan 25 > /tmp/soak.ble 2>&1 &
		b=1
	fi
	p=$(ping -c 10 -q "$GW" 2>&1 | awk '/packets/{l=$1"/"$4} /round-trip/{split($4,a,"/"); r=a[2]"/"a[3]} END{print l" avg/max "r}')
	t0=$(now); wget -q -T 20 -O /dev/null "http://$PEER/data/2000000"; dr=$?; t1=$(now)
	wget -q -T 20 -O /dev/null --post-file /tmp/soak.up "http://$PEER/sink"; ur=$?; t2=$(now)
	dk=$((2000000 * 8 / 10 / (t1 - t0 + 1))); uk=$((UPN * 8 / 10 / (t2 - t1 + 1)))
	line="cycle $i t $((t2 / 100)) ping $p down rc=$dr ${dk}kbit/s up rc=$ur ${uk}kbit/s carrier $(cat /sys/class/net/wlan0/carrier) free $(awk '/MemFree/{print $2}' /proc/meminfo) slab $(awk '/^Slab/{print $2}' /proc/meminfo) temp $(cat /sys/class/hwmon/hwmon0/temp1_input)"
	if [ -n "$b" ]; then wait; line="$line ble $(sed -n 's/.*: \([0-9]* reports\).*, \([0-9]* advertisers\).*/\1 \2/p' /tmp/soak.ble)"; [ -s /tmp/soak.ble ] && grep -q reports /tmp/soak.ble || line="$line ble-failed"; fi
	out "$line $(stat)"
	i=$((i + 1))
done
rm -f /tmp/soak.up /tmp/soak.ble
out "sk done mode $MODE cycles $((i - 1)) $(stat)"
