# Writable flash storage under Linux on the ESP32-S31-Zero: design

Date: 2026-12-12. Status: design only. Nothing in this document was run on the board. No
serial port was opened, nothing was flashed, built or reset. Every hardware statement carries a
source; statements that could not be sourced are collected in section 7.

**Update 2026-12-14:** stages 0 and 1 are implemented and stage 0 is built, not yet on the
board. What changed against this text (kernel in PSRAM, 4-byte addresses, the storage region
moved to the top 4 MiB at flash `0x1C00000`, function ids, `0Ch` instead of the plain read)
is in `docs/storage/2026-12-14_flash-write-stage0-prep.md`, section 1. Where the two
disagree, that record is the current one; this text is left as written.
Stage 0 is on the board since 2026-12-14 (RESULT section of that record). Stage 1 is
reviewed and prepared, with its acceptance procedure, in
`docs/storage/2026-12-14_flash-write-stage1-prep.md`; the scratch sector is flash
`0x1E00000`, not the `0x240000` of this text.

Question: how do we give Linux a writable, persistent filesystem on the board's own NOR flash
(Wi-Fi credentials, SSH keys, settings), and what is the smallest safe first step?

## 0. Summary

- **Recommendation.** Keep the XIP kernel for now. Put the erase and program primitives in
  OpenSBI (M-mode, already executing from internal SRAM), reached through a new function of
  the existing vendor SBI extension. A small custom Linux MTD driver parks the other hart in
  that SRAM code, calls the primitive, and exposes exactly one partition. Reads go through the
  existing memory-mapped window. On top of it: JFFS2, 1.5 MiB, in the unused part of the
  U-Boot slot (flash `0x180000..0x300000`), mounted on `/data`.
- **Why M-mode.** ESP-IDF's procedure for this chip needs the branch predictor switched off on
  both cores while the flash is busy, and that control is a machine-level CSR. Linux in S-mode
  cannot do it. An independent ESP32-S31 Linux port already ships this same shape and uses
  JFFS2 on it with an XIP kernel (section 3.3).
- **First milestone.** Read the JEDEC ID and the three status registers through SPIMEM1 from
  the OpenSBI primitive with the other hart parked and the caches suspended, 1000 times under
  load, with no write command in the code at all. It proves the park, suspend and resume
  machinery, which is where the risk is, before any erase exists.
- **Main risks.** Radio outage for the length of each operation (about 0.3 ms per program
  chunk, 30 ms typical and 400 ms maximum per 4 KiB erase); a cache line fetched from flash
  while the flash is busy; a reset in the middle of an erase; writing a status register.
- **Not settled by documents.** Whether the radio libraries survive a 30 to 400 ms interrupt
  blackout, the write-protect bits currently set in the chip, and the behaviour of several
  controller bits that the manual does not describe (section 7).

## Sources and how they are cited

| Key | What | Version |
|---|---|---|
| TRM | `docs/hardware/esp32-s31_technical_reference_manual_en.pdf` | Pre-release v0.2 |
| DS | `docs/hardware/esp32-s31_datasheet_en.pdf` | Pre-release v0.6 |
| IDF | ESP-IDF master, paths relative to its root | `2ef4b3a9` |
| SPL | `src/u-boot/board/espressif/esp32s31/` (our fork) | `0144404e` |
| SBI | Espressif OpenSBI, `platform/generic/espressif/esp32s31/` | `0a3ea693` |
| LNX | `src/linux`, branch `esp32s31-zero/radio-wip` | `150912a1c` |
| GD | GigaDevice GD25B256E datasheet, DS-00658 | Rev 1.1, June 2023 |
| GP-L | GrieferPig/linux-esp32-s31, branch `v6.18-esp32-s31` | `0cb2d48` |
| GP-S | GrieferPig/opensbi-esp32-s31, branch `v1.9-esp32-s31` | `c8d6e92c` |
| JC | jcmvbkbc/linux-xtensa, branch `xtensa-6.11-esp32` | branch head |

Reference copies fetched for this study are in `src/ref/flash/` (gitignored): `trm.txt` and
`ds.txt` (pdftotext of the two manuals), `datasheets/GD25B256E_mouser.pdf` with `b256e.txt`,
`gp-linux-flash/` (sparse clone, the two MTD driver files), `jcmvbkbc/` (three files).
GP-S is in `src/ref/gp-opensbi/`.

Two limits of the sources, stated once:

1. **The TRM has no chapter on the SPI memory controllers.** Its release table lists no MSPI
   chapter, and the only text is the three paragraphs of section 5.3.3 and the address table
   5.3-2. Everything about SPIMEM0 and SPIMEM1 registers below comes from the ESP-IDF register
   headers and low-level driver, not from the manual. Many of those register fields carry the
   comment "only for internal debugging purposes".
2. **The exact flash part is not known.** The chip answers JEDEC `c8 40 19`
   (`docs/hardware/README.md`). GD25Q256D, GD25Q256E and GD25B256E all use that ID. The only
   datasheet that could be downloaded was GD25B256E, whose QE bit is fixed at 1 (GD table 6).
   Our chip had QE clear from the factory (`docs/debugging/2026-12-11_slow-boot-flash-dio.md`),
   so it is not the B variant. The timing figures below are therefore from a sibling part of
   the same family and density, not from the confirmed part.

## 1. Hardware

### 1.1 Controllers and pins

- The chip has two independent MSPI blocks, "Flash MSPI" and "PSRAM MSPI" (TRM 5.3.3). Their
  register ranges are `0x2050_0000..0x2050_1FFF` and `0x2050_2000..0x2050_3FFF` (TRM table
  5.3-2).
- Each block holds two controllers. ESP-IDF names them `DR_REG_FLASH_SPI0_BASE 0x20500000`,
  `DR_REG_FLASH_SPI1_BASE 0x20501000`, `DR_REG_PSRAM_MSPI0_BASE 0x20502000`,
  `DR_REG_PSRAM_MSPI1_BASE 0x20503000` (IDF `components/soc/esp32s31/register/soc/reg_base.h:50-53`).
- **SPIMEM0 (`0x20500000`) serves the cache.** It holds the flash MMU table
  (`SPI_MEM_C_MMU_ITEM_CONTENT_REG` at offset `0x37c`, IDF `spi_mem_c_reg.h`) and the read
  command used for cache misses. **SPIMEM1 (`0x20501000`) sends commands.** The ESP-IDF flash
  driver only ever binds to SPIMEM1 (`spimem_flash_ll_get_hw`, IDF
  `components/esp_hal_mspi/esp32s31/include/hal/spimem_flash_ll.h:40`; `SPIMEM_LL_APB SPIMEM1`,
  `spi_flash_ll.h:47`). Our SPL uses the same split (SPL `spl_flash.c:97,106`).
- Both flash controllers drive the same six pins: SPICS, SPIQ, SPIWP, SPIHD, SPICLK, SPID,
  pins 36 to 42, described as the "3.3 V SPI0/1 interface for connection to off-package flash"
  (DS pin description and table 2-13). A hardware arbiter decides which controller owns the
  pins (`SPI1_MEM_C_SPI0_LOCK_EN`, "SPI0 lock SPI0/1 arbiter", IDF `spi1_mem_c_reg.h`, offset
  `0xa4` bit 7; `SPI_MEM_C_LOCK_DELAY_TIME`, SPIMEM0 offset `0x54`). The arbiter's rules are
  not documented anywhere we have.
