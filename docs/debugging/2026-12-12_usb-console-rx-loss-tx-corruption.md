# USB console: lost input and corrupted output (2026-12-12)

## The question

"The USB Serial/JTAG console of Linux on the ESP32-S31 is unreliable in both directions. It
drops received bytes under sustained input (pushing a file as base64 through the shell fails,
long pasted command lines can lose characters), and large output bursts arrive with duplicated
and merged characters (seen dumping about 440 lines from /proc; pacing with usleep per line
hides it). What causes each, and can the driver be fixed? The next test types a Wi-Fi
passphrase over this console."

Date: 2026-12-12. Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0, two cores), console
on the chip's USB Serial/JTAG port (`ttyGS1`, driver `drivers/tty/serial/esp32_acm.c`), through
a USB hub to a Linux 6.8 host (`cdc_acm`, pySerial). Kernel: fork branch
`esp32s31-zero/radio-wip`, Buildroot output `src/out-radio`, busybox 1.37.0 shell.

Builds compared:

| Build | Driver | Purpose |
|---|---|---|
| `#24 SMP Sat Dec 12 03:17:48 MST 2026` | `37f9ba021`, has the transmit lock fix `4ef93a159` | what the board ran; baseline |
| `#25 SMP Sat Dec 12 03:56:04 MST 2026` | `#24` with the transmit lock fix taken out again (not committed) | what the driver was when both symptoms were recorded (2026-12-11) |
| `#26 SMP Sat Dec 12 04:10:02 MST 2026` | `150912a1c`: `#24` plus the two commits of this record | result |

