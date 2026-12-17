# Power stage 3, the idle frequency step: preparation (2026-12-17)

Status: **prepared, not run on the board.** Kernel written, built and booted in the
emulator. The board was not touched (a soak ran on it): no serial port, no ssh, no flash.
No QuickVolt was contacted.

The request: prepare stage 3 of `docs/power/idle-and-light-sleep-plan.md` (section 5): the
CPU clock from 320 MHz down to 40 MHz (80 if 40 is not allowed by the PSRAM clock coupling)
as a cpuidle state of the hart pair, in S-mode, without a boot chain change; a runtime switch
defaulting to off; counters; a way to read the clock registers; a measurement plan with a
QuickVolt bench supply, and a read-only logger for it.

## Result in short

- **40 MHz is allowed.** Our SPL runs the PSRAM at 125 MHz (MPLL 500 MHz / 4). ESP-IDF's rule
  for the S31 at or below 80 MHz is `cpu * 4 >= psram`: 160 >= 125. No PSRAM speed change
  around the switch is needed (ESP-IDF itself would skip its slow-down step here).
- **Design:** a cpuidle driver with two states, `WFI` and `WFI-LOWCLK`. In state 1 the last
  hart to enter, finding the other hart in state 1 as well, switches the shared clock down;
  the first hart to wake switches it back up before anything else runs. This is ESP-IDF's
  own dual-core scheme. A spinlock and a counter, no coupled cpuidle.
- **Default off** (`CPUIDLE_FLAG_OFF`). Switch: `echo on|off > /proc/s31idle`, or the
  standard `/sys/devices/system/cpu/cpuN/cpuidle/state1/disable`.
- Kernel branch `esp32s31-zero/idle-freq` (`e1d59d702`, local, not pushed) on
  `esp32s31-zero/sram-heap` (`c571cf7ef`). Text ends at `0xc03f7402`, 35,838 bytes below
  the 4 MiB megapage boundary (was 48,254); the atomic-edge scan finds nothing.
- **Emulator: passes**, the state switches 808 times in 20 s and back every time, the 80 MHz
  target and the inhibit work, no warning. The emulator stores the clock registers but does
  not model the clock, so it proves the logic and the register values, not the hardware
  effect (section "Emulator").
- Expected gain at full residency (datasheet, both cores in WAITI): 25 to 13 mA at 3.3 V,
  about 1.5 C on the sensor. With the radio idle power at 50 to 120 mA this is a small step;
  the QuickVolt is what can show it.

## Facts found

### PSRAM clock and the coupling rule

| Fact | Source |
|---|---|
| PSRAM bus clock 125 MHz: MPLL 500 MHz, divider 4 | U-Boot `esp32s31-zero/flash-32mb` (`be761e90`), `board/espressif/esp32s31/spl_psram.c:105, 257-262, 282-291` |
| PSRAM controller clock from the MPLL | same file `:156-170` |
| ESP-IDF's S31 rule: PSRAM clock below 4 x AXI, AXI = CPU at or below 80 MHz, so `cpu * 4 < psram` is the forbidden case | IDF `components/esp_hw_support/clk_utils.c:26-45` |
| ESP-IDF calls the slow-down only when that rule fails | same file `:62-70`, `:84-91`; called around the switch in `components/esp_pm/pm_impl.c:711, 723` |
| `CONFIG_SPIRAM_SPEED` is the bus clock (MPLL / divider), the same quantity as our 125 | IDF `components/esp_psram/esp32s31/Kconfig.spiram:19-43`, `components/esp_psram/device/esp_psram_impl_ap_hex.c:450` |

At 40 MHz: 4 x 40 = 160 >= 125, allowed with 28 % margin. At 80 MHz: 320 >= 125.
The flash clock is BBPLL / 6 = 80 MHz (plan section 2d) and does not depend on the CPU clock.

### The register sequence

HP_SYS_CLKRST at `0x20587000` (IDF `components/soc/esp32s31/register/soc/hp_sys_clkrst_reg.h:16-128`,
`..._struct.h:19-133`):

| Offset | Register | Fields |
|---|---|---|
| `0x00` | SOC_CLK_SEL | [1:0] 0 XTAL, 1 CPLL, 2 RC_FAST, 3 PLL_F240M |
| `0x04` | CPU_FREQ_CTRL0 | [7:0] divider - 1, [10:8] numerator, [13:11] denominator |
| `0x08` | MEM_FREQ_CTRL0 | [0] divider - 1 (of CPU_CLK) |
| `0x0c` | SYS_FREQ_CTRL0 | [7:0] divider - 1 (of CPU_CLK) |
| `0x10` | APB_FREQ_CTRL0 | [7:0] divider - 1 (of SYS_CLK) |
| `0x14` | ROOT_CLK_CTRL0 | [0] SOC_CLK_UPDATE, write 1, clears itself |

