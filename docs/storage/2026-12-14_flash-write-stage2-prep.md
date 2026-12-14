# Writable flash, stages 2 and 3 prepared: MTD device and JFFS2 on /data (2026-12-14)

Board: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0, flash JEDEC `c8 40 19` (32 MB).
On the board at the start: SPL with the 32 MB flash mapping, `u-boot.stage1.itb` at
`0x100000` (OpenSBI `3cceb28f`: erase and program of one scratch sector, accepted the same
day), non-XIP radio kernel `#40`, 32 MB layout root filesystem.
Design: `docs/storage/flash-driver-design.md` (sections 4 to 6). Stage 1 record with the
measured times: `docs/storage/2026-12-14_flash-write-stage1-prep.md` (RESULT).
Raw output: `docs/logs/2026-12-14_flash-write-stage2-prep.txt`.

**Nothing was written to the boot chain** (flash `0x2000`, `0x100000..0x2FFFFF`). The flash
writes of this work: the kernel slot (`0x500000`) once and the root filesystem slot
(`0xC00000`) twice through esptool, and erases and programs of the scratch sector `0x1E00000`
through the stage 1 OpenSBI. The stage 2 OpenSBI exists as an image file; writing it is
the owner's decision.

## Summary

- **OpenSBI** `5864772a`: the writable range is the storage window, flash
  `0x1C00000..0x1FFFFFF`, and nothing else changed. Build-time checks: the range is the
  window exactly, whole sectors, at or above 16 MB, at or above the end of the root
  filesystem slot, inside the flash. The program chunk stays 64 bytes (section 1.2).
- **Kernel** `9da1a3838`, build `#44`: the window is the MTD device `data` (`mtd1`, NOR,
  4 KiB erase blocks). JFFS2 is built in, without compression. io_uring is switched off to
  keep the kernel text below 4 MiB (section 3).
- **Root filesystem**: `/usr/bin/s31data` mounts `/data` once at boot and counts boots in
  `/data/boots`. It looks at the region first and mounts only an erased region, the
  leftovers of the stage 1 tests (which it erases) or an existing JFFS2; with a boot chain
  that cannot write the whole region it formats nothing and mounts an existing JFFS2 read
  only. Nothing else moved to `/data`.
- **Filesystem decision**: JFFS2 on 4 KiB blocks (section 2).
- **Candidate**: `src/flash-write/stage2/u-boot.stage2.itb`, same size as the image on the
  board, 58,046 bytes different from it, all inside the OpenSBI blob (section 4).
- **Emulator**, test-only range below 16 MB: raw MTD tests, JFFS2 format, files, remounts,
  two fill rounds, 300 rewrites: no failure. 25 cuts (a copy of the flash at a random
  moment of a write loop, then a boot from the copy), 16 of them with the filesystem 93 %
  full: every mount worked, no damaged file, no lost file. A boot chain that accepts one
  sector only, on top of that filesystem: mounted read only, flash unchanged (section 5). The first run
  caught one bug in the driver, fixed before anything went to the board (section 10).
- **Board, stage 1 OpenSBI, new kernel and root filesystem**: the MTD device is there;
  reads equal the window checksums of the stage 1 record; writes and erases work inside
  the scratch sector and fail with "I/O error" everywhere else, 13 of 13, with the system
  running on; `/data` is not mounted and says why; a JFFS2 mount by hand fails with an I/O
  error and changes nothing; the regression passes (section 6). The candidate itself boots
  in the emulator with the board's kernel and reports the right range.
- **Not tested**: everything that needs the stage 2 OpenSBI on the chip. Section 9 is the
  procedure for it.

## 1. OpenSBI

### 1.1 The change

Commit `5864772a` on `esp32s31-zero/flash-write` (local), on top of `3cceb28f`:

| | Stage 1 | Stage 2 |
|---|---|---|
| `S31_FLASH_WRITABLE_BASE` | `0x01E00000` | `0x01C00000` |
| `S31_FLASH_WRITABLE_SIZE` | `0x1000` | `0x00400000` |
| Build fails unless | inside the window, at most four sectors, clear of the two patterns | the range equals the window; whole sectors; at or above `0x1000000`; at or above `0x1C00000` (`S31_FLASH_ROOTFS_END`); ends at or below `0x2000000` |

