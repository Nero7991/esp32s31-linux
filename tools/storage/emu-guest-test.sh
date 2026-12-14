#!/bin/sh
# Runs inside the emulator, from inittab, as the only job of a test root
# filesystem that tools/storage/emu-stage2.py builds. The emulator's console
# takes no input, so the phase comes from /etc/emuphase:
#   A    raw MTD tests, then JFFS2 on the erased region: files, remount, fill,
#        rewrites
#   B    mount what the previous run left, check it, then write numbered files
#        for ever; the host takes a copy of the flash at some moment and kills
#        the emulator (a power cut between two 64-byte programs), and the next
#        run of this phase checks what is there
#   C    as B, with a file of 1100 KiB added first, so that the filesystem is
#        nearly full and every few files written make the garbage collector
#        move data and erase a block
#   D    the boot chain was put back to one that accepts a single sector: a
#        filesystem that is there must come up read only and unchanged
# Never part of a board image. The MTD device is 1.5 MiB here (the emulator's
# flash ends at 16 MB; the test build of OpenSBI puts the window at 0x180000).
exec > /dev/console 2>&1
P=$(cat /etc/emuphase)
F=0
say() { echo "EMUTEST $*"; }
fail() { say "FAIL $*"; F=$((F + 1)); }
up() { cut -d' ' -f1 /proc/uptime; }
stat() { grep -E "^write: range|^write: interrupts|^mtd:" /proc/s31flash; }
memline() { grep -E "^(MemFree|MemAvailable|Slab|SUnreclaim|VmallocUsed):" /proc/meminfo | tr -s ' \n' ' '; echo; }
checkcut() {
	# Every file in /data/c must hold the checksum of its own payload.
	n=0; bad=0; max=-1
	for f in /data/c/f*; do
		[ -f "$f" ] || continue
		n=$((n + 1))
		i=${f##*/f}
		[ "$i" -gt "$max" ] && max=$i
		want=$(head -n 1 "$f")
		have=$(tail -n +2 "$f" | sha256sum | cut -c1-64)
		[ "$want" = "$have" ] || { bad=$((bad + 1)); say "bad file $f"; }
	done
	say "CUTCHECK files $n max $max bad $bad tmp $(ls /data/c/*.tmp 2> /dev/null | wc -l)"
}

sleep 8
say "phase $P start, kernel $(uname -v)"
dmesg | grep -E "s31flash|mtd" | grep -v selftest
cat /proc/mtd
D=$(s31mtd dev) || { say "FAIL no device"; say "PHASE $P DONE fails 1"; exit 0; }
s31mtd info

case "$P" in
A)
	c=$(s31mtd classify); [ "$c" = erased ] || fail "fresh region classified $c"
	say "raw: fill and verify at the start, at the end, and unaligned across pages"
	s31mtd fill 0 3000 11 && s31mtd verify 0 3000 11 || fail "fill start"
	s31mtd fill 17ff00 100 12 && s31mtd verify 17ff00 100 12 || fail "fill end"
	s31mtd fill 40fd 20a 13 && s31mtd verify 40fd 20a 13 || fail "fill unaligned"
	s31mtd blank 3000 10fd || fail "bytes below the unaligned write changed"
	s31mtd blank 4307 cf9 || fail "bytes above the unaligned write changed"
	say "raw: dd of 40 KiB of random data at 64 KiB, read back"
	dd if=/dev/urandom of=/tmp/r.bin bs=1024 count=40 2> /dev/null
	dd if=/tmp/r.bin of="$D" bs=4096 seek=16 2> /dev/null || fail "dd write"
	dd if="$D" of=/tmp/b.bin bs=4096 skip=16 count=10 2> /dev/null
	cmp /tmp/r.bin /tmp/b.bin || fail "dd compare"
	say "raw: a second write can only clear bits (0f then f0 gives 00)"
	printf '\017' | dd of="$D" bs=1 seek=$((0x30000)) 2> /dev/null
	printf '\360' | dd of="$D" bs=1 seek=$((0x30000)) 2> /dev/null
	v=$(dd if="$D" bs=1 skip=$((0x30000)) count=1 2> /dev/null | hexdump -e '1/1 "%02x"')
	[ "$v" = 00 ] || fail "second write gave $v"
	say "raw: a write past the end of the device must fail"
	dd if=/tmp/r.bin of="$D" bs=4096 seek=384 count=1 2> /dev/null && fail "write past the end accepted"
	say "raw: erase three blocks, the block after them must keep its data"
	s31mtd erase 0 3000 && s31mtd blank 0 3000 || fail "erase"
	s31mtd verify 40fd 20a 13 || fail "erase touched the next block"
	say "/proc commands: outside the window refused by OpenSBI, cycle needs a named sector"
	echo "erase 17f000" > /proc/s31flash && fail "erase below the window accepted"
	echo "erase 300000" > /proc/s31flash && fail "erase above the window accepted"
	echo "erase c00000" > /proc/s31flash && fail "erase of the root filesystem accepted"
	echo "program 500000 16 1" > /proc/s31flash && fail "program of the kernel accepted"
	echo "program 2fffff 2 1" > /proc/s31flash && fail "program across the end accepted"
	echo "cycle 1" > /proc/s31flash && fail "cycle without a sector accepted"
	echo "cycle 2 3 77 181000" > /proc/s31flash || fail "cycle on a named sector"
	say "raw: whole device erased with flash_eraseall, filled, verified"
	t0=$(up); flash_eraseall "$D" > /dev/null 2>&1 || fail "flash_eraseall"; t1=$(up)
	s31mtd blank 0 180000 || fail "not blank after flash_eraseall"
	t2=$(up); s31mtd fill 0 180000 21 || fail "fill all"; t3=$(up)
	s31mtd verify 0 180000 21 || fail "verify all"; t4=$(up)
	say "times (emulated): eraseall $t0..$t1 fill $t2..$t3 verify $t3..$t4"
	stat
	say "unknown data in the region: s31data must not mount and must not erase"
	c=$(s31mtd classify); [ "$c" = unknown ] || fail "random data classified $c"
	/usr/bin/s31data; cat /run/s31data.status
	grep -q " /data jffs2 " /proc/mounts && fail "mounted over unknown data"
	s31mtd verify 0 180000 21 || fail "unknown data was changed"
	s31mtd erase-used || fail "erase-used"
	c=$(s31mtd classify); [ "$c" = erased ] || fail "after erase-used: $c"

	say "JFFS2: first mount of the erased region"
	echo reset > /proc/s31flash
	say "memory before: $(memline)"
	t0=$(up); /usr/bin/s31data; t1=$(up)
	say "s31data $t0..$t1: $(cat /run/s31data.status)"
	grep " /data " /proc/mounts || fail "not mounted"
	[ "$(cat /data/boots)" = 1 ] || fail "boot counter $(cat /data/boots)"
	echo "erase 181000" > /proc/s31flash && fail "/proc erase accepted while mounted"
	# JFFS2 erases every block once and writes a clean marker: wait for it.
	last=-1; n=0
	while :; do
		e=$(sed -n 's/.*erases [0-9]* (\([0-9]*\) sectors).*/\1/p' /proc/s31flash)
		[ "$e" = "$last" ] && n=$((n + 1)) || n=0
		[ $n -ge 3 ] && break
		last=$e; sleep 1
	done
	say "background erase settled at $(up): $e sectors"
	df -k /data | tail -n 1
	say "memory mounted: $(memline)"
	dmesg | grep -i jffs2
	stat

	say "JFFS2: files"
	cd /data
	dd if=/dev/urandom of=a.bin bs=1024 count=1 2> /dev/null
	dd if=/dev/urandom of=b.bin bs=1024 count=100 2> /dev/null
	i=0; while [ $i -lt 100 ]; do echo "file $i $(up)" > s$i; i=$((i + 1)); done
	mkdir d && mv s7 d/renamed && rm s8 && echo more >> s9 || fail "rename, delete, append"
	dd if=/dev/urandom of=b.bin bs=1024 count=50 2> /dev/null
	ln -s a.bin link
	sha256sum a.bin b.bin s* d/renamed > /tmp/sums && cp /tmp/sums /data/sums
	cd /
	umount /data || fail "umount"
	t0=$(up); mount -t jffs2 -o noatime mtd:data /data || fail "second mount"; t1=$(up)
	say "mount with files $t0..$t1"
	(cd /data && sha256sum -c sums > /tmp/c.out 2>&1) || { fail "checksums after remount"; grep -v ": OK" /tmp/c.out; }
	[ "$(readlink /data/link)" = a.bin ] || fail "symlink"
	[ -e /data/s8 ] && fail "deleted file is back"

	say "JFFS2: fill until no space, delete, twice (garbage collection)"
	for r in 1 2; do
		i=0
		while dd if=/dev/urandom of=/data/fill$i bs=1024 count=32 2> /dev/null; do i=$((i + 1)); done
		say "round $r: $i files of 32 KiB fitted, then: $(df -k /data | tail -n 1)"
		rm -f /data/fill*
	done
	(cd /data && sha256sum -c sums > /tmp/c.out 2>&1) || { fail "checksums after the fill rounds"; grep -v ": OK" /tmp/c.out; }
	say "JFFS2: 300 rewrites of a 1 KiB file by rename"
	dd if=/dev/urandom of=/tmp/k bs=1024 count=1 2> /dev/null
	t0=$(up); i=0
	while [ $i -lt 300 ]; do
		{ echo "$i"; cat /tmp/k; } > /data/cfg.new && mv /data/cfg.new /data/cfg || { fail "rewrite $i"; break; }
		i=$((i + 1))
	done
	t1=$(up)
	[ "$(head -n 1 /data/cfg)" = 299 ] || fail "last rewrite not there"
	say "rewrites $t0..$t1"
	(cd /data && sha256sum -c sums > /tmp/c.out 2>&1) || { fail "checksums after the rewrites"; grep -v ": OK" /tmp/c.out; }
	mkdir -p /data/c
	umount /data || fail "umount"
	mount -t jffs2 -o noatime mtd:data /data || fail "third mount"
	(cd /data && sha256sum -c sums > /tmp/c.out 2>&1) || { fail "checksums after the third mount"; grep -v ": OK" /tmp/c.out; }
	df -k /data | tail -n 1
	stat
	dmesg | grep -i -E "jffs2|s31data|s31flash: (erase|program|sector)" | tail -n 20
	sync
	;;
