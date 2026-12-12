# ESP32-S31 Wi-Fi/BT in Linux S-mode: technical map and port plan

Date: 2026-12-11. Scope: read-only study. Nothing was built, flashed or run on hardware.
Every statement below is from source reading or from `nm/size/readelf/objdump` on the
binary libraries. Items I could not establish are marked "not determined" or "unverified".

All paths are relative to `src/ref/` unless they
start with `/` or `src/`.

## 0. Sources fetched

| Directory | Repo | Commit |
|---|---|---|
| `gp-top/` | GrieferPig/esp32-s31-linux (main) | de3b7536e830 (2026-12-03) |
| `gp-docs/` | GrieferPig/esp32-s31-linux-docs (the `docs` submodule) | HEAD of main |
| `gp-firmware/` | GrieferPig/esp32-s31-linux-firmware (main) | b0bc9659e23b (2026-11-22) |
| `gp-linux/` (sparse) | GrieferPig/linux-esp32-s31, branch v6.18-esp32-s31 | 0cb2d48de55b (2026-11-30) |
| `gp-linux-extra/` | single files pulled from the same commit (arch/riscv core files) | same |
| `gp-opensbi/` | GrieferPig/opensbi-esp32-s31, branch v1.9-esp32-s31 | c8d6e92c70e9 |
| `esp-idf/` (sparse) | espressif/esp-idf master | 2ef4b3a9efb4 (2026-12-09) |
| `libs/wifi/esp32s31/` | espressif/esp32-wifi-lib | b24ed8ad3ff6 (pinned by IDF) |
| `libs/phy/esp32s31/` | espressif/esp-phy-lib | 65cc4d05b72e (pinned by IDF) |
| `libs/coex/esp32s31/` | espressif/esp-coex-lib | 5c9ffdeae3c0 (pinned by IDF) |
| `libs/bt/` | espressif/esp32s31-bt-lib | 0db451f4dd1e (pinned by IDF) |
| `analysis/` | my symbol tables (ROM symbols, import closures) | generated |
| `gp-linux-compare-files.txt` | GitHub compare, espressif/linux integration/v6.18-esp32s31 vs GrieferPig (first 300 files) | generated |

Corrections to the task brief, found while reading:

- The radio firmware source is NOT in the top repo any more. The docs still say
  `firmware/radio/` (`gp-docs/en/api-guides/radio-payload-development.md`), and the top
  README says the docs are outdated. The source is in the separate repo
  `esp32-s31-linux-firmware` (`gp-firmware/firmware/radio/`). The top repo consumes a release
  tarball of it (`gp-top/buildroot-external/configs/esp32s31_defconfig:99`,
  `fw-v0.3.1/s31-firmware-inputs.tar`).
- `drivers/platform/esp32s31-radio-wifi.c` and `-btdm.c` are 200-byte files that `#include`
  `drivers/net/wireless/espressif/esp32s31_softmac.c` (91 KB) and
  `drivers/bluetooth/hci_esp32s31.c` (17 KB). The frontends live there.
- The port is not confined to `drivers/platform`. It changes core arch code: `entry.S`
  (+365 lines), `traps.c`, `irq.c`, `process.c`, `signal.c`, `mm/init.c`, `pgalloc.h`,
  `fpu.S`, plus scheduler hooks (`include/linux/sched/s31_radio.h`,
  `kernel/sched/s31-radio-fair-server.inc`). See `gp-linux-compare-files.txt`. Not all of
  those lines are radio-related (the same fork carries an ESP32-P4 port), and I did not
  separate them line by line.

---

## 1. GrieferPig's architecture

### 1.1 What the payload is

The payload is not "the blobs". It is a full ESP-IDF radio closure with FreeRTOS removed:

- An ESP-IDF project that is never run (`gp-firmware/firmware/radio/idf_deps/main/idf_deps.c`)
  is built only so that IDF compiles its component archives. IDF is pinned at
  `ESP_IDF_REF := 08e0d30a...` (`gp-firmware/configs/build-versions.mk`).
- `gp-firmware/firmware/radio/boot_link.txt` is the captured IDF link line. The archive set
  (counted from that file) includes libesp_wifi, libesp_phy, libesp_coex, libbt,
  libwpa_supplicant, libmbedtls/libtfpsacrypto, libesp_event, libesp_timer, libheap,
  libesp_hw_support, libhal, libnvs_flash, liblwip, libesp_netif and the closed
  libnet80211/libpp/libphy/libcoexist/libcore/libbtbb/libble_app/libbredr_app/libbtdm_common.
  `tools/build/radio_archives.py:13` drops `libfreertos.a`.
- `gp-firmware/firmware/radio/Makefile:119-151` does `ld -r --gc-sections` of that closure
  plus his own objects (`radio_stack.c`, `s31_rtos/*.c`, `s31_linux_timer.c`,
  `s31_linux_locks.c`, `s31_vhci.c`) with `--wrap` on heap_caps_*, esp_timer_*, esp_intr_*,
  ets_timer_*, esp_event_loop_create and a few coex functions (`Makefile:57-80`), and the
  ROM linker scripts (`boot_flags.txt`: rom.ld, rom.api.ld, rom.rvfp.ld, rom.phy.ld,
  rom.coexist.ld, rom.net80211.ld, rom.pp.ld, peripherals.ld).
- `s31_rtos/` reimplements the FreeRTOS API (tasks, queues, event groups, mutexes) on top of
  ~35 `s31_linux_*` imports from the kernel
  (`gp-firmware/firmware/radio/linux-radio-linked-imports.txt`).
- All symbols except 23 exports are localized (`Makefile:167-175`), sections are coalesced
  (`linux_module_sections.lds`), giving `esp32s31-radio-fw-v1.o`.

So his "OS adapter" sits at the FreeRTOS/esp_timer/esp_intr/heap level. ESP-IDF's own
`esp_adapter.c`, `phy_init.c`, `modem_clock.c`, `bt.c`, `wpa_supplicant` run unmodified on
top of his shim. Only five `wifi_osi_funcs_t` entries are overridden at runtime
(`radio_stack.c:1212-1217`: `_set_intr`, `_set_isr`, `_ints_on`, `_ints_off`, `_is_from_isr`).

### 1.2 Prelink and load ("radio.bin in flash XIP")

Host side, `gp-top/buildroot-external/board/esp32-s31/scripts/radio_image.py`:

- Reads the just-built `vmlinux`, takes the address and size of the kernel symbol
  `esp32s31_radio_xip_ram` (lines 94-98). This is a 40960-byte page-aligned array in kernel
  BSS (`gp-linux/drivers/platform/esp32s31-radio-loader-core.c:15`), so it lives in PSRAM
  at a build-dependent kernel virtual address.
- Generates one assembly trampoline per imported kernel function (lines 146-165). Each
  trampoline loads the target from a writable slot `__xip_import_slots+4*i`, checks
  `tp == sscratch`, and jumps. The slots are filled at load time.
- Links a static, non-relocatable ELF with a generated script (lines 175-205):
  - `.text/.rodata` at `0xBE06F000` (`BASE 0xBE06E000` + 4096-byte header);
  - `.s31_wifi_iram` at VMA `0xBE420000`, LMA inside the flash image (hot code listed in
    `gp-firmware/firmware/radio/wifi_sram_symbols.txt`, 563 lines, capacity 0x11800);
  - `.data/.bss` at VMA = address of `esp32s31_radio_xip_ram`, `.data` LMA in the flash image;
  - asserts data+bss <= 40960.
- Emits `radio.bin` = 4 KiB header (magic `S31X`, version 2, ABI 2, sizes, 23 export
  addresses, import name table, CRC32 of header and body) + body (lines 235-266).

Flash and address layout:

| Item | Value | Source |
|---|---|---|
| radio partition | flash offset 0x6E000, size 1792 K | `gp-top/buildroot-external/board/esp32-s31/genimage.cfg` |
| kernel XIP image | flash offset 0x400000 | same |
| XIP mapping | VA 0xBE000000..0xBE400000 -> PA 0x40000000..0x40400000, one Sv32 4 MiB leaf, R+X | `gp-linux/drivers/platform/esp32s31-radio-xip.h:6-12`, `-loader-core.c:34-78` |
| payload base | VA 0xBE06E000 = PA 0x4006E000 | `-xip.h:9-10` |
| Wi-Fi IRAM alias | VA 0xBE420000 -> PA 0x2F060000, 0x12000 mapped, made executable | `-xip.h:14-17`, `-loader-core.c:79-118` |
| writable arena | 40 KiB kernel BSS `esp32s31_radio_xip_ram` | `-loader-core.c:15` |

Kernel side, `gp-linux/drivers/platform/esp32s31-radio-loader.c`:

