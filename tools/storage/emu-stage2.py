#!/usr/bin/env python3
"""Stage 2 and 3 of the writable flash in the emulator: MTD device and JFFS2.

Usage: emu-stage2.py --work DIR --boot-fit TEST-ONLY.itb --kernel-image Image
                     [--cuts N] [--seed S]

The kernel Image must be a build of the board's kernel source with
CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y and nothing else changed: the emulator does not
model the radio, and the Bluetooth controller task that the board kernel starts at
boot spins on one CPU for ever there, which stalls RCU and with it every umount.

Builds a 16 MB emulator image from src/out-radio-nonxip (kernel, device tree, SPL),
a boot FIT that holds the TEST-ONLY OpenSBI of branch
esp32s31-zero/debug-flash-write-emu-stage2 (storage window at flash 0x180000, 1.5 MiB;
never for a board), and a test root filesystem: the target tree of src/out-radio-nonxip
with the busybox of src/out-radio-32m (it has flash_eraseall), without the Wi-Fi
settings and the SSH key, and with tools/storage/emu-guest-test.sh as the only job.

Phase A runs once. Then phase B runs --cuts + 1 times: each run checks what the
previous one left and writes files until this script copies the emulated flash
through the control channel at a random moment and kills the emulator. The copy is
the flash of the next run. A cut therefore falls between two flash commands, never
inside one: the emulator has no busy time.

Everything outside the storage window is compared with the first image after every
run. Logs: DIR/phaseA.log, DIR/cutN.log. Exit status 0 if nothing failed.
"""
import argparse
import os
import random
import re
import shutil
import signal
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
NX = os.path.join(ROOT, "src/out-radio-nonxip")
L32 = os.path.join(ROOT, "src/out-radio-32m")
EMU = os.path.join(ROOT, "src/esp-emu/esp-emu-1.5.0-x86_64-unknown-linux-gnu/esp-emu")
WIN = (0x180000, 0x180000)
FIT_OFF, DTB_OFF, KERNEL_OFF, ROOT_OFF, ROOT_SLOT = 0x100000, 0x300000, 0x500000, 0xC00000, 0x400000
PORT = 5599

ap = argparse.ArgumentParser()
ap.add_argument("--work", required=True)
ap.add_argument("--boot-fit", required=True)
ap.add_argument("--kernel-image", default=os.path.join(NX, "images/Image"))
ap.add_argument("--cuts", type=int, default=8)
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--timeout", type=int, default=900)
ap.add_argument("--start-from", help="flash copy of an earlier run: skip phase A")
ap.add_argument("--ballast", action="store_true",
                help="phase C in place of B: the filesystem nearly full")
ap.add_argument("--files", default="1:25", help="files written before a cut, MIN:MAX")
ap.add_argument("--downgrade-fit", help="boot FIT whose OpenSBI accepts one sector only: one "
                "more run with it at the end (phase D), /data must come up read only")
args = ap.parse_args()
os.makedirs(args.work, exist_ok=True)
rng = random.Random(args.seed)


def cramfs(phase):
    tree = os.path.join(args.work, "rootfs")
    shutil.rmtree(tree, ignore_errors=True)
    shutil.copytree(os.path.join(NX, "target"), tree, symlinks=True)
    for f in ("etc/s31wifi.conf", "etc/dropbear_host_key", "root/.ssh/authorized_keys"):
        if os.path.exists(os.path.join(tree, f)):
            os.remove(os.path.join(tree, f))
    shutil.copy(os.path.join(L32, "target/bin/busybox"), os.path.join(tree, "bin/busybox"))
    for a in ("flash_eraseall", "flashcp"):
        if not os.path.lexists(os.path.join(tree, "usr/sbin", a)):
            os.symlink("../../bin/busybox", os.path.join(tree, "usr/sbin", a))
    shutil.copy(os.path.join(ROOT, "tools/storage/emu-guest-test.sh"),
                os.path.join(tree, "usr/bin/s31emutest"))
    os.chmod(os.path.join(tree, "usr/bin/s31emutest"), 0o755)
    shutil.copy(os.path.join(ROOT, "board/radio/rootfs_overlay/usr/bin/s31data"),
                os.path.join(tree, "usr/bin/s31data"))
    os.makedirs(os.path.join(tree, "data"), exist_ok=True)
    with open(os.path.join(tree, "etc/emuphase"), "w") as f:
        f.write(phase + "\n")
    with open(os.path.join(tree, "etc/inittab"), "w") as f:
        f.write("::sysinit:/bin/mount -a\n::sysinit:/sbin/ip link set lo up\n"
                "ttyGS1::respawn:/sbin/getty -n -l /bin/sh 115200 ttyGS1 vt100\n"
                "::once:/usr/bin/s31emutest\n::shutdown:/bin/umount -a -r\n")
    out = os.path.join(args.work, "rootfs-%s.cramfs" % phase)
    subprocess.run([os.path.join(NX, "host/bin/fakeroot"), "--", "sh", "-c",
                    'chown -R 0:0 "$1" && "$2" -q "$1" "$3"', "sh", tree,
                    os.path.join(NX, "host/bin/mkcramfs"), out], check=True,
                   stdout=subprocess.DEVNULL)
    data = open(out, "rb").read()
    assert len(data) <= ROOT_SLOT, "test root filesystem too large: %d" % len(data)
    return data + b"\xff" * (ROOT_SLOT - len(data))


