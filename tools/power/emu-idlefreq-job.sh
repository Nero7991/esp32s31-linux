# Shell lines for scripts/emu-boot.py --job-extra: the idle frequency driver of power
# stage 3 in the emulator, with state 1 off, then on (docs/power/2026-12-17_stage3-idle-freq-prep.md).
# Every line of output starts with EMUBOOT so that emu-boot.py prints it.
p() { sed "s/^/EMUBOOT idle $1: /"; }
st() { for c in 0 1; do d=/sys/devices/system/cpu/cpu$c/cpuidle; for s in $d/state*; do
	echo "cpu$c $(basename $s) $(cat $s/name) disable=$(cat $s/disable) usage=$(cat $s/usage) time_us=$(cat $s/time)"
	done; done; }
echo "driver $(cat /sys/devices/system/cpu/cpuidle/current_driver) governor $(cat /sys/devices/system/cpu/cpuidle/current_governor_ro 2> /dev/null || cat /sys/devices/system/cpu/cpuidle/current_governor)" | p boot
dmesg | grep s31idle | p dmesg
grep -E '^cpu[01] ' /proc/stat | p stat0
cat /proc/s31idle | p off0
sleep 10
cat /proc/s31idle | p off10
st | p off10
echo selftest > /proc/s31idle; echo "rc $?" | p selftest
cat /proc/s31idle | p selftest
echo on > /proc/s31idle; echo "rc $?" | p on
sleep 20
cat /proc/s31idle | p on20
st | p on20
grep -E '^cpu[01] ' /proc/stat | p stat1
echo "target 80" > /proc/s31idle 2>&1; echo "target 80 while on: rc $?" | p target
echo off > /proc/s31idle
echo "target 80" > /proc/s31idle; echo "target 80 while off: rc $?" | p target
echo on > /proc/s31idle
sleep 10
cat /proc/s31idle | p on80
echo off > /proc/s31idle
echo "target 40" > /proc/s31idle
echo "inhibit 1" > /proc/s31idle; echo on > /proc/s31idle; sleep 5
cat /proc/s31idle | p inhibit
echo off > /proc/s31idle; echo "inhibit 0" > /proc/s31idle
dmesg | grep -iE 's31idle|oops|bug:|warning:|stall' | p dmesg-end
