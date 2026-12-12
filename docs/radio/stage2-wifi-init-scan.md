# Radio stage 2: Wi-Fi library init and scan inside the Linux kernel (2026-12-11/12)

## The question

"From kernel context, bring up ESP-IDF's Wi-Fi stack (libpp.a, libnet80211.a, libcore.a and
what they need: libphy.a, the coex lib, the ROM symbols; plus the minimum open ESP-IDF glue such
as the Wi-Fi OS adapter, phy_init, modem clock, wifi_init) far enough that a station-mode scan
completes and the kernel log prints the list of access points found (count, channel, RSSI)."
Intermediate milestones: (a) the rest of `esp_phy_enable`, (b) the payload links, (c) an OS
adapter on Linux primitives, (d) `esp_wifi_init_internal` returns ESP_OK, (e) `set_mode(STA)` +
`esp_wifi_start` return ESP_OK and WIFI_EVENT_STA_START arrives, (f) a scan completes.

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: our Linux 6.18 fork, local
branch `esp32s31-zero/radio-wip` at `234c0e025` (four commits on top of stage 1a), XIP kernel,
OpenSBI `0a3ea69`, u-boot `0144404e` (SPL and U-Boot on the board not rewritten). Libraries at
the commits ESP-IDF `2ef4b3a9` pins: esp32-wifi-lib `b24ed8ad`, esp-phy-lib `65cc4d05`,
esp-coex-lib `5c9ffdea`. Reference under plain ESP-IDF on the same board (stage 0, hours
earlier): 11 to 12 access points, RSSI -31 to -83 dBm, `esp_wifi_init` 56 ms, `esp_wifi_start`
193 ms, 49 KB / 52 KB / 55 KB of internal heap after init / start / at scan peak.

## The answer

Milestone (f) reached. Init returned ESP_OK on the first image that booted, start and scan on
the second, after one fix (the PMU strobe, below). From a fresh boot,
`echo wifi all > /proc/s31radio` initialises the Wi-Fi library, starts station mode and scans:

```
s31radio: glue: esp_wifi_init_internal 0 (0x0)
s31radio: glue: esp_wifi_set_mode(STA) 0 (0x0)
s31radio: phy_init: I (13812) phy_init: phy_version 102,c74ba24,Sep 24 2026,10:10:07
s31radio: set_intr cpu 0 source 122 num 1 prio 1
s31radio: set_intr cpu 0 source 120 num 1 prio 1
s31radio: interrupt source 122 -> irq 28 on cpu1 (affinity 0)
s31radio: interrupt source 120 -> irq 30 on cpu1 (affinity 0)
s31radio: wifi: mode : sta (xx:xx:xx:xx:xx:xx)
s31radio: event WIFI_EVENT id 2, 0 bytes, first word 00000000
s31radio: glue: esp_wifi_start 0 (0x0)
s31radio: wifi: WIFI_EVENT_STA_START received
s31radio: event WIFI_EVENT id 1, 8 bytes, first word 00000000
s31radio: glue: esp_wifi_scan_start 0 (0x0)
s31radio: wifi: scan returned 0 (0x0) after 2497 ms, 9 access points
s31radio: wifi: ap  1: channel  6 rssi  -30 auth wpa2 11bgnax ssid_len 4
s31radio: wifi: ap  2: channel  2 rssi  -44 auth wpa2 11bgnax ssid_len 6
s31radio: wifi: ap  3: channel  2 rssi  -45 auth wpa2 11bgn ssid_len 19
s31radio: wifi: ap  4: channel  1 rssi  -50 auth wpa2 11gnax ssid_len 14
s31radio: wifi: ap  5: channel 10 rssi  -61 auth wpa2 11bgnax ssid_len 6
s31radio: wifi: ap  6: channel 10 rssi  -62 auth wpa2 11bgn ssid_len 9
s31radio: wifi: ap  7: channel  6 rssi  -73 auth wpa2 11bgnax ssid_len 5
s31radio: wifi: ap  8: channel  1 rssi  -74 auth open 11bg ssid_len 11
s31radio: wifi: ap  9: channel  1 rssi  -83 auth wpa2 11bgn ssid_len 6
```

