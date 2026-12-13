#!/bin/bash
# hang-capture.sh <dir> <adapter serial>
# Watch a soak and capture a hang before anyone resets the board. It never resets.
#
# <dir> holds what the other tools of a soak write:
#   serial.log     scripts/serial-log.py <port> <dir>/serial.log <dir>/tx
#   tx/            that program's spool: commands for the board's console
#   hostping.log   ping -D -i 1 <board address> > <dir>/hostping.log
# Trigger: no ping reply from the board for 12 s, or oops, stall or command timeout
# text in serial.log. (With the console log level at 1 the kernel's messages are
# not on the console; ping is then the only trigger.) On a trigger, in this order:
#   1. scripts/jtag-capture.sh, three halts              -> <dir>/hang-N/jtag-0.txt
#   2. console: dmesg, the low-power timer registers and "bt stat" (in the
#      background: on a stalled radio CPU they do not return), /proc/interrupts,
#      memory, temperature, load, the soak's last lines, the process list
#   3. up to 240 s of waiting for a ping reply, with a JTAG capture after 30 s and
#      after 120 s                                        -> jtag-30.txt, jtag-120.txt
#   4. a last console dump; copies of serial.log and of the ping log's tail
# and it exits, so that whoever started it is told. Lines go to <dir>/wd.log.
#
# Stop it before flashing or rebooting the board on purpose: it cannot tell.
HERE="$(cd "$(dirname "$0")" && pwd)"
D="$1"; SER="$2"
cd "$D" || exit 2
con() { printf '%s\n' "$1" > tx/.t; mv tx/.t "tx/$(date +%s%N).cmd"; }
lastreply() { tail -n 40 hostping.log | sed -n 's/^\[\([0-9]*\)\.[0-9]*\] .*bytes from.*/\1/p' | tail -1; }
pos=$(stat -c %s serial.log)
echo "$(date +%T) watchdog armed" >> wd.log
while :; do
	sleep 2
	why=""
	lr=$(lastreply); nowt=$(date +%s)
	[ -n "$lr" ] && [ $((nowt - lr)) -gt 12 ] && why="no ping reply for $((nowt - lr)) s"
	new=$(tail -c +$((pos + 1)) serial.log); pos=$(stat -c %s serial.log)
	m=$(printf '%s' "$new" | grep -m1 -E 'rcu.*stall|Oops|Unable to handle|BUG:|PAYLOAD ABORT|Kernel panic|tx timeout')
	[ -n "$m" ] && why="console: $m"
	[ -n "$why" ] && break
done
n=$(ls -d hang-* 2>/dev/null | wc -l); H="hang-$((n + 1))"; mkdir -p "$H"
T0=$(date +%s)
echo "$(date +%T) TRIGGER $why -> $H" | tee -a wd.log
"$HERE/jtag-capture.sh" "$SER" 3 > "$H/jtag-0.txt" 2>&1
echo "$(date +%T) jtag-0 done" >> wd.log
con ''
con 'dmesg | tail -n 60'
con '(echo "r 2010d000 40" > /proc/s31radio; echo "bt stat" > /proc/s31radio) & sleep 3; dmesg | tail -n 110'
sleep 6
con 'cat /proc/interrupts; head -5 /proc/meminfo; grep Slab /proc/meminfo; cat /sys/class/hwmon/hwmon0/temp1_input /proc/loadavg /proc/uptime; tail -n 3 /tmp/soak.log; ps | grep -v "\]$" | tail -n 15'
back=""; j30=""; j120=""
while [ $(( $(date +%s) - T0 )) -lt 240 ]; do
	sleep 3
	el=$(( $(date +%s) - T0 ))
	lr=$(lastreply); [ -n "$lr" ] && [ "$lr" -gt "$T0" ] && { back=$((lr - T0)); echo "$(date +%T) ping answered again $back s after the trigger (epoch $lr)" | tee -a wd.log; break; }
	[ -z "$j30" ] && [ $el -ge 30 ] && { j30=1; "$HERE/jtag-capture.sh" "$SER" 1 > "$H/jtag-30.txt" 2>&1; }
	[ -z "$j120" ] && [ $el -ge 120 ] && { j120=1; "$HERE/jtag-capture.sh" "$SER" 1 > "$H/jtag-120.txt" 2>&1; }
done
[ -z "$back" ] && echo "$(date +%T) no ping reply within 240 s of the trigger" | tee -a wd.log
sleep 5
con '(echo "r 2010d000 40" > /proc/s31radio; echo "wifi stat" > /proc/s31radio; dmesg | tail -n 150) &'
sleep 8
cp serial.log "$H/serial-at-capture.log"; tail -n 400 hostping.log > "$H/hostping-tail.log"
echo "$(date +%T) capture complete in $H" | tee -a wd.log