The four-sector cap and the pattern check are gone with the definitions they used. The
writable range keeps its own two constants (numbers, not aliases of the window's), so the
"equals the window" check compares two things that are written down separately.

Not changed: the opcodes (`06h`, `21h`, `12h`, `04h`, the read set), the 64-byte chunk, the
page check, the write-enable check, the wait and the reset on the 5 s limit, and the
double gate: `s31_flash_write_ok()` runs when the call arrives and again directly before
the erase or program opcode is sent.

In the binary: `s31_flash_ecall` 536 to 548 bytes, `s31_flash_op` 2418 to 2426 bytes, every
other symbol the same size; text 107,865 to 107,889; data, bss, `_fw_rw_start`, `_bss_end`
and `_fw_end` unchanged. Built from a clean `git archive` of the commit, no warnings. The
same procedure on `3cceb28f` gives the stage 1 blob bit for bit.

### 1.2 The program chunk: 64 bytes kept

The controller's data buffer is 16 words, so one program command carries at most 64 bytes.
A 256-byte page in one call would be four program commands inside one stop of the system,
not one larger command. Numbers, from the stage 1 acceptance and from this kernel on the
board (CPU at 320 MHz):

| | 64 bytes per call (now) | 256 bytes per call (not done) |
|---|---|---|
| Flash busy per program command | 27,000 to 36,000 cycles, 85 to 110 us | the same, four times |
| Interrupts off per call | 144 us mean idle, 190 us under traffic, 485 us max | about 0.45 ms (4 x 100 us and one write-back and suspend) |
| Outside that, per call | other hart held after 30 to 120 us (456 max); 16 calls to load the buffer, 64 to fetch the result words, the comparison | once per 256 bytes instead of four times |
| Wall time | 0.47 ms per chunk: 4 KiB in 0.03 s, 136 KiB/s | about 0.7 ms per page, 350 KiB/s (estimate) |
| The whole 4 MiB | about 31 s | about 12 s |
| A 1 KiB file with its JFFS2 nodes (1.2 KiB) | 19 chunks, 9 ms | 5 calls, 4 ms |

Decision: no. The gain is a factor of about 2.6 on bulk writes, and `/data` holds small
files that are written rarely. The price would be new code in the M-mode command path (a
loop with four write-enable checks, a 256-byte buffer, new result words) in place of the
path that ran 46,000 programs on the chip in the stage 1 acceptance. The longest stop per
call would triple, still 50 times shorter than an erase. If bulk speed matters later, the
first step is in the kernel and needs no boot chain write: fetch the 64 result words only
after a failure, and load only the buffer words in use.

## 2. Filesystem: JFFS2, on 4 KiB blocks

### 2.1 Candidates in mainline, for 4 MiB of NOR with 4 KiB sectors

| | JFFS2 | UBIFS on UBI | A block filesystem on `mtdblock` | Raw A/B blob |
|---|---|---|---|---|
| Smallest erase block | any; the kernel splits a data node at a block edge | UBIFS needs logical erase blocks of at least 15 KiB (`drivers/mtd/spi-nor/Kconfig`), so 16 KiB or more: four sector erases per block | n/a | n/a |
| Fixed cost on 4 MiB | 2 blocks plus 2 % plus 100 bytes per block: 48 blocks, 192 KiB (`fs/jffs2/build.c`); 12 bytes of clean marker per block | UBI: two blocks for the volume table, one for wear levelling, two headers in every block; UBIFS: at least 17 logical blocks (superblock, master, log, LPT, orphan area, smallest main area) before any data, 272 KiB at 16 KiB, plus its index and journal reserves. Not measured here | none | none |
| Kernel text | 60.7 KB of objects before linking; with the MTD part of the driver 44 KB in `vmlinux` (section 3) | two subsystems, several hundred KB; the text limit of section 3 would need far more trimming | block layer is already in | none |
| Power loss | log-structured, CRC per node; a half-written node is ignored, a block without a clean marker is erased again | very good | poor: `mtdblock` rewrites a whole erase block for each changed sector, in place | good if written carefully |
| Wear | new nodes go to the free blocks in turn; 1 garbage collection pass in 64 takes a clean block, so data that never changes moves too | best | none: hot sectors are rewritten in place | manual |
| Verdict | **chosen** | wrong size class | rejected | fallback if the radio does not tolerate garbage collection |

littlefs would fit the size and the block size well but is not in mainline; F2FS and ext4
need a block device and bring the `mtdblock` problem.

### 2.2 Erase block size: 4 KiB, not the design's 8 KiB

The design proposed 8 KiB blocks (two sector erases per block) because `mkfs.jffs2` raises
anything smaller and a full-page data node (68 bytes of header plus 4096) does not fit a
4 KiB block. Neither binds here: no image is made with `mkfs.jffs2` (an erased region is
formatted by the first mount), and the kernel writes as much of a page as fits the block
and the rest into the next one (`jffs2_write_inode_range`, `jffs2_garbage_collect_dnode`).

| | 4 KiB blocks (chosen) | 8 KiB blocks |
|---|---|---|
| Blocks | 1024 | 512 |
| Reserve before writes are refused | 48 blocks, 192 KiB (4.7 %) | 19 blocks, 152 KiB (3.7 %) |
| Garbage collector wakes below | 49 free blocks | 20 |
| Minimum the filesystem mounts with | 5 blocks, 20 KiB | 5 blocks, 40 KiB |
| A full page of file data | always split in two nodes (a block holds 4084 bytes after its marker, a page with its header is 4164): 68 bytes more per page | one node unless it meets a block edge |
| Stop per block erase | one of 24 ms | two of 24 ms with a reschedule between |
| Live data moved before a block can be erased | at most 4 KiB | at most 8 KiB |
| RAM for the block table and node references | measured in the emulator at 384 blocks: 232 KiB less free memory after the first mount, 180 KiB of it slab; by that, about 0.5 MB at 1024 blocks | about half |
| `mkfs.jffs2` images | no | yes |

4 KiB is the flash's own geometry, the MTD device reports what the chip does, and the
filesystem passed fill, garbage collection and cut tests on it in the emulator (section 5).
The cost is 40 KiB of reserve and about 0.25 MB of RAM against 8 KiB blocks. A filesystem
written with 4 KiB blocks should mount with a later driver that reports 8 KiB (no node
crosses a 4 KiB edge, and the scan treats a clean marker in the middle of a block as dirty
space, with a notice); the reverse is not true. Not tried.

### 2.3 Options

`CONFIG_JFFS2_FS=y` with: no compression (`JFFS2_ZLIB`, `RTIME`, `LZO`, `RUBIN` off,
`CMODE_NONE`): the data is small, and zlib deflate alone is about 20 KB of text and a 270 KB
workspace (both approximate). No write buffer (`JFFS2_FS_WRITEBUFFER` off: that is for NAND and data flash):
on NOR every node is on the flash when the write returns, and the driver marks obsolete
nodes in place (`MTD_BIT_WRITEABLE`). No summary, no extended attributes. Mount option
`noatime`.

### 2.4 Numbers still to be measured on the board

Mount time and RAM for the full 1024 blocks need the stage 2 boot chain. Known so far:

- The scan reads the first 256 bytes of an empty block and all of a block that holds
  nodes, as plain copies from the mapped window (no stop of anything). 4 MiB read in full
  takes 0.17 s at the window's 25 MB/s; the emulator mounts 1.5 MiB with files in 0.10 s of
  its own time, which says little about the chip.
- The first mount of an erased region erases every block again and writes a clean marker:
  1024 erases of 24 ms, 25 to 30 s in the background, at the back-to-back rate that the
  stage 1 acceptance ran for 2 x 200 cycles (no lost ping, no failed download, 16 % fewer
  downloads).
- `df` on an empty filesystem: 88 KiB used of 1536 in the emulator (the reserve and the
  clean markers). By the same rule about 205 KiB of 4096 on the board, 3.8 MiB available.

## 3. Kernel

### 3.1 The driver

`drivers/mtd/devices/esp32s31_flash.c`, `CONFIG_MTD_ESP32S31_FLASH_MTD` (new, depends on
the write option), commit `9da1a3838` on `esp32s31-zero/flash-write` (local):

| | |
|---|---|
| Device | `data`, one device, no partitions, no master device: the storage window as OpenSBI reports it (`FLASH_CAPS` 1 and 2). The flash offset of the window is added in one place. Registered at `late_initcall`, after the root filesystem's `mtd0` |
| `mtd_info` | `MTD_NORFLASH`, `MTD_CAP_NORFLASH` (writable, bit-writable), size `0x400000`, `erasesize` 4096, `writesize` 1, `writebufsize` 64. Read only (`MTD_CAP_ROM`) if OpenSBI has no write functions |
| Read | `memcpy_fromio` from the window, mapped once (`ioremap` of `0x41B00000`, 4 MiB), under the driver's mutex. No call into OpenSBI |
| Write | chunks of at most 64 bytes that do not cross a 256-byte page, one OpenSBI call each. The chunk is read first: a chunk that would clear no bit is left out (no stop), and after the program the chunk must equal old AND new, as NOR does it. `cond_resched()` between chunks |
| Erase | whole sectors only, one OpenSBI call per sector, read back as `ff`, `cond_resched()` between sectors. A sector that already reads erased is erased all the same (after an interrupted erase it may read `ff` and not hold) |
| Locking | the one mutex of the driver around every request, so a read never sees a write of several chunks half done and the 64-byte buffer in OpenSBI cannot be loaded by two writers. Inside it, per call, the existing protocol: other hart held, interrupts off |
| Errors | a failed comparison or a failure inside OpenSBI stops all writes until the next boot (`-EIO`, then `-EROFS`), as before. A request that OpenSBI refuses before sending anything is `-EIO` to the MTD user, counted, and stops nothing |
| OpenSBI accepts less than the window | the device is still the whole window; writes outside fail with `-EIO`. The kernel log says "writable only where OpenSBI accepts it" |
| `/proc/s31flash` | kept. Two more lines: the device with its users, and counters (reads, writes, chunks programmed and left out, erases, refused, errors). `reset` clears them |
| `erase`, `program`, `cycle` in `/proc/s31flash` | answer "Resource busy" while the device is open or mounted (they would write underneath a filesystem). `cycle` takes the sector as a fourth argument and works without it only while the writable range is one sector |

No device tree change: the driver takes everything from OpenSBI. `mtdblock` stays off.
`_point` is not implemented (JFFS2 then reads through `_read`).

### 3.2 Size, and the 4 MiB limit of the kernel text

The text is mapped with megapages and an atomic instruction just before a megapage
boundary is not atomic on this chip, so `sync-kernel.sh` fails the build if one sits
within 18 bytes before `0xC0400000`. While the text ends below that address there is
nothing to check in it.

| Kernel | text | data | bss | `_etext` | `Image` | atomic scan |
|---|---|---|---|---|---|---|
| `#40`, before this work | 4,407,348 | 1,019,216 | 210,201 | `c03fee82` (4,478 bytes below) | 5,438,456 | 0 hits |
| plus the MTD device and JFFS2 | 4,451,456 | 1,033,948 | 211,145 | `c0409702` (38,658 bytes above) | | 0 hits |
| the same without io_uring: `#44` | 4,363,292 | 1,030,088 | 211,129 | `c03f4082` (49,022 bytes below) | 5,405,696 | 0 hits |

JFFS2 and the device cost 44,108 bytes of text and 14,732 of data. That put the end of the
text 38 KB past the boundary. The scan found nothing there, so that kernel would have been
allowed, but only by where one function happened to fall. Taken out instead:
`CONFIG_IO_URING` (with `IO_URING_ZCRX` and `IO_WQ`), 98 KB of objects, 88,252 bytes of
text in `vmlinux`. Nothing in the image uses it: the string `io_uring` does not occur in
busybox, dropbear, `iw`, the CPython 3.12 binary and library or its extension modules.
`MemTotal` went from 25,752 to 25,780 kB. The margin below the boundary is now 49 KB
where it was 4 KB.

Other things that could go if more room is needed, none touched: the Ethernet driver and
PHY library (141 KB and 72 KB of objects; this board has no Ethernet, the CoreBoard has),
USB host and HID (184 KB and 54 KB; the DWC2 controller is not wired on this board), MMC
(110 KB; the SD node is off).

The kernel options are in `tools/radio-payload/kernel.config` and apply to the XIP output
as well; only the non-XIP kernel was built and run.

## 4. The boot chain image, byte for byte

Made as before: the OpenSBI blob (file offset `0x3B4`, 133,932 bytes) replaced in the
stage 1 image. Same length.

```
                               on the board (stage1)   candidate (stage2)      original (known-good-bootchain)
size                           270792                  270792                  270792
sha256                         49cfa1e6...5b43787b     07b9ae7e...09b66747     487fb6bf...605544bd
header   0x00000..0x003b3      a662326769b56dc9        a662326769b56dc9        a662326769b56dc9
OpenSBI  0x003b4..0x20edf      0e0ce986e28d6df4        67f1f85c4e46ce83        af300bba791cf5d0
U-Boot, fdt-1 0x20ee0..end     566db715c00884b7        566db715c00884b7        566db715c00884b7
cmp -l stage1 stage2           58046 bytes, all offsets between 0x1080 and 0x1bbe4
cmp -l original stage2         79454 bytes, same part of the file
```

(The three middle lines are the first 16 digits of the SHA-256 of each part.) 58,046
bytes for 24 bytes of code: two functions grew by 12 and 8 bytes and everything linked
after them moved.

`src/flash-write/stage2/`: `u-boot.stage2.itb`, `fw_dynamic.bin`, `fw_dynamic.elf`,
`u-boot.previous.itb` (the stage 1 image, the restore target), `SHA256SUMS`, `RESTORE.txt`
(verify, write, restore, wipe).

## 5. Emulator

### 5.1 Setup

esp-emu 1.5.0, `--psram-size 32M --console usb-jtag --control-tcp`. `tools/storage/emu-stage2.py`
builds the image and runs everything; `tools/storage/emu-guest-test.sh` is the only job of
the test root filesystem (the emulator's console takes no input).

| Part | What ran | Difference from the board |
|---|---|---|
| OpenSBI | branch `esp32s31-zero/debug-flash-write-emu-stage2`, `8351918e`: window and writable range at flash `0x180000`, 1.5 MiB, capability bit 15 | two constants and one build-time check. **Test-only: on a board that range is the boot FIT's slot.** The blob lives in the session's scratch directory, not under `src/flash-write/` |
| OpenSBI for the last run only | the same source with the writable range cut to one sector (`0x240000`) and the "equals the window" check taken out; not committed | stands in for the stage 1 boot chain under a filesystem made by stage 2 |
| Kernel | the board's source (`9da1a3838`) built with `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y` | that one option. With the board's kernel the Bluetooth controller task spins on CPU 1 for ever in the emulator, RCU stalls and every `umount` hangs (section 11) |
| Root filesystem | the tree of `src/out-radio-nonxip` with the busybox of the 32 MB image, `s31data` and `s31mtd` as on the board, no Wi-Fi settings, no SSH key | 384 blocks instead of 1024 |

### 5.2 Phase A: raw MTD, then JFFS2 from an erased region (0 failures)

| Test | Result |
|---|---|
| `s31mtd fill` and `verify`: 12 KiB at the start, 256 bytes at the very end, 522 bytes from offset `0x40fd` (across two pages, unaligned both ends); bytes below and above still `ff` | ok |
| `dd` of 40 KiB of random data at 64 KiB, read back with `dd`, `cmp` | equal |
| NOR semantics: `0f` then `f0` written to the same byte | reads `00` |
| `dd` past the end of the device | refused |
| Erase of three blocks; the block after them keeps its data | ok |
| `/proc/s31flash`: erase below and above the window, of the root filesystem, program of the kernel, program across the end of the window | refused, 5 of 5 |
| `cycle 1` without a sector (range larger than one sector) | refused; `cycle 2 3 77 181000` runs |
| `flash_eraseall` of the whole device, blank check, fill of all 1.5 MiB (25,424 chunks), verify | ok |
| Random data in the region: `s31mtd classify` | `unknown`; `s31data` does not mount, says why, and the data verifies unchanged afterwards |
| `s31mtd erase-used`, then `s31data` | `mounted (region was erased), boots 1`; JFFS2 erases all 384 blocks in the background and marks them (settled 4.5 s of emulated time later) |
| `/proc/s31flash` `erase` while mounted | refused ("Resource busy") |
| Files: 1 KiB and 100 KiB of random data, 100 small files, rename into a directory, delete, append, overwrite of the 100 KiB file with 50 KiB, a symlink; checksums | written |
| `umount`, `mount` | checksums equal, symlink there, deleted file gone |
| Fill until "No space left", twice, deleting in between | 40 files of 32 KiB fit each time (1280 KiB of 1536); checksums of the other files equal afterwards |
| 300 rewrites of a 1 KiB file by rename | ok, last one there; checksums equal |
| `umount`, `mount`, checksums | equal |
| Flash read back from the host (control channel) against the image that was loaded | 0 blocks of 4 KiB changed outside the window; 384 of 384 inside |

Device counters at the end of phase A: 32,899 writes, 9.67 MB, 177,927 chunks programmed,
144 left out, 2,637 sectors erased, 0 refused, 0 errors.

### 5.3 Cuts

Phase B writes numbered files in a loop (1.5 to 3.3 KiB of random data with its own
checksum in the first line, written beside and renamed, the file 40 back deleted). The
host waits for a random number of files and a random fraction of a second, copies the
whole emulated flash through the control channel and kills the emulator. The copy is the
flash of the next run, which mounts, checks every file and goes on.

| Series | Runs | Result |
|---|---|---|
| 1: filesystem nearly empty (11 % used) | 9 runs, 9 cuts (the last one checked by the first run of series 2) | every run: `s31data` mounts (`region was jffs2`), boot counter 2 to 10 in order, 0 damaged files, 0 lost (the highest file present is the last one reported before the cut, or the one after it), 5 times a left-over temporary file, 0 blocks changed outside the window |
| 2: 1100 KiB of ballast added, 93 % used, so the garbage collector moves data and erases all the time | 13 runs, 12 cuts checked, 5 to 40 files per run | every run: mounts, boot counter 11 to 23 in order, ballast checksum equal, 0 damaged, 0 lost, 7 times a left-over temporary file, 11 to 43 sectors erased per run, 0 blocks changed outside the window |

| 3: as 2, with the final `s31data` (it reads the writable range from `/proc/s31flash` first) | 3 runs, 3 cuts (the last one checked by the run below) | as series 2; boot counter 24 to 26 |

In all: 25 cuts checked, 506 files written, 26 boots counted without a gap.

**The boot chain put back to one that accepts a single sector** (the restore path of
section 9, with a filesystem present). A second test-only OpenSBI, window as above and
writable range one sector (`0x240000`), booted on the last copy of series 3:
`s31data` reports `mounted read only: the boot chain accepts writes for 00240000 length
00001000 of the region 00180000 length 00180000 only (boots 26)`; `/proc/mounts` shows
`ro`; the checksums of phase A and all 49 files of the write loop verify; a write fails;
after 20 s the device counts 0 erases and 0 refused requests (JFFS2 starts no garbage
collector on a read-only mount); the flash copied back from the emulator is identical to
the image that was loaded.

**The candidate itself** (`u-boot.stage2.itb`) with the board kernel `#44` and the 16 MB
image: boots to the shell; `OpenSBI flash functions 00010007`, `erase and program accepted
for flash 01c00000 length 00400000`, `mtd1 "data": flash 01c00000 length 00400000, 4 KiB
sectors, writable`. The emulator's flash ends at 16 MB, so what the window reads there is
not flash: `s31data` found `1024 of 1024 blocks hold data, 0 start with a JFFS2 node`,
classified it `unknown` and left it alone.

After a cut inside a data node the next mount logs one notice of the kind
`jffs2: notice: (60) check_node_data: wrong data CRC in data node at 0x000eb5cc` and
carries on: that is the half-written node being dropped. Nine of the 16 runs of series 2
and 3 had one; no `jffs2:` line of any other kind appeared in any run.

### 5.4 What the emulator does not show

- No busy time: a program or an erase is complete at once. A cut therefore falls between
  two flash commands (a node half written, a block erased and not yet marked), never
  inside one. A half-programmed chunk and a half-erased sector exist only on the chip.
- No radio, no heat, no real timing. 384 blocks, not 1024.
- The gate constants differ from the candidate's (as in stage 1).
- The emulator kernel differs from the board's by the one Bluetooth option.

## 6. Board, with the stage 1 OpenSBI

Kernel `#44` to `0x500000` and the new root filesystem to `0xC00000` with esptool, hashes
verified. The device tree is unchanged (the file equals the one on the board) and was not
written. Boot chain untouched. The root filesystem was written a second time after
`s31data` was changed to look at the writable range first (the last two rows of the first
table, and the regression, are from that final image; the rows before them ran on the
first one, which differs in that script only).

| Test | Result |
|---|---|
| Boot | joined 11.0 s after boot; `OpenSBI flash functions 00010007`, `erase and program accepted for flash 01e00000 length 00001000`, `mtd1 "data": flash 01c00000 length 00400000, 4 KiB sectors, writable only where OpenSBI accepts it, I/O error elsewhere` |
| `/proc/mtd` | `mtd0: 01000000 01000000 "rootfs"`, `mtd1: 00400000 00001000 "data"` |
| `s31data` at boot, first version of the script | `s31mtd classify`: `stage1` (33 of 1024 blocks hold data, none outside the stage 1 test areas). It erased the scratch sector (allowed), was refused at the first pattern (`erase at 380000: I/O error`), mounted nothing and wrote `not mounted: the region holds the stage 1 test patterns and erasing them failed` to `/run/s31data.status` and the kernel log. Boot went on: join, ssh, httpd |
| Whole device read through `/dev/mtd1` | CRC-32 below the scratch sector `9a4109e5`, above it `05937f79`: the values of the stage 1 record. Pattern record at `380000` reads `53333146 0000f801 ...` (its own flash address) |
| Inside the scratch sector (device offset `200000`): fill and verify of 4 KiB, erase, blank check, 522 bytes unaligned across pages with the neighbours still `ff`, `dd` of 3 KiB in and out with `cmp` | all ok; 122 chunks programmed |
| Outside it: `s31mtd erase` at `0`, `1ff000`, `201000`, `380000`, `3ff000`; `s31mtd fill` at `0`, `1fff00`, `201000`, `100000`; `dd` to the first and to the last KiB; `flash_eraseall` | each "I/O error": 12 requests, with the next row 13, and the device counts `refused by OpenSBI 13, other errors 0`. Nothing stopped, the kernel log has no line about it |
| A write that starts inside the sector and runs past its end (`200f80`, 256 bytes) | "I/O error"; the 128 bytes inside were written and verify, the 128 after the edge still `ff` |
| `dd` past the end of the device; write to `/dev/mtd1ro` | "No space left on device"; "Permission denied" |
| `/proc/s31flash` `erase 1e00000` with `/dev/mtd1` open | "Resource busy"; `cycle 2 3 99` with the device closed runs (range is one sector); `erase 1c00000`, `program 1dfffff 2 0`: "Invalid argument" |
| Whole device read again at the end | both CRCs unchanged, scratch sector erased |
| JFFS2 mount by hand, `mount -t jffs2 -o noatime mtd:data /data` | fails after 3.3 s with "I/O error": JFFS2 finds 32 blocks of data without a node and says `Cowardly refusing to erase blocks on filesystem with no valid JFFS2 nodes` (`empty_blocks 992, bad_blocks 32`). No erase, no program (counters 0), both CRCs unchanged. The 3.3 s are 352 kernel messages on the console, not the scan |
| Interrupts off per erase and per 64-byte program through the MTD path | 24.7 ms mean, 24.9 max; 150 us mean, 374 max |
| 100 `cycle` rewrites of the scratch sector under a download loop and three passive BLE scans (`tools/storage/radio-load.sh`) | 87 downloads of 2 MB in 60 s, 0 failed; BLE 44, 51, 47 reports per second; ping 300 of 300, max 103 ms; 0 missed wake targets; 0 disconnects; 59.9 C |
| `s31data` at boot, final version | `not mounted: the boot chain accepts writes for 01e00000 length 00001000 of the region 01c00000 length 00400000 only, so it cannot be formatted (region is stage1)`. No erase, no program, nothing refused (counters 0). Joined 8.2 s after boot |
| `s31mtd classify` at the end | `stage1`: 32 of 1024 blocks hold data (the two patterns; the scratch sector is erased) |

Regression on `#44`:

| | |
|---|---|
| `info 100` | 100 ok, `id 1940c8 sr1 00 sr2 02 sr3 00`, 0 differ |
| Reads through SPIMEM1 against the window (5 places) | all equal |
| Read refusals | 5 of 5 |
| 300 x `/bin/true` | 5.36, 5.41, 5.38 s (`#40`: 5.49 to 5.54) |
| `python3 -c pass` | 1.70 (first after boot), 1.08, 1.09 s; `ssl`, `sqlite3`, `zlib` import |
| 5 scans | 15 to 25 BSS; link -17 dBm |
| Passive BLE scan, 10 s | 557 reports (56 per second), 55 advertisers; wake counters: 0 targets missed |
| httpd | `/cgi-bin/status` three times locally, 200 three times from the workstation; ping 20 of 20 |
| ssh | every test above ran over it |
| Kernel log | no Oops, BUG, WARNING or RCU stall line |

Window checksums on the running board (`tools/storage/wincrc.py`), the reference for
section 9. Kernel and root filesystem lines are new, the others as after stage 1:

```
flash 0100000..02fffff boot FIT slot          crc32 93ba6a6f sha256 2bc81b5f6dc0dd33
flash 0300000..04fffff device tree slot       crc32 ff0c60ed sha256 9d21118f78fefac8
flash 0500000..0bfffff kernel slot            crc32 f1d021e0 sha256 051a0427ecd90aa9
flash 0c00000..1bfffff root filesystem slot   crc32 0fdaec2e sha256 983c407c11234119
flash 1c00000..1dfffff storage below scratch  crc32 9a4109e5 sha256 4bda3a28f4ffe603
flash 1e01000..1ffffff storage above scratch  crc32 05937f79 sha256 9c10391e82569a07
flash 1e00000..1e00fff scratch sector         crc32 f154670a sha256 f47a8ec3e9aff231   (erased)
```

## 7. Userspace

- `/usr/bin/s31data` (`board/radio/rootfs_overlay`), started by `::once:` in `inittab`:
  in the background, so nothing waits for it and a hang in it cannot hold up the shells,
  ssh or the join. One line of result in `/run/s31data.status` and in the kernel log.
- `/usr/bin/s31mtd` (`tools/storage/s31mtd.c`, built by `board/radio/post-build.sh`):
  `dev`, `info`, `classify`, `erase`, `erase-used`, `blank`, `fill`, `verify`.
- `/data` exists in the image as an empty directory. busybox has `flash_eraseall` and
  `flashcp` for raw tests.

What `s31data` does, by what `s31mtd classify` finds in the 1024 blocks:

| Region | Rule | Action |
|---|---|---|
| `erased` | every byte `ff` | mount. JFFS2 erases every block once more and marks it: the format |
| `jffs2` | at least one block starts with a JFFS2 node (`85 19`) | mount |
| `stage1` | data only in the three places the stage 1 tests wrote (the scratch sector `0x1E00000` and the patterns at `0x1F80000` and `0x1FF0000`), and no JFFS2 node | erase the blocks that hold data (33 at most, 32 as the board stands), then mount. **This erases the two patterns** |
| `unknown` | anything else | nothing: no erase, no mount, the status line says so |

Before any of that it reads from `/proc/s31flash` what the boot chain accepts. If that is
not the whole region (the stage 1 chain: one sector; the stage 0 chain: nothing), nothing
is erased and nothing formatted: `erased` and `stage1` are left as they are and not
mounted, and `jffs2` is mounted read only. The status line names the two ranges.

JFFS2 has a guard of its own for the last case: a region that holds data and not one valid
node does not mount (section 6). `s31data` decides before that, with a message that says
what to do. A region with a filesystem and foreign data in other blocks is mounted, and
JFFS2 then erases the foreign blocks; that is how JFFS2 treats any block it cannot read.

On `/data` after the mount: `boots`, a decimal number, read, incremented, written to
`boots.new` and renamed. Nothing else. The host key, `authorized_keys` and the Wi-Fi
settings stay in the image.

## 8. Risks

### 8.1 The write of `0x100000`

As for stages 0 and 1: 67 sectors, the SPL is not touched, recovery by esptool through the
ROM loader (BOOT was not needed in the two writes so far). The candidate executes the
stage 1 code with two constants changed; it was not run anywhere, since the emulator
cannot reach its range. What ran in the emulator is the same source with other constants.

### 8.2 What can now be written, and what cannot

The gate widens from one sector to 1024. Everything below `0x1C00000` stays refused in
M-mode, checked twice, whatever Linux passes. The address-framing risks of the stage 1
record (6.2) are unchanged in kind, but an erase that went to the 24-bit alias of its
address would now hit `0xC00000..0xFFFFFF`, the first 4 MiB of the root filesystem, from
any sector of the window, where stage 1 could only alias to `0xE00000`. Stage 1 ran over 700
erases and 46,000 programs with 4-byte opcodes and the dump comparison found every byte
outside the sector unchanged; section 9 repeats that comparison after the whole window has
been erased and written.

### 8.3 Wear

The sibling part's data sheet gives 100,000 erase cycles per sector. 1024 sectors.

| Use | Erases | Time to 100,000 cycles on the most used sector |
|---|---|---|
| The boot counter: about 300 bytes of nodes per boot | about one block per 13 boots (estimate from the node sizes) | at 100 boots a day the device turns over about three times a year: not in reach |
| 100 KiB written per day | 26 blocks a day | the device turns over every 39 days: 10,000 years |
| 1 KiB rewritten every second, filesystem nearly empty | 25,000 blocks a day over about 970 free blocks, 26 cycles per block and day | 10 years |
| The same with the filesystem 90 % full | the same erases, and more for moving live data, over about 100 free blocks: 250 or more per block and day | 13 months or less |
| The acceptance of section 9 | under 10 erases per sector | - |

What JFFS2 does about it: new nodes are written to the free blocks in turn, and an erased
block goes to the end of the free list, so writes rotate through all free blocks; one
garbage collection pass in 64 picks a block of clean data, so data that never changes
moves too. That is rough levelling, not counted levelling: JFFS2 keeps no erase counters.
What it does not do: protect against a writer that never stops. The rule stays that no
log, no `/var` and nothing periodic goes on `/data`, and that the filesystem is kept well
below full.

The driver's counters (`erases`, sectors) are since boot only. A lifetime count would need
a file on `/data`, which is itself a writer; not done.

### 8.4 Power loss and resets

- **Power cut during a program:** the node's CRC does not match at the next mount, the
  node is dropped (the notice of section 5.3). A file written beside the old one and
  renamed is either the old or the new one. A file rewritten in place can be a mix.
- **Power cut during an erase:** the block has no clean marker at the next mount and is
  erased again. This is why the driver never skips an erase.
- **The driver's own read-back fails** (a chunk that does not hold): all writes stop until
  the next boot and JFFS2 sees `-EIO`, then `-EROFS`. Files already written stay readable.
- **Reset with the flash still powered** (RESET button, esptool, brown-out reset, a
  panic): the flash finishes the erase by itself in up to 27 ms measured, 400 ms by the
  data sheet, and ignores reads meanwhile. What the ROM and the SPL do if they read at
  once is still not known (stage 1 record, 6.4). In stage 1 that needed a test run in
  progress; with JFFS2 the garbage collector can be erasing at any time after a write, so
  the window is open more often, though each erase is short. A reboot from Linux cannot
  fall into an erase: the erase is one call into OpenSBI with both harts inside it.
- Not prepared: the debug hook that resets from inside an erase, and a switchable supply
  for real power cuts (design 5.3, stage 4).

### 8.5 A full filesystem

Writes fail with "No space left on device" when fewer than 48 blocks are free; deletes
are allowed down to 2. In the emulator a full filesystem refused writes, deleted and
filled again twice without damage. Close to full the garbage collector does the most work
per byte written (it must move live data to free a block) and wear concentrates on the few
free blocks (8.3). If the boot counter cannot be written the status line says so and
nothing else changes. Nothing in the image depends on `/data`, so a full or broken `/data`
cannot keep the board from booting, joining or answering ssh.

### 8.6 The radio during garbage collection bursts

Every erase is one stop of both harts: 24 ms mean, 27.5 ms max measured, 400 ms by the
data sheet for an aged sector. JFFS2 erases in three situations: the format after the
first mount (1024 erases in a row, about half a minute); after a large delete (every
block of the file, in a row, when the collector gets to them); and under steady writing
(about one erase per 4 KiB written, more when nearly full). Between two erases the rest
of the system runs (`cond_resched()` and the collector's own pacing), so a burst looks
like the back-to-back test of stage 1: stops of 24 ms with gaps. Measured there: no lost
ping, no failed download, no missed Bluetooth wake target, downloads 16 % fewer while it
lasted, ping maximum 120 ms against 97.

Not measured: a burst of 1024; a burst during an upload; BLE connections (passive scans
only so far, and a connection has deadlines that a scan does not); what an erase of
100 ms or more does, which this chip has not produced yet. If a burst is not acceptable
the levers are: write rarely and by explicit action, keep the filesystem far from full,
and as a last resort the raw A/B blob of design 4.3.

### 8.7 Other

- The first boot with the stage 2 chain erases the two address patterns. The read test of
  the stage 0 and stage 1 records that used them no longer applies; the acceptance writes
  and verifies the whole window instead.
- `cycle`, `erase` and `program` in `/proc/s31flash` can now reach any sector of the
  window. They are refused while the device is open or mounted. With `/data` unmounted
  they destroy what they are pointed at, like `flash_eraseall`.
- Going back to the stage 1 chain later leaves a JFFS2 in the window that stage 1 cannot
  write. `s31data` sees that from `/proc/s31flash` and mounts it read only. Tested in the
  emulator (section 5.3), not on the board. A mount by hand without `-o ro` in that state
  would let JFFS2 try erases and writes that all fail with I/O errors; nothing can reach
  the flash, but the log fills.
- The format after the first mount starts about 3.5 s after boot and runs for half a
  minute, across the Wi-Fi join (8 to 11 s after boot). The join under back-to-back erases
  has not been tried; `s31wifi` joins again if it fails. Step 2 of the acceptance records
  the join time of that boot.
- Heat: nothing here loads the transmitter beyond the traffic loop; the thermal guard and
  the near-access-point cap stay on.

## 9. Flash command and acceptance procedure for stages 2 and 3

From the repository root; `PORT` is the S31 board's `/dev/serial/by-id` path; `<board>`
and `<workstation>` are their addresses. One process on the port at a time. The full text
with the restore commands is in `src/flash-write/stage2/RESTORE.txt`.

```
# 0. the board holds what is expected (writes nothing, leaves the board in the ROM loader)
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after no-reset verify-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x2000 src/known-good-bootchain/spl_app.flash32.bin \
    0x100000 src/flash-write/stage1/u-boot.stage1.itb \
    0x500000 src/known-good-32m-nonxip-4/fit_kernel.itb \
    0xC00000 src/known-good-32m-nonxip-4/rootfs.cramfs

# 1. write the candidate, only this slot
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --before no-reset --after watchdog-reset write-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x100000 src/flash-write/stage2/u-boot.stage2.itb

# restore (stage 1 image), if needed
.venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after watchdog-reset write-flash \
    --flash-mode keep --flash-freq keep --flash-size keep \
    0x100000 src/flash-write/stage1/u-boot.stage1.itb
```

On the board over ssh, with a second terminal on the workstation. Copy the tools first
(`/tmp` is a RAM disk, so again after every reset):
`scp -O tools/storage/wincrc.py tools/storage/data-accept.sh tools/storage/radio-load.sh root@<board>:/tmp/`.
On the workstation for the traffic steps: `scripts/soak-server.py <workstation> 8731`
(stop it at the end), and `ping -i 0.2 -c <n> <board>` alongside each of them.

**Stop conditions, in every step:** `STOPPED` in `/proc/s31flash`; `other errors` or
`refused by OpenSBI` other than 0 in its `mtd:` line (outside step 5); flags text in
capitals; a `s31flash:` error line in `dmesg`; a line of `wincrc.py` for the boot FIT,
device tree, kernel or root filesystem slot that differs from step 1; a board that resets
by itself. Then: save `cat /proc/s31flash` and `dmesg`, do not repeat the failed command,
take a dump (step 12) to see what changed.

1. **Boot and the unchanged rest.** Linux up, joined, ssh and httpd answer.
   `dmesg | grep -E "s31flash|s31data"`: `erase and program accepted for flash 01c00000
   length 00400000` and `mtd1 "data": flash 01c00000 length 00400000, 4 KiB sectors,
   writable`. Any other range: stop. `python3 /tmp/wincrc.py`: device tree, kernel and
   root filesystem lines as in section 6; the boot FIT line is new, note it.
2. **The first-use format.** `cat /run/s31data.status`: `mounted (region was stage1),
   boots 1`. `cat /run/s31data.erase`: 32 blocks erased (the two patterns; the scratch
   sector is erased already). `cat /run/s31wifi.status`: the join time of this boot,
   against the usual 8 to 11 s. **The two test patterns at
   `0x1F80000` and `0x1FF0000` are gone from here on.** JFFS2 is now erasing and marking
   all 1024 blocks: watch `grep "^mtd:" /proc/s31flash` until `erases` stops at 1056
   sectors (32 and 1024) and note how long after boot that is (`cut -d' ' -f1
   /proc/uptime`). `dmesg | grep -i jffs2`, `df -k /data` (about 3.8 MiB available),
   `cat /data/boots`. Record `free`.
3. **Raw device, whole 4 MiB (stage 2).** This destroys the filesystem of step 2 on
   purpose. `umount /data`; `echo reset > /proc/s31flash`; then, each under
   `sh /tmp/radio-load.sh <workstation>:8731 90 <command>` with ping running:
   - baseline first, no command, 60 s;
   - `s31mtd erase 0 400000`: 1024 erases back to back. Record the time (expected 26 to
     30 s), `interrupts off per erase` (mean, max), downloads and failures, BLE reports
     per second, ping loss and maximum, wake counters, disconnects, temperature;
   - `s31mtd blank 0 400000`;
   - `s31mtd fill 0 400000 1`: 65,536 chunks. Record the same and the time (expected
     about 31 s);
   - `s31mtd verify 0 400000 1`, and `python3 /tmp/wincrc.py` (the four slot lines as in
     step 1).
4. **Raw device, parts.** `s31mtd erase 1ff000 3000` (the scratch sector of stage 1 and
   its neighbours); `s31mtd blank 1ff000 3000`; `s31mtd verify 0 1ff000 1` and `s31mtd
   verify 202000 1fe000 1` (everything else kept its data); `s31mtd fill 1ff0fd 20a 2`,
   `verify` of the same, `blank 1ff000 fd`, `blank 1ff307 2cf9`.
5. **Refusals.** Each must fail, with nothing stopped: `echo "erase 1bff000" >
   /proc/s31flash`, `erase c00000`, `erase 100000`, `erase 500000`, `erase 0`,
   `program 1bfffff 2 0`, `program 500000 16 0`, `erase 1c00010`, `cycle 1` ("Invalid
   argument" each); `dd if=/dev/zero of=/dev/mtd1 bs=4096 seek=1024 count=1` ("No space
   left"); `(exec 3< /dev/mtd1; echo "erase 1c00000" > /proc/s31flash)` ("Resource
   busy"). The `mtd:` line: `refused by OpenSBI 0` (the driver never passed a bad
   request on from the MTD side).
6. **Format and mount (stage 3).** `s31mtd erase 0 400000`; `s31mtd classify` (`erased`);
   `free`; `/usr/bin/s31data`; status `mounted (region was erased), boots 1`. Wait for
   the 1024 erases as in step 2. `free` again: the difference is the RAM cost.
   `umount /data`, then `time mount -t jffs2 -o noatime mtd:data /data`: the mount time
   of an empty filesystem. `dmesg | grep -i jffs2`: no line beyond the version.
7. **Files.** `sh /tmp/data-accept.sh files`; `sh /tmp/data-accept.sh check`;
   `umount /data`; `time mount -t jffs2 -o noatime mtd:data /data` (mount time with
   0.5 MiB of files); `check` again. Then `sh /tmp/data-accept.sh fill` (two rounds to
   "No space left"; note how many files of 64 KiB fit, expected about 58) and `check`.
8. **1000 small synchronous writes under traffic.** `echo reset > /proc/s31flash`;
   baseline `sh /tmp/radio-load.sh <workstation>:8731 120`; then
   `sh /tmp/radio-load.sh <workstation>:8731 120 sh /tmp/data-accept.sh rewrites 1000`.
   Record: the time for the 1000, sectors erased and chunks programmed, interrupts off
   per erase (max), downloads and failures against the baseline, BLE reports per second,
   ping loss and maximum, wake counters (missed, not rescued), disconnects, temperature.
   Pass: all 1000 written, `check` ok, no stop, no kernel trouble, no "not rescued" wake,
   link up without a rejoin. Lost pings, failed downloads and a lower BLE rate are
   results to record; they decide whether garbage collection needs bounding (8.6).
9. **Reboot.** `reboot`. After the boot: status `mounted (region was jffs2), boots 2`;
   copy the tools again; `sh /tmp/data-accept.sh check`; `df -k /data`.
10. **Reset in the middle of a write loop**, five times. On the board:
    `nohup sh /tmp/data-accept.sh loop > /tmp/loop.out 2>&1 &`, then `tail -n 1
    /tmp/loop.out` a few seconds later and note the number. On the workstation at once:
    `.venv/bin/esptool --chip esp32s31 -p "$PORT" --after watchdog-reset flash-id`.
    After the boot: status `mounted (region was jffs2)` with the next boot number;
    `dmesg | grep -i jffs2` (a "wrong data CRC" notice for the node that was being
    written is expected, an error is not); copy the tools; `sh /tmp/data-accept.sh
    check`: 0 damaged files, and the highest file is at least the number noted.
    This shows a reset at a random moment of writing and erasing. It does not show a
    power cut (the flash keeps its power and finishes), nor what the ROM and the SPL do
    with a flash that is busy when they start (esptool holds the chip in the loader
    longer than an erase takes).
11. **The checks that stand in for a fsck** (JFFS2 has none). After step 10: (a) the
    mount itself, with no `jffs2:` line of level warning or error; (b) every file read
    back in full, which makes JFFS2 check the CRC of every node:
    `sh /tmp/data-accept.sh check` and `find /data -type f -exec sha256sum {} + >
    /tmp/all1`; (c) `umount /data`, mount, the same `find` into `/tmp/all2`, `cmp
    /tmp/all1 /tmp/all2`, `df -k /data` equal before and after; (d) wait two minutes
    after the mount (the collector checks every node in the background) and look at
    `dmesg` again; (e) `grep -E "^write: range|^mtd:" /proc/s31flash`: no `STOPPED`, 0
    refused, 0 errors.
12. **The rest of the flash is unchanged.** On the board `python3 /tmp/wincrc.py`: the
    four slot lines as in step 1. On the workstation:
    ```
    .venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --after no-reset \
        read-flash 0 0x2000000 out/backup/s31_post-stage2_32MB_2026-12-14.bin
    .venv/bin/esptool --chip esp32s31 -p "$PORT" -b 921600 --before no-reset --after watchdog-reset verify-flash \
        --flash-mode keep --flash-freq keep --flash-size keep \
        0x2000 src/known-good-bootchain/spl_app.flash32.bin \
        0x100000 src/flash-write/stage2/u-boot.stage2.itb \
        0x300000 src/known-good-32m-nonxip-4/esp32s31-zero.dtb \
        0x500000 src/known-good-32m-nonxip-4/fit_kernel.itb \
        0xC00000 src/known-good-32m-nonxip-4/rootfs.cramfs
    tools/storage/dumpcmp.py out/backup/s31_post-stage1_32MB_2026-12-14.bin \
        out/backup/s31_post-stage2_32MB_2026-12-14.bin \
        --ignore 0x100000:0x43000 --ignore 0x500000:0x530000 --ignore 0xc00000:0xe50000 \
        --ignore 0x1c00000:0x400000
    ```
    Pass: `outside the scratch sector and the ignored ranges: identical`, and five
    digests match. The ignored ranges are what was written with esptool on purpose since
    the reference dump (the boot FIT, the kernel and the root filesystem, each rounded up
    to 64 KiB; `verify-flash` covers those exactly) and the storage window. The dump
    holds the Wi-Fi credentials: it stays in `out/backup/`. After the reset: boot, join,
    status `mounted`, `check`, and the regression of section 6.

Save `/proc/s31flash` after steps 2, 3, 6, 8 and 11 and the outputs of `radio-load.sh`
under `docs/logs/2026-12-14_hw-flash-write-stage2-acceptance.txt`, without addresses or
names.

Stage 4 (real power cuts, the reset hook) and stage 5 (host key, `authorized_keys`, Wi-Fi
settings on `/data`) are separate decisions after these numbers.

## 10. Measured and rejected (do not retry)

- **"Adding JFFS2 breaks the 4 MiB rule."** It moves the end of the text 38 KB past the
  boundary, and the scan still finds no atomic instruction there. It was brought back
  below anyway, by dropping io_uring.
- **"JFFS2 needs 8 KiB blocks."** `mkfs.jffs2` does; the kernel does not. 4 KiB blocks
  passed format, fill, garbage collection and 25 cuts in the emulator.
- **"A larger program chunk than 64 bytes."** The controller's buffer is 64 bytes; a page
  would be four commands in one call. Factor 2.6 on bulk writes, not worth new M-mode
  code (1.2).
- **"Mounting a region that holds foreign data would erase it."** Only if there is at
  least one valid JFFS2 node as well. With none, JFFS2 refuses the mount by itself
  (`Cowardly refusing`), seen on the board. `s31data` does not rely on it.
- **"The MTD reference count tells whether the device is in use."** Not for a device
  without partitions: `__get_mtd_device` takes a reference only for a partition or with
  `CONFIG_MTD_PARTITIONED_MASTER`. The first version of the busy check read `refcnt` and
  let `/proc/s31flash erase` through while `/data` was mounted (caught by the emulator
  test). The driver counts users in `_get_device` and `_put_device` now.
- **"Switch the radio off in the emulator through the device tree."** The radio driver
  does not bind by its node; renaming the node changes nothing.
  `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y` is what keeps the controller task from starting.

## 11. Measurement traps

- **The board's kernel cannot run a long test in the emulator.** The Bluetooth controller
  task (`s31r/btdm`) spins on CPU 1 from the moment the controller is enabled; nothing
  shows for 21 s, then `rcu_sched self-detected stall`, and from then on anything that
  waits for an RCU grace period hangs (`umount`, `mkdir` in the test). The stage 0 and 1
  emulator runs ended before that. Use a kernel with the deferred Bluetooth option.
- With CPU 1 spinning the emulator's flash operations look 8 times faster than with it
  idle (fill of 1.5 MiB in 3.0 s against 25.5 s of emulated time). Emulated time says
  nothing about the chip either way.
- `pkill -f <pattern>` on the workstation also matches the shell that runs it when the
  pattern is in the same command line.
- The 3.3 s of the failed mount on the board (section 6) are console output: 320 lines
  of "Magic bitmask not found". The scan itself read 385 KB.
- `sync-kernel.sh` runs a full `make` of the Buildroot output afterwards, so it also
  rebuilds that output's root filesystem with whatever the overlay holds at that moment.
- `strings Image | grep "Linux version"` prints the format string first (`# SMP` with no
  number); take the banner from `vmlinux` or from `uname -v`.
- The window checksums of section 6 are tied to the kernel and root filesystem on the
  board. After any esptool write take new ones.
- busybox `sha256sum -c` prints one line per file; count `: OK`, do not read the status
  only.

## 12. Board state at the end

- Flash `0x2000` and `0x100000`: not written. The boot FIT slot checksum is the one taken
  after stage 1.
- Flash `0x500000`: kernel `#44`; `0xC00000`: the new root filesystem
  (`src/known-good-32m-nonxip-4/`, with `RESTORE.txt`). Device tree unchanged.
- Storage window: as stage 1 left it, except that the scratch sector is erased. Both
  patterns intact.
- Joined through the stored network, ssh and httpd answer, `/data` not mounted (by
  design, until the stage 2 chain is written).
- Two sessions in the ROM loader (kernel and root filesystem; the root filesystem again),
  each ended by a watchdog reset.

## 13. Open, not yet answered

- Everything of section 9: the stage 2 gate on the chip, JFFS2 on 1024 real blocks, mount
  time, RAM, the format burst and garbage collection under traffic.
- What a half-programmed chunk and a half-erased sector look like to JFFS2 on this part
  (real power cuts, stage 4).
- What the ROM and the SPL do after a reset with the flash busy (stage 1 record, 6.4).
- Erase time over the life of a sector, and whether any erase on this chip ever takes
  100 ms or more.
- BLE connections and uploads during erase bursts.
- The read-only mount with a boot chain that cannot write the region, on the board (run
  in the emulator only), and the `stage1` branch of `s31data` from the erase to the mount
  in one go (its parts ran: the classification on the board, the erase and the mount of
  an erased region in the emulator).
- The Wi-Fi join during the format burst of the first boot.
- The XIP kernel with these options: not built. Its text limit and its behaviour during
  an erase are a separate question (design, section 2a).
- The emulator test kernel differs from the board kernel by one option, and its OpenSBI
  from the candidate by two constants.
