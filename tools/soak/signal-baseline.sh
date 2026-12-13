#!/bin/sh
# signal-baseline.sh (runs on the board)
#
# One summary block of what the radio hears and how well it is heard, for
# comparing two situations of the same board in the same place (before and
# after fitting a heat sink, a case, another antenna). The board must not be
# moved or turned between the two runs.
#
#   signal-baseline.sh <host:port> [map file]
#
# <host:port>: the workstation running scripts/soak-server.py (TCP) and
# "scripts/udp-peer.py rx" (UDP) on the same port. The map file (default
# /tmp/signal-baseline.map) gives every network seen a stable index, net01,
# net02, ..., so that two runs can be compared line by line; it holds
# addresses, lives outside the repository (out/ is ignored) and is extended
# by each run. The output holds no network name and no address.
#
# From the workstation, with the board joined and nothing else running on it:
#
#   scp tools/soak/signal-baseline.sh root@<addr>:/tmp/
#   scp out/signal-baseline.map root@<addr>:/tmp/signal-baseline.map   # if there is one
#   ssh root@<addr> "NOW=$(date +%H:%M) sh /tmp/signal-baseline.sh <host>:<port>"
#   scp root@<addr>:/tmp/signal-baseline.map out/signal-baseline.map
#
# Environment: NOW (time of day for the stamps; the board has no clock),
# S31UDP (default /tmp/s31udp, from tools/wifi/s31udp.c; the UDP part is
# skipped without it), S31BT (default s31bt; needs the "lescan signal" line),
# SCANS (10), LINK_S (60), BLE_S (30), BLE_RUNS (3).
#
# What it does: Wi-Fi scans, a download, UDP and TCP uploads to the
# workstation at the present transmit power limit and at 5 dBm (the limit is
# put back), passive Bluetooth LE scans. Takes about six minutes.
PEER="${1:?usage: signal-baseline.sh <host:port> [map file]}"
MAP="${2:-/tmp/signal-baseline.map}"
HOST=${PEER%:*}; PORT=${PEER#*:}
UDP=${S31UDP:-/tmp/s31udp}; BT=${S31BT:-s31bt}
SCANS=${SCANS:-10}; LINK_S=${LINK_S:-60}; BLE_S=${BLE_S:-30}; BLE_RUNS=${BLE_RUNS:-3}
R=/proc/s31radio; H=/sys/class/hwmon/hwmon0; T=/tmp/sb.$$
upt() { cut -d. -f1 /proc/uptime; }
T0=$(upt)
temp() { awk '{printf "%.1f C", $1 / 1000}' $H/temp1_input; }
stamp() { echo "-- $1 [time ${NOW:-?} + $(( $(upt) - T0 )) s, $(temp)]"; }
# min, median and max of the numbers on stdin
stats() {
	sort -n | awk '{ v[NR] = $1 } END { if (!NR) { print "no value"; exit }
		printf "min %.0f median %.0f max %.0f (n %d)\n", v[1], v[int((NR + 1) / 2)], v[NR], NR }'
}
linksig() {
	n=0
	while [ $n -lt "$1" ]; do
		iw dev wlan0 link | sed -n 's/.*signal: \(-*[0-9]*\).*/\1/p'
		sleep 1; n=$((n + 1))
	done
}
txstat() { dmesg | grep 'wifi: txstat' | tail -n 2 | sed 's/^.*wifi: //'; }

echo "signal baseline: $(uname -r) $(uname -v | cut -d' ' -f1), transmit power limit $(iw dev wlan0 info | sed -n 's/.*txpower //p'), power save $(iw dev wlan0 get power_save | cut -d' ' -f3)"

stamp "1a. signal of the associated access point, idle, 1 per second for $LINK_S s, dBm"
linksig "$LINK_S" | stats

stamp "1b. the same during a download"
( end=$(( $(upt) + LINK_S ))
  while [ "$(upt)" -lt $end ]; do wget -q -T 20 -O /dev/null "http://$PEER/data/4000000" || sleep 1; done ) &
linksig "$LINK_S" | stats
wait

