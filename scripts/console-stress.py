#!/usr/bin/env python3
"""Measure how reliable the board's serial console is, in both directions.

Usage: console-stress.py <port> <test> [options]

Tests (each prints one RESULT line and exits 0 only when the transfer was exact):

  tx       The board prints --lines numbered lines of --width characters with no
           pacing. The host counts missing, duplicated and corrupted lines.
           --direct lets awk write line by line; the default writes the lines to a
           file on tmpfs first and sends it with cat (large write() calls).
           --kmsg N writes N kernel messages at the same time (the console's
           synchronous path) and checks that all of them arrive too.
  rx       The host sends --lines numbered lines to "cat > file" on the board
           (canonical mode, echo off), then asks the board for the byte count, the
           md5 and the first damaged lines. With --slow the sink is a shell
           "read" loop, much slower than the host, which tests flow control.
           With --hold S the sink only starts reading after S seconds.
  rxraw    The host sends --bytes of binary pattern to "head -c N" on the board
           with the tty in raw mode. If bytes were lost head never finishes; the
           host then feeds filler bytes one at a time and counts how many it took.
  line     The typing case: --count random lines of --width printable characters
           are sent to a "read" loop with echo on, either in one write (a paste)
           or one character at a time (--char-delay seconds), and compared with
           what the shell read and with what the tty echoed. --silent uses
           "read -s" (no echo), the way a passphrase prompt reads.

  paste    --count command lines of --width characters are pasted at the shell
           prompt (the shell's line editor reads them) and the output is compared.

  tail     Prints single lines of --sizes bytes (on the wire) followed by 3 s of
           silence and checks that each arrives before the silence. A line that
           fills a USB packet exactly needs a zero-length packet after it.

Common options:
  --chunk N        bytes per host write() (default 4096)
  --delay S        seconds to sleep between host writes (default 0)
  --raw-log FILE   append everything the board sent to FILE

Before and after each test the driver's byte counters are read from
/proc/tty/driver (tx, rx and, when the driver reports them, overruns). The rx
counter says how many bytes the driver took out of the hardware, which separates
loss before the driver from loss in the tty layer.

Needs a shell prompt on the port. DTR and RTS are left asserted: clearing DTR
before RTS resets the board. Only one process may have the port open.
"""
import argparse
import hashlib
import random
import re
import string
import sys
import threading
import time

import serial

FILL = "abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
# Kernel messages share the console and can land anywhere in the output. They
# are whole lines; the tests take them out before comparing.
KERNEL_LINE = re.compile(r"\[ *\d+\.\d{6}\] [^\n]*\n")