- `s31_fw_xip_load()` (line 145): validates the header against the fixed layout and against
  the actual address of `esp32s31_radio_xip_ram` (`s31_xip_valid()`, `-xip.h:46`), checks both
  CRCs.
- `s31_fw_xip_reset()` (line 117): copies the IRAM template to SRAM, copies `.data`, zeroes
  `.bss`, writes each import slot from `s31_fw_import_table`, copies a 192-byte `_mtvt_table`.
- `esp32s31-radio-imports.S` is generated (`gp-firmware/tools/build/radio_imports.py`): a
  name -> address table of every undefined symbol of the payload (165 entries in the
  checked-in copy), with address 0 for names not in the allowlist.
- `esp32s31-radio-core.lds` is small: it only KEEPs `__param`, `.modinfo`, `__ex_table`,
  init/exit sections and the import table, because the module is linked with
  `--gc-sections` (`gp-linux/drivers/platform/Makefile:26-28`).

Why prelinking against the exact kernel build is needed, as implemented:

1. The payload's `.data/.bss` VMA is the kernel symbol `esp32s31_radio_xip_ram`, which moves
   with every kernel build. The header stores it and the loader rejects a mismatch
   (`-xip.h:52`).
2. The stated reason for prelinking at all: keeping thousands of ESP-IDF input sections and
   their relocations in a loadable module "exhausts the S31's 16 MiB RAM during load"
   (`gp-firmware/firmware/radio/linux_module_sections.lds:3-7`). Code stays in flash, only
   40 KiB of PSRAM and the SRAM areas are used.
3. Kernel function addresses are NOT baked in; they go through the runtime import slots. So
   the hard coupling is the arena address plus the fixed VA windows, not kernel text layout.

### 1.3 Address ranges the radio occupies

From `gp-firmware/shared/s31_memory_layout.h` and `gp-linux/drivers/platform/esp32s31-radio-smode.c:95-112`:

| Range | Use |
|---|---|
| 0x2F00F000..0x2F018000 | OpenSBI .data/.bss/stacks/heap (his OpenSBI text is XIP in flash) |
| 0x2F018000..0x2F030000 | radio low heap (96 K), lower bound queried from OpenSBI by SBI call |
| 0x2F030000..0x2F071800 | radio main heap; 0x2F060000..0x2F071800 doubles as Wi-Fi IRAM (72 K) |
| 0x2F071800..0x2F072380 | radio synchronous-exception stack and guard |
| 0x2F072380..0x2F078C00 | Linux GDMA descriptors, UART DMA |
| 0x2F078C00..0x2F07CFB0 | radio high heap (17 K) |
| above 0x2F07CFB0 | ROM stack / ROM data (see 2.3) |

All radio heap allocations (`__wrap_heap_caps_*`, `-smode.c:381-475`) come from a `gen_pool`
over internal SRAM. Radio task stacks are also in SRAM. His source comment for that:
"The PHY changes the external-memory/cache state while the payload runs, so the DRAM
kthread stack is unusable for payload code" (`-rtos.c:200-202`). I could not verify which
PHY operation does this. Treat as his claim; it is one of the main unknowns for us.

### 1.4 How M-mode FreeRTOS code runs in S-mode

Measured facts about the closed libraries first (section 2.6): the nine S31 radio archives
contain zero CSR instructions, zero `ecall/mret/sret/wfi`, and no TLS relocations. So the
privilege problem is not in the blobs. It is in (a) the ESP-IDF open-source glue he chose to
keep, (b) ROM helpers that glue calls, (c) absolute addresses.

Mechanisms:

- Absolute addresses (peripherals, SRAM, ROM). Six identity-mapped (VA == PA) 4 MiB
  supervisor leaves are created in `swapper_pg_dir`
  (`gp-linux-extra/arch_riscv_mm_init.c:1541-1561`): 0x20000000, 0x20400000, 0x20800000
  (peripherals incl. modem at 0x20100000 and PMU/LP at 0x207xxxxx), 0x2C000000 (cache
  registers), 0x2F000000 (SRAM, RWX), 0x2F800000 (mask ROM, RX). Those six PGD entries are
  copied into every process page table in `pgd_alloc`
  (`gp-linux-extra/arch_riscv_include_asm_pgalloc.h:123-136`) and excluded from user mappings
  (`gp-linux/arch/riscv/include/asm/esp32s31_radio_map.h`), so blob code works from an
  interrupt that hit while any user process was active.
- ROM calls. ROM functions are called directly at their 0x2F80xxxx entry points through the
  identity leaf. No trapping or emulation of ROM code was found. At probe the driver compares
  a ROM word read through the identity map and through `ioremap` and calls
  `ets_get_cpu_frequency`-style entry 0x2F800040 directly (`-smode.c:63-66, 4336-4359`).
- PMP/PMA/APM. I found no radio-specific PMP change. S-mode access to peripherals depends on
  the APM being opened and `TEE_SUPERVISOR_PRIV_SEL` set to "supervisor as M"
  (`gp-opensbi/platform/generic/espressif/esp32s31/apm.c`). Our OpenSBI already does exactly
  the same (`src/buildroot/output/build/opensbi-0a3ea693.../platform/generic/espressif/esp32s31/apm.c`,
  `esp32s31.c` `esp32s31_early_init`/`esp32s31_final_init`).
- CSR accesses. Avoided at source level where possible: `xPortGetCoreID()` (reads mhartid) is
  replaced by `s31_linux_current_cpu()` (`gp-firmware/firmware/radio/radio_stack.c:49-52`),
  IDF libc locks are replaced (`s31_linux_locks.c:2`), critical sections use
  `csrrci sstatus` (`s31_rtos/s31_rtos_queue.c:54`). One remaining `csrr rd, mhartid` in
  ESP-IDF's PM code is emulated in the illegal-instruction handler
  (`gp-linux-extra/arch_riscv_kernel_traps.c:234-256`).
- Interrupt enable/disable. `_wifi_int_disable/_restore` and the coex `_int_disable/_enable`
  end up in his shim (`s31_linux_critical_enter/exit` imports), i.e. local IRQ save/restore
  plus owner tracking (`gp-linux/drivers/platform/esp32s31-radio-critical.inc`).
- Floating point. The blobs are ILP32F and use F instructions (section 2.6). He builds the
  whole kernel as `-mabi=ilp32f` with F in `-march`
  (`gp-linux-extra/arch_riscv_Makefile:49-50`, `gp-top/buildroot-external/linux/linux-ext-s31-firmware.mk`
  `LINUX_CFLAGS`), patches `fpu.S` for an F-only context, and adds a per-task "blob FP" bank
  switched from a hook in the context switch (`arch/riscv/kernel/s31-blob-fp-*.c/.S`,
  `-smode.c:4702` `s31_blob_fp_switch_hook`). Kconfig requires `FPU`, `SMP`, `PREEMPTION`,
  `RT_MUTEXES` (`gp-linux/drivers/platform/Kconfig:13-21`).
- `tp`. The kernel uses `tp` as `current`. His import trampolines verify `tp == sscratch` and
  repair it (`radio_image.py:158-165`); `CONFIG_ESP32S31_RADIO_SMODE` keeps a "canonical
  sscratch thread identity" (`gp-linux-extra/arch_riscv_Kconfig.socs:176-185`). This is needed
  because his payload includes picolibc code with TLS `errno`; `tools/build/radio_tls.py`
  rewrites `R_RISCV_TPREL_*` relocations to absolute ones. The closed archives themselves
  have no TPREL relocations.
- Stale ROM state. ROM-owned pointers in SRAM survive a reset and the ROM registration
  functions keep an existing adapter, so `g_coa_funcs_p` and `coexist_funcs` are cleared
  before init (`radio_stack.c:1196-1203` and the comment at `:61-66`).

### 1.5 `-smode.c` versus `-rtos.c`

- `esp32s31-radio-smode.c` (165 KB): the "world" driver. SRAM heap (`gen_pool`, RX block
  cache), `esp_intr_alloc/enable/disable/free` wrappers and IRQ registry (lines 708-1290),
  Wi-Fi interrupt translation (`s31_radio_wifi_intr_configure/set_isr/mask`, 1296-1400),
  hard-IRQ handlers (`s31_radio_hardirq` 1563), command queue and workers, the exported
  client API for the frontends (`esp32s31_radio_wifi_*`, `_hci_*`, `_softmac_*`,
  lines 2561-4074), probe/remove and ROM sanity check.
