# Writable flash, stages 0 and 1 prepared (2026-12-14)

Board: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0, flash JEDEC `c8 40 19` (32 MB).
On the board at the start: SPL with the 32 MB flash mapping, `u-boot.itb` of 2026-12-11
(OpenSBI `0a3ea693`), non-XIP radio kernel `#35`, 32 MB layout root filesystem.
Design being implemented: `docs/storage/flash-driver-design.md`.
Raw output: `docs/logs/2026-12-14_flash-write-stage0-prep.txt`.

**Nothing was written to the boot chain** (flash `0x2000`, `0x100000..0x2FFFFF`). No flash
command was issued from Linux, OpenSBI or JTAG on the board. The only flash write of this
work is the kernel slot (`0x500000`), through esptool. The new OpenSBI exists as an image
file; writing it is the owner's decision.

## Summary

- Stage 0 (read-only flash commands from Linux through OpenSBI) is implemented on both
  sides and built. Stage 1 (erase and program of one scratch sector) is implemented as a
  separate commit on each side, compiled, and is in no image.
- Storage region: the top 4 MiB, flash `0x1C00000..0x1FFFFFF`, mapped at
  `0x41B00000..0x41EFFFFF`. No concrete problem was found with it; reasons below.
- Candidate boot image: `src/flash-write/stage0/u-boot.stage0.itb`, same size as the one on
  the board, 65,394 bytes different, all of them inside the OpenSBI blob. U-Boot proper and
  both device trees are byte-identical.
- Tested: the candidate boots Linux in the emulator and 20 stage 0 calls, two reads and
  seven refusals pass there; the new kernel (`#37`) runs on the board with the old OpenSBI,
  detects that the functions are missing, does nothing, and passes the regression; the
  register values the code assumes were read on the running board.
- Not tested: anything of stage 0 on the real chip. That needs the write of `0x100000`.

## 1. The design against today's state

### 1.1 The kernel now runs from PSRAM (design section 2, configuration b)

What goes away:

- Kernel text, the radio payload and every interrupt handler are no longer fetched from the
  flash. The flash window is read in one situation only: cramfs copying a block of the
  root filesystem (`cramfs_direct_read`, plain memory copies from `0x40B00000` up), on
  either hart, in process context.
- "Return to XIP before the flash is idle crashes the kernel at once" (design 5.1) becomes
  "a cramfs read during that time returns wrong bytes". The primitive still waits for the
  flash to be idle before it returns.
- The cross call that parks the other hart is handled by code in PSRAM, not by XIP code.

What stays, and why the implementation is unchanged by it:

- **PSRAM is reachable while the flash is busy only if the caches stay enabled.** On the
  wire PSRAM has its own controller and pins. But the three caches (two instruction caches,
  one data cache) serve the flash window and the PSRAM window together (design 1.1), and
  stage 0 suspends all three, as designed. With them suspended a hart cannot execute or
  read anything in PSRAM, which is now the whole kernel. So during an operation both harts
  must still be in internal SRAM with interrupts off: the caller inside OpenSBI, the other
  hart parked inside OpenSBI. The radio outage per operation is therefore the same as it
  would be with the XIP kernel. The primitive does not care which kernel runs.
- **cramfs page-ins from the flash window must still be blocked, in every variant.** In the
  implemented variant they are blocked without any change to cramfs: no hart runs Linux
  while an operation is in progress, and an operation only returns when the flash is idle.
- The data cache now holds dirty lines of everything the kernel writes. The write-back
  before the suspend (design 3.2) is kept; whether a suspend would drop dirty lines is
  still not known (design 7.5).
- Branch predictor off on both harts: kept. Measured on the running board: `mhcr`
  (`0x7c1`) reads `0x00001030` on both harts, exactly bits 4, 5 and 12, so the predictor is
  on under Linux and the mask is right.

What the non-XIP kernel would allow later, not done now: ESP-IDF's "XIP from PSRAM" mode
keeps the caches enabled during erase and program (design 1.4). Here that would mean no
parked hart, interrupts on, no radio outage, and instead a lock around cramfs's copies (or
proof that the hardware holds a cache read of the flash back while SPIMEM1 is busy, which
no document says, design 7.4). It only works for the non-XIP kernel, and a miss that slips
through corrupts silently. Decision: stages 0 and 1 use the suspend path, which is right for
both kernels and is what measures the cost. If the erase time of stage 1 (30 ms typical,
400 ms maximum per sector) hurts the radio, the cache-on variant is the next thing to build,
before any filesystem.