stamp "2. $SCANS scans: per network the scans it appeared in and its signal, dBm"
: > $T.scan
i=1
while [ $i -le "$SCANS" ]; do
	iw dev wlan0 scan 2>/dev/null | awk -v i=$i '
		/^BSS / { b = substr($2, 1, 17); a = ($0 ~ /associated/) ? 1 : 0 }
		/^\tfreq:/ { f = $2 }
		/^\tsignal:/ { print i, b, int((f - 2407) / 5), $2, a }' >> $T.scan
	sleep 2; i=$((i + 1))
done
[ -e "$MAP" ] || : > "$MAP"
awk -v n="$SCANS" -v map="$MAP" -v newmap="$T.map" '
	function med(s,   v, k, i, j, t) {
		k = split(s, v, " ")
		for (i = 2; i <= k; i++) { t = v[i]; for (j = i - 1; j >= 1 && v[j] + 0 > t + 0; j--) v[j + 1] = v[j]; v[j + 1] = t }
		return sprintf("min %.0f median %.0f max %.0f", v[1], v[int((k + 1) / 2)], v[k])
	}
	BEGIN { while ((getline l < map) > 0) { split(l, f, " "); name[f[1]] = f[2]; x = substr(f[2], 4) + 0; if (x > top) top = x } }
	{ seen[$2]++; ch[$2] = $3; sig[$2] = sig[$2] " " $4; if ($5) assoc[$2] = 1 }
	END {
		for (b in seen) {
			if (!(b in name)) name[b] = sprintf("net%02d", ++top)
			printf "%s ch %2d seen %2d/%d %s%s\n", name[b], ch[b], seen[b], n, med(sig[b]),
				(b in assoc) ? " (associated)" : ""
		}
		for (b in name) print b, name[b] > newmap
	}' $T.scan | sort
[ -s $T.map ] && sort -k2 $T.map > "$MAP"
echo "networks seen: $(cut -d' ' -f2 $T.scan | sort -u | wc -l), in every scan: $(cut -d' ' -f2 $T.scan | sort | uniq -c | awk -v n="$SCANS" '$1 == n' | wc -l)"

# The limit in force (it may be capped by the thermal guard), in mBm.
LIM0=$(iw dev wlan0 info | sed -n 's/.*txpower \([0-9]*\)\.\([0-9]*\) dBm/\1\2/p')
dd if=/dev/urandom bs=1024 count=768 2>/dev/null | base64 > $T.up
for lim in ${LIM0:-2000} 500; do
	iw dev wlan0 set txpower limit $lim
	stamp "3. transmit side at $(iw dev wlan0 info | sed -n 's/.*txpower //p')"
	if [ -x "$UDP" ]; then
		echo "wifi txstat on" > $R
		echo "UDP, 1400 bytes every 5 ms for 20 s: $($UDP tx "$HOST" "$PORT" 20 1400 5000)"
		echo "wifi txstat get" > $R; txstat
		echo "wifi txstat off" > $R
	fi
	echo "wifi txstat on" > $R
	a=$(cut -d' ' -f1 /proc/uptime); ok=0
	for k in 1 2 3; do
		wget -q -T 30 -O /dev/null --post-file $T.up "http://$PEER/sink" && ok=$((ok + 1))
	done
	b=$(cut -d' ' -f1 /proc/uptime)
	echo "TCP upload, $ok of 3 transfers of $(wc -c < $T.up) bytes: $(awk -v a="$a" -v b="$b" -v n="$(wc -c < $T.up)" -v k=$ok 'BEGIN { printf "%.0f kbit/s", k * n * 8 / (b - a) / 1000 }')"
	echo "wifi txstat get" > $R; txstat
	echo "wifi txstat off" > $R
	echo "signal after: $(iw dev wlan0 link | sed -n 's/.*signal: //p')"
done
iw dev wlan0 set txpower limit ${LIM0:-2000}

$BT up > /dev/null 2>&1
k=1
while [ $k -le "$BLE_RUNS" ]; do
	stamp "4. Bluetooth LE passive scan $k of $BLE_RUNS, $BLE_S s"
	$BT lescan "$BLE_S" | sed 's/, [0-9]* reports in the second after disable//'
	k=$((k + 1))
done
stamp "end; transmit power limit back at $(iw dev wlan0 info | sed -n 's/.*txpower //p')"
rm -f $T.scan $T.map $T.up