ESP-IDF's sequence for both directions: set the CPU, MEM, SYS and APB dividers, select the
source, set SOC_CLK_UPDATE and wait for it to clear (IDF
`components/esp_hw_support/port/esp32s31/rtc_clk.c:178-197` to the crystal, `:235-292` to
the CPLL; `clk_ll_bus_update()` in `components/esp_hal_clock/esp32s31/include/hal/clk_tree_ll.h:610-614`).
The fast path keeps the PLL running (`rtc_clk.c:521-539`). Our SPL does the same once at boot
(`spl_clk.c:133-169`) and reads back as below in the emulator.

| Configuration | SEL | CPU | MEM | SYS | APB | Words (0x04, 0x08, 0x0c, 0x10, 0x00) |
|---|---|---|---|---|---|---|
| boot, 320 MHz | CPLL | /1 320 | /2 160 | /3 106.7 | /2 53.3 | `0 1 2 1 1` |
| low 40 MHz | XTAL | /1 40 | /1 40 | /1 40 | /1 40 | `0 0 0 0 0` |
| low 80 MHz | CPLL | /4 80 | /1 80 | /1 80 | /2 40 | `3 0 0 1 1` |

The driver reads the boot words at init, refuses state 1 unless the source is CPLL with
divider 1, and changes only the divider and source fields.

ESP-IDF's dual-core scheme (`pm_impl.c`): each core holds a "CPU max" lock while it is not
idle; the idle hook releases it (`:1352-1374`), the mode drops when the last lock goes
(`do_switch`, `:680-740`), and the first interrupt on either core takes it again
(`esp_pm_impl_isr_hook`, `:1377-1398`, `leave_idle` `:776`). It switches while the other core
is in WAITI; there is no stall of the other core on this chip and no
`SOC_CLK_ROOT_CLK_SWITCH_PROTECT` (absent from IDF `components/soc/esp32s31/include/soc/soc_caps.h`).

### What changes with the CPU and APB clock

| Consumer | Clock it uses | Effect of the low state | Source |
|---|---|---|---|
| UART0 baud | crystal (SCLK_SEL = XTAL), rate read once | none | LNX `drivers/tty/serial/esp32_uart.c:97-101, 777`; `esp32s31.dtsi:159` (clocks = xtal) |
| I2C0 | core clock parent crystal | none; register access through APB only | LNX `drivers/i2c/busses/i2c-esp32s31.c:964-1007`; `esp32s31.dtsi:338-342` |
| Systimer (clocksource, clockevent, `sched_clock`) | crystal, 16 MHz | none | LNX `drivers/clocksource/timer-esp32s31-systimer.c:243-257`; SPL `spl_clk.c:180-191` |
| USB Serial/JTAG | PHY from BBPLL 48 MHz, registers on APB | none in idle; nothing runs while low | plan section 6; LNX `drivers/tty/serial/esp32_acm.c` (no clock code) |
| PSRAM, flash | MPLL, BBPLL | none (rule above) | above |
| Wi-Fi, Bluetooth modem | own clocks, `SOC_MODEM_CLOCK_IS_INDEPENDENT`, `SOC_MODEM_APB_CLOCK_IS_INDEPENDENT` | none expected | IDF `soc_caps.h:534-535` |
| ROM ticks-per-microsecond (radio delay loops) | constant 320 passed at init | **left at 320**: no radio code runs while the clock is low | LNX `drivers/platform/espressif/esp32s31-radio.c:456-457, 483, 831, 1140`; GLUE `s31_glue.c:741-742` |
| CLINT `MTIME` / `rdtime` (`timebase-frequency` 320 MHz) | CPU clock | counts 8x slower while low; it already stops in `wfi`, and nothing uses it while the systimer is the clocksource | plan 1.5; `esp32s31.dtsi:33` |
| `udelay` | `rdtime` | not called while low | LNX `arch/riscv/lib/delay.c` |
| Common clock framework rates (`clk_summary`) | cached | still say 320 while low; the driver does not touch the clock framework | LNX `drivers/clk/clk-esp32s31.c:194-275` |

Why the ROM constant can stay at 320: the switching hart does nothing between the switch and
`wfi`; the other hart is in `wfi`; the first hart to wake switches up with interrupts still
masked, inside the cpuidle enter function, before `cpuidle_enter_state()` re-enables
interrupts. Every interrupt handler, radio thread and ROM delay therefore runs at 320 MHz.
The only code at 40 MHz is the driver's own entry and exit path.

### Bluetooth and the CPU lock

- ESP-IDF's controller takes an `ESP_PM_CPU_FREQ_MAX` lock while awake only under
  `CONFIG_PM_ENABLE` (IDF `components/bt/porting_btdm/controller/btdm_common/src/btdm_lp.c:98-100,
  313-329, 621-642, 683-705`). Our reference build has `# CONFIG_PM_ENABLE is not set`
  (`src/idf-apps/bt-hci-ref/sdkconfig:2718`) and controller sleep on (`:1526`). So no lock
  call is compiled into the payload, and the glue's Wi-Fi PM lock hooks are empty
  (`tools/radio-payload/glue/s31_glue.c:578-579`).
- The plan's condition "only with BLE asleep or off" holds in the current image: controller
  sleep is on.
