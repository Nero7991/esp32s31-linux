#!/usr/bin/env python3
"""Copy a small file to the board over the serial console (base64 through the shell).

Usage: push-file.py <port> <local-file> <remote-path>
Needs a shell prompt on the port and busybox base64 on the target.

UNRELIABLE on the USB Serial/JTAG console as of 2026-12-11: the target drops bytes under
sustained input, so the checksum usually mismatches. Kept for when that is fixed; until then
put files into the root filesystem image instead.
"""
import base64
import hashlib
import sys
import time

import serial

port, local, remote = sys.argv[1:4]
data = open(local, "rb").read()
b64 = base64.encodebytes(data)
ser = serial.Serial(port, 115200, timeout=0.2)


def drain(wait=0.3):
    time.sleep(wait)
    return ser.read(65536)


def wait_for(token, timeout):
    buf = b""
    end = time.time() + timeout
    while time.time() < end and token not in buf:
        buf += ser.read(65536)
    return buf


# Echo must be off before the here-document starts, and the port has to be read
# while writing or the target's output backs up.
ser.write(b"\x03\n")
drain()
ser.write(b"stty -echo\n")
drain()
ser.write(f"base64 -d > {remote} <<'PUSH_EOF'; echo PUSH-DONE\n".encode())
for i in range(0, len(b64), 256):
    ser.write(b64[i:i + 256])
    ser.flush()
    ser.read(65536)
ser.write(b"PUSH_EOF\n")
wait_for(b"PUSH-DONE", 30)
ser.write(f"stty echo; chmod +x {remote}; md5sum {remote}\n".encode())
out = wait_for(remote.encode(), 10).decode(errors="replace")
want = hashlib.md5(data).hexdigest()
print(out.strip())
print("OK" if want in out else f"MISMATCH, expected {want}")
sys.exit(0 if want in out else 1)
