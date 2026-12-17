#!/usr/bin/env python3
"""Boot the images of a Buildroot output in the emulator, up to init and the shell.

Usage: emu-boot.py --work DIR [--out NAME] [--kernel FILE] [--job-extra FILE] [--timeout SECONDS]
                   [--emu-arg ARG ...] [--hold]

Takes SPL, boot FIT (OpenSBI and U-Boot), device tree and kernel from
src/NAME/images (default out-radio-32m-pinned, the output of
scripts/build-radio-32m.sh) at the offsets of its flash_args and puts them into a
16 MB image for esp-emu. The emulator models a 16 MB flash, so the root filesystem
cannot be the image's own when that is larger than 4 MiB: this script packs the
target tree of the same output again without CPython and the libraries only it uses
(OpenSSL, SQLite), without the Wi-Fi settings and the SSH keys, and with one more job in inittab that prints what the test looks for.
The emulator's console takes no input.

--kernel puts FILE into the kernel slot instead of the output's own kernel image (a
kernel built outside the output, e.g. docs/power/2026-12-17_stage3-idle-freq-prep.md).
--job-extra appends the shell lines of FILE to the job, before its last line; their
output goes to the console log, and lines that start with EMUBOOT are printed.

Passes when the job has printed its last line and a shell was started on ttyGS1.
Prints the lines of interest; the logs are DIR/emu.log (USB Serial/JTAG console) and
DIR/emu-uart.log (UART0: SPL, OpenSBI, U-Boot, start of the kernel).

What this does not test: the flash above 16 MB (the SPL takes its "16 MB part" path
here), the storage window (it lies above 16 MB), the radio (not modelled; the
Bluetooth controller task of the board's kernel spins on one CPU in the emulator),
and the files left out of the root filesystem.
"""
import argparse
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EMU = os.path.join(ROOT, "src/esp-emu/esp-emu-1.5.0-x86_64-unknown-linux-gnu/esp-emu")
SIZE, ROOT_SLOT = 0x1000000, 0x400000
LEAVE_OUT = ("etc/s31wifi.conf", "etc/dropbear_host_key", "root/.ssh")
JOB = """#!/bin/sh
exec > /dev/console 2>&1
sleep 2
echo "EMUBOOT version: $(cat /proc/version)"
echo "EMUBOOT cmdline: $(cat /proc/cmdline)"
echo "EMUBOOT cpus: $(grep -c ^processor /proc/cpuinfo)"
echo "EMUBOOT mem: $(grep MemTotal /proc/meminfo)"
echo "EMUBOOT root: $(grep ' / ' /proc/mounts)"
sed 's/^/EMUBOOT mtd: /' /proc/mtd
grep -E '^(sbi|write|mtd):' /proc/s31flash 2> /dev/null | sed 's/^/EMUBOOT s31flash: /'
echo "EMUBOOT data: $(cat /run/s31data.status 2> /dev/null)"
echo "EMUBOOT wlan0: $(ip link show wlan0 > /dev/null 2>&1 && echo present || echo absent)"
dmesg | grep "s31radio: mem:" | sed 's/^/EMUBOOT radio heap: /'
ps | sed 's/^/EMUBOOT-ps: /'
echo "EMUBOOT shells: $(ps | grep -c '/bin/sh --$')"
@EXTRA@
echo "EMUBOOT DONE"
"""

ap = argparse.ArgumentParser()
ap.add_argument("--work", required=True)
ap.add_argument("--out", default="out-radio-32m-pinned")
ap.add_argument("--kernel", help="file for the kernel slot instead of the output's kernel image")
ap.add_argument("--job-extra", help="file with shell lines appended to the job")
ap.add_argument("--timeout", type=int, default=600)
ap.add_argument("--uart-port", type=int, default=5597)
ap.add_argument("--emu-arg", action="append", default=[],
                help="extra esp-emu argument, repeatable (e.g. --emu-arg=--gdb --emu-arg=3333)")
ap.add_argument("--hold", action="store_true",
                help="after the job, keep the emulator running until WORK/stop exists "
                     "(for a debugger attached with --emu-arg=--gdb)")
args = ap.parse_args()
OUT = os.path.join(ROOT, "src", args.out)
IMG = os.path.join(OUT, "images")
os.makedirs(args.work, exist_ok=True)

image = bytearray(b"\xff" * SIZE)
rootfs_off = None
for line in open(os.path.join(IMG, "flash_args")):
    f = line.split()
    if len(f) != 2 or not f[0].startswith("0x"):
        continue
    off = int(f[0], 16)
    if f[1] == "rootfs.cramfs":
        rootfs_off = off
        continue
    name = os.path.join(IMG, f[1])
    if args.kernel and f[1] in ("fit_kernel.itb", "xipImage"):
        name = args.kernel
    data = open(name, "rb").read()
    image[off:off + len(data)] = data
    print("0x%06x %8d %s" % (off, len(data), name if name != os.path.join(IMG, f[1]) else f[1]))
assert rootfs_off is not None and rootfs_off + ROOT_SLOT <= SIZE