- The real coupling is the controller's wake deadline: on a wake from sleep the library has 5
  to 15 us to program the modem's low-power timer (`docs/debugging/2026-12-13_bt-controller-stall.md`).
  If the wake interrupt arrives with the clock low, the switch up comes first. Its cost on the
  chip is not known (in the emulator 5 us, which is emulator time). A missed target is
  rewritten by the glue and counted (`bt stat`: "targets missed N, rescued N"), so the A/B
  test watches that counter.

### How the radio can veto the low state

Two mechanisms, neither wired into the radio driver yet:

1. `esp32s31_idlefreq_inhibit(true|false)` (`include/linux/soc/espressif/esp32s31-idle.h`),
   a counter. While it is non-zero, state 1 is entered but the clock is not switched
   (counted as `inhibited`). Natural callers: the glue's `wifi_pm_sleep_lock_acquire/release`
   (empty today), or the Bluetooth controller's wake and sleep callbacks (in the payload), or
   the radio driver around a measurement. `echo "inhibit 1|0" > /proc/s31idle` is the same
   by hand.
2. PM QoS: a `cpu_latency_qos` request below state 1's exit latency (20 us) makes the menu
   governor never choose it. Standard; usable from user space through `/dev/cpu_dma_latency`.

Recommendation: wire neither until the board shows a need (missed wake targets, beacon loss,
throughput or BLE rate changes in the A/B below).

## Design

Kernel branch `esp32s31-zero/idle-freq` (`e1d59d702`), one commit:

| File | What |
|---|---|
| `drivers/cpuidle/cpuidle-esp32s31.c` | the driver |
| `drivers/cpuidle/Kconfig.riscv`, `Makefile` | `CONFIG_ESP32S31_CPUIDLE` (needs `ARCH_ESPRESSIF`, excludes `RISCV_SBI_CPUIDLE`) |
| `include/linux/soc/espressif/esp32s31-idle.h` | the inhibit call |

This repository: `board/radio/linux-idlefreq.fragment` (`CPU_IDLE`, menu governor, the
driver), `configs/radio-32m-idlefreq.fragment` (for `build-radio-32m.sh` once the branch is
pushed; not usable before), `tools/power/emu-idlefreq-job.sh`, `tools/power/qv-log.py`,
`scripts/emu-boot.py` (`--kernel`, `--job-extra`).

### States

| | name | exit latency | target residency | flags |
|---|---|---|---|---|
| 0 | `WFI` | 1 us | 1 us | none (the framework does the RCU-idle part) |
| 1 | `WFI-LOWCLK` | 20 us | 2000 us | `CPUIDLE_FLAG_OFF`, `CPUIDLE_FLAG_RCU_IDLE` |

The menu governor (tickless kernel) picks state 1 only for a predicted idle period above
2 ms, and never when a PM QoS limit is below 20 us. Both numbers are placeholders until the
switch cost is measured on the chip.

### Last hart in, first hart out

```
state 1 enter (IRQs off):
  lock; n_in_low++
  if n_in_low == num_online_cpus() and clock high and not broken:
      if inhibit: count it
      else: dividers, source, SOC_CLK_UPDATE, wait (bounded); clock low
  unlock
  wfi                       (only this part is RCU-idle)
  lock; n_in_low--
  if clock low: restore the boot words, SOC_CLK_UPDATE, wait; clock high
  unlock
```

- Only harts in state 1 count. A hart in state 0 (the governor predicted a short idle) or
  running keeps the clock high.
- Races: the switch and the counter are under one raw spinlock, so a hart that wakes while
  the other is switching down waits and then switches up. A hart that wakes into a high clock
  only decrements.
- CPU hotplug: with hart 1 offline the single hart switches alone.
- `SOC_CLK_UPDATE` that does not clear within 100,000 reads: the boot words are written back,
  the driver marks itself broken and stops switching (`broken 1` in `/proc/s31idle`, `on`
  refused).
- Coupled cpuidle (`CONFIG_CPU_IDLE_COUPLED`) was not used: it makes the harts wait for each
  other with IPIs and polling to enter together, which costs wakeups and gains nothing here,
  because nothing per hart is lost in this state; the last-in scheme needs no rendezvous.

### `/proc/s31idle`

Read: target, inhibit count, whether the clock is low now, per CPU whether state 1 is
enabled and its entries, `last_in` (entries that found the other hart in state 1),
`inhibited`, `down`, `up`, `up_by_cpuN`, `low_time_us` (time with the clock low), average and
maximum switch time down and up in ns (`sched_clock`, the 16 MHz systimer: ns x 16 / 1000 =
ticks), the longest `SOC_CLK_UPDATE` wait in reads, and the clock registers: `now` (read at
the time of the read, so always high), `high` and `low` (the words used) and `readback` (read
from the hardware right after the last switch down: **the proof that the state was
entered**), each decoded to source and kHz.

Write: `on`, `off`, `target 40|80` (only while off), `inhibit 1|0`, `selftest`, `reset`.

`selftest` (only while state 1 is off): `stop_machine` parks the other hart, the calling hart
times a 200,000-iteration loop at the boot clock, switches down, times it again, switches up.
On the chip the second time should be about eight times the first (four at 80 MHz). That is
the hardware proof that the clock changes; in the emulator both are equal.

