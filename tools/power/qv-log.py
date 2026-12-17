#!/usr/bin/env python3
"""Log what a QuickVolt bench supply measures, next to what the board reports.

Usage:
  qv-log.py --qv HOST --out DIR [--label NAME] [--seconds N]
            [--board root@ADDR] [--board-every SECONDS] [--expect-volts V]

READ ONLY. This script never sends a command to the supply: it opens the firmware's
telemetry WebSocket (ws://HOST/ws) without credentials, which the firmware allows for
receiving telemetry only (a socket without the Authorization header cannot set anything,
quickvolt-firmware test/integration/ws_control.py, case 2), and reads GET /api/status
once. There is no code path here that writes a setpoint, switches the output or claims
ownership; set the supply by hand on its front panel or in its web page before a run.

What it writes into DIR:
  qv.csv     host time, seconds since start, v, i (A), the supply's own temp, set, ilim,
             state, faults, seq; one row per telemetry frame (every 150 ms, slower when
             the supply is in its low-power mode)
  board.csv  host time, seconds since start, then the board's fields (below), if --board
  status.json  the supply's /api/status at the start
  summary.txt  mean, median, min, max of i and of v*i, per run; the same for board fields

Board side (--board): one ssh session for the whole run, running a shell loop on the
board that prints, every --board-every seconds (default 10): the die temperature, the
idle frequency counters of /proc/s31idle (if the kernel has it), cpuidle usage and time
of each state per CPU, and the idle and total jiffies of /proc/stat. The session itself
is load and Wi-Fi traffic; keep --board-every long, and run the same way in A and B.
Without --board the board side is not logged (Wi-Fi only measurements over the USB
console: log it separately and join by time).

Exit when --seconds have passed or on Ctrl-C; summary.txt is written either way.
Record: docs/power/2026-12-17_stage3-idle-freq-prep.md, section "Measurement plan".
"""
import argparse
import asyncio
import csv
import datetime as dt
import json
import os
import shlex
import statistics
import subprocess
import sys
import time
import urllib.request

try:
    import websockets
except ImportError:
    sys.exit("needs the Python package websockets (pip install websockets)")

BOARD_LOOP = r"""
while :; do
  t=$(cat /sys/class/hwmon/hwmon0/temp1_input 2>/dev/null)
  s=$(grep '^cpu ' /proc/stat | awk '{print $5, $2+$3+$4+$5+$6+$7+$8}')
  q=""
  if [ -r /proc/s31idle ]; then
    q=$(awk '/^last_in/ {printf "last_in=%s inhibited=%s down=%s up=%s ", $2, $4, $6, $8}
             /^low_time_us/ {printf "low_us=%s ", $2}
             /^switch_down_ns/ {printf "down_ns=%s up_ns=%s ", $3, $8}' /proc/s31idle)
  fi
  c=""
  for d in /sys/devices/system/cpu/cpu[0-9]/cpuidle/state[0-9]; do
    [ -d "$d" ] || continue
    n=$(echo "$d" | sed 's|.*/cpu\([0-9]\)/cpuidle/state\([0-9]\)|c\1s\2|')
    c="$c${n}_usage=$(cat $d/usage) ${n}_us=$(cat $d/time) "
  done
  echo "S31LOG temp_mC=$t idle_jiffies=${s% *} total_jiffies=${s#* } $q$c"
  sleep @EVERY@
done
"""


def now_iso():
    return dt.datetime.now().isoformat(timespec="milliseconds")


def get_status(host, timeout=5):
    with urllib.request.urlopen("http://%s/api/status" % host, timeout=timeout) as r:
        return json.loads(r.read().decode())


def stats(vals):
    if not vals:
        return "n 0"
    return "n %d  mean %.5f  median %.5f  min %.5f  max %.5f" % (
        len(vals), statistics.fmean(vals), statistics.median(vals), min(vals), max(vals))


