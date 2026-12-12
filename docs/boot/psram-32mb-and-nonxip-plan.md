# Using all 32 MB of PSRAM, and moving the radio kernel into PSRAM: plan

Date: 2026-12-12. Status: plan. Nothing here was run on the board. No serial port was opened,
nothing was flashed or reset, and none of the shared trees (`src/linux`, `src/u-boot`,
`src/out-radio`, `src/buildroot/output`, `src/out-nonxip`) was modified. What was done besides
reading:

- a copy of the radio kernel build directory was rebuilt as a non-XIP kernel in
  `src/ref/psram/linux-nonxip/` (gitignored), to get real sizes and to see whether the payload
  links;
- the resulting images were booted in `esp-emu` v1.5.0 with `--psram-size 16M` and `32M`
  (logs in `src/ref/psram/emu/`). The emulator is not the board: section D lists what it
  cannot show.

Two questions:

- **A.** How do we use the full 32 MB of PSRAM?
- **B.** How do we move the radio kernel from XIP in flash to PSRAM (non-XIP)?

## 0. Answers

- **A. By the code, the boot chain already maps all 32 MB.** The SPL reads the PSRAM density
  from the die and programs one MMU entry per 64 KiB for the size it found; the PSRAM has its
  own 1024-entry MMU, separate from the flash one, so 16 MB of flash plus 32 MB of PSRAM is
  not a fit problem. OpenSBI opens a 64 MB window. The only place that says 16 MB to Linux is
  the `memory` node of the Linux device tree. Expected change: one property in
  `esp32s31-zero.dts`, flashed as a 10 KB device tree, no bootloader change. Whether the die
  on this board really reports "32 MB" to the SPL has not been observed (the SPL prints
  nothing we can see), so the first step is a read of the PSRAM MMU table from the running
  Linux, with no flashing at all.
- **B. The existing SPL, OpenSBI and U-Boot can boot a non-XIP radio kernel as they are.**
  U-Boot's boot command checks whether the kernel slot holds a FIT image and then copies the
  kernel to `0x50000000`. The radio payload links into a non-XIP kernel without source
  changes; the image is 5.36 MB and fits the 7 MiB kernel slot of the layout the radio image
  already uses. The root filesystem can stay the cramfs mapped from flash, through the same
  device tree node as today. What must change is the kernel configuration (including a forced
  command line, because U-Boot passes JFFS2 arguments on the FIT path) and the image
  packaging. Cost: about 4.6 MiB of RAM. With 16 MB that leaves roughly 4 MB free after boot with
  both radios up; with 32 MB roughly 20 MB.
- **Order.** A first (it is the smaller change and it is what makes B comfortable), then B
  with the cramfs still read from flash, then a root filesystem in RAM as the step that
  unlocks the simple flash write path of `docs/storage/flash-driver-design.md`.

## Sources

| Key | What | Version |
|---|---|---|
| SPL, UB | `src/u-boot` (our fork, `esp32s31-zero/v2024.07`) | `0144404e` |
| SBI | Espressif OpenSBI, `src/out-radio/build/opensbi-0a3ea693.../platform/generic/espressif/esp32s31/` | `0a3ea693` |
| LNX | `src/linux`, branch `esp32s31-zero/radio-wip` | `1d1867707` |
| EXT | `src/esp-buildroot-external` | `a87fc32` |
| BSP | esp-linux-bsp as installed in `src/out-radio/host/share/esp-linux-bsp/` | `0b3cbe2` |
| IDF | ESP-IDF master, paths relative to its root | `2ef4b3a9` |
| TRM | `docs/hardware/esp32-s31_technical_reference_manual_en.pdf` | Pre-release v0.2 |
| EMU | `esp-emu` v1.5.0, logs in `src/ref/psram/emu/` | |

Where two sources disagree, the document says which one is trusted and why.

---

# Part A. The full 32 MB of PSRAM

## A.1 Where "16 MB" is decided today

| # | Place | What it says | Fixed at 16 MB? |
|---|---|---|---|
| 1 | SPL size detection, SPL `board/espressif/esp32s31/spl_psram.c:564-588` | Reads mode register 2 of the PSRAM die and turns the 3-bit density code into a size: `0x1` 4 MB, `0x3` 8 MB, `0x5` 16 MB, `0x7` 32 MB, `0x6` 64 MB, anything else 0 | No. Detected. |
| 2 | SPL PSRAM MMU programming, `spl_psram.c:720-743`, called at `:754-756` | `page_count = size / 64 KiB`, clamped to 1024; writes entry `i` = `i | VALID (bit 11) | ACCESS_PSRAM (bit 10)` for every page through `SPI_MEM_S_MMU_ITEM_INDEX/CONTENT` at `0x20502380/0x2050237C` (`:714-717`). Page size is set to 64 KiB in `spl_cache_mmu.c:24-26,72-75` | No. For 32 MB it writes 512 entries, virtual `0x50000000..0x51FFFFFF`. |
| 3 | SPL header comment, `spl_psram.h:14-20` | "16 MB of physical PSRAM is mapped", `PSRAM_VADDR_END 0x51000000` | Comment only. `PSRAM_VADDR_END` is not used anywhere; only `PSRAM_VADDR_START` is (`spl_psram.c:740`). |
| 4 | SPL physical memory attributes, `spl_flash.c:56-71` | Overrides the ROM's read+execute attribute with read+write+execute over `0x50000000`, size `0x04000000` | No. 64 MB. |
| 5 | SPL flash mapping, `spl.c:63-69` | Maps 16 MB of flash, starting at flash `0x100000`, at `0x40000000` | Yes, but this is flash, not PSRAM. Unrelated to this question. |
| 6 | OpenSBI window constants, SBI `config.h:13-17` | `PSRAM_SIZE 0x04000000`, `FLASH_SIZE 0x04000000` | No. 64 MB each. |
| 7 | OpenSBI attributes and range checks, SBI `esp32s31.c:38-49,84-90` and `cache_mmu.c:23-36` | Same read+write+execute overlay over 64 MB; the cache maintenance ecalls accept any range inside the 64 MB windows | No. |
| 8 | OpenSBI access permission manager, SBI `apm.c:63-100` | All regions opened to all modes, `0x00000000..0xFFFFFFFF` | No. |
| 9 | OpenSBI placement, SBI `objects.mk:17`; heap `src/u-boot/arch/riscv/dts/esp32s31.dts:21-24` | Text at `0x2F000000` (internal SRAM), 28 KiB heap | Not in PSRAM at all. |
| 10 | U-Boot device tree, UB `arch/riscv/dts/esp32s31.dts:87-101` | Two memory banks: 320 KiB of SRAM, and `0x50000000` size `0x01000000` | Yes (`:100`). Only U-Boot's own view. |
| 11 | U-Boot environment, UB `include/configs/esp32s31.h:17-23` | `bootm_low=0x50000000`, `bootm_size=0x1000000`, with the comment "first 16 MiB of PSRAM, which is available on both supported board variants" | Yes, on purpose. Limits where U-Boot places the kernel and device tree, not what Linux sees. |
| 12 | U-Boot placement, UB `configs/espressif_esp32s31_defconfig:4,17`, `arch/riscv/dts/esp32s31-u-boot.dtsi:43-58`, `board/espressif/esp32s31/board.c:27-32` | Loaded at `0x50400000`, its device tree at `0x50300000`, then relocates below `0x2f07e600` in SRAM ("DRAM: 320 KiB (effective 16.3 MiB)") | Addresses inside the first 16 MB. No size assumption. |
| 13 | U-Boot device tree fix-ups for Linux, UB `arch/riscv/lib/fdt_fixup.c:135-169` | Copies the reserved-memory node and, with EFI, the boot hart. It does not touch the memory node | So the Linux memory size is whatever the Linux device tree says. |
| 14 | BSP layout, BSP `configs/esp32s31-layout.cfg:20-26` and `tools/gen_fit_kernel.sh:69-80` | `PSRAM_SIZE_MB_DEFAULT=16`; the device tree inside a kernel FIT is staged 1 MiB below the end of PSRAM (`0x50F00000`), `-m 32` moves it to `0x51F00000` | Only the staging address of the FIT device tree (part B). `EXT post-image.sh:127-131` never passes `-m`. |
| 15 | **Linux device tree**, LNX `arch/riscv/boot/dts/espressif/esp32s31.dtsi:74-77` | `memory@50000000 { reg = <0x50000000 0x01000000>; }` | **Yes. This is the one that limits Linux.** |
| 16 | Zero board file, LNX `esp32s31-zero.dts:8-12` | Comment: "the boot loader maps only the first 16 MB of PSRAM and of flash" | Comment. True for flash (row 5), contradicted for PSRAM by rows 1 and 2. |
| 17 | Linux reserved memory, LNX `esp32s31.dtsi:79-95` | Only the 128 KiB DMA pool in SRAM at `0x2f030000` | Nothing in PSRAM. |
| 18 | Kernel configuration, EXT `linux-xip-cramfs.fragment:2-4` | `CONFIG_PHYS_RAM_BASE=0x50000000`, `CONFIG_XIP_PHYS_ADDR=0x40400000` | Base only, no size. |
| 19 | Kernel XIP layout, LNX `arch/riscv/kernel/vmlinux-xip.lds.S:73-88`, `arch/riscv/mm/init.c:1165-1176` | Data starts at the next 4 MiB boundary after the flash part (`_sdata = 0xc0800000` in the current build) and the linear map starts there, so virtual `0xc0800000` is physical `0x50000000` | No size constant. With 32 MB the linear map ends at `0xc2800000`. |
| 20 | Kernel address space, LNX `arch/riscv/include/asm/page.h:38`, `pgtable.h:41-45` | `PAGE_OFFSET 0xc0000000`; 1 GiB of kernel virtual space above it, 512 MiB of vmalloc below it | No. 32 MB is far inside. |
| 21 | Radio identity megapages, LNX `arch/riscv/include/asm/esp32s31_radio_map.h:21-31`, `arch/riscv/mm/init.c:1393-1409` | Six 4 MiB windows at `0x20000000`, `0x20400000`, `0x20800000`, `0x2c000000`, `0x2f000000`, `0x2f800000` | None of them is in `0x40000000..0x5FFFFFFF`. Unaffected. |
| 22 | Emulator command line in our notes, `docs/upstream-notes.md:63` | `--psram-size 16M` | Habit. `32M` is accepted. |

