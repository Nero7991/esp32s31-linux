#!/usr/bin/env python3
"""txpower-probe.py (runs on the board)

TCP upload rate and the Wi-Fi library's transmit counters at a list of
transmit power limits, one line per step, for
docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md.

  python3 txpower-probe.py <host:port> <label> <step> [<step> ...]

<host:port>: the workstation running scripts/soak-server.py.
<step>: <limit in mBm>[x<transfers>] ("keep" for the limit: leave it alone), or one of
  sleep<seconds>      wait
  cmd:<text>          write <text> to /proc/s31radio
  sh:<command>        run a shell command
  reconnect           iw dev wlan0 disconnect, wait for s31wifi to rejoin
  caldata             print the PHY calibration data of this boot ("#c" lines)
  anareg              print the PHY's analog registers ("#a" lines)
  udp<limit>:<bytes>:<gap us>:<seconds>
                      paced UDP upload with /tmp/s31udp (tools/wifi/s31udp.c) to
                      "scripts/udp-peer.py rx" on the same port; counters as below
The limit is left as the last step set it. Each transfer is BYTES (1 MiB) by
HTTP POST to /sink. Output per step (key=value):
  lim     limit asked, mBm; txp: what iw reports afterwards, dBm
  mbit    payload bits over the time of the whole step (as earlier records)
  each    Mbit/s of each transfer
  txstat  enable/complete/success/retries, acks/block acks/frames in block
          acks/widest, mean time in the hardware (us)
  fpb     frames per burst (success / complete), rpf: retries per frame
  hw      differences of the library's hardware counters over the step
  sig     signal of the access point (iw link), dBm
  temp    die, C; cool: thermal cooling state; hci: up or down
  up      uptime, s; assoc: seconds since the last "connected" line
  gw      ping to the gateway before the step: answered/sent, average ms
After each step the lines of "wifi txstat diag" follow as "#d" lines (DIAG=0
leaves them out): where the exchanges failed, the rate the rate control stood
at for each frame handed over, the receive counters.
No address and no network name is printed.
"""
import os
import re
import socket
import subprocess
import sys
import time

R = "/proc/s31radio"
BYTES = int(os.environ.get("BYTES", 1 << 20))
PINGS = int(os.environ.get("PINGS", 3))
DIAG = os.environ.get("DIAG", "1") == "1"
PWR = os.environ.get("PWR", "0") == "1"    # with DIAG: the library's power per rate as well


def sh(cmd):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True).stdout


def radio(text):
    with open(R, "w") as f:
        f.write(text + "\n")


def uptime():
    with open("/proc/uptime") as f:
        return float(f.read().split()[0])


