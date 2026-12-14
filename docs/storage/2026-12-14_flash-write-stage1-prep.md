# Writable flash, stage 1 prepared (2026-12-14)

Board: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0, flash JEDEC `c8 40 19` (32 MB).
On the board at the start: SPL with the 32 MB flash mapping, `u-boot.stage0.itb` at
`0x100000` (OpenSBI `6b3704ab`, read-only flash commands, accepted the same day), non-XIP
radio kernel `#37`, 32 MB layout root filesystem. Status register 1 reads `00`.
Design: `docs/storage/flash-driver-design.md` (sections 5 and 6). Stage 0 record:
`docs/storage/2026-12-14_flash-write-stage0-prep.md`.
Raw output: `docs/logs/2026-12-14_flash-write-stage1-prep.txt`.

**Nothing was written to the boot chain** (flash `0x2000`, `0x100000..0x2FFFFF`). No erase
or program command was issued on the board from Linux, OpenSBI or JTAG. The only flash
writes of this work are two writes of the kernel slot (`0x500000`) through esptool. The
stage 1 OpenSBI exists as an image file; writing it is the owner's decision.

## Summary

- The two stage 1 commits (OpenSBI `eec19a44`, kernel `c15801c9b`) were reviewed. The
  address gate, the page check, the write-enable check and the scratch sector were right
  as written. Six things were changed in OpenSBI and five in the kernel (section 1); the
  one that mattered: a flash found busy before a command was reported back to Linux with
  the caches resumed and the flash still busy.
- The writable range is one sector, flash `0x1E00000..0x1E00FFF`, as before. A build-time
  check now caps it at four sectors and keeps it off the two address patterns.
- Candidate: `src/flash-write/stage1/u-boot.stage1.itb`, same size as the image on the
  board, 77,497 bytes different from it, all inside the OpenSBI blob.
- Emulator: the stage 1 code ran for the first time, in a test-only build with the range
  moved below 16 MB: program, erase, 20 full cycles, 24 refusals, the write-enable check
  and the checksums of the neighbourhood all pass. The emulator has no busy time, so the
  waiting and the reset path did not run (section 3).
- Board: kernel `#40` (write commands compiled in) runs with the stage 0 OpenSBI. The
  write commands answer "Not supported" without calling OpenSBI; everything else works.
- The full 32 MB dump of design 5.3 is taken (`out/backup/`), and the board's own view of
  the flash through the mapped window has the same checksums as the dump in all seven
  ranges.
- Not tested: every erase and program on the real chip. That needs the write of `0x100000`.

## 1. Review of the stage 1 commits

### 1.1 Checked and left as written

| Point | What the code does | Verdict |
|---|---|---|
| Address gate in M-mode | Compile-time constants `S31_FLASH_WRITABLE_BASE` `0x01E00000`, `_SIZE` `0x1000`; `s31_flash_in_range` is `len && off >= base && len <= size && off - base <= size - len`, which cannot wrap; a build-time assertion keeps the range inside the storage window, sector aligned | Right. One sector, not the 4 MiB |
| Erase | Offset must be a multiple of 4096 and the whole sector inside the range | Right |
| Program, page wrap | Length 1 to 64, range check, `(off % 256) + len <= 256` | Right; length 0 and a length that wraps are refused by the range check |
| Write enable | `05h` first (WIP must be clear), `06h`, `05h` again: WEL must be set and WIP clear or nothing more is sent (step 4) | Right |
| Busy wait | Status polls until WIP is clear, limit by the cycle counter (1.6e9 cycles, 5 to 6 s) with a poll count as a second limit if the counter did not run | Right |
| Reset path | On the limit: `LP_SYSTEM_SYS_CTRL` software reset, the same write `esp32s31.c` uses for a system reset | Right. Never run (section 3) |
| Order around the caches | Peer held and stalled, predictor off, write-back, suspend, commands, wait until idle, resume, invalidate, then release the peer | Right: nobody reads the window between the command and the invalidation |
| SPIMEM1 registers | Eight saved and restored (`CTRL`, `USER`, `USER1`, `USER2`, `MISO_DLEN`, `ADDR`, `CACHE_FCTRL`, `MOSI_DLEN`), read back, a difference raises a flag; SPIMEM0 compared before and after | Right |
| Opcodes | `06h`, `21h`, `12h` added to the read set. No status write, no `B7h`/`E9h`/`C5h`, no block or chip erase, `CMD` only ever written with bit 18 or bits 18 and 17 | Right |
| What Linux passes | Offsets go to OpenSBI as typed. `cycle` uses the base OpenSBI reports, the driver has no address of its own. Data goes word by word into OpenSBI's buffer (`FLASH_STAGE`), no pointer | Right. The gate is tested through the driver, not hidden by it |
| Scratch sector against the patterns | `0x1E00000..0x1E00FFF`; the patterns are `0x1F80000..0x1F8FFFF` and `0x1FF0000..0x1FFFFFF`, 1.5 MiB and 1.9 MiB above. The dump shows these two as the only non-erased bytes of the storage window and the scratch sector erased | Right |

### 1.2 Found and fixed

OpenSBI, commit `3cceb28f` on `esp32s31-zero/flash-write`:

1. **A flash busy at entry was left busy.** If the first status read showed WIP set, the
   code returned an error at once and the caches were resumed with the flash still busy:
   the kernel's next read of its root filesystem would have returned wrong bytes. Nothing
   else sends commands, so this should not happen, but it is the same situation the rest
   of the code resets the system for. Now it waits until the flash is idle (same limit,
   same reset) and then returns the error (step 5).
2. **The address was checked only where the call arrives.** The checks are one function now
   (`s31_flash_write_ok`: range, alignment, chunk, page) and run a second time directly
   before the erase or program opcode is sent (step 6 if that ever fails). A function id
   other than the four known ones can no longer fall into the write branch.
3. **The write enable latch after the command was not looked at.** The flash clears WEL
   when it has run a program or erase. If WEL is still set when the flash is idle, the
   command was not taken (a protected range, a malformed command). This rests on the sibling part's
data sheet; if this part behaves differently the symptom is a step 7 after an erase that
did verify. That is reported now
   (step 7), and a write disable (`04h`) is sent so that the latch does not stay set. `04h`
   is in the design's opcode list (5.2); it is the only new opcode.
4. **Cache invalidation with an unaligned range.** The data cache was invalidated for the
   exact bytes of a program (any address, 1 to 64 bytes). Whether the ROM call rounds an
   unaligned request outward is not documented for this chip. The range is widened to
   whole 256-byte flash pages; lines of the flash window are never dirty, so dropping more
   is harmless.
5. **Nothing stopped a later edit from widening the range.** Build-time checks: the
   writable range is at most four sectors in this stage, and it does not overlap either
   pattern.
6. The header says which opcodes exist; it now lists `04h`.

Kernel, commits `3bfee7de4` and `c2c6ae7ba` on `esp32s31-zero/flash-write`:

1. **A command that failed inside OpenSBI did not stop further writes.** Only a failed
   verification did. Now an erase or program that OpenSBI started and reported as failed
   (`-EIO`, or a register that was not restored) stops all writes until the next boot.
   A request that was refused before anything was sent (`-EINVAL`) does not, because the
   refusal tests send those on purpose.
2. `cycle` compared each 64-byte chunk right after writing it, never the sector as a whole.
   A program that disturbed an earlier chunk would have gone unseen. The whole sector is
   compared once more at the end of each pass.
3. `cycle` wrote the same data on every run (the seed was the pass number). It takes a seed
   now: `cycle <count> [pattern] [seed]`, pass n uses seed + n, the seed is shown.
4. Interrupt-off time per erase and per program: last, mean and maximum, where it was the
   maximum only. `reset` clears the write counters as well, never the stop.
5. With an OpenSBI without write functions `/proc/s31flash` showed a writable range of
   length 0. It says in one line that the write commands are refused.

### 1.3 Found, not changed

- **The wait for the controller's command bit.** After `CMD = BIT(18) | BIT(17)` the code
  waits for both bits to clear, as ESP-IDF does. Whether the hardware holds them until the
  flash is idle (`FLASH_WAITI_CTRL` reads `0x00050001`) is one of the things stage 1
  measures. If bit 17 never cleared on this chip, the first program would spin for 5 to
  6 s and reset the board. The design's fallback is `CMD = BIT(18)` alone. This is why the
  acceptance starts with one small program and not with an erase.
- With bit 17 set the code cannot tell a stuck controller from a busy flash. Both end in
  the reset.
- The data to program is loaded by separate calls before the program call. Another caller
  in S-mode could change it in between. It is data only, never an address, and the driver
  holds a mutex.
- The instruction caches are not invalidated for the changed range. Nothing executes from
  the storage window.
- The interface version in the capability word is still 1; the write functions are
  announced by capability bit 2.
- No hardware watchdog was looked at. Linux has no watchdog driver here, so one that is
  running with a short period would already reset the board; the registers were not read.
- From stage 0, unchanged: an interrupt handler on the calling hart that waits for the
  other hart, in the microseconds between the park and the interrupt mask, would wait for
  the park loop's limit.

## 2. What was built

| Where | Commit | Content |
|---|---|---|
| `src/opensbi`, `esp32s31-zero/flash-write` | `3cceb28f` | review fixes on top of `eec19a44`. **This is the candidate** |
| `src/opensbi`, `esp32s31-zero/debug-flash-write-emu` | `c139c1f9` | emulator only: window `0x200000..0x27FFFF`, scratch sector `0x240000`, capability bit 15, a call that leaves the write enable out once. Never for a board |
| `src/linux`, `esp32s31-zero/flash-write` | `3bfee7de4`, `c2c6ae7ba` | review fixes on top of `c15801c9b`. Kernel `#40`, on the board |
| `src/linux`, `esp32s31-zero/debug-flash-write-emu` | `30e8a94d1` | emulator only, on `3bfee7de4`: write self-test at boot (`/chosen/esp,s31flash-write-selftest`), does nothing unless OpenSBI shows capability bit 15 |

Nothing is pushed. This repository (uncommitted): `tools/radio-payload/kernel.config`
(`CONFIG_MTD_ESP32S31_FLASH_WRITE=y`), `tools/storage/wincrc.py` (runs on the board:
checksums of the mapped flash window by slot, read only), `tools/storage/dumpcmp.py`
(workstation: the same checksums from an esptool dump, and the comparison of two dumps
outside the scratch sector), this record, the log, pointers in the design document and in
`CLAUDE.md`.

