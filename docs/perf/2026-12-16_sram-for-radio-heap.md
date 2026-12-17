# Internal SRAM for the radio heap (2026-12-16)

Board: Waveshare ESP32-S31-Zero N32R32 (ESP32-S31 rev v0.0). Image before this work: variant
C of `docs/perf/2026-12-15_isa-extensions.md` (`src/out-radio-32m-isa`, restore set
`src/known-good-32m-isa-1/`), boot chain unchanged since the storage work (SPL
`src/known-good-bootchain/spl_app.flash32.bin`, boot FIT
`src/flash-write/stage2/u-boot.stage2.itb`: OpenSBI `5864772a`, U-Boot `be761e90`).

## The question

2026-12-15, late evening. "PREPARE (do not flash the boot chain) a larger internal-SRAM heap
for the in-kernel radio libraries." The 512 KB of HP SRAM (`0x2f000000..0x2f07ffff`) were
split: OpenSBI `0x2f000000..0x2f02ffff` (192 KB reserved), DMA pool `0x2f030000` 64 KiB,
radio code `0x2f040000` 64 KiB (62,896 bytes used), radio heap `0x2f050000..0x2f06ffff`
128 KiB, and `0x2f070000..0x2f07ffff` left to the ROM and the boot loaders. The heap was
tight: 48,040 refused allocations in the 3 h soak of 2026-12-14 (`internal SRAM exhausted`)
and 76 dropped transmit frames. Tasks: measure OpenSBI's real use of its 192 KB and what
trimming saves; find out whether `0x2f070000..0x2f07ffff` is free once Linux runs; measure
how the heap is used (peak, refusals by size and caller) and whether more heap helps
(do refused allocations just fall back to PSRAM, and does that cost anything); propose a
map with numbers and the minimal changes; build it in `src/out-radio-32m-sram`, boot it in
the emulator; flash only device tree, kernel or root filesystem, and only if safe with the
current boot chain.

## The answer

1. **`0x2f070000..0x2f07c600` (49.5 KiB) is free once Linux runs**, without a boot chain
   change. The rev 0 ROM keeps its download mode buffers (`g_shared_buffers`,
   `0x2f068d00..0x2f07a600`) and the boot stack of CPU 0 (`0x2f07a600..0x2f07c600`) there,
   used only between reset and the second stage loader (and U-Boot leaves stale data
   there). Not free: `0x2f07c600..0x2f07e600`, the ROM boot stack of CPU 1, which the ROM
   runs on each time OpenSBI starts that hart, and `0x2f07e600..0x2f080000`, the ROM's data
   and bss, used by ROM functions at run time (the only words of the upper 64 KiB that
   changed under three minutes of load are there). **The radio heap is now
   `0x2f050000..0x2f07c600`, 177.5 KiB instead of 128, on the board since 2026-12-16**
   (kernel slot only).
2. **With 177.5 KiB the heap refused nothing**: 0 misses in four runs of 3 minutes (three
   with a BLE scan running; 1,150 transfers) where the 128 KiB heap refused 1,190 to 5,599
   allocations per run. Peak in use 142,048 to 144,480 bytes, so about 37 KiB stay free.
   Of the peak, requests that insist on internal memory account for up to 116,304 bytes,
   ordinary ones for up to 73,280 (not at the same moment).
3. **Refused allocations do not fall back to PSRAM**: only ordinary requests do (through
   `kmalloc`); a refused one is an internal request (1,702 bytes, a Wi-Fi frame buffer, in
   the soak record) and the caller gets NULL. **Sending ordinary requests to PSRAM costs
   throughput**: with every ordinary request in `kmalloc` memory ("cfg sramres 181760") the
   same load moved 15 to 19 % fewer transfers (see "Radio heap under load"). So the pool
   should keep taking ordinary requests, and it needs the room.
4. **OpenSBI uses about 60 KB of its 192 KB; the PMP rounding wastes the rest.** Code and
   read-only data are 110 KB in a 128 KiB region; data, bss, two 8 KiB hart areas (4 KiB
   stack each, 1,164 bytes the deepest seen, scratch 248 of 4,096 bytes) and a 28 KiB heap
   (25,984 bytes used, 12 KiB of them the device tree copy and 8 KiB a PMU event map of
   256 entries nothing fills) end at `0x2f02f000`, in a 64 KiB RW region. Without the FDT
   PMU table (8 KiB of bss), with a 16-entry PMU event map and a 24 KiB heap the firmware
   ends at `0x2f02c000` and OpenSBI gives `0x2f02c000..0x2f030000` (16 KiB) to S-mode as
   heap block B. Built, booted in the emulator (heap 18,304 of 24,576 bytes used, block B
   taken by the kernel), **not flashed: boot chain, the owner's decision.** The code
   region stays 128 KiB: `-Os` and four fewer SBI extensions give 86 KB, not the 64 KB a
   smaller region needs.

## SRAM map

| Range | Size | Before | Kernel step (on the board) | Boot chain step (prepared) |
|---|---|---|---|---|
| `0x2f000000..0x2f020000` | 128 KiB | OpenSBI code and rodata, 110 KB, M-mode only | same | same, 107 KB |
| `0x2f020000..0x2f02c000` | 48 KiB | OpenSBI data, bss, hart areas, heap | same | same, firmware ends at `0x2f02c000` |
| `0x2f02c000..0x2f030000` | 16 KiB | OpenSBI heap and 4 KiB unused, M-mode only | same | **radio heap block B**, S-mode |
| `0x2f030000..0x2f040000` | 64 KiB | DMA pool | same | same |
| `0x2f040000..0x2f050000` | 64 KiB | radio code (62,896 bytes) | same | same |
| `0x2f050000..0x2f070000` | 128 KiB | radio heap | **radio heap block A** | block A |
| `0x2f070000..0x2f07c600` | 49.5 KiB | unused at run time (stage 1a `phy` scratch) | **block A** | block A |
| `0x2f07c600..0x2f07e600` | 8 KiB | ROM boot stack of CPU 1 | same | same |
| `0x2f07e600..0x2f080000` | 6.5 KiB | ROM data and bss | same | same |
| radio heap | | **131,072 bytes** | **181,760 (+50,688)** | **198,144 (+67,072)** |