- **PSRAM is on the other block, with its own pins and supply.** It is in the package, 8-bit
  DDR, 1.8 V (`VDD_PSRAM_1P8`), and the datasheet lists "Concurrent access to flash and PSRAM"
  as a feature (DS feature list). ESP-IDF encodes the same thing as
  `SOC_MEMSPI_IS_INDEPENDENT` and `SOC_PSRAM_MEMSPI_IS_INDEPENDENT` (IDF
  `components/soc/esp32s31/include/soc/soc_caps.h:367-368`).
- **But the cache in front of them is shared.** Each core has a private 32 KB instruction
  cache and the two cores share one 64 KB data cache (TRM 5.3.3.2). Both caches serve the
  flash window and the PSRAM window: instruction bus 0 is flash, instruction bus 1 is PSRAM,
  and the single data bus covers both (IDF `components/esp_hal_cache/esp32s31/include/hal/cache_ll.h:942-959`).
  So "PSRAM is independent of flash" is true on the wire and false at the cache: suspending
  the cache to protect flash also cuts off PSRAM.
- Internal memory that does not pass through the external-memory cache: HP SRAM, 512 KB at
  `0x2F000000` (TRM 5.3.2.2), and the mask ROM at `0x2F800000` behind its own small ROM cache
  (TRM 5.3.2).
- Flash MMU: 64 KB pages, 1024 entries, so a 64 MB virtual window starting at `0x40000000`;
  an entry is a page number with a valid bit at bit 12 (IDF
  `components/soc/esp32s31/include/soc/ext_mem_defs.h:57-63,85`; SPL `spl_cache_mmu.c`).

### 1.2 What must be true while an erase or program runs

- **The cache cannot read the flash during a program or erase.** ESP-IDF states it three
  times: during write commands "the flash is in a unreadable state" (IDF
  `docs/en/api-reference/peripherals/spi_flash/spi_flash_concurrency.rst:12`); "The Flash
  device doesn't allow reading while it is being erased/programmed, even when the data is not
  in the region being erased/programmed ... the Flash data read by DMA is unpredictable"
  (same file, lines 115-117); and for code running from PSRAM, "access to cache mapped
  regions in flash ... is still not allowed while the flash is being erased/written,
  regardless of whether the erase/write region and the mapped region overlap ... to prevent
  reading corrupted data from the cache" (IDF `.../spi_flash/xip_from_psram.inc`).
- The flash side agrees: only status reads are answered during a self-timed cycle, and reads
  of the array need a prior suspend (GD 7.30).
- The dangerous failure is not a fault but a silent one: a miss served during the busy period
  puts wrong bytes into a cache line that then stays valid.

### 1.3 Suspend and resume

- **The flash family supports it.** Program/Erase Suspend `75h` and Resume `7Ah`; SUS1 (erase
  suspended) is status bit S15, SUS2 (program suspended) is S10; after a suspend, any other
  sector can be read; tSUS is 20 us maximum; at least 100 us (tRS) must pass between a resume
  and the next suspend (GD 7.30, 7.31, table 6, AC characteristics).
- **The controller supports it.** SPIMEM1 can send the suspend when the cache needs the flash
  and the resume afterwards: `FLASH_PES_EN` (auto-suspend, `FLASH_SUS_CTRL` offset `0x9c` bit
  5), `PES_PER_EN` (auto-resume, bit 4), suspend and resume opcodes in `FLASH_SUS_CMD`
  (`0xa0`) and `SUS_STATUS` (`0xa4`), reset values `0x7575` and `0x7a7a`, status mask in
  `PESR_END_MSK` (IDF `spi1_mem_c_reg.h`; setup sequence in IDF
  `components/esp_hal_mspi/spi_flash_hal_iram.c:160-188`). Capabilities
  `SOC_SPI_MEM_SUPPORT_AUTO_SUSPEND`, `_AUTO_RESUME`, `_SW_SUSPEND`, `_CHECK_SUS` are all 1
  for this chip (IDF `soc_caps.h:354-364`).
- **ESP-IDF does not enable it for this flash ID.** The GigaDevice driver grants the suspend
  capability only to IDs `C84016`, `C84017`, `C84018` and `C84319`; ours is `C84019`
  (IDF `components/spi_flash/spi_flash_chip_gd.c:38-48`). With any other ID,
  `esp_flash_suspend_cmd_init` returns "not supported" (IDF `esp_flash_api.c:1607-1610`). The
  option is off by default and labelled "READ DOCS FIRST" (IDF `components/spi_flash/Kconfig:6-22`).
- **ESP-IDF warns against it for exactly our case.** Auto-suspend "relies heavily on strict
  timing" and cannot be used with "triggering interrupt very frequently (e.g., LCD flush,
  bluetooth, Wi-Fi, etc.)" (IDF `.../spi_flash/auto_suspend.inc`). An XIP Linux kernel is worse
  than a frequent interrupt: with a 32 KB instruction cache it misses into flash all the time
  (`docs/debugging/2026-12-11_userspace-slow-xip-icache.md`), so an erase could be suspended
  faster than it makes progress.
- The brown-out detector can also trigger a flash suspend (TRM, brown-out detector, register
  bit `LP_ANA_BOD_MODE0_CLOSE_FLASH_ENA`). Not used here.

Conclusion: suspend is a later optimisation to shorten the blackout (stage 6), driven by our
own code at chosen points, not the hardware's automatic mode, and only after the part number
is confirmed.

### 1.4 What ESP-IDF does on this chip

Default configuration (code executing from flash, no auto-suspend), for every SPIMEM1
operation including reads (IDF `components/spi_flash/spi_flash_os_func_app.c:208-279`, table
in the comment at 221-227):

1. The other core is sent an IPC call and spins in `spi_flash_op_block_func`, which lives in
   internal RAM, with its scheduler suspended, its non-IRAM interrupts disabled and **its
   branch predictor disabled**, because "the branch predictor issues speculative cache
   requests while this core spins in IRAM" (IDF `components/esp_mspi/cache_utils.c:76-121`).
2. The calling core disables its non-IRAM interrupts and its branch predictor, then suspends
   the caches of both cores (`cache_utils.c:122-195`). Suspend is three mask-ROM calls,
   `Cache_Suspend_L1_CORE0_ICache`, `Cache_Suspend_L1_CORE1_ICache`, `Cache_Suspend_L1_DCache`
   (IDF `cache_ll.h:278-301`, `components/esp_mm/esp_cache_utils.c:23-33`).
3. From then on "all CPUs should execute code and access data only from internal RAM"
   (IDF `spi_flash_concurrency.rst:87`). Interrupt handlers registered as IRAM-safe keep
   running; all others are held off (lines 79-108).
4. The branch predictor control is CSR `0x7c1` (`MHCR`), bits 4, 5 and 12 (IDF
   `components/riscv/include/riscv/rv_utils.h:53-56,566-575`). It is a machine-mode CSR.
5. Long work is cut up: after 20 ms of erasing the driver yields for one tick between erase
   commands, and writes go in chunks of at most 8192 bytes (IDF `components/spi_flash/Kconfig:230-265`).
6. Timeouts: sector erase 600 ms, page program 500 ms, idle 200 ms (IDF
   `components/spi_flash/spi_flash_chip_generic.c:67-71`).