class Console:
    def __init__(self, port, raw_log=None):
        self.ser = serial.Serial()
        self.ser.port, self.ser.baudrate, self.ser.timeout = port, 115200, 0.05
        self.ser.write_timeout = 120
        self.ser.open()
        self.buf = bytearray()
        self.lock = threading.Lock()
        self.stop = False
        self.raw_log = open(raw_log, "ab", buffering=0) if raw_log else None
        self.n = 0
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def _reader(self):
        while not self.stop:
            try:
                data = self.ser.read(65536)
            except (serial.SerialException, OSError):
                return
            if data:
                if self.raw_log:
                    self.raw_log.write(data)
                with self.lock:
                    self.buf += data

    def take(self):
        with self.lock:
            data = bytes(self.buf)
            self.buf.clear()
        return data

    def peek(self):
        with self.lock:
            return bytes(self.buf)

    def write(self, data, chunk=4096, delay=0.0):
        for i in range(0, len(data), chunk):
            self.ser.write(data[i:i + chunk])
            if delay:
                self.ser.flush()
                time.sleep(delay)
        self.ser.flush()

    def wait_for(self, token, timeout):
        """Wait until token is in the buffer. Returns everything up to and including it."""
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                i = self.buf.find(token)
                if i >= 0:
                    data = bytes(self.buf[:i + len(token)])
                    del self.buf[:i + len(token)]
                    return data
            time.sleep(0.01)
        return None

    def sync(self, timeout=20):
        """Get to a prompt with nothing pending."""
        for _ in range(3):
            self.n += 1
            tok = f"SYNC{self.n}x{random.randrange(10**6)}"
            # The quotes keep the token out of the echoed command line.
            self.write(f"echo {tok[:2]}\"\"{tok[2:]}\n".encode())
            if self.wait_for(tok.encode() + b"\r\n", timeout) is not None:
                time.sleep(0.2)
                self.take()
                return
        sys.exit("no answer from the shell")

    def cmd(self, line, timeout=30):
        """Run a command line, return its output (the echo of the command removed)."""
        self.n += 1
        tok = f"DONE{self.n}x{random.randrange(10**6)}"
        self.write(f"{line}; echo {tok[:2]}\"\"{tok[2:]}\n".encode())
        out = self.wait_for(tok.encode() + b"\r\n", timeout)
        if out is None:
            return None
        text = out.decode(errors="replace").replace("\r", "")
        # Drop the echoed command. It ends with the split token; the shell's line
        # editor may have wrapped it, so newlines inside it are skipped.
        m = re.search('""' + "\n*".join(re.escape(ch) for ch in tok[2:]) + "\n", text)
        if m:
            text = text[m.end():]
        return text[:text.rfind(tok)]

    def counters(self):
        out = self.cmd("cat /proc/tty/driver/esp32s3-acm") or ""
        res = {}
        for key in ("tx", "rx", "oe", "bo"):
            m = re.search(rf"\b{key}:(\d+)", out)
            if m:
                res[key] = int(m.group(1))
        return res

    def close(self):
        self.stop = True
        self.thread.join()
        self.ser.close()


def delta(a, b):
    return " ".join(f"{k}+{b[k] - a.get(k, 0)}" for k in sorted(b))


