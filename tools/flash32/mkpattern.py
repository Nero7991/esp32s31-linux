#!/usr/bin/env python3
"""Test pattern for a flash address: 16-byte records, each "S31F", its own flash
address (little endian) and 8 bytes of the MD5 of that address.

Usage: mkpattern.py <flash address> [length, default 0x10000] > file

Written with esptool to flash above 16 MB (docs/boot/2026-12-13_flash-32mb.md). Read
through the flash window on the board, flash address A is at 0x40000000 + A - 0x100000:
"devmem <that>" must give 0x46313353 and the next word the address A itself.
"""
import hashlib
import struct
import sys

base = int(sys.argv[1], 0)
length = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x10000
out = bytearray()
for addr in range(base, base + length, 16):
    word = struct.pack("<I", addr)
    out += b"S31F" + word + hashlib.md5(word).digest()[:8]
sys.stdout.buffer.write(bytes(out))