### 1.2 The SPL now reads the flash with 4-byte addresses

- The SPL changed the cache's controller only (SPIMEM0: `USER2` = `ECh`, `RD_STATUS`,
  `CACHE_FCTRL` bit 1). The flash chip itself was not put into 4-byte address mode; `ECh`
  takes four address bytes in either mode (`docs/boot/2026-12-13_flash-32mb.md`).
- **SPIMEM1 has its own registers, including its own address length bit.** Measured on the
  running board: SPIMEM1 `CACHE_FCTRL` (`0x2050103C`) = `0x00000000` while SPIMEM0
  `CACHE_FCTRL` (`0x2050003C`) = `0x40000007`. The code writes SPIMEM1 registers only
  (`0x205010xx`).
- For a region above 16 MB every command with an address must carry 32 address bits and use
  the dedicated 4-byte opcodes, which work whatever address mode the flash is in:

  | Purpose | Opcode | SPIMEM1 setup |
  |---|---|---|
  | Read (stage 0) | `0Ch` fast read, 8 dummy cycles | `USER` = command, address, dummy, data in; `USER1` = `(31 << 26) \| 7`; `CACHE_FCTRL` bit 1 set |
  | Sector erase 4 KiB (stage 1) | `21h` | `USER` = command, address; `USER1` = `31 << 26`; `CACHE_FCTRL` bit 1 set; `CMD` = `BIT(18) \| BIT(17)` |
  | Page program (stage 1) | `12h` | as erase plus data out, `MOSI_DLEN` |
  | Write enable (stage 1) | `06h` | no address |

  `CACHE_FCTRL` bit 1 of SPIMEM1 is set for the command and put back afterwards. `B7h`,
  `E9h`, `C5h` and every status register write stay forbidden and do not exist in the code:
  nothing that outlives a reset is changed in the flash, so the ROM, the SPL and esptool
  keep working with their own commands.
- Why `0Ch` and not the design's plain read: SPIMEM1 `CLOCK` reads `0x80000000`, the flash
  core clock undivided, 80 MHz. The plain read (`03h`/`13h`) is limited to 80 MHz in the
  sibling part's data sheet (fR), every other command to 133 MHz (fC). The fast read keeps
  a margin without touching the clock register.
- A 32-bit address fills the `ADDR` register completely, so the question of how a 24-bit
  address is aligned in it (design, stage 1) does not arise.
- **Does a SPIMEM1 command disturb the cache's 4-byte read configuration?** By the register
  layout it cannot (separate blocks, the code writes none of SPIMEM0). It is measured
  rather than assumed: every operation copies six SPIMEM0 registers (`CTRL`, `USER`,
  `USER1`, `USER2`, `RD_STATUS`, `CACHE_FCTRL`) before and after its commands, reports both
  sets and raises a flag if they differ; the driver turns the flag into an error. In the
  emulator they do not differ. On the chip: not known until the image is flashed.
- Found on the way, relevant to the command sequence: SPIMEM1 `CTRL` reads `0x012C200C`,
  the quad I/O bits of the cache path. The sequence sets `CTRL` = `BIT(21)` (single line,
  WP high) and restores it, as the design's step 1 says; without that the data phase would
  use four lines. `FLASH_SUS_CTRL` reads `0x08002000`: automatic suspend and resume are
  off, so the code does not write that register (it would, and restore it, if the bits
  were set). `FLASH_WAITI_CTRL` reads `0x00050001` (`WAITI_EN` set, command `05h`).

### 1.3 Storage region: the top 4 MiB, not `0x180000`

Decision: flash `0x1C00000..0x1FFFFFF` (4 MiB), read through `0x41B00000..0x41EFFFFF`.

| | `0x180000..0x2FFFFF` (design) | `0x1C00000..0x1FFFFFF` (chosen) |
|---|---|---|
| Neighbours | inside the boot FIT's slot, 250 KiB above the FIT, directly below the device tree | above the root filesystem slot; nothing else up there |
| A wrong address, off by a little | U-Boot, OpenSBI or the device tree | still inside the region or beyond the end of the flash |
| esptool work on the boot chain | `0x100000` writes and the merged image pass through the slot | never touched by `flash-radio.sh` or by any image (the 32 MB image ends at the root filesystem) |
| Size | 1.5 MiB | 4 MiB (512 JFFS2 blocks of 8 KiB) |
| Opcodes | 3-byte (`20h`, `02h`) | 4-byte (`21h`, `12h`, `0Ch`), listed by the data sheet and used by esptool's stub on this chip above 16 MB (2026-12-13) |
| Reads | mapped window | mapped window as well, since the SPL maps the whole flash |
| Check before the first erase | none possible without writing | two 64 KiB patterns left there on 2026-12-13 (`0x1F80000`, `0x1FF0000`) hold their own flash address in every 16-byte record: a stage 0 read through SPIMEM1 proves the address framing before any erase exists |