When code runs from PSRAM instead (`CONFIG_SPIRAM_XIP_FROM_PSRAM`), ESP-IDF keeps the caches
enabled during erase and program, provided nothing is mapped from flash at that moment
(`spi_flash_os_func_app.c:241-253`, `xip_from_psram.inc`). That is the hardware precedent for
configurations (b) and (c) in section 2.

What ESP-IDF does about the radio: it does not pause it. The Wi-Fi interrupt is installed
straight into the interrupt controller, outside the bookkeeping that disables non-IRAM
interrupts (IDF `components/esp_wifi/esp32s31/esp_adapter.c:164-179`), and the frequently
used Wi-Fi and receive paths are linked into internal RAM (`CONFIG_ESP_WIFI_IRAM_OPT`,
`CONFIG_ESP_WIFI_RX_IRAM_OPT`, both default y, IDF `components/esp_wifi/Kconfig:273-298`). The
Bluetooth library goes further and checks at init that its "RAM" dispatch tables and every
function in them are inside `0x2F000000..0x2F3FFFFF`
(`docs/debugging/2026-12-12_bt-broker-selfcheck-internal-ram.md`). So under ESP-IDF the radio
interrupt paths run from internal RAM and keep running while the flash is written; only tasks
stop. In our port those paths execute from flash and that check is bypassed, so we cannot do
the same.

### 1.5 Durations

GD25B256E, AC characteristics, -40 to 85 C (sibling part, see the note on sources):

| Operation | Typical | Maximum |
|---|---|---|
| Page program, up to 256 bytes (tPP) | 0.25 ms | 2 ms |
| First byte of a program (tBP1) | 40 us | 90 us |
| 4 KiB sector erase (tSE) | 30 ms | 400 ms |
| 32 KiB block erase (tBE1) | 0.12 s | 1.2 s |
| 64 KiB block erase (tBE2) | 0.15 s | 1.6 s |
| Status register write (tW) | 5 ms | 20 ms |
| Suspend latency (tSUS) | | 20 us |
| Resume to next suspend (tRS) | 100 us minimum | |
| Reset during erase (tRST_E) | | 12 ms |

The 105 C and 125 C tables raise the sector erase maximum to 500 and 800 ms. Endurance is
100,000 program/erase cycles minimum, retention 20 years typical (GD features).

### 1.6 Addressing above 16 MB

- The flash powers up in 3-byte address mode (ADS = 0, ADP = 0 from the factory). The upper
  half is reached in one of three ways: the extended address register (`C5h`, volatile bit
  A24), 4-byte address mode (`B7h`/`E9h`), or dedicated 4-byte opcodes that work in either
  mode: read `13h`, fast read `0Ch`, quad I/O read `ECh`, page program `12h`, sector erase
  `21h`, 64 KiB erase `DCh` (GD 6.1, 6.2, tables 10 and 12).
- ESP-IDF uses the dedicated opcodes for anything at or above `1 << 24`, in user mode with a
  32-bit address phase (IDF `spi_flash_chip_generic.c:121-155,217-227,316-323`; opcodes in
  `components/esp_mspi/include/spi_flash_defs.h:46-51`), and lists GD25Q256 as supported
  (IDF `spi_flash_optional_feature.rst:166-170`). The controller side is one bit,
  `CACHE_USR_ADDR_4BYTE`, set when the address length is 32 (`spimem_flash_ll.h:613-619`).
- The mask ROM's legacy calls (`esp_rom_spiflash_write`, `_erase_sector`, `SPIEraseArea`) are
  24-bit only: `ESP_ROM_SPIFLASH_BYTES_LEN 24` and the program command packs the length into
  the top byte of the address register (IDF
  `components/esp_rom/esp32s31/include/esp32s31/rom/spi_flash.h:67`,
  `spi_flash_hal_iram.c:74-80`). They cannot reach the upper half.
- The cache path (SPIMEM0) reads with a 3-byte address unless reconfigured. ESP-IDF can switch
  it to `ECh` with 32-bit addresses, but marks that experimental for quad flash (IDF
  `spi_flash_optional_feature.rst:185-191`, `bootloader_flash.c:673-719`).
- **Our SPL does none of this.** It maps 16 MB starting at flash `0x100000` (SPL
  `spl.c:69`), so the top 1 MiB of the window (`0x40F00000..0x40FFFFFF`) asks for flash
  `0x1000000..0x10FFFFF` through a controller that, as far as the sources show, sends 3
  address bytes. That megabyte most likely aliases flash `0x000000..0x0FFFFF`. Nothing uses it
  today (the cramfs ends at flash `0xF1B000`). Not verified; see section 7.
- `B7h`, `C5h` and the ADP bit must never be used from Linux. The first two are volatile chip
  state that survives a warm reset: the ROM and SPL would then send 3-byte reads to a chip
  expecting something else, and the board would not boot until power is removed. With the
  extended address bit set, the running XIP kernel would start fetching from the upper half
  at once. ADP is the same hazard made permanent.

## 2. Consequences for Linux, by configuration

Numbers for our kernel (`src/out-radio`): `_xiprom` to `_exiprom` is 4.67 MB of text and read-only
data executing from flash, and that includes the radio libraries (`System.map`, `s31r_payload_*`
symbols sit inside the kernel image). RAM available to Linux is 13964K of 16384K.

### (a) XIP kernel, as today

Flash is read all the time by both harts: kernel text, radio payload text, interrupt handlers,
and cramfs data. While an operation runs:

- Both harts must be executing from internal RAM. PSRAM does not qualify once the caches are
  suspended (1.1).
- All Linux interrupts must be masked on both harts, because every handler is in flash.
- The branch predictor must be off on both harts (1.4, items 1, 2 and 4). This needs M-mode.
- Data must be staged in internal RAM before the caches are suspended. The kernel stack and
  the caller's buffer are in PSRAM.
- No return to XIP until the flash reports idle (status bit WIP clear).

Duration of each stop, from 1.5: about 0.3 ms for a program chunk (64 bytes is the controller's
data buffer, `SPI_FLASH_HAL_MAX_WRITE_BYTES`, IDF `components/esp_hal_mspi/include/hal/spi_flash_hal.h:27`;
the transfer itself is about 70 bytes on one line), 30 ms typical and 400 ms worst case for a
4 KiB erase, plus the time to park the other hart, which is an IPI handled by XIP code and is
not known yet.

Effect on the radio, for those durations:

- Wi-Fi and Bluetooth interrupts are not served. The MAC acknowledges received frames in
  hardware, so the link partner does not see silence, but received frames queue in hardware
  buffers and may overflow, beacons can be missed, and software timers fire late.
- The Bluetooth controller programs each radio event from its interrupt path. A 30 ms stop
  can skip advertising or connection events; a 400 ms stop can exceed a short supervision
  timeout. Whether the library asserts when an event is late is not known. The existing
  record already shows scan results dropping under unrelated CPU load
  (`docs/debugging/2026-12-12_ble-scan-rate-drops-with-load-on-other-cpu.md`).
- ESP-IDF never exposes the libraries to this, because it keeps their interrupt paths running
  (1.4). We would be operating them outside the conditions Espressif tests.

