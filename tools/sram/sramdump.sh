#!/bin/sh
# Runs on the board. Record: docs/perf/2026-12-16_sram-for-radio-heap.md.
# sramdump.sh <start hex> <end hex>: read words through /proc/s31radio "r", print "addr value".
# Read only. 4 KiB per round so the kernel ring buffer does not wrap.
s=$(printf %d 0x$1); e=$(printf %d 0x$2)
a=$s
while [ $a -lt $e ]; do
	b=$((a + 4096)); [ $b -gt $e ] && b=$e
	x=$a
	while [ $x -lt $b ]; do echo "r $(printf %x $x) 64" > /proc/s31radio; x=$((x + 256)); done
	dmesg | sed -n 's/.*s31radio: r \([0-9a-f]\{8\}\) \([0-9a-f]\{8\}\)$/\1 \2/p' | \
		awk -v lo=$a -v hi=$b '{v=0; for(i=1;i<=8;i++){v=v*16+index("0123456789abcdef",substr($1,i,1))-1} if (v>=lo && v<hi) print}' | sort -u
	a=$b
done
