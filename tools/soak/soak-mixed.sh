#!/bin/sh
# soak-mixed.sh <host:port> [minutes a] [minutes b1] [minutes b2]
# Runs on the board (push it to /tmp together with soak-cycle.sh, soak-harsh.sh and
# execloop.sh), against scripts/soak-server.py on a host. Three phases one after the other:
#   a   soak-cycle.sh mode a (pings, 2 MB down, 531 kB up, a 25 s passive BLE scan in
#       every second cycle)
#   b1  soak-harsh.sh part 1 (transfers back to back, 25 s scans back to back)
#   b2  soak-harsh.sh part 2 (transfers back to back, hci0 down/up and short scans)
# and next to them for the whole time:
#   sample  once a minute: die temperature, cooling state, MemAvailable, MemFree, Slab,
#           Shmem and the use of /tmp (this script's own log lives there), signal, the
#           count of "internal SRAM exhausted" lines in dmesg (the ring buffer wraps:
#           count the console log on the host instead), and the driver's counters.
#           Looks at the temperature every 5 s and stops everything above 90 C.
#   gwping  a ping to the gateway every second; one summary line a minute, and a line
#           at once for a reply slower than 1 s or a gap in the sequence numbers
#   exec    tools/soak/execloop.sh, 5 minutes on and 5 minutes off
#   side    every minute: python3 -c pass, then a Wi-Fi scan
# Every line goes to stdout and to the USB console (/dev/ttyGS1). Start it detached:
#   setsid sh /tmp/soak-mixed.sh <host:port> > /tmp/soak.log 2>&1 < /dev/null &
PEER="$1"; A="${2:-95}"; B1="${3:-33}"; B2="${4:-33}"
D=$(dirname "$0")
GW=$(ip route | awk '/default/{print $3}')
up() { cut -d. -f1 /proc/uptime; }
now() { awk '{printf "%d", $1*100}' /proc/uptime; }
out() { echo "$*"; echo "$*" > /dev/ttyGS1; }
mem() { awk -v k="$1" '$1==k":"{print $2}' /proc/meminfo; }
TOTAL=$(( (A + B1 + B2) * 60 ))
END=$(( $(up) + TOTAL ))

sampler() {
	next=$(up)
	while [ "$(up)" -lt "$END" ]; do
		echo "bt stat" > /proc/s31radio
		echo "wifi stat" > /proc/s31radio
		st=$(dmesg | tail -n 75 | awk '{gsub(/[,;]/,"")}
		/lp timer: wake waits/ {for(i=1;i<=NF;i++){if($i=="waits")lw=$(i+1);if($i=="missed")lm=$(i+1);if($i=="rescued"&&$(i-1)!="not")lr=$(i+1)}}
		/stat: sram pool/ {for(i=1;i<=NF;i++){if($i=="used")u=$(i+1);if($i=="peak")p=$(i+1);if($i=="misses")m=$(i+1);if($i=="overflow")o=$(i+1);if($i=="allocs"&&$(i-1)!="overflow"&&!al)al=$(i+1)}}
		/stat: tx queued/ {for(i=1;i<=NF;i++){if($i=="sent")s=$(i+1);if($i=="errors")e=$(i+1);if($i=="buffer")w=$(i+1)}}
		/stat: rx frames/ {for(i=1;i<=NF;i++){if($i=="frames")r=$(i+1)}}
		/stat: events connected/ {for(i=1;i<=NF;i++){if($i=="disconnected")d=$(i+1)}}
		END{printf "sram %s/%s miss %s kmo %s tx %s err %s wait %s rx %s disc %s lp %s/%s/%s", u,p,m,o,s,e,w,r,d,lw,lm,lr}')
		out "sample t $(up) temp $(cat /sys/class/hwmon/hwmon0/temp1_input) cool $(cat /sys/class/thermal/cooling_device0/cur_state) avail $(mem MemAvailable) free $(mem MemFree) slab $(mem Slab) shmem $(mem Shmem) tmpfs $(df -k /tmp | awk 'NR==2{print $3}') sig $(iw dev wlan0 link | awk '/signal/{print $2}') carrier $(cat /sys/class/net/wlan0/carrier) exh $(dmesg | grep -c 'internal SRAM exhausted') load $(cut -d' ' -f1-3 /proc/loadavg) $st"
		next=$((next + 60))
		while [ "$(up)" -lt "$next" ]; do
			t=$(cat /sys/class/hwmon/hwmon0/temp1_input)
			if [ "$t" -gt 90000 ]; then
				out "OVERTEMP $t at t $(up): stopping the soak"
				kill -TERM 0
			fi
			sleep 5
		done
	done
}

gwping() {
	ping -i 1 -c "$TOTAL" "$GW" 2>&1 | awk '
	function stamp() { getline u < "/proc/uptime"; close("/proc/uptime"); split(u, a, " "); return a[1] }
	function say(s) { print s; print s > "/dev/ttyGS1"; close("/dev/ttyGS1"); fflush() }
	/seq=/ {
		for (i = 1; i <= NF; i++) { if ($i ~ /^seq=/) q = substr($i, 5) + 0; if ($i ~ /^time=/) ms = substr($i, 6) + 0 }
		if (n && q != last + 1) say("gwping gap t " stamp() " seq " last " to " q)
		if (ms >= 1000) say("gwping slow t " stamp() " seq " q " " ms " ms")
		last = q; n++; k++; if (ms > mx) mx = ms; if (ms >= 100) o1++
		if (k >= 60) { say("gwping t " stamp() " replies " n " last seq " q " max " mx " ms over 100 ms " o1); k = 0; mx = 0; o1 = 0 }
	}
	/packets transmitted/ { say("gwping done: " $1 " sent " $4 " received") }'
}

execduty() {
	while [ $(( $(up) + 300 )) -lt "$END" ]; do
		out "exec on t $(up)"
		r=$(sh "$D/execloop.sh" 300)
		out "exec off t $(up) $r"
		sleep 300
	done
}

side() {
	n=0; pf=0; sf=0
	while [ "$(up)" -lt "$END" ]; do
		n=$((n + 1))
		t0=$(now); python3 -c pass; pr=$?; t1=$(now)
		iw dev wlan0 scan > /tmp/side.scan 2>&1; sr=$?; t2=$(now)
		bss=$(grep -c '^BSS' /tmp/side.scan); rm -f /tmp/side.scan
		[ "$pr" -ne 0 ] && pf=$((pf + 1))
		{ [ "$sr" -ne 0 ] || [ "$bss" -eq 0 ]; } && sf=$((sf + 1))
		out "side $n t $(up) python rc=$pr $((t1 - t0))cs wifiscan rc=$sr bss $bss $((t2 - t1))cs failed: python $pf scan $sf"
		sleep 45
	done
}

out "mixed start a $A b1 $B1 b2 $B2 minutes, $(uname -v), up $(up)"
sampler &
gwping &
execduty &
side &
sh "$D/soak-cycle.sh" "$PEER" "$A" a
sh "$D/soak-harsh.sh" "$PEER" "$B1" 1
sh "$D/soak-harsh.sh" "$PEER" "$B2" 2
wait
out "mixed done up $(up)"
