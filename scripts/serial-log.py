#!/usr/bin/env python3
"""Hold a serial console open for hours: log it with host timestamps, and send
whatever appears as a file in a spool directory (so that one process owns the port).

Usage: serial-log.py <port> <logfile> <spool dir>

A file <spool dir>/<name>.cmd is written to the port and deleted. The port may
disappear and come back (USB Serial/JTAG does on reset). DTR and RTS stay asserted.
"""
import glob
import os
import sys
import time

import serial

port, logfile, spool = sys.argv[1], sys.argv[2], sys.argv[3]
ser = None
buf = b""
with open(logfile, "ab", buffering=0) as log:
    def stamp():
        return time.strftime("%H:%M:%S").encode() + b".%03d " % int(time.time() % 1 * 1000)

    def note(msg):
        log.write(stamp() + b"[host] " + msg.encode() + b"\n")

    note("serial-log started")
    while True:
        if ser is None:
            if not os.path.exists(port):
                time.sleep(0.05)
                continue
            try:
                ser = serial.Serial()
                ser.port, ser.baudrate, ser.timeout = port, 115200, 0.05
                ser.write_timeout = 2
                ser.open()
                note("port opened")
            except (serial.SerialException, OSError):
                ser = None
                time.sleep(0.1)
                continue
        try:
            data = ser.read(4096)
            if data:
                buf += data
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    log.write(stamp() + line.rstrip(b"\r") + b"\n")
            elif buf:
                log.write(stamp() + buf.rstrip(b"\r") + b"\n")
                buf = b""
            for f in sorted(glob.glob(os.path.join(spool, "*.cmd"))):
                with open(f, "rb") as fh:
                    text = fh.read()
                os.unlink(f)
                note("send %r" % text)
                try:
                    ser.write(text)
                except serial.SerialTimeoutException:
                    note("write timeout")
        except (serial.SerialException, OSError):
            note("port lost")
            try:
                ser.close()
            except Exception:
                pass
            ser = None
