#!/usr/bin/env python3
# Runs on the board (python3 is in the 32 MB image). Checksums of the mapped flash window
# (flash 0x100000..0x1ffffff at 0x40000000), read through /dev/mem, read only, in the ranges that stage 1 must not change. The scratch sector is
# left out and printed separately. tools/storage/dumpcmp.py prints the same lines from an
# esptool dump. Usage: wincrc.py [scratch offset, hex]
import mmap, os, sys, zlib, hashlib
MAP_BASE, MAP_OFF, END = 0x40000000, 0x100000, 0x2000000
scratch = int(sys.argv[1], 16) if len(sys.argv) > 1 else 0x1e00000
ranges = [("boot FIT slot", 0x100000, 0x300000), ("device tree slot", 0x300000, 0x500000),
          ("kernel slot", 0x500000, 0xc00000), ("root filesystem slot", 0xc00000, 0x1c00000),
          ("storage below scratch", 0x1c00000, scratch),
          ("storage above scratch", scratch + 0x1000, END),
          ("scratch sector", scratch, scratch + 0x1000)]
fd = os.open("/dev/mem", os.O_RDONLY)
for name, a, b in ranges:
    crc, h, pos = 0, hashlib.sha256(), a
    while pos < b:
        n = min(0x100000, b - pos)
        m = mmap.mmap(fd, n, mmap.MAP_SHARED, mmap.PROT_READ, offset=MAP_BASE + pos - MAP_OFF)
        d = m[:]; m.close()
        crc = zlib.crc32(d, crc); h.update(d); pos += n
    print("flash %07x..%07x %-22s crc32 %08x sha256 %s" % (a, b - 1, name, crc, h.hexdigest()[:16]))