It worked in 5 of 5 fresh boots, 39 scans in total, 32 of them with user processes and fork
churn loading the radio CPU, one of them after a stop and a second start. The eight strongest entries
match the stage 0 ESP-IDF list in channel and authentication mode, with RSSI within 4 dB. Each
scan found 8 to 10 access points; ESP-IDF found 11 and 12, hours earlier. No same-hour
comparison was made, so whether that difference is the port or the evening is not determined.

What it took beyond stage 1a: a payload that links the Wi-Fi libraries with thirteen unmodified
ESP-IDF sources and about 1100 lines of our glue; about 1400 lines of OS services in the kernel
driver; identity mappings in every page table; a 7 MiB kernel slot (a different Buildroot
image, not a new layout); half of the DMA pool's SRAM for the library heap. No OpenSBI,
U-Boot or SPL change. Nothing in the Wi-Fi path needed M-mode.

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local commits, not pushed):

| Commit | Content |
|---|---|
| `5bbadf3b9` | `arch/riscv/include/asm/esp32s31_radio_map.h`, `pgalloc.h`, `pgtable.h`, `mm/init.c`, `mm/mmap.c`: the six identity megapages copied into every page table, user mappings over them refused |
| `9c027cc86` | `esp32s31.dtsi`: DMA pool `0x2f030000` size `0x40000` to `0x20000` |
| `6c5e5da1f` | `drivers/platform/espressif/`: `esp32s31-radio-osal.c` (new, OS services), `esp32s31-radio-fp.S` (new, F register save and restore), `esp32s31-radio.h` (new), `esp32s31-radio.c` (Wi-Fi commands, idempotent PMU preparation), `Kconfig`, `Makefile` |
| `234c0e025` | `wifi scan xN` |

Main repo, uncommitted:

- `tools/radio-payload/build.sh` (rewritten), `sections.lds`, `exports.txt`, `imports.txt`,
  `idf-sources.txt` (new), `idfcc.py` (new), `glue/s31_glue.c`, `glue/s31_stubs.c`,
  `glue/s31_kernel.h` (new), `kernel.config` (new), `sync-kernel.sh` (BR_OUT, config file),
  `flash-radio.sh` (new), `usertest/s31mmtest.c` (new).
- `configs/radio-xip-usb-console.fragment` (new), `scripts/console-run.py` (new).
- `docs/radio/stage2-wifi-init-scan.md` (this file),
  `docs/radio/ref/linux-radio-wip-wifi-after-scan-regs.txt`,
  `docs/logs/2026-12-11_hw-radio-stage2-wifi-scan.txt`, corrections appended to
  `stage1a-phy-in-kernel.md` and `radio-port-study.md`, status in `README.md` and `CLAUDE.md`.

How to build and run:

```
BR_OUT=out-radio BR_FRAGMENT=configs/radio-xip-usb-console.fragment \
    scripts/build.sh espressif_esp32s31_function_core_board_1_xip_nor_defconfig   # once
tools/radio-payload/build.sh
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
tools/radio-payload/flash-radio.sh <port>        # dtb, xipImage, rootfs; not SPL or U-Boot
# on the board
dmesg -n 1                                       # keep the slow console out of the timing
echo wifi all > /proc/s31radio                   # or: wifi init, wifi start, wifi scan [xN]
dmesg | grep s31radio
```

### Flash layout and image

The hello-python image has a 4 MiB kernel slot (`0x500000..0x900000`); the kernel with the
Wi-Fi payload is 4.57 MB. Instead of changing offsets, the radio image is built from the BSP's
standard XIP defconfig in a second Buildroot output directory (`src/out-radio`). That defconfig
uses the BSP's default layout: kernel slot `0x500000..0xC00000` (7 MiB), rootfs at `0xC00000`
(`flash@40b00000`, 4 MiB window, from the kernel's own `test-generic` overlay). The rootfs is
the minimal busybox cramfs (2.4 MB). Same fork commits, same U-Boot environment
(`kernel_addr=0x40400000`, `fdt_addr=0x40200000`); the kernel finds the rootfs through the
device tree. Only the device tree, kernel and rootfs were written to the board; the SPL and
U-Boot from the earlier image stay (the rebuilt ones differ in a few bytes, presumably build
dates, and were not tried).

Kernel configuration on top of the image's: `CONFIG_ESP32S31_RADIO=y` (selects
`PREEMPT_NOTIFIERS`, `GENERIC_ALLOCATOR`), `CONFIG_LOG_BUF_SHIFT=16`. Still `PREEMPT_NONE`,
`HZ=250`, no high-resolution timers.

