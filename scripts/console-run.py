#!/usr/bin/env python3
"""Run shell commands on the board's console, one at a time, and log everything.

Usage: console-run.py <port> <logfile> [--boot N] [--reset] step...

Each step is either a shell command line or one of:
  wait:N       read for N seconds
  quiet:N      read until the board has sent nothing for N seconds (max 120 s)
  secret:TEXT  ask for a line on this terminal without echo (prompt TEXT) and
               send it to the board; it is not written to the log. For a
               command on the board that reads a secret without echo, for
               example: "s31psk" "secret:WPA2 passphrase: "

After every command the script reads until the board has been quiet for 1.5 s
(max 60 s), so a command sent while another still prints is not lost.
--boot N waits N seconds first (use after a reset; commands sent before the
shell prompt are lost). DTR and RTS are left asserted: clearing DTR before RTS
resets the board. Only one process may have the port open.
"""
import getpass
import os
import sys
import time

import serial

args = sys.argv[1:]
port, logfile = args[0], args[1]
steps = args[2:]
boot = 0.0
if steps and steps[0] == "--boot":
    boot = float(steps[1])
    steps = steps[2:]

t0 = time.time()
log = open(logfile, "ab", buffering=0)


def note(msg):
    log.write(f"\n[host {time.time() - t0:7.2f}s] {msg}\n".encode())


def open_port():
    while True:
        if os.path.exists(port):
            try:
                s = serial.Serial()
                s.port, s.baudrate, s.timeout = port, 115200, 0.05
                s.write_timeout = 2
                s.open()
                note("port opened")
                return s
            except (serial.SerialException, OSError):
                pass
        time.sleep(0.05)
        if time.time() - t0 > 600:
            note("port never appeared")
            sys.exit(2)


ser = open_port()


def read_for(seconds, quiet=None, limit=None):
    """Read for `seconds`, or with quiet set until nothing arrived for `quiet` s."""
    global ser
    start = last = time.time()
    while True:
        now = time.time()
        if quiet is None and now - start >= seconds:
            return
        if quiet is not None and (now - last >= quiet or now - start >= (limit or 60)):
            return
        try:
            data = ser.read(4096)
        except (serial.SerialException, OSError):
            note("port lost")
            try:
                ser.close()
            except Exception:
                pass
            ser = open_port()
            last = time.time()
            continue
        if data:
            log.write(data)
            last = time.time()


if boot:
    read_for(boot)
for step in steps:
    if step.startswith("wait:"):
        read_for(float(step[5:]))
        continue
    if step.startswith("quiet:"):
        read_for(0, quiet=float(step[6:]), limit=120)
        continue
    if step.startswith("secret:"):
        secret = getpass.getpass(step[7:] or "secret: ")
        try:
            ser.write(secret.encode() + b"\n")
            note("sent a secret line (not logged)")
        except (serial.SerialException, OSError) as e:
            note(f"write failed: {e}")
        del secret
        read_for(0, quiet=1.5, limit=60)
        continue
    try:
        ser.write(step.encode() + b"\n")
        note(f"sent {step!r}")
    except (serial.SerialException, OSError) as e:
        note(f"write failed: {e}")
    read_for(0, quiet=1.5, limit=60)
note("done")
