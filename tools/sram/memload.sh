#!/bin/sh
# Runs on the board. Record: docs/perf/2026-12-16_sram-for-radio-heap.md.
# memload.sh <host:port> <seconds> [ble]: heapload.sh between "mem reset" and "mem".
echo "mem reset" > /proc/s31radio
sh "$(dirname "$0")/heapload.sh" "$@"
echo mem > /proc/s31radio
dmesg | grep "s31radio: mem:" | tail -n 40 | sed -n '/mem: pool/,$p' | tail -n 30