The design chose the low slot for two reasons that no longer hold: reads of the upper half
were not possible through the cache (they are now), and only 3-byte opcodes were proven
(the 4-byte read is proven for the cache path, the 4-byte program and erase by esptool).

Things to know about the top region, none of them a reason against it:

- **The 24-bit alias of the region is the start of the root filesystem** (`0x1C00000` and
  `0xC00000` differ in bit 24 only). If the controller ever sent three address bytes after
  a 4-byte opcode, the flash would see an incomplete command and ignore it; if a 3-byte
  opcode were sent, it would hit the root filesystem. There is no 3-byte opcode with an
  address in the code, and the stage 0 read test checks the framing against the patterns.
  A damaged root filesystem is found by `esptool verify-flash` and repaired by writing
  `rootfs.cramfs` again.
- The block protect bits (BP0 to BP4) can cover the top of the array. Their value is not
  known; stage 0 reads status register 1.
- The scratch sector of stage 1 is `0x1E00000` (window `0x41D00000`), in the middle of the
  region, 2 MiB from either end. It reads erased today (`0xFFFFFFFF` at `0x41D00000` and at
  `0x41B00000`, read on the board).
- The two patterns must be erased before the region becomes a filesystem (stage 2).
- The emulator models a 16 MB flash: nothing about this region can be tested in it.

### 1.4 Other differences from the design text

| Design | Implemented | Reason |
|---|---|---|
| Result of `FLASH_INFO` printed by Linux from a buffer | Results stay in OpenSBI's SRAM; Linux fetches them word by word (`FLASH_RESULT`). Data to program is loaded the same way (`FLASH_STAGE`, stage 1) | No pointer from S-mode at all, so no address check and no copy from PSRAM around the cache suspend |
| PARK, PARK_STATUS, RELEASE | plus PREPARE | A queued call that arrives late must not be mistaken for a new one (same structure as the reference port) |
| Release the stall by restoring the register | Writes the release code `0xFF` into the other hart's field | The field of hart 0 reads `0x00` on the board (`0x207041EC` = `0x00FF0000`); `0xFF` is what `hsm.c` and ESP-IDF write |
| An operation trusts Linux to have parked the other hart | OpenSBI refuses (`SBI_ERR_DENIED`) unless the other hart is in the park loop or stopped (HSM state) | The M-mode side must not depend on the kernel being right |
| Read `0x40F02000` from the proc handler (alias test) | dropped | Answered on 2026-12-13 |
| `FLASH_READ` not in stage 0 | added to stage 0: `0Ch`, storage window only, at most 64 bytes | The region decision makes the 32-bit address path the thing to prove; a read proves it without a write opcode in the image |
| OpenSBI branch `esp32s31-zero/v1.6`, pinned in the fragment | local clone `src/opensbi`, branch `esp32s31-zero/flash-write`; nothing pinned, nothing pushed | As instructed; pin it when it is pushed |
| - | `/chosen/esp,s31flash-selftest = <n>` runs the calls at boot | The emulator's console takes no input. No board device tree has the property |

## 2. What was built

### OpenSBI (`src/opensbi`, new local clone of the Buildroot download, branch `esp32s31-zero/flash-write`)

| Commit | Content |
|---|---|
| `0a3ea693` | Espressif's commit, what the board runs. A rebuild with the Buildroot toolchain and options is byte-identical to `src/buildroot/output/images/fw_dynamic.bin` |
| `6b3704ab` | **Stage 0.** `platform/generic/espressif/esp32s31/flash.c`, `flash.h`; six ROM entry points in `rom.h`; a dispatch line in `esp32s31.c` |
| `eec19a44` | **Stage 1.** Erase and program of the scratch sector. Not in any image |

Vendor extension function ids (0 to 5 are the existing cache calls):