## What changed

All on local branches of the clones under `src/`, not pushed. Fragment
`configs/radio-32m-sram.fragment` (on top of `radio-32m-nonxip` and `radio-32m-isa`) pins
them; output `src/out-radio-32m-sram`:

```
S31_FRAGMENT="configs/radio-32m-nonxip.fragment configs/radio-32m-isa.fragment configs/radio-32m-sram.fragment" \
BR_OUT=out-radio-32m-sram scripts/build-radio-32m.sh
```

- **Kernel**, `src/linux` branch `esp32s31-zero/sram-heap` (`c571cf7ef`, on
  `esp32s31-zero/isa-ext` `ef154f845`; worktree `src/linux-sram`),
  `drivers/platform/espressif/esp32s31-radio-osal.c`:
  - block A `0x2f050000..0x2f07c600`;
  - block B: vendor SBI function `0x20` asked once at radio init; an answer in
    `0x2f010000..0x2f030000`, 4 KiB aligned, adds `[answer, 0x2f030000)` to the pool. The
    OpenSBI on the board answers "not supported" (-2) and the pool is block A only
    (`mem: OpenSBI does not tell where its region ends (-2): pool is block A only`);
  - each block of the pool records whether the request insisted on internal memory and
    the library's call site (`__builtin_return_address(0)`; the payload's wrappers are
    tail calls, checked in its disassembly); bytes held by each kind and their peaks; a
    table of the call sites the pool could not serve. `echo mem > /proc/s31radio` prints
    it, `mem reset` clears peaks and table;
  - `cfg sramres N`: ordinary requests leave N bytes of the pool to internal ones (they go
    to `kmalloc` instead). Default 0, the behaviour of before. For measurements;
  - the stage 1a `phy` command no longer uses `0x2f070000..0x2f07a000`: stack and
    calibration data are `kmalloc` memory, `sram` is refused.
  - `esp32s31.dtsi`: comment only (the device tree binary is identical).
- **OpenSBI**, `src/opensbi` branch `esp32s31-zero/sram-heap` (`4b89a261`, on `5864772a`;
  worktree `src/opensbi-sram`):
  - `platform/generic/Kconfig`: `FDT_PMU` implied instead of selected;
    `esp32s31_defconfig`: `FDT_PMU` off (the 8 KiB `fdt_pmu_evt_select` in bss goes);
  - `CONFIG_SBI_PMU_HW_EVENT_MAX` (new, default 256) sizes the PMU hardware event map
    that `sbi_pmu_init()` allocates from the heap; 16 here (8,192 bytes become 512);
  - `esp32s31.c`: at cold boot, a root domain region (`SHARED_SURW_MRW`) for the largest
    naturally aligned block that ends at `0x2f030000` and starts at or above the firmware
    end; vendor SBI function `0x20` returns its start (`SBI_ENOTSUPP` when there is none).
    Regions are sorted smallest first, so this 16 KiB entry wins over the 64 KiB M-mode
    RW region in PMP.
- **U-Boot**, `src/u-boot` branch `esp32s31-zero/sram-heap` (`45fb2720`, on `be761e90`;
  worktree `src/u-boot-sram`): `opensbi-config` `heap-size` `0x7000` to `0x6000` in
  `arch/riscv/dts/esp32s31.dts`. That device tree travels in the boot FIT with OpenSBI.

Images of `src/out-radio-32m-sram` (`images/MANIFEST.txt`): device tree identical to the
board's; kernel FIT new (written); root filesystem differs in build times only (not
written); `u-boot.itb` and `spl_app.bin` new (not written; the SPL differs because its own
copy of the U-Boot device tree changed, it does not need to be written for this step).

## Procedure

In this order; what each step isolates:

1. **ROM ELF** (`~/.espressif/tools/esp-rom-elfs/20260528/esp32s31_rev0_rom.elf`, the rev 0
   ROM this chip runs): section headers for what the ROM keeps in SRAM. Static, not
   dependent on our boot chain.
2. **ROM disassembly**, references to `0x2f069xxx..0x2f07axxx` (`lui` of the upper bits):
   which ROM functions touch the download buffers and the stack sentry. Isolates "used at
   run time" from "used during boot".
3. **ESP-IDF master** (`~/esp/s31-master`): `bootloader.memory.ld.in`, `soc.h`,
   `memory_layout.c`. Gives IDF's view (different numbers, see traps).
4. **Board, read only, old kernel**: `0x2f070000..0x2f080000` read word by word through
   `echo "r <addr> 64" > /proc/s31radio` (`tools/sram/sramdump.sh`, 4 KiB per round so that
   the 64 KiB kernel log does not wrap), once at rest (A), then three minutes of traffic
   with a BLE scan, then again (B). A word that changes is in use at run time. The OpenSBI
   region was not read this way: its PMP region is M-mode only and an S-mode load there
   faults in the kernel.
5. **Emulator, OpenSBI stacks and heap**: `esp-emu` with `--gdb --gdb-halt`; at the reset
   vector gdb writes the pattern `a5 5a c3 3c` over `0x2f024000..0x2f030000`, the boot runs
   to the shell plus 30 s, gdb interrupts, dumps `0x2f020000..0x2f030000`, and
   `parse_sbi.py` finds the lowest overwritten word of each stack and walks
   `global_hpctrl`'s used and free lists. Isolates OpenSBI's use from its reservation.
   `tools/sram/sbi-paint.py --work DIR --out <output>` does all of it (through
   `scripts/emu-boot.py`, which got `--emu-arg` and `--hold` for this) and
   `tools/sram/sbi-ram.py` reads the dump.