def rd(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return "?"


def kmsg_after(marker):
    out = sh("dmesg")
    i = out.rfind(marker)
    return out[i:] if i >= 0 else ""


def mark(tag):
    m = "txp-mark-%s-%d" % (tag, int(uptime() * 1000))
    with open("/dev/kmsg", "w") as f:
        f.write(m + "\n")
    return m


HWNAMES = ("rxsf rx_fcs rx_oth samebm ack_int rts_int cts_int txrts txcts track trcts trigger txhung").split()


def hwstat():
    """The library's hardware counters (wifi dump 4), by column name."""
    m = mark("hw")
    radio("wifi dump 4")
    time.sleep(0.15)
    lines = [re.sub(r"^.*wifi: ", "", l).strip() for l in kmsg_after(m).splitlines() if "wifi: " in l]
    lines = [l for l in lines if l and not l.startswith("I (")]
    d = {}
    for a, b in zip(lines, lines[1:]):
        names, vals = a.split(), b.split()
        if names and names[0] in ("rxbufbk", "afull", "blockerr") and len(names) == len(vals):
            for n, v in zip(names, vals):
                try:
                    d[n] = int(v, 16)
                except ValueError:
                    pass
    return d


def txstat():
    m = mark("tx")
    radio("wifi txstat get")
    time.sleep(0.1)
    t = kmsg_after(m)
    a = re.search(r"txstat \(-?\d+\): enable (\d+) complete (\d+) success (\d+), edca retries (\d+)", t)
    b = re.search(r"txstat: acks (\d+), block acks (\d+) \(frames acknowledged in them (\d+), widest (\d+)\).*total (\d+)", t)
    if not a or not b:
        return None
    return [int(x) for x in a.groups()] + [int(x) for x in b.groups()]


def txdiag():
    """Lines of "wifi txstat diag" (kernels that have it): failure matrix, rates, receive counters."""
    m = mark("dg")
    try:
        radio("wifi txstat diag")
    except OSError:
        return []
    time.sleep(0.3)
    out = []
    for l in kmsg_after(m).splitlines():
        if "txdiag: " in l:
            out.append(l.split("txdiag: ", 1)[1])
        elif PWR and "(phy)rate" in l:
            out.append(re.sub(r"^.*wifi: ", "", l))
    return out


def caldata():
    """The PHY calibration data of this boot ("caldata" in /proc/s31radio), as hex lines."""
    m = mark("cal")
    try:
        radio("caldata")
    except OSError:
        return
    time.sleep(0.5)
    for l in kmsg_after(m).splitlines():
        if "caldata" in l and "txp-mark" not in l:
            print("#c " + re.sub(r"^.*s31radio: ", "", l), flush=True)


def anareg():
    """The analog registers the PHY library configures ("anareg" in /proc/s31radio), "#a" lines."""
    m = mark("ana")
    try:
        radio("anareg")
    except OSError:
        return
    time.sleep(0.3)
    for l in kmsg_after(m).splitlines():
        if "anareg block" in l:
            print("#a " + l.split("anareg ", 1)[1], flush=True)


def upload(host, port, blob):
    t0 = time.time()
    s = socket.create_connection((host, port), timeout=30)
    s.settimeout(60)
    s.sendall(b"POST /sink HTTP/1.0\r\nContent-Length: %d\r\n\r\n" % len(blob))
    s.sendall(blob)
    while s.recv(4096):
        pass
    s.close()
    return time.time() - t0


def gateway():
    gw = re.search(r"default via (\S+)", sh("ip route"))
    if not gw or not PINGS:
        return "-"
    out = sh("ping -c %d -W 1 %s" % (PINGS, gw.group(1)))
    got = re.search(r"(\d+) packets received", out)
    avg = re.search(r"= [\d.]+/([\d.]+)/", out)
    return "%s/%d,%sms" % (got.group(1) if got else "?", PINGS, avg.group(1) if avg else "-")


ASSOC = [None]


def assoc_age():
    """Seconds since the last "connected" line; the line may have left the log."""
    t = re.findall(r"\[\s*([\d.]+)\] s31radio: cfg80211: connected after", sh("dmesg"))
    if t:
        ASSOC[0] = float(t[-1])
    return "%.0f" % (uptime() - ASSOC[0]) if ASSOC[0] is not None else "?"


def status():
    sig = re.search(r"signal: (-?\d+)", sh("iw dev wlan0 link"))
    hci = "up" if "UP" in sh("s31bt info 2>/dev/null | head -1").split("flags")[-1].replace("DOWN", "") else "down"
    return "sig=%s temp=%.1f cool=%s hci=%s up=%.0f assoc=%s" % (
        sig.group(1) if sig else "?", int(rd("/sys/class/hwmon/hwmon0/temp1_input")) / 1000,
        rd("/sys/class/thermal/cooling_device0/cur_state"), hci, uptime(), assoc_age())


def udp_step(host, port, label, spec):
    """udp<limit mBm>:<datagram bytes>:<gap us>:<seconds>: paced UDP upload with /tmp/s31udp."""
    lim, size, gap, secs = (int(x) for x in spec.split(":"))
    sh("iw dev wlan0 set txpower limit %d" % lim)
    radio("wifi txstat on")
    out = sh("%s tx %s %d %d %d %d" % (os.environ.get("S31UDP", "/tmp/s31udp"), host, port, secs, size, gap)).strip()
    st = txstat()
    diag = txdiag() if DIAG else []
    radio("wifi txstat off")
    m = re.search(r"tx: (\d+) datagrams of (\d+) bytes in ([\d.]+) s", out)
    line = "%s udp lim=%d size=%d gap=%d sent=%s secs=%s" % (
        label, lim, size, gap, m.group(1) if m else "?", m.group(3) if m else "?")
    if st:
        en, comp, succ, retr, acks, bas, inba, widest, rtt = st
        line += " txstat=%d/%d/%d/%d,%d/%d/%d/%d,%d fpb=%.2f rpf=%.2f" % (
            en, comp, succ, retr, acks, bas, inba, widest, rtt // max(comp, 1),
            succ / max(comp, 1), retr / max(succ, 1))
    print(line + " " + status(), flush=True)
    for d in diag:
        print("#d " + d, flush=True)


def step(host, port, label, lim, n, blob):
    gw = gateway()
    if lim:
        sh("iw dev wlan0 set txpower limit %d" % lim)
    txp = re.search(r"txpower ([\d.]+)", sh("iw dev wlan0 info"))
    hw0 = {} if DIAG else hwstat()    # "txstat diag" clears these counters
    radio("wifi txstat on")
    each, t0 = [], time.time()
    for _ in range(n):
        try:
            each.append(BYTES * 8 / upload(host, port, blob) / 1e6)
        except OSError as e:
            each.append(0.0)
            print("# transfer failed: %s" % type(e).__name__, flush=True)
            time.sleep(1)
    dt = time.time() - t0
    st = txstat()
    diag = txdiag() if DIAG else []
    radio("wifi txstat off")
    hw1 = {} if DIAG else hwstat()
    good = sum(1 for e in each if e)
    line = "%s lim=%d txp=%s mbit=%.2f each=%s" % (
        label, lim, txp.group(1) if txp else "?", good * BYTES * 8 / dt / 1e6,
        ",".join("%.1f" % e for e in each))
    if st:
        en, comp, succ, retr, acks, bas, inba, widest, rtt = st
        line += " txstat=%d/%d/%d/%d,%d/%d/%d/%d,%d fpb=%.2f rpf=%.2f" % (
            en, comp, succ, retr, acks, bas, inba, widest, rtt // max(comp, 1),
            succ / max(comp, 1), retr / max(succ, 1))
    if hw1:
        line += " hw=" + ",".join("%s:%d" % (k, (hw1.get(k, 0) - hw0.get(k, 0)) & 0xffffffff) for k in HWNAMES if k in hw1)
    line += " " + status() + " gw=" + gw
    print(line, flush=True)
    for d in diag:
        print("#d " + d, flush=True)


def main():
    host, port = sys.argv[1].rsplit(":", 1)
    label = sys.argv[2]
    blob = os.urandom(BYTES)
    print("# %s %s, %d bytes per transfer, %s" % (
        sh("uname -r").strip(), sh("uname -v").split()[0], BYTES, status()), flush=True)
    for s in sys.argv[3:]:
        if s.startswith("sleep"):
            time.sleep(float(s[5:]))
        elif s.startswith("cmd:"):
            radio(s[4:])
            print("# cmd %s" % s[4:], flush=True)
        elif s.startswith("sh:"):
            print("# sh %s: %s" % (s[3:], sh(s[3:]).strip().replace("\n", " | ")), flush=True)
        elif s.startswith("udp"):
            udp_step(host, int(port), label, s[3:])
        elif s == "anareg":
            anareg()
        elif s == "caldata":
            caldata()
        elif s == "reconnect":
            sh("iw dev wlan0 disconnect")
            t0 = time.time()
            while time.time() - t0 < 60:
                time.sleep(1)
                if rd("/sys/class/net/wlan0/carrier") == "1" and "default via" in sh("ip route"):
                    break
            time.sleep(2)
            print("# reconnect: carrier %s after %.0f s, %s" % (
                rd("/sys/class/net/wlan0/carrier"), time.time() - t0, status()), flush=True)
        else:
            lim, _, n = s.partition("x")
            step(host, int(port), label, 0 if lim == "keep" else int(lim), int(n or 3), blob)


main()
