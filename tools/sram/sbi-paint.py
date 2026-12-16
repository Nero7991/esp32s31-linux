#!/usr/bin/env python3
"""How much of its RW memory OpenSBI uses, measured in the emulator.

Usage: sbi-paint.py --work DIR [--out NAME] [--fw-end HEX] [--extra SECONDS]

Boots the images of src/NAME (scripts/emu-boot.py, with esp-emu's gdb stub and --hold),
halts at the reset vector, fills FW_END..0x2f030000 with the word 0x3cc35aa5 through gdb,
lets the boot run to the shell plus --extra seconds, interrupts, dumps
0x2f020000..0x2f030000 to DIR/sbi-rw.bin and prints what sbi-ram.py makes of it: the
depth of each hart stack, the scratch areas, and OpenSBI's heap from its own lists
(global_hpctrl). FW_END is OpenSBI's _fw_end (default: read from the output's
fw_dynamic.elf); everything below it is code, data and bss, which the SPL loads and
OpenSBI clears.

Record: docs/perf/2026-12-16_sram-for-radio-heap.md.
"""
import argparse
import glob
import os
import signal
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GDB = glob.glob(os.path.expanduser(
    "~/.espressif/tools/riscv32-esp-elf-gdb/*/riscv32-esp-elf-gdb/bin/riscv32-esp-elf-gdb-no-python"))
END = 0x2f030000
PAT = struct.pack("<I", 0x3cc35aa5)

ap = argparse.ArgumentParser()
ap.add_argument("--work", required=True)
ap.add_argument("--out", default="out-radio-32m-pinned")
ap.add_argument("--fw-end")
ap.add_argument("--extra", type=int, default=30)
ap.add_argument("--gdb-port", type=int, default=3334)
ap.add_argument("--uart-port", type=int, default=5598)
args = ap.parse_args()
if not GDB:
    sys.exit("riscv32-esp-elf-gdb not found under ~/.espressif")
out = os.path.join(ROOT, "src", args.out)
elf = glob.glob(os.path.join(out, "build/opensbi-*/build/platform/generic/firmware/fw_dynamic.elf"))[0]
nm = glob.glob(os.path.join(out, "host/bin/*-nm"))[0]
syms = {}
for line in subprocess.run([nm, elf], capture_output=True, text=True, check=True).stdout.splitlines():
    f = line.split()
    if len(f) == 3:
        syms[f[2]] = int(f[0], 16)
fw_end = int(args.fw_end, 16) if args.fw_end else syms["_fw_end"]
os.makedirs(args.work, exist_ok=True)
for f in ("stop", "sbi-rw.bin"):
    if os.path.exists(os.path.join(args.work, f)):
        os.remove(os.path.join(args.work, f))
paint = os.path.join(args.work, "paint.bin")
open(paint, "wb").write(PAT * ((END - fw_end) // 4))

emu = subprocess.Popen([sys.executable, os.path.join(ROOT, "scripts/emu-boot.py"), "--work", args.work,
                        "--out", args.out, "--timeout", "900", "--uart-port", str(args.uart_port),
                        "--emu-arg=--gdb", "--emu-arg=%d" % args.gdb_port, "--emu-arg=--gdb-halt", "--hold"])
time.sleep(8)
g = subprocess.Popen([GDB[0], "-q", "-nx", elf], stdin=subprocess.PIPE,
                     stdout=open(os.path.join(args.work, "gdb.log"), "w"), stderr=subprocess.STDOUT, text=True)


def cmd(c):
    g.stdin.write(c + "\n")
    g.stdin.flush()


cmd("set pagination off")
cmd("set confirm off")
cmd("target remote :%d" % args.gdb_port)
cmd("restore %s binary 0x%x" % (paint, fw_end))
cmd("continue")
log = os.path.join(args.work, "emu.log")
t0 = time.time()
while time.time() - t0 < 800:
    time.sleep(1)
    if os.path.exists(log) and b"EMUBOOT DONE" in open(log, "rb").read():
        break
time.sleep(args.extra)
g.send_signal(signal.SIGINT)
time.sleep(2)
cmd("dump binary memory %s 0x2f020000 0x%x" % (os.path.join(args.work, "sbi-rw.bin"), END))
cmd("detach")
cmd("quit")
g.wait(timeout=60)
open(os.path.join(args.work, "stop"), "w").close()
emu.wait(timeout=120)
subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "sbi-ram.py"),
                os.path.join(args.work, "sbi-rw.bin"), "%x" % syms["global_hpctrl"], "%x" % fw_end])