B|C)
	t0=$(up); /usr/bin/s31data; t1=$(up)
	say "s31data $t0..$t1: $(cat /run/s31data.status)"
	grep -q " /data jffs2 " /proc/mounts || fail "not mounted"
	dmesg | grep -i jffs2 | tail -n 12
	(cd /data && sha256sum -c sums > /tmp/c.out 2>&1) || { fail "checksums of phase A"; grep -v ": OK" /tmp/c.out | head; }
	checkcut
	[ "$bad" = 0 ] || fail "$bad damaged files"
	if [ "$P" = C ]; then
		if [ ! -f /data/ballast.sha ]; then
			rm -f /data/ballast
			dd if=/dev/urandom of=/data/ballast bs=1024 count=1100 2> /dev/null || fail "ballast"
			sha256sum < /data/ballast > /data/ballast.new && mv /data/ballast.new /data/ballast.sha
			say "ballast written"
		fi
		[ "$(sha256sum < /data/ballast)" = "$(cat /data/ballast.sha)" ] || fail "ballast damaged"
		df -k /data | tail -n 1
		grep -E "^mtd: reads" /proc/s31flash
	fi
	rm -f /data/c/*.tmp
	say "PHASE B CHECKED fails $F boots $(cat /data/boots)"
	i=$((max + 1))
	while :; do
		dd if=/dev/urandom of=/tmp/p bs=$((1500 + i % 7 * 300)) count=1 2> /dev/null
		{ sha256sum < /tmp/p | cut -c1-64; cat /tmp/p; } > /data/c/t.tmp && mv /data/c/t.tmp /data/c/f$i || { say "FAIL write $i"; break; }
		say "DONE $i erased $(sed -n 's/.*erases [0-9]* (\([0-9]*\) sectors).*/\1/p' /proc/s31flash)"
		# Keep the last 40: the deletions make the garbage collector erase.
		[ $i -ge 40 ] && rm -f /data/c/f$((i - 40))
		i=$((i + 1))
	done
	;;
D)
	grep -E "^OpenSBI|^write: range" /proc/s31flash
	/usr/bin/s31data; say "status: $(cat /run/s31data.status)"
	grep " /data jffs2 ro" /proc/mounts || fail "not mounted read only"
	(cd /data && sha256sum -c sums > /tmp/c.out 2>&1) || { fail "checksums of phase A"; grep -v ": OK" /tmp/c.out | head; }
	checkcut
	[ "$bad" = 0 ] || fail "$bad damaged files"
	echo x > /data/probe 2> /dev/null && fail "a write succeeded on the read-only mount"
	sleep 20
	grep -E "^write: range|^mtd:" /proc/s31flash
	e=$(sed -n 's/.*erases [0-9]* (\([0-9]*\) sectors).*refused by OpenSBI \([0-9]*\),.*/\1 \2/p' /proc/s31flash)
	[ "$e" = "0 0" ] || fail "the read-only mount erased or tried to write: sectors and refusals $e"
	dmesg | grep -i -E "jffs2|s31data|s31flash: (erase|program)" | tail -n 8
	umount /data || fail "umount"
	;;
esac
say "PHASE $P DONE fails $F"
