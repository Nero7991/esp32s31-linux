#!/usr/bin/env python3
"""Compare flash dumps of the board (esptool read-flash 0 0x2000000) outside the scratch
sector of flash write stage 1, and print the checksums that tools/storage/wincrc.py prints
on the board for the same ranges.

  dumpcmp.py <dump>                       checksums of one dump
  dumpcmp.py <before> <after> [--scratch 0x1e00000] [--ignore 0x500000:0x700000 ...]

With two dumps: every differing byte outside the scratch sector (and outside the ranges
given with --ignore, for a slot that was rewritten with esptool on purpose) is an error.
Exit status 0 only if there is none. The dumps hold the Wi-Fi credentials: keep them in
out/backup/ (gitignored) and nowhere else.
"""
import argparse
import hashlib
import sys
import zlib

END = 0x2000000


def ranges(scratch):
    return [("unmapped start (SPL)", 0x0, 0x100000), ("boot FIT slot", 0x100000, 0x300000),
            ("device tree slot", 0x300000, 0x500000), ("kernel slot", 0x500000, 0xc00000),
            ("root filesystem slot", 0xc00000, 0x1c00000),
            ("storage below scratch", 0x1c00000, scratch),
            ("storage above scratch", scratch + 0x1000, END),
            ("scratch sector", scratch, scratch + 0x1000)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump", nargs="+")
    ap.add_argument("--scratch", type=lambda s: int(s, 16), default=0x1e00000)
    ap.add_argument("--ignore", action="append", default=[], metavar="START:LENGTH")
    a = ap.parse_args()
    data = []
    for path in a.dump[:2]:
        d = open(path, "rb").read()
        if len(d) != END:
            sys.exit("%s: %d bytes, expected %d" % (path, len(d), END))
        data.append(d)
        print(path)
        for name, s, e in ranges(a.scratch):
            print("flash %07x..%07x %-22s crc32 %08x sha256 %s" % (
                s, e - 1, name, zlib.crc32(d[s:e]), hashlib.sha256(d[s:e]).hexdigest()[:16]))
    if len(data) < 2:
        return 0
    skip = [(a.scratch, a.scratch + 0x1000)]
    for spec in a.ignore:
        s, n = (int(x, 16) for x in spec.split(":"))
        skip.append((s, s + n))
    before, after = data
    bad, first, last = 0, None, None
    for blk in range(0, END, 0x1000):
        if before[blk:blk + 0x1000] == after[blk:blk + 0x1000]:
            continue
        for i in range(blk, blk + 0x1000):
            if before[i] != after[i] and not any(s <= i < e for s, e in skip):
                bad += 1
                first = i if first is None else first
                last = i
    changed = sum(1 for i in range(a.scratch, a.scratch + 0x1000) if before[i] != after[i])
    print("scratch sector %07x: %d bytes differ" % (a.scratch, changed))
    if bad:
        print("OUTSIDE the scratch sector: %d bytes differ, first %07x, last %07x" % (bad, first, last))
        return 1
    print("outside the scratch sector%s: identical" % (" and the ignored ranges" if a.ignore else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