| Id | Name | Stage | What it does |
|---|---|---|---|
| `0x10` | `FLASH_CAPS` | 0 | a0 = 0: version and capability bits (`0x00010003` in stage 0); 1, 2: storage window base and size; 3, 4 (stage 1): writable base and size |
| `0x11` | `FLASH_PREPARE` | 0 | a0 = hart to be held: reset its handshake words |
| `0x12` | `FLASH_PARK` | 0 | called on the hart to be held: predictor off, loop in SRAM until released |
| `0x13` | `FLASH_PARK_STATUS` | 0 | bit 0: entered, bit 1: left |
| `0x14` | `FLASH_RELEASE` | 0 | let the held hart go and wait until it left |
| `0x15` | `FLASH_INFO` | 0 | `9Fh`, `05h`, `35h`, `15h`; register dump; timings |
| `0x16` | `FLASH_READ` | 0 | a0 = flash offset, a1 = 1..64: `0Ch` with a 4-byte address, storage window only |
| `0x17` | `FLASH_RESULT` | 0 | a0 = index: one of the 64 result words of the last operation |
| `0x18` | `FLASH_STAGE` | 1 | a0 = index, a1 = word: load the 64-byte program buffer |
| `0x19` | `FLASH_ERASE4K` | 1 | `06h`, check WEL, `21h`; scratch sector only |
| `0x1A` | `FLASH_PROGRAM` | 1 | `06h`, check WEL, `12h`; scratch sector only, 1..64 bytes, not across a 256-byte page |

Order inside an operation (`s31_flash_op`): refuse unless the other hart is held or
stopped; clear `mhcr` bits 4, 5, 12; stall the other hart through `0x207041EC` and wait for
its bit in `0x20586064`; write the data cache back; suspend instruction cache 0, 1 and the
data cache (ROM `0x2F800694`, `0x2F8006A4`, `0x2F8006B4`); save seven SPIMEM1 registers; the
commands; restore and read back; resume the caches (`0x2F8006B8`, `0x2F800698`,
`0x2F8006A8`); release the stall and wait; restore `mhcr`. Every wait has a limit; on a
limit in stage 0 the caches are resumed and the stall released before the error is
returned.

The flash opcodes in the stage 0 source are `9Fh`, `05h`, `35h`, `15h` and `0Ch`. There is
no write enable, program, erase or status write opcode in that commit, and the controller's
built-in command bits (`CMD` bits 19 to 31, which include chip erase) are never written:
`CMD` is only ever written with bit 18.

Stage 1 adds `06h`, `21h` and `12h` and nothing else. The address gate is one function
(`s31_flash_writable`) with compile-time constants, `0x1E00000` and `0x1000`, and a
build-time assertion that this range lies inside the storage window above 16 MB. After the
command the status register is polled until WIP is clear; the times until the controller's
command bit cleared and until WIP cleared are both recorded (design 7.4). If the flash is
still busy after about 5 s the system is reset (design 5.2). The data cache is invalidated
for the changed range before anybody else runs.

### Kernel (`src/linux`, branch `esp32s31-zero/flash-write` on `esp32s31-zero/nonxip-radio`, local)

| Commit | Content |
|---|---|
| `15eb63268` | **Stage 0.** `drivers/mtd/devices/esp32s31_flash.c`, `CONFIG_MTD_ESP32S31_FLASH`. This is kernel `#37`, on the board |
| `c15801c9b` | **Stage 1.** `CONFIG_MTD_ESP32S31_FLASH_WRITE` (default off): `erase`, `program`, `cycle` in the debug file, verification through the window, writes stopped after the first failed verification. Compiled with the option on and off; in no image |

`/proc/s31flash` (root only):

```
echo "info [count]"            > /proc/s31flash    ID and status registers, count times
echo "read <hex offset> [len]" > /proc/s31flash    up to 64 bytes, compared with the mapped window
echo "reset"                   > /proc/s31flash    clear the counters
cat /proc/s31flash
```

It shows: calls, successes, failures, the last error; the first ID and status registers
and how many later calls differed; the SPIMEM1 registers as OpenSBI found them; SPIMEM0
before and after; `mhcr`, the stall register, what the suspend calls returned; CPU cycles
of each step (stall, write-back, suspend, commands, resume, caches off, whole call), last
and maximum; and in nanoseconds, last and maximum: request until the other hart is held,
**interrupts off on the calling hart**, and the time the other hart spent inside OpenSBI.

The offset of `read` is passed to OpenSBI unchecked on purpose: the refusal of an address
outside the window is OpenSBI's job and this is how it is tested.

### This repository (uncommitted)

- `tools/radio-payload/kernel.config`: `CONFIG_MTD_ESP32S31_FLASH=y`.
- This record, `docs/logs/2026-12-14_flash-write-stage0-prep.txt`, a pointer in the design
  document, the state paragraph in `CLAUDE.md`.

