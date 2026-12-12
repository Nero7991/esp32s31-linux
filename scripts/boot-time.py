#!/usr/bin/env python3
"""Time from a reset to the shell prompt on the USB console.

Usage: boot-time.py <port> [runs]

Each run resets the board through esptool (download mode, then
--after watchdog-reset), then opens the port as soon as it is there, sends a
newline every 0.25 s and waits for the shell prompt. Prints the host time from
the end of the esptool process to the prompt and the kernel's uptime read
right after it; the difference is what ran before the kernel (ROM, SPL,
OpenSBI, U-Boot with its autoboot delay and, for a FIT image, the kernel copy)
plus the watchdog delay. If the board stays silent for 60 s the run is
reported as failed and the script stops (it does not reset again).
DTR and RTS are left asserted. Only one process may have the port open.
"""
import os
import subprocess
import sys
import time

import serial

port = sys.argv[1]
runs = int(sys.argv[2]) if len(sys.argv) > 2 else 3
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
esptool = os.environ.get("ESP_ESPTOOL", os.path.join(root, ".venv/bin/esptool"))
PROMPT = b"~ # "


def open_port(deadline):
    while time.time() < deadline:
        if os.path.exists(port):
            try:
                s = serial.Serial()
                s.port, s.baudrate, s.timeout = port, 115200, 0.02
                s.write_timeout = 1
                s.open()
                return s
            except (serial.SerialException, OSError):
                pass
        time.sleep(0.02)
    return None


for run in range(runs):
    r = subprocess.run([esptool, "--chip", "esp32s31", "-p", port, "--after", "watchdog-reset",
                        "flash-id"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    t0 = time.time()
    if r.returncode:
        print(f"run {run + 1}: esptool failed\n{r.stdout.decode(errors='replace')[-400:]}")
        sys.exit(1)
    buf = b""
    seen = None
    last_nl = 0.0
    ser = None
    while time.time() - t0 < 60 and seen is None:
        if ser is None:
            ser = open_port(t0 + 60)
            if ser is None:
                break
        try:
            if time.time() - last_nl > 0.25:
                ser.write(b"\n")
                last_nl = time.time()
            buf += ser.read(4096)
        except (serial.SerialException, OSError):
            try:
                ser.close()
            except Exception:
                pass
            ser = None
            continue
        if PROMPT in buf:
            seen = time.time() - t0
    if seen is None:
        print(f"run {run + 1}: no prompt within 60 s")
        sys.exit(1)
    time.sleep(0.5)
    ser.reset_input_buffer()
    ser.write(b"cat /proc/uptime\n")
    out = b""
    end = time.time() + 3
    while time.time() < end and out.count(PROMPT) < 1:
        out += ser.read(4096)
    up = None
    for line in out.decode(errors="replace").splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0].replace(".", "").isdigit():
            up = float(parts[0])
    ser.close()
    if up is None:
        print(f"run {run + 1}: reset to prompt {seen:.2f} s (uptime not read)")
    else:
        # The uptime was read about 0.5 s after the prompt.
        kern = up - 0.5
        print(f"run {run + 1}: reset to prompt {seen:.2f} s; kernel uptime at prompt about "
              f"{kern:.2f} s; before the kernel about {seen - kern:.2f} s")
    time.sleep(3)