Counter costs: two `sched_clock` reads per switch (systimer, a lock and a poll, at the low
clock on the way up). They add to the wake latency; if the Bluetooth wake counter objects,
they are the first thing to remove.

## Emulator

`esp-emu` 1.5.0, device tree and root filesystem of `src/out-radio-32m-isa` (what the board
runs), job `tools/power/emu-idlefreq-job.sh`, capture `docs/logs/2026-12-17_emu-idlefreq.txt`.

- First run with the board kernel: boot passes, driver `esp32s31_idle`, governor `menu`, state
  1 off, nothing switches. The job then hung in `selftest`: in the emulator the Bluetooth task
  spins on hart 1 without yielding (known, `scripts/emu-boot.py` header), so `stop_machine`
  never gets hart 1. With the spinning hart 1 is also never idle, so state 1 could not have
  switched either. Not a driver fault; on the board that task sleeps.
- Second run with the same kernel built with `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y` (an
  emulator-only image, `src/out-radio-32m-idlefreq/emu/`), PASS in 77 s:

| Step | Result |
|---|---|
| off, 10 s | 0 entries into state 1, 0 switches, registers = boot words |
| `selftest` | `SOC_CLK_UPDATE` clears, ok 1; loop 10,005,187 ns at both clocks (not modelled) |
| `on`, 20 s | state 1 entries 810 (cpu0) and 20 (cpu1); `last_in` 808, `down` 808, `up` 808 (802 by cpu0, 6 by cpu1); `low_time_us` 19,912,929 of about 20 s; `readback` = `0 0 0 0 0` [XTAL, 40 MHz everywhere]; `now` = boot words |
| `target 80` while on | refused (EBUSY); after `off` accepted |
| `on` at 80, 10 s | 409 more switches; `readback` = `3 0 0 1 1` [CPLL, CPU 80, MEM 80, SYS 80, APB 40] |
| `inhibit 1`, `on`, 5 s | 206 entries counted as `inhibited`, no switch |
| kernel log | no oops, BUG, WARNING, RCU stall or "leaked IRQ state" |

What the emulator cannot show: whether the chip accepts the sequence, the real switch time,
what the PSRAM, the caches, the USB console, the radio and the JTAG do at 40 MHz, the
current, and the radio's behaviour (not modelled). Switch times in the log (7.2 us down,
5.1 us up) are emulator time.

Third run, the board kernel itself (without the emulator-only option, the image of
"Build" below): PASS in 37 s, driver registered, state 1 off on both CPUs, no switch.

## Build

Disk was too short for a full Buildroot output (3.4 GB free on `/` while this was done; an
output is 8.6 GB). The kernel was built out of tree from the worktree, with the toolchain,
the configuration and the radio payload of `src/out-radio-32m-sram`, then packed like
`tools/radio-payload/pack-nonxip-32m.sh` does:

```
R=$PWD; W=src/linux-idlefreq                       # worktree of esp32s31-zero/idle-freq
KB=$R/src/out-radio-32m-idlefreq/build/linux-idlefreq
SR=src/out-radio-32m-sram/build/linux-c571cf7efc7abb80f6532b88a71418e20e338292
export PATH=$R/src/out-radio-32m-sram/host/bin:$PATH
cp $SR/drivers/platform/espressif/esp32s31-radio-payload.o_shipped $W/drivers/platform/espressif/
mkdir -p $KB && cp $SR/.config $KB/.config
$W/scripts/kconfig/merge_config.sh -m -O $KB $KB/.config board/radio/linux-idlefreq.fragment
M="make -C $W O=$KB ARCH=riscv CROSS_COMPILE=riscv64-esp-linux-musl- KBUILD_BUILD_USER=buildroot KBUILD_BUILD_HOST=buildroot"
$M olddefconfig && $M -j6 Image
scripts/atomic-edge-scan.py --objdump $R/src/out-radio-32m-sram/host/bin/riscv64-esp-linux-musl-objdump --page 0x400000 $KB/vmlinux
OUT=$R/src/out-radio-32m-idlefreq/images; BSP=$R/src/out-radio-32m-sram/host/share/esp-linux-bsp
cp $KB/arch/riscv/boot/Image $KB/System.map $OUT/
cp src/known-good-32m-sram-1/esp32s31-zero.dtb src/known-good-32m-sram-1/rootfs.cramfs $OUT/
$BSP/tools/gen_fit_kernel.sh -c $BSP/configs/esp32s31-layout.cfg -k $OUT/Image -d $OUT/esp32s31-zero.dtb -O $OUT/fit_kernel.itb
# flash_args: 0x300000 esp32s31-zero.dtb, 0x500000 fit_kernel.itb, 0xC00000 rootfs.cramfs
python3 scripts/emu-boot.py --work <dir> --out out-radio-32m-isa --kernel $OUT/fit_kernel.itb
```

The configuration differs from the board's kernel in exactly three lines: `CONFIG_CPU_IDLE=y`,
`CONFIG_CPU_IDLE_GOV_MENU=y`, `CONFIG_ESP32S31_CPUIDLE=y`. Atomic-edge scan: 3768 atomic
instructions, none within 18 bytes before a megapage boundary. `fit_kernel.itb` 5,434,916
bytes of the 7 MiB slot.