### (b) How the payload links

`build.sh` compiles, links with `ld -r --gc-sections` from the entry points in `exports.txt`,
and fails unless every symbol a relocation still refers to is accounted for:

| Satisfied by | Count | What |
|---|---|---|
| Espressif archives | | `libcore`, `libnet80211`, `libpp`, `libphy`, `libcoexist`, and the objects of `libmesh` and `libespnow` that net80211 refers to |
| Mask ROM and peripheral addresses | 298 | every `name = 0x...` (and alias) in `esp32s31.rom*.ld` and `esp32s31.peripherals.ld` that is used becomes an absolute symbol: PHY, pp, net80211, coexist ROM code and data, ROM libc (`memcpy`, `strlen`, ...), ROM libgcc, `EFUSE`, `MODEM_SYSCON`, `MODEM_LPCON`, `HP_SYS_CLKRST` |
| Kernel imports | 47 | `s31k_*` in `imports.txt`, implemented by the driver |
| Toolchain libgcc, libm | 2 | `__fixunsdfdi`, `floor` (ilp32f multilib of ESP-IDF's riscv32-esp-elf) |
| ESP-IDF sources compiled unmodified, by path, from `~/esp/s31-master` | 13 files | `modem_clock.c`, `modem_clock_impl.c`, `modem_clock_hal.c`, `periph_ctrl.c`, `phy_init.c`, `phy_common.c`, `phy_init_data.c`, `esp_wifi_regulatory.c`, `ftm_load_calibration.c` (with FTM defined, for 24 calibration constants the libraries refer to), and for the RSN information element parser `esp_wpa_main.c`, `wpa_ie.c`, `wpa_common.c`, `wpa.c` (only what the two parse wrappers reach survives the link) |
| Our glue | 2 files | `s31_glue.c`: `g_wifi_osi_funcs`, `g_coex_adapter_funcs`, `esp_timer_*`, `esp_log`, the `*_printf` hooks, the supplicant callback table (station init succeeds, connect paths fail, IE parser real), crypto table (all entries fail), eFuse MAC, entry points `s31w_*`. `s31_stubs.c`: `malloc/free/calloc`, `sprintf/snprintf/puts`, `abort/__assert_func`, FreeRTOS critical sections, `_lock_*`, NVS (not initialised), sleep retention (off), `esp_clk_tree_manage_src` (no-op), `esp_wifi_connect` (fails), mesh and event loop hooks |

The ESP-IDF sources are compiled by `idfcc.py` with the include paths and defines an ESP-IDF
build of `tools/idf-radio-ref` recorded in `compile_commands.json`, but with plain
`-march=rv32imafc_zicsr_zifencei -mabi=ilp32f` instead of ESP-IDF's
`rv32imafcb_..._zcmt_zcmp_xesploop_xespv2p2`: nothing saves hardware-loop or vector state in
the kernel. No ESP-IDF source was copied or adapted.

Size: payload text 525372, data 7080, bss 18237 bytes. vmlinux text 3978056, data 370794,
bss 183120. xipImage 4572940 bytes (3782284 without the radio and with the 16 KiB log
buffer). `.wifi*iram`/`.coexiram` (the code ESP-IDF keeps in RAM) executes in place from
flash here.

### (c) OS adapter

All 47 imports take integers and pointers only. Tick = 10 ms.

| Adapter group | Linux implementation (`esp32s31-radio-osal.c`) |
|---|---|
| Tasks | `kthread`, bound to CPU 1, `SCHED_FIFO` low, body run on its own kmalloc stack (16 KiB or twice the request; the Wi-Fi task asks for 6656 bytes) through `s31r_call_on_stack`. Self-delete exits the thread; deleting another task is not implemented |
| Semaphores | spinlock, counter, wait queue; give works from interrupt handlers. Per-thread semaphore kept in the task structure |
| Mutexes | `struct mutex` plus owner and depth (recursive) |
| Queues | ring buffer, spinlock, two wait queues; send to back or front, from interrupt handlers too |
| Event groups | bits, spinlock, wait queue |
| Timers (`ETSTimer`, `esp_timer`) | one `hrtimer` each; expiry puts the timer on a list and a radio kernel thread runs the callback, as ESP-IDF's timer task does |
| malloc | `gen_pool` over internal SRAM `0x2f050000..0x2f070000`; requests that do not insist on internal memory fall back to `kmalloc` when the pool is full (never happened) |
| Critical sections | one global nesting lock with interrupts off |
| `_is_from_isr` | true in interrupt context and with interrupts off, like ESP-IDF's "cannot yield" |
| Interrupts | `_set_intr(cpu, source, num, prio)` and `_set_isr(num, fn, arg)` are recorded; each source becomes a Linux interrupt through the interrupt matrix irqchip (`irq_create_fwspec_mapping` on `esp,esp32s31-intmtx`, level high, `IRQF_NO_AUTOEN`, affinity CPU 1); `_ints_on/_ints_off` enable and disable them. Wi-Fi routes sources 122 and 120 to the same number. `INTMTX_MAX_SRC` (127) did not need raising |
| Events | `_event_post` logs the id and wakes waiters in the driver |
| Time, random, log | `ktime_get`, `get_random_*`, `printk` with `%p` rewritten to `%x` and hardware addresses blanked |
| PHY, clocks | ESP-IDF's own `esp_phy_enable/disable`, `wifi_module_enable`, `modem_clock_module_mac_reset` |
| NVS, sleep retention, PM locks | absent: `nvs_enable = 0`, stubs |

### Design decisions asked for

**Identity mappings.** Implemented as GrieferPig does: the six PGD entries (`0x20000000`,
`0x20400000`, `0x20800000`, `0x2c000000`, `0x2f000000`, `0x2f800000`) are created in
`swapper_pg_dir` and copied into every page table in `pgd_alloc()`. They are supervisor-only
leaves. User mappings over them are refused in `__get_unmapped_area()`: once for the address
the caller asks for (fixed or hint) through `arch_mmap_check`, once more for the address mm
picked. Radio kernel threads no longer adopt `init_mm`. Verified by `s31mmtest` (below) and by
1085 radio interrupts that arrived in user mode while short-lived processes were being created
on that CPU. `brk`, `mremap` and stack growth go through the same function in this kernel
(source reading); they were not tested.

**F registers.** The kernel stays soft-float and never touches F registers: in vmlinux the only
functions with F instructions are the payload's, our two save/restore helpers and the
kernel's dormant FPU helpers (`__fstate_save/restore`, `get/put_f32/f64_reg`), which need an
`f` in the device tree ISA string to be reached. User processes cannot use F: an F
instruction in user mode raises SIGILL (tested), and none of the 1085 interrupted user
contexts had `sstatus.FS` on. So the driver owns the F state:

- each radio thread has a 33-word area; a preempt notifier saves f0..f31 and fcsr and turns FS
  off when the thread is switched out, restores and turns FS on when it is switched in;
- each radio interrupt handler call is bracketed by a full save and restore into a per-CPU
  area, with FS set to Initial for the handler and off afterwards.

How much this is exercised: of 3702 switches out of radio threads, one found FS Dirty; no
interrupt handler left FS Dirty in 1803 calls. The libraries barely use F in init and scan
(the F code is in beacon timing statistics, rate tables, FTM). The mechanism is in place and
harmless; it has not been stressed by code that really computes in F.

**SRAM.** Measured, not taken from the study. Use: 30240 bytes after init, 32240 after start,
36560 peak during a scan, 0 kmalloc fallbacks, out of a 131072-byte pool. ESP-IDF's 49/52/55 KB
include task stacks and allocations made by ESP-IDF code we do not run; our stacks are kernel
memory (PSRAM): timer thread 32 KiB, Wi-Fi task 16 KiB, command thread 32 KiB. What I changed:
the DMA pool from 256 KiB to 128 KiB (`0x2f030000..0x2f050000`), the pool's upper half is the
radio heap. A 64 KiB heap would have been enough for this stage. The study's "about 100 K
free" was wrong, see the correction in `radio-port-study.md`: computed from the OpenSBI source,
its stacks and heap reach `0x2f02f000`, which leaves 4 KiB below the DMA pool; the only free
block was `0x2f070000..0x2f07a600` (42 KiB, where stage 1a put its scratch areas).

**Kernel real-time behaviour.** No evidence of trouble for a scan: `PREEMPT_NONE`, `HZ=250`,
jiffy-resolution timers, library hot code executing from flash. Longest interrupt handler
532 us. Scan duration 2467 to 2536 ms in all 39 scans, idle or loaded.

## Procedure

1. Trial link of the five archives with `--gc-sections` and the public API as roots: lists the
   non-ROM imports (about 25 names plus 24 FTM constants and 14 mesh hooks) and the size (502 KB text).
   This decided the approach: our own adapter against `wifi_osi_funcs_t`, unmodified ESP-IDF
   sources only where their own imports are few (checked per object with `nm -u`).
2. Read the ROM ELF for what the libraries call directly: `ets_delay_us` counts cycles against
   `s_ticks_per_us` at `0x2f07fa2c` (found 40 on the board, CPU runs at 320 MHz), ROM data and
   stack ranges for the SRAM pool limits.
3. Compute the SRAM really free: OpenSBI `fw_base.S` (stacks and heap after `_fw_end`),
   `heap-size` in the U-Boot device tree, kernel `reserved-memory`.
4. Build a second image with the standard layout, confirm it boots before any radio command.
5. One step per command, console quiet, kernel log read back afterwards: `phyen` (a),
   `wifi init` (d), `wifi start` (e), `wifi scan` (f). Register lines after each step for
   comparison with the stage 0 and stage 1a captures.
6. After the first success: fix what the log showed was wrong although it worked (only one of
   two sources hooked, authentication mode `wep`, PMU strobe), then repeat from fresh boots.
7. Controls: `s31mmtest` (mapping refusal, user faults, SIGILL on F, fork), `s31mmtest spin`
   as load on the radio CPU during scans, md5sum of flash-backed files before and after,
   counters in the driver for interrupted user contexts and FS state, full register dump twice
   against the ESP-IDF after-scan capture, stage 1a commands on a fresh boot as regression.

## Evidence

Raw captures: `docs/logs/2026-12-11_hw-radio-stage2-wifi-scan.txt` (driver log lines; the
unfiltered console logs are in `out/stage2/`, not in git).

Milestone (a), `phyen`, ESP-IDF's `esp_phy_enable()` from `phy_init.c` (clock enable,
`register_chipv7_phy`, PLL tracking timer, module disable, modem flag, `phy_track_pll`):

