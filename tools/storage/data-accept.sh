#!/bin/sh
# data-accept.sh (runs on the board): file tests on /data for the acceptance of flash
# storage stage 3 (docs/storage/2026-12-14_flash-write-stage2-prep.md, section 9).
#
#   data-accept.sh files          create, append, rename, delete, overwrite; write the
#                                 checksums to /data/t/sums
#   data-accept.sh check          compare every file of /data/t with /data/t/sums, and
#                                 every file of the write loop with its own checksum
#   data-accept.sh fill           fill /data until there is no space, delete, twice
#   data-accept.sh rewrites <n>   n times: a 1 KiB file written beside the old one and
#                                 renamed over it (each is on the flash when mv returns:
#                                 JFFS2 on NOR has no write buffer)
#   data-accept.sh loop           write numbered files for ever (run it with nohup, then
#                                 reset the board from outside); prints "DONE <n>"
#   data-accept.sh clean          remove /data/t and /data/c
#
# DATA=<dir> uses another directory than /data (to try the script on a RAM disk).
D="${DATA:-/data}"
F=0
fail() { echo "FAIL $*"; F=$((F + 1)); }
up() { cut -d' ' -f1 /proc/uptime; }
[ "$D" != /data ] || grep -q " /data jffs2 " /proc/mounts || { echo "/data is not mounted"; exit 2; }

case "$1" in
files)
	mkdir -p "$D/t" && cd "$D/t" || exit 2
	dd if=/dev/urandom of=a.bin bs=1024 count=1 2> /dev/null
	dd if=/dev/urandom of=b.bin bs=1024 count=300 2> /dev/null
	dd if=/dev/urandom of=c.bin bs=1 count=4097 2> /dev/null
	i=0; while [ $i -lt 100 ]; do echo "file $i $(up)" > s$i; i=$((i + 1)); done
	mkdir -p d && mv s7 d/renamed && rm s8 && echo more >> s9 || fail "rename, delete, append"
	dd if=/dev/urandom of=b.bin bs=1024 count=150 2> /dev/null
	ln -sf a.bin link
	sha256sum a.bin b.bin c.bin s* d/renamed > /tmp/sums && cp /tmp/sums sums
	echo "files written: $(ls | wc -l) entries, $(du -sk . | cut -f1) KiB"
	;;
check)
	( cd "$D/t" && sha256sum -c sums > /tmp/c.out 2>&1 ) || { fail "checksums"; grep -v ": OK" /tmp/c.out | head; }
	[ "$(readlink "$D/t/link")" = a.bin ] || fail "symlink"
	[ -e "$D/t/s8" ] && fail "deleted file is back"
	echo "checked $(grep -c ": OK" /tmp/c.out) files of $D/t"
	n=0; bad=0; max=-1
	for f in "$D"/c/f*; do
		[ -f "$f" ] || continue
		n=$((n + 1)); i=${f##*/f}; [ "$i" -gt "$max" ] && max=$i
		[ "$(head -n 1 "$f")" = "$(tail -n +2 "$f" | sha256sum | cut -c1-64)" ] || { bad=$((bad + 1)); echo "damaged: $f"; }
	done
	echo "write loop: files $n, highest $max, damaged $bad, left-over temporary files $(ls "$D"/c/*.tmp 2> /dev/null | wc -l)"
	[ "$bad" = 0 ] || fail "$bad damaged files of the write loop"
	;;
fill)
	for r in 1 2; do
		i=0
		while dd if=/dev/urandom of="$D/fill$i" bs=1024 count=64 2> /dev/null; do i=$((i + 1)); done
		echo "round $r: $i files of 64 KiB fitted; $(df -k "$D" | tail -n 1)"
		echo probe > "$D/probe" 2> /dev/null && fail "a write succeeded on the full filesystem"
		rm -f "$D"/fill* "$D/probe" || fail "delete on the full filesystem"
	done
	df -k "$D" | tail -n 1
	;;
rewrites)
	dd if=/dev/urandom of=/tmp/k bs=1024 count=1 2> /dev/null
	t0=$(up); i=0
	while [ $i -lt "${2:-1000}" ]; do
		{ echo "$i"; cat /tmp/k; } > "$D/cfg.new" && mv "$D/cfg.new" "$D/cfg" || { fail "rewrite $i"; break; }
		i=$((i + 1))
	done
	t1=$(up)
	[ "$(head -n 1 "$D/cfg")" = "$((i - 1))" ] || fail "the last rewrite is not there"
	echo "$i rewrites, uptime $t0 to $t1"
	;;
loop)
	mkdir -p "$D/c"; rm -f "$D"/c/*.tmp
	max=-1
	for f in "$D"/c/f*; do [ -f "$f" ] || continue; i=${f##*/f}; [ "$i" -gt "$max" ] && max=$i; done
	i=$((max + 1))
	while :; do
		dd if=/dev/urandom of=/tmp/p bs=$((1500 + i % 7 * 300)) count=1 2> /dev/null
		{ sha256sum < /tmp/p | cut -c1-64; cat /tmp/p; } > "$D/c/t.tmp" && mv "$D/c/t.tmp" "$D/c/f$i" || { echo "FAIL write $i"; break; }
		echo "DONE $i"
		[ $i -ge 200 ] && rm -f "$D/c/f$((i - 200))"
		i=$((i + 1))
	done
	;;
clean)
	rm -rf "$D/t" "$D/c" "$D/cfg" "$D/cfg.new"
	;;
*)
	echo "usage: data-accept.sh files | check | fill | rewrites <n> | loop | clean"; exit 2
	;;
esac
[ $F = 0 ] && echo "ok" || echo "FAILED: $F"
[ $F = 0 ]