6. **OpenSBI static stack depth** along direct calls (`tools/sram/stackdepth.py` over the
   disassembly of `fw_dynamic.elf` and of the ROM), for the paths the emulator does not run
   (flash erase and program).
7. **OpenSBI size by configuration**, out-of-tree builds with the Buildroot toolchain.
8. **Board load runs, old kernel**: `tools/sram/heapload.sh` (downloads of 2 MB and uploads of 531 kB
   back to back from `scripts/soak-server.py` on the workstation, a passive BLE scan
   running all the time when asked, heap counters every 5 s, stop above 90 C), 180 s per
   run, four with BLE and one without.
9. **Kernel with block A** flashed to `0x500000`; the same runs between `mem reset` and
   `mem` (`tools/sram/memload.sh`), four times; then three with `cfg sramres 181760` (every ordinary
   request to `kmalloc`) to price the PSRAM fallback.
10. **Emulator boot of the whole new image** (new SPL, boot FIT, kernel): boots to the
    shell, kernel adds block B, OpenSBI heap painted as in 5.

The board-side scripts (`sramdump.sh`, `heapload.sh`, `memload.sh`) are copied to the
board's `/tmp` and run over SSH. The raw outputs stayed in a scratch directory; the
numbers below are copied from them.

## Evidence

### ROM: what it keeps in SRAM (rev 0 ROM ELF)

```
.bss_shared_bufs 2f068d00 011900      g_shared_buffers, download modes
.stack_pro       2f07a600 002000      boot stack CPU 0 (_stack_sentry 2f07a600, __stack 2f07c600)
.stack_app       2f07c600 002000      boot stack CPU 1 (_stack_sentry_app 2f07c600, __stack_app 2f07e600)
.data_ets        2f07e600 000004
.bss_ets         2f07e604 000a10      uart_rx_buff 0x800, l_taskCB 0x200, ...
.bss_spi_slave   2f07f014 00001c
.bss_hal         2f07f030 000040
.bss_riscv       2f07f070 000100
.data_usb_dwcotg 2f07f170 000084
.bss_usb_dwcotg  2f07f1f4 000270
.data_uart       2f07f464 000004
.bss_uart        2f07f468 000040
.data_coexist_rom 2f07f4a8 000004
.data_net80211_rom 2f07f4ac 000008
.data_pp_rom     2f07f4b4 000364
.bss_pp_rom      2f07f818 00012c
.data_phyrom     2f07f944 000034
.data_spi_flash  2f07f978 000054
.bss_spi_flash   2f07f9cc 000018
.bss_heap        2f07f9e4 00000c
.data_cache      2f07f9f0 000008
.bss_cache       2f07f9f8 000020
.bss_ets_printf  2f07fa18 000014
.bss_ets_delay   2f07fa2c 000004      s_ticks_per_us
.bss_newlib      2f07fa30 00000c
.bss_key_mgr     2f07fa3c 000004
.bss_rma         2f07fa40 0001f4
.data_ets_bootloader_offset 2f07fc34 000004
(.data/.bss.interface.* 2f07fc3c..2f080000: ROM interface pointers, rom_pp, rom_net80211, ...)
```

The ROM code that addresses `0x2f069000..0x2f07afff`: `ets_uart_download`,
`usb_download_init`, `main`, `ets_run_flash_bootloader` (the stack sentry `0x2f07a600` as a
load limit), `spi_slave_rom_init`, `spi_slave_download`, `UartConnCheck`. All boot or
download mode. The TRM (pre-release v0.2, section 5.3.2.2) says nothing about ROM use of
HP SRAM.

### Board, upper 64 KiB, at rest (A) and after 3 min of traffic with a BLE scan (B), old kernel

Per 256 bytes, A: `0x2f070000..0x2f0777ff` nonzero (stale U-Boot), `0x2f0777a0..0x2f07d2ff`
zero, `0x2f07d300..0x2f07e5ff` nonzero (stale data; the CPU 1 ROM stack is the top of it),
`0x2f07e600..` ROM data. Words that differ between A and B (all 16,384 read):

```
2f07f824 2f061350 -> 2f060ec0    2f07f828 00020200 -> 00000200
2f07f844 0000d54f -> 0000e260    2f07f848 00000142 -> 00000170
2f07f898 00060302 -> 000c0302    2f07f8b4 000a6b95 -> 000b7fb5
2f07f8c4 0b920000 -> 0fb40000    2f07f8d0 000d0703 -> 00040703
2f07f8ec 00000ccd -> 00000cfa    2f07fd30 000062d4 -> 000068eb
2f07fe04 00000002 -> 00000001    2f07fe08 00000b92 -> 00000fb4
2f07fe0c 00000b8d -> 00000fb4
```

All 13 in `.bss_pp_rom` and the `rom_pp` interface bss: the Wi-Fi library's ROM part. None
below `0x2f07e600`.

### OpenSBI, emulator, paint at reset, dump after boot plus 30 s

Board's OpenSBI (`5864772a`, `out-radio-32m-isa`), firmware end `0x2f024000`, hart areas
8 KiB (stack 4 KiB under 4 KiB of scratch), heap `0x2f028000` 28 KiB:

```
hart index 1 stack 2f024000..2f025000: lowest written word 2f024e58, depth 424 of 4096 bytes
hart index 0 stack 2f026000..2f027000: lowest written word 2f026b74, depth 1164 of 4096 bytes
hart index 0 scratch 2f027000..2f028000: highest written word 2f0270f4, 248 of 4096 bytes
heap base 2f028000 size 28672, housekeeping 2f028000 1024 bytes (64 nodes)
free_space: 1 nodes, 2688 bytes
used_space: 16 nodes, 24960 bytes
   2f028400    448     2f028800  12288 (device tree copy, S31_FIXUP_FDT_SIZE)
   2f0285c0     64     2f02b800    128
   2f028600    512     2f02b880    320
   2f02b9c0   8192 (PMU hw_event_map, 256 x 32)
   2f02d9c0    384     2f02db40    832     2f02de80 64   2f02dec0 64
   2f02df00    320     2f02e040    384     2f02e1c0 832  2f02e500 64  2f02e540 64
highest used heap byte: 2f02e580 (25984 bytes above heap base, 2688 below heap end)
0x2f02f000..0x2f030000 words still painted: 1024 of 1024
```

(Writes at `0x2f025e58..0x2f026000` are the temporary stack `fw_base.S` uses before the hart
index is known: `_fw_end` plus one hart area.)

New OpenSBI (`4b89a261`, heap 24 KiB, `out-radio-32m-sram`), firmware end `0x2f022000`, heap
`0x2f026000`:

```
hart index 0 stack 2f024000..2f025000: lowest written word 2f024b74, depth 1164 of 4096 bytes
hart index 0 scratch 2f025000..2f026000: highest written word 2f0250f4, 248 of 4096 bytes
heap base 2f026000 size 24576, housekeeping 2f026000 1024 bytes (64 nodes)
free_space: 1 nodes, 6272 bytes
used_space: 16 nodes, 17280 bytes (the 8192 is now 512; the rest as before)
highest used heap byte: 2f02a780 (18304 bytes above heap base, 6272 below heap end)
```