- `esp32s31-radio-rtos.c` (86 KB): "Linux half of the Wi-Fi blob's FreeRTOS compatibility
  bridge" (line 2). Maps payload tasks to kthreads with SRAM stacks
  (`s31_linux_task_create_finalized` 1487), delay/yield/priority, sync objects on rt-mutexes
  and wait queues (`s31_linux_sync_*` 1802-2015), blob enter/leave/resume with stack pivot
  (2353-2434), ISR-context entry (`s31_linux_blob_run_direct_isr` 1020), FP bank switching
  (`s31_blob_fp_context_switch` 639), tick and time.
- `-loader.c`, `-loader-core.c`: 1.2. `-module.c`: module params (`mode=wifi|bt|combo`,
  `direct_hci`), platform driver glue. `-hmac.c`: SHA-256 via a payload export.

### 1.6 Interrupt routing

- The closed Wi-Fi lib asks the OS adapter to route sources (`_set_intr(cpu, source,
  intr_num, prio)`). ESP-IDF's implementation calls ROM helpers that program the M-mode CLIC
  window at 0x10801000 (`esp-idf/components/esp_wifi/esp32s31/esp_adapter.c:164-189`,
  his comment at `-smode.c:1296-1302`). He replaces those five adapter entries, records
  source/handler, and later maps the source through the normal Linux irqchip hierarchy:
  `irq_create_fwspec_mapping()` on the `espressif,esp32s31-intmtx` domain with
  `param = {source, IRQ_TYPE_LEVEL_HIGH}`, then `request_irq(..., IRQF_NO_AUTOEN |
  IRQF_NOBALANCING, ...)` (`-smode.c:1840-1890`). BT and coex sources come in the same way
  through the wrapped `esp_intr_alloc` (`-smode.c:1152`).
- 7 registration slots (`-smode.c:708`). Sources accepted up to 177 (`-smode.c:1165`).
- INTMTX picks a free CLIC slot from 16..47; device IRQs are pinned to hart 0
  (`gp-docs/en/hw-reference/interrupt-routing.md`, `gp-docs/en/api-reference/system/interrupts-smp.md`).
- OpenSBI pre-delegates CLIC slots 16..47 to S-mode
  (`gp-opensbi/platform/generic/espressif/esp32s31/clic.c` `s31_clic_delegate_runtime_sources`).
- The ISR body is closed code run from the Linux hard-IRQ path on a dedicated IRQ stack in
  SRAM (`gp-linux-extra/arch_riscv_kernel_irq.c:116-178` `esp32s31_radio_irq_stack_install`).

### 1.7 OpenSBI and device tree changes