Under `src/` (not in git): `src/flash-write/stage1/` (`u-boot.stage1.itb`, `fw_dynamic.bin`,
`fw_dynamic.elf`, `u-boot.previous.itb` = the stage 0 image, `SHA256SUMS`, `RESTORE.txt`);
`src/known-good-32m-nonxip-3/` (kernel `#40` with `RESTORE.txt`). The emulator test build
lives in the session's scratch directory only and is not kept.

`/proc/s31flash` with the write option (root only), in addition to `info`, `read`, `reset`:

```
echo "erase <hex offset>"                       > /proc/s31flash   one 4 KiB sector, then the window must read ff
echo "program <hex offset> <length> [pattern]"  > /proc/s31flash   1 to 64 bytes; 0 zero, 1 55/aa, 2 address, 3 pseudo-random
echo "cycle <count> [pattern] [seed]"           > /proc/s31flash   erase and fill the scratch sector, count times
```

## 3. The boot chain image, byte for byte

Made the way the stage 0 image was made: the OpenSBI blob (file offset `0x3B4`, 133,932
bytes) replaced, here in the stage 0 image. The new blob has the same length.

```
                               on the board (stage0)   candidate (stage1)      original (known-good-bootchain)
size                           270792                  270792                  270792
sha256                         a5e012ee...f8bfa1c5     49cfa1e6...5b43787b     487fb6bf...605544bd
header   0x00000..0x003b3      a662326769b56dc9        a662326769b56dc9        a662326769b56dc9
OpenSBI  0x003b4..0x20edf      7ca2701b155b7b4f        0e0ce986e28d6df4        af300bba791cf5d0
U-Boot, fdt-1 0x20ee0..end     566db715c00884b7        566db715c00884b7        566db715c00884b7
cmp -l stage0 stage1           77497 lines, all offsets between 0x3ff and 0x20e49
cmp -l original stage1         79539 lines, same span
fdtdump (without data)         identical to the original's: sizes, offsets, load addresses, entry points, timestamp
```

(The three middle lines are the first 16 digits of the SHA-256 of each part.)

Inside OpenSBI (`size` of `fw_dynamic.elf`):

```
           text    data    bss    _fw_rw_start  _bss_end    _fw_end
6b3704ab  106641   2860  11440    2f020000      2f023cb0    2f024000   stage 0, on the board
3cceb28f  107865   2860  11504    2f020000      2f023cf0    2f024000   stage 1, the candidate
```

1,224 bytes of code and 64 bytes of zeroed data more (the 64-byte program buffer). Data,
heap and stacks keep their addresses; the binary keeps its size. The candidate equals a
build of a clean `git archive` of `3cceb28f`, built without warnings.

## 4. Emulator

### 4.1 What ran

esp-emu 1.5.0, `--psram-size 32M --console usb-jtag`, the 16 MB image of
`src/out-radio-nonxip` with the device tree, the kernel and the boot FIT replaced. The
emulator's console takes no input, so the commands run from a self-test at boot that
exists on the debug branch only.

**Test-only build** (OpenSBI `c139c1f9`, kernel `#38` from `30e8a94d1`, 20 cycles asked):

| Step | Result |
|---|---|
| Stage 0 calls with the window at `0x200000` | 5 info calls ok; reads at both ends of the window equal to the mapped window (here the comparison works, the range is mapped); 7 of 7 refused |
| Program 5 bytes at +`0x103` into the erased sector | ok; status after write enable `02`, at the end `00`; read back through SPIMEM1 (`0Ch`) and through the window: both `ffffff0205040706ffff...`, equal |
| One erase | ok, window reads `ff` |
| Patterns 0 to 3, each at six places (first and last bytes of a page and of the sector, lengths 1, 63, 64), neighbours still `ff`, then erase | 4 of 4 ok |
| 20 full cycles, pseudo-random data, seed 1000 | 20 cycles, 25 erases and 1,305 programs in all, each chunk and each full sector verified |
| Requests that must be refused | 24 of 24 refused with `SBI_ERR_INVALID_PARAM`, sector unchanged afterwards, writes not stopped. Erase: sector below, sector above, unaligned (two), flash 0, SPL, boot FIT, device tree, kernel, root filesystem, the board's scratch sector `0x1E00000`, top of the address space. Program: starting one byte below, ending one byte above, sector above, chunk below, across a page (two), 65 bytes, 0 bytes, a length that wraps, boot FIT, kernel, an offset that wraps |
| Write enable left out (test call) | `errno -5`, step 4, status `00`, nothing sent, sector unchanged, the driver stops all writes; the next erase answers `-EROFS` |
| Rest of the window, checksum before and after | below the sector `48f6b687`, above `e3ade6cc`, both unchanged |
| Whole emulated flash read back from the workstation (control channel) against the image that was loaded | 4,080 bytes differ, all inside `0x240000..0x240FFF`; the sector equals the pattern of the last cycle |