Hart index 1 (second run, `tools/sram/sbi-paint.py`, painted from `_fw_end`):
`hart index 1 stack 2f022000..2f023000: lowest written word 2f022e58, depth 424 of 4096
bytes`. Both hart index 1 scratch figures read 4,096 because of the temporary stack, not
because the scratch is full.
The kernel's log in the same run: `mem: block B 2f02c000..2f030000 added (OpenSBI ends at
2f02c000), pool 198144 bytes`; the pool then served allocations from block B (3,500 of
4,096 words there overwritten) and nothing faulted. Whether the emulator enforces PMP is
not known (below).

Static worst case along direct calls (indirect calls not followed), board's OpenSBI:
`sbi_init` 848 bytes (through `sbi_printf`), `sbi_trap_handler` 608, the flash path
`esp32s31_vendor_ext_provider > s31_flash_ecall > s31_flash_op > ...` 272. Plus the trap
frame. Against 4,096 bytes per hart.

### OpenSBI size by configuration (out-of-tree builds, same toolchain)

| Build | text+rodata | data | bss | RX end | `_fw_end` |
|---|---|---|---|---|---|
| board (`5864772a`) | 107,905 | 2,860 | 11,504 | `0x2f01b924` | `0x2f024000` |
| `FDT_PMU` off, PMU, MPXY, CPPC, SUSP calls off | 98,225 | 2,676 | 3,304 | `0x2f01887c` | `0x2f022000` |
| same, `-Os` | 83,634 | 2,680 | 3,304 | `0x2f015888` | `0x2f022000` |
| new (`4b89a261`: `FDT_PMU` off, 16-entry event map) | 106,945 | 2,860 | 3,312 | | `0x2f022000` |

The RW region starts at the next power of two above the RX part (`0x20000`), so the code
would have to be under 64 KiB to free anything below `0x2f020000`.

### Radio heap under load (180 s each; 2 MB down and 531 kB up back to back; BLE: passive scan all the time)

| Kernel, heap | Run | BLE | Transfers | MB | Allocations | Misses | of them to kmalloc | Refused | Refused/MB | Tx errors | Waits for a buffer | Max C |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| old, 128 KiB | 1 | yes | 262 | 332 | 287,650 | 7,695 | 2,096 | 5,599 | 16.9 | 0 | 16,740 | 65.6 |
| old, 128 KiB | 2 | yes | 266 | 337 | 292,779 | 3,142 | 1,952 | 1,190 | 3.5 | 0 | 14,537 | 63.8 |
| old, 128 KiB | 3 | yes | 258 | 327 | 285,208 | 4,080 | 2,174 | 1,906 | 5.8 | 0 | 15,829 | 66.4 |
| old, 128 KiB | 4 | yes | 254 | 321 | 281,192 | 5,213 | 2,120 | 3,093 | 9.6 | 0 | 15,288 | 66.9 |
| old, 128 KiB | 5 | no | 396 | 501 | 391,147 | 1,191 | 1,129 | 62 | 0.1 | 0 | 10,542 | 70.8 |
| new, 177.5 KiB | 1 | yes | 268 | 339 | 296,087 | 0 | 0 | 0 | 0 | 0 | 14,212 | 63.8 |
| new, 177.5 KiB | 2 | yes | 244 | 309 | 271,871 | 0 | 0 | 0 | 0 | 0 | 20,374 | 66.0 |
| new, 177.5 KiB | 3 | yes | 244 | 309 | 272,276 | 0 | 0 | 0 | 0 | 0 | 19,866 | 66.4 |
| new, 177.5 KiB | 4 | no | 394 | 499 | 390,851 | 0 | 0 | 0 | 0 | 0 | 11,184 | 70.4 |
| new, `cfg sramres 181760` | 5 | yes | 202 | 256 | 69,281 | 0 | (163,601 sent by the reserve) | 0 | 0 | 0 | 16,194 | 67.8 |
| new, `cfg sramres 181760` | 6 | yes | 206 | 261 | 70,485 | 0 | (165,979 sent by the reserve) | 0 | 0 | 0 | 15,731 | 67.8 |
| new, `cfg sramres 181760` | 7 | no | 338 | 428 | 92,090 | 0 | (246,941 sent by the reserve) | 0 | 0 | 0 | 9,619 | 70.4 |

"Transfers" counts downloads and uploads (half each); MB = transfers / 2 x 2.531. Refused
= misses minus the ones served by `kmalloc` (`wifi stat` counters, before and after).

`mem` after each run of the new kernel (peaks since `mem reset` at the start of the run):

```
run 1: free 111408, peak in use 142048; held by internal requests 57088 (peak 116304), by ordinary 13264 (peak 65680)
run 2: free 111296, peak in use 144240; held by internal requests 57088 (peak 116304), by ordinary 13376 (peak 71296)
run 3: free 111296, peak in use 142608; held by internal requests 57088 (peak 112384), by ordinary 13376 (peak 73280)
run 4: free 111296, peak in use 144480; held by internal requests 57088 (peak 116176), by ordinary 13376 (peak 69536)
all:   misses 0, kmalloc overflow 0
```

At rest after boot: `pool 181760 bytes: A 2f050000..2f07c600, no B`, in use 70,240
(internal 57,088, ordinary 13,152). So the call site table is empty: the pool missed
nothing. Who asks for the 1,702-byte internal blocks that were refused before is still only
inferred (Wi-Fi transmit buffers, soak record); the table will name the call sites the day
the pool runs short again.

**What PSRAM costs.** Runs 5 to 7 put every ordinary request into `kmalloc` memory
(`cfg sramres 181760`, the whole pool reserved for internal requests): transfers fell from
244 to 268 (mean 252) to 202 and 206 with the BLE scan (about -19 %), and from 394 and 396
to 338 without it (about -15 %), both outside the run-to-run spread. Nothing was refused,
and the pool's peak was 125,712 to 129,632 bytes (internal requests up to 116,304 plus the
13 KiB of ordinary blocks allocated before the switch). So "send ordinary requests to PSRAM
and keep 128 KiB" would also have stopped the refusals, just, but at that price. Whether
the cost is `kmalloc`/`kfree` (`GFP_ATOMIC`, about 1,500 requests a second) or PSRAM
access through the cache was not separated. `cfg sramres` is back to 0.

```
run 5: free 111344, peak in use 129632; held by internal requests 57088 (peak 116304), by ordinary 13328 (peak 13376)
run 6: free 111344, peak in use 129632; held by internal requests 57088 (peak 116304), by ordinary 13328 (peak 13328)
run 7: free 111344, peak in use 125712; held by internal requests 57088 (peak 112384), by ordinary 13328 (peak 13328)
```

## Measured and REJECTED (do not retry)

- **Shrinking OpenSBI's code region to 64 KiB.** `FDT_PMU` off and the PMU, MPXY, CPPC and
  SUSP calls off: 98 KB; plus `-Os`: 86 KB (and `-Os` changes the timing of the flash code
  that runs with both harts stalled). Needs about 22 KB more out of the generic core
  (`sbi_hart_init` alone is 8.6 KB). Not worth a boot chain risk for 64 KiB of PMP
  alignment.
- **A 32 KiB block B (OpenSBI ending at `0x2f028000`).** Static 8 KiB plus two 8 KiB hart
  areas leave 8 KiB for the heap, which needs 18 KB (12 KiB of it the device tree copy
  that `esp32s31_early_init()` makes and that U-Boot never sees). Would need the copy out
  of the heap or smaller hart areas (scratch is 4 KiB, 248 bytes used); both touch core
  OpenSBI code. Not done.
- **Disabling SBI calls to save RW space.** They are code; RW does not change.
- **ESP-IDF's ROM stack numbers** (`SOC_ROM_STACK_START 0x2f07cfb0`, size `0x2000`, and
  `bootloader_usable_dram_end 0x2f07afb0` in `bootloader.memory.ld.in`). They are not the
  rev 0 ROM's (`0x2f07a600..0x2f07e600` for both stacks, per its ELF). The driver comment
  that gave `0x2f07afb0..0x2f07cfb0` is replaced.

## Measurement traps

- **Run-to-run variance.** Four identical 180 s runs on the old kernel refused 1,190 to
  5,599 allocations (3.5 to 16.9 per MB). One run says little; the soak record's per-phase
  rates (1.4 to 9.6 per MB) are the same kind of spread. Transfers per run vary by about
  10 % (244 to 268 with BLE) on either kernel, so a throughput difference under 10 % is
  not visible with this many runs.
- **`misses` is not refusals.** The `wifi stat` counter counts every request the pool
  could not serve, including ordinary ones that `kmalloc` then served; refusals are
  `misses - kmalloc overflow`. With `cfg sramres` set, `kmalloc overflow` also counts the
  requests the reserve sent there (the summary script printed negative "refused" for those
  runs; they are not refusals).
- **The pool searches block B first.** `gen_pool_add()` puts a new chunk at the head of
  the list, so with both blocks the first allocations land in B. Harmless, but a PMP
  problem with B would show at the first allocation, not under load.
- **Reading OpenSBI's region from Linux faults.** `/proc/s31radio` "r" does a plain load;
  `0x2f000000..0x2f02ffff` is M-mode only. Use the emulator with gdb, or JTAG.
- **The emulator's radio command thread hangs**, also with "cpu0": the job's
  `echo "r 2f02c000 2 cpu0" > /proc/s31radio` never returned on either OpenSBI, so the
  emulator could not show whether an S-mode read of `0x2f02c000` faults with the old
  OpenSBI. The new image's pool writing into block B without a fault is the only emulator
  evidence, and whether the emulator models PMP is not known.
- **A fixed paint window misses a moved layout.** The first paint of the new OpenSBI
  started at the old `_fw_end` (`0x2f024000`) and missed hart index 1's area
  (`0x2f022000..0x2f024000`); `sbi-paint.py` now paints from the image's own `_fw_end`.
- **The temporary stack writes the top of hart index 1's scratch area.** `fw_base.S` runs
  `fw_platform_init()` on `_fw_end` plus one hart area before the hart areas exist, so
  that scratch area reads as fully used.
- **`/tmp` on the board is RAM**: scripts copied there are gone after the kernel flash
  (first runs on the new kernel failed with `can't open '/tmp/heapload.sh'`).