OpenSBI (his fork is on v1.9, ours on Espressif's v1.6 integration branch):

- Radio-relevant: vendor SBI extension `0x09000003` function 6 returns the end of OpenSBI's
  SRAM footprint so Linux can reclaim low SRAM (`services.c:682-687`, used at `-smode.c:197`).
  OpenSBI text is XIP in flash and RW data is confined to 0x2F00F000..0x2F018000
  (`gp-firmware/shared/s31_memory_layout.h`).
- Not radio-specific but present: coprocessor (HWLoop/PIE) context SBI calls, flash
  write/erase through ROM with caches suspended, CLIC CSR accessors, system suspend.
- APM/TEE opening is the same as ours. No radio-specific PMP entries found.

Device tree (`gp-linux/arch/riscv/boot/dts/espressif/esp32s31.dtsi:331-353`):

```
radio: radio { compatible = "espressif,esp32s31-radio"; status = "disabled";
    wifi { compatible = "espressif,esp32s31-wifi"; };
    bluetooth { compatible = "espressif,esp32s31-btdm"; };
};
wpan { compatible = "espressif,esp32s31-wpan"; espressif,radio = <&radio>; };
```

No `reg`, no `interrupts`: addresses come from the blobs and interrupts are created at
runtime. The node is enabled by an overlay (`esp32s31-overlay-radio-*.dtso`) applied from an
init script before `modprobe` (`gp-top/buildroot-external/board/esp32-s31/overlay/etc/init.d/S00s31-radio`).

### 1.8 Linux attachment

Wi-Fi: mac80211 softmac. `gp-linux/drivers/net/wireless/espressif/esp32s31_softmac.c`,
header comment "Native open/WPA2-CCMP STA mac80211 frontend". `ieee80211_ops sm_ops` at
line 2287 (`tx`, `wake_tx_queue`, `sw_scan_start`, `bss_info_changed`, `sta_state`,
`set_key`, `ampdu_action`, emulated chanctx). One station interface only (line 2450),
`HAS_RATE_CONTROL` and `max_rates = 1` (2452-2457), HT20 and HE caps advertised, RX through
NAPI (`ieee80211_rx_napi`, line 1083) targeted at CPU1, TX status via
`ieee80211_tx_status_ext` (911). MLME, scan and the WPA handshake are done by mac80211 and
user-space wpa_supplicant.

The payload also still contains a fullmac path using public APIs (`esp_wifi_scan_start`,
`esp_wifi_connect`, `esp_wifi_internal_tx`, `esp_wifi_internal_reg_rxcb`:
`gp-firmware/firmware/radio/radio_stack.c:556-841`), and the driver Kconfig still selects
CFG80211. The current image uses softmac (`gp-docs/en/api-reference/radio/wifi-protocol.md`).

Bluetooth: `gp-linux/drivers/bluetooth/hci_esp32s31.c`. Either a normal Linux HCI device
(`hci_alloc_dev`, `HCI_VIRTUAL`, `hci_register_dev`, lines 402-429) or a misc device
`/dev/s31-hci` for a user-space BTstack (`direct_hci`, lines 441-466). The shipped default
is `mode=combo direct_hci=0` (`.../overlay/etc/modprobe.d/esp32s31-radio.conf`), although
the README advertises "Bluetooth (via BTstack)". On the payload side it uses IDF's VHCI
driver (`s31_vhci.c` includes `bt/porting_btdm/transport/driver/vhci/hci_driver_standard.c`).

### 1.9 Licences and the blob restriction

- Kernel driver files: `SPDX GPL-2.0-only` on most, `GPL-2.0` on `-rtos.c` and a few `.inc`
  files, one header `GPL-2.0-only OR BSD-2-Clause`; `MODULE_LICENSE("GPL v2")`.
- Firmware repo sources (`radio_stack.c`, `s31_rtos/*`, tools): `BSD-2-Clause` SPDX headers.
  `shared/s31_memory_layout.h`: `GPL-2.0-only OR Apache-2.0`.
- Repos: the GitHub API reports no licence for `esp32-s31-linux`, `esp32-s31-linux-firmware`
  and `esp32-s31-linux-docs` (no top-level LICENSE file). `LICENSES/` holds only
  Apache-2.0.txt, for the code derived from Espressif's BSP. `linux-esp32-s31` and
  `opensbi-esp32-s31` carry the upstream licences.
- The blob restriction is self-imposed and stated in
  `gp-firmware/firmware/radio/RADIO_BUNDLE_LICENSES.md`: the module is GPL v2 because it
  imports GPL-only symbols; the payload "can include Apache-2.0 and Espressif-supplied
  components whose redistribution and runtime-combination terms must be reviewed
  separately"; the default package mode is "engineering-only"; a public release needs a
  written grant or compatible licence for the complete payload plus a corresponding-source
  archive. The Buildroot package sets `S31_FIRMWARE_REDISTRIBUTE = NO` and licence
  `Proprietary, Apache-2.0, GPL-2.0, BSD-2-Clause`
  (`gp-top/buildroot-external/package/s31-firmware/s31-firmware.mk`).
- Fact check on the blobs themselves: the four Espressif library repos are published under
  Apache-2.0 (GitHub API licence field, and `libs/bt/LICENSE`, `libs/bt/NOTICE`). So the
  binaries are redistributable under Apache-2.0 terms. The open question is the combination
  of closed, Apache-licensed binaries with a GPL-2.0-only kernel, which is a legal question
  and not determined here.
- Despite "engineering-only", prebuilt full flash images that must contain `radio.bin` are
  offered under the top repo's Releases (README "Quick Start"). I did not download them.

---

## 2. The ESP-IDF side

### 2.1 Wi-Fi OS adapter (`wifi_osi_funcs_t`)

Definition: `esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h:30-171`,
version 0x00000009, magic 0xDEADBEAF. S31 implementation:
`esp-idf/components/esp_wifi/esp32s31/esp_adapter.c` (table at about line 700). Groups:

| Group | Members |
|---|---|
| Interrupts | `_set_intr`, `_clear_intr`, `_set_isr`, `_ints_on`, `_ints_off`, `_is_from_isr`, `_wifi_int_disable`, `_wifi_int_restore`, `_task_yield_from_isr` |
| Locks | `_spin_lock_create/delete`, `_semphr_create/delete/take/give`, `_wifi_thread_semphr_get`, `_mutex_create`, `_recursive_mutex_create`, `_mutex_delete/lock/unlock` |
| Queues, events | `_queue_create/delete/send/send_from_isr/send_to_back/send_to_front/recv/msg_waiting`, `_wifi_create_queue`, `_wifi_delete_queue`, `_event_group_create/delete/set_bits/clear_bits/wait_bits`, `_event_post` |
| Tasks | `_task_create_pinned_to_core`, `_task_create`, `_task_delete`, `_task_delay`, `_task_ms_to_tick`, `_task_get_current_task`, `_task_get_max_priority` |
| Memory | `_malloc`, `_free`, `_get_free_heap_size`, `_malloc_internal`, `_realloc_internal`, `_calloc_internal`, `_zalloc_internal`, `_wifi_malloc/realloc/calloc/zalloc` |
| Timers, time | `_timer_arm`, `_timer_disarm`, `_timer_done`, `_timer_setfn`, `_timer_arm_us`, `_esp_timer_get_time`, `_get_time`, `_slowclk_cal_get`, `_log_timestamp` |
| Random | `_rand`, `_get_random`, `_random` |
| PHY, clocks, power | `_phy_disable`, `_phy_enable`, `_phy_common_clock_enable/disable`, `_phy_update_country_info`, `_wifi_reset_mac`, `_wifi_clock_enable/disable`, `_wifi_rtc_enable_iso/disable_iso` (empty on S31), `_wifi_pm_sleep_lock_acquire/release`, `_dport_access_stall_other_cpu_start/end_wrap` |
| MAC address | `_read_mac` |
| NVS | `_nvs_set_i8/get_i8/set_u8/get_u8/set_u16/get_u16/open/close/commit/set_blob/get_blob/erase_key` (can be stubbed with `nvs_enable = 0`, as GrieferPig does) |
| Logging | `_log_write`, `_log_writev` |
| Coex | `_coex_init/deinit/enable/disable`, `_coex_status_get`, `_coex_condition_set`, `_coex_wifi_request/release`, `_coex_wifi_channel_set`, `_coex_event_duration_get`, `_coex_pti_get`, `_coex_schm_status_bit_clear/set`, `_coex_schm_interval_set/get`, `_coex_schm_curr_period_get`, `_coex_schm_curr_phase_get`, `_coex_schm_process_restart`, `_coex_schm_register_cb`, `_coex_register_start_cb`, `_coex_schm_flexible_period_set/get`, `_coex_schm_get_phase_by_idx`, `_coex_configure_preemption_end_cb` |
| Sleep retention | `_regdma_link_set_write_wait_content`, `_sleep_retention_find_link_by_id`, `_wifi_bb_sleep_retention_attach/detach`, `_wifi_mac_sleep_retention_attach/detach` |
| Misc | `_env_is_chip`, `_wifi_disable_ac_ax` |

None of these take or return floating-point values.

Besides the adapter table, net80211 needs the supplicant callback table registered with
`esp_wifi_register_wpa_cb_internal()`: `struct wpa_funcs`
(`esp-idf/components/wpa_supplicant/esp_supplicant/src/esp_wifi_driver.h:140-169`:
`wpa_sta_init`, `wpa_sta_connect`, `wpa_sta_rx_eapol`, `wpa_parse_wpa_ie`, SAE/OWE hooks,
AP hooks), plus `wpa2_funcs`, `wps_funcs`, and the crypto function table referenced from
`wifi_init_config_t`.

### 2.2 Coex adapter and BT tables

- Coex: `coex_adapter_funcs_t`, `esp-idf/components/esp_coex/include/private/esp_coexist_adapter.h:22-56`:
  `_spin_lock_create/delete`, `_int_disable/_int_enable`, `_task_yield_from_isr`,
  `_semphr_create/delete/take/give/take_from_isr/give_from_isr`, `_is_in_isr`,
  `_malloc_internal`, `_free`, `_esp_timer_get_time`, `_env_is_chip`, `_slowclk_cal_get`,
  `_timer_disarm/done/setfn/arm_us`, `_debug_matrix_init`, `_xtal_freq_get`,
  `_ieee802154_intr_disable/enable`. Registered with `esp_coex_adapter_register()`, then
  `coex_pre_init()` must run before `esp_wifi_init()` (GrieferPig's note,
  `radio_stack.c:1228-1235`).
- BT controller: there is no single function-pointer struct. The closed libs import a set of
  plain symbols implemented by ESP-IDF sources, by name:
  - `wr_btdm_osal_*` (58 functions: eventq, event, callout, mutex, sem, time, critical
    section, task create/delete, `wr_btdm_osal_intr_alloc/free`, malloc/free, mempool,
    `read_efuse_mac`, rand): `esp-idf/components/bt/porting_btdm/controller/btdm_common/include/btdm_osal.h:86-162`,
    FreeRTOS implementation in `.../src/btdm_osal_freertos.c`. The libs carry weak defaults
    (`nm` shows `W wr_btdm_osal_malloc` in `libbtdm_common.a:14.o`).
  - `wr_btdm_coex_*` (`.../src/btdm_coex.c`), `wr_btdm_log_*`, `wr_btdm_assert`,
    `wr_btdm_external_bb_get_tx_pwr_table`, `e_btdm_mempool_*`/`e_btdm_memblock_*`,
    `e_btdm_lp_modem_clock_set`, `wr_base_registry_genEccKeyPair/genEcdhKey`.
  - "Linear broker" tables that ESP-IDF must define and that reference obfuscated library
    symbols (`r_sym_bt_<random>`, `brk_sym_*`): `_adv_linear_broker_flash`,
    `_base_linear_broker_flash`, `_btdm_hal_linear_broker_ram`, `_btdm_sched_linear_broker_*`,
    `_conn_linear_broker_flash` and others, all in
    `esp-idf/components/bt/controller/esp32s31/btdm_broker.c` (1001 lines, "DO NOT MODIFY").
    This file must match the library commit exactly.
  - Entry points used by `esp-idf/components/bt/controller/esp32s31/bt.c:56-68`:
    `r_btdm_task_init/enable/disable/deinit/shutdown`, `r_btdm_hci_fc_*`, `btdm_broker_init`.
  - HCI transport: `hci_driver_ops_t` (`.../transport/include/esp_hci_driver.h:60-65`), VHCI
    implementation `hci_driver_vhci_ops` with `esp_vhci_host_send_packet`,
    `esp_vhci_host_register_callback` (`.../driver/vhci/hci_driver_standard.c:295-328`).

### 2.3 ROM symbols and fixed SRAM data

ROM linker scripts: `esp-idf/components/esp_rom/esp32s31/ld/`. Entry points are at
0x2F80xxxx. Counts of address assignments per file: rom.ld 445, rom.pp.ld 427, rom.phy.ld
309, rom.spiflash.ld 89, rom.libgcc.ld 76, rom.rvfp.ld 76, rom.net80211.ld 67, rom.libc.ld
59, rom.coexist.ld 26, rom.newlib.ld 19, rom.newlib-nano.ld 12 (1502 unique names,
`analysis/rom_syms.txt`).

ROM symbols actually referenced by the closed libs (`analysis/*.romused`):

| Set | Total | phy.ld | pp.ld | net80211.ld | coexist.ld | libgcc/rvfp | libc | rom.ld |
|---|---|---|---|---|---|---|---|---|
| Wi-Fi (core+net80211+pp+phy+coexist) | 308 | 145 | 101 | 16 | 8 | 25 | 9 | 3 (`crc32_le`, `ets_delay_us`, `ets_printf`) |
| BT (ble+bredr+btdm_common+btbb+phy+coexist) | 172 | 138 | 0 | 0 | 8 | 13 | 9 | 2 |
| libphy alone | 143 | 138 | 0 | 0 | 0 | 1 | 2 | 1 |

Most of the PHY and a large part of the lower MAC live in ROM. This ties the libs to the ROM
revision of the chip. GrieferPig's tooling mentions "revision-0 ROM"
(`gp-firmware/tools/build/radio_pp_submit.py:39`). Which ROM revision our boards have is
not determined.

Data the ROM expects at fixed SRAM addresses (top of HP SRAM, all in the `.ld` files):

- rom.pp.ld: about 100 variables from 0x2F07FC44 to 0x2F07FF58, e.g. `g_osi_funcs_p`
  0x2F07FF44, `pp_wdev_funcs` 0x2F07FF48, `g_intr_lock_mux` 0x2F07FF24, `g_wifi_global_lock`
  0x2F07FF20, `xphyQueue` 0x2F07FF0C, `pTxRx` 0x2F07FF58, `g_pm_ptr` 0x2F07FEE8.
- rom.net80211.ld: `net80211_funcs` 0x2F07FF90, `g_ic_ptr` 0x2F07FF84, `g_scan` 0x2F07FF8C,
  `sta_rxcb` 0x2F07FF6C and others down to 0x2F07FF5C.
- rom.coexist.ld: `coex_env_ptr` 0x2F07FFA8, `coexist_funcs` 0x2F07FF9C, `g_coa_funcs_p`
  0x2F07FF98, down to 0x2F07FF94.
- rom.phy.ld: `rom_phyFuns` 0x2F07FC3C, `phy_param_rom` 0x2F07FC40.
- rom.ld/libc/spiflash: `ets_ops_table_ptr` 0x2F07FFF4, `syscall_table_ptr` 0x2F07FFC8,
  `_global_impure_ptr` 0x2F07FFC4, `rom_cache_op_cb` 0x2F07FFC0, flash driver pointers.
- ROM stack: `SOC_ROM_STACK_START 0x2F07CFB0`, size 0x2000
  (`esp-idf/components/soc/esp32s31/include/soc/soc.h:212-213`).

Practical rule: 0x2F07FC3C..0x2F080000 must never be used by Linux, OpenSBI or DMA pools,
and must be identity-mapped and writable from S-mode. Our current layout leaves it alone
(OpenSBI 0x2F000000..0x2F024000, DMA pool 0x2F030000..0x2F070000).
There are also ROM constant tables at 0x2F84Fxxx (inside ROM, read-only).

### 2.4 libc and other non-ROM imports of the closed libs

Computed as: undefined symbols, minus strong definitions inside the set, minus ROM names.

- Wi-Fi set, 58 names before weak handling (`analysis/wifi.imports`). Removing optional
  feature groups (24 `est_PHY_*_FTM_COMP_*` calibration constants, 14 mesh hooks, espnow)
  leaves: `free`, `snprintf`, `sprintf`, `puts`, `putchar`, `strtok`, `hexstr2bin`, `floor`,
  `__fixunsdfdi`, `coexist_printf`, `net80211_printf`, `phy_printf`, `pp_printf`,
  `rtc_clk_xtal_freq_get`, `regdomain_table`, `regulatory_data`, `WIFI_EVENT`. From ROM they
  take `memcpy/memset/memcmp/memmove/memchr/str*`, `abs`, `printf`, `roundup2`, and soft
  double / 64-bit helpers (`__adddf3`, `__muldf3`, `__divdi3`, `__udivdi3`, ...).
- BT set (`analysis/bt.imports2`): `malloc`, `free`, `snprintf`, `sprintf`, `puts`,
  `__assert_func`, `esp_restart`, `esp_rom_gpio_connect_out_signal`, `phy_param`,
  `phy_printf`, `coexist_printf`, `rtc_clk_xtal_freq_get`, plus the `wr_btdm_*`, `e_btdm_*`
  and broker symbols of 2.2.
- Everything else reaches the OS through the adapter tables. The closed code is therefore
  small in its direct OS surface. The large surface is ESP-IDF's open-source glue
  (`wifi_init.c`, `phy_init.c`, `modem_clock.c`, `bt.c`, `esp_supplicant`), which pulls
  esp_pm, sleep retention, esp_timer, NVS, efuse, heap_caps, FreeRTOS.

### 2.5 Interrupt sources and pre-init clock setup

Sources (enum order in `esp-idf/components/soc/esp32s31/include/soc/interrupts.h`, counted
by script):

| No. | Source | No. | Source |
|---|---|---|---|
| 120 | MODEM_WIFI_MAC | 127 | MODEM_LP_TIMER |
| 121 | MODEM_WIFI_MAC_NMI | 128 | MODEM_COEX |
| 122 | MODEM_WIFI_PWR | 129 | MODEM_BLE_TIMER |
| 123 | MODEM_WIFI_BB | 130 | MODEM_BLE_SEC |
| 124 | MODEM_BT_MAC | 131 | MODEM_I2C_MST |
| 125 | MODEM_BT_BB | 132 | MODEM_ZB_MAC |
| 126 | MODEM_BT_BB_NMI | 133 | MODEM_BT_MAC_INT1 |

`ETS_MAX_INTR_SOURCE` is 169. Which of these each library actually requests at runtime was
not determined from source (the requests are made inside closed code through `_set_intr` and
`wr_btdm_osal_intr_alloc`); GrieferPig sizes his registry at 7 and says the Wi-Fi adapter
uses "its two MAC sources".

Finding for our tree: `src/linux/drivers/irqchip/irq-esp-intmtx.c:50` has
`#define INTMTX_MAX_SRC 127U`, with a comment that the chip has about 100 sources. Sources
128..133 would be rejected. This must be raised (GrieferPig uses 177).

Register blocks touched (`esp-idf/components/soc/esp32s31/include/modem/reg_base.h`,
`soc/esp32s31/register/soc/reg_base.h`): MODEM_BASE 0x20100000 (FE +0x0000, WIFI_MAC
+0x4000, WIFI_BB +0x7000, MODEM_SYSCON +0x9C00), MODEM_PWR_BASE 0x2010D000 (MODEM_LPCON
+0x2000, I2C_ANA_MST +0x2800), HP_SYS_CLKRST 0x20587000, PMU 0x20704000, LP_AON_CLKRST
0x20701000, EFUSE 0x20715000.

Sequence before/inside `esp_wifi_init()` on ESP-IDF (open source, must be reproduced or
reused):

1. `esp_coex_adapter_register()` and `coex_pre_init()`.
2. `esp_wifi_init()` (`esp_wifi/src/wifi_init.c`): power-management and sleep-retention
   registration (can be dropped for a first port), `coex_init()` (line 475),
   `esp_wifi_init_internal(config)` with the OS adapter and crypto tables (488),
   `esp_phy_modem_init()` (495), `esp_supplicant_init()` (538),
   `modem_clock_configure_wifi_status()`.
3. On `esp_wifi_start()` the lib calls `_phy_enable` -> `esp_phy_enable()`
   (`esp_phy/src/phy_init.c:283-372`): `esp_phy_common_clock_enable()`
   (`modem_clock_module_enable(PERIPH_PHY_MODULE)`), `phy_module_enable()`, first time
   `esp_phy_load_cal_and_init()` (`:900-980`: `phy_eco_version_sel(efuse chip revision)`,
   `phy_init_param_set(1)`, init data from `esp_phy/esp32s31/phy_init_data.c`, calibration
   data from NVS if present, `register_chipv7_phy(init_data, cal_data, mode)` which runs RF
   calibration), then `phy_track_pll_init()`, antenna update, `phy_set_modem_flag()`.
4. Modem clocks: `esp_hw_support/modem/modem_clock.c` with the S31 port
   `esp_hw_support/modem/port/esp32s31/modem_clock_impl.c` and LL headers
   `hal/esp32s31/include/hal/modem_syscon_ll.h`, `modem_lpcon_ll.h`,
   `esp_hal_clock/esp32s31/include/hal/modem_clock_ll.h`. Wi-Fi also selects a modem
   low-power clock source (`modem_clock_select_lp_clock_source`, GrieferPig keeps this at
   `radio_stack.c:284-335`).
5. regi2c (analog I2C master): `esp_hal_regi2c/esp32s31/regi2c_impl.c`,
   `esp_hw_support/regi2c_ctrl.c`; the PHY reaches it through ROM (`rom.phy.ld`).
6. The modem needs its PLL/XTAL (40 MHz) and power domain up. Whether our boot chain
   (SPL + OpenSBI + Linux clk driver) leaves BBPLL, the modem power domain
   (`SOC_PM_SUPPORT_MODEM_PD`) and the ICG clock gates in the state the PHY expects is not
   determined. GrieferPig has a PMU hook (`s31_linux_pmu_reclaim_after_radio_init`).

### 2.6 Binary facts: ABI, ISA, sizes

Tool: `src/buildroot/output/host/bin/riscv64-esp-linux-musl-{readelf,size,nm,objdump}`.

ABI/ISA, identical for all nine archives:

- ELF32, `Flags: 0x3, RVC, single-float ABI` (ILP32F).
- `Tag_RISCV_arch: "rv32i2p0_m2p0_a2p0_f2p0_c2p0"`, stack align 16. No Zicsr tag, no
  B/Zb*, no Xesp* in the attributes. (The PHY and some BT archives have no attribute
  section but the same e_flags.)
- Relocations: `R_RISCV_HI20/LO12_I/LO12_S` (absolute, medlow), `CALL`, `BRANCH`,
  `RVC_BRANCH`, `RVC_JUMP`, `JAL`, `R_RISCV_32`, `RELAX`; libphy also has `ADD32/SUB32/
  SET6/SUB6/SET8/SUB8/SET16/SUB16/32_PCREL` (from `.eh_frame`). No `TPREL`, no GOT/PLT.
- CSR instructions: 0 in every archive. `ecall/mret/sret/wfi`: 0.
- F-register instructions (objdump count): libpp 226, libnet80211 33, libble_app 1, others
  0. In libpp they are in `pm_beacon_offset_*` (beacon timing statistics),
  `ic_set_he_rts_threshold_bytes_tab`, debug/statistics functions; in libnet80211 in
  `ftm_parse_data` and cert helpers. ROM code they call includes `rom.rvfp.ld` helpers, and
  the ROM itself may use F instructions (not determined, no ROM ELF examined).

Our kernel for comparison (`src/buildroot/output/build/linux-0f36d6c5.../.config`,
`src/linux/arch/riscv/Makefile:44-65`): `-mabi=ilp32`, `rv32imac` (the Makefile strips `fd`
for kernel code), `CONFIG_CMODEL_MEDLOW=y`, `CONFIG_FPU=y` but the device tree advertises
`rv32imac` only (`src/linux/arch/riscv/boot/dts/espressif/esp32s31.dtsi:39`), so Linux
never enables or saves FP state. Upstream also refuses F without D
(`src/linux/arch/riscv/kernel/cpufeature.c:1080-1086`) and its `fpu.S` uses `fsd/fld`.
Kernel entry clears `sstatus.FS` on every trap (`src/linux/arch/riscv/kernel/entry.S:164-174`).

Consequences:

1. GNU ld refuses to mix single-float and soft-float objects. Either the kernel is built
   ILP32F (GrieferPig), or the blob object's `e_flags` are rewritten, or the blob is linked
   by a separate ld invocation and entered through pointers.
2. The ABI difference only matters for functions that pass `float` across the boundary.
   The adapter tables have none. `floor()` takes a `double`, which ILP32F passes in integer
   registers, same as ILP32. The ROM float helpers stay inside ROM/blob code.
3. F registers must be usable (`sstatus.FS != Off`) whenever blob or ROM code runs, and
   must be preserved between radio contexts (radio kthreads versus radio ISRs). Nothing
   else in our system uses F today, which keeps this local to the radio driver.

Static sizes (sum of archive members, before `--gc-sections`, so upper bounds):

| Archive | text | data | bss |
|---|---|---|---|
| libnet80211.a | 411321 | 2055 | 15486 |
| libpp.a | 201059 | 4323 | 3446 |
| libphy.a | 39491 | 492 | 1574 |
| libcoexist.a | 10919 | 972 | 15 |
| libcore.a | 402 | 4 | 29 |
| Wi-Fi STA set total | 663192 | 7846 | 20550 |
| libble_app.a | 545611 | 1545 | 622 |
| libbredr_app.a | 475163 | 48 | 336 |
| libbtdm_common.a | 32093 | 12 | 88 |
| libbtbb.a | 9025 | 0 | 32 |
| BT set total | 1061892 | 1605 | 1078 |
| optional: libmesh 230317/217/3939, libsmartconfig 47877/56/641, libespnow 13709/11/64, libwapi 11703/4/4, librftest 63005/303/45064, libbttestmode 41285/123/13389 | | | |

Static data is small (about 30 KiB for Wi-Fi + BT). The real RAM cost is dynamic:
GrieferPig's working configuration gives the radio about 147 K + 96 K + 17 K of SRAM heap,
72 K of SRAM for hot code and 40 K of PSRAM for data/bss including the IDF glue
(sections 1.2, 1.3), with 10 static and 32 dynamic RX buffers
(`gp-firmware/firmware/radio/idf_deps/sdkconfig.radio.defaults`).

Our SRAM today: OpenSBI occupies 0x2F000000..0x2F024000 (text in SRAM,
`fw_dynamic.elf` program headers), the DMA pool 0x2F030000..0x2F070000
(`esp32s31.dtsi:79-90`). Free: 0x2F024000..0x2F030000 (48 K) and 0x2F070000..0x2F07CFB0
(about 52 K). That is roughly 100 K against the 250 K+ that the reference uses. SRAM is the
tightest resource of the port.

---

## 3. Fullmac or softmac

What the libraries expose publicly is a fullmac device:

- The 802.11 MLME (scan, auth, assoc, roaming, power save, AMPDU/BA sessions, rate control)
  is inside libnet80211/libpp and ROM. The public API is `esp_wifi_*` (scan, connect, set
  config), with Ethernet-framed data through `esp_wifi_internal_tx()` and
  `esp_wifi_internal_reg_rxcb()` (`esp-idf/components/esp_wifi/include/esp_private/wifi.h:485`).
- Key management is delegated out of the blob through `struct wpa_funcs` to ESP-IDF's
  open-source `wpa_supplicant` port (`components/wpa_supplicant/esp_supplicant`), which uses
  mbedTLS/PSA crypto and pushes keys back with `esp_wifi_set_sta_key_internal()`.

So the natural Linux shape is cfg80211 fullmac. Two sub-variants:

- (F1) Supplicant inside the payload: port `esp_supplicant` + crypto into the payload, Linux
  passes SSID/PSK via the cfg80211 `connect` op (PSK offload style). Costs flash and effort
  for mbedTLS/PSA, but uses only the code paths ESP-IDF itself uses.
- (F2) Supplicant on the Linux side: Espressif's own esp-hosted-ng does this. Its firmware
  (`espressif/esp-hosted`, branch `legacy/fg-ng`,
  `esp_hosted_ng/esp/esp_driver/network_adapter/main/cmd.c`; copy in
  `analysis/esp_hosted_ng_cmd.c`) registers its own `wpa_funcs`
  (`esp_wifi_register_wpa_cb_internal`), forwards management frames
  (`esp_wifi_register_mgmt_frame_internal`), and installs keys computed by the host's
  wpa_supplicant with `esp_wifi_set_sta_key_internal`, `esp_wifi_set_igtk_internal`,
  `esp_wifi_wpa_ptk_init_done_internal`, `esp_wifi_sta_connect_internal`. The Linux half is
  a cfg80211 driver (`esp_hosted_ng/host/esp_cfg80211.c`). This is an existing, Espressif
  authored design for exactly "Linux cfg80211 + Linux wpa_supplicant + closed MAC", and it
  avoids porting mbedTLS. Checked with `nm`: the S31 `libnet80211.a` at the pinned commit
  defines `esp_wifi_register_wpa_cb_internal`, `esp_wifi_register_mgmt_frame_internal`,
  `esp_wifi_set_sta_key_internal`, `esp_wifi_set_igtk_internal`,
  `esp_wifi_wpa_ptk_init_done_internal`, `esp_wifi_sta_connect_internal`,
  `esp_wifi_deauthenticate_internal`, `esp_wifi_set_appie_internal` and
  `esp_wifi_send_mgmt_frm_internal`. Names only: their signatures and behaviour on the S31
  MAC v3 libs are unverified, and whether fg-ng itself supports S31 is not determined.

Softmac (mac80211) is not offered by any public interface. How GrieferPig got it
(`gp-firmware/firmware/radio/s31_softmac.inc`, header: "Private ABI recovered from IDF
a602e67b, ESP32-S31 only"):

- RX: `esp_wifi_set_promiscuous(true)` with a filter and callback (lines 951-1009), plus
  replacing an internal sniffer hook pointer to get full frames (`s31_sm_sniffer_install`,
  600-621). The RX path still applies station filtering (his docs,
  `gp-docs/en/api-guides/wifi-advanced.md`).
- TX: private lower-MAC entry points `ic_ebuf_alloc`, `ppTxPkt`, `pp_post`,
  `ppRegisterTxCallback`, rate tables `rc11NSchedTbl`/`rc11AXSchedTbl` (lines 22-34, 70).
  `ppTxPkt` is extracted from libpp.a, checked against a pinned SHA-256, and binary patched
  at three instruction offsets (`gp-firmware/tools/build/radio_pp_submit.py:39-55`).
- Keys: `hal_crypto_set_key_entry`, `hal_crypto_enable`, and direct writes to the MAC key
  table at 0x20104814 / 0x20105800 (lines 98-118).
- Block ack: `hal_agreement_add_rx_ba/del_rx_ba`, `ic_set_ac_param` (92-95).
- The blob's own MLME is kept idle; `esp_wifi_ipc_internal` is used to run code in the Wi-Fi
  task; coex/PM state is faked so the blob keeps arbitrating RF (120-140).

Assessment: softmac is real and works for him (open/WPA2-CCMP STA, HT20, AMPDU), but it
depends on undocumented symbols, struct layouts and one patched function of one specific
library commit and ROM revision. Any ESP-IDF library update can break it silently. A
softmac using only public APIs (`esp_wifi_80211_tx` + promiscuous RX) would lack hardware
crypto control, per-frame TX status and aggregation control; unverified on S31 and not
recommended as a target.

Recommendation for our port: cfg80211 fullmac first (public APIs for scan, open connect and
data), then F2 for WPA2 if the internal key symbols check out, otherwise F1. Treat softmac
as an optional later experiment.

---

## 4. Design choices for our tree

Differences between our base and GrieferPig's that change the design:

| Topic | Ours | Consequence |
|---|---|---|
| Kernel modules | `# CONFIG_MODULES is not set`, XIP kernel at 0x40400000 | Link the radio payload into vmlinux. Text/rodata stay in flash automatically, data/bss go to PSRAM. No prelinker, no loader, no import slots, no separate flash slot, no arena-address coupling. |
| Kernel ABI | ILP32 soft-float | Keep it. Rewrite `e_flags` of the payload object (script) and manage F state locally in the driver. Changing the whole kernel to ILP32F is the fallback. |
| Preemption | `PREEMPT_NONE`, no HRTIMERS | Radio kthreads need RT priority and bounded latency. Expect to need `CONFIG_PREEMPT` and `CONFIG_HIGH_RES_TIMERS`. |
| Wireless stack | no CFG80211, no BT | Enable CFG80211 (fullmac needs no MAC80211), later BT. Flash and RAM cost to be measured. |
| IRQ chip | intmtx -> CLIC hierarchy with dynamic slots already present | Plain `interrupts = <120 ...>` in DT and `request_irq`. Raise `INTMTX_MAX_SRC`. |
| OpenSBI | APM open, supervisor-as-M set, text in SRAM (144 K) | No privilege change needed for peripherals. SRAM must be freed (shrink DMA pool and/or move OpenSBI text to flash). |
| SRAM | about 100 K free | See risks. |

Proposed structure (to be validated by stage 1):

1. A payload built outside Kbuild by a script in our repo: fetch the Espressif libs at the
   IDF-pinned commits, `ld -r` the needed archive members together with the ROM symbol
   definitions (from the `.ld` files, as absolute symbols), our adapter sources and the
   minimum ESP-IDF open sources (phy_init, modem_clock + LL headers, regi2c, coex adapter),
   compiled `-march=rv32imafc -mabi=ilp32f -ffreestanding`. Localize every symbol except our
   entry points (the blobs define hundreds of `ieee80211_*`, `wpa_*`, `coex_*` names that
   would collide with kernel symbols). Patch `e_flags`. Output: one object consumed by the
   kernel build as a prebuilt.
2. Adapter written by us against `wifi_osi_funcs_t`, `coex_adapter_funcs_t` and
   `wr_btdm_osal_*` directly with Linux primitives (kthreads, wait queues, `kfifo`-style
   queues, rt-mutexes, hrtimers), rather than a FreeRTOS emulation under unmodified IDF glue.
   `esp_adapter.c` (831 lines) and `btdm_osal_freertos.c` are the templates. This keeps
   esp_pm, sleep retention, esp_timer, heap_caps, NVS and FreeRTOS out entirely.
3. Identity mappings as in 1.4 (six PGD leaves, copied into each mm, excluded from user
   VA). This is the one unavoidable core-kernel patch, because blob ISRs run while arbitrary
   user page tables are active. Smaller alternative for early stages: run blob code only in
   kthreads and in IRQs with the mappings present in `init_mm` only, which is not safe once
   user processes run; use it for stage 1 only if at all.
4. F state: enable `sstatus.FS` and save/restore f0-f31+fcsr in the driver's own ISR wrapper
   and per radio kthread (preempt notifiers or a small switch hook). 33 words per context.
5. SRAM heap: `gen_pool` over identity-mapped SRAM for everything the hardware or ROM may
   see by physical address (RX/TX buffers, descriptor lists). Whether larger control
   structures can live in PSRAM is not determined; GrieferPig keeps everything in SRAM.

Licensing note for a public repo: do not commit the libraries, the linked payload or flash
images containing them. A fetch-and-link script is fine. A vmlinux with closed objects
linked in is at least as problematic to distribute as GrieferPig's separate `radio.bin`;
his split gives a cleaner distribution boundary. Not legal advice; decide before publishing
binaries.

---

## 5. Staged plan

Size estimates are new lines of our own code, rough.

### Stage 0. Radio works on this board under plain ESP-IDF

- Build ESP-IDF master (the v5.3.1 and v5.5 trees in `~/esp` have no `components/soc/esp32s31`;
  a separate checkout is needed, outside `~/esp`) `examples/wifi/scan` and `bluetooth/hci/controller_vhci_ble_adv` for
  `esp32s31`, flash after backing up, confirm scan results and BLE advertising.
- Record: chip revision and ROM version (`esp32s31.rom.version.ld`, 0x2F800010/14), PHY
  calibration time, the interrupt sources actually allocated (IDF `esp_intr_dump()`), heap
  high-water marks for scan/connect, and a register dump of MODEM_SYSCON, MODEM_LPCON,
  HP_SYS_CLKRST and PMU after `esp_wifi_start()`. These are the reference values for every
  later stage.
- Risk: board or module without antenna/RF population; ESP-IDF S31 support still in preview.
- Size: no code. 1 to 2 days.

### Stage 1. Payload links into the kernel; PHY calibration runs

- Deliverables: payload build script (fetch, `ld -r`, ROM symbols, localize, flags patch),
  identity-map patch, F-state handling, SRAM `gen_pool`, minimal adapter (malloc, log,
  delay, time, critical section, phy/clock enable), reuse of `phy_init.c`/`modem_clock.c`,
  DT node, Kconfig. Call `esp_phy_enable()` from a kthread.
- Milestone: `dmesg` shows PHY version string and calibration finished; modem register dump
  matches stage 0; no fault. Run it 100 times.
- Kernel: `mm/init.c`, `pgalloc.h`, mmap exclusion, new driver dir, vmlinux link of a
  prebuilt object (check `--no-relax` or gp-relaxation behaviour on blob code).
  OpenSBI: none expected. DT: `radio` node; SRAM reservation; shrink `dma_pool`.
- Risks (highest of the whole plan): (a) ROM code doing something S-mode cannot (CSR or
  M-only CLIC access) inside PHY init, which would show as an illegal-instruction or access
  fault and needs either emulation or an SBI call; (b) clock/PLL/power-domain state left by
  our boot chain differs from IDF's; (c) the "PHY changes external-memory/cache state"
  claim: if RF calibration disturbs flash/PSRAM access, XIP code and PSRAM stacks fault and
  we need SRAM stacks and SRAM-resident code as GrieferPig has; (d) ROM revision mismatch
  with the IDF-master libs.
- Size: 1500 to 2500 lines kernel + 500 lines build tooling. 2 to 4 weeks, dominated by (a)-(c).

### Stage 2. Wi-Fi init and scan results in dmesg

- Deliverables: full `wifi_osi_funcs_t` (queues, semaphores, mutexes, event groups, tasks as
  RT kthreads, timers), coex adapter + `coex_pre_init`, interrupt wrappers
  (`_set_intr/_set_isr/_ints_on/_ints_off` -> Linux IRQs for sources 120..123), event sink,
  stub `wpa_funcs`, `esp_wifi_init_internal`, `esp_wifi_set_mode(STA)`, `esp_wifi_start`,
  `esp_wifi_scan_start`, print AP records.
- Milestone: scan list in `dmesg` matches a stage 0 scan in count and RSSI within a few dB.
- Kernel: raise `INTMTX_MAX_SRC` to at least 133; `CONFIG_HIGH_RES_TIMERS`; likely
  `CONFIG_PREEMPT`. OpenSBI: only if CLIC slot delegation for the new sources is missing
  (ours already routes peripheral sources to S-mode; verify levels/priorities).
- Risks: ISR latency and priority (MAC ISR under Linux hard-IRQ with XIP flash code); SRAM
  heap exhaustion (need the stage 0 numbers); semantics of FreeRTOS primitives the blob
  relies on (queue send from ISR, recursive mutex, task notification order); F state
  corruption between ISR and task context; stale ROM pointers after warm reset.
- Size: 2500 to 4000 lines. 3 to 5 weeks.

### Stage 3. cfg80211 scan

- Deliverables: wiphy registration (2.4 GHz band, rates, one STA interface), netdev,
  `.scan` -> `esp_wifi_scan_start`, results via `cfg80211_inform_bss_data` (the public scan
  record lacks raw IEs; decide between synthesizing IEs and capturing beacons/probe
  responses through the management-frame hook), MAC address from eFuse.
- Milestone: `iw dev wlan0 scan` lists APs. `iw phy` sane.
- Kernel config: `CFG80211`, `WLAN` vendor entry; userspace: `iw`.
- Risks: flash/RAM growth of cfg80211 on a 16 MiB system; IE fidelity needed later by
  wpa_supplicant.
- Size: 800 to 1200 lines. 1 to 2 weeks.

### Stage 4. Connect to an open AP, data path

- Deliverables: `.connect/.disconnect` -> `esp_wifi_set_config` + `esp_wifi_connect`,
  WIFI_EVENT handling -> `cfg80211_connect_result/disconnected`, TX
  `ndo_start_xmit` -> `esp_wifi_internal_tx` (copy), RX `esp_wifi_internal_reg_rxcb` ->
  skb -> `netif_rx`/NAPI, `esp_wifi_internal_free_rx_buffer`, TX flow control
  (`esp_wifi_set_tx_done_cb`), carrier handling.
- Milestone: DHCP lease, ping, iperf3 TCP both directions for 10 minutes without stall;
  record throughput and SRAM heap low-water mark.
- Risks: RX buffer ownership and SRAM pressure under load (GrieferPig documents a hard stall
  tied to heap placement, `s31_memory_layout.h:18-27`); copy cost between SRAM and PSRAM
  skbs; whether net80211 will associate with only stub `wpa_funcs` (unverified); power-save
  defaults (`esp_wifi_set_ps(WIFI_PS_NONE)` first).
- Size: 1200 to 2000 lines. 2 to 4 weeks.

### Stage 5. WPA2-PSK

- The internal symbols for F2 are present in the S31 lib (section 3). First step: compare
  their prototypes in esp-hosted-ng and in `esp_supplicant/src/esp_wifi_driver.h` at our IDF commit.
- F2 path: adapt the esp-hosted-ng command handlers into in-kernel calls: own `wpa_funcs`,
  management-frame forwarding to cfg80211 (`cfg80211_rx_mgmt`, external auth for SAE later),
  EAPOL as data frames, `.add_key/.del_key/.set_default_key` ->
  `esp_wifi_set_sta_key_internal`/`_igtk_internal`. Userspace `wpa_supplicant` with nl80211.
- F1 fallback: compile ESP-IDF `esp_supplicant` and a crypto backend into the payload.
- Milestone: WPA2-PSK CCMP association, GTK rekey survives, 1 hour iperf3, reconnect after
  AP reboot.
- Risks: internal API drift between esp-hosted-ng and the S31 libs; PMF/SAE requirements of
  modern APs (WPA3 transition mode); F1 adds 150 to 300 KB of flash and PSA crypto init.
- Size: F2 1500 to 2500 lines, F1 500 lines of glue plus a large third-party build. 3 to 5 weeks.

### Stage 6. Bluetooth controller with HCI

- Deliverables: `wr_btdm_osal_*` on Linux primitives (eventq, callout, mutex, sem, task,
  intr), `btdm_broker.c` and `bt.c` from the same IDF commit as the libs, mempools,
  `e_btdm_*`, coex sharing with Wi-Fi, VHCI glue, `hci_register_dev` driver with
  `hdev->send` -> `esp_vhci_host_send_packet` and receive callback -> `hci_recv_frame`.
- Milestone: `hciconfig hci0 up`, `btmgmt info`, LE scan in `bluetoothctl`; then Wi-Fi iperf3
  and LE scan at the same time (coex).
- Kernel config: `BT`, `BT_HCI` core, BlueZ in rootfs (RAM cost on 16 MiB is a concern).
  DT: sources 124..133.
- Risks: BT text is about 1 MB of flash (BLE-only halves it; BR/EDR is optional); BT timing
  ISRs are stricter than Wi-Fi; obfuscated broker tables must match the lib commit exactly;
  SRAM budget shared with Wi-Fi; the README of the reference port lists BT as working via
  BTstack, Linux HCI mode is the default in his config but its maturity is not determined.
- Size: 2500 to 4000 lines. 4 to 6 weeks.

### Optional later

- mac80211 softmac experiment following GrieferPig's private-ABI approach (AP/monitor modes
  are not available in his version either).
- Suspend/resume, modem sleep, 802.15.4, separate flash slot for the payload if a clean
  distribution boundary is wanted.

---

## 6. Risk ranking

1. S-mode execution of ROM/PHY code and clock/power preconditions (stage 1). Unknown until
   run on hardware. The reference port proves it is possible with identity maps and no ROM
   emulation, but on a different boot chain (his OpenSBI/U-Boot layout, his PMU handling).
2. Internal SRAM budget. About 100 K free today versus 250 K+ plus 72 K of SRAM code in the
   reference. Needs OpenSBI text out of SRAM and/or a smaller DMA pool (which Ethernet and
   SD/MMC use).
3. Real-time behaviour under Linux: MAC/BT ISRs and the pp task on a PREEMPT_NONE kernel
   executing from flash XIP, with PSRAM data. GrieferPig carries scheduler changes, SRAM
   stacks and a 72 K SRAM code area for this; how much of that is necessary versus
   over-engineering is not determined.
4. Core-kernel patches we must carry (identity leaves in every mm, F state). Smaller than
   his set if we avoid the FreeRTOS-emulation route, but not zero.
5. Version coupling: libs, `btdm_broker.c`, ROM `.ld` files and chip ROM revision must all
   match. Pin the IDF commit and record it.
6. WPA key path (stage 5): both routes have open questions.
7. Licence/distribution of a kernel image containing closed objects.

## 7. Not determined

- Which exact interrupt sources each closed lib requests, and at which priorities.
- Whether mask-ROM PHY/PP functions execute CSR or M-CLIC accesses.
- The meaning and trigger of "PHY changes the external-memory/cache state".
- ROM revision of our boards and whether IDF master's `.ld` files match it.
- Post-`--gc-sections` size of a Wi-Fi-only payload with our own adapter.
- Whether net80211 associates to an open AP with stub `wpa_funcs`.
- Whether the esp-hosted-ng internal APIs behave the same in the S31 libs (the symbols exist).
- Whether blob-owned buffers may live in PSRAM.
- How much of GrieferPig's arch diff is radio-specific versus P4 or general SMP work.
- Legal status of combining the Apache-2.0 binary libraries with a GPL-2.0-only kernel.

## CORRECTION 2026-12-12 (from stage 2, `stage2-wifi-init-scan.md`)

Claims above that hardware work has since overturned or settled. The original text is left in
place.

- **Section 2.6 and 4, "Free: 0x2F024000..0x2F030000 (48 K) and 0x2F070000..0x2F07CFB0 (about
  52 K), roughly 100 K" is WITHDRAWN.** OpenSBI's footprint is not its ELF load segments: it
  places one 8 KiB stack per hart and its heap (`heap-size = <0x7000>` in the U-Boot device
  tree) after `_fw_end`, so it reaches `0x2f02f000` (from `firmware/fw_base.S`; not probed on
  the board). The ROM also keeps data lower than section 2.3 lists: `s_ticks_per_us` at
  `0x2f07fa2c`, `.data_btdm` from `0x2f07f978`, `.data_ets` at `0x2f07e600`, and its stack
  sentry at `0x2f07a600`. Really free with the original device tree: about 4 KiB below the DMA
  pool and `0x2f070000..0x2f07a600` (42 KiB). Stage 2 took `0x2f050000..0x2f070000` from the
  DMA pool instead.
