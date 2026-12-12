#!/usr/bin/env python3
"""Copy a file to the board over the serial console (base64 through the shell).

Usage: push-file.py <port> <local-file> <remote-path>
Needs a shell prompt on the port and busybox base64 and md5sum on the target.
Exits 0 only when the md5 on the board matches.

Status (2026-12-12): reliable on the USB Serial/JTAG console with a kernel that
has the transmit lock fix and the receive flow control in esp32_acm.c (radio
branch build #26 and later): 5 of 5 transfers of 3 kB to 1 MB matched, 1 MB in
about 8 s. On a kernel without the transmit lock fix the console can start
replaying old output, and the checksum line read back here is then garbage
whether or not the file arrived; see
docs/debugging/2026-12-12_usb-console-rx-loss-tx-corruption.md.

The data goes to "base64 -d" reading the tty directly (canonical mode, echo
off, ended with Ctrl-D). The version before this one used a here-document at
the prompt and sent 256 bytes per 0.2 s.
DTR and RTS are left asserted: clearing DTR before RTS resets the board.
"""
import base64
import hashlib
import sys
import time

import serial

port, local, remote = sys.argv[1:4]
data = open(local, "rb").read()
b64 = base64.encodebytes(data)
ser = serial.Serial()
ser.port, ser.baudrate, ser.timeout = port, 115200, 0.05
ser.write_timeout = 120
ser.open()


def wait_for(token, timeout):
    buf = b""
    end = time.time() + timeout
    while time.time() < end and token not in buf:
        buf += ser.read(65536)
    return buf


ser.write(b"\x03\n")
wait_for(b"\0never\0", 0.5)
# The quotes keep the marker out of the echoed command line.
ser.write(f"stty -echo; base64 -d > {remote}; stty echo; echo PUSH-\"\"DONE\n".encode())
# Echo has to be off before the data starts.
wait_for(b"\0never\0", 1.0)
t0 = time.time()
for i in range(0, len(b64), 4096):
    ser.write(b64[i:i + 4096])
ser.flush()
ser.write(b"\x04")
if b"PUSH-DONE" not in wait_for(b"PUSH-DONE", 60 + len(b64) / 2000):
    ser.write(b"\x04\x03\nstty echo\n")
    print("the board did not finish reading")
    sys.exit(1)
dt = time.time() - t0
ser.write(f"chmod +x {remote}; md5sum {remote}\n".encode())
out = wait_for(b"  " + remote.encode() + b"\r\n", 30 + len(data) / 20000).decode(errors="replace")
want = hashlib.md5(data).hexdigest()
ok = want in out
print(f"{len(data)} bytes in {dt:.1f} s")
print("OK" if ok else f"MISMATCH, expected {want}, board said: {out.strip()[-120:]!r}")
sys.exit(0 if ok else 1)