**The candidate itself** (`u-boot.stage1.itb`) with the board kernel `#40`: boots to the
shell; `OpenSBI flash functions 00010007`, `erase and program accepted for flash 01e00000
length 00001000`; 20 info calls ok; 7 of 7 refused. The stage 0 image with the new kernel:
`00010003`, as on the board. (The comparison of the window reads fails in both, as in the
stage 0 record: the emulator's flash ends at 16 MB.)

### 4.2 What the emulator does and does not model

| | Emulator | Consequence |
|---|---|---|
| Busy time | None. WIP was never seen set: 0 status polls after every command, 215 cycles from command to idle | The wait loop ran zero times. The 5 s limit, the reset, "busy at entry" (step 5) did not run |
| `CMD` bit 17 (`FLASH_PE`) with `FLASH_WAITI_CTRL` | The command bits clear at once (90 to 118 cycles) | Says nothing about whether the hardware holds the bits until the flash is idle, or clears bit 17 at all |
| Write enable latch | Modelled: `02` after `06h`, `00` after the program or erase | The check before the command ran both ways. "WEL still set afterwards" (step 7) and the `04h` did not run. Whether the emulated flash would ignore a program without WEL was not tried |
| 4-byte opcodes `21h`, `12h`, `0Ch` | Accepted, at an address below 16 MB | The address framing above 16 MB is proven on the chip by the stage 0 read, not here |
| Flash size, ID | 16 MB, `c8 40 18` | The real range `0x1E00000` cannot be reached; the tested gate differs from the candidate's in two constants |
| Cache | A read through the window right after a program showed the new bytes | Not known whether the emulator has a stale line to drop: the invalidation is not proven by this |
| Hart stall, cache suspend | The calls return, flags `01` | As in stage 0; proven on the chip there |
| Time | `irqs off` 72 to 80 us per erase and per program | Meaningless for the chip |
| Radio, heat, power | None | - |
| Which hart | The self-test runs on the boot hart with the other one held | The call from hart 1 and with CPU 1 offline did not run for the write commands |

## 5. Board, with the stage 0 OpenSBI

Kernel `#40` (`c2c6ae7ba`, `CONFIG_MTD_ESP32S31_FLASH_WRITE=y`) written to `0x500000` only
(hash verified), an intermediate `#39` before it. Boot chain untouched.

| Test | Result |
|---|---|
| Boot, join | `OpenSBI flash functions 00010003`; joined 10.9 to 11.4 s after boot in three resets |
| `cat /proc/s31flash` | `write: this OpenSBI has no erase or program function; the write commands are refused` |
| `erase 1e00000`, `program 1e00000 8 2`, `cycle 1`, `cycle 200 3 1`, `erase 100000`, `program 500000 16`, `erase 1c00000` | each "Not supported" (`EOPNOTSUPP`), `calls` stays 0: no call into OpenSBI is made |
| `info 100` | 100 ok, 0 differ, `id 1940c8 sr1 00 sr2 02 sr3 00`, flags `01`, SPIMEM0 before and after equal |
| Reads through SPIMEM1 against the window: `1ff0000`, `1f80000`, `1c00000`, `1e00000`, `1ffffc0`, 64 bytes each | all `equal to the mapped window`; the scratch sector reads `ff` both ways |
| Read refusals | 5 of 5 "Invalid argument" |
| 300 x `/bin/true` | 5.49, 5.50, 5.54 s |
| `python3 -c pass` | 1.69, 1.11, 1.10 s, exit 0; `ssl`, `sqlite3`, `zlib` import |
| 5 scans | 14 to 26 BSS; link -18 dBm |
| Passive BLE scan, 10 s | 473 reports (47 per second), 58 advertisers; wake counters: 0 targets missed |
| httpd | `/cgi-bin/status` 200 three times locally and three times from the workstation; ping 20 of 20 |
| Kernel log | no Oops, BUG, WARNING or RCU stall line |

The dump of design 5.3, taken after that with the board in the ROM loader:

- `out/backup/s31_pre-stage1_32MB_2026-12-14.bin`, 33,554,432 bytes, 207 s. Gitignored,
  mode 600. **It contains the Wi-Fi credentials: it stays in `out/backup/`.**
- Flash `0..0x2FFFFF` read a second time: identical to the dump.
- `verify-flash` in the same session: `0x2000` = `spl_app.flash32.bin`, `0x100000` =
  `u-boot.stage0.itb`, `0x300000`, `0x500000` (kernel `#40`), `0xC00000`: all five digests
  match.
- **The board's own view agrees with the dump.** `tools/storage/wincrc.py` on the running
  board (through `/dev/mem`, 12 s) and `tools/storage/dumpcmp.py` on the dump print the same
  CRC-32 and SHA-256 for all seven ranges:

```
flash 0100000..02fffff boot FIT slot          crc32 6c5e04ce sha256 9f963faa72fb9819
flash 0300000..04fffff device tree slot       crc32 ff0c60ed sha256 9d21118f78fefac8
flash 0500000..0bfffff kernel slot            crc32 8ef15208 sha256 8b26af49a476b3e2
flash 0c00000..1bfffff root filesystem slot   crc32 86cf5990 sha256 5301581d0f96495c
flash 1c00000..1dfffff storage below scratch  crc32 9a4109e5 sha256 4bda3a28f4ffe603
flash 1e01000..1ffffff storage above scratch  crc32 05937f79 sha256 9c10391e82569a07
flash 1e00000..1e00fff scratch sector         crc32 f154670a sha256 f47a8ec3e9aff231
flash 0000000..00fffff unmapped start (SPL)   crc32 91d51c09 sha256 547f0c2172200391   (dump only)
```

  These are the reference values for step 8 of the acceptance. They change with any write
  of a slot by esptool: the candidate changes the first line, and only that one.

## 6. Risks of stage 1

### 6.1 The write of `0x100000`

As for stage 0 (that record, section 6): 67 sectors, the SPL is not touched, recovery by
esptool through the ROM loader, BOOT probably not needed and not proven unnecessary. The
restore target is now the stage 0 image. The boot path of the candidate executes the same
source as stage 0 moved by 1.2 KB; it boots in the emulator.

### 6.2 What a wrong address could hit, and why it cannot

| How an address could go wrong | What it would hit | Why not, and what would show it |
|---|---|---|
| Linux passes a wrong offset (driver bug, typo) | anything | OpenSBI refuses everything outside `0x1E00000..0x1E00FFF` with constants compiled in; checked twice; 24 refusals tested in the emulator through this driver, including every slot of the board |
| The range constants are edited later | up to the storage window | Build fails above four sectors, outside the window, or on a pattern |
| The controller sends three address bytes after a 4-byte opcode | erase: an incomplete command, ignored by the flash. Program: the first data byte would become the last address byte. If the upper three bytes were sent, still inside the scratch sector; if the lower three, flash `0x0000xx` (before the SPL at `0x2000`) | The same setup (`USER` address bit, `USER1` 32 bits, `CACHE_FCTRL` bit 1, `ADDR`) read both patterns back correctly on this chip in stage 0, with records that hold their own address. What differs for a write: no dummy cycles, data out, `CMD` bit 17. Shown by: the first program of step 2 does not verify, the driver stops, the dump comparison finds where it went |
| A 3-byte opcode (`20h`, `02h`) reaches the flash | `0xE00000`, inside the root filesystem (the 24-bit alias) | There is no 3-byte opcode with an address in the source. Shown by: `wincrc.py` and the dump; repaired by writing `rootfs.cramfs` again |
| The flash is in a state where it reads the address differently (4-byte mode, extended address register) | - | `21h` and `12h` take four address bytes in either mode; status register 3 reads `00` (ADP clear), and no code writes a status or mode command |
| Block protection | the command is ignored | Status register 1 reads `00`. An ignored command leaves WEL set: step 7, write disable, stop |

The order of the acceptance follows from this table: the first write on the chip is one
program of 5 bytes, the least destructive command there is (it can only clear bits in at
most 5 bytes, wherever it lands), and it is read back two ways before anything else runs.
The first erase comes after programs have proven the framing of a write.

### 6.3 The radio outage per erase

During an operation both harts are inside OpenSBI with interrupts off and the caches
suspended: the caller in the command sequence, the other one stalled. Nothing of Linux or
of the radio libraries runs. Stage 0 measured 48 us typical and 362 us maximum for the read
commands. A program of 64 bytes is expected to add its own time (design 1.5: 0.25 ms
typical and 2 ms maximum for a page of 256 bytes, 40 us for the first byte); **a sector
erase adds 30 ms typical, 400 ms maximum** by the sibling part's data sheet. That is 600 to 8,000 times longer than
anything this board has run with interrupts off under the radio.

Expected, none of it measured: received frames are acknowledged by the hardware but not
taken out of its buffers, so a download stalls and may lose frames; one to four beacons
pass unprocessed; transmit stops; a Bluetooth controller wake that falls into the window
misses its target (the fix of 2026-12-13 writes a missed target again; the counters of
`bt stat` show it); passive BLE reports are lost for the duration. Not expected, but
possible and the reason to measure: a disconnect, a radio assertion, the controller stall
of 168 s if the rescue does not cover a miss this long.

If one erase per second already disturbs the link, a filesystem on this primitive is not
acceptable as it is, and the next step is the cache-on variant (stage 0 record, 1.1) or
erase suspend, not stage 2.

### 6.4 A reset during an erase or program

- **By the code itself:** if the flash is still busy 5 to 6 s after a command, OpenSBI
  resets the system (returning to a kernel whose root filesystem is unreadable is worse).
  The flash keeps its power and is by definition still busy when the ROM starts.
- **From outside:** the RESET button, esptool, a panic, a brown-out reset. The flash
  finishes the erase by itself in up to 400 ms and ignores reads meanwhile.
- What happens then is not known (design 7.10): the ROM reads the SPL at `0x2000` while
  the flash may answer nothing. The SPL sends the flash reset (`66h`/`99h`), after which
  the flash needs 12 ms if it was erasing; the SPL's delay was not measured against that.
  Expected: at worst one failed boot, then a second reset works. Not expected: damage
  outside the sector, because an interrupted erase is confined to the sector the command
  named.
- The sector being erased or programmed is undefined afterwards. In stage 1 that is the
  scratch sector and nothing depends on it. `RESTORE.txt` step 4 erases it with esptool.
- **Not prepared:** the design's reset-during-erase test needs a hook that asks for the
  reset from inside the operation. It does not exist. The acceptance has an optional,
  weaker step (9) and says what it does not cover.
- Power loss is stage 4.

### 6.5 Other

- The first program is the first time `CMD` bit 17 is set on this chip from this code
  (1.3). Worst case: 5 to 6 s of a frozen board, then a reset, nothing written or 5 bytes
  written.
- Wear: the acceptance erases the scratch sector about 650 times. The sibling part is
  specified for 100,000 cycles per sector.
- Heat: nothing in this stage loads the transmitter beyond the existing traffic loop; the
  thermal guard and the near-access-point cap stay on.

## 7. Flash command and stage 1 acceptance procedure

From the repository root; `PORT` is the S31 board's `/dev/serial/by-id` path. One process
on the port at a time. The full text with both restore commands is in
`src/flash-write/stage1/RESTORE.txt`.

```
# 0. the board holds what the dump holds (writes nothing)
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after no-reset verify-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x2000 src/known-good-bootchain/spl_app.flash32.bin \
    0x100000 src/flash-write/stage0/u-boot.stage0.itb \
    0x500000 src/known-good-32m-nonxip-3/fit_kernel.itb

# 1. write the candidate, only this slot
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x100000 src/flash-write/stage1/u-boot.stage1.itb

# restore (stage 0 image), if needed
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x100000 src/flash-write/stage0/u-boot.stage0.itb
```

Acceptance, on the board over ssh, with a second terminal on the workstation. `S` stands
for the scratch sector, `1e00000`. Stop at the first step that fails; save
`cat /proc/s31flash` and `dmesg`; do not repeat a failed write command.

**Stop conditions, in every step:** `STOPPED` or a `step` other than 0 in
`/proc/s31flash`; flags text in capitals (`CACHE CONTROLLER CHANGED`, `SPIMEM1 NOT
RESTORED`); `DIFFERS from the mapped window`; a write error other than the expected
refusals; a board that resets by itself (that is the 5 s limit: read section 6.4, then
`RESTORE.txt`).

1. **Boot and the unchanged rest.** Linux up, joined, ssh and httpd answer.
   `dmesg | grep s31flash` shows `OpenSBI flash functions 00010007` and
   `erase and program accepted for flash 01e00000 length 00001000`. Any other range: stop.
   Copy `tools/storage/wincrc.py` to `/tmp` (`scp -O`) and run it: every line except
   `boot FIT slot` must equal section 5; note the new first line. Then the stage 0 checks
   once: `info 100` (`id 1940c8`, `sr1 00`, 0 differ), `read 1ff0000 64`, `read 1f80000 64`,
   `read 1e00000 64` (equal; the last one all `ff`), and the regression of section 5.
2. **One program of 5 bytes.** `echo "program 1e00103 5 2" > /proc/s31flash`, then
   `cat /proc/s31flash`. Expected: `programs 1`; `write: last program: sr1 after write
   enable 02, at the end 00`; `step 0`, `flags 01 (peer stalled)`; SPIMEM0 before and after
   equal. Record the three numbers of that line (cycles until the command bit cleared,
   until idle, status polls): they answer design 7.4, whether the controller waits for the
   flash by itself. Then both read paths:
   `echo "read 1e00100 16" > /proc/s31flash`: `equal to the mapped window`, command and
   window both `ffffff0205040706ffffffffffffffff`. Then `read 1e000c0 64` and
   `read 1e00140 64` (the neighbours: all `ff`, equal), and `wincrc.py` again: all lines
   outside the scratch sector as in step 1.
   If the program does not verify: stop, do nothing else on the board, take a dump and
   compare (step 8) to find where the bytes went.
3. **Refusals** (each must fail with "Invalid argument", `erases` and `programs` unchanged,
   no `STOPPED`): `erase 1dff000`, `erase 1e01000`, `erase 1e00010`, `erase 1c00000`,
   `erase 1f80000`, `erase e00000`, `erase 100000`, `erase 500000`, `erase 0`,
   `program 1dfffff 2 0`, `program 1e00fff 2 0`, `program 1e000f0 32 0`,
   `program 1e00000 65 0`, `program 1e00000 0 0`, `program 100000 16 0`.
4. **One erase, timed.** `echo "erase 1e00000" > /proc/s31flash`; `cat /proc/s31flash`.
   Expected: `erases 1`, `sr1 after write enable 02, at the end 00`, no stop.
   Record `interrupts off per erase` (this is the radio outage of section 6.3) and the
   cycle counts. `read 1e00100 16`: all `ff`, equal. Repeat the erase four times for a
   first spread (an erase of an erased sector may be shorter than a real one; step 5 gives
   real ones).
5. **Patterns.** `for p in 0 1 2 3; do echo "cycle 1 $p 0" > /proc/s31flash; done`, then
   single programs at the edges after `erase 1e00000`: `program 1e00000 1 1`,
   `program 1e00001 63 2`, `program 1e000c0 64 3`, `program 1e00fff 1 1`. All verify.
   `erase 1e00000`.
6. **200 cycles, idle.** `echo reset > /proc/s31flash`, note the seed you choose and
   `time sh -c 'echo "cycle 200 3 <seed>" > /proc/s31flash'`. Expected: `full cycles 200`,
   `erases 200`, `programs 12800`, no stop. Record: wall time; `interrupts off per erase`
   and `per program` (last, mean, max); the maximum cycles until idle for both. While it
   runs, from the workstation: `ping -i 0.2 -c 600 <board>` (loss and maximum round trip,
   against a run of the same length without cycles). Afterwards: `iw dev wlan0 link` still
   connected, `cat /run/s31wifi.status` unchanged (a changed time means a rejoin), `dmesg`
   clean. This is back to back: the harshest duty there is, the board is frozen for most
   of the run.
7. **Cycles under Wi-Fi traffic and a passive BLE scan.** Baseline first, 60 s without
   cycles: `scripts/soak-server.py <workstation address> 8731` on the workstation,
   `tools/soak/trafficloop.sh <workstation>:8731 60` on the board (rounds, failed
   transfers), `ping` as above, `s31bt up; s31bt lescan 10` (reports per second),
   `echo "bt stat" > /proc/s31radio; dmesg | grep "lp timer" | tail -1` (wake waits,
   targets missed, rescued, not rescued).
   - 7a, **paced, the rate a filesystem would produce:** traffic loop for 260 s, ping for
     260 s, and `i=0; while [ $i -lt 200 ]; do echo "cycle 1 3 $((5000+i))" >
     /proc/s31flash || break; sleep 1; i=$((i+1)); done`, with `s31bt lescan 10` run three
     times meanwhile.
   - 7b, **back to back:** the same with `cycle 200 3 <seed>` in one command.
   - Record for each: failed downloads and uploads, rounds against baseline, ping loss and
     maximum, BLE reports per second, the wake counters before and after (missed, rescued,
     not rescued), disconnects (`dmesg | grep -c "s31radio.*disconnected: reason"`, `/run/s31wifi.status`),
     interrupts off per erase and per program, the die temperature
     (`/sys/class/hwmon/hwmon0/temp1_input`).
   - Pass: every cycle verifies; no stop; no Oops, BUG, WARNING, RCU stall or radio
     assertion; no "not rescued" wake; the link is up at the end without a manual rejoin.
     Lost pings, failed transfers and a lower BLE rate are results to record, not failures
     of this stage: they decide what comes next (6.3).
   - Then from each hart and with one hart offline, 5 cycles each:
     `python3 -c "import os; os.sched_setaffinity(0,{1}); open('/proc/s31flash','w').write('cycle 5 3 7000')"`,
     the same with `{0}`; `echo 0 > /sys/devices/system/cpu/cpu1/online`, `cycle 5 3 7100`
     (`flags 02 (peer offline)`), `echo 1 > .../online`, `cycle 1 3 7200` (`flags 01`).
8. **The rest of the flash is unchanged.** On the board: `python3 /tmp/wincrc.py`, every
   line except `scratch sector` equal to step 1. Then on the workstation:
   ```
   .venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset \
       read-flash 0 0x2000000 out/backup/s31_post-stage1_32MB_2026-12-14.bin
   tools/storage/dumpcmp.py out/backup/s31_pre-stage1_32MB_2026-12-14.bin \
       out/backup/s31_post-stage1_32MB_2026-12-14.bin --ignore 0x100000:0x43000
   ```
   Pass: `outside the scratch sector and the ignored ranges: identical` (the ignored range
   is the boot FIT that step 1 of the flash command wrote on purpose; check it separately
   with `verify-flash 0x100000 src/flash-write/stage1/u-boot.stage1.itb`). The scratch
   sector must equal the last pattern written: after `cycle 1 3 7200` its bytes are
   `((offset + 7200) * 2654435761 mod 2^32) >> 24` for each flash offset.
   After the reset that ends the dump: boot, join, the regression of section 5 once more,
   `read 1e00000 64` equal to the window.
9. **Optional, weaker than the design's reset test, owner's call:** start
   `cycle 2000 3 9000` on the board and, a few seconds in, reset the board from the
   workstation with `.venv/bin/esptool --chip esp32s31 -p "$PORT" --after watchdog-reset
   flash-id`. It shows that a reset at a random moment of a write run leaves a board that
   esptool can talk to and that boots afterwards, with only the scratch sector changed
   (repeat step 8). It does not show what the ROM and the SPL do when they read a busy
   flash at once: esptool holds the chip in the loader for longer than an erase takes.
   That needs the debug hook of design 5.3.

Save `/proc/s31flash` after steps 2, 4, 6, 7a, 7b and the `dmesg` lines under
`docs/logs/2026-12-14_hw-flash-write-stage1-acceptance.txt`, without addresses or names.

Stage 2 (an MTD device over the storage window) is a separate decision after these
numbers: it widens the writable range to the window, erases the two patterns, and only
makes sense if 7a is acceptable.

## 8. Measured and rejected (do not retry)

- **"The write commands cannot be exercised before the boot chain is written."** They can,
  in the emulator, with the range moved below 16 MB in a test-only build: the emulator
  accepts `21h` and `12h` on SPIMEM1 and models the write enable latch.
- **"The emulator test can use the real range."** No: its flash ends at 16 MB.
- **"Type the commands into the emulator."** Its USB console takes no input; `--inject`
  feeds UART0 only, and the image has no shell there. A self-test at boot on a debug
  branch is the way.
- **"`/dev/mem` is useless on this board."** It reads 0 for peripheral registers, but the
  flash window reads correctly through it: 31 MiB checksummed in 12 s, equal to the
  esptool dump.

## 9. Measurement traps

- `grep -c -E "Oops|BUG|WARNING|stall"` on this kernel log counts 1 on a healthy board:
  the supplicant line says "keys installed". Use `rcu.*stall`.
- `/tmp` on the board is a RAM disk: `wincrc.py` is gone after every reset.
- The emulator's control channel (`--control-tcp`, `read-region`) reads the emulated flash
  back while the firmware runs: that is how the host-side comparison was made.
- `sync-kernel.sh` builds whatever branch `src/linux` has checked out. The debug branch
  was built as `#38` and the board kernel after it; check `git -C src/linux branch` before
  a build.
- An esptool `read-flash` with `--after no-reset` leaves the board in the ROM loader; the
  next esptool call needs `--before no-reset`.
- The checksums of section 5 are tied to the exact kernel and boot chain on the board.
  After any esptool write take new reference values before the next test.

## 10. Board state at the end

- Flash `0x2000` and `0x100000`: unchanged, verified equal to `spl_app.flash32.bin` and
  `src/flash-write/stage0/u-boot.stage0.itb`.
- Flash `0x500000`: kernel `#40` (`src/known-good-32m-nonxip-3/`). Device tree and root
  filesystem unchanged (`src/known-good-32m-nonxip-1/`), verified.
- Joined through the stored network, ssh and httpd answer, `info`, `read` work, the write
  commands are refused.
- Three sessions in the ROM loader, each ended by a watchdog reset: two kernel writes, and
  the dump with the second read and the verification.

## 11. Open, not yet answered

- Everything of section 4.2's right-hand column and all of the acceptance.
- Whether `CMD` bit 17 clears, and when (1.3).
- The real erase and program times of this part, and what the radio does during them.
- What the ROM and the SPL do after a reset with the flash busy (6.4); the hook for that
  test.
- Whether the ROM's invalidate call rounds an unaligned range (the code no longer depends
  on it).