- **Upper SRAM content at rest is stale boot loader data**, so "nonzero" says nothing;
  only change over time does. A region used only at boot (the CPU 0 ROM stack) is
  invisible to that test; the ROM ELF and disassembly cover it.

## Risks

Kernel step (done):
- A ROM or boot path that uses the download buffers or the CPU 0 ROM stack after boot and
  that neither the disassembly search nor the 3 minute diff caught. Candidates: a CPU 0
  reset without a system reset (not used: `reboot` resets the whole system through
  `LP_SYSTEM_SYS_SW_RST`), **PMU light sleep with the CPU powered down**, whose wake-up
  goes through the ROM reset vector (planned stage 4 of the power work: revisit this map
  before it), CPU hotplug of CPU 1 (uses the CPU 1 stack, which stays out).
- Only 12 minutes of load on the new kernel, no soak.

Boot chain step (prepared):
- **PMP on the real chip for block B** is untested: if the region does not take effect,
  the first radio allocation faults at boot (block B is searched first). Recovery is the
  boot FIT restore below; the kernel slot does not need to change.
- OpenSBI heap margin: 6,272 bytes free after boot in the emulator; nothing allocates at
  run time as far as the source shows (heap use is init only), but the flash path and
  HSM paths were not run in the emulator.
- The device tree copy in the OpenSBI heap is sized for U-Boot's device tree (6,715 bytes
  in a 12 KiB buffer); a larger U-Boot device tree leaves fixups without room.
- The SPL is not rewritten; the new boot FIT is a full rebuild (U-Boot proper differs from
  the board's in its build time and its device tree's `heap-size`). The flash write path
  in OpenSBI (stage 2 storage) is unchanged code but moves in memory.

## Boot chain step: procedure for the owner (NOT done)

Writes only the boot FIT at `0x100000` (the SPL at `0x2000` stays). Kernel already on the
board.

1. Check the images: `cd src/out-radio-32m-sram/images && sha256sum -c SHA256SUMS`;
   `u-boot.itb` must be `9263ba94ccb757cf4cf58002c3404eaecd0cfb57a03f38290fe9d1caa54fce21`.
   `fdtget u-boot.dtb /chosen/opensbi-config heap-size` prints 24576.
2. Write it:
   ```
   .venv/bin/esptool --chip esp32s31 -p <port> -b 921600 --after watchdog-reset write-flash \
     --flash-mode keep --flash-freq keep --flash-size keep \
     0x100000 src/out-radio-32m-sram/images/u-boot.itb
   ```
3. Accept: `dmesg | grep "mem:"` shows `block B 2f02c000..2f030000 added (OpenSBI ends at
   2f02c000), pool 198144 bytes`; `echo mem > /proc/s31radio`; the load runs above
   (`memload.sh` with and without BLE); the storage acceptance of
   `docs/storage/2026-12-14_flash-write-stage2-prep.md` (`tools/storage/data-accept.sh`),
   because OpenSBI's flash code moved; `cat /proc/s31flash`.