`src/out-radio-32m-idlefreq/images/SHA256SUMS`:

```
4c82b850ba5ec7a584ef75364d53ce5341d6a229940a2866e7e055a10943da2e  Image
7fcf377923bd2ecec83856137dc371874c87aeae538aa4a5f56c8bd856b18641  fit_kernel.itb
1ca23e2668116c7f07abb5848bec7a9e3f1ca25f72036def724fd8d632766569  esp32s31-zero.dtb
23815589394253441efae99bbffe055d446c42e8ef9ac60b08ccb2e8723d5082  rootfs.cramfs
```

Device tree and root filesystem are the board's (`src/known-good-32m-sram-1/`, identical to
`src/out-radio-32m-isa`); only the kernel slot changes.

## Board test: flash and restore

Only the kernel slot (`0x500000`); device tree, root filesystem and boot chain stay.

```
# before: what the board runs must be src/known-good-32m-sram-1 (check its MANIFEST against
# /proc/version or the FIT hash); keep that set as the restore target
FLASH32=1 BR_OUT=out-radio-32m-idlefreq tools/radio-payload/flash-radio.sh <port> kernel-only --dry-run
FLASH32=1 BR_OUT=out-radio-32m-idlefreq tools/radio-payload/flash-radio.sh <port> kernel-only
# restore
FLASH32=1 BR_OUT=out-radio-32m-sram tools/radio-payload/flash-radio.sh <port> kernel-only
# or by esptool from src/known-good-32m-sram-1 (its RESTORE.txt)
```

The dry run was made here (with `/dev/null` as the port, nothing opened): it writes
`fit_kernel.itb` with the sum above at `0x500000`. With state 1 off by default, the new kernel
behaves like the old one plus cpuidle's state 0 (plain `wfi` through the cpuidle framework);
a first boot is low risk. After acceptance, copy the images into
`src/known-good-32m-idlefreq-1/` with a `RESTORE.txt`.

### Order of the first session on the board

1. Boot, `dmesg | grep s31idle`, `cat /proc/s31idle` (state 1 off, boot words
   `0 1 2 1 1`), `cat /sys/devices/system/cpu/cpuidle/current_driver`.
2. A short idle window with state 1 off against the old kernel's figures (interrupt rates,
   temperature, ping): cpuidle's state 0 must cost nothing.
3. `echo selftest > /proc/s31idle` **with the USB console open and JTAG at hand**: the first
   real switch. Expect `selftest ok 1` and a low-clock loop about 8x the high one. If the
   console dies here, the board is reset by esptool and boots with state 1 off.
4. `echo on > /proc/s31idle`, one minute, `cat /proc/s31idle`: `down` equal to `up` (or one
   more down while reading), `readback` `0 0 0 0 0`, switch times.
5. Then the measurement plan below.

If the selftest hangs: OpenOCD (`board/esp32s31-builtin.cfg`) to read `0x20587000..0x14`
and both harts' PCs; JTAG works while Linux runs (CLAUDE.md).

## Measurement plan

All A/B as A B A B, each window after 5 minutes of settling, same uptime range, room
temperature noted. "A" is `off`, "B" is `on` (40 MHz); a third arm at 80 MHz once 40 works.
Conditions as in the stage 1-2 record: joined, `hci0` up and not scanning, nothing running
but the logger. Do each with Wi-Fi power save on (the case where the CPU share matters,
receiver mostly off) and off.

| Measure | How | Pass |
|---|---|---|
| Supply current and power | `tools/power/qv-log.py` (below), 5 min windows | B below A by more than the A-A spread |
| Die temperature | the logger's board side, or `temp1_input` | B below A (predicted 1 to 2 C at full residency) |
| Residency | `/proc/s31idle` `low_time_us` over wall time; `last_in`, `down` per second; cpuidle `usage`, `time` per state | report; low time should approach the idle share of `/proc/stat` |
| Switch cost | `switch_down_ns`, `switch_up_ns` avg and max; `selftest` ratio | report; sets the exit latency and target residency |
| Ping from the workstation | `ping -c 50 -q <addr>` | B average within a few ms of A |
| Wi-Fi throughput | `s31soak <host>:8731 4` with `scripts/soak-server.py` | B within 3 % of A (state 1 is not chosen under load) |
| BLE scan rate | `s31bt lescan 10` twice | B within the A spread |
| Bluetooth wake deadline | `echo "bt stat" > /proc/s31radio`: targets missed, rescued | no more misses in B than in A |
| Wi-Fi beacons | `wifi stat`, disconnect events, source 122 rate | no beacon loss, no disconnect |
| USB console | `scripts/console-stress.py <port> tx` and `rx` | exact in both directions |
| Regression, 30 min | `tools/soak/soak-mixed.sh` shortened (exec loop, transfers, scans) with state 1 on | no oops, stall, failed transfer; `broken 0` |
| JTAG | OpenOCD attach while state 1 is on | attaches; note if it needs `inhibit 1` |