def tx_line(i, width):
    head = f"T{i:05d} "
    return (head + FILL * (width // len(FILL) + 1))[:width]


def test_tx(con, a):
    fill = (FILL * (a.width // len(FILL) + 1))[:a.width - 7]
    gen = (f"awk 'BEGIN{{for(i=0;i<{a.lines};i++)printf \"T%05d %s\\n\",i,\"{fill}\"}}'")
    if a.direct:
        run = gen
    else:
        if con.cmd(f"{gen} > /tmp/tx.txt", 120) is None:
            sys.exit("could not create the test file")
        run = "cat /tmp/tx.txt"
    if a.kmsg:
        # Kernel messages (the driver's synchronous console path) at the same
        # time as tty output. The subshell keeps the job messages away.
        run = (f"(i=0; while [ $i -lt {a.kmsg} ]; do echo KMSG$i-{a.seed}-end > /dev/kmsg; i=$((i+1)); done &) ; "
               f"{run}; sleep 2")
    c0 = con.counters()
    t0 = time.time()
    out = con.cmd(f"echo TXBEGIN; {run}; echo TXEND", a.timeout)
    dt = time.time() - t0
    if out is None:
        con.write(b"\x03\n")
        out = con.take().decode(errors="replace").replace("\r", "")
        print("the end marker never arrived")
    con.sync()
    c1 = con.counters()
    body = out.split("TXBEGIN\n", 1)[-1]
    if "TXEND" in body:
        body = body[:body.rfind("TXEND")]
    kmsg_seen = len(set(re.findall(rf"\] KMSG(\d+)-{a.seed}-end\n", body)))
    body, klines = KERNEL_LINE.subn("", body)
    got = body.split("\n")
    if got and got[-1] == "":
        got.pop()
    want = {tx_line(i, a.width): i for i in range(a.lines)}
    seen = {}
    corrupt = []
    for ln in got:
        if ln in want:
            seen[ln] = seen.get(ln, 0) + 1
        else:
            corrupt.append(ln)
    missing = [i for ln, i in want.items() if ln not in seen]
    dup = sum(v - 1 for v in seen.values())
    expect_bytes = a.lines * (a.width + 2)
    ok = not missing and not dup and not corrupt and kmsg_seen == a.kmsg
    print(f"RESULT tx lines={a.lines} width={a.width} mode={'direct' if a.direct else 'cat'} "
          f"missing={len(missing)} duplicated={dup} corrupted={len(corrupt)} kernel_lines={klines} "
          + (f"kmsg_sent={a.kmsg} kmsg_seen={kmsg_seen} " if a.kmsg else "") +
          f"seconds={dt:.1f} bytes_per_s={expect_bytes / dt:.0f} "
          f"expected_bytes={expect_bytes} counters[{delta(c0, c1)}] {'OK' if ok else 'FAIL'}")
    for ln in corrupt[:a.show]:
        print(f"  corrupted: {ln!r}")
    if missing:
        print(f"  first missing: {missing[:10]}")
    return ok


def rx_line(i, width):
    head = f"R{i:05d} "
    return (head + FILL * (width // len(FILL) + 1))[:width]


def test_rx(con, a):
    payload = "".join(rx_line(i, a.width) + "\n" for i in range(a.lines)).encode()
    want_md5 = hashlib.md5(payload).hexdigest()
    c0 = con.counters()
    if a.slow:
        # One read() per character and one write per line: a reader much slower
        # than the host, so the tty's buffers fill up.
        sink = "while IFS= read -r l; do [ \"$l\" = RXQUIT ] && break; echo \"$l\"; done > /tmp/rx.txt"
        end = b"RXQUIT\n"
    else:
        sink = "cat > /tmp/rx.txt"
        end = b"\x04"
    if a.hold:
        # Nobody reads the tty for a while: everything the host sends has to wait
        # in the tty's buffers or, with flow control, in the host.
        sink = f"sleep {a.hold}; {sink}"
    con.write(f"stty -echo; {sink}; stty echo; echo RX\"\"SAVED\n".encode())
    time.sleep(1.0)
    con.take()
    t0 = time.time()
    con.write(payload, a.chunk, a.delay)
    dt_send = time.time() - t0
    time.sleep(0.5)
    con.write(end)
    saved = con.wait_for(b"RXSAVED\r\n", a.timeout)
    dt = time.time() - t0
    if saved is None:
        con.write(b"\n\x04\x04\x03\nstty echo\n")
        print("cat did not end")
    con.sync()
    c1 = con.counters()
    out = con.cmd("wc -c < /tmp/rx.txt; wc -l < /tmp/rx.txt; md5sum < /tmp/rx.txt") or ""
    nums = re.findall(r"^\s*(\d+)\s*$", out, re.M)
    md5 = re.search(r"\b([0-9a-f]{32})\b", out)
    got_bytes = int(nums[0]) if nums else -1
    got_lines = int(nums[1]) if len(nums) > 1 else -1
    fill = (FILL * (a.width // len(FILL) + 1))[:a.width - 7]
    bad = con.cmd("awk '{ if (length($0) != %d || substr($0,8) != \"%s\" || substr($0,1,1) != \"R\")"
                  " { n++; if (n <= %d) print NR \": \" $0 } } END { print \"BADLINES \" n+0 }'"
                  " /tmp/rx.txt" % (a.width, fill, a.show), 120) or ""
    m = re.search(r"BADLINES (\d+)", bad)
    ok = bool(md5) and md5.group(1) == want_md5
    print(f"RESULT rx sink={'read-loop' if a.slow else 'cat'} hold={a.hold} lines={a.lines} width={a.width} chunk={a.chunk} delay={a.delay} "
          f"sent_bytes={len(payload)} board_bytes={got_bytes} lost={len(payload) - got_bytes} "
          f"board_lines={got_lines} bad_lines={m.group(1) if m else '?'} "
          f"send_seconds={dt_send:.1f} total_seconds={dt:.1f} "
          f"bytes_per_s={len(payload) / max(dt_send, 1e-3):.0f} "
          f"counters[{delta(c0, c1)}] {'OK' if ok else 'FAIL'}")
    if not ok:
        for ln in bad.split("\n")[:a.show]:
            if ln and not ln.startswith("BADLINES"):
                print(f"  bad: {ln!r}")
    con.cmd("rm -f /tmp/rx.txt")
    return ok


def test_rxraw(con, a):
    rnd = random.Random(1)
    payload = bytes(rnd.randrange(256) for _ in range(a.bytes))
    want_md5 = hashlib.md5(payload).hexdigest()
    c0 = con.counters()
    con.write(f"stty raw -echo; head -c {a.bytes} > /tmp/rx.bin; stty sane; echo RX\"\"SAVED\n".encode())
    time.sleep(1.0)
    con.take()
    t0 = time.time()
    con.write(payload, a.chunk, a.delay)
    dt_send = time.time() - t0
    saved = con.wait_for(b"RXSAVED\r\n", a.settle)
    filler = 0
    while saved is None and filler < a.bytes:
        con.write(b"\x00")
        filler += 1
        saved = con.wait_for(b"RXSAVED\r\n", 0.3 if filler % 64 else 2.0)
    dt = time.time() - t0
    if saved is None:
        print("head did not end; reset the board")
        return False
    con.sync()
    c1 = con.counters()
    out = con.cmd("wc -c < /tmp/rx.bin; md5sum < /tmp/rx.bin") or ""
    md5 = re.search(r"\b([0-9a-f]{32})\b", out)
    ok = filler == 0 and bool(md5) and md5.group(1) == want_md5
    print(f"RESULT rxraw bytes={a.bytes} chunk={a.chunk} delay={a.delay} lost={filler} "
          f"md5={'match' if md5 and md5.group(1) == want_md5 else 'MISMATCH'} "
          f"send_seconds={dt_send:.1f} total_seconds={dt:.1f} "
          f"bytes_per_s={a.bytes / max(dt_send, 1e-3):.0f} "
          f"counters[{delta(c0, c1)}] {'OK' if ok else 'FAIL'}")
    con.cmd("rm -f /tmp/rx.bin")
    return ok


def test_line(con, a):
    rnd = random.Random(a.seed)
    # Printable, without characters the tty or the test's own parsing treats specially.
    alphabet = string.ascii_letters + string.digits + "!#%+,-./:=@_^~*()[]{}<>?&|;$'\"` "
    c0 = con.counters()
    flag = "-r -s" if a.silent else "-r"
    con.write(f"while IFS= read {flag} v; do [ \"$v\" = QUIT ] && break; echo \"GOT:$v:END\"; done\n".encode())
    time.sleep(1.0)
    con.take()
    bad_read = bad_echo = klines = 0
    shown = 0
    t0 = time.time()
    for k in range(a.count):
        text = "".join(rnd.choice(alphabet) for _ in range(a.width)).strip() or "x"
        data = text.encode() + b"\n"
        if a.silent:
            # "read -s" switches echo off when it starts. A line that arrives
            # before that is echoed by the tty (not a driver fault), so give
            # the shell time to get there.
            time.sleep(0.15)
        if a.char_delay:
            for ch in data:
                con.write(bytes([ch]))
                time.sleep(a.char_delay)
        else:
            con.write(data, a.chunk, a.delay)
        out = con.wait_for(b":END\r\n", 10)
        if out is None:
            con.write(b"\n")
            time.sleep(1.0)
            out = con.take()
        out = out.decode(errors="replace").replace("\r", "")
        out, k = KERNEL_LINE.subn("", out)
        klines += k
        echo, _, got = ("\n" + out).partition("\nGOT:")
        got = got[:-len(":END\n")] if got.endswith(":END\n") else got
        r_bad = got != text
        e_bad = echo.strip("\n") != ("" if a.silent else text)
        bad_read += r_bad
        bad_echo += e_bad
        if (r_bad or e_bad) and shown < a.show:
            shown += 1
            print(f"  sent: {text!r}\n  read: {got!r}\n  echo: {echo!r}")
    dt = time.time() - t0
    con.write(b"QUIT\n")
    con.sync()
    c1 = con.counters()
    ok = not bad_read and not bad_echo
    how = f"char_delay={a.char_delay}" if a.char_delay else f"paste chunk={a.chunk}"
    how += " silent" if a.silent else ""
    print(f"RESULT line count={a.count} width={a.width} {how} wrong_read={bad_read} "
          f"wrong_echo={bad_echo} kernel_lines={klines} seconds={dt:.1f} counters[{delta(c0, c1)}] "
          f"{'OK' if ok else 'FAIL'}")
    return ok


def test_paste(con, a):
    """Long command lines pasted at the interactive prompt (the shell's line editor)."""
    rnd = random.Random(a.seed)
    alphabet = string.ascii_letters + string.digits + "+,-./:=@_"
    c0 = con.counters()
    bad = 0
    shown = 0
    t0 = time.time()
    for k in range(a.count):
        text = "".join(rnd.choice(alphabet) for _ in range(a.width))
        con.write(f"echo PA\"\"STE:{text}:E\"\"ND\n".encode(), a.chunk, a.delay)
        out = con.wait_for(b":END\r\n", 20)
        if out is None:
            con.write(b"\x03\n")
            time.sleep(1.0)
            out = con.take()
        out = out.decode(errors="replace").replace("\r", "")
        got = out.rpartition("PASTE:")[2]
        got = got[:-len(":END\n")] if got.endswith(":END\n") else got
        if got != text:
            bad += 1
            if shown < a.show:
                shown += 1
                print(f"  sent: {text!r}\n  got:  {got!r}")
        time.sleep(0.2)
        con.take()
    dt = time.time() - t0
    con.sync()
    c1 = con.counters()
    print(f"RESULT paste count={a.count} width={a.width} chunk={a.chunk} delay={a.delay} "
          f"wrong={bad} seconds={dt:.1f} counters[{delta(c0, c1)}] {'OK' if not bad else 'FAIL'}")
    return not bad


def test_tail(con, a):
    """Is output held back when it ends on a full 64-byte USB packet?

    The board prints one line whose length on the wire (with CR LF) is n bytes,
    then stays silent for 3 s, then prints an end marker. The line must arrive
    before the silence, not together with the marker.
    """
    held = []
    for n in a.sizes:
        text = (FILL * 10)[:n - 2]
        con.write(f"sleep 1; echo {text[:1]}\"\"{text[1:]}; sleep 3; echo TAIL\"\"END\n".encode())
        t_line = t_end = None
        t0 = time.time()
        while time.time() - t0 < 15 and t_end is None:
            buf = con.peek()
            now = time.time()
            if t_line is None and (text.encode() + b"\r\n") in buf:
                t_line = now
            if b"TAILEND\r\n" in buf:
                t_end = now
            time.sleep(0.005)
        gap = (t_end - t_line) if t_line and t_end else -1
        if gap < 2.0:
            held.append(n)
        print(f"  wire bytes {n}: line arrived {gap:.2f} s before the end marker")
        con.sync()
    print(f"RESULT tail sizes={a.sizes} held_back={held} {'OK' if not held else 'FAIL'}")
    return not held


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("port")
    p.add_argument("test", choices=["tx", "rx", "rxraw", "line", "paste", "tail"])
    p.add_argument("--lines", type=int, default=2000)
    p.add_argument("--width", type=int, default=70)
    p.add_argument("--bytes", type=int, default=100000)
    p.add_argument("--count", type=int, default=50)
    p.add_argument("--chunk", type=int, default=4096)
    p.add_argument("--delay", type=float, default=0.0)
    p.add_argument("--char-delay", type=float, default=0.0)
    p.add_argument("--direct", action="store_true")
    p.add_argument("--slow", action="store_true")
    p.add_argument("--kmsg", type=int, default=0)
    p.add_argument("--silent", action="store_true")
    p.add_argument("--hold", type=int, default=0)
    p.add_argument("--sizes", type=lambda v: [int(x) for x in v.split(",")],
                   default=[63, 64, 65, 128, 192])
    p.add_argument("--timeout", type=float, default=300)
    p.add_argument("--settle", type=float, default=20)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--show", type=int, default=5)
    p.add_argument("--raw-log")
    a = p.parse_args()
    con = Console(a.port, a.raw_log)
    con.write(b"\x03\n")
    con.sync()
    ok = {"tx": test_tx, "rx": test_rx, "rxraw": test_rxraw, "line": test_line,
          "paste": test_paste, "tail": test_tail}[a.test](con, a)
    con.close()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
