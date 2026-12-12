# Radio stage 1a: PHY init inside the Linux kernel (2026-12-11)

## The question

"From a Linux kernel thread, call the PHY library entry `register_chipv7_phy(init_data,
cal_data, mode)` from ESP-IDF's `libphy.a` for esp32s31 and have it return, with dmesg showing
the PHY version string and no fault, ideally repeatable."

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0, ROM words at `0x2F800010` =
`00000020 00000000`). Software: our Linux 6.18 fork, branch `esp32s31-zero/radio-wip` on top of
`0f36d6c5`, XIP kernel, OpenSBI `0a3ea69`, u-boot `0144404e`; `libphy.a` from
`espressif/esp-phy-lib` `65cc4d05`; ROM symbol addresses from ESP-IDF `2ef4b3a9`.

Reference under plain ESP-IDF on the same board (`tools/idf-phy-ref`): `register_chipv7_phy`
with mode 2 (full calibration) returns 0 after 76.6 to 77.6 ms.

## The answer

Reached. `register_chipv7_phy` returns 0 from a kernel thread in 74 to 83 ms, with calibration
data that matches the ESP-IDF result to within run-to-run variation in all but a few bytes, in
10 of 10 boots after the last fix and 101 times in a row inside one boot. No fault, flash and
PSRAM keep working.

Besides linking the library in, three things were needed:

1. Supervisor identity megapages in `init_mm` for `0x20000000`, `0x20400000`, `0x20800000`,
   `0x2F000000` (SRAM) and `0x2F800000` (mask ROM), and a kernel thread that adopts `init_mm`.
2. The modem clock writes ESP-IDF makes in `esp_phy_common_clock_enable()` and
   `phy_module_enable()`: six registers.
3. Two PMU settings that ESP-IDF's `pmu_init()` makes at boot and our boot chain does not, each
   with its latch: the modem clock gating code of the active state, and
   `PMU_HP_ACTIVE_ICG_SYS_CLOCK_EN` latched by `UPDATE_DIG_ICG_SWITCH`. Without the second one
   the first write to a baseband register hangs the CPU inside the ROM, with no trap.

None of the other 80-odd register differences against ESP-IDF's boot state was needed for the
call to return. RF performance was not measured: nothing was transmitted or received.

```
s31radio: phy_version 102,c74ba24,Sep 24 2026,10:10:07
s31radio: clk: modem_conf=0000001d syscon clk_conf=10201002 clk_conf1=003be5ff power_st=64646400
s31radio: clk: lpcon clk_conf=00000005 power_st=66660000 pmu icg_modem=80000000 clk_state0=91580002
s31radio: phy: calling register_chipv7_phy(init=34666f9a cal=6c637d6f mode=2) stack=sram cpu1
s31radio: phy: #1 register_chipv7_phy returned 0 after 77277 us (sstatus before 00002022 after 00002022)
s31radio: phy: #1 cal[0..3]=66 00 00 00 cal[12..27]=22 00 bf 20 22 00 54 00 00 00 01 01 00 00 68 01 nonzero=225 crc32(cal[12..])=9e798544
s31radio: phy: after: ana_pll_ctrl0=0000074d rf_pwc=ffff0000 wifi_bb_cfg=10003802 i2c_ana_mst[0]=002f0669
```

(Pointers in kernel messages are hashed by `%p`. The version string is returned by
`get_phy_version_str()`; under ESP-IDF it is printed by `phy_init.c`, not by the library call.)

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local commits, not pushed):

- `arch/riscv/mm/init.c`: identity megapages in `swapper_pg_dir` under `CONFIG_ESP32S31_RADIO`.
- `drivers/platform/espressif/`: `Kconfig`, `Makefile`, `esp32s31-radio.c` (`/proc/s31radio`),
  `esp32s31-radio-call.S` (call on a private stack), `.gitignore` for the payload.
- `CONFIG_ESP32S31_RADIO=y` is set only in the Buildroot kernel build directory's `.config`.
  It is not in any defconfig.

Main repo (uncommitted):

- `tools/radio-payload/build.sh`, `sections.lds`, `exports.txt`, `imports.txt`: make
  `src/radio-payload/esp32s31-radio-payload.o` from `libphy.a`.
- `tools/radio-payload/sync-kernel.sh`: copy the changed kernel files and the payload into the
  Buildroot kernel build directory, set the config option, rebuild kernel and images. Files were
  copied into the build directory; `LINUX_OVERRIDE_SRCDIR` was not used, so the debug additions
  already in that directory (`/proc/s31regs`, `CONFIG_PROFILING`) are still in the image.
- `tools/idf-phy-ref/`: the ESP-IDF reference app.
- `scripts/capture.py`: 2 s write timeout (see traps).
- `docs/radio/ref/idf-2ef4b3a9-phy-only.txt`, `linux-radio-wip-boot-regs.txt`,
  `linux-radio-wip-post-phy-regs.txt`, `linux-radio-wip-phy-caldata.txt`.
- `docs/logs/2026-12-11_hw-radio-stage1a-phy.txt`: the console captures quoted below.

How the payload is made (`build.sh`):

1. `ld -r --whole-archive libphy.a` with a script that coalesces everything into `.text`,
   `.rodata`, `.data`, `.bss`.
2. Each undefined symbol becomes either a renamed kernel import (`phy_printf`,
   `rtc_clk_xtal_freq_get`, `sprintf` to `s31r_*` functions in the driver) or an absolute symbol
   from ESP-IDF's `esp32s31.rom*.ld` (143 of them). Anything else fails the build.
3. `objcopy --keep-global-symbols`: only the entry points stay global.
4. `e_flags` 0x3 to 0x1 (single-float ABI to soft-float), `.riscv.attributes` removed.
5. Every `R_RISCV_RELAX` relocation turned into `R_RISCV_NONE` (1670 of them).

Size: 32496 bytes text, 492 data, 1574 bss. xipImage 3831436 bytes of the 4 MiB slot.

How to run:

```
tools/radio-payload/build.sh && tools/radio-payload/sync-kernel.sh
scripts/flash.sh <port>
# on the board
echo clk > /proc/s31radio
echo phy > /proc/s31radio          # or: phy fresh x100, phy kmstack kmcal, phy cpu0
cat /proc/s31radio                 # register dump; /proc/s31radio_cal for calibration data
```

## Procedure

1. Reference under ESP-IDF. `tools/idf-phy-ref` calls `esp_phy_enable(PHY_MODEM_WIFI)` alone,
   with `register_chipv7_phy` wrapped (`-Wl,--wrap`) to print its arguments, the 128-byte init
   data, the calibration data before and after, the return value and time, and to dump the
   clock, PMU and modem registers at `app_main`, immediately before and immediately after the
   call. This isolates what the clock enable does (boot to pre) from what the PHY itself does
   (pre to post). No NVS, so the mode is 2 and the calibration data goes in zeroed.
2. Source reading for the meaning of the differences: `modem_clock_impl.c`, `modem_clock_ll.h`,
   `modem_syscon_ll.h`, `pmu_init.c`, `pmu_ll.h`, the register headers.
3. Build the payload and the driver; `ver` (library code only) and `r 2f800010 2` (ROM through
   the identity map) before anything touches hardware state.
4. `clk` then `phy`, one change per boot, each failure located before the next change:
   - silent hang: read the stuck core's PC and SP from the SoC bus monitor
     (`BUS_MONITOR_CORE_n_RCD_PDEBUGPC/SP` at `0x2D002000`) from the other CPU, disassemble the
     ROM ELF (`~/.espressif/tools/esp-rom-elfs/20260528/esp32s31_rev0_rom.elf`) at that PC;
   - fault: the kernel oops gives `epc`, `ra`, `badaddr`; map with `System.map`.
5. After the first success: variants, one per fresh boot (stack and calibration data in PSRAM,
   CPU 0, without the Wi-Fi power clock, without the PMU writes), a 100-call loop with the
   payload's memory restored before each call, md5sum of flash-backed files around it as the
   control for flash and PSRAM health, and an F-extension probe.
6. Compare the post-call registers and the calibration data with the ESP-IDF capture.

## Evidence

Raw captures: `docs/logs/2026-12-11_hw-radio-stage1a-phy.txt`. Reference:
`docs/radio/ref/idf-2ef4b3a9-phy-only.txt`.

ESP-IDF reference call:

```
I (3413) phy_init: phy_version 102,c74ba24,Sep 24 2026,10:10:07
PHYCALL init=0x4003af48 cal=0x2f07b5b0 mode=2 sizeof_init=128 sizeof_cal=1904
PHYRET 0 time_us 76584            (first capture: 77574)
```

Registers ESP-IDF changes between `app_main` and the call (all of them, in the dumped blocks):

| Register | Before | After | Meaning |
|---|---|---|---|
| `hp_sys_clkrst+0x1e0` MODEM_CONF | `00000025` | `0000001d` | modem root clock XTAL to PLL_F160M |
| `modem_syscon+0x04` CLK_CONF | `00201002` | `10201002` | bit 28 |
| `modem_syscon+0x0c` CLK_CONF_POWER_ST | `00000000` | `64646400` | clock domain gating map |
| `modem_syscon+0x14` CLK_CONF1 | `00000000` | `003be5ff` | PHY and calibration clock gates |
| `modem_lpcon+0x18` CLK_CONF | `00000001` | `00000005` | analog I2C master clock |
| `modem_lpcon+0x20` CLK_CONF_POWER_ST | `00000000` | `66660000` | clock domain gating map |

`MODEM_CONF` is outside the range the stage 0 capture dumped (it stopped at `+0x180`).

The PMU state that decides whether those gates open (`pmu+0x1c8` CLK_STATE0, read-only):

| State | `pmu+0x1c8` | Result |
|---|---|---|
| Linux at boot | `91080002` (modem code 0, switch 0) | hang |
| after `pmu+0x14 = 80000000`, `pmu+0x104 = 80000000` | `91480002` (code 2, switch 0) | hang |
| also `pmu+0x30 |= 08000000`, `pmu+0xf8 = 10000000` | `91580002` (code 2, switch 1) | works |
| ESP-IDF at `app_main` | `91580002` | |

The hang (b5, and b16 with no PMU writes): six samples 500 ms apart, all identical.

```
s31radio: wd: core1 pc=2f823ee6 sp=2f079f40 pc=2f823ee6 lastpc_before_exc=00000000
```

ROM at that address, in `phy_open_fe_bb_clk`:

```
2f823ee0:  lui  a5,0x20108
2f823ee4:  li   a4,-1
2f823ee6:  sw   a4,-896(a5)     # 0x20107c80, Wi-Fi baseband block
```

The stack pointer is 0xC0 below the top of the private stack: `register_chipv7_phy` called
straight into it. A store to a clock-gated modem register never completes and raises nothing.
The core takes no interrupts from then on.

The fault after the switch was latched by hand (b6), before `0x20800000` was mapped:

```
Unable to handle kernel access to user memory without uaccess routines at virtual address 20818018
epc : c02222f2 ra : c021f00a sp : 2f079f40
status: 00002120 badaddr: 20818018 cause: 0000000d
```

`c02222f2` is `phy_tsens_read_init+0x4` (library), called from `phy_rf_init`. `0x20818000` is
the temperature sensor. The library enables its clock itself (`0x20710030 |= BIT(30)`).

Runs after the fix:

| Boot | Variant | Return | Time |
|---|---|---|---|
| b7 | default (stack and calibration data in SRAM, CPU 1) | 0 | 74303 us |
| b8 | default | 0 | 79549 us |
| b9 | default | 0 | 77951 us |
| b10 | stack and calibration data in kmalloc memory (PSRAM) | 0 | 80995 us |
| b11 | 8 KiB kernel thread stack, calibration data kmalloc | 0 | 79337 us |
| b12 | `clk nowifipwr` | 0 | 76161 us |
| b13 | CPU 0 | 0 | 81561 us |
| b14 | default, then `phy fresh x100` | 0, 101 times | 74842 to 82752 us |
| b15 | default, then `ftest` | 0 | 77060 us |
| b17 | final full image | 0 | 77277 us |

b14 control: `md5sum /bin/busybox /usr/lib/libpython3.12.so.1.0` gave the same two sums before
and after the 101 calibrations.

Registers after the call, Linux against ESP-IDF (`linux-radio-wip-post-phy-regs.txt` against
`post_phy`): everything the PHY changes ends at the same value (`pmu+0x184` RF_PWC `ffff0000`,
`modem_syscon+0x18` `10003802`, `i2c_ana_mst+0x04..0x2c`, `ana_pll_ctrl0` gains bit 10), except
`i2c_ana_mst+0x00`: `002f0669` under Linux, `012f0669` under ESP-IDF (bit 24, see open items).

Calibration data, 1904 bytes, bytes 12 onward: two ESP-IDF runs differ from each other in 75
bytes; the Linux run differs from an ESP-IDF run in 86 bytes, 69 of them by 3 or less. Bytes
12, 16, 0x54 and four more track together and read like a temperature: 0x20 and 0x22 under
ESP-IDF, 0x22 to 0x2a under Linux, rising from 0x29 to 0x31 during the 100-call loop. Outside
that and bytes `0x1f8..0x1fa` (which also change completely between ESP-IDF runs), these are
further apart than the two ESP-IDF runs are from each other: offset `0x28` (`7d` against `a6`
and `ac`), `0xe0..0xe1` (`fa 1f` against `77 00` and `78 00`), `0xf2` (`13` against `92` and
`93`), `0xf4..0xf5` (`30 23` against `27 1e` twice). One Linux capture was compared.

F extension (b15): `fmv.w.x ft0, zero` in S-mode with FS = Initial runs and leaves
`sstatus = 80006022` (FS Dirty). So the core has F, it is usable from S-mode, and FS tracking
works. In all 110 calibrating calls `sstatus` read `00002022` before and after: the PHY init path
writes no F register.

## Measured and REJECTED (do not retry)

- "ROM PHY code needs M-mode (CSR or CLIC access)." Not in this path: 110 full calibrations,
  no illegal-instruction or access fault. The two failures were a clock gate and a missing
  mapping.
- "Setting the PMU modem gating code is enough" (the only PMU difference that looked relevant
  from the register names). `clk_state0=91480002`, hang in four boots (b2 to b5; the PC,
  `2f823ee6`, was captured in b5). The switch bit is needed as well.
- "ESP-IDF's whole PMU init, or all 89 differing registers, must be reproduced before the PHY
  can run." Two PMU fields and their latches were enough for the call to return with matching
  results.
- "The kernel stack in PSRAM is unusable while the PHY runs" (comment in GrieferPig's
  `-rtos.c`). Not for PHY init: b10 (32 KiB kmalloc stack, 80995 us) and b11 (the thread's own
  8 KiB stack, 79337 us) return 0 with the same results.
- "The calibration data buffer must be in internal SRAM." b10, b11: kmalloc memory works.
- "F registers must be saved around PHY init." FS stays Initial.
- "The Wi-Fi power clock (`modem_lpcon+0x18` bit 0, on under ESP-IDF) is needed." b12 without
  it: 0 after 76161 us.
- "The PHY's BBPLL calibration (`phy_bbpll_cal`, last step of the call) breaks XIP, because our
  flash clock is BBPLL/6 while ESP-IDF's is CPLL/4." Not observed: 110 calls, kernel text and
  userspace keep running, md5sums unchanged. Not proven harmless either (see open items).
- "`phy_init_param_set(1)` has to be called first." ESP-IDF does not call it on this chip
  (`SOC_PHY_COMBO_MODULE` is not defined for esp32s31); source reading, and the result matches
  without it.
- "Let the kernel's final link relax the library code." binutils 2.42 fails an assertion in
  `elfnn-riscv.c:5209` and segfaults while linking `vmlinux.unstripped`. With the
  `R_RISCV_RELAX` relocations neutralised it links.

## Measurement traps hit

- A core stuck on a gated register is silent: no oops, and it stops taking interrupts, so a
  timer on that CPU cannot report anything. Run the watchdog on the other CPU and read
  `0x2D002000 + 0x88 * cpu + 0x48` (PC) and `+0x4c` (SP). Needs `RCD_EN = 3` and the bus
  monitor clock (`hp_sys_clkrst+0x48` bits 0 and 4, already set by our boot chain).
- The same block's "lockup" registers (`+0x68..0x84`) hold the last traps of the core (cause,
  tval, address, privilege), not lockups. They showed `cause=0000000d tval=20818018` for the
  page fault and `cause=8` (ecall from user) otherwise.
- With one CPU stuck the other dies soon: the next cross-CPU IPI waits forever
  (`smp_call_function_many_cond`, seen from the RCU stall dump). A process that happened to be
  on the stuck CPU never gets its timers, so `wait_for_completion_timeout` in the writer did
  not time out in two runs. The driver now moves the writer to the other CPU first.
- A second `register_chipv7_phy` call in the same boot returns 0 after about 36 ms and leaves
  the calibration buffer all zero. It is not a second calibration. The `fresh` option restores
  the library's `.data`/`.bss` and the two ROM pointers at `0x2F07FC3C`; only then does every
  call calibrate (about 78 ms, 223 to 228 non-zero bytes from offset 12; ESP-IDF: 220).
- After a watchdog reset out of the hung state the board once stayed silent, and
  `scripts/capture.py` then blocked forever in `write()` (no reader on the USB endpoint). It
  has a 2 s write timeout now. A second reset brought the board back.
- `pkill -f capture.py` matched the shell running it and killed the test run (exit 144), the
  same trap as in the console bring-up record. Use `pgrep -f "[c]apture.py"`.
- Bytes 4..11 of the calibration data are the MAC address. The driver blanks them in
  `/proc/s31radio_cal` and does not log them; the reference file has them blanked.
- The stage 0 register capture stopped at `hp_sys_clkrst+0x180` and so missed `MODEM_CONF`
  (`+0x1e0`), the register that selects the modem root clock.
- `echo r 2f800010 2>/proc/s31radio` would be parsed as a stderr redirection. Quote the command.
- "can't run '/usr/libexec/esp-example-console': Exec format error" appears in every capture
  of this image, with or without radio commands. It is not related.

## Not determined, open

- RF function. Nothing was transmitted or received. The calibration fields that differ
  (`0x28`, `0xe0`, `0xf2`, `0xf4`) and the 80-odd PMU, regulator and clock registers still different from
  ESP-IDF (for example `pmu+0x34` HP regulator `c667f180` against `d00435f0`) may matter for
  RF quality. Stage 2 (scan) is the test.
- Whether the switch bit alone (without the modem code) would open the gates. Not tried.
- `i2c_ana_mst+0x00` bit 24 after the call: the last analog I2C transaction on that master was
  a read under Linux and a write under ESP-IDF, same block (0x69), register (6) and data (0x2f).
  Probably a register that already held the wanted value under Linux. Not traced.
- `modem_lpcon+0x08` and `+0x0c` (coex and Wi-Fi low-power clock selection) are `00000314` and
  `00000001` under ESP-IDF, zero here. Not needed for PHY init; Wi-Fi will want them.
- The rest of `esp_phy_enable()` was not run: `phy_track_pll_init()`, antenna update,
  `phy_module_disable()`, `phy_set_modem_flag()`, `phy_track_pll()`. Nor `phy_wakeup_init()`
  and `phy_close_rf()` (exported from the payload, never called).
- Whether the BBPLL calibration can ever disturb the flash clock. No failure in 110 runs is
  not a proof; moving the flash clock to CPLL as ESP-IDF does would remove the question.
- Whether the `0x2C000000` (cache registers) megapage is used by anything in this path. It was
  mapped from the start and never tested without.
- Whether a gated-register access can be made to fault instead of hang.
- Whether the PMU and modem settings survive a watchdog reset. Every test started from a
  reset; the boot-time dump was taken before any radio command.
- Why the board stayed silent once after a watchdog reset from the hung state.
- Whether the mask ROM uses F instructions in other paths (Wi-Fi MAC, Bluetooth).

## What a proper solution needs (this is an experiment)

- The identity megapages are in `init_mm` only. Radio code in interrupt context runs on
  whatever page table is active, so the leaves have to be in every mm and excluded from user
  mappings, as section 4 of the study says.
- The PMU and modem clock writes belong in the clock and power drivers (or the SPL), with
  reference counting, not in a proc handler. The PMU state should probably be set once at boot
  to what ESP-IDF's `pmu_init()` sets, after checking each field against PSRAM and flash needs.
- SRAM use is hardcoded (`0x2F070000` calibration data, `0x2F072000..0x2F07A000` stack) and
  not reserved in the device tree. PHY init does not need SRAM for either.
- `sstatus.FS` is switched on around the call and off after. Enough for PHY init; Wi-Fi code
  with real F use needs per-context save and restore.
- The payload build should fail on a library or ROM version mismatch; today it only checks
  that every symbol resolves.
- `CONFIG_ESP32S31_RADIO` is enabled by hand in the build directory.

## State of the board

Running Linux from `src/buildroot/output/images/s31_full_flash.bin` (built 2026-12-11 21:45
machine time, sha256 `5a2ba71b346a39a4...`), written at 0x0 with `scripts/flash.sh`: kernel
`radio-wip` plus the earlier debug additions, hello-python rootfs. Reset once more after the
last test; it boots to the shell and no radio command has been run since that reset.

## CORRECTION 2026-12-12 (from stage 2, `stage2-wifi-init-scan.md`)

- **The ICG switch strobe toggles.** "Measurement traps" and "What was built" above describe
  `clk` as setting `PMU_HP_ACTIVE_ICG_SYS_CLOCK_EN` and latching it with
  `UPDATE_DIG_ICG_SWITCH`. Writing that strobe a second time turns the latched switch off again
  (`clk_state0` `91580002` to `91480002`, and back on a third write), which is the state in
  which the first baseband access hangs the CPU. Running `clk` twice in one boot would have
  produced the stage 1a hang. Every stage 1a run used `clk` once per boot, so the results stand.
  The driver now reads `PMU_CLK_STATE0` and only strobes when the latch is not in the wanted
  state. The item "whether the PMU and modem settings survive a watchdog reset" stays open, and
  matters more now: a surviving latch plus a blind strobe would switch it off.
- **ROM delays were 8 times too short in stage 1a.** The ROM's `ets_delay_us` counts CPU cycles
  against `s_ticks_per_us` (`0x2f07fa2c`), which holds 40 after reset under our boot chain
  while the CPU runs at 320 MHz. ESP-IDF sets it to the CPU frequency. All stage 1a
  calibrations (and the `phy` command still) ran with 40. They returned 0 with plausible data,
  but the calibration bytes that differed from ESP-IDF "further apart than two ESP-IDF runs"
  (offsets `0x28`, `0xe0`, `0xf2`, `0xf4`) were measured under that condition; the comparison
  was not repeated with 320. Stage 2 calls `ets_update_cpu_frequency(320)` before anything
  else. The statement "the PHY init path writes no F register" is unaffected.
- **SRAM use.** `0x2f070000..0x2f07a000` (calibration data and stack of the `phy` command) is
  still used by that command only. Stage 2 keeps its heap at `0x2f050000..0x2f070000`.
- "What a proper solution needs", first item (identity megapages in every mm): done in stage 2.