Mitigations available in (a): keep writes rare (credentials and keys change a few times in the
life of the board); erase one 4 KiB sector per stop, never a 64 KiB block; later, slice an
erase with software suspend and resume so no stop exceeds a few milliseconds (stage 6).

### (b) Non-XIP kernel (text in PSRAM), root still a cramfs read from flash

- Kernel text, the radio payload and all interrupt handlers run from PSRAM. Nothing has to be
  parked for their sake, and interrupts can stay enabled. This is ESP-IDF's
  "XIP from PSRAM" case: caches stay on (1.4).
- What remains is the cramfs. With `CONFIG_CRAMFS_MTD` the filesystem takes a direct pointer
  to the mapping at mount (`mtd_point`, LNX `fs/cramfs/inode.c:648-666`) and then reads it with
  plain memory copies (`cramfs_direct_read`, line 262). There is no hook where a flash driver
  could hold readers off. Options: add a reader/writer lock around those copies; or move the
  root to a block-based read path; or load the root image into PSRAM, which is (c).
- Requires: non-XIP boot done properly (device tree node and bootargs, already on the list in
  `CLAUDE.md`), 4.67 MB more RAM for kernel text, which in practice means enabling the full
  32 MB of PSRAM first, and the cramfs lock. Whether a cache read that slips through during an
  erase stalls or returns wrong data depends on the undocumented arbiter (section 7).

### (c) Non-XIP kernel and a root filesystem in RAM

- After boot nothing reads flash through the cache. The flash MMU entries can be invalidated.
  SPIMEM1 is then an ordinary bus, independent of the code that drives it.
- Only here does the standard Linux stack fit without special rules: a `spi-mem` controller
  driver for SPIMEM1 plus the `spi-nor` core, which already knows this chip
  (`gd25q256`, ID `c8 40 19`, 4-byte opcodes fixup, LNX `drivers/mtd/spi-nor/gigadevice.c:62-66`).
- Requires: everything in (b), plus RAM for the root image (the current cramfs is 3.26 MB
  compressed). Not possible in 16 MB with the radio kernel; reasonable with 32 MB.

Summary: (a) costs radio time per write and needs M-mode help but works with today's memory
budget. (b) and (c) remove the radio cost and need the 32 MB PSRAM and non-XIP work first. The
storage layer chosen in section 3 (an MTD device and JFFS2 above it) is the same in all three,
so starting with (a) does not waste work: only the bottom half of the driver changes later.

## 3. The Linux side

### 3.1 Options considered

| Option | Verdict | Reason |
|---|---|---|
| `spi-mem` driver for SPIMEM1 plus `spi-nor` | Right for (c), wrong for (a) | `spi-nor` issues a sequence of separate bus operations per erase (write enable, erase, repeated status reads) and sleeps between them. Each would have to be a stop of both harts, and between them the kernel would run XIP against a busy flash. The core assumes the bus is independent of the running code. This is also what Espressif's unpublished `CONFIG_SPI_ESP_MSPI` must be, and their fragment that uses it disables XIP (`src/esp-buildroot-external/board/espressif/esp32s31/linux-nor-rootfs.fragment`). |
| `CONFIG_MTD_XIP` and `__xipram` | Pattern only | Built for "kernel executes from the flash it writes", but it depends on `!SMP` and on the CFI command sets (LNX `drivers/mtd/chips/Kconfig:234-241`), and only arm and xtensa provide `asm/mtd-xip.h`. Its `.xiptext` section would land in kernel data in PSRAM, which is mapped non-executable (`PAGE_KERNEL`, LNX `arch/riscv/mm/init.c:963-969`) and is unreachable with the caches suspended anyway. |
| `stop_machine()` | No | The stopper loop is kernel text, in flash. The other hart would spin in XIP code with the predictor on. |
| RAM-resident routine in the kernel, in internal SRAM | Possible, not chosen | The radio work already maps SRAM `0x2F000000` executable, the ROM `0x2F800000`, the cache registers and the `0x20400000` megapage that contains both flash controllers, as supervisor identity megapages (LNX `arch/riscv/include/asm/esp32s31_radio_map.h:22-30`, `arch/riscv/mm/init.c:1392-1409`). So S-mode code could run from SRAM. It still cannot switch off the branch predictor (machine CSR), and it would need hand-placed position-independent code and its own stack. |
| Primitive in OpenSBI, custom MTD driver in Linux | **Chosen** | See 3.2. |
| Flash writes delegated to another OS | Not applicable | jcmvbkbc's ESP32-S3 port describes its flash as `mtd-rom` with a `controller` phandle to `esp,esp32-ipc-flash` (JC `arch/xtensa/boot/dts/esp32s3.dtsi:93-102,263-274`): writes are requests to the ESP-IDF firmware on the other core, which applies its normal cache-off procedure. We have no second OS. The driver source itself was not located on that branch. |

### 3.2 Chosen shape

```
JFFS2 on /data
MTD device "persist" (drivers/mtd/devices/esp32s31_flash.c, new, about 300 lines)
   read : memcpy_fromio from the mapped window, under the driver mutex
   write: split into chunks (<= 64 bytes, never across a 256-byte page), one stop each
   erase: one 4 KiB sector per stop; MTD erasesize is 8 KiB (two stops)
   after each chunk or sector: invalidate the data cache for that range (existing ecall)
vendor SBI extension, new function ids (OpenSBI, M-mode, executing from SRAM)
   PARK / PARK_STATUS / RELEASE : hold the other hart in an SRAM loop, predictor off
   FLASH_INFO                   : JEDEC ID and status registers (stage 0)
   FLASH_ERASE4K / FLASH_PROGRAM: range check, suspend caches, SPIMEM1 sequence, wait, resume
```

Why OpenSBI:

- It already executes from internal SRAM (`FW_TEXT_START = 0x2F000000`, SBI `objects.mk:17`),
  so all of its code and data are usable with the caches suspended. No special section, no
  position-independent tricks.
- It is in M-mode: it can clear `MHCR`, and S-mode interrupts cannot preempt it.
- It already has a vendor extension that Linux calls for cache maintenance, with range checks
  on arguments (SBI `esp32s31.c:139-196`; Linux side `drivers/cache/esp32s31_cache.c`), and it
  already knows the hart stall register (`PMU_CPU_STALL_SW_REG 0x207041EC`, code `0x86` stalls,
  `0xFF` releases, SBI `hsm.c:21-43`).
- A range check in M-mode cannot be bypassed by a kernel bug.

Cost: OpenSBI has no fork in this project yet; the Buildroot fragments pin Espressif's commit.
This adds a third fork branch (`esp32s31-zero/v1.6`) to maintain and pin.

Parking protocol on the Linux side (the same structure as GP-L
`drivers/mtd/devices/esp32s31_flash.c:60-113`):

1. `cpus_read_lock()`, `get_cpu()`. If the other hart is offline it is already stalled by
   OpenSBI's HSM code; skip to 4.
2. `smp_call_function_single(peer, park_fn, NULL, false)`. `park_fn` makes the PARK ecall and
   does not return until released.
3. Poll PARK_STATUS with interrupts still enabled on the calling hart. This matters: the peer
   may be waiting for this hart to answer a TLB-flush IPI before it can take ours.
4. `local_irq_save()`, then the operation ecall. Inside OpenSBI, in this order: copy the
   caller's data from PSRAM into an SRAM buffer; clear `MHCR` bits; stall the peer with the
   PMU register and wait for the stalled status; write back the data cache; suspend the three
   caches; run the SPIMEM1 sequence; poll the flash status until WIP is clear; resume caches;
   release the stall; restore `MHCR`.