```
s31radio: phyen: s_ticks_per_us (rom) 40
s31radio: phy_init: I (32738) phy_init: phy_version 102,c74ba24,Sep 24 2026,10:10:07
s31radio: phy_init: W (32738) phy_init: failed to load RF calibration data (0x1101), falling back to full calibration
s31radio: phyen: esp_phy_enable returned after 92460 us
s31radio: phyen: modem_conf=0000001d syscon clk_conf=00201002 clk_conf1=0038e080 power_st=64646400
s31radio: phyen: after: ana_pll_ctrl0=0000074d rf_pwc=ffff0000 wifi_bb_cfg=10003802 i2c_ana_mst[0]=002f0669
```

These are the values of ESP-IDF's `phy_enabled` capture (`modem_syscon+0x04 = 00201002`,
`+0x14 = 0038e080`, `+0x0c = 64646400`, `hp_sys_clkrst+0x1e0 = 0000001d`), now produced by
ESP-IDF's modem clock code instead of the hand-written register writes of stage 1a.

Scan lists, ESP-IDF stage 0 against Linux (final boot), strongest first:

| ESP-IDF channel, RSSI, auth | Linux channel, RSSI, auth |
|---|---|
| 6, -31, WPA2 | 6, -30, wpa2 |
| 2, -44, WPA2 | 2, -44, wpa2 |
| 2, -44, WPA2 | 2, -45, wpa2 |
| 1, -46, WPA2 | 1, -50, wpa2 |
| 10, -58, WPA2 | 10, -61, wpa2 |
| 10, -62, WPA2 | 10, -62, wpa2 |
| 6, -72, WPA2 | 6, -73, wpa2 |
| 1, -76, open | 1, -74, open |
| 6, -82, WPA2 | 1, -83, wpa2 |
| not shown, -83 | |

