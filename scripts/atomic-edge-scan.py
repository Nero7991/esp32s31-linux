#!/usr/bin/env python3
"""List atomic instructions that sit just before a page boundary.

Usage: atomic-edge-scan.py [--page SIZE] [--margin BYTES] [--objdump PATH] [--quiet] ELF...

On the ESP32-S31 (chip revision v0.0) an AMO or an LR/SC pair is not atomic against
the other hart when the instruction prefetch behind it runs into a page that needs
a page-table walk (docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md, section
of 2026-12-14). Measured: amoadd.w starting 4 to 16 bytes before the boundary loses
the other hart's update, 2 and 20 bytes do not; sc.w starting 2 to 12 bytes before
it, 14 does not. This script prints every lr.w, sc.w and amo*.w whose first byte is
at most --margin bytes (default 18) before a multiple of --page.

--page 4096      user space, and a kernel whose text is mapped with 4 KiB pages
--page 0x400000  a kernel whose text is mapped with Sv32 megapages (XIP, and
                 non-XIP since the megapage linear mapping): only the megapage
                 boundaries inside the text count

Exit status 1 if anything was found (0 with --quiet, which only prints totals).
"""
import argparse
import re
import shutil
import subprocess
import sys

ap = argparse.ArgumentParser()
ap.add_argument("--page", default="4096")
ap.add_argument("--margin", type=int, default=18)
ap.add_argument("--objdump", default=None)
ap.add_argument("--quiet", action="store_true")
ap.add_argument("elf", nargs="+")
args = ap.parse_args()
page = int(args.page, 0)
objdump = args.objdump or shutil.which("riscv64-esp-linux-musl-objdump") or \
    shutil.which("riscv64-linux-gnu-objdump") or "objdump"

sym = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
found = 0
for elf in args.elf:
    p = subprocess.run([objdump, "-d", "--no-show-raw-insn", elf], stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL, text=True, errors="replace")
    if p.returncode:
        continue
    total = 0
    hits = []
    cur = "?"
    for line in p.stdout.splitlines():
        m = sym.match(line)
        if m:
            cur = m.group(2)
            continue
        m = re.match(r"^\s*([0-9a-f]+):\s+((?:lr|sc|amo[a-z]+)\.w\S*)\s", line)
        if not m:
            continue
        total += 1
        addr = int(m.group(1), 16)
        dist = page - (addr % page)
        if dist <= args.margin:
            hits.append((addr, dist, m.group(2), cur))
    found += len(hits)
    if hits or not args.quiet:
        print(f"{elf}: {total} atomic instructions, {len(hits)} within {args.margin} bytes "
              f"before a 0x{page:x} boundary")
    if not args.quiet:
        for addr, dist, name, fn in hits:
            print(f"  {addr:08x}  {dist:2d} bytes before the boundary  {name:14s} in {fn}")
if args.quiet:
    print(f"total: {found}")
    sys.exit(0)
sys.exit(1 if found else 0)