5. RELEASE ecall, `local_irq_restore()`, `put_cpu()`, `cpus_read_unlock()`, then the cache
   invalidate ecall for the range just changed.

Notes on step 4 taken from the working port (GP-S `services.c:300-509`), each to be confirmed
on our board rather than trusted:

- It parks the peer in SRAM first and only then stalls it, because "stalling the CPUs does not
  stop cache autoload or outstanding SPI0 reads" and a hart stalled in the middle of an
  external-memory access can leave a cache transaction in flight.
- It writes the data cache back before suspending it, stating that the suspend invalidates the
  tags. ESP-IDF does not write back first (`esp_cache_utils.c:23-33` only does so for a
  different cache level). The ROM header comment for `Cache_Suspend_L1_DCache` says the
  operation "will make all ICache tag memory invalid" (IDF
  `components/esp_rom/esp32s31/include/esp32s31/rom/cache.h:1033-1040`), which reads like a
  copy-and-paste slip but supports the cautious reading. The two sources disagree; the
  write-back is harmless, so do it. ESP-IDF also replaces the ROM's `Cache_WriteBack_All`
  with a patched version for this chip
  (`components/esp_rom/patches/esp_rom_cache_writeback_esp32p4_esp32s31.c`), so use the
  routine our OpenSBI already has (`s31_dcache_writeback_all`) rather than a raw ROM address.
- It temporarily clears the auto-suspend and auto-resume enables in `FLASH_SUS_CTRL`.

Differences from that port, deliberate:

- It calls the ROM's `esp_rom_spiflash_write` and `SPIEraseArea`. We drive SPIMEM1 ourselves
  (section 6.2): the ROM calls consult the ROM's own chip descriptor, are limited to 24-bit
  addresses, and include an unlock helper that writes the status register, which on this chip
  is exactly what went wrong in the SPL.
- Its OpenSBI accepts any offset in the 16 MB and its kernel exposes the whole flash as a
  writable MTD master. Ours accepts one fixed window.
- If the other hart is offline it refuses to work. Ours handles one hart.

### 3.3 Evidence that the shape works

GrieferPig's independent port runs an XIP kernel at `0x40400000` with a writable JFFS2
"persist" partition on the same SoC, using an MTD driver over an OpenSBI proxy that parks the
other hart and runs from SRAM (GP-L `drivers/mtd/devices/esp32s31_flash.c`, GP-S
`services.c`, layout in `src/ref/gp-docs/en/hw-reference/flash-layout.md`). Its module is a
16 MB WROOM-type; nothing in it covers a 32 MB flash or this board. We have not run it.

## 4. Filesystem and layout

### 4.1 The 32 MB today

Radio image (`src/out-radio/images/flash_args`, sizes from the files on disk):

| Flash range | Slot | Used | Mapped at |
|---|---|---|---|
| `0x000000..0x002000` | ROM reservation | | not mapped |
| `0x002000..0x100000` | SPL | 38 KB | not mapped |
| `0x100000..0x300000` | U-Boot FIT (OpenSBI, U-Boot, DT) | 265 KB, ends `0x1421C8` | `0x40000000` |
| `0x300000..0x500000` | Linux device tree | 9 KB | `0x40200000` |
| `0x500000..0xC00000` | xipImage | 5.48 MB, ends `0xA3970C` | `0x40400000` |
| `0xC00000..0x1000000` | cramfs root | 3.26 MB, ends `0xF1B000` | `0x40B00000` |
| `0x1000000..0x2000000` | unused | | not reachable through the cache |

The image is built and flashed as a 16 MB flash (`--flash-size 16MB`). Free space inside the
mapped window: `0x150000..0x300000` (1.7 MB), `0x310000..0x500000` (1.9 MB), and the tails of
the kernel and root slots, which will shrink as those grow.

### 4.2 Proposed map

| Flash range | Use | Access from Linux |
|---|---|---|
| `0x100000..0x180000` | U-Boot FIT, 512 KiB slot | never written |
| **`0x180000..0x300000`** | **`persist`, 1.5 MiB, JFFS2** | read through `0x40080000..0x40200000`, written through the ecall |
| `0x300000..0x500000` | device tree (unchanged) | never written |
| `0x500000..0x1000000` | kernel and root (unchanged) | never written |
| `0x1000000..0x2000000` | reserved for a later bulk partition | stage 6 |

Reasons for the lower half first:

- Reads are plain memory copies through the cache, at 25 MB/s, with no stop of anything. In
  the upper half every read would be a SPIMEM1 transaction of at most 64 bytes with both
  harts parked, or would need the experimental 4-byte cache mode.
- Only 3-byte opcodes are needed, the ones the ROM and SPL already use on this chip.
- A read-back through the mapped window is an independent check of what the command
  controller did.
- 1.5 MiB is three orders of magnitude more than credentials and keys need.

The hazard of the lower half is proximity to boot images. It is handled by the range check in
M-mode (section 5.2), not by distance.

Flashing must then go slot by slot (`flash_args`), never the merged `s31_full_flash.bin`,
which covers `0x180000..0x300000` with padding.

### 4.3 Filesystem

| Candidate | Kernel cost | RAM | Mount | Power loss | Wear | Verdict |
|---|---|---|---|---|---|---|
| **JFFS2** | in tree; estimate 100 to 150 KB with zlib deflate, less without compression | 8 bytes per node on flash (`struct jffs2_raw_node_ref`, LNX `fs/jffs2/nodelist.h:82-93`) plus per-inode and per-block records; tens of KB here | scans the partition: 1.5 MiB through the mapped window, well under a second | log-structured, CRC per node; an interrupted write loses that node only; an interrupted erase is redone at mount | spreads erases across blocks | **Chosen** |
| UBIFS on UBI | two subsystems, several hundred KB | larger | UBI attach, then mount | very good | best | Wrong size class: UBIFS needs erase blocks of at least 15 KiB (LNX `drivers/mtd/spi-nor/Kconfig:24-25`), which means 32 or 64 KiB erases, the longest stops, and its fixed overhead eats most of 1.5 MiB |
| littlefs | not in the kernel tree; would need FUSE or an out-of-tree module | small | fast | very good | good | Not available without adding a subsystem |
| FAT or ext2 on `mtdblock` | block layer path plus the filesystem | page cache | fast | poor: `mtdblock` rewrites a whole erase block for each changed sector, so a cut can destroy unrelated data, including metadata | none: hot sectors are rewritten in place | Rejected |
| Raw A/B blob through `/dev/mtd` | none beyond MTD char | none | none | good if two slots with a sequence number and CRC | manual | Fallback, see below |

JFFS2 parameters:

- MTD erase size 8 KiB, done as two 4 KiB sector erases in two separate stops. `mkfs.jffs2`
  raises anything smaller to 8 KiB ("Erase size ... too small. Increasing to 8KiB minimum",
  mtd-utils 2.2.1 `jffsX-utils/mkfs.jffs2.c:1671-1673`) and the working port uses 8 KiB for
  the same reason (GP-L `esp32s31_flash.c:261-262`); a
  full-page data node (68-byte header plus 4096 bytes) does not fit a 4 KiB block. 64 KiB
  blocks, which Espressif's fragment selects (`# CONFIG_MTD_SPI_NOR_USE_4K_SECTORS is not set`),
  would mean one stop of 150 ms typical and 1.6 s maximum.
