#!/usr/bin/env python3
"""sbi-ram.py <dump of 0x2f020000..0x2f030000> <address of global_hpctrl, hex> [_fw_end, hex]

What OpenSBI used of its RW memory, from a dump made by sbi-paint.py: the area from _fw_end
up was painted with a5 5a c3 3c before OpenSBI ran. Assumes two harts with 8 KiB hart areas
(4 KiB scratch on top of 4 KiB stack each, hart index 0 the upper one) between _fw_end and
the heap. The heap comes from OpenSBI's own lists. Record:
docs/perf/2026-12-16_sram-for-radio-heap.md."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
BASE = 0x2f020000
PAT = b'\xa5\x5a\xc3\x3c'
def w(a): return struct.unpack_from('<I', d, a - BASE)[0]
def painted(a): return d[a - BASE:a - BASE + 4] == PAT
FE = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x2f024000
for name, lo, hi in (("hart index 1 stack", FE, FE + 0x1000), ("hart index 0 stack", FE + 0x2000, FE + 0x3000)):
    a = lo
    while a < hi and painted(a): a += 4
    print("%s %08x..%08x: lowest written word %08x, depth %d of %d bytes" % (name, lo, hi, a, hi - a, hi - lo))
for name, lo, hi in (("hart index 1 scratch", FE + 0x1000, FE + 0x2000), ("hart index 0 scratch", FE + 0x3000, FE + 0x4000)):
    a = hi - 4
    while a >= lo and painted(a): a -= 4
    print("%s %08x..%08x: highest written word %08x, %d of %d bytes" % (name, lo, hi, a, a + 4 - lo, hi - lo))
hp = int(sys.argv[2], 16)
f = struct.unpack_from('<11I', d, hp - BASE)
base, size, hkb, hks = f[1:5]
lists = {"free_node": (hp + 20, f[5]), "free_space": (hp + 28, f[7]), "used_space": (hp + 36, f[9])}
print("heap base %08x size %d, housekeeping %08x %d bytes (%d nodes)" % (base, size, hkb, hks, hks // 16))
tot = {}
for name, (head, first) in lists.items():
    n, a, items = 0, first, []
    while a != head and n < 1000:
        nx, pv, addr, sz = struct.unpack_from('<4I', d, a - BASE)
        items.append((addr, sz)); a = nx; n += 1
    tot[name] = items
    if name != "free_node":
        print("%s: %d nodes, %d bytes" % (name, n, sum(s for _, s in items)))
        for addr, sz in sorted(items):
            print("   %08x %6d" % (addr, sz))
    else:
        print("free_node: %d unused list nodes" % n)
hi = max(a + s for a, s in tot["used_space"]) if tot["used_space"] else base
print("highest used heap byte: %08x (%d bytes above heap base, %d below heap end)" % (hi, hi - base, base + size - hi))
# painted words inside the heap that are still paint (never written)
pw = sum(1 for a in range(base, base + size, 4) if painted(a))
print("heap words still painted: %d of %d" % (pw, size // 4))
lo = base + size
pw = sum(1 for a in range(lo, BASE + len(d), 4) if painted(a))
print("%08x..%08x (above the heap) words still painted: %d of %d" % (lo, BASE + len(d), pw, (BASE + len(d) - lo) // 4))
