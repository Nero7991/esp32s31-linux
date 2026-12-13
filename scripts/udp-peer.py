#!/usr/bin/env python3
"""UDP peer for tools/wifi/s31udp.c on the host.

Usage:
  udp-peer.py rx <bind address> <port>
      count datagrams from the board; one line per burst (a burst ends with the
      board's end marker or after 2 s of silence). Runs until interrupted.
  udp-peer.py tx <board address> <port> <seconds> [size] [mbit/s]
      send datagrams to the board at a paced rate (default 20 Mbit/s).

Each datagram starts with a 32-bit sequence number in network order.
"""
import socket
import struct
import sys
import time


def rx(bind, port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    s.bind((bind, port))
    while True:
        s.settimeout(None)
        got = nbytes = 0
        first = last = None
        t0 = t1 = 0.0
        while True:
            try:
                d = s.recv(2048)
            except socket.timeout:
                break
            if len(d) < 4:
                continue
            (seq,) = struct.unpack("!I", d[:4])
            if seq == 0xFFFFFFFF:
                if got:
                    break
                continue
            t1 = time.monotonic()
            if not got:
                t0, first = t1, seq
                s.settimeout(2.0)
            last = seq if last is None else max(last, seq)
            got += 1
            nbytes += len(d)
        if got:
            dt = max(t1 - t0, 1e-6)
            span = last - first + 1
            print(f"{time.strftime('%H:%M:%S')} rx {got} datagrams {nbytes} bytes {dt:.2f} s "
                  f"{nbytes * 8 / dt / 1000:.0f} kbit/s, span {span}, lost {span - got} "
                  f"({100.0 * (span - got) / span:.1f} %)", flush=True)


def tx(addr, port, secs, size, mbit):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect((addr, port))
    pad = b"u" * (size - 4)
    gap = size * 8 / (mbit * 1e6)
    t0 = time.monotonic()
    seq = 0
    nxt = t0
    while True:
        now = time.monotonic()
        if now - t0 >= secs:
            break
        if now < nxt:
            time.sleep(min(nxt - now, 0.001))
            continue
        # catch up in small bursts, never more than 1 ms worth
        burst = 0
        while nxt <= now and burst < max(1, int(0.001 / gap)):
            try:
                s.send(struct.pack("!I", seq) + pad)
            except OSError:
                pass
            seq += 1
            nxt += gap
            burst += 1
        if nxt < now - 0.01:
            nxt = now
    dt = time.monotonic() - t0
    for _ in range(5):
        try:
            s.send(struct.pack("!I", 0xFFFFFFFF))
        except OSError:
            pass  # the receiver has already gone (port unreachable)
        time.sleep(0.02)
    print(f"tx {seq} datagrams of {size} bytes in {dt:.2f} s, {seq * size * 8 / dt / 1000:.0f} kbit/s sent")


def main():
    a = sys.argv
    if len(a) >= 4 and a[1] == "rx":
        rx(a[2], int(a[3]))
    elif len(a) >= 5 and a[1] == "tx":
        tx(a[2], int(a[3]), float(a[4]), int(a[5]) if len(a) > 5 else 1400,
           float(a[6]) if len(a) > 6 else 20.0)
    else:
        print(__doc__)
        sys.exit(2)


if __name__ == "__main__":
    main()