- 192 blocks. Reserve computed from LNX `fs/jffs2/build.c:311-333`: 2 blocks for deletion plus
  (2% of the size + 100 bytes per block, rounded up) gives 9 blocks, 72 KiB, held back from
  writes. JFFS2 needs at least 5 blocks (`fs/jffs2/fs.c:551-555`).
- No compression at first (fewer moving parts, the data is small and mostly keys).
  `CONFIG_JFFS2_SUMMARY` not needed at this size.
- Kernel slot: 7 MiB, image 5,478,156 bytes, so 1.86 MB free. The JFFS2 cost fits; measure the
  real figure from the `vmlinux` size difference when it is enabled.
- Wear: at 100 KiB written per day the partition turns over every 15 days; 100,000 cycles is
  out of reach. Do not put logs, `/var` or anything written continuously on it.
- JFFS2 starts a garbage-collection thread that erases and writes on its own schedule. Each of
  those is a radio stop. If that proves harmful and cannot be bounded, fall back to the raw
  A/B blob: a tar of the settings in one of two slots, written only by an explicit
  `save` command, loaded into tmpfs at boot. Same MTD driver, no filesystem.

## 5. Risks

### 5.1 What can go wrong, and how bad

| Path | Result | Recoverable |
|---|---|---|
| Erase or program outside `persist` (SPL, FIT, DT, kernel, root) | Board does not boot, or boots and crashes | Yes. The mask ROM's download mode does not depend on flash contents; hold BOOT and reflash with esptool. Factory image is in `out/backup/`. |
| A flash line cached while the flash was busy | Kernel executes or reads wrong bytes: crash or silent corruption of RAM state | Reboot. Flash contents are intact unless the corrupted kernel then wrote something. |
| Return to XIP before WIP clears | Same as above, immediately | Reboot |
| Reset (panic, watchdog, button) during an erase, flash still powered | The chip finishes the erase by itself in up to 400 ms and ignores reads meanwhile. Whether the ROM retries until the flash answers is unknown. The SPL already sends reset `66h`/`99h` (SPL `spl_flash.c:151-160`), and a reset during erase needs 12 ms (tRST_E) before the next command; the SPL's delay loop has not been measured against that. | Expected yes, by a second reset or a power cycle. To be tested (stage 1). |
| Power loss during a program or erase | That sector or node is undefined | Yes: JFFS2 discards a node with a bad CRC and re-erases a block without a clean marker |
| Status register 1 or 2 written with protection bits (SRP0, SRP1) | Status register locked until power cycle, or permanently, depending on the combination (GD 6.1) | Possibly not |
| Security register lock bits LB1 to LB3 set | One-time programmable, permanent (GD 6.1) | No (affects only the security registers) |
| Status register 3 written: ADP set, or the dummy-cycle bits DC0/DC1 changed | ROM and SPL read commands no longer match the chip: no boot | Only if esptool can still talk to the chip well enough to write the register back. Treat as a brick. |
| `B7h` or `C5h` sent | No boot until power cycle; live kernel crashes | Power cycle |
| Chip erase `C7h`/`60h` or the controller's `FLASH_CE` bit | Everything gone | Yes, reflash |
| QE cleared | Boot falls back to DIO at one quarter speed, or the SPL sets it again | Yes |

The block-protect bits BP0 to BP4 and the top/bottom scheme can make a program or erase be
silently ignored. Their current value on this board is unknown, because esptool's status
read-back was unreliable on this chip (`docs/debugging/2026-12-11_slow-boot-flash-dio.md`,
measurement traps). Stage 0 reads them. If `persist` turns out to be protected, the fix is a
one-time status write from esptool or the SPL, reviewed by hand, never from Linux.

### 5.2 Making the driver refuse everything else

Three independent layers:

1. **OpenSBI.** The window (`0x180000`, length `0x180000`) is a compile-time constant. The
   erase ecall requires a 4 KiB aligned offset inside it. The program ecall requires offset
   and length inside it, length between 1 and 64, and no crossing of a 256-byte page. Any
   address at or above `0x1000000` is refused while only 3-byte opcodes are in use. The source
   buffer must lie inside Linux's PSRAM range (as SBI already checks ranges for the cache
   calls). The opcode set is fixed in the source: `9Fh`, `05h`, `35h`, `15h`, `06h`, `04h`,
   `20h`, `02h`. There is no generic "send this command" ecall. No code path writes a status
   register.
2. **Linux MTD.** The device's size is the partition and nothing else; the flash offset is
   added in one place. No whole-flash master device (`CONFIG_MTD_PARTITIONED_MASTER` stays
   off). The boot slots are not registered as writable anything.
3. **Verification.** After each erase the driver checks the sector reads `0xFF` through the
   window; after each program it compares. A mismatch returns `-EIO`, logs the offset, and
   latches the device read-only until reboot.

Failure policy inside the primitive: if WIP is still set after 1 s for an erase or 100 ms for
a program (2.5 times and 50 times the datasheet maxima), keep waiting up to 5 s, then reset
the system through OpenSBI. Returning to a kernel whose text is unreadable is worse than a
reboot.

### 5.3 Testing safely

- Order: no-write stage first; then one scratch sector in the middle of the future partition,
  512 KiB away from anything in use; then the partition.
- Before the first write stage: a fresh esptool read of the full 32 MB, kept beside the
  factory backup, so any stray write can be found by comparing a later dump.
- After every write stage: dump the flash with esptool and compare everything outside
  `persist` byte for byte with the pre-test dump. This catches wrong-address writes that the
  driver's own read-back cannot.
- Patterns: all zero, `0x55`/`0xAA`, address-in-data, pseudo-random with a logged seed;
  lengths 1, 63, 64; offsets at the first and last bytes of a page and of the partition;
  deliberate violations (page crossing, offset one sector below and above the window, upper
  half) must all be refused by OpenSBI, tested with a debug-only kernel hook on a `debug-*`
  branch.
- Power-cut tolerance: a script writes numbered files with checksums in a loop and the supply
  is cut at random moments (USB unplugged, or a hub with switchable port power if one is
  available); after each boot the filesystem must mount and every file that was reported
  written before the last `sync` must verify. At least 50 cuts. A reset from esptool is not a
  substitute: the flash keeps its power and completes the operation.
- Reset-during-erase test: a debug hook that starts an erase of a scratch sector and
  immediately asks OpenSBI for a system reset. Observe whether the board boots unaided.

### 5.4 Recovery

- esptool through the ROM always works: with Linux running, its default reset enters download
  mode; with a dead image, hold BOOT while plugging in. Reflash slot by slot from
  `flash_args`; restore the full factory image from `out/backup/` if needed.
- A damaged `persist` is repaired by erasing that range with esptool; the next boot finds an
  empty JFFS2 and the image falls back to its built-in defaults (stage 5 must keep those).

## 6. Staged plan

Effort is working days for someone who already knows this tree, without the unknowns of
section 7 going badly. Risk is the chance of losing more than a day to something unforeseen.