Trust: for the PSRAM mapping I trust the SPL source (rows 1 and 2) over the two comments (rows
3 and 16). The source is what executes; the header comment predates the density switch (the
unused `PSRAM_VADDR_END` is the leftover), and the board file comment repeats it. The source
is still only a statement about what the SPL does *if* the die answers density `0x7`. That
answer has not been seen on this board. See A.5 step 0.

## A.2 What could limit it

**The MMU is not a shared pool.** There are two tables, one per memory:

- TRM 5.3.3.1: external flash is reached at `0x4000_0000..0x4FFF_FFFF` and external RAM at
  `0x5000_0000..0x53FF_FFFF`, each through "the MMU" of its own MSPI controller, flash page
  size 32, 64, 128 or 256 KB, RAM page size 8, 16, 32 or 64 KB, "up to 64 MB of off-chip RAM".
- IDF `components/soc/esp32s31/include/soc/soc_caps.h:327,330`: `SOC_MMU_PERIPH_NUM 2`,
  `SOC_MMU_PER_EXT_MEM_TARGET 1`.
- IDF `components/soc/esp32s31/include/soc/ext_mem_defs.h:85`: `SOC_MMU_ENTRY_NUM 1024`, used
  for both; `:35,41` give the virtual ranges as base plus page size times 1024, with the
  comments "max 0x44000000 for nor" and "max 0x54000000 for psram".
- IDF `components/esp_hal_cache/esp32s31/include/hal/mmu_ll.h:310-338`: MMU id 0 writes
  `SPI_MEM_C_MMU_ITEM_INDEX/CONTENT` (flash controller), MMU id 1 writes
  `SPI_MEM_S_MMU_ITEM_INDEX/CONTENT` (PSRAM controller). Two register pairs, two tables.
- Our SPL uses the same two pairs: flash at `0x20500000 + 0x37C/0x380`
  (`spl_cache_mmu.c:15-21,60-64`), PSRAM at `0x20502000 + 0x37C/0x380` (`spl_psram.c:714-715`).

