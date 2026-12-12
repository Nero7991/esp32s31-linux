#!/usr/bin/env python3
"""Log a serial port that may disappear and re-enumerate (USB Serial/JTAG does on reset).

Usage: capture.py <port> <logfile> [seconds] [text-to-send-after-N-seconds:N]

DTR and RTS are left at their defaults (both asserted). Do not clear them one at a
time: on USB Serial/JTAG the intermediate state DTR=0, RTS=1 resets the chip.
Each chunk is written with a host-side timestamp prefix per line.
"""
import os
import sys
import time

import serial

port, logfile = sys.argv[1], sys.argv[2]
duration = float(sys.argv[3]) if len(sys.argv) > 3 else 60
send, send_at = None, None
if len(sys.argv) > 4:
    send, _, at = sys.argv[4].rpartition(":")
    send, send_at = send.encode().decode("unicode_escape").encode(), float(at)

t0 = time.time()
ser = None
with open(logfile, "ab", buffering=0) as log:
    def note(msg):
        log.write(f"\n[host {time.time() - t0:7.2f}s] {msg}\n".encode())

    while time.time() - t0 < duration:
        if ser is None:
            if not os.path.exists(port):
                time.sleep(0.02)
                continue
            try:
                ser = serial.Serial()
                ser.port, ser.baudrate, ser.timeout = port, 115200, 0.05
                ser.write_timeout = 2
                ser.open()
                note("port opened")
            except (serial.SerialException, OSError) as e:
                ser = None
                time.sleep(0.05)
                continue
        try:
            data = ser.read(4096)
            if data:
                log.write(data)
            if send and time.time() - t0 >= send_at:
                ser.write(send)
                note(f"sent {send!r}")
                send = None
        except (serial.SerialException, OSError):
            note("port lost")
            try:
                ser.close()
            except Exception:
                pass
            ser = None
    note("capture ended")