Symptom numbers as recorded on 2026-12-11: none. Both entries were observations ("the
here-document ended early", "duplicated and merged characters"), written down without a count.
The numbers below are the first ones.

## The answer

**Output (duplicated and merged characters): the transmit race between the two cores that
`4ef93a159` already fixed.** It is the same fault as the 4 KiB replay
(`2026-12-12_usb-console-replay-tx-race.md`); doubled characters are what it sends just before
the replay starts. With the lock taken out again (`#25`) 97 of 100 echoed lines came back wrong
and the console went into the replay within 0.4 s; with the lock (`#24`, `#26`) there was no
missing, duplicated or corrupted line in 21 runs (4.4 MB) of unpaced output, with and without
the radio scanning and with kernel messages printed at the same time (kernel messages do land
between and inside lines; they are complete and were taken out before comparing).

**Input (lost bytes): not reproduced as a driver fault on any of the three builds.** The driver
took every byte the host sent out of the hardware in every test (its `rx` counter matched the
bytes sent, more than 10 MB in total), and on the two builds with the lock the shell read 1890
typed or pasted lines without one wrong character. Two things were found that explain reports of lost input:

1. On a kernel without the lock fix, whatever the host reads back (an echo, a checksum, a
   prompt) can be garbage or stale output, which looks like the input was damaged. `push-file.py`
   reported `MISMATCH` 3 of 3 times while the console was replaying; the checksum line it
   read was replayed text, so the result says nothing about the file (not checked further).
2. A real loss that had not been hit yet: the driver had no flow control, so with a reader
   slower than the host the bytes piled up in the tty flip buffer and were dropped silently
   when it was full. Sending 1,988,000 bytes to a reader that started 12 s late delivered
   1,315,204 (672,796 lost, no counter). Fixed in `88f056be9`: the same test now delivers all
   of it.

Whether the 2026-12-11 base64 failure was the first, the second or something else was not
determined; see "Open".

## Procedure

Every step uses `scripts/console-stress.py` (new). It prints one `RESULT` line per test and
reads the driver's byte counters from `/proc/tty/driver/esp32s3-acm` before and after.

1. **Baseline on the build the board runs (`#24`), idle.** `tx` (3000 numbered lines, unpaced,
   once through `cat` of a tmpfs file and once line by line from awk), `rx` (142 kB of numbered
   lines to `cat > file`, then size, md5 and a per-line check on the board), `rxraw` (200 kB of
   random bytes to `head -c N` in raw mode; lost bytes show as filler the host has to add),
   `line` (63-character lines to a `read` loop, pasted and typed, read-back and echo compared),
   `paste` (200 and 900 character command lines at the prompt), `tail` (output ending on a full
   64-byte USB packet), the existing `push-file.py`. Isolates: does anything fail at all on
   the current kernel. The `rx` counter isolates loss before the driver from loss after it.
2. **The same under load**: `wlan0` up with scans in a loop and a passive BLE scan in a loop
   in the background (both cores busy, radio interrupts, kernel messages on the console).
   Isolates: load dependence, and the console's synchronous path sharing the port with tty
   output.
3. **A/B on the transmit lock**: build `#25` = `#24` with the lock of `4ef93a159` removed, same
   tests. Isolates: whether the recorded symptoms belong to the driver as it was on
   2026-12-11.
4. **A reader that does not read**: `rx --hold 12` (the sink starts after 12 s) and `rx --slow`
   (a shell `read` loop, about 3 kB/s). Isolates: what happens to input the tty cannot hand
   on, i.e. flow control.
5. **Fix, build `#26`, repeat 1, 2 and 4**, then the regression checks (shell, Wi-Fi scan, BLE
   scan).
6. **Here-documents at the prompt** (the method the old `push-file.py` used), with and without
   echo, with a host that reads while it writes and one that does not. Isolates: the shell's
   line editor and the host from the driver.

Build and flash, as for the radio work:

```
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh && tools/radio-payload/flash-radio.sh <port> kernel-only
# then check "uname -v" on the board before testing
```

## Evidence

### 1. `#24`, idle: nothing fails

```
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 seconds=0.8 bytes_per_s=285710 expected_bytes=216000 counters[rx+137 tx+216312] OK
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 seconds=0.7 bytes_per_s=309696 expected_bytes=216000 counters[rx+133 tx+216306] OK
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 seconds=0.7 bytes_per_s=306507 expected_bytes=216000 counters[rx+137 tx+216313] OK
RESULT tx lines=3000 width=70 mode=direct missing=0 duplicated=0 corrupted=0 seconds=3.2 bytes_per_s=67153 expected_bytes=216000 counters[rx+241 tx+216423] OK
RESULT line count=100 width=63 paste chunk=4096 wrong_read=0 wrong_echo=0 seconds=5.0 counters[rx+6553 tx+14121] OK
RESULT line count=30 width=63 char_delay=0.005 wrong_read=0 wrong_echo=0 seconds=10.6 counters[rx+2073 tx+4462] OK
RESULT line count=20 width=300 paste chunk=4096 wrong_read=0 wrong_echo=0 seconds=1.0 counters[rx+6172 tx+12558] OK
RESULT rx lines=2000 width=70 chunk=4096 delay=0.0 sent_bytes=142000 board_bytes=142000 lost=0 board_lines=2000 bad_lines=0 send_seconds=0.7 total_seconds=1.8 bytes_per_s=208538 counters[rx+142132 tx+290] OK
RESULT rx lines=2000 width=70 chunk=64 delay=0.002 sent_bytes=142000 board_bytes=142000 lost=0 board_lines=2000 bad_lines=0 send_seconds=4.9 total_seconds=5.5 bytes_per_s=29190 counters[rx+142132 tx+289] OK
RESULT rxraw bytes=200000 chunk=4096 delay=0.0 lost=0 md5=match send_seconds=0.9 total_seconds=1.1 bytes_per_s=227096 counters[rx+200146 tx+303] OK
RESULT paste count=20 width=200 chunk=4096 delay=0.0 wrong=0 seconds=6.0 counters[rx+4472 tx+9074] OK
RESULT paste count=10 width=900 chunk=4096 delay=0.0 wrong=0 seconds=5.5 counters[rx+9274 tx+18920] OK
RESULT rx sink=read-loop lines=1500 width=70 chunk=4096 delay=0.0 sent_bytes=106500 board_bytes=106500 lost=0 board_lines=1500 bad_lines=0 send_seconds=0.5 total_seconds=34.9 bytes_per_s=206121 counters[rx+106703 tx+355] OK
RESULT tail sizes=[63, 64, 65, 128, 192] held_back=[] OK
push-file.py as it was (256 bytes per 0.2 s, here-document): 3 kB OK, 20 kB OK, 150 kB OK
```

The one `FAIL` in this series was a kernel message (`random: crng init done`) printed in the
middle of a test line; see the traps.

### 2. `#24`, radio scanning in the background: nothing fails

```
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 seconds=1.0 bytes_per_s=214127 expected_bytes=216000 counters[rx+137 tx+216316] OK
RESULT tx lines=3000 width=70 mode=direct missing=0 duplicated=0 corrupted=3 ... FAIL      (the 3 are complete kernel message lines of the scan)
RESULT rx sink=cat lines=2000 width=70 chunk=4096 delay=0.0 sent_bytes=142000 board_bytes=142000 lost=0 board_lines=2000 bad_lines=0 ... counters[rx+142132 tx+289] OK
RESULT rxraw bytes=200000 chunk=4096 delay=0.0 lost=0 md5=match ... counters[rx+200146 tx+305] OK
RESULT line count=100 width=63 paste chunk=4096 wrong_read=0 wrong_echo=1 ... FAIL         (the 1 is a kernel message inside the echo)
RESULT paste count=20 width=200 chunk=4096 delay=0.0 wrong=0 seconds=7.8 counters[rx+4474 tx+9079] OK
```

### 3. `#25`, the lock taken out: the recorded output symptom, at once

Output alone and input alone still pass. Input with echo (both directions at once, which is
what makes `start_tx()` and the transmit interrupt run at the same time) breaks it:

```
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 kernel_lines=0 ... counters[rx+136 tx+216308] OK
RESULT tx lines=3000 width=70 mode=direct missing=0 duplicated=0 corrupted=0 kernel_lines=0 ... counters[rx+239 tx+216418] OK
RESULT rx sink=cat hold=0 lines=2000 ... sent_bytes=142000 board_bytes=142000 lost=0 ... counters[rx+142132 tx+287] OK
RESULT line count=100 width=63 paste chunk=4096 wrong_read=97 wrong_echo=96 seconds=0.4 counters[rx+6553 tx+731559] FAIL
RESULT paste count=20 width=200 chunk=4096 delay=0.0 wrong=20 seconds=5.0 counters[rx+4550 tx+2882928] FAIL
bytes in 2 s idle: 1011968
push-file.py 3 kB while it replays: MISMATCH, MISMATCH, MISMATCH
push-file.py after a reset, before any echo-heavy test: 3 kB OK x3, 20 kB OK x3
```

What the host received at the moment it broke (third line of the `line` test). The line is
complete, then single characters come twice, then old content of the 4 KiB transmit ring (lines
of the `tx` test that ran a minute earlier):

```
GOT:}"L6$P#8odNXR1yHnG +A(3cCcYse`u5'%&2/C];,5C-<dY&_P>]2hMqBgNjjNM:ENDD

22446688AACCEEGGIIKKMMOOQQSSUUWXYZa
T02973 abcdefghijcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZa
T02975 abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZa
```

`rx+6553` is the same as in the good runs: the board received all the input, the damage is on
the way out. `tx+731559` against 14,121 expected is the replay. In the tail of the capture the
last 300 bytes repeat at a distance of 4096.

### 4. No flow control (`#24` receive path, measured on `#25`)

```
RESULT rx sink=cat hold=8  lines=8000  ... sent_bytes=568000  board_bytes=568000  lost=0      ... counters[rx+568141 tx+297] OK
RESULT rx sink=cat hold=8  lines=12000 ... sent_bytes=852000  board_bytes=852000  lost=0      ... counters[rx+852140 tx+295] OK
RESULT rx sink=cat hold=12 lines=28000 ... sent_bytes=1988000 board_bytes=1315204 lost=672796 board_lines=18524 bad_lines=0 send_seconds=10.4 ... counters[rx+1988156 tx+295] FAIL
```

The driver read all 1,988,156 bytes from the hardware in 10 s; the tty kept the first 1.3 MB
and dropped the rest. Nothing is counted anywhere. The board also sent XOFF and XON characters
to the host (2 of each in the capture of the `rx` tests): the port has `ixoff` set and the
serial core, having no other means, asks the other side to stop in band.

### 5. `#26`, fixed

```
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 kernel_lines=0 seconds=0.5 bytes_per_s=394278 ... counters[rx+137 tx+216309] OK
RESULT tx lines=3000 width=70 mode=direct missing=0 duplicated=0 corrupted=0 kernel_lines=0 seconds=2.8 ... counters[rx+241 tx+216422] OK
RESULT rx sink=cat hold=0 lines=2000 ... sent_bytes=142000 board_bytes=142000 lost=0 ... counters[rx+142131 tx+284] OK
RESULT rxraw bytes=200000 chunk=4096 delay=0.0 lost=0 md5=match ... counters[rx+200146 tx+303] OK
RESULT line count=100 width=63 paste chunk=4096 wrong_read=0 wrong_echo=0 seconds=5.0 counters[rx+6553 tx+14122] OK
RESULT paste count=20 width=200 chunk=4096 delay=0.0 wrong=0 seconds=6.4 counters[rx+4474 tx+9077] OK
RESULT rx sink=read-loop hold=0 lines=600 ... sent_bytes=42600 board_bytes=42600 lost=0 ... send_seconds=6.3 total_seconds=6.9 bytes_per_s=6779 counters[rx+42803 tx+356] OK
RESULT rx sink=cat hold=12 lines=28000 ... sent_bytes=1988000 board_bytes=1988000 lost=0 board_lines=28000 bad_lines=0 send_seconds=27.0 total_seconds=27.6 ... counters[rx+1988142 tx+298] OK
RESULT tail sizes=[63, 64, 65, 128, 192] held_back=[] OK
```

`send_seconds` shows the flow control: the host's write now takes as long as the board needs
(6.3 s into the slow reader, where it took 0.1 s before and the data sat in the tty). No XOFF
or XON byte in any capture of this build.

With `wlan0` scanning and BLE scanning in loops in the background:

```
RESULT line count=200 width=63 paste chunk=4096 silent wrong_read=0 wrong_echo=1 kernel_lines=8 ... FAIL   (echo before "read -s" started, see traps)
RESULT line count=60 width=63 char_delay=0.01 silent wrong_read=0 wrong_echo=0 kernel_lines=27 seconds=42.4 counters[rx+3996 tx+4683] OK
RESULT line count=200 width=63 paste chunk=4096 wrong_read=0 wrong_echo=0 kernel_lines=6 seconds=10.7 counters[rx+12950 tx+27917] OK
RESULT tx lines=3000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 kernel_lines=0 seconds=1.5 ... counters[rx+137 tx+216316] OK
RESULT tx lines=3000 width=70 mode=direct missing=0 duplicated=0 corrupted=0 kernel_lines=3 seconds=5.1 ... counters[rx+241 tx+216426] OK
RESULT rx sink=cat hold=0 lines=2000 ... sent_bytes=142000 board_bytes=142000 lost=0 ... counters[rx+142132 tx+289] OK
RESULT rxraw bytes=200000 chunk=4096 delay=0.0 lost=0 md5=match ... counters[rx+200146 tx+304] OK
RESULT paste count=20 width=200 chunk=4096 delay=0.0 wrong=0 seconds=8.4 counters[rx+4474 tx+9078] OK
```

Kernel messages at the same time as tty output (the console's synchronous path against the
interrupt path): all messages arrive, no tty line is damaged.

```
RESULT tx lines=3000 width=70 mode=direct missing=0 duplicated=0 corrupted=0 kernel_lines=200 kmsg_sent=200 kmsg_seen=200 seconds=6.2 ... OK
RESULT tx lines=6000 width=70 mode=cat missing=0 duplicated=0 corrupted=0 kernel_lines=200 kmsg_sent=200 kmsg_seen=200 seconds=3.7 ... OK
```

`push-file.py`, rewritten to send without pacing to `base64 -d` on the tty:

```
3000 bytes in 0.1 s OK
20000 bytes in 0.2 s OK
150000 bytes in 1.1 s OK
1000000 bytes in 8.0 s OK
1000000 bytes in 7.2 s OK
```

Regression checks on `#26`: shell prompt after boot; `ip link set wlan0 up; iw dev wlan0 scan |
grep -c ^BSS` gave 15 and 14; `s31bt up; s31bt lescan 5` gave 649 reports, 57 advertisers;
`dmesg | grep -c 'WARN\|BUG\|Oops\|Call Trace'` gave 0.

Three more rounds of the whole set on `#26` (idle): 24 of 24 `RESULT` lines `OK`, among them
6 `tx` runs with `missing=0 duplicated=0 corrupted=0` (3 with `kmsg_sent=100 kmsg_seen=100`),
6 `line` runs with `wrong_read=0 wrong_echo=0`, 9 `rx` and `rxraw` runs with `lost=0`. All
`RESULT` lines of this record are in `docs/logs/2026-12-12_hw-console-stress.txt`.

### 6. Here-documents at the prompt (`#26`)

```
heredoc lines=300  echo=off sent=23400  board=23400  md5=match seconds=0.6  driver_rx+23495
heredoc lines=1500 echo=off sent=117000 board=117000 md5=match seconds=2.3  driver_rx+117095
heredoc lines=300  echo=on  sent=23400  board=23400  md5=match seconds=18.6 driver_rx+23485
heredoc lines=1500 echo=on  sent=117000 board=117000 md5=match seconds=68.1 driver_rx+117085
heredoc lines=300  echo=on, host does not read while writing: host write blocked, pySerial "Write timeout" after 120 s
```

With echo on the shell's line editor handles every character itself and manages about
1.5 kB/s; without echo it is 40 kB/s or more. Nothing is lost either way.

### The fixes

`88f056be9 serial: esp32_acm: hold input in the FIFO while the tty is throttled`:
`throttle()` and `unthrottle()` with `UPSTAT_SYNC_FIFO` (the serial core then calls them
whatever the termios flags are). While throttled the receive interrupt is off and the bytes
stay in the hardware FIFO, so the device answers the next OUT packet with NAK and the host
waits. `UPSTAT_AUTOXOFF` stops the in-band XOFF and XON. The FIFO is read for as long as
`SERIAL_OUT_EP_DATA_AVAIL` is set, as ESP-IDF's `usb_serial_jtag_ll_read_rxfifo()` does,
instead of for the length of the last packet, and bytes the tty refuses are counted as buffer
overruns (`bo:` in `/proc/tty/driver/esp32s3-acm`).

`150912a1c serial: esp32_acm: do not leave queued output behind a busy IN endpoint`:
`start_tx()` returned without doing anything when the host had not collected the previous
packet yet, and the transmit interrupt is off whenever the transmit buffer has run empty, so
nothing would send the new bytes until the next write. It now enables the interrupt. Found by
reading; the stall was not reproduced (25 attempts with back-to-back writes), so this commit
has no before and after number.

## Measured and REJECTED (do not retry)

- **"The receive path loses bytes in the driver or the hardware FIFO" (read loop, interrupt
  clear order, level or edge of the OUT_RECV interrupt, SMP).** The `rx` counter equalled the
  bytes sent in every run on all three builds (more than 10 MB), at 30 to 340 kB/s, in 64-byte and
  4096-byte writes, canonical and raw, idle and with the radio scanning. 0 bytes lost before the
  tty. The old loop (read `OUT_EP1_REC_DATA_CNT` bytes) was correct in practice; it was changed
  only because throttling makes "length of the last packet" the wrong question.
- **"Unpaced output corrupts by itself" (FIFO full detection, `WR_DONE`, the IN_EMPTY
  interrupt).** 0 missing, 0 duplicated, 0 corrupted in 21 runs of 500 to 6000 lines on the
  locked builds, at up to 390 kB/s. Even without the lock, output alone passed; it takes
  input and output together. The per-line `usleep` in `s31p`, `s31scan` and friends is not
  needed on a kernel with the lock fix.
- **"Typed or pasted lines lose characters."** 0 wrong in 1890 lines read by `read` (63
  characters, some 300; pasted, typed at 5 and 10 ms per character, with and without echo,
  idle and under radio load) and 0 wrong in 150 command lines of 200 and 900 characters at the
  prompt, on the locked builds.
- **"Output that ends on a full 64-byte packet is held back until more output comes" (missing
  zero-length packet).** Lines of 63, 64, 65, 128 and 192 bytes on the wire all arrived 3 s
  before the next output, on `#24` and `#26`.
- **"Kernel messages (the 50 ms stall rule in `put_char_sync`) get lost or damage tty output
  when both are active."** 700 of 700 `/dev/kmsg` lines arrived during 1.3 MB of tty output,
  no tty line damaged. They do land in the middle of tty lines, as on any serial console.
- **"The line discipline's echo competes with TX."** Only without the lock (that is the race
  itself). With the lock, 0 wrong echoes in 500 echoed lines on `#26` once kernel messages
  are taken out.
- **"The host side (cdc_acm, the capture scripts) loses data."** No test lost anything that
  was not explained on the board. The host does matter in one way, see the next section.
- **"The radio load causes it."** Same results with scans running; only slower.

## Measurement traps hit

- **`sync-kernel.sh` did not rebuild.** It copied "files that differ from the base branch".
  With the lock removed, the working copy of `esp32_acm.c` was identical to the base branch, so
  it was not copied, the build finished in 18 s and the script flashed `#24` again. The first
  "A/B" run therefore passed everything. Caught by `uname -v`. Fixed in the script (it also
  takes the files that differ between base and HEAD). Always check the build number.
- **Kernel messages count as corruption** unless the test takes them out. They arrive as whole
  lines but anywhere, including inside a line. `console-stress.py` removes
  `[ seconds] text` lines before comparing and reports how many (`kernel_lines`).
- **`read -s` echoes what arrives before it starts.** The shell switches echo off when `read
  -s` begins. A line sent before that is echoed by the tty (1 of 200 in the first silent run,
  where the host sent the next line the moment the previous answer arrived). Not a driver
  fault, but it matters for `s31psk`: send the passphrase only after the prompt has appeared.
  A person does; a script must wait for the prompt text, not for a fixed time.
- **A host that writes without reading can now block.** With flow control, when the host
  stops reading, the board's output stalls after the host's tty has buffered a few kilobytes,
  the shell blocks in its write, stops reading, and the host's write blocks: 300 echoed
  here-document lines hung until pySerial's write timeout. Before the fix the board swallowed
  the input (up to 1.3 MB) and it only looked fine. Read while writing (a reader thread, as in
  `console-stress.py`), or switch echo off. `console-run.py` and `capture.py` send single
  lines and are not affected.
- **The shell wraps the echoed command line at 80 columns**, inserting CR CR LF into it. A
  marker searched for in the echo was not found, and the fallback matched the real output
  instead (the first `tx --direct` run reported all 500 lines missing although all were there).
- **A marker that also appears in the echoed command** ends the wait early (first `paste`
  test: 20 of 20 "wrong"). Split markers with `""` in the command so the echo differs from
  the output.
- **`pgrep -f pattern` in a wait loop matched its own command line** twice, so the loop never
  ended. Wait on a PID.
- **Once a no-lock kernel replays, every later result is meaningless** until a reset; the
  three `MISMATCH` results came from that state, and a capture grows by 0.5 MB/s.
- **`push-file.py`'s old pacing** (256 bytes, then a read with a 0.2 s timeout) made it a
  1.3 kB/s test. It passed on every build, including `#25` when not replaying, and says nothing
  about sustained input.

## Open, not yet answered

- **What exactly failed on 2026-12-11** when a base64 here-document "ended early". It was not
  reproduced: the hello-python image of that day, its kernel (no lock fix, and for part of
  the day the flash in DIO mode) and the script as it was then were not rebuilt. Candidates in
  order of likelihood: readback damaged by the transmit race; the here-document end marker
  or a control character reaching the shell's line editor out of step. Not the flip buffer
  limit, unless more than 1.3 MB was waiting.
- **Console with no host reading** (port closed on the host, or no cable): `put_char_sync`
  drops kernel messages after 50 ms, and tty writers block for good because nothing empties
  the IN endpoint. Untested here, unchanged.
- **The console write path sends one USB packet per character** (`WR_DONE` after each) with
  the port lock held and interrupts off for the whole message. It worked in every test; the
  cost in interrupt latency was not measured.
- **Lines longer than 4095 characters** in canonical mode are cut by the line discipline, as
  on every Linux tty. Not a driver matter; base64 output with line breaks avoids it.
- The lock fix and the two new commits are only on `esp32s31-zero/radio-wip`. The hello-python
  and non-XIP images still have the race until the three commits are picked onto
  `esp32s31-zero/v6.18` and the fragment is updated.
- `s31p`, `s31scan`, `s31stress`, `s31conn`, `s31wpatest`, `s31btstress` still pace their
  output with `usleep`. Harmless, no longer needed on this kernel; left as they are.

## Defaults chosen without asking (the user was asleep)

- Flow control by NAK rather than by a larger buffer or by counting overruns only: no loss,
  at the price of the "host must read" rule above.
- `UPSTAT_AUTOXOFF` set, so `ixoff` no longer makes the board send XOFF and XON.
- `push-file.py` rewritten rather than only re-labelled.
- The lock-removal build `#25` was a working-tree change only and is not committed anywhere.