def control(cmd):
    with socket.create_connection(("127.0.0.1", PORT), timeout=60) as s:
        s.sendall((cmd + "\n").encode())
        s.settimeout(120)
        return s.makefile().readline().strip()


def run(image, log, until, cut_after=None):
    """Run until a line matches `until`; with cut_after wait for that many more
    DONE lines plus a random time first. Copy the flash, kill, return the copy
    and the log text."""
    snap = image + ".after"
    with open(log, "wb") as lf:
        p = subprocess.Popen([EMU, "--chip", "esp32s31", "--firmware", image, "--psram-size",
                              "32M", "--console", "usb-jtag", "--control-tcp",
                              "127.0.0.1:%d" % PORT, "--timeout", "%ds" % args.timeout],
                             stdin=subprocess.PIPE, stdout=lf, stderr=subprocess.STDOUT)
        t0 = time.time()
        seen_at = None
        try:
            while True:
                time.sleep(0.2)
                text = open(log, errors="replace").read()
                if p.poll() is not None or time.time() - t0 > args.timeout:
                    raise RuntimeError("emulator ended or timed out, see " + log)
                if not re.search(until, text):
                    continue
                if cut_after is None:
                    break
                done = len(re.findall(r"EMUTEST DONE \d+", text))
                if seen_at is None:
                    seen_at = done
                if done - seen_at >= cut_after:
                    time.sleep(rng.uniform(0, 1.5))
                    break
            text = open(log, errors="replace").read()
            last = re.findall(r"EMUTEST DONE (\d+)", text)
            reply = control("read-region 0 %d %s" % (os.path.getsize(image), snap))
        finally:
            p.send_signal(signal.SIGKILL)
            p.wait()
    return snap, open(log, errors="replace").read(), (int(last[-1]) if last else -1), reply


def outside_window_equal(a, b):
    da, db = open(a, "rb").read(), open(b, "rb").read()
    lo, hi = WIN[0], WIN[0] + WIN[1]
    # The root filesystem slot is replaced between phases on purpose.
    r0, r1 = ROOT_OFF, ROOT_OFF + ROOT_SLOT
    diff = [i for i in range(0, len(da), 4096)
            if da[i:i + 4096] != db[i:i + 4096] and not (lo <= i < hi) and not (r0 <= i < r1)]
    changed = sum(1 for i in range(lo, hi, 4096) if da[i:i + 4096] != db[i:i + 4096])
    return diff, changed