Board-side counters the logger cannot see: run `cat /proc/s31idle` and
`grep -E 'systimer|s31radio|IPI' /proc/interrupts` before and after each window.

### Powering the board from the QuickVolt

The board has no battery or VBAT circuit: USB VBUS goes through diode D1 to the 5V net, an
MP1605 buck makes 3.3 V, and the castellated pads carry 5V, GND and 3V3
(`docs/hardware/README.md:81, 97-98`).

**Mode 1, recommended: QuickVolt on the 5V pad at about 5.2 V, USB cable still connected for
the console and JTAG.** D1 is then reverse biased and the supply carries the whole board,
including the buck's losses and the LED's idle current. Settings, all by hand on the supply:
5.2 V, current limit 0.6 A or more (Wi-Fi transmit peaks; a limit hit browns the board out),
output on, then plug USB in.

Checks before trusting a number:

1. **The supply carries everything.** Step the supply from 5.0 to 5.2 V with USB connected.
   Once the supply dominates, its **power** (V x I) stops changing; its current falls about
   4 % with the higher voltage because the buck's input current goes as 1/V, so compare
   power, not current. An inline USB meter on the cable, if one is at hand, should read close
   to 0 mA.
2. **The ground loop.** The QuickVolt's shunt sits in its return leg; "anything that connects
   the load return to GND directly bypasses the shunt" (quickvolt-firmware
   `docs/HARDWARE_OVERVIEW.md:29, 40`). With USB connected, the board's GND is the
   workstation's GND. If the QuickVolt's own input supply shares a ground with the
   workstation (same earthed adapter, a USB-powered supply from the same host, a common
   bench ground), part of the return current flows through the USB cable instead of the
   shunt and the reading is low by an unknown fraction. Use a floating supply for the
   QuickVolt, and check once: the same board state read with USB connected and with USB
   unplugged (board on Wi-Fi only) must agree within the noise. If it does not, mode 1
   needs a USB isolator in the cable, or mode 3.
3. The resolution: one ADC count is 0.156 mA, telemetry every 150 ms
   (quickvolt-firmware `components/network/qv_httpd.c:4754`; slower while the supply is in
   its low-power mode). The predicted step is 12 mA at 3.3 V, about 9 mA at 5.2 V at 80 %
   buck efficiency: well above it.

**Mode 2, chip only: QuickVolt at 3.3 V on the 3V3 pad, USB unplugged.** Leaves out the buck
and the LED; the board is reached over Wi-Fi only (ssh), no console, no JTAG, no flashing
(the board must be back on USB for esptool). Risk to check in the MP1605 datasheet before
trying: with its input unpowered, 3.3 V on its output can back-feed through the high-side
switch's body diode into the 5V net (and the LED), which both loads the supply and may stress
the converter. USB must stay unplugged in this mode, or the buck and the supply fight.

**Mode 3, Wi-Fi only on the 5V pad**: as mode 1 with USB unplugged. No ground loop, no
console. Use it to validate mode 1 (check 2).

Question for the owner (also in the list at the end): which mode, whether the QuickVolt's
input is floating relative to the workstation, and whether a USB isolator or an inline USB
meter is at hand.

### `tools/power/qv-log.py`

Read only by construction: it opens `ws://<supply>/ws` **without credentials** (the firmware
sends telemetry to such a socket and refuses commands from it), never sends a frame, and
reads `GET /api/status` once. There is no code that sets a voltage, a current limit, the
output or ownership. It warns, and only warns, when the output is off or the setpoint differs
from `--expect-volts`.

```
tools/power/qv-log.py --qv <supply> --out <dir>/A1 --label A1 --seconds 300 \
    --board root@<board> --board-every 10 --expect-volts 5.2
```

Writes `qv.csv` (each telemetry frame), `board.csv` (one ssh session for the whole run, a
shell loop on the board: temperature, `/proc/stat` jiffies, the `/proc/s31idle` counters,
cpuidle usage and time per state), `status.json`, and `summary.txt` (mean, median, min, max of
current and power; board counter deltas). The ssh session is Wi-Fi traffic every 10 s; run
A and B the same way. Tested only against a local mock of the firmware's `/ws` and
`/api/status` (21 frames in 3 s, no frame sent by the client, no Authorization header); never
against a real supply.

## Risks

1. **The chip refuses or mishandles the switch** (a hang at the first `SOC_CLK_UPDATE`, or a
   PSRAM fault at 40 MHz). Mitigation: off by default, `selftest` first with the console and
   JTAG ready, bounded wait with write-back. A hang in the middle of a switch needs a reset;
   the next boot has state 1 off.
2. **Bluetooth wake deadline**: switch-up time added to a 5 to 15 us budget. Watch `bt stat`;
   then remove the timing reads from the switch-up path, or inhibit while the controller is
   awake.
3. **Wi-Fi**: frames and interrupts during the switch; ESP-IDF does the same switch with Wi-Fi
   active, and the modem clocks are independent. Watch beacons, disconnects, throughput.
4. **USB console and JTAG** at 40 MHz APB: expected to work (the PHY runs from the BBPLL and
   nothing touches the console while the clock is low); untested.