4. Restore (board's FIT before this step, stage 2 OpenSBI `5864772a`):
   ```
   .venv/bin/esptool --chip esp32s31 -p <port> -b 921600 --after watchdog-reset write-flash \
     --flash-mode keep --flash-freq keep --flash-size keep \
     0x100000 src/flash-write/stage2/u-boot.stage2.itb
   ```
   (`07b9ae7e...`, see `src/flash-write/stage2/RESTORE.txt`). The kernel of
   `src/known-good-32m-sram-1/` works with both. If the board does not come up at all,
   esptool's reset still reaches the ROM loader through USB Serial/JTAG (hardware); if it
   does not, the BOOT button is needed.

## Kernel step: restore

`src/known-good-32m-sram-1/RESTORE.txt` (this state) and, back to the 128 KiB heap,
`FLASH32=1 BR_OUT=out-radio-32m-isa tools/radio-payload/flash-radio.sh <port> kernel-only`
(`src/known-good-32m-isa-1/`).

## Open, not determined

- Whether PMP gives S-mode block B on the chip (needs the boot chain step).
- A soak on the new heap (hours, the soak record's phases), and refusals under the
  harshest phase (b1, scan all the time with uploads back to back).
- The throughput effect of the larger heap: within the 10 % run-to-run spread here.
- The DMA pool (64 KiB at `0x2f030000`): 32 KiB were free when probed on 2026-12-12; its
  users (USB OTG `dwc2` is enabled, nothing attached) were not measured tonight. A smaller
  pool would be a device tree and kernel change.
- LP SRAM (32 KB at `0x2e000000`) was not considered: the radio's DMA may not reach it,
  and the Bluetooth controller needs its memory in `0x2f000000..0x2f3fffff`.
- Which library call sites asked for the refused blocks: the table exists, nothing was
  refused since.

## Soak on the 177.5 KiB heap (2026-12-16/17)

Answers the open item "a soak on the new heap". Same mix as
`docs/radio/soak-nonxip-2026-12-14.md` (`tools/soak/soak-mixed.sh 90 33 33`, then `12 0 0`
as the closing phase), on the kernel of `src/out-radio-32m-sram` (`#1 SMP Wed Dec 16
04:00:34 UTC 2026`, pool `2f050000..2f07c600`), started 22:21:27 host time (UTC-7) at board
uptime 88,713 s, ended 01:17:11. Load 2 h 49 min (main 22:21:27 to 00:58:19, closing
01:04:33 to 01:16:53). `mem reset` just before the start, so the peaks below are the soak's.
Raw log: `docs/logs/2026-12-16_hw-soak-sram-heap.txt`.

Differences from the run of 2026-12-14: the board had been up 24.6 h (no fresh boot, no
dry run), `hci0` was up at rest before and after (it was down at rest then), signal -25 to
-21 dBm instead of -20 to -17 (still under the 5 dBm cap: the cap is on from -30 dBm).
Host side: logger, soak server, ping, `scripts/hang-capture.sh` and a second watchdog ran in
a detached tmux session inside its own systemd user unit (`systemd-run --user` with
`ManagedOOMPreference=avoid`), so they did not depend on the Claude session; the logger ran
in a restart loop.

### Result

- **The pool refused nothing**: `misses 0` over 6,875,866 allocations (48,040 refusals and
  31,086 overflows to `kmalloc` in the 2026-12-14 run). No `internal SRAM exhausted` line.
  Peak in use **149,856 of 181,760 bytes** (31,904 free at the worst moment, in b1 or b2);
  internal requests peaked at 116,224, ordinary ones at 73,488 (not at the same moment).
  Back to 70,672 in use at the end of every phase.
- **Dropped transmit frames did not go away: 50** (26 in b1, 24 in b2, 0 in a and closing;
  76 on 2026-12-14), all `esp_wifi_internal_tx 0x101` after the wait for a library transmit
  buffer ran out. With the pool never short, the 0x101 is the library's own transmit buffer
  limit, not the radio heap. TCP repaired them; no transfer failed.
- No hang, oops, BUG, warning, RCU stall; `hang-capture.sh` never fired. No Wi-Fi library
  message on the console at all (six on 2026-12-14).
- 5,836 of 5,836 transfers, no disconnect, three group rekeys survived (EAPOL-Key 27 to 30),
  3,863 controller wakes with 0 missed and 0 rescued, 0 failed BLE scans or HCI commands,
  173 `hci0` down/up cycles ok, 197 Wi-Fi scans all with results, 197 `python3 -c pass`
  all exit 0.
- No pause of about 10 s: longest workstation ping reply 3,565 ms, none missing.

### Comparison with 2026-12-14 (128 KiB heap, same script)

| | 2026-12-14, 128 KiB | 2026-12-16, 177.5 KiB |
|---|---|---|
| Faults (oops, BUG, warning, stall), watchdog triggers | 0, 0 | 0, 0 |
| Transfers ok / all | 5,524 / 5,524 | 5,836 / 5,836 |
| MB moved (server count) | 6,991 | 7,386 |
| Disconnects; rekeys survived | 0; 3 | 0; 3 |
| BT wakes; missed / rescued | 3,819; 0 / 0 | 3,863; 0 / 0 |
| Dropped tx frames (a, b1, b2, closing) | 76 (0, 57, 19, 0) of 1.42 M | 50 (0, 26, 24, 0) of 1.54 M |
| Waits for a tx buffer | 252,487 | 248,317 |
| Pool misses; to `kmalloc`; refused | 79,126; 31,086; 48,040 | 0; 0; 0 |
| Pool peak in use / size | 130,976 / 131,072 | 149,856 / 181,760 |
| Phase a cycles; b1 rounds; b2 rounds | 279; 1,229; 1,216 | 280; 1,263; 1,337 |
| Phase a download / upload median, kbit/s | 18,823 / 8,672 | 19,047 / 9,340 |
| same, no BLE scan, exec off | 30,188 / 13,708 | 30,188 / 13,279 |
| same, BLE scan, exec on | 14,814 / 5,985 | 14,678 / 6,854 |
| Gateway pings lost in the cycles, a | 13 of 2,790 | 24 of 2,800 |
| Board's gateway ping (1/s) | gap 03:11 to 04:09 (`-w` bug) | 9,360/9,360 and 720/720, max 3,460 ms |
| Workstation ping: missing, max | 2, 3,841 ms | 0, 3,565 ms |
| Die C median (a, b1, b2, closing) | 58.1, 63.4, 64.7, 56.6 | 59.9, 65.6, 66.2, 57.5 |
| Die C max; cooling state | 66.4; 0 | 69.5; 0 |
| MemAvailable kB median (a, b1, b2, closing) | 16,872, 16,140, 16,002, 16,336 | 15,344, 14,568, 14,390, 15,182 |
| MemAvailable slope all samples; within a, kB/h | -375; +233 | -388; 0 |
| MemAvailable idle before / after | 19,608 / 19,588 | 18,456 / 18,648 |
| Exec bursts; processes | 17; 174,730 | 17; 180,990 |

The b1 and b2 rounds are 3 % and 10 % higher, within the 10 % run-to-run spread named under
"Measurement traps", so no throughput claim. The memory levels are about 1.2 to 1.5 MB lower
than on 2026-12-14 in every phase and at idle before the run alike (24 h uptime, `hci0` up,
other files in `/tmp`): an offset, not a trend. Idle after the run (soak files removed from
`/tmp`) is 192 kB above idle before it; the whole-run slope is the step into b1 and b2, as
in the earlier record. The die ran about 2 C warmer per phase; neither ambient temperature
nor the effect of the weaker signal is known.

Per phase, this run:

| | a | b1 | b2 | closing |
|---|---|---|---|---|
| Cycles / BLE scans / rounds | 280 cycles, 140 scans | 1,263 rounds, 71 scans of 25 s | 1,337 rounds, 173 scan rounds | 38 cycles, 19 scans |
| Transfers (server) | 560 | 2,525 (+1 at the boundary) | 2,671 (+3) | 76 |
| MB | 709 | 3,195 | 3,380 | 96 |
| Tx frames / errors / waits | 159,356 / 0 / 16,254 | 659,251 / 26 / 114,582 | 696,802 / 24 / 115,162 | 21,705 / 0 / 2,319 |
| Controller wakes, missed | 140, 0 | 71, 0 | 3,633, 0 | 19, 0 |
| BLE reports per scan, median (min to max) | 1,038 (784 to 1,350) | 850 (744 to 1,083) | 116 per 3 s (73 to 220) | 1,283 (805 to 1,447) |
| Die C median (min to max) | 59.9 (54.6 to 65.1) | 65.6 (61.6 to 67.3) | 66.2 (63.8 to 69.5) | 57.5 (55.0 to 63.8) |
| MemAvailable kB median (min to max) | 15,344 (13,128 to 16,908) | 14,568 (12,944 to 15,264) | 14,390 (12,948 to 15,080) | 15,182 (14,148 to 16,188) |
| Slab kB median | 2,360 | 2,392 | 2,386 | 2,358 |

`mem` at the end (since boot except the peaks):

```
s31radio: mem: pool 181760 bytes: A 2f050000..2f07c600, no B
s31radio: mem: free 111088, peak in use 149856; held by internal requests 57088 (peak 116224), by ordinary 13584 (peak 73488)
s31radio: mem: allocs 8815659, misses 0, kmalloc overflow 576632 (576632 by the reserve of 0), 0 bytes live
s31radio: cfg80211: stat: tx queued 2126679, sent 2126629 (1709168 in batches), errors 50 (last 0x101), waits for a buffer 358244, queue stops 41775, purged 0, in queue 0, txforce 0, batch 8, tsq shift 5
s31radio: bt: lp timer: wake waits 3931, targets missed 0, rescued 0 in 0 tries, not rescued 0, rescue on; last miss: target 000000 counter 000000
```

(`kmalloc overflow 576632` is the `cfg sramres` runs of the same boot, unchanged by the soak.)

### Measurement traps of this run

- **The USB console keeps what nobody read.** When the logger opened the port, 27 lines
  from the aborted attempt of the night before (written to `ttyGS1` before its logger died)
  came out first. The analysis skips them; the raw log leaves them out.
- **The stale-console watchdog fires on the script's own quiet tail.** After the last phase
  `soak-mixed.sh` waits up to 5 minutes for the exec loop's final `sleep 300` without
  printing anything, and the 3 minute rest between the main run and the closing phase is
  silent as well. The watchdog flagged both (01:00:39 and 01:03:56), saw the board answer
  ssh and restarted the logger; nothing was lost (nothing was written then). A threshold
  over 5 minutes, or a heartbeat line, would avoid the false flags.
- **The (scratch) analysis script compared host times as strings**: the run crossed midnight and
  phase b1 fell out of every per-phase count until the hour was unwrapped. Its "pings lost"
  was also of the wrong sign (the cycle line is `ping sent/received`).

### Not covered

- The 24 lost gateway pings of phase a were not tied to a cause (on 2026-12-14 they were the
  side loop's Wi-Fi scans).
- Which library limit gives 0x101 when the pool is not short (its transmit buffer count is
  a library setting); not examined.
- One run, same access point and channel, BLE passive only, 5 dBm cap throughout.

State left: board not reset or flashed, uptime 1 day 3 h 36 min, joined, ssh and
`GET /cgi-bin/status` (200) answer, `/data` mounted (`boots` 19), `hci0` up as before the
run and not scanning (no `s31bt` process), soak files removed from `/tmp`. Workstation: the
tmux session, its unit and every helper stopped.

## RESULT: boot chain step on the board (2026-12-17)

Approved by the owner ("write it after the soak"), done after the soak above passed.

- Before the write, `verify-flash 0x100000 src/flash-write/stage2/u-boot.stage2.itb`:
  digest matched (the restore image is what was on the board).
- Wrote `src/out-radio-32m-sram/images/u-boot.itb` (sha256 `9263ba94...`) at `0x100000`,
  270,792 bytes, hash verified. SPL not touched.
- First boot: ssh after 10 s, no BOOT button. `dmesg`:
  ```
  s31flash: OpenSBI flash functions 00010007, storage window flash 01c00000 length 00400000
  s31radio: mem: block B 2f02c000..2f030000 added (OpenSBI ends at 2f02c000), pool 198144 bytes
  ```
  So PMP gives S-mode block B on the chip (block B is searched first; the radio started
  and ran from it without a fault). Answers the first open item.
- Load, `memload.sh <peer> 180 ble` (downloads and uploads back to back, passive BLE scan):
  ```
  transfers ok 252 failed 0
  ble: 42 42 40 41 41 40 41 39 47 per second
  after: sram pool 198144 bytes, used 70464, peak 144240, allocs 279207, misses 0; kmalloc overflow 0 allocs, 0 bytes live
  after: tx queued 67806, sent 67806 (56299 in batches), errors 0 (last 0x0), waits for a buffer 16084, queue stops 1346
  max temperature 61619
  mem: free 127680, peak in use 144240; held by internal requests 57088 (peak 116176), by ordinary 13376 (peak 63920)
  ```
  With 198 KiB the ordinary requests no longer overflow to `kmalloc` (0, against 576,609
  on the 177.5 KiB heap over its first 26 minutes, where the reserve for internal requests
  sent them to PSRAM).
- Storage, because OpenSBI's flash code moved: `data-accept.sh files`, `rewrites 50`,
  `check`, `clean` all ok; `/proc/s31flash`: 35,171 calls, 0 failed, 309 erases (interrupts
  off mean 25.1 ms, max 30.0 ms), 34,890 programs (mean 0.12 ms, max 0.38 ms).
- `reboot`: ssh after about 18 s, `/data` mounted (boots 21), block B added again, joined.
- Restore set of this state: `src/known-good-32m-sram-2/` (RESTORE.txt).

Not done: a soak on 198 KiB (the 177.5 KiB soak above stands for the kernel; the change is
16 KiB more pool and the OpenSBI trim), the OpenSBI HSM paths (CPU hotplug) on the board.