def kernel_fit():
    """The kernel FIT: --kernel-image with the device tree of the non-XIP output."""
    host = os.path.join(NX, "host/bin")
    bsp = os.path.join(NX, "host/share/esp-linux-bsp")
    dts = subprocess.run([os.path.join(host, "dtc"), "-I", "dtb", "-O", "dts",
                          os.path.join(NX, "images/esp32s31-zero.dtb")], check=True,
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout
    dtb = os.path.join(args.work, "emu.dtb")
    subprocess.run([os.path.join(host, "dtc"), "-I", "dts", "-O", "dtb", "-o", dtb, "-"],
                   input=dts, text=True, check=True, stderr=subprocess.DEVNULL)
    out = os.path.join(args.work, "emu_fit.itb")
    env = dict(os.environ, PATH=host + ":" + os.environ["PATH"])
    subprocess.run([os.path.join(bsp, "tools/gen_fit_kernel.sh"), "-c",
                    os.path.join(bsp, "configs/esp32s31-layout.cfg"), "-k",
                    args.kernel_image, "-d", dtb, "-O", out], check=True,
                   env=env, stdout=subprocess.DEVNULL)
    return open(out, "rb").read(), open(dtb, "rb").read()


base = bytearray(open(os.path.join(NX, "images/s31_full_flash.bin"), "rb").read())
fit = open(args.boot_fit, "rb").read()
base[FIT_OFF:FIT_OFF + len(fit)] = fit
kfit, kdtb = kernel_fit()
assert len(kfit) <= ROOT_OFF - KERNEL_OFF
base[KERNEL_OFF:ROOT_OFF] = kfit + b"\xff" * (ROOT_OFF - KERNEL_OFF - len(kfit))
base[DTB_OFF:DTB_OFF + len(kdtb)] = kdtb
assert all(b == 0xff for b in base[WIN[0]:WIN[0] + WIN[1]]), "window not erased in the image"
failed = 0

if args.start_from:
    first = snap = args.start_from
else:
    rootA = cramfs("A")
    base[ROOT_OFF:ROOT_OFF + ROOT_SLOT] = rootA
    first = os.path.join(args.work, "phaseA.bin")
    open(first, "wb").write(base)
    snap, text, _, reply = run(first, os.path.join(args.work, "phaseA.log"), r"EMUTEST PHASE A DONE")
    m = re.search(r"EMUTEST PHASE A DONE fails (\d+)", text)
    diff, changed = outside_window_equal(first, snap)
    print("phase A: fails %s; control: %s; 4 KiB blocks changed outside the window: %d; inside: %d of %d"
          % (m.group(1), reply, len(diff), changed, WIN[1] // 4096))
    failed += int(m.group(1)) + len(diff)

rootB = cramfs("C" if args.ballast else "B")
fmin, fmax = (int(x) for x in args.files.split(":"))
prev_done = -1
for n in range(args.cuts + 1):
    img = bytearray(open(snap, "rb").read())
    img[ROOT_OFF:ROOT_OFF + ROOT_SLOT] = rootB
    image = os.path.join(args.work, "cut%d.bin" % n)
    open(image, "wb").write(img)
    want = rng.randint(fmin, fmax)
    snap, text, last_done, reply = run(image, os.path.join(args.work, "cut%d.log" % n),
                                       r"EMUTEST PHASE B CHECKED", cut_after=want)
    chk = re.search(r"EMUTEST CUTCHECK files (\d+) max (-?\d+) bad (\d+) tmp (\d+)", text)
    res = re.search(r"EMUTEST PHASE B CHECKED fails (\d+) boots (\d+)", text)
    fails = int(res.group(1))
    lost = int(chk.group(2)) < prev_done
    diff, changed = outside_window_equal(first, snap)
    erased = (re.findall(r"EMUTEST DONE \d+ erased (\d+)", text) or ["?"])[-1]
    warn = len(re.findall(r"jffs2: (?!notice)", text))
    print("run %d: boots %s, files %s, highest %s (reported written before the cut: %d)%s, damaged %s, "
          "left-over temporary files %s, failures %d, jffs2 kernel lines %d; cut after file %d, "
          "sectors erased in this run %s; blocks changed outside the window: %d"
          % (n, res.group(2), chk.group(1), chk.group(2), prev_done, " LOST" if lost else "",
             chk.group(3), chk.group(4), fails, warn, last_done, erased, len(diff)),
          flush=True)
    failed += fails + len(diff) + (1 if lost else 0)
    prev_done = last_done
if args.downgrade_fit:
    img = bytearray(open(snap, "rb").read())
    dfit = open(args.downgrade_fit, "rb").read()
    img[FIT_OFF:FIT_OFF + len(dfit)] = dfit
    img[ROOT_OFF:ROOT_OFF + ROOT_SLOT] = cramfs("D")
    image = os.path.join(args.work, "downgrade.bin")
    open(image, "wb").write(img)
    snap2, text, _, reply = run(image, os.path.join(args.work, "downgrade.log"),
                                r"EMUTEST PHASE D DONE")
    m = re.search(r"EMUTEST PHASE D DONE fails (\d+)", text)
    st = re.search(r"EMUTEST status: (.*)", text)
    da, db = open(image, "rb").read(), open(snap2, "rb").read()
    print("downgrade run: fails %s; %s; flash changed by the run: %s"
          % (m.group(1), st.group(1) if st else "no status", "no" if da == db else "YES"), flush=True)
    failed += int(m.group(1)) + (0 if da == db else 1)
print("FAILED" if failed else "all passed")
sys.exit(1 if failed else 0)