async def read_qv(args, t0, rows, stop):
    url = "ws://%s/ws" % args.qv
    fields = ["v", "i", "temp", "set", "ilim", "state", "faults", "seq"]
    with open(os.path.join(args.out, "qv.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["time", "t_s"] + fields)
        while not stop.is_set():
            try:
                # No additional_headers: an unauthenticated socket receives telemetry and
                # cannot command anything. Nothing is ever sent on it by this script.
                async with websockets.connect(url, open_timeout=10, ping_interval=20) as ws:
                    while not stop.is_set():
                        try:
                            msg = await asyncio.wait_for(ws.recv(), timeout=1.0)
                        except asyncio.TimeoutError:
                            continue
                        try:
                            d = json.loads(msg)
                        except ValueError:
                            continue
                        if not isinstance(d, dict) or "v" not in d or "i" not in d:
                            continue
                        t = time.time() - t0
                        w.writerow([now_iso(), "%.3f" % t] + [d.get(k, "") for k in fields])
                        f.flush()
                        rows.append((t, float(d["v"]), float(d["i"]), d.get("state", ""),
                                     d.get("set", "")))
                        st = d.get("state", "")
                        if st not in ("RUNNING", "CURRENT_LIMIT") and not args._warned_state:
                            print("warning: supply state %r: output is not on, nothing to measure "
                                  "(this script will not switch it on)" % st, file=sys.stderr)
                            args._warned_state = True
                        if args.expect_volts is not None and d.get("set") not in (None, "") \
                                and abs(float(d["set"]) - args.expect_volts) > 0.25 \
                                and not args._warned_set:
                            print("warning: supply setpoint %s V, expected %.2f V: check the "
                                  "front panel (this script will not change it)"
                                  % (d.get("set"), args.expect_volts), file=sys.stderr)
                            args._warned_set = True
            except (OSError, websockets.exceptions.WebSocketException) as e:
                print("qv: %s; reconnecting in 2 s" % e, file=sys.stderr)
                await asyncio.sleep(2)


async def read_board(args, t0, brows, stop):
    loop_sh = BOARD_LOOP.replace("@EVERY@", str(int(args.board_every)))
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", "ServerAliveInterval=30", args.board,
           "sh -c " + shlex.quote(loop_sh)]
    proc = await asyncio.create_subprocess_exec(*cmd, stdout=asyncio.subprocess.PIPE,
                                                stderr=asyncio.subprocess.DEVNULL)
    keys = None
    with open(os.path.join(args.out, "board.csv"), "w", newline="") as f:
        w = csv.writer(f)
        try:
            while not stop.is_set():
                try:
                    line = await asyncio.wait_for(proc.stdout.readline(), timeout=1.0)
                except asyncio.TimeoutError:
                    continue
                if not line:
                    print("board: ssh session ended", file=sys.stderr)
                    break
                line = line.decode(errors="replace").strip()
                if not line.startswith("S31LOG "):
                    continue
                kv = dict(x.split("=", 1) for x in line[7:].split() if "=" in x)
                if keys is None:
                    keys = list(kv)
                    w.writerow(["time", "t_s"] + keys)
                t = time.time() - t0
                w.writerow([now_iso(), "%.3f" % t] + [kv.get(k, "") for k in keys])
                f.flush()
                brows.append((t, kv))
        finally:
            if proc.returncode is None:
                proc.terminate()
                await proc.wait()


def summary(args, rows, brows, started):
    lines = ["label %s" % args.label, "started %s" % started, "supply %s" % args.qv]
    if rows:
        lines.append("duration_s %.1f" % (rows[-1][0] - rows[0][0]))
        lines.append("current_A  " + stats([r[2] for r in rows]))
        lines.append("voltage_V  " + stats([r[1] for r in rows]))
        lines.append("power_W    " + stats([r[1] * r[2] for r in rows]))
        lines.append("states     %s" % sorted({r[3] for r in rows}))
        lines.append("setpoints  %s" % sorted({str(r[4]) for r in rows}))
    else:
        lines.append("no telemetry received")
    if brows:
        t = [float(b[1]["temp_mC"]) / 1000 for b in brows if b[1].get("temp_mC")]
        lines.append("board_temp_C " + stats(t))
        first, last = brows[0][1], brows[-1][1]
        for k in last:
            if k == "temp_mC":
                continue
            try:
                lines.append("board_delta %s %d" % (k, int(last[k]) - int(first[k])))
            except (ValueError, KeyError):
                pass
    text = "\n".join(lines) + "\n"
    open(os.path.join(args.out, "summary.txt"), "w").write(text)
    print(text, end="")


async def main(args):
    os.makedirs(args.out, exist_ok=True)
    started = now_iso()
    try:
        st = get_status(args.qv)
        json.dump(st, open(os.path.join(args.out, "status.json"), "w"), indent=1)
        print("supply: fw %s state %s" % (st.get("fw"), st.get("state")))
    except (OSError, ValueError) as e:
        print("warning: GET /api/status failed: %s" % e, file=sys.stderr)
    t0 = time.time()
    rows, brows = [], []
    stop = asyncio.Event()
    tasks = [asyncio.create_task(read_qv(args, t0, rows, stop))]
    if args.board:
        tasks.append(asyncio.create_task(read_board(args, t0, brows, stop)))
    try:
        if args.seconds:
            await asyncio.sleep(args.seconds)
        else:
            await asyncio.Event().wait()
    except asyncio.CancelledError:
        pass
    finally:
        stop.set()
        await asyncio.gather(*tasks, return_exceptions=True)
        summary(args, rows, brows, started)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--qv", required=True, help="supply address (host name or IP)")
    ap.add_argument("--out", required=True, help="directory for the logs")
    ap.add_argument("--label", default="run")
    ap.add_argument("--seconds", type=float, default=0, help="0: until Ctrl-C")
    ap.add_argument("--board", help="ssh target on the board, e.g. root@<addr>")
    ap.add_argument("--board-every", type=float, default=10)
    ap.add_argument("--expect-volts", type=float, help="warn if the setpoint differs by > 0.25 V")
    a = ap.parse_args()
    a._warned_state = a._warned_set = False
    try:
        asyncio.run(main(a))
    except KeyboardInterrupt:
        pass