Access points per scan, 39 scans: 8 (23 times), 9 (11 times), 10 (5 times). ESP-IDF: 12
(stage 0), 11 (reference app).

Timing and memory:

| | ESP-IDF | Linux |
|---|---|---|
| init | 55.7 ms | 33 ms (`wifi init` log span) |
| start, with full PHY calibration | 193 ms | 120 ms |
| scan, all channels | about 2.5 s (log timestamps) | 2467 to 2536 ms |
| internal heap after init / start / scan peak | 49 / 52 / 55 KB | 30.2 / 32.2 / 36.6 KB of SRAM, stacks elsewhere |
| kernel boot line "Memory: available" | | 13736K/16384K (hello-python image without radio: 13964K) |

Registers after a scan (`cat /proc/s31radio`, read twice, identical; saved as
`ref/linux-radio-wip-wifi-after-scan-regs.txt`) against ESP-IDF's `after_scan`: `modem_syscon`
16 of 16 and `modem_lpcon` 16 of 16 equal. Still different: `pmu` 50 of 136, `hp_sys_clkrst`
21 of 96, `hp_alive_sys` 9 of 16, `lp_aon_clkrst` 3 of 24 (boot chain differences already
listed in stage 0, none needed for a scan).

Under load (`s31mmtest spin` on CPU 1: user-mode arithmetic and a fork every few
milliseconds), 25 scans in one run:

```
s31radio: stat: sram pool 131072 bytes, used 32240, peak 36560, allocs 1616, misses 0; kmalloc overflow 0 allocs, 0 bytes live
s31radio: stat: interrupt 1 source 122 irq 28 on count 0
s31radio: stat: interrupt 1 source 120 irq 30 on count 1803
s31radio: stat: handlers: longest 494 us, interrupted user mode 1085 times (0 with FS on), left FS dirty 0 times
s31radio: stat: task switches out of radio tasks 3702, with FS dirty 1
```

`md5sum /bin/busybox` identical before and after; `s31mmtest` afterwards: 0 failures.

`s31mmtest` (27 checks): `MAP_FIXED` at, and across the end of, each of the six windows
refused with ENOMEM; a hint inside a window refused; a user read inside each window gives
SIGSEGV; mapping just below the first window works; an F instruction gives SIGILL; 40 forked
children fault and exit cleanly.

Stop and start again: `esp_wifi_stop 0`, WIFI_EVENT id 3, `esp_wifi_start 0`, STA_START, scan
9 access points.

## Measured and REJECTED (do not retry)

- "About 48 K of SRAM is free at `0x2F024000..0x2F030000`" (the study). OpenSBI puts two 8 KiB
  hart stacks and a `0x7000` heap after `_fw_end`: used up to `0x2f02f000`. From source and the
  device tree, not probed on the board.
- "The PMU preparation of stage 1a can be run again." The `UPDATE_DIG_ICG_SWITCH` strobe
  toggles the latched switch: `clk_state0` went `91580002` to `91480002` on the second write
  and back on the third. With the switch off the next baseband access hangs the CPU
  (stage 1a). The driver now checks `PMU_CLK_STATE0` before writing either latch.
