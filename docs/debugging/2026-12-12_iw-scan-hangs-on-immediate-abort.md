# `iw dev wlan0 scan` never returns when the driver aborts the scan at once (2026-12-12)

## The question

"While testing the stage 4 connect path: `iw dev wlan0 connect s31-no-such-network`, 300 ms
later `iw dev wlan0 scan > /tmp/s.txt`. The `iw scan` never returned and the console took no
further command. Is the command thread of the new driver code stuck?"

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: Linux 6.18 fork, branch
`esp32s31-zero/radio-wip`, first stage 4 build (`#12 SMP Sat Dec 12 00:09:44 MST 2026`), `iw`
6.9. Symptom numbers: the shell stayed blocked until Ctrl-C more than a minute later; the six
following steps of the test run were typed into the blocked shell and never ran.

## The answer

The driver was not stuck. It accepted the scan request and reported it as aborted 9 ms later
(the library cannot scan while it connects). `iw scan` triggers the scan first and starts
listening for the result afterwards, on the same socket; an abort that arrives inside that
window is lost and `iw` waits for ever. The `iw` source says so itself. Fix in the driver:
`.scan` returns -EBUSY while a connection attempt runs or is queued, so the request is
refused instead of accepted and aborted.

## The procedure that produced it

1. Ctrl-C on the console (`scripts/console-run.py <port> <log> $'\x03' 'echo alive'`), to tell
   a blocked foreground process from a dead board. The shell answered: the kernel was fine.
2. `ps`: no `iw scan` left, only the `iw event` logger. The blocked process was `iw`, not a
   kernel thread (controls for "the command thread hangs in the payload").
3. `echo "wifi stat" > /proc/s31radio`: `scans 1 (ok 0, aborted 1, not started 0), scan
   pending 0`. The driver had finished the scan and held no request (controls for "cfg80211
   was never told").
4. The `iw event -t` log that ran in the background during the test: shows what cfg80211
   really sent, with times.
5. A new `iw dev wlan0 scan trigger` and a look at the kernel log: scan 2 ran normally, so the
   command thread worked.
6. Read `scan.c` of `iw` 6.9 (`src/out-radio/build/iw-6.9/scan.c`, `handle_scan_combined`).

## The evidence

`iw event -t` during the test (times are the kernel's):

```
93.394195: wlan0 (phy #0): scan started
93.403598: wlan0 (phy #0): scan aborted: 2412 2417 2422 2427 2432 2437 2442 2447 2452 2457 2462, ""
95.411472: wlan0 (phy #0): timed out
```

Kernel log around it:

```
[   93.009705] s31radio: glue: esp_wifi_connect 0 (0x0), join not allowed
[   93.010091] s31radio: cfg80211: connect: started, ssid_len 19, bssid any, channel hint 0, join locked
[   95.461027] s31radio: event WIFI_EVENT id 5, 41 bytes, first word 2d313373
[   95.466423] s31radio: cfg80211: connect failed after 2475 ms: reason 201 (NO_AP_FOUND), ...
[  177.813878] s31radio: cfg80211: stat: wlan0 up, opens 1 stops 0, scans 1 (ok 0, aborted 1, not started 0), scan pending 0
```

`iw` 6.9, `scan.c`:

```
	/*
	 * WARNING: DO NOT COPY THIS CODE INTO YOUR APPLICATION
	 *
	 * This code has a bug, which requires creating a separate
	 * nl80211 socket to fix:
	 * It is possible for a NL80211_CMD_NEW_SCAN_RESULTS or
	 * NL80211_CMD_SCAN_ABORTED message to be sent by the kernel
	 * before (!) we listen to it, because we only start listening
	 * after we send our scan request.
	 ...
	if (listen_events(state, ARRAY_SIZE(cmds), cmds) ==
					NL80211_CMD_SCAN_ABORTED) {
```

After the fix (build `#13`), same sequence with `scan trigger`:

```
E
rc=0
command failed: Resource busy (-16)
rc=240
```

and in the three `s31conn` runs on `#13` (111 connects, 60 scans between them): `0 scans
aborted` in the `iw event` log of each run.

## Measured and REJECTED (do not retry)

- "The command thread is stuck in the payload (in `esp_wifi_disconnect` or the event wait)."
  `wifi stat` answered, the scan counter had moved, the next scan ran.
- "cfg80211 never got `cfg80211_scan_done`." The abort is in the `iw event` log 9 ms after
  the start.
- "The board crashed." The shell answered after Ctrl-C; no oops in the log.

## Measurement traps hit

- `scripts/console-run.py` keeps typing the following steps into a blocked shell. They are
  echoed but not run (Ctrl-C then discards them), so the rest of that capture looks like
  commands without output. Six test steps were lost that way and had to be repeated.
- The aborted path of `s31c_do_scan` printed nothing in that build, so the kernel log alone
  suggested that the scan command had never been taken. The counters in `wifi stat` and the
  `iw event` log told the real story.
- Stage 3 had tested "interface down during a scan" only with `iw dev wlan0 scan trigger`
  (which does not wait), so this `iw` behaviour was not seen then. That abort comes after
  hundreds of milliseconds anyway; the race needs an abort within a few milliseconds.

## Open, not yet answered

- A scan request that is queued just before a connect request still runs first, completely
  (2.5 s), and the connect waits for it. Not a hang; not changed.
- Other ways to get an abort within milliseconds remain: `ip link set wlan0 down` right after
  `iw scan` was started, and a scan request for an interface whose library is not started.
  Both would need two shells at the same moment; neither was tried.
- `iw` itself is unchanged. A script that must not hang should use `iw ... scan trigger` and
  then `iw ... scan dump`, or `iw event`.