5. **Throughput**: the governor should not choose state 1 under load. The stage 1 record
   showed tickless idle already costs download rate; this may add to it if short idle gaps are
   mispredicted. Compare A and B.
6. **The 4 MiB text margin** is now 35,838 bytes.
7. **The atomic instruction fault** (CLAUDE.md): the driver's spinlock is in megapage-mapped
   text; the build check covers it.

## Not determined

- Whether the chip switches as ESP-IDF does under our boot chain, and its real switch time.
- The power gained; whether the sensor resolves it (predicted 3 to 4 codes at full residency).
- What the radios do with frequent switches; the BLE scan rate under the low clock.
- Whether the 80 MHz target saves usefully more than nothing and less risk than 40.
- Whether OpenOCD and the USB console behave with the clock switching under them.
- Whether `MEM_CLK` at 40 MHz slows radio DMA into internal SRAM measurably (ESP-IDF runs
  Wi-Fi at 40 MHz under DFS, so it is not expected).
- The meaning of `SOC_MODEM_CLOCK_WIFI_BB_80X1_AS_APB` (IDF `soc_caps.h:537`) for us.

## Questions for the owner

1. Flash the kernel slot with `src/out-radio-32m-idlefreq` for the board session (after the
   soak), restore target `src/known-good-32m-sram-1/`?
2. Power mode for the QuickVolt: 1 (5V pad, USB connected), 2 (3V3 pad, USB unplugged) or 3
   (5V pad, Wi-Fi only); is the QuickVolt's input supply floating relative to the workstation;
   is a USB isolator or an inline USB meter available?
3. Push `esp32s31-zero/idle-freq` to the fork so that `configs/radio-32m-idlefreq.fragment`
   can build it reproducibly?

## RESULT (2026-12-17, on the board)