| Stage | Content | Effort | Risk |
|---|---|---|---|
| 0 | OpenSBI fork, park protocol, read-only `FLASH_INFO`, `/proc/s31flash` | 2 | Medium: first use of cache suspend and hart stall under Linux |
| 1 | Erase and program one scratch sector, verify, timing | 1 to 2 | Medium |
| 2 | MTD driver for `persist`, raw erase and `dd` tests | 1 to 2 | Low |
| 3 | JFFS2, mount at boot, soak with radio | 2 | Medium: radio tolerance |
| 4 | Power-cut and reset tests | 1 to 2 | Low |
| 5 | Move credentials, host key and authorized keys onto `/data` | 1 | Low |
| 6 | Optional: suspend-sliced erase; upper 16 MB | 3 or more | High |

About 8 to 11 days to the end of stage 5.

### Stage 0 (first milestone): identify the chip from Linux, no write command in the code

Deliverable: `cat /proc/s31flash` prints the JEDEC ID, status registers 1 to 3, a dump of the
SPIMEM1 registers as found (`CTRL`, `CLOCK`, `USER`, `USER1`, `USER2`, `MISC`,
`FLASH_WAITI_CTRL`, `FLASH_SUS_CTRL`, `SUS_STATUS`), SPIMEM0 `CACHE_FCTRL`, and three times in
CPU cycles: request to peer parked, caches suspended to resumed, whole call.

Pieces:

1. Fork Espressif's OpenSBI at `0a3ea693`, branch `esp32s31-zero/v1.6`; add function ids to the
   vendor extension for PARK, PARK_STATUS, RELEASE and FLASH_INFO.
2. Kernel: `drivers/mtd/devices/esp32s31_flash.c` with only the park protocol and the proc
   file, behind its own Kconfig symbol.
3. Pin the new OpenSBI commit in `configs/radio-xip-usb-console.fragment`.

Register sequence for one single-line command on SPIMEM1 (base `0x20501000`), taken from
ESP-IDF's self-contained helper `bootloader_flash_execute_command_common` (IDF
`components/bootloader_support/bootloader_flash/src/bootloader_flash.c:823-874`) and the
low-level functions it calls (IDF `spimem_flash_ll.h`, line numbers in brackets). Our SPL's
`s31_flash_cmd_out` is the same thing reduced to a command and one data byte (SPL
`spl_flash.c:177-193`).

| Step | Register (offset) | Value |
|---|---|---|
| save | `CTRL` (0x08), `USER` (0x18), `USER1` (0x1c), `USER2` (0x20) | read and keep [823-836] |
| 1 | `CTRL` | `BIT(21)`: all read-mode bits clear, WP pin held high [837-841, 771-775]. Needed because the ROM's QIO setup may have left quad bits set, which would make the data phase use four lines. |
| 2 | `USER2` | `(7 << 28) \| opcode` [588-594] |
| 3 | `USER` | `BIT(31)` command phase; add `BIT(28)` for data in, `BIT(27)` for data out, `BIT(30)` for an address [482-490, 560-579, 613-619] |
| 4 | `USER1` | address bits minus 1 in bits 31:26 when an address is sent; dummy off [613-619, 676-683] |
| 5 | `CACHE_FCTRL` (0x3c) bit 1 | 0 for a 24-bit address, 1 for 32-bit [616] |
| 6 | `ADDR` (0x04) | the address, right-aligned [651-655] |
| 7 | `MISO_DLEN` (0x28) or `MOSI_DLEN` (0x24) | data bits minus 1 [560-579] |
| 8 | `W0..W15` (0x58..0x94) | data out, first byte in bits 7:0 of `W0` [419-432] |
| 9 | `CMD` (0x00) | `BIT(18)` for a plain command; ESP-IDF uses `BIT(18) \| BIT(17)` for program and erase [457-462] |
| 10 | `CMD` | poll until it reads 0 [68-72] |
| 11 | `W0..` | data in, first byte in bits 7:0 of `W0` [393-410] |
| restore | the four saved registers | [865] |

Stage 0 uses it four times:

| Command | Opcode | `USER` | Data length register | Expected |
|---|---|---|---|---|
| Read ID | `9Fh` | `BIT(31) \| BIT(28)` | `MISO_DLEN = 23` | `W0 & 0xFFFFFF == 0x1940C8` |
| Read status 1 | `05h` | same | `MISO_DLEN = 7` | WIP (bit 0) and WEL (bit 1) clear; BP bits recorded |
| Read status 2 | `35h` | same | `MISO_DLEN = 7` | QE (bit 1) set; SUS1 (bit 7), SUS2 (bit 2), ADS (bit 0) clear |
| Read status 3 | `15h` | same | `MISO_DLEN = 7` | ADP (bit 4) clear; DC and DRV bits recorded |

Bit positions from GD tables 5 to 7; opcodes from GD 7.3 and IDF `spi_flash_defs.h`.

Order inside the ecall: as step 4 of section 3.2, with the four reads in place of the write
sequence. Every wait loop has a cycle-count limit, and on any timeout the caches are resumed
and the stall released before returning an error.

Tests and pass criteria:

- 1000 calls in a row return identical values, the ID as expected.
- During those calls: a loop reading and checksumming every file of the root filesystem
  reports the same sums as before; `ping` to the board loses no more packets than a baseline
  run; a BLE scan keeps reporting; no oops or radio assertion in `dmesg`.
- The same with CPU 1 offline.
- The timing lines give the parking latency and the cost of suspend and resume; record them
  in `docs/logs/`.
- Reading `0x40F02000` from the proc handler shows whether the top megabyte of the window
  aliases the SPL at flash `0x2000` (section 1.6). Read-only.

Why this is the right first step: it contains every mechanism whose failure would be
confusing (IPI to a parked hart, predictor off, stall, cache suspend and resume, SPIMEM1
shared with a live XIP system) and no mechanism that can damage the flash. If it is not
solid, nothing else should be attempted.

### Stage 1: one scratch sector

Scratch sector: flash `0x240000` (window address `0x40140000`), in the middle of the future
partition. The OpenSBI window is this one sector for this stage.

Before starting: the full esptool dump of section 5.3, and confirm from stage 0 that the BP
bits do not cover the sector.

Erase 4 KiB (all through the sequence above):

1. `06h` write enable: `USER = BIT(31)`, no data.
2. `05h`: require WEL set, WIP clear. If WEL is not set, stop: the chip refused.
3. `20h` with a 24-bit address: `USER = BIT(31) | BIT(30)`, `USER1 = 23 << 26`,
   `CACHE_FCTRL` bit 1 clear, `ADDR = offset`. `CMD = BIT(18) | BIT(17)`. Wait for `CMD == 0`
   with a 1 s limit.
4. Poll `05h` until WIP is clear. Record how long `CMD` took to clear and how long WIP took:
   this answers whether the controller's automatic wait (`WAITI_EN`, reset value 1) holds the
   command bit until the flash is idle.
5. Resume caches and return; Linux invalidates the range and checks 4096 bytes of `0xFF`.

Program up to 64 bytes: `06h`, check WEL, then `02h` with a 24-bit address and data out:
`USER = BIT(31) | BIT(30) | BIT(27)`, `MOSI_DLEN = 8 * n - 1`, data in `W0..`,
`CMD = BIT(18) | BIT(17)`; then poll `05h` as above.