The comment at `spl_psram.c:703-704` ("Uses the same SPIMEM2 MMU as OpenSBI's flash MMU but
with MMU ID 1") reads as if the table were shared. The register addresses in the same file and
the ESP-IDF low-level driver show it is not. I trust the addresses.

So, at 64 KiB pages:

| Memory | Table | Entries used today | Entries for the full part | Virtual range used |
|---|---|---|---|---|
| Flash | flash MMU, 1024 entries | 256 (16 MB from flash `0x100000`) | 512 for 32 MB | `0x40000000..0x40FFFFFF` |
| PSRAM | PSRAM MMU, 1024 entries | 256 or 512, depending on what the SPL detected | 512 for 32 MB | `0x50000000..0x51FFFFFF` |

Nothing sits in `0x51000000..0x53FFFFFF` besides PSRAM: the window is 64 MB (TRM chapter 5, memory
map table: `0x5000_0000..0x53FF_FFFF`, 64 MB, external RAM), and both the SPL and OpenSBI
already open all of it. No larger page size and no smaller flash mapping is needed. (Mapping
less flash is something the non-XIP kernel makes possible, but nothing asks for it.)

**What ESP-IDF does with a 32 MB part on this chip.**

- Same detection: `components/esp_psram/device/esp_psram_impl_ap_oct.c:473-477` maps density
  `0x7` to `PSRAM_SIZE_32MB` (and logs it as 256 Mbit, `:317-320`).
- There is no size option in Kconfig: `components/esp_psram/esp32s31/Kconfig.spiram` offers the
  line mode (octal only, `:11-17`), the clock (40, 100, 200, 250 MHz, default 200, `:19-43`),
  execute-from-PSRAM and ECC. With ECC one eighth of the size is given up (`:85-91`,
  `esp_psram_impl_ap_oct.c:507-518`); we do not use ECC.
- Mapping: `components/esp_psram/system_layer/esp_psram.c:486-513` sets the PSRAM MMU page
  size (`mmu_ll_set_page_size(1, CONFIG_MMU_PAGE_SIZE)`, default 64 KB) and maps the whole
  available size into the largest free virtual block (`:310-331`); it only maps less when the
  virtual range is too small (`:388-390`), which 32 MB in a 64 MB window is not.

So ESP-IDF's result for this board is 32 MB mapped at `0x50000000`, which is what our SPL's
code does too. One difference that is not about size: ESP-IDF runs the PSRAM at 200 MHz by
default, our SPL at 125 MHz (`spl_psram.c:257-262`, chosen for the Ethernet reference clock
this board does not have). Left alone here.

## A.3 What the emulator shows

`esp-emu` models the die's mode registers (its help text: "esp_psram has no size option for
P4/S31 and reads the size out of the device's mode registers, so a 32 MB board is only 32 MB
here if the emulated die says so"). With the unmodified radio image
(`src/out-radio/images/s31_full_flash.bin`, same SPL, OpenSBI and U-Boot as on the board):

| Run | Device tree memory node | `--psram-size` | Result |
|---|---|---|---|
| `xip-32m-olddtb.log` | 16 MB (as built) | 32M | boots, `Memory: 13704K/16384K available` |
| `xip-32mdtb-psram32M.log` | 32 MB (one property changed with `fdtput`) | 32M | boots to init, `Memory: 30060K/32768K available (... 2300K reserved)` |
| `xip-32mdtb-psram16M.log` | 32 MB | 16M | **hangs** right after the early console line; the emulator reports "RAM access at offset 0x1FFF000 beyond the 16 MB device fitted" |

The second row says that nothing in SPL, OpenSBI, U-Boot or the kernel needs to change besides
the memory node, as far as an emulator can say. The third row is the failure to expect on the
board if the upper 16 MB is not really there or not mapped: an early hang, before the USB
console exists (see A.6).

## A.4 Change list

Assuming step 0 of A.5 confirms that entries 256 to 511 of the PSRAM MMU are valid:

| # | Component | File | Now | Change | Needed |
|---|---|---|---|---|---|
| 1 | Linux device tree | LNX `arch/riscv/boot/dts/espressif/esp32s31-zero.dts` | inherits `reg = <0x50000000 0x01000000>` from `esp32s31.dtsi:74-77` | add `memory@50000000 { device_type = "memory"; reg = <0x50000000 0x02000000>; };` to the board file, and rewrite the comment at `:8-12` | **Yes. The whole functional change.** |
| 2 | Linux SoC file | LNX `esp32s31.dtsi:74-77` | 16 MB | leave. It is shared with the CoreBoard-1 and Korvo-1 files, which have 16 MB parts | No |
| 3 | Kernel configuration, for the test only | `tools/radio-payload/kernel.config` | `CONFIG_MEMTEST` off, `CONFIG_CMDLINE=""` | `CONFIG_MEMTEST=y`, `CONFIG_CMDLINE="memtest=2"`, `CONFIG_CMDLINE_EXTEND=y` for one test build (the XIP kernel takes its arguments from U-Boot; extending is how `profile=6` was added before) | Test aid |
| 4 | SPL | `spl_psram.h:14-20` | comment and unused macro say 16 MB | correct the comment the next time the SPL is rebuilt for another reason | Cosmetic. Do not reflash the SPL for it. |
| 5 | OpenSBI | | 64 MB windows | none | No |
| 6 | U-Boot device tree | UB `arch/riscv/dts/esp32s31.dts:97-101` | 16 MB bank | leave | No. Only `mtest` defaults and U-Boot's own bookkeeping would change. |
| 7 | U-Boot environment | UB `include/configs/esp32s31.h:22-23` | `bootm_size=0x1000000` | leave. Raising it would put the device tree at the top of 32 MB and hang a 16 MB board | No |
| 8 | BSP layout | BSP `esp32s31-layout.cfg:25` | `PSRAM_SIZE_MB_DEFAULT=16` | leave, and do not pass `-m 32` to `gen_fit_kernel.sh`: `0x50F00000` is valid on both sizes, and U-Boot moves the device tree below `bootm_low + bootm_size` anyway (UB `boot/image-fdt.c:205-207`; "Loading Device Tree to 50ffa000" in every log) | No |
| 9 | Notes and scripts | `docs/upstream-notes.md:63`, `CLAUDE.md` | `--psram-size 16M`, "16 MB" | update after the board test | Housekeeping |

Side effect of leaving rows 6 to 8 alone: the relocated device tree (about 24 KiB at
`0x50ffa000`) ends up in the middle of Linux's memory instead of at its top. Linux reserves
it wherever it is. No functional consequence.

A device tree with a 32 MB memory node is only correct for R32 parts. On an R16 board it
hangs (A.3, third row). One image for both sizes needs the bootloader to pass the detected
size on (SPL to U-Boot, U-Boot patches the memory node). Espressif lists this as planned
(`docs/upstream-notes.md`, "32 MB flash/PSRAM variants in one image are planned"). Out of
scope here; our board file is for our part.

If step 0 shows that the entries are **not** valid, the SPL has to change, and that is a
different risk class (A.6): `psram_mode_reg_init()` would need the raw MR2 value made visible
and the size forced or probed. Do part B at 16 MB first in that case; it fits (B.5).

Order: step 0 (no flashing), then row 1 alone (device tree slot only), then row 3 as a
separate kernel build if the first boot looks right.

## A.5 Tests

**Step 0. On the image that runs today. No flashing.**

The radio driver's `/proc/s31radio` has register read and write commands
(LNX `drivers/platform/espressif/esp32s31-radio.c:965-986`), and `0x20502000` is inside the
`0x20400000` identity megapage. Reading an MMU entry is: write the index register, read the
content register, the same sequence ESP-IDF uses at run time (`mmu_ll.h:358-375`).

```
echo "w 20502380 0"   > /proc/s31radio; echo "r 2050237c" > /proc/s31radio   # entry 0
echo "w 20502380 ff"  > /proc/s31radio; echo "r 2050237c" > /proc/s31radio   # entry 255
echo "w 20502380 100" > /proc/s31radio; echo "r 2050237c" > /proc/s31radio   # entry 256
echo "w 20502380 1ff" > /proc/s31radio; echo "r 2050237c" > /proc/s31radio   # entry 511
echo "w 20502380 200" > /proc/s31radio; echo "r 2050237c" > /proc/s31radio   # entry 512
dmesg | tail -12
```

Expected if the SPL found 32 MB: `0x00000c00`, `0x00000cff`, `0x00000d00`, `0x00000dff`, and
no valid bit (bit 11) in entry 512. If the SPL found 16 MB, entries 256 and 511 have no valid
bit. Entry 0 and 255 are the control: they must be valid in either case, otherwise the read
method is wrong and the other values mean nothing.

Only if entries 256 to 511 are valid, go on to touch the memory behind them (`CONFIG_DEVMEM=y`
and no `STRICT_DEVMEM` in the radio kernel; busybox has `devmem`):

1. Read and compare, nothing written. `devmem 0x51000000`, and the same offset at
   `0x50000000`, at a few dozen offsets where the low half holds kernel data (for example
   `0x50000000..0x50001000`, the start of the kernel's data section). If the upper half
   were an alias of the lower half, the values would be equal everywhere. This must come
   before any write: a write into an alias would land in live kernel memory.
2. Write test of the upper 16 MB while Linux still only uses the lower 16 MB. This needs a
   small tool in the root filesystem (proposed: `tools/bench/s31memprobe.c`, built by
   `board/radio/post-build.sh` like the other tools): map `0x51000000..0x52000000` from
   `/dev/mem`, write each 32-bit word with its own physical address, read all of it back,
   repeat with the complement, then with a walking pattern on one page per megabyte. Its
   value-is-address pass is the aliasing check inside the upper half (address bit 24 is
   covered by step 1). 16 MB is 250 times the data cache, so the reads come from the die.
3. While the test runs, the kernel is the detector for the other direction: if writes to
   the upper half reached the lower half, the kernel would crash. Run `md5sum` over the
   files in `/usr/bin` before and after as the control used in the radio stages.

Not known in advance: what an access to an *invalid* PSRAM MMU entry does (bus error, garbage
or a stall). That is why the table is read first and memory is touched only if valid.

**Step 1. Device tree with 32 MB (flash the device tree slot at `0x300000` only).**

- Kernel log: `Memory: about 30060K/32768K available`, `Normal [mem 0x50000000-0x51ffffff]`.
- `free`, `/proc/meminfo`: MemTotal about 30.5 MB.
- A user-space allocate-and-verify test over most of free memory (proposed in the same tool:
  allocate 24 MB, value-is-virtual-address and complement, verify, 10 rounds), then
  `s31bench` and `s31bench2` unchanged (the 4 MB sequential read figure must stay at about
  80 MB/s; a different number would mean the upper half behaves differently).
- With row 3 of A.4: an early `memtest=2` pass over all free memory at boot
  (LNX `arch/riscv/mm/init.c:1483`). It uses one pattern per pass, so it finds stuck bits but
  not aliasing; the user-space test covers that.
- Radio regression: Wi-Fi scan and join, BLE scan, SSH, then the soak
  (`docs/radio/soak-wifi-2026-12-12.md`) with a memory hog running, so that page cache and
  skbs really land above 16 MB.
- U-Boot `mtest` is built in (UB `configs/espressif_esp32s31_defconfig:46`) and would be the
  cleanest test (`mtest 0x51000000 0x52000000 0 1`), but U-Boot only talks on UART0, which
  this board does not bring to USB. Only with an adapter on the TX and RX pads.

Reverting step 1 is writing the previous device tree back to `0x300000`.

## A.6 Risks and visibility

| Failure | How it shows | Recovery |
|---|---|---|
| Upper 16 MB not mapped or not present, 32 MB device tree flashed | ROM banner on USB up to `entry 0x2f040000`, then silence. The kernel hangs in early memory setup, long before `ttyGS1` exists (emulator: right after the `sbi0` boot console line, which goes to UART0) | Write the old device tree to `0x300000`. esptool's own reset into download mode may still work, because the kernel has not touched the USB Serial/JTAG block yet; if not, BOOT plus RESET by hand. Step 0 exists to make this case not happen. |
| Upper half aliases the lower half | Step 0.1 shows equal values. If missed: random crashes as soon as memory use passes 16 MB | Same |
| Marginal bits or timing in the upper half | Pattern test failures, or sporadic faults under load | Same; then look at PSRAM timing in the SPL |
| An SPL change (only if step 0 says the SPL saw 16 MB) hangs | Silence after the ROM banner, with no Linux to report anything | BOOT held, reflash `spl_app.bin` at `0x2000` from the known-good build |

The first three keep every bootloader stage untouched, so Linux, when it comes up, reports
what happened. That is the reason to prefer the device-tree-only route. If the SPL must be
changed, get visibility first, as a stage of its own with a functionally unchanged SPL:

1. **UART0.** TX is GPIO58 on a castellated pad, through a 499 Ohm series resistor
   (`docs/hardware/README.md`, pin map). A 3.3 V USB-UART adapter on that pad and ground
   shows SPL, OpenSBI and U-Boot at 115200 baud with no software change at all. Needs a part
   that is not attached today and a hand to connect it. Best option when available.
2. **USB Serial/JTAG written directly from the SPL.** The ROM prints its banner on this port
   and has enumerated it before the SPL starts (`docs/logs/2026-12-11_hw-first-boot-usb-console.txt:2-8`
   was captured on the USB port). A 15-line `putc`: wait, with a bound of some tens of
   milliseconds, for `SERIAL_IN_EP_DATA_FREE` (bit 1 of `0x20391004`), write the byte to
   `0x20391000`, set `WR_DONE` (bit 0 of `0x20391004`) at each newline (IDF
   `components/soc/esp32s31/register/soc/reg_base.h:38`, `usb_serial_jtag_reg.h:16,32,36,45`).
   Called next to the existing `puts()` in `spl.c:61,77`. This is also the "early boot
   output over USB" item of `CLAUDE.md`.
3. **A breadcrumb register.** Write a stage number into `LP_SYSTEM_REG_LP_STORE0`
   (`0x2070002c`, IDF `lp_system_reg.h:216`) and read it after the next good boot with
   `echo "r 2070002c" > /proc/s31radio`. Whether the value survives the resets we use, and
   whether the ROM uses that register, is not known. Cheap, weak.
4. The WS2812 LED on GPIO60 needs a timed bit stream; not worth writing in the SPL.

---

# Part B. The radio kernel in PSRAM (non-XIP)

## B.1 What the earlier experiment did

Recorded in `docs/debugging/2026-12-11_userspace-slow-xip-icache.md` (procedure step 6 and
the measurement trap about the defconfig); the artefacts are in `src/out-nonxip`.

- Built `espressif_esp32s31_function_core_board_nonxip_defconfig` with
  `configs/nonxip-usb-console.fragment` and `BR_OUT=out-nonxip`: kernel `0f36d6c5` (no radio),
  `esp32s31_minimal` defconfig plus EXT `linux-nor-rootfs.fragment` plus the USB console
  option.
- Result: `Image` 2,394,112 bytes, packed as `fit_kernel.itb` 2,403,876 bytes; layout from
  `src/out-nonxip/images/flash_args`: SPL `0x2000`, U-Boot FIT `0x100000`, device tree
  `0x300000`, kernel FIT `0x500000`, root filesystem `0x800000` (the non-XIP layout of the
  external tree, EXT `esp32s31-layout.cfg:10-11`).
- Hand patches, visible in the build directory and nowhere else:
  - device tree: a node appended to `esp32s31-function-core-board-1.dts` in
    `src/out-nonxip/build/linux-*/`: `flash@40700000`, `compatible = "mtd-rom"`,
    `reg = <0x40700000 0x00800000>`, `linux,mtd-name = "rootfs"` (flash `0x800000` is
    `0x40700000` because the SPL maps flash from `0x100000`);
  - kernel `.config` lines 372-375: `CONFIG_CMDLINE="... root=mtd:rootfs rootfstype=cramfs ro
    swiotlb=128 profile=6"` with `CONFIG_CMDLINE_FORCE=y`;
  - kernel `.config` lines 798, 806-808, 1606-1608: `MTD_ROM`, `MTD_PHYSMAP`,
    `MTD_PHYSMAP_OF`, `CRAMFS`, `CRAMFS_MTD`, which neither the minimal defconfig nor the
    fragment sets.
- The cramfs that was written to `0x800000` is not in `src/out-nonxip/images` (only the
  build's own `rootfs.jffs2` is). It cannot be reconstructed from the tree.
- The kernel was 2.4 MB, so the copy never reached `0x50300000` and `0x50400000`, where the
  SPL had put U-Boot's device tree and U-Boot. The radio kernel is 5.4 MB and does (B.2).

What Espressif's non-XIP defconfig expects and the published kernel lacks:

- EXT `linux-nor-rootfs.fragment:4-11` turns XIP off and asks for `MTD_SPI_NOR`, `SPI`,
  `CONFIG_SPI_ESP_MSPI`, `JFFS2_FS`; the defconfig builds an 8 MiB JFFS2 image
  (EXT `configs/espressif_esp32s31_function_core_board_nonxip_defconfig:28-31`); U-Boot's FIT
  path passes `root=mtd:rootfs rootfstype=jffs2 rw` (UB `include/configs/esp32s31.h:26-27,33-34`).
- So the driver is wanted for the **root filesystem only**: a writable JFFS2 on the flash,
  reached through the command controller. The kernel and its device tree do not need it;
  U-Boot reads them from the mapped window.
- `CONFIG_SPI_ESP_MSPI` does not exist in `src/linux` (`git grep SPI_ESP_MSPI` on
  `esp32s31-zero/v6.18` finds nothing), and no device tree in
  `arch/riscv/boot/dts/espressif/` has a flash controller node. Kconfig drops the unknown
  symbol silently, the kernel has no MTD device called `rootfs`, and it panics at mount.
  The packaging script only checks for the root filesystem node when overlays are used
  (EXT `post-image.sh:88-113`), which this defconfig does not, so the build succeeds.

## B.2 Boot flow of a non-XIP image

Same flash contents as today below `0x500000`:

1. ROM loads the SPL from flash `0x2000` to SRAM `0x2f040000`.
2. SPL maps flash and PSRAM (part A), loads the FIT at `0x40000000` (flash `0x100000`):
   OpenSBI to `0x2F000000`, U-Boot to `0x50400000`, U-Boot's device tree to `0x50300000`
   (UB `arch/riscv/dts/esp32s31-u-boot.dtsi:21-58`, `configs/espressif_esp32s31_defconfig:4,19`).
3. OpenSBI, then U-Boot, which relocates itself and its device tree into SRAM.
4. `CONFIG_BOOTCOMMAND="run norboot"` (`defconfig:26`). `norboot` is
   `if iminfo ${kernel_addr}; then run fitboot; else run xipboot; fi` with
   `kernel_addr=0x40400000` (UB `include/configs/esp32s31.h:24,33-38`). **The same U-Boot
   boots both kinds of image; which one is decided by what is in the slot at flash
   `0x500000`.**
5. `fitboot`: `setenv bootargs ${bootargsnor}; bootm ${kernel_addr}#conf-1`.
   - The FIT is made by BSP `tools/gen_fit_kernel.sh:222-265`: `kernel-1` with
     `load = entry = 0x50000000` (BSP `esp32s31-layout.cfg:22-23`), `fdt-1` with
     `load = 0x50F00000`, data external (`mkimage -E`), no hash nodes.
   - Not compressed. The script would mark a `.gz` kernel as gzip (`:99-108`), but this
     U-Boot is built without gzip, LZMA, LZ4 and zstd (`defconfig:47-49,60`). Compression
     needs a U-Boot rebuild and would trade flash read time for decompression time.
   - U-Boot copies the kernel from the mapped flash to `0x50000000`, copies the device tree
     to `0x50F00000`, then moves it to the top of the `bootm` area (`0x50ffa000`).
   - **The device tree comes from inside the FIT.** The one at flash `0x300000` is not used
     on this path. It can stay there for the way back to XIP.
6. Linux starts at `0x50000000`; `PAGE_OFFSET 0xc0000000` maps there
   (LNX `arch/riscv/mm/init.c:1176-1178`).

Copy time: the non-XIP radio `Image` is 5,363,976 bytes (5.12 MiB). At the measured 41.45 ms
per MiB of mapped flash read in QIO at 80 MHz (`docs/debugging/2026-12-11_slow-boot-flash-dio.md`,
evidence table) the flash side is 0.21 s. The PSRAM write side and U-Boot's own overhead are
not measured; expect 0.25 to 0.5 s in total, against the 2 s autoboot countdown that is still
there.

Checked in the emulator with the unmodified `u-boot.itb` and SPL of the radio image
(`src/ref/psram/emu/nonxip2-16m.log`):

```
## Checking Image at 40400000 ...
   FIT image found
     Data Size:    5363976 Bytes = 5.1 MiB
     Load Address: 0x50000000
     Entry Point:  0x50000000
   Loading fdt from 0x4091dc04 to 0x50f00000
   Loading Kernel Image to 50000000
   Loading Device Tree to 50ffa000, end 50fff628 ... OK
[    0.000000] Kernel command line: earlycon=sbi console=ttyS0 console=ttyGS1 root=mtd:rootfs rootfstype=cramfs ro swiotlb=128
[    0.037158] Memory: 8840K/16384K available (4096K kernel code, 323K rwdata, 611K rodata, 202K init, 197K bss, 7136K reserved, 0K cma-reserved)
[    6.774704] s31radio: cfg80211: wlan0 registered on phy0, station address from eFuse
[    6.778733] s31radio: hci: hci0 registered
[    6.783547] VFS: Mounted root (cramfs filesystem) readonly on device 31:0.
[    6.787148] Run /sbin/init as init process
```

The copy runs over `0x50300000` and `0x50400000`. That works because U-Boot
has relocated by then; the emulator run is the evidence, the earlier hardware experiment
did not cover it.

## B.3 What must change for the radio port

Checked by building it: the radio kernel build directory (`src/out-radio/build/linux-*`,
including `esp32s31-radio-payload.o_shipped`) was copied to `src/ref/psram/linux-nonxip` and
rebuilt with `CONFIG_XIP_KERNEL` off. It compiles and links with no orphan-section or other
linker warning, and boots in the emulator up to the shell with `wlan0` and `hci0` registered
(the emulator has no radio; this shows the driver's init path, not the radio).

| Concern | Finding |
|---|---|
| Payload text lands in PSRAM | Fine. The payload is ordinary kernel text and data (`tools/radio-payload/sections.lds`: everything is coalesced into `.text`, `.rodata`, `.data`, `.bss`). Its code sees kernel virtual addresses (`0xc0...`) in both kernels; only the physical backing changes from flash to PSRAM. |
| Anything that assumes flash addresses | Nothing found. `grep` for `xip`, `flash`, `0x4.......`, `_stext`, `virt_to_phys`, `__pa` in `drivers/platform/espressif/` finds only SRAM addresses and `ioremap` of peripherals. |
| `sections.lds` | No change. Its comment about orphan sections and XIP load addresses stays true as a precaution. With XIP off the kernel enables orphan warnings (`CONFIG_LD_ORPHAN_WARN=y` appears in the non-XIP `.config`); none were emitted. |
| Identity megapages | They do **not** map flash. The six windows are peripherals, the cache registers, internal SRAM and the mask ROM (LNX `esp32s31_radio_map.h:21-31`). The libraries' read-only data is reached through the kernel mapping like any kernel rodata. Nothing to change. |
| Bluetooth broker self-check | Unaffected. The check wants RAM tables and their functions in `0x2F000000..0x2F3FFFFF` (`docs/debugging/2026-12-12_bt-broker-selfcheck-internal-ram.md`); kernel addresses fail it whether the text is in flash or in PSRAM, and it is already replaced at compile time. |
| SRAM radio heap `0x2f050000..0x2f070000`, scratch areas above | Unaffected (LNX `esp32s31-radio-osal.c:63-70`, `esp32s31-radio.c:81-87`). U-Boot runs from the same SRAM in both boot flows and is gone before Linux uses it. |
| Snapshot and restore of the payload's data | Same symbols, same code (LNX `esp32s31-radio.c:97-98,212-214,1266-1267`). |
| Kernel text is now writable | With the XIP kernel a stray write into text or rodata faulted (flash is read-only). The non-XIP configuration has `CONFIG_STRICT_KERNEL_RWX` off (EXT `linux-nor-rootfs.fragment:3`), and the section header of `.rodata` is writable in the non-XIP `vmlinux`. A latent write of that kind in the libraries would now go unnoticed instead of faulting. No such write is known. |
| Alternatives | `RISCV_ALTERNATIVE` becomes selected (LNX `arch/riscv/Kconfig:215`) and patches kernel text at boot. The payload has no alternative entries. |
| Interrupt paths | The radio interrupt handlers and the libraries' "IRAM" code (which `sections.lds` already folds into `.text`) now miss into PSRAM (80 MB/s sequential) instead of flash (25 MB/s). Expected to help latency and throughput; to be measured (section D). |
| Flash writes later | This is configuration (b) of `docs/storage/flash-driver-design.md` section 2: no kernel code in flash, only the cramfs reads remain. |

**Kernel configuration differences.** Espressif's two defconfigs both start from
`esp32s31_minimal_defconfig` (which has `CONFIG_XIP_KERNEL=y`, LNX
`arch/riscv/configs/esp32s31_minimal_defconfig:19-20`):

| | XIP (`..._1_xip_nor_defconfig:23-29`) | non-XIP (`..._nonxip_defconfig:22-27`) |
|---|---|---|
| Fragments | `linux-xip-cramfs.fragment`, board `.config`, `test-generic.config` | `linux-nor-rootfs.fragment` only |
| Image target | `xipImage` | `Image` |
| Device tree overlay | `test-generic` (the root filesystem node) | none |
| Root | cramfs, `MTD_ROM`, `MTD_PHYSMAP_OF` | JFFS2, `MTD_SPI_NOR`, `SPI_ESP_MSPI` |
| Also | | `I2C`, `MEDIA_SUPPORT`, `MMC` switched off |

For the radio image the right base is the XIP one with XIP switched off, not Espressif's
non-XIP fragment. Turning `CONFIG_XIP_KERNEL` off in the radio `.config` and running
`olddefconfig` changes, besides the intended options (diff of `src/ref/psram/radio-xip.config`
against `radio-nonxip-v1.config`):

- `RISCV_ALTERNATIVE=y` and with it the ISA options that depend on it: `ZAWRS`, `ZACAS`,
  `ZBB`, `ZBC`, `ZBKB`, `ZICBOM`, `ZICBOZ`, `ZICBOP`. The CPU has none of them; they only add
  detection code.
- `RISCV_ISA_ZICBOM` selects `DMA_DIRECT_REMAP` (LNX `arch/riscv/Kconfig:819-825`), which
  conflicts with the `DMA_GLOBAL_POOL` that the S31 cache driver selects (Kconfig prints
  "unmet direct dependencies detected for DMA_GLOBAL_POOL") and adds a 128 KiB atomic DMA
  pool at boot ("DMA: preallocated 128 KiB GFP_KERNEL pool"). Switch `ZICBOM` off to keep
  the DMA setup identical to the XIP kernel.
- `EFI=y`, `DMI=y`, `EFI_STUB` and friends. Dead weight here; switch `EFI` off.
- `FUNCTION_ALIGNMENT=4` (was 0), `KERNEL_GZIP` selected but unused for `Image`.
- Memory model stays `SPARSEMEM`.

Proposed fragment, replacing `linux-xip-cramfs.fragment` in the list (new file
`board/radio/linux-nonxip-cramfs.fragment`):

```
# Non-XIP kernel in PSRAM, read-only cramfs root still mapped from flash.
CONFIG_PHYS_RAM_BASE_FIXED=y
CONFIG_PHYS_RAM_BASE=0x50000000
# CONFIG_XIP_KERNEL is not set
# CONFIG_STRICT_KERNEL_RWX is not set
# CONFIG_EFI is not set
# CONFIG_RISCV_ISA_ZICBOM is not set
CONFIG_MTD=y
CONFIG_MTD_ROM=y
CONFIG_MTD_PHYSMAP=y
CONFIG_MTD_PHYSMAP_OF=y
CONFIG_CRAMFS=y
CONFIG_CRAMFS_MTD=y
# U-Boot's FIT path passes "rootfstype=jffs2 rw" (bootargsnor). Until the U-Boot
# environment is changed, the kernel carries its own command line.
CONFIG_CMDLINE="earlycon=sbi console=ttyS0 console=ttyGS1 root=mtd:rootfs rootfstype=cramfs ro swiotlb=128"
CONFIG_CMDLINE_FORCE=y
```

This exact set (as `scripts/config` edits) is what `src/ref/psram/linux-nonxip/.config` holds
and what the second emulator run used.

## B.4 Memory: 16 MB against 32 MB

From `size` and `System.map` of the two builds of the same sources and payload:

| | XIP radio kernel (`src/out-radio/build/linux-*/vmlinux`) | Non-XIP (`src/ref/psram/linux-nonxip/vmlinux`, proposed fragment) |
|---|---|---|
| `size`: text / data / bss | 4,939,854 / 384,762 / 197,928 | 4,352,024 / 998,024 / 201,569 (rodata counts as data here) |
| Image file | `xipImage` 5,572,364 | `Image` 5,363,976 |
| In flash, executed in place | `_xiprom.._exiprom` = `0x4C0A2C` = 4,983,340 bytes | none |
| In RAM | `_sdata.._end` = `0xc0800000..0xc0890000` = 576 KiB | `_start.._end` = `0xc0000000..0xc054f528`, 5,440 KiB |
| Freed after boot | 24 KiB (init data; init text is in flash) | 202 KiB |
| `Memory:` line, 16 MB (emulator) | 13704K/16384K, 2272K reserved (board: 13712K, `docs/logs/2026-12-12_hw-radio-stage6b-hci-dev.txt:110`) | 8840K/16384K, 7136K reserved |
| `Memory:` line, 32 MB (emulator) | 30060K/32768K | 25196K/32768K |

Cost of non-XIP: 13704 - 8840 = 4864 KiB at the `Memory:` line, about 4.6 MiB after init
memory is freed (178 KiB more is returned than with XIP).

What is left for user space. On the board today (XIP, 16 MB) the radio image has MemTotal
14144 kB and, with Wi-Fi joined and Bluetooth up, MemFree about 9.2 to 9.8 MB
(`docs/radio/soak-wifi-2026-12-12.md`: 9260 kB; `docs/logs/2026-12-12_hw-radio-stage6b-hci-dev.txt:217-227`).
So about 4.9 MB is in use by kernel allocations, user space and page cache. Applying the
same use to the other three cases (prediction, not measurement):

| Case | Available at boot | Expected free with both radios up |
|---|---|---|
| XIP, 16 MB (today, measured) | 13.4 MB | 9.2 to 9.8 MB |
| Non-XIP, 16 MB | 8.6 MB | about 4 MB |
| XIP, 32 MB | 29.4 MB | about 25 MB |
| Non-XIP, 32 MB | 24.6 MB | about 20 MB |
| Non-XIP, 32 MB, root image held in RAM (B.5) | | about 17 MB (cramfs image in RAM) or about 15 MB (initramfs) |

Non-XIP at 16 MB fits and boots, but 4 MB free is thin for a system that already showed its
128 KiB radio heap overflowing into `kmalloc` under traffic. It is acceptable as a test
stage, not as the image to keep.

## B.5 Root filesystem once the kernel is not XIP

| Option | What it takes | RAM | Boot time | Flash writes afterwards |
|---|---|---|---|---|
| **1. cramfs mapped from flash, `mtd-rom` node** (what the experiment did) | Nothing new for the radio image: the node `flash@40b00000`, 4 MiB, already comes from the `test-generic` overlay (LNX `esp32s31-function-core-board-1-test-generic.dtso:18-25`) and the layout does not move | none; file pages are evictable page cache | none added | Configuration (b): kernel and interrupts no longer depend on flash, but cramfs reads go straight to the mapping (`cramfs_direct_read`, LNX `fs/cramfs/inode.c:262`) and must be held off during an erase or program. |
| 2a. initramfs unpacked at boot | `rootfs.cpio.gz` in the FIT or appended; `BLK_DEV_INITRD` and the decompressors are already on in the radio `.config` | the whole tree, not evictable: `rootfs.cpio` is 5,618,688 bytes today | read 2.99 MB from flash (about 0.12 s) plus inflate and unpack, not measured | Configuration (c): nothing reads flash after boot. The standard `spi-nor` stack becomes usable. The root is writable but volatile. |
| 2b. cramfs image copied to RAM | U-Boot copies `rootfs.cramfs` to reserved PSRAM (needs a load step in the boot command, so a U-Boot change), `MTD_PHRAM` or an `mtd-ram` node over it | 3.26 MB image plus page cache for what is in use | read 3.26 MB (about 0.13 s) | Also (c). Keeps the read-only root and the build as they are. |
| 3. squashfs or cramfs through a flash driver (block reads over the command controller) | The `spi-mem` driver that does not exist yet | none | none | Depends on that driver; every read is a command transaction, slow, and reads compete with writes on one controller. |

Recommendation:

- **First step: option 1.** It is what the emulator run above already does, it needs no
  bootloader change, and it isolates one variable (where kernel text lives) for the
  benchmarks.
- **Eventual target: option 2b or 2a on 32 MB**, chosen when the flash write work starts.
  It turns the storage problem into configuration (c) of the flash design, the only one
  where the stock Linux `spi-nor` stack applies and where the radio does not have to stop
  for a write. 2a needs no U-Boot change (the initramfs can ride in the kernel FIT as a
  ramdisk image, or be linked into the kernel); 2b is cheaper in RAM. Option 3 is not worth
  pursuing on this hardware.

## B.6 Flash layout

| Slot | Standard layout (BSP `esp32s31-layout.cfg:33-38,50-55`), used by the radio image | Espressif non-XIP layout (EXT `esp32s31-layout.cfg:10-11`) |
|---|---|---|
| SPL | `0x002000` | same |
| U-Boot FIT | `0x100000` | same |
| Device tree | `0x300000` | same (unused on the FIT path) |
| Kernel | `0x500000`, 7 MiB slot | `0x500000`, **3 MiB** slot |
| Root | `0xC00000`, 4 MiB inside the mapped 16 MB (cramfs 3.26 MB) | `0x800000`, 8 MiB (JFFS2) |

- The non-XIP radio kernel FIT is 5,374,512 bytes. It does not fit Espressif's non-XIP
  layout and fits the standard one (7,340,032 bytes) with 1.9 MB to spare. **Keep the standard layout.**
- With the standard layout the root filesystem node, its address (`0x40b00000`) and the
  cramfs slot are exactly what the XIP radio image has.
- **SPL and U-Boot do not need to be reflashed.** The boot command is the same for both
  layouts and both kernel kinds (`norboot`, UB `include/configs/esp32s31.h:33-38`, compiled
  into U-Boot; the environment is "nowhere", so there is nothing stored on flash to edit).
  The layout only enters through the fixed addresses `kernel_addr=0x40400000` and
  `fdt_addr=0x40200000`, equal in both.
- The one thing the compiled-in environment gets wrong for us is `bootargsnor` (JFFS2,
  read-write), which is why the kernel carries a forced command line. Changing the
  environment instead (a `bootargs` for FIT plus cramfs) means rebuilding and reflashing
  `u-boot.itb` at `0x100000`, a step with no console if it fails. Not needed; defer it to
  the next time U-Boot is rebuilt for another reason.
- Going from XIP to non-XIP and back is one write to `0x500000` (`fit_kernel.itb` or
  `xipImage`). Keep the device tree at `0x300000` current so that the way back needs
  nothing else.

## B.7 Changes in this repository

| File | Now | Change |
|---|---|---|
| `board/radio/linux-nonxip-cramfs.fragment` | does not exist | the fragment of B.3 |
| `configs/radio-nonxip-usb-console.fragment` | does not exist | copy of `radio-xip-usb-console.fragment` with: the new fragment in place of `linux-xip-cramfs.fragment`; `BR2_LINUX_KERNEL_IMAGE_TARGET_NAME="Image"`; `BR2_PACKAGE_HOST_UBOOT_TOOLS=y` and `BR2_PACKAGE_HOST_UBOOT_TOOLS_FIT_SUPPORT=y` (the XIP output has no `mkimage`; the scratch build borrowed the one in `src/out-nonxip/host/bin`); `BR2_ROOTFS_POST_IMAGE_SCRIPT` pointing at the script below |
| `board/radio/post-image-nonxip.sh` | does not exist | needed because EXT `post-image.sh:124-131` pairs `Image` with `rootfs.jffs2` and has no other choice. Ours: merge the overlay into the device tree (as `post-image.sh:97-113`), `gen_spl_img.sh`, `gen_fit_kernel.sh -c <layout> -k Image -d <dtb> -O fit_kernel.itb`, `gen_nor_image.sh ... -k fit_kernel.itb -r rootfs.cramfs` with the standard layout |
| `tools/radio-payload/sync-kernel.sh:74,81` | checks that `images/xipImage` was rewritten | take the image name from a variable (`xipImage` or `fit_kernel.itb`) |
| `tools/radio-payload/flash-radio.sh:22` | `off xipImage` | use whichever of `xipImage` and `fit_kernel.itb` the `flash_args` of the chosen output lists |
| Build output | `src/out-radio` | a separate `BR_OUT=out-radio-nonxip`, so that the XIP image stays buildable and flashable as the fallback. About 10 to 25 GB of disk. |

No change in `src/linux` is required for B besides the device tree override of part A, and
no change in `src/u-boot`.

For a first hardware test without a third Buildroot output, the scratch method works: build
the kernel in a copy of the build directory, run `gen_fit_kernel.sh` by hand with the merged
device tree from `src/out-radio/images/`, write the result to `0x500000`.

---

# C. Staged plan

Every stage changes one thing, leaves SPL, OpenSBI and U-Boot alone, and is undone by writing
a known file back to one slot. Keep the current `src/out-radio/images` (device tree,
`xipImage`, `rootfs.cramfs`) aside as the known-good set before starting.

| Stage | Change | Written to flash | Pass criteria | Undo |
|---|---|---|---|---|
| **0** | none | nothing | PSRAM MMU entries 256..511 valid; upper half reads differ from lower half; pattern test of `0x51000000..0x52000000` through `/dev/mem` clean (A.5). The pattern tool needs a root filesystem rebuild, which is the normal radio workflow | nothing to undo |
| **1** | Linux memory node 32 MB | device tree at `0x300000` (and root filesystem for the test tool) | `Memory: ~30060K/32768K`; allocate-and-verify over 24 MB; `s31bench`, `s31bench2` unchanged; Wi-Fi scan and join, BLE scan, SSH; soak with a memory hog | old device tree |
| 1b | `MEMTEST` build | kernel at `0x500000` | early memtest reports no bad range | previous `xipImage` |
| **2** | non-XIP radio kernel, cramfs from flash, forced command line; device tree inside the FIT has the 32 MB node | `fit_kernel.itb` at `0x500000` | boots to shell on `ttyGS1`; `Memory: ~25196K/32768K`; root mounted from `mtd:rootfs`; `s31bench2` (expect the ratios of the earlier A/B: `mmap`+`munmap` 809 to about 231 us, `fork` 11.5 to 3.8 ms, `exec` 36 to 15 ms); Wi-Fi scan and join, BLE scan, SSH; soak, compared with the 2026-12-12 baseline (2.2 Mbit/s down, 1.5 up, ping average 78 ms, 778 to 1041 BLE reports per 25 s, SRAM pool peak 130704) | `xipImage` at `0x500000` |
| 3 | make it the default: third Buildroot output, scripts, `CLAUDE.md`, logs under `docs/logs/` | as stage 2, from the proper build | same tests from the reproducible build | as stage 2 |
| 4 | root filesystem in RAM (B.5, 2a or 2b), then the flash write path in configuration (c) | kernel FIT (2a) or kernel FIT and `u-boot.itb` (2b) | separate plan, with `docs/storage/flash-driver-design.md` | previous images |

If stage 0 says the SPL mapped only 16 MB: skip stage 1, do stage 2 with a 16 MB device tree
(`Memory: ~8840K/16384K`, about 4 MB free) to get the performance answer, and treat the SPL
as its own project with visibility first (A.6).

Why A before B: stage 1 is a 10 KB write that only Linux reads, its failure mode is
understood and screened by stage 0, and it removes the memory pressure that would otherwise
blur the stage 2 results (a soak at 4 MB free measures memory shortage, not kernel placement).

Which steps can leave the board without a console:

- Stage 1, if stage 0 was skipped or wrong: early kernel hang, silent on USB.
- Stage 2, if U-Boot rejects or mis-copies the FIT, or the kernel dies before `ttyGS1`
  is registered: silent on USB. U-Boot and early kernel messages
  go to UART0 only.
- Any stage that touches `u-boot.itb` or `spl_app.bin` (none above before stage 4 with 2b).

In all of them the ROM download mode still works. With the board silent, esptool's automatic
reset may or may not get in; plan for BOOT plus RESET by hand.

# D. Not determined by reading; must be measured

1. **The density code this board's PSRAM die returns**, and so whether the SPL on the board
   programs 256 or 512 MMU entries. Stage 0.
2. What an access to an invalid PSRAM MMU entry does on silicon.
3. Whether the upper 16 MB works at the SPL's timing (125 MHz, its fixed latency settings)
   as well as the lower half. The die is one part, so there is no reason for a difference,
   but it has never been addressed.
4. Whether `esp-emu` interprets the PSRAM MMU table or maps the die linearly. If the latter,
   its 32 MB run says nothing about `psram_mmu_map()`. Either way it says nothing about
   signal timing.
5. `bootm` copy time for a 5.4 MB kernel on hardware, and the effect on time-to-shell (init
   code no longer executes from flash, which may win back more than the copy costs).
6. That U-Boot on hardware survives a kernel copy across `0x50300000` and `0x50400000`.
   Shown in the emulator only.
7. Free memory after boot for the non-XIP image (the table in B.4 is arithmetic).
8. The benchmark ratios with the radio kernel. The earlier A/B used a 2.4 MB kernel; a
   5.4 MB kernel has a larger cache footprint, and the linear map covers it with two 4 MiB
   megapages instead of the XIP mapping.
9. Wi-Fi throughput, ping latency and BLE scan rate before and after (the soak's open
   question 1 names the XIP per-frame path as a candidate; this is its test).
10. Whether any library code writes to memory that was read-only under XIP (B.3). Would only
    show as a behaviour difference; a build with `STRICT_KERNEL_RWX` could be used to look,
    at the cost of 4 MiB section alignment on rv32, which was not examined.
11. Whether esptool can reset the board into download mode when the kernel has hung before
    the USB console driver loaded.
12. For A.6 option 3: whether `LP_STORE0` survives our reset types and is free.
13. Inflate and unpack time of a 3 MB initramfs on this CPU (B.5, option 2a).

# E. Scratch artefacts

All under `src/ref/psram/` (gitignored), safe to delete:

- `linux-nonxip/`: copy of the radio kernel build directory as it was on 2026-12-12
  (sources, payload object and `.config`, without objects), rebuilt non-XIP with the fragment of B.3. `radio-xip.config` is the starting
  `.config`, `radio-nonxip-v1.config` the result of only switching XIP off, `vmlinux-nonxip-v1`
  its kernel (Image 5,440,000 bytes, `Memory: 8760K/16384K`, with EFI and the atomic DMA
  pool).
- `emu/`: `zero-16m.dtb` (the radio image's merged device tree), `zero-32m.dtb` (memory node
  changed with `fdtput -t x zero-32m.dtb /memory@50000000 reg 0x50000000 0x02000000`), the
  FIT images and the logs named in A.3 and B.2.

To repeat an emulator run: copy `src/out-radio/images/s31_full_flash.bin`, write the FIT at
offset `0x500000` (or the device tree at `0x300000`) with `dd conv=notrunc`, then

```
esp-emu --chip esp32s31 --firmware <image> --psram-size 32M --console uart0 \
        --timeout 60s --exit-on "~ #" < /dev/null
```

`--console uart0` shows SPL, OpenSBI and U-Boot, which the board does not.

---

# Corrections after running on hardware (2026-12-12)

Appended after the stages were run on the board. The text above is unchanged. Record:
`docs/boot/2026-12-12_psram-32mb-and-nonxip-result.md`.

**Confirmed as written**

- Part A in full. The SPL maps 32 MB (PSRAM MMU entries 0 to 511 valid, 512 not a PSRAM
  entry), the upper half is not an alias and passes pattern tests, and the memory node is
  the only change needed. `Memory: 30060K/32768K` on the board is the emulator's figure to
  the kilobyte.
- B.2, B.6: the U-Boot on the board takes the FIT path when the kernel slot holds a FIT,
  copies the 5.36 MB kernel over `0x50300000` and `0x50400000` without harm, and the kernel
  starts from PSRAM with the forced command line and the cramfs root. No boot loader change.
  `Memory: 25196K/32768K`, as in the emulator.
- B.3's configuration fragment, B.7's file list: implemented as proposed, with one
  difference: `configs/radio-nonxip-usb-console.fragment` holds only the differences and is
  merged after the XIP fragment (`scripts/build.sh` now takes several fragments).

**Wrong**

- **Section 0, answer B, and B.3 ("The radio payload links into a non-XIP kernel without
  source changes ... Nothing to change"): the non-XIP radio kernel boots but is not usable.**
  It hangs within a few hundred `fork`/`exec` cycles and in 3 of 10 boots during init. The
  emulator run that this section relies on has no radio and did not run a workload. The
  trigger is the radio's identity windows in the page tables (B.3, row "Identity megapages":
  "Nothing to change" is the wrong conclusion, although the reason given, that they do not
  map flash, is true). Not root-caused: `docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md`.
- **C, stage 2 pass criteria and stage 3:** not reached. The board stays on the XIP kernel
  with 32 MB.
- **B.4, "Non-XIP, 32 MB: about 20 MB free with both radios up":** not measurable on a
  kernel that hangs. At the shell prompt, before any radio use, MemTotal was 25800 kB and
  free 21692 kB (XIP: 30492 and 26580).
- **A.5 step 1, "the 4 MB sequential read figure must stay at about 80 MB/s":** `s31bench`
  allocates wherever the kernel gives it memory, so it does not compare the halves. The
  comparison was made with `s31memprobe read` on fixed physical ranges: 70.0 MB/s at
  `0x50400000`, 70.4 MB/s at `0x51400000` (through `/dev/mem`; `s31bench` itself read
  78 MB/s).
- **A.4 row 3 and stage 1b (`CONFIG_MEMTEST` build):** not done. The user-space test covered
  24 of 26 MB free, 3458 of its 6144 pages in the upper half, 10 rounds.

**Open items of section D, answered**

- D.1: density 32 MB, 512 entries. D.3: no difference found between the halves.
- D.5: reset to shell prompt on the XIP kernel 5.42 to 5.65 s (five runs), of which about
  1.97 s before the kernel. The non-XIP kernel was about 1 s quicker in
  kernel time (prompt at about 2.5 s against 3.5 s) and reached the prompt 4.75 to 4.91 s
  after reset (four runs): the copy costs 0.38 s, the kernel start is 1.05 s shorter.
- D.6: survives (the text in memory equals the Image file).
- D.10: no change of behaviour was seen that points at a library writing to its own text;
  with the kernel unstable for another reason this is not a clean answer.
- D.11: esptool's default reset got into download mode every time, also with the kernel
  hung (about 30 times). An early hang before the USB driver loads did not occur, so that
  case is still unknown.
- D.2, D.4, D.9 (non-XIP side), D.12, D.13: not answered.