**Pass.** The kernel slot (`0x500000`) holds the stage 3 kernel (`fit_kernel.itb`
`7fcf3779...`, set `src/known-good-32m-idlefreq-1/`); the board boots with state 1 **off**.
Boot FIT (sibling's trimmed OpenSBI) and SPL as in `src/known-good-32m-sram-2/`, not written.
Raw log: `docs/logs/2026-12-17_hw-idlefreq-ab.txt`. No current meter yet: the die temperature is
the only power figure.

### First switch on the chip

- Block B is still added at boot: `s31radio: mem: block B 2f02c000..2f030000 added ..., pool
  198144 bytes`.
- `selftest`: loop 1,877,312 ns at 320 MHz, 15,009,125 ns at 40 MHz, ratio **7.995** (boot 2:
  1,876,687 and 15,009,188, 7.998). The clock really goes to 40 MHz and back.
- `readback` after a switch down: `0 0 0 0 0` [XTAL, CPU, MEM, SYS, APB 40 MHz];
  `update_polls_max 0` (SOC_CLK_UPDATE clears at the first read).
- **Switch time 9.4 to 9.8 us each way on average, 14 to 16 us at most** (both directions measured
  at the low clock for the most part, and including two systimer reads each). That is longer than
  the emulator suggested and of the order of the Bluetooth wake budget (5 to 15 us); see below.

### A/B

Procedure per phase: set the state and Wi-Fi power save, reset the counters, 10 minutes of
settling (temperature every 60 s), a 2 minute window (temperature every 10 s, counters before and
after), then 50 pings from the workstation, `s31soak <host>:8731 4`, `s31bt up`, two passive 10 s
scans, `bt stat`, `wifi stat`, a console echo through the logger. Phases in order 1A 1B 1A2 1B2
1Aps 1Bps (boot 1), reboot, 2A 2B (boot 2). `hci0` up and not scanning during the windows; a
serial logger held the console throughout; one ssh session per window. Room temperature not
measured.

| Phase | Step | Power save | Die temp, window mean (range), C | Low-clock share | Switches/s | Timer irq/s cpu0/cpu1 | Ping avg/max ms, loss | TCP down/up kbit/s | BLE reports per 10 s |
|---|---|---|---|---|---|---|---|---|---|
| 1A | off | off | 49.96 (49.3-51.1) | 0 | 0 | 16.5 / 9.6 | 7.9 / 35.5, 0 % | 29125 / 14286 | 549, 516 |
| 1B | on | off | **45.43** (45.4-45.8) | 0.957 | 33.8 | 16.0 / 9.1 | 6.8 / 14.3, 0 % | 29779 / 14172 | 509, 501 |
| 1A2 | off | off | 50.84 (50.7-51.1) | 0 | 0 | 16.3 / 9.8 | 7.1 / 13.7, 0 % | 29248 / 14701 | 552, 533 |
| 1B2 | on | off | **45.39** (45.0-45.8) | 0.955 | 35.2 | 17.0 / 10.1 | 6.3 / 12.8, 0 % | 27327 / 14661 | 503, 551 |
| 1Aps | off | on | 39.76 (38.4-41.4) | 0 | 0 | 16.0 / 12.2 | 225.6 / 596.7, 0 % | 20998 / 14294 | 1177, 1185 |
| 1Bps | on | on | **35.67** (34.9-37.1) | 0.950 | 32.2 | 15.7 / 12.3 | 219.1 / 600.8, 0 % | 24596 / 14448 | 1188, 1148 |
| 2A | off | off | 51.02 (50.7-51.1) | 0 | 0 | 16.6 / 9.4 | 15.2 / 438.0, 0 % | 26968 / 14530 | 447, 456 |
| 2B | on | off | **45.54** (45.0-46.7) | 0.956 | 34.4 | 16.4 / 9.6 | 7.3 / 17.3, 0 % | 28513 / 12875 | 482, 488 |

- **Die temperature: 4.4 to 5.6 C lower with the step on**, every time, in both boots, with power
  save off (50.0 to 51.0 against 45.4 to 45.5) and on (39.8 against 35.7). The plan predicted 1.4
  to 1.8 C from the datasheet's WAITI rows (25 to 13 mA). Five degrees is three times that; by the
  plan's weak calibration (0.12 to 0.15 C per mA) it would be 30 to 45 mA, which is more than the
  datasheet says the two cores draw in WAITI at 320 MHz. So either `wfi` saves less here than in
  ESP-IDF (the WAITI force-on bit is set under our boot chain, plan 1.5) and the clock step takes
  that back, or the bus clocks (MEM, SYS, APB also drop) carry more than the core, or the
  calibration is off. Not determined without a meter; the QuickVolt is the next step.
- Residency 95 to 96 % of wall time at idle with about 34 switches per second (about 99 % idle
  share in `/proc/stat` both ways, so the step does not add CPU time measurably). 70 to 75 % of
  the switches up are done by hart 1 (the radio's hart).
- Timer interrupt rates, the beacon interrupt (9.8/s, 15.6/s under power save) and the idle share
  are the same in A and B.
- Ping, loss, TCP throughput and BLE scan rates are within the spread of the A phases. The one
  slow reply in 2A (438 ms) is in an A phase; one such reply in 50 occurs on every build
  (`2026-12-12_idle-stage1-2-result.md`).
- Bluetooth wake deadline: `bt stat` after every phase and after the regression: **targets
  missed 0, rescued 0** (wake waits 2 per phase at idle, 634 after the regression).
- Wi-Fi: no disconnect in either boot (`disconnects 0`, `disc 0` throughout); the second
  handshake per boot is the access point's rekey.
- USB console: the echo check passed after every phase; `console-stress.py` tx and rx exact
  with the step on and with it off (2000 lines each way, `missing=0 duplicated=0 corrupted=0`,
  `lost=0 bad_lines=0`).

### Regression, 30 minutes with the step on

`tools/soak/soak-mixed.sh <host>:8731 20 5 5` (transfers, BLE scans, `hci0` cycling, exec loops,
Python and a Wi-Fi scan every minute, gateway ping every second), boot 2, step on throughout:

- 99 transfers, none failed; 1800 of 1800 gateway pings answered; `disc 0`; 33,510 exec'd
  processes; Python and Wi-Fi scans: 0 failed; peak die temperature 65.1 C.
- `/proc/s31idle` afterwards: 56,586 switches down and 56,586 up, `broken 0`, low clock 497.5 s
  of the run, switch averages 9.8 / 10.1 us, maxima 14.8 / 16.3 us.
- `bt stat`: 634 controller wakes, 0 targets missed.
- Radio heap: 0 misses, 0 kmalloc overflow.
- Kernel log: no oops, BUG, WARNING, RCU stall or "leaked IRQ state" (the plain `stall` match only
  hits "installed" in the supplicant lines).
- Gateway pings over 100 ms: 6.0 per minute over the run, 4.2 in the first 20 minutes; the soak
  of 2026-12-16 on the kernel without the step had 3.9 in its first 20 minutes and 5.2 overall,
  with the same 1 to 3 s replies around the minute's Wi-Fi scan. Not a difference.

State left: step off (`state1_disable yes`), Wi-Fi power save off, as after a boot.

### Measurement traps

- The first version of the phase script cut the `bt stat` line with `tail -6`; it was fetched by a
  second process after every phase instead (`btstat.log` in the raw log). The phase script's
  count of "stall" matches was 2 in every phase: the word "installed".
- Settling: in power save phases the temperature was still falling at the end of the 10 minutes
  (1Bps 45.0 to 34.9 over the settle and window). The difference to the A phase is therefore, if
  anything, understated.
- The switch times include two `sched_clock()` reads each (systimer, a lock and a poll) and run
  partly at 40 MHz; the switch itself is shorter by an unknown amount.

### Open after the result

- Current: the QuickVolt measurement (modes and checks in "Powering the board from the
  QuickVolt"); whether the 5 C are 10 mA or 40.
- Why the effect is three times the datasheet's prediction (WAITI force-on bit, bus clocks).
- Bluetooth under load with the step on beyond passive scans: connections and advertising have
  shorter deadlines; the 10 us switch time is the number to watch. Removing the timing reads from
  the switch-up path is the first mitigation.
- The 80 MHz target on the chip (emulator only).
- More than 30 minutes with the step on; whether to make it the default.
