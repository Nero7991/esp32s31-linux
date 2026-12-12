# USB console replays its last 4 KiB forever: transmit race between the two cores (2026-12-12)

## The question

"During radio stage 3 a console capture grew to 153 MB in about five minutes. What is the board
sending, is the system dead, and did the cfg80211 work cause it?"

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0, two cores), console on USB Serial/JTAG
(`ttyGS1`, driver `drivers/tty/serial/esp32_acm.c`). Kernel: branch `esp32s31-zero/radio-wip`
before commit `4ef93a159`, image `#10 SMP Fri Dec 11 23:13` (MST). Symptom numbers: 1,022,976
and 1,034,752 bytes received in two consecutive 2 s windows; the same 4096 bytes repeated
(49 repeats in the last 200,000 bytes of the capture, spacing exactly 4096).

## The answer

A race in the console driver, not in the radio code. `esp32s3_acm_int()` drained the tty transmit
buffer (`uart_port_tx_limited()`) without the port lock, while the serial core calls
`start_tx()`, which drains the same buffer, with the lock held and possibly on the other core.
When both ran at once the buffer's read index went past its write index, the buffer then looked
almost 4 GB full, and the driver sent the 4096-byte ring over and over. Fixed by taking the
port lock around the transmit part of the interrupt handler (kernel commit `4ef93a159`).

The system was alive throughout: the shell kept running the queued commands and their output
appeared inside the repeating window.

## Procedure

1. Look at the capture instead of the size: `head -c` for where it starts, then search the tail
   for the period (count occurrences of the last 300 bytes in the last 200 kB and the distance
   between them). Period 4096 = the size of the tty transmit ring, so the data is old output
   being replayed, not new messages. Count `Oops`, `BUG`, `rcu:` in the whole file and check
   that every hit is inside the replayed window (they were: text of the typed commands).
2. Is the board alive: open the port, count bytes for 2 s, send a newline, look at the last
   bytes. The window content had moved on (later lines of the scan summary), so user space was
   running and writing.
3. Read the driver for who moves the ring's read index: `start_tx()` (serial core, port lock
   held) and the transmit-empty interrupt (no lock).
4. Why now and not in the three runs before: those runs began with a write to `/proc/s31radio`,
   which pins the writing shell (and its children) to CPU 0, the CPU that takes the USB
   interrupt (`/proc/interrupts`: `esp32s3-acm` count only in the CPU0 column). The failing run
   had no such write, so shell processes could run on CPU 1 while the interrupt ran on CPU 0.
5. Reproduce on the unfixed kernel with an unpinned shell (`out/stage3/flood-test.py`, a
   console runner that stops when one command produces more than 400 kB): paced output only,
   then paced output with wlan0 up and scanning.
6. Fix, rebuild, run the same sequence, more of it.

`esptool` could still enter download mode and reset the board while it was flooding.

## Evidence

Before the fix (`#10`), unpinned shell:

```
25 x "s31p cat /proc/meminfo | tail -3"            no flood
12 x "s31p cat /proc/meminfo" (about 50 lines)     no flood
ip link set wlan0 up, then "s31scan wlan0 flush":
FLOOD after command 22: 's31scan wlan0 flush; echo done9' (400031 bytes and counting)
```

That is the ninth scan summary (15 paced lines each). The first occurrence (the 153 MB capture)
was in the first scan summary after boot, three lines in:

```
bss  2 freq 2412.0 signal -47.00 cap (0x1c11) bi 100 ssid_len 14 src presp RSN HT HE WPS seen_ms  2bss  3 freq ...
```

followed by the repeating window.

After the fix (`#11 SMP Fri Dec 11 23:25:18 MST 2026`), unpinned shell, wlan0 up:

```
no flood, 40 commands      (36 scans queued; 18 summaries inside the capture)
no flood, 41 commands      (40 scans; 58 summaries in the capture, the rest of the first run included)
787 bss lines, 1 short
```

76 scan summaries without a replay. With one failure in 9 before, 76 clean ones by chance
would be about (8/9)^76 = 0.01 %.

The fix:

```c
	if (status & USB_SERIAL_JTAG_SERIAL_IN_EMPTY_INT_ST) {
		uart_port_lock(port);
		esp32s3_acm_txint(port);
		uart_port_unlock(port);
	}
```

## Measured and REJECTED (do not retry)

- "The kernel crashed or loops in an oops." No oops, BUG or RCU stall text outside the replayed
  window; the shell answered and made progress.
- "The cfg80211 driver or `iw` causes it." The first three stage 3 runs (9 scans, same image
  apart from the frame classification) had no replay, with the shell pinned to CPU 0; the
  driver does not touch the console. Without the radio active the replay did not occur in 37
  paced outputs, so radio activity raises the rate (it keeps CPU 1 busy and moves the shell
  around), but it is not the cause.
- "A long burst overflows something." The replay started in the middle of paced output
  (20 ms per line).

## Measurement traps hit

- A capture script without a size limit wrote 153 MB before anyone looked. `flood-test.py` stops
  at 400 kB per command; `console-run.py` still has no limit.
- `grep -c Oops` on the capture returned 60124: every hit was the text of my own command line
  (`grep "...WARN\|BUG\|Oops"`) inside the replayed window.
- A `/proc/s31radio` write pins the shell to CPU 0 for good (stage 1a watchdog design). Any
  test that begins with one hides this race, and anything else that depends on the shell moving
  between CPUs.
- The runner's "quiet for 1.5 s" rule sends the next command while a scan (2.5 s, silent) is
  still running. The commands are not lost, they run later, so the number of results in one
  capture does not match the number of commands sent in it.

## Open, not yet answered

- "Large output bursts get corrupted" (earlier records) may be the same race in a milder form
  (indices crossing without wrapping). Not retested with the fix; one of 787 summary lines
  was still short after it.
- The receive path (`esp32s3_acm_rxint`) takes the lock itself; the loss of bytes under
  sustained input is a different problem and is unchanged.
- The fix is not in the fork's base branch `esp32s31-zero/v6.18`, only on `radio-wip`, and the
  hello-python and non-XIP images do not have it.
