#!/usr/bin/env python3
"""symstack.py <System.map> <jtagcap output>: name the program counters and the
kernel text addresses found on each hart's stack (a scan, not an unwind)."""
import bisect, re, sys
syms = []
for l in open(sys.argv[1]):
    a, t, n = l.split()[:3]
    if t in "tTwW":
        syms.append((int(a, 16), n))
syms.sort()
addrs = [a for a, _ in syms]
def name(v):
    i = bisect.bisect_right(addrs, v) - 1
    if i < 0 or not (0xc0000000 <= v < 0xc0460000 or 0x2f040000 <= v < 0x2f050000):
        return None
    return "%s+0x%x" % (syms[i][1], v - syms[i][0])
for l in open(sys.argv[2]):
    l = l.rstrip()
    m = re.match(r"^(pc|ra|sepc|mepc) \(/32\): (0x[0-9a-f]+)", l)
    if m:
        print("%s %s %s" % (m.group(1), m.group(2), name(int(m.group(2), 16)) or ""))
        continue
    if l.startswith("####") or l.startswith("== ") or l.startswith("-- stack"):
        print(l); continue
    m = re.match(r"^0x(5[0-9a-f]{7}): (.*)", l)
    if m:
        base = int(m.group(1), 16)
        for i, w in enumerate(m.group(2).split()):
            n = name(int(w, 16))
            if n:
                print("   [%08x] %s %s" % (base + 4 * i + 0x70800000, w, n))