- "Radio tasks need stacks in internal SRAM" (GrieferPig's comment). Not for init, start and
  39 scans: all stacks are kmalloc memory in PSRAM.
- "Wi-Fi needs `CONFIG_PREEMPT` and high-resolution timers" (the study expected so). Not for a
  scan: neither is enabled.
- "`INTMTX_MAX_SRC` must be raised for Wi-Fi." Wi-Fi asks for sources 120 and 122 only.
- "ROM or library code in the Wi-Fi path needs M-mode." No illegal instruction or access fault
  in any run; the libraries' interrupt setup goes through the adapter, not the CLIC.
- "The kernel slot must be enlarged by editing offsets, or debug options dropped." The BSP's
  default layout already has a 7 MiB slot; only the hello-python example shrinks it.
- "A stub that fails every information element parse is good enough for scanning." The scan
  worked (8 and 10 access points) but every protected network was reported as `wep`, with
  "Failed to parse RSN IE" per record. With ESP-IDF's parser compiled in: `wpa2`, 0 failures.
- "The second interrupt source (122, MODEM_WIFI_PWR) matters for scanning." The first two runs
  had only source 120 hooked (one handler slot per interrupt number): 8 and 10 access points.
  Hooked since; its count is 0 after 1803 MAC interrupts.
- "ESP-IDF's PLL_F160M reference counting (`esp_clk_tree`) has to be reproduced." Stubbed; the
  gate is open under our boot chain.
- "`LOG_BUF_SHIFT=17` is a cheap way to keep the whole log." It grew xipImage by 475 KB
  (the record descriptor arrays are initialised data). 16 is used.

## Measurement traps hit

- `ld -r --gc-sections` leaves undefined symbols in the symbol table that only discarded
  sections referred to. Counting `nm -u` overstates the imports (20 phantom names here).
  `build.sh` asks `objcopy --strip-unneeded` on a copy which ones relocations really use.
- ROM aliases (`esp_rom_get_reset_reason = rtc_get_reset_reason`) are not `name = 0x...`
  lines; the stage 1a sed missed them. The script now follows aliases.
- With the console quiet (`dmesg -n 1`) a running command prints nothing, so "wait until the
  board is quiet" returns at once and the next command is typed while the previous one still
  runs. `scripts/console-run.py` has explicit `wait:N` steps for that.
- `echo wifi scan x25 > /proc/s31radio` reports a write error (rc=1): the writer gives up after
  45 s while the command thread carries on. All 25 scans are in the log.
- Any command starting with `phy` armed the stage 1a hang watchdog, so `phyen` printed six
  `wd:` lines although nothing hung. Fixed.
- Access point counts move between 8 and 10 from scan to scan (the entries below -75 dBm come
  and go). Compare lists, not counts. The ESP-IDF numbers are from hours earlier.
- `stat: ... with FS dirty 1` is one event at init; it does not grow. It is not a per-scan rate.
- The first `wifi init` log line of an earlier boot showed `s_ticks_per_us 320` because
  `phyen` had already set it in that boot; from reset it is 40.
- The stock Ethernet driver prints the factory MAC address at boot. Boot captures must be
  filtered before they go anywhere public; the files under `docs/logs/` hold driver lines only.
- Library messages can contain hardware addresses (`mode : sta (...)`). The driver blanks
  anything shaped like one before it reaches the kernel log.
- Reading the log back twice: the second copy lost its first line to the marker `echo`; the
  other 159 lines were identical.

## Not determined, open

- Same-hour comparison of the scan result with ESP-IDF (needs the reference app flashed over
  the SPL and the Linux image restored). 8 to 10 here against 11 to 12 earlier.
- Whether anything was transmitted correctly. An active scan sends probe requests; nothing
  here distinguishes access points heard through probe responses from ones heard through
  beacons, and no transmit power or spectrum was measured.
- Whether the libraries' buffers may live in PSRAM: every allocation was served from SRAM.
- Whether Wi-Fi works with `s_ticks_per_us` left at 40. Stage 1a ran PHY calibration that way
  (ROM delays 8 times too short) and it returned 0; stage 2 always sets 320 first.
- The slow clock calibration value handed to the libraries is a constant for a 136 kHz clock,
  not measured. Only sleep timing uses it; power save is off (`WIFI_PS_NONE`).
- Modem sleep, sleep retention, PM locks: stubbed. After start with no connection the library
  switches the PHY off between scans (`modem_conf` back to `00000025`), and on again for each
  scan; that path works. Nothing else of power management was exercised.
- Deinit: deleting another task is not implemented, `esp_wifi_deinit` was not called.
- F state under real F load, and with radio threads on both CPUs (all are pinned to CPU 1).
- User mapping exclusion for `brk`, `mremap`, stack growth: by source reading only.
- OpenSBI's SRAM extent on the running board (not probed), and whether a 128 KiB DMA pool is
  enough for Ethernet or SD/MMC on boards that have them. On the Zero the Ethernet MAC probes
  and nothing else uses the pool.
- The 83 PMU, clock and regulator registers that still differ from ESP-IDF: effect on RF
  quality, if any.
- Calibration data is not stored: full calibration (about 90 ms) at every start.
- Performance with the libraries' RAM-resident code running from flash, under traffic.
- Country and regulatory settings are the library defaults.
- Crypto callbacks all fail and connect is disabled: stage 4 and 5 material.
- Licence question of the linked image, unchanged from the README.

## State of the board

Running Linux from `src/out-radio/images` written with `flash-radio.sh` (device tree at
`0x300000`, xipImage at `0x500000`, sha256 `05ccd3a4356d47d8...`, rootfs.cramfs at `0xC00000`),
with the SPL and U-Boot of the previous image. Minimal busybox userland, shell on the USB
console, `/usr/bin/s31mmtest` added by hand to the target directory. Reset after the last
test: the radio is idle until a `/proc/s31radio` command is given. The hello-python image is
still in `src/buildroot/output/images/s31_full_flash.bin` and can be written back with
`scripts/flash.sh`.