- The emulator test build and the debug self-test are one commit behind the board kernel
  (`c2c6ae7ba` only changes one line of `/proc` output).

## RESULT (2026-12-14): stage 1 written to the board and accepted

The owner approved the second write of `0x100000`. `verify-flash` of `0x2000`, `0x100000`
(stage 0 image) and `0x500000` matched first; then `u-boot.stage1.itb` was written (hash
verified). BOOT was not needed. Kernel `#40`. Raw output:
`docs/logs/2026-12-14_hw-flash-write-stage1-acceptance.txt`.

| Step of section 7 | Result |
|---|---|
| 1 Boot, unchanged rest | `OpenSBI flash functions 00010007`, `erase and program accepted for flash 01e00000 length 00001000`; window checksums of every slot except the boot FIT equal to before the write; `info 100` and three reads pass |
| 2 One program of 5 bytes | verified by both read paths (`ffffff0205040706ff...`), neighbours all `ff`; `sr1` 02 after write enable, 00 at the end; command bit cleared after 1,031 cycles, flash idle after 12,288 cycles, 18 status polls; SPIMEM0 unchanged; interrupts off 305 us |
| 3 Refusals | 15 of 15 refused, counters unchanged, no stop |
| 4 One erase, timed | interrupts off 19.8 ms for the first (sector held data), 13.9 to 14.0 ms for four erases of an erased sector; command bit cleared after 697 cycles; idle after 4.4 to 6.3 million cycles |
| 5 Patterns | four pattern cycles and four edge programs verify |
| 6 200 cycles, idle | 200 erases, 12,800 programs, all verified, 10.6 s; interrupts off per erase mean 23.9 ms, max 26.9 ms; per 64-byte program mean 144 us, max 485 us; ping from the workstation 300 of 300 during it (max 59 ms; baseline 100 of 100, max 46 ms); still associated, no rejoin |
| 7 baseline, 110 s | 180 downloads of 2 MB, 0 failed; BLE 46, 38, 41 reports per second; ping 540 of 540, max 97 ms |
| 7a paced, 100 cycles at one per second | all verified; 172 downloads, 0 failed; BLE 47, 42, 39 per second; ping 540 of 540, max 97 ms; erase max 27.5 ms; 0 missed wake targets; 0 disconnects |
| 7b back to back, 2 x 200 cycles | all verified; 152 downloads, 0 failed; BLE 42, 40, 38 per second; ping 540 of 540, max 120 ms; erase max 27.4 ms; 0 missed wake targets; 0 disconnects; die 63.8 C |
| 7 from each hart, one offline | 5 cycles pinned to CPU 1, 5 to CPU 0, 5 with CPU 1 offline (`flags 02`), 1 after bringing it back (`flags 01`): all verified |
| 8 Rest of the flash | window checksums outside the scratch sector equal; esptool dump after against the dump before: `outside the scratch sector and the ignored ranges: identical`, scratch sector 4,080 bytes differ; after the reset: boot, join, read of the scratch sector equal to the window, 300 x `/bin/true`, `python3 -c pass`, scan 16 BSS, httpd |

Answers to the open points of section 6: the controller's command bit clears at once (697
to 3,620 cycles) and does not wait for the flash, so the status polls are what waits; a
real sector erase takes 24 ms on this chip (data sheet: 30 typical, 400 maximum); the radio
shows no loss at one full sector rewrite per second and none at back-to-back rewrites
beyond 16 % fewer downloads.

Deviations from the written procedure: 7a ran 100 paced cycles, not 200; the traffic was a
`wget` loop of 2 MB downloads (no uploads) instead of `tools/soak/trafficloop.sh`; step 9
(reset during a write run) was not run. `stall reg` reads `ffff0000` in the program call
of step 2 and `00ff0000` in the stage 0 record: not looked into. Not covered: a cold power
cycle, erase time over many thousand cycles (wear), power loss during an erase.

Next decision: stage 2 (an MTD device over the storage window, which widens the writable
range to the 4 MiB and needs a third write of `0x100000`).