- **Section 2.6, SRAM as "the tightest resource".** For Wi-Fi init, start and scan the
  libraries used 36.6 KB of SRAM at peak with task stacks in PSRAM. GrieferPig's 250 K+ is not
  a requirement of the libraries at this stage. Traffic was not measured.
- **Section 4, "Expect to need CONFIG_PREEMPT and CONFIG_HIGH_RES_TIMERS".** Not for a scan.
- **Section 2.5, "INTMTX_MAX_SRC must be raised".** Only for Bluetooth and coex sources
  (128 and up). Wi-Fi asks for 120 and 122, both on one interrupt number.
- **Section 7, answered:** Wi-Fi requests sources 122 and 120 at priority 1; nothing in the
  Wi-Fi init, start and scan path needs M-mode or CLIC access from S-mode; post-gc size of a
  Wi-Fi payload with our adapter is 525 KB text, 7 KB data, 18 KB bss; the IDF-master ROM
  linker scripts match the rev v0.0 ROM well enough for all of the above.
- **Section 2.4:** the non-ROM imports list misses that `libmesh` and `libespnow` objects are
  needed to satisfy net80211's references (ESP-IDF links them too), and that the FTM
  calibration constants are referenced even with FTM off in this link.
- **Section 5, stage 2 size estimate** (2500 to 4000 lines, 3 to 5 weeks): about 2500 lines
  were written, in one session; the scan worked on the second kernel image flashed.
