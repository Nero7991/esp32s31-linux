#!/usr/bin/env python3
"""Tiny HTTP peer for throughput tests against the board.

Usage: soak-server.py <bind address> <port>

GET /data/<n>   returns n bytes (pseudo-random, not compressible)
POST /sink      reads and discards the body, answers with its length
Each request is logged to stdout as: method, bytes, seconds, kbit/s.
"""
import os
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

BLOCK = os.urandom(65536)


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *a):
        pass

    def report(self, what, n, t0):
        dt = max(time.time() - t0, 1e-6)
        print(f"{time.strftime('%H:%M:%S')} {what} {n} bytes {dt:.2f} s {n * 8 / dt / 1000:.0f} kbit/s", flush=True)

    def do_GET(self):
        try:
            n = int(self.path.rsplit("/", 1)[1])
        except ValueError:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(n))
        self.send_header("Content-Type", "application/octet-stream")
        self.end_headers()
        t0, left = time.time(), n
        try:
            while left:
                k = min(left, len(BLOCK))
                self.wfile.write(BLOCK[:k])
                left -= k
            self.wfile.flush()
        except OSError:
            pass
        self.report("GET", n - left, t0)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        t0, got = time.time(), 0
        while got < n:
            d = self.rfile.read(min(65536, n - got))
            if not d:
                break
            got += len(d)
        body = f"{got}\n".encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
        self.report("POST", got, t0)


ThreadingHTTPServer((sys.argv[1], int(sys.argv[2])), H).serve_forever()