The ESP-IDF runtime driver instead uses the controller's built-in command bits for the
3-byte cases: `CTRL = 0`, address in `ADDR`, `CMD = BIT(24)` for sector erase; for a page
program `ADDR = address | (length << 24)`, data in `W0..`, `CMD = BIT(25)`; `CMD = BIT(30)`
for write enable (IDF `spimem_flash_ll.h:90-95,355-362,442-448`,
`spi_flash_hal_iram.c:41-55,74-81`). It reserves the user-mode form shown above for 4-byte
addresses (`spi_flash_chip_generic.c:121-143`). Either should work; the user-mode form is one
code path for everything and is the one our SPL has already exercised on this board for a
command with data. If stage 1 shows trouble with `BIT(17)`, try `CMD = BIT(18)` alone (as the
SPL does), then the built-in bits.

Tests: erase, verify, program each pattern of section 5.3, verify, repeat 100 cycles; measure
the stop per erase and per program; run the radio checks of stage 0 during the cycles and
record ping loss and BLE report rate against baseline; the refused-request tests; the
reset-during-erase test; finally the esptool dump comparison outside the sector.

### Stage 2: MTD

Prepared on 2026-12-14 together with stage 3, with these changes to what follows: the
region is the top 4 MiB (`0x1C00000..0x1FFFFFF`), the MTD erase size is 4 KiB and not
8 KiB, the device takes its range from OpenSBI and has no device tree node, and
`flash_eraseall` and `flashcp` of busybox are enabled. Record:
`docs/storage/2026-12-14_flash-write-stage2-prep.md`.

Widen the OpenSBI window to `0x180000..0x300000`. Complete the driver: `_read` (memory copy
under the mutex), `_write` (chunking), `_erase` (per 4 KiB sector, `cond_resched()` between
stops), `MTD_NORFLASH`, erase size 8 KiB, write size 1. Device tree node with the window
address and a single partition. The character device `/dev/mtdN` comes with the MTD core;
`mtdblock` stays off. The image has no erase tool today: BusyBox's `flash_eraseall` and
`flashcp` applets are disabled in the radio build (`CONFIG_FLASH_ERASEALL`, `CONFIG_FLASHCP`
in its BusyBox config), so enable them or add `flash_erase` from mtd-utils.

Tests: erase the whole device, then `dd` of random data in and out with checksums, at
several offsets and sizes; all stage 1 radio checks during a
continuous write loop, to find the worst sustained effect; esptool dump comparison.

### Stage 3: JFFS2

`CONFIG_JFFS2_FS=y`, compression off. Erase the partition once. Mount on `/data` from an init
script, `noatime`. Record the kernel size change and the free memory change.

Tests: create, rewrite, delete and rename files; fill the partition and delete again to force
garbage collection; reboot and compare checksums; mount time from `dmesg`; 30 minutes of the
Wi-Fi soak (`docs/radio/soak-wifi-2026-12-12.md`) and a BLE scan while a script rewrites a
1 KiB file once a second, then with the script stopped, and compare.

Decision point: if the radio results are not acceptable, either restrict writes to explicit
moments (the A/B blob of 4.3), or go to stage 6, or bring forward the non-XIP kernel.

### Stage 4: power and reset

The tests of 5.3. Write up as `docs/debugging/` or `docs/storage/` records with raw output.

### Stage 5: use it

- `/data/etc/s31wifi.conf`, `/data/etc/dropbear_host_key`, `/data/root/.ssh/authorized_keys`.
  The image keeps reading its built-in copies when `/data` has none, so a wiped partition
  still gives a reachable board.
- First boot with an empty partition generates the host key on the board and stores it,
  instead of baking one into the image (`board/radio/post-build.sh` does that today).
- `scripts/wifi-creds.py` and the build stop putting credentials into the cramfs once the
  board can hold them.

Tests: change the Wi-Fi network from the shell, reboot, it joins; SSH host key unchanged
across a reflash of kernel and root by slot; wiped `persist` falls back to defaults.

### Stage 6 (optional)

- **Bounded stops.** Inside the primitive: start the erase, wait a slice (for example 2 ms),
  send `75h`, wait tSUS, confirm SUS1 set and WIP clear, resume caches and return "in
  progress"; Linux runs for a while; the next call suspends caches, sends `7Ah`, and repeats
  until WIP stays clear. The sector under erase is never read by the kernel (it is inside
  `persist`, and the driver holds its mutex). Requires the part number confirmed, a check
  that the erase always completes, and the SPL sending `7Ah` before anything else, as
  ESP-IDF's bootloader does (IDF `bootloader_flash_priv.h:32`), so that a reset while
  suspended cannot leave the chip in that state.
- **Upper 16 MB.** Add `21h`, `12h` and `13h` with 32-bit addresses (`USER1 = 31 << 26`,
  `CACHE_FCTRL` bit 1 set for the transaction and cleared after). First test on a sector
  whose 24-bit alias is harmless: `0x1FFF000`, whose alias `0xFFF000` is in the unused tail of
  the root slot; then confirm by esptool dump that the alias did not change. Reads either
  through SPIMEM1 in 64-byte pieces or by switching the cache path to `ECh`, which ESP-IDF
  calls experimental.

## 7. Not determined from the documents; to be measured on the board

1. The exact flash part number (package marking) and therefore whether section 1.5's timings
   and the suspend behaviour apply as quoted.
2. The current values of status registers 1 to 3: block protection, SRP, ADP, dummy and drive
   bits. esptool's read-back was inconsistent on this chip.
3. The state of SPIMEM1 while Linux runs: `CTRL` read-mode bits, the `CLOCK` divider (and so
   the transfer time per command), `FLASH_SUS_CTRL`, `FLASH_WAITI_CTRL`. Stage 0 dumps them.
4. Whether `CMD` bit 17 with `WAITI_EN` makes the controller wait for the flash by itself,
   and whether a cache read arriving during a SPIMEM1 operation is delayed by the arbiter or
   served with wrong data. The TRM has no chapter on these controllers.
5. Whether suspending the data cache discards dirty PSRAM lines (ESP-IDF's practice and the
   other port's comment disagree, section 3.2).
6. Whether the mask ROM's cache suspend and resume calls behave from OpenSBI under a running
   Linux as they do under ESP-IDF, including with cache autoload or preload if any is enabled.
7. The time to park the other hart, and the total stop per program chunk and per erase.
8. What the Wi-Fi and Bluetooth libraries do when their interrupts are held off for 0.3 ms,
   30 ms and 400 ms: lost frames only, disconnects, or assertions. This decides whether
   configuration (a) is acceptable for anything beyond rare writes.
9. Whether the top megabyte of the mapped window aliases the bottom of the flash (section 1.6).
10. What the ROM does when reset arrives during an erase, and whether the SPL's delay after
    `66h`/`99h` covers the 12 ms the flash needs in that case.
11. The real kernel size and RAM cost of JFFS2 in this configuration, and its mount time.
12. Whether the erased state of `0x180000..0x300000` is intact today (the merged image may
    have written padding there).
13. Whether a USB hub with switchable port power is available for automated power-cut tests.
14. Whether Espressif will publish `SPI_ESP_MSPI`. As of 2026-12-12 the head of
    `espressif/linux` `integration/v6.18-esp32s31` is still `122cae9` and a code search of the
    organisation finds the symbol only in the Buildroot fragment. If it appears, it is the
    driver for configuration (c), not a replacement for this design under XIP.