tree = os.path.join(args.work, "rootfs")
shutil.rmtree(tree, ignore_errors=True)
shutil.copytree(os.path.join(OUT, "target"), tree, symlinks=True)
for f in LEAVE_OUT:
    p = os.path.join(tree, f)
    if os.path.isdir(p):
        shutil.rmtree(p)
    elif os.path.exists(p):
        os.remove(p)
for d in os.listdir(os.path.join(tree, "usr/lib")):
    if d.startswith(("python3", "libpython3", "libcrypto", "libssl", "libsqlite3", "ossl-modules",
                     "engines-")):
        p = os.path.join(tree, "usr/lib", d)
        shutil.rmtree(p) if os.path.isdir(p) and not os.path.islink(p) else os.remove(p)
for d in os.listdir(os.path.join(tree, "usr/bin")):
    if d.startswith(("python", "sqlite3", "openssl", "c_rehash")):
        os.remove(os.path.join(tree, "usr/bin", d))
# Buildroot's marker file says the tree is not a root filesystem; it is not in the image.
if os.path.exists(os.path.join(tree, "THIS_IS_NOT_YOUR_ROOT_FILESYSTEM")):
    os.remove(os.path.join(tree, "THIS_IS_NOT_YOUR_ROOT_FILESYSTEM"))
with open(os.path.join(tree, "usr/bin/s31emuboot"), "w") as f:
    f.write(JOB.replace("@EXTRA@", open(args.job_extra).read() if args.job_extra else ""))
os.chmod(os.path.join(tree, "usr/bin/s31emuboot"), 0o755)
with open(os.path.join(tree, "etc/inittab"), "a") as f:
    f.write("::once:/usr/bin/s31emuboot\n")
cramfs = os.path.join(args.work, "rootfs-emu.cramfs")
subprocess.run([os.path.join(OUT, "host/bin/fakeroot"), "--", "sh", "-c",
                'chown -R 0:0 "$1" && "$2" -L -q -n rootfs "$1" "$3"', "sh", tree,
                os.path.join(OUT, "host/bin/mkcramfs"), cramfs], check=True,
               stdout=subprocess.DEVNULL)
data = open(cramfs, "rb").read()
assert len(data) <= ROOT_SLOT, "root filesystem for the emulator too large: %d" % len(data)
image[rootfs_off:rootfs_off + len(data)] = data
print("0x%06x %8d rootfs-emu.cramfs (target tree without CPython, OpenSSL, SQLite and settings)" % (rootfs_off, len(data)))
flash = os.path.join(args.work, "emu-flash.bin")
open(flash, "wb").write(image)

# Two logs: the USB Serial/JTAG console (kernel and user space) on stdout, and UART0
# (SPL, OpenSBI, U-Boot and the kernel's first console) through a TCP bridge.
log = os.path.join(args.work, "emu.log")
uartlog = os.path.join(args.work, "emu-uart.log")


def uart_reader():
    for _ in range(100):
        try:
            c = socket.create_connection(("127.0.0.1", args.uart_port), timeout=1)
            break
        except OSError:
            time.sleep(0.05)
    else:
        return
    c.settimeout(None)
    with open(uartlog, "wb") as f:
        while True:
            try:
                d = c.recv(4096)
            except OSError:
                break
            if not d:
                break
            f.write(d)
            f.flush()


open(uartlog, "wb").close()
with open(log, "wb") as lf:
    p = subprocess.Popen([EMU, "--chip", "esp32s31", "--firmware", flash, "--psram-size", "32M",
                          "--console", "usb-jtag", "--uart-tcp", "127.0.0.1:%d" % args.uart_port,
                          "--timeout", "%ds" % args.timeout] + args.emu_arg,
                         stdin=subprocess.PIPE, stdout=lf, stderr=subprocess.STDOUT)
    threading.Thread(target=uart_reader, daemon=True).start()
    t0 = time.time()
    try:
        while p.poll() is None and time.time() - t0 < args.timeout:
            time.sleep(0.5)
            if b"EMUBOOT DONE" in open(log, "rb").read():
                time.sleep(2)
                while args.hold and not os.path.exists(os.path.join(args.work, "stop")) \
                        and time.time() - t0 < args.timeout:
                    time.sleep(0.5)
                break
    finally:
        p.send_signal(signal.SIGKILL)
        p.wait()
text = open(uartlog, errors="replace").read() + open(log, errors="replace").read()
for line in text.splitlines():
    if re.search(r"U-Boot SPL|flash-4b|flash-qio|OpenSBI|U-Boot 20|Linux version|EMUBOOT|"
                 r"Kernel panic|Unable to handle|Oops|s31flash|Run /sbin/init|jffs2", line) and "EMUBOOT-ps" not in line:
        print("  " + line.strip()[:200])
ok = "EMUBOOT DONE" in text and not re.search(r"Kernel panic|Unable to handle|Oops", text)
m = re.search(r"EMUBOOT shells: (\d+)", text)
ok = ok and m is not None and int(m.group(1)) >= 1
print("emulator boot: %s (%.0f s, logs %s and %s)"
      % ("PASS" if ok else "FAIL", time.time() - t0, log, uartlog))
sys.exit(0 if ok else 1)