### Under `src/` (not in git)

- `src/flash-write/stage0/`: `u-boot.stage0.itb` (the candidate), `fw_dynamic.bin`,
  `fw_dynamic.elf`, `u-boot.previous.itb`, `SHA256SUMS`, `RESTORE.txt`.
- `src/known-good-32m-nonxip-2/`: kernel `#37` with `RESTORE.txt`.

## 3. The boot chain image, byte for byte

`u-boot.itb` is a FIT with external data: a 948-byte header, then OpenSBI (133,932 bytes),
U-Boot proper (132,960 bytes), U-Boot's device tree (2,949 bytes). The candidate is the
board's file with the first blob replaced; the new blob has the same length, so the header
did not change.

```
                               board (known-good-bootchain)      candidate (flash-write/stage0)
size                           270792                            270792
sha256                         487fb6bf...605544bd               a5e012ee...f8bfa1c5
header   0x00000..0x003b3      identical (fdtdump output equal: same sizes, offsets, load
                               addresses, entry points, timestamp)
OpenSBI  0x003b4..0x20edf      differs: 65394 bytes, first at 0x445, last at 0x20e28
U-Boot   0x20ee0..0x4163f      identical (sha256 67b76fe5c50621d1... both)
fdt-1    0x41640..0x421c4      identical (and the three padding bytes behind it)
cmp -l board candidate         65394 lines, all offsets between 0x445 and 0x20e28
```

Inside OpenSBI (`size` of `fw_dynamic.elf`):

```
           text    data    bss    _fw_rw_start  _bss_end    _fw_end
0a3ea693  104177   2860  11152    2f020000      2f023b90    2f024000
6b3704ab  106641   2860  11440    2f020000      2f023cb0    2f024000   stage 0, the candidate
eec19a44  107393   2860  11504    2f020000      2f023cf0    2f024000   stage 1, not in an image
```

2,464 bytes of code and 288 bytes of zeroed data more. The code grew inside the padding
before the data (which starts at `0x2F020000` as before), so data, heap and stacks keep
their addresses and the binary keeps its size. So many bytes differ because every function
behind the new file moved, and with it every reference to them.

The candidate equals a clean build of commit `6b3704ab` from `git archive`.

## 4. What was tested, and how

| Test | Where | Result |
|---|---|---|
| Base OpenSBI rebuilt, compared with the board's | workstation | byte-identical: the build method reproduces what is on the board, so the candidate differs by the source change only |
| Candidate FIT against the board's FIT | workstation | section 3 |
| Boot chain on the board equals the saved one | board, `esptool verify-flash` of `0x2000` and `0x100000` | both digests match |
| Register values the code assumes | board, `/proc/s31radio` and JTAG (both harts halted for the reads) | SPIMEM1 and SPIMEM0 registers as in 1.2; stall register `0x00FF0000`, stalled status `0`; `mhcr` `0x1030` on both harts; `mcycle` and `cycle` count (`mcountinhibit` bit 0 clear); the six ROM entry points hold jump instructions |
| Candidate boots | emulator: full image with the candidate at `0x100000` | SPL, OpenSBI, U-Boot, kernel `#37`, shell prompt |
| Stage 0 calls | emulator, self-test property, 20 calls | 20 ok, 0 failed, 0 differing; flags `01` (other hart held and stalled, SPIMEM0 unchanged, SPIMEM1 restored); ID `c8 40 18` (the emulator's 16 MB part), status `00 02 00` |
| `FLASH_READ` at both ends of the window | emulator | both commands complete and return `ff` (the emulated flash ends at 16 MB; the comparison with the window fails there because the emulator image carries the 16 MB SPL) |
| Refusals: boot chain, the 24-bit alias, one byte below the window, past the end, 65 bytes, 0 bytes, wrap-around | emulator | 7 of 7 refused with `SBI_ERR_INVALID_PARAM` |
| New kernel with the OLD OpenSBI: detection | emulator and board | `s31flash: OpenSBI has no flash functions (error -2)`; `/proc/s31flash` says so; a command returns `ENODEV` |
| Regression of kernel `#37` on the board, old OpenSBI | board, over ssh | joined 11.4 s after boot; 300 x `/bin/true` 5.62, 5.60, 5.65 s; `python3 -c pass` 1.68, 1.07, 1.09 s, exit 0, `ssl`, `sqlite3`, `zlib` import; 5 scans 17 to 28 BSS; passive BLE scan 523 reports in 10 s, 55 advertisers; httpd `/cgi-bin/status` 200 three times; no Oops, BUG, WARNING or RCU stall line |
| Stage 1 sources | workstation | OpenSBI builds without warnings; the kernel file compiles with the write option on and off (`W=1`, no warnings) |

The emulator numbers for timing (`caches off 1017` cycles, `irqs off 65 us`) are the
emulator's and say nothing about the chip.

## 5. Not tested until the image is flashed

- Everything of stage 0 on the real chip: that the stall is acknowledged in
  `0x20586064`; that the ROM's suspend and resume calls return and leave both kernels'
  caches usable under a running Linux; that SPIMEM1 at 80 MHz returns `c8 40 19`; the
  status register values (block protection, QE, ADS, ADP); that SPIMEM0 is unchanged
  afterwards; the address framing of the 4-byte read against the patterns.
- The durations: time to hold the other hart, time with interrupts off, write-back time.
- What the radio does during the calls (the reason stage 0 exists).
- The call made from hart 1 (hart 0 held and stalled). The emulator's self-test runs on
  the boot hart.
- The path with CPU 1 offline. No record shows CPU hotplug ever used on this board.
- Stage 1 as a whole. It has run nowhere, not even in the emulator (there is no way to
  type a command there, and a boot-time erase hook was deliberately not written).
- A cold power cycle with the candidate. Every boot so far was a reset.

Known weak points of the implementation, by reading:

- Between the moment the other hart enters the park loop and the moment the caller masks
  its interrupts, an interrupt handler on the caller that waits synchronously for the
  other hart (a remote TLB flush through SBI, a cross call with wait) would wait until the
  park loop gives up after about 10 s. The window is microseconds long and such handlers
  are rare, but nothing excludes it.
- The first operation is the first use of the ROM's cache suspend under Linux on this
  chip. If it hangs, the board hangs with interrupts off.

## 6. Risk of the write of `0x100000`

What is written: 270,792 bytes at `0x100000` (67 sectors, `0x100000..0x142FFF`). The SPL at
`0x2000` is not touched; it is the code that loads this FIT.

| Failure | What happens | Recovery |
|---|---|---|
| The write is interrupted (cable, power) | The FIT is incomplete; the SPL is expected to find no valid image and stop (not tried) | Write again, or step 2 of `RESTORE.txt` |
| The new OpenSBI hangs or traps before U-Boot | No Linux, no console (early output does not reach USB). OpenSBI's trap handler halts the hart, it does not reset | Restore |
| It boots, Linux runs, something is subtly different | Not expected: the boot path executes the same source, moved by 2.4 KB | Restore |
| It boots and the first `info` call hangs the board | Board dead until reset. The kernel calls nothing by itself: after a reset it runs normally until the next command | esptool reset; then decide (restore, or debug over JTAG with `fw_dynamic.elf`) |

Recovery without the BOOT button: esptool resets the chip into the ROM's download mode
through the USB Serial/JTAG unit, which is hardware and does not depend on any code in
flash; the ROM runs before the SPL and before `0x100000` is read. What is proven on this
board: that reset works from a running Linux, from a hung kernel (many times), and once
with CPU 0 stopped inside the SPL in machine mode, before OpenSBI
(`docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md`, 2026-12-14, measurement traps).
A hang in OpenSBI or U-Boot is the same situation one step later. What is not proven: a
board that resets in a loop (with the factory firmware in 2026-12-11 the USB device came
and went and BOOT was needed). OpenSBI has no path that resets on a fault, so a loop is
not expected. Conclusion: BOOT is probably not needed, but someone should be able to press
it when the image is written.

The restore image is verified: `src/known-good-bootchain/u-boot.board.itb` matched the
board's flash today.

## 7. Flash command and stage 0 acceptance procedure

From the repository root; `PORT` is the S31 board's `/dev/serial/by-id` path. One process
on the port at a time. The full text with the restore command is in
`src/flash-write/stage0/RESTORE.txt`.

```
# 0. the board still holds the saved boot chain (writes nothing)
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after no-reset verify-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x2000 src/known-good-bootchain/spl_app.flash32.bin \
    0x100000 src/known-good-bootchain/u-boot.board.itb

# 1. write the candidate, only this slot
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x100000 src/flash-write/stage0/u-boot.stage0.itb

# restore, if needed
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x100000 src/known-good-bootchain/u-boot.board.itb
```

Acceptance, on the board (ssh or console). Stop at the first step that fails, save
`cat /proc/s31flash` and `dmesg`, and restore if the board is not usable.

1. **Boot.** Linux up, joined, ssh and httpd answer.
   `dmesg | grep s31flash` must show
   `OpenSBI flash functions 00010003, storage window flash 01c00000 length 00400000`.
   Run the regression of section 4 once (nothing has called the new code yet: this is the
   test of the moved OpenSBI alone).
2. **One call.** `echo "info 1" > /proc/s31flash; cat /proc/s31flash`. Expected:
   `id 1940c8 (c8 40 19 as expected)`; `sr2` with bit 1 set (QE) and bits 0, 2, 7 clear
   (ADS, SUS2, SUS1); `sr1` bits 0 and 1 clear (WIP, WEL), bits 2 to 6 recorded (block
   protection); `sr3` recorded, bit 4 (ADP) clear; `flags 01 (peer stalled)` with no text
   in capitals; `spimem0 before` equal to `spimem0 after` and equal to
   `012c200c 200000c0 7c000043 700000ec 0f000000 40000007`; `spimem1 as found` equal to
   section 1 of the log. If the ID is wrong but the call returns, nothing is damaged:
   record it and stop.
3. **Address framing.** `echo "read 1ff0000 64" > /proc/s31flash` and
   `echo "read 1f80000 64"`: both `equal to the mapped window`, the data begins
   `533331460000ff01` and `533331460000f801` ("S31F", then the record's own flash
   address, low byte first). Then `read 1c00000 64` and `read 1ffffc0 64` (equal; the first is erased).
4. **Refusals.** Each of these must fail with "Invalid argument" and leave `failed`
   counting: `read 100000 16`, `read c00000 16`, `read 1bfffff 2`, `read 1fffff0 64`,
   `read 1c00000 65`.
5. **1000 calls.** `echo reset > /proc/s31flash; echo "info 1000" > /proc/s31flash`:
   `failed 0`, `later calls that differ: 0`. Record the `ns:` and `cycles` lines: the
   maximum time with interrupts off is the figure that decides what stage 1 may cost.
6. **Under load, 1000 calls again**, with all of these running: a loop that checksums
   every file of the root filesystem (`find / -xdev -type f -exec md5sum {} +`, the sums
   compared with a run before the calls); `ping` from the workstation (loss compared with a
   minute without calls); a passive BLE scan (`s31bt lescan 10`, report rate compared);
   a download in a loop (`tools/soak/trafficloop.sh`). Pass: same checksums, no failed
   transfer, no disconnect, no Oops, BUG, WARNING, RCU stall or radio assertion in `dmesg`,
   the Bluetooth wake counters (`bt stat` in `/proc/s31radio`) without a missed target.
7. **From hart 1.** There is no `taskset` in the image:
   `python3 -c "import os; os.sched_setaffinity(0,{1}); open('/proc/s31flash','w').write('info 200')"`,
   then the same with `{0}`. Both without failures.
8. **CPU 1 offline.** `echo 0 > /sys/devices/system/cpu/cpu1/online`, `info 200`
   (`flags 02 (peer offline)`, `offline` counting), `echo 1 > .../online`, `info 10`
   (`flags 01` again). If taking the CPU offline fails by itself, record that and skip the
   step: it is a hotplug finding, not a flash one.
9. **Reset and repeat steps 1 and 2 once**, then save `cat /proc/s31flash` and the `dmesg`
   lines under `docs/logs/`.

Stage 1 comes after that, with its own decision: it needs a second write of `0x100000`
(OpenSBI `eec19a44`), a kernel with `CONFIG_MTD_ESP32S31_FLASH_WRITE=y`, the full flash
dump of design section 5.3 taken first, and status register 1 from step 2 showing that the
scratch sector is not protected.

## 8. Measured and rejected (do not retry)

- **"SPIMEM1 shares the cache's 4-byte address bit, so a command with a 3-byte address
  would break cache reads."** No: SPIMEM1 `CACHE_FCTRL` reads `0` while SPIMEM0's reads
  `0x40000007`.
- **"The plain 4-byte read `13h` is fine at the clock SPIMEM1 runs at."** SPIMEM1 runs at
  80 MHz undivided, which is the data sheet limit of that command in the sibling part.
  Use `0Ch`.
- **"Restore the stall register to release the hart."** The field of hart 0 holds `0x00`,
  not the release code. Write `0xFF`.
- **"Test the storage region in the emulator."** Its flash ends at 16 MB and the ID is
  `c8 40 18`.

## 9. Measurement traps

- `fdtput` on the board device tree needs `-p`: the tree has no `/chosen` node before
  U-Boot adds one.
- The emulator prints the kernel's version line with the build host's name. Do not paste
  whole emulator logs into the repository.
- OpenOCD names the predictor CSR `mhcr`, not `csr1985`; `riscv expose_csrs 1985` only
  prints a warning.
- `mcycle` advances between two JTAG reads of a halted hart. It says the counter runs, not
  how fast.
- A clone of OpenSBI embeds `git describe` in the banner; the Buildroot build has no git
  directory. Build with `OPENSBI_VERSION_GIT=` to get the same bytes.
- `sync-kernel.sh` copies the working tree of `src/linux`, which is now at the stage 1
  commit. With `CONFIG_MTD_ESP32S31_FLASH_WRITE` off that compiles to the same object size
  as the stage 0 file, but the next image will not be bit-identical to `#37`.

## 10. Board state at the end

- Flash `0x2000` and `0x100000`: unchanged, verified equal to
  `src/known-good-bootchain/spl_app.flash32.bin` and `u-boot.board.itb`.
- Flash `0x500000`: kernel `#37` (`src/known-good-32m-nonxip-2/`). Device tree and root
  filesystem unchanged (`src/known-good-32m-nonxip-1/`).
- Joined through the stored network, ssh and httpd answer, `/proc/s31flash` reports that
  OpenSBI has no flash functions.
- One reset (the kernel write) and two JTAG halts of well under a second each.

## 11. Open, not yet answered

- Everything in section 5.
- Whether the cache-on variant (1.1) is safe on this chip: what a cache read of the flash
  does while SPIMEM1 holds the pins.
- Whether the controller's `FLASH_PE` bit with `WAITI_EN` waits for the flash by itself
  (stage 1 records both times).
- The exact flash part number, and with it the real erase and program times.
- A name for the device tree node and a binding once there is an MTD device (stage 2).

## RESULT (2026-12-14): stage 0 written to the board and accepted

The owner approved the write of `0x100000`. `verify-flash` of `0x2000` and `0x100000`
against the saved boot chain matched first; then `u-boot.stage0.itb` was written (hash
verified). BOOT was not needed. Kernel `#37`. Log:
`docs/logs/2026-12-14_hw-flash-write-stage0-acceptance.txt`.

| Step of section 7 | Result |
|---|---|
| 1 Boot | ssh after 15 to 17 s in four resets, joined, httpd 200; `OpenSBI flash functions 00010003, storage window flash 01c00000 length 00400000` |
| 2 One call | `id 1940c8`, `sr1 00` (no block protection, WIP and WEL clear), `sr2 02` (QE only), `sr3 00`; `flags 01 (peer stalled)`; SPIMEM0 before and after equal to the expected six words |
| 3 Address framing | `read 1ff0000`, `1f80000`, `1c00000`, `1ffffc0`, 64 bytes each: all `equal to the mapped window` |
| 4 Refusals | all five refused (`errno -22, SBI error -3`) |
| 5 1000 calls, idle | 1000 ok, 0 differ; interrupts off 48 us typical, 232 us maximum; whole call 12,846 cycles typical, 71,748 maximum; the 1000 calls took 0.24 s |
| 6 1000 calls under load | 20 bursts of 50 during a checksum of 622 files, 12 downloads of 2 MB and a passive BLE scan: 1000 ok, same checksums, 0 failed downloads, still associated, 355 BLE reports in 10 s (35 per second), 0 missed wake targets, ping from the workstation 100 of 100 (30 of 30 before); interrupts off 362 us maximum |
| 7 From each hart | 200 calls pinned to CPU 1, 200 to CPU 0: 0 failed |
| 8 CPU 1 offline | 200 calls with `flags 02 (peer offline)`, 10 after bringing it back with `flags 01`: 0 failed; Wi-Fi stayed associated |
| 9 Reset and repeat | three more resets, steps 1 and 2 and 1000 calls again: same values |

Regression after it: 300 x `/bin/true`, `python3 -c pass`, a scan with 20 BSS, httpd.

Not covered: a cold power cycle with this image; step 6 used `wget` loops in place of
`tools/soak/trafficloop.sh` and checksummed `/bin /usr /lib /etc /sbin`; the kernel log was
checked for Oops, BUG, WARNING and RCU stall only. The first call after a boot keeps
interrupts off for about 280 us (cache writeback 83,399 cycles); later calls 47 us.

Status register 1 reads `00`: the storage region is not write protected, so stage 1 needs
no status write. Stage 1 is the next decision (second write of `0x100000`).
