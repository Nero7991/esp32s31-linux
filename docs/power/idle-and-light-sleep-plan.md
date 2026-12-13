# Idle and light sleep: what idle does today, and a plan

Date: 2026-12-12. Status: plan from reading only. Nothing here was run on the board: no serial
port was opened, nothing was flashed, reset or built, and no shared tree was modified.

The request, verbatim: "let's get idle task to do light sleep".

**Update, 2026-12-12 (later the same day):** stages 0, 1 and 2 were carried out; result in
`docs/power/2026-12-12_idle-stage1-2-result.md`. Three statements below turned out wrong or
incomplete and are left in place:

- Section 1.5 and 4.3 propose `devmem 0x20586118`. User space reads 0 for every peripheral
  register on this kernel. Read in the kernel, the register is `0x00000001`: the force-on
  bit is set.
- Section 1.2 and 2b expect tickless idle to cost nothing. It costs about 15 % of the Wi-Fi
  download rate (`docs/debugging/2026-12-12_nohz-idle-costs-download-throughput.md`).
- Section 2c, risk 3, expects modem sleep to need high resolution timers. It worked with
  4 ms timers as well. Risk 1 (Bluetooth keeps the RF on) was real: Bluetooth controller
  sleep is worth as much again as Wi-Fi modem sleep alone.

## 0. Answers

- **Idle today is plain `wfi` on both harts, woken 250 times a second each by a periodic
  tick.** There is no cpuidle, no tickless idle, no frequency scaling, and both radios are
  configured to stay awake. The load average of 3.0 is three radio threads sleeping in
  `TASK_UNINTERRUPTIBLE`, not CPU use.
- **The CPU is probably not where the idle power goes.** The datasheet gives 25 mA for both
  cores in WAITI at 320 MHz and 110 mA for a Wi-Fi receiver that is on. Wi-Fi power save is off
  and the BLE controller holds the PHY from boot. The idle die temperature (about 48 C) fits
  150 to 200 mA better than 25 mA (section 4.1, a weak estimate). Radio sleep is therefore worth
  several times more than anything the idle loop can do to the CPU.
- **Recommended first deliverable ("idle v1"), kernel and payload only, no boot chain flash:**
  tickless idle (`NO_HZ_IDLE`), the three radio threads moved to `TASK_IDLE`, Wi-Fi modem sleep
  switchable through cfg80211 power save, and exact counters to prove each. This is not
  ESP-IDF "light sleep"; it is the part of it that pays first and that the idle loop can do
  without M-mode help.
- **True light sleep (PLLs off, about 1 mA) needs new M-mode code in OpenSBI**, because nothing
  that executes from flash or PSRAM can run while their clocks are off, and it needs the PMU
  configuration our boot chain never wrote. It should arrive first as an explicit system
  suspend with the radios down, and only later as an idle state.
- **Light sleep in the idle loop with Wi-Fi and BLE keeping their connections is not realistic
  in the near term** (section 5.3 says why).

## Sources

| Key | What | Version |
|---|---|---|
| LNX | `src/linux`, branch `esp32s31-zero/radio-wip` | `010e56cfc` |
| CFG | kernel configuration of the radio image, `src/out-radio/build/linux-0f36d6c5.../.config` | as built |
| SBI | Espressif OpenSBI, `src/out-radio/build/opensbi-0a3ea693.../` | `0a3ea693` |
| SPL | `src/u-boot` (our fork), `board/espressif/esp32s31/` | `0144404e` |
| GLUE | `tools/radio-payload/glue/` in this repository | working tree |
| IDF | ESP-IDF master, paths relative to its root | `2ef4b3a9` |
| DS | `docs/hardware/esp32-s31_datasheet_en.pdf` | v0.6 |
| TRM | `docs/hardware/esp32-s31_technical_reference_manual_en.pdf` | pre-release v0.2 |
| REF | register dumps in `docs/radio/ref/` | |

The TRM is of little help: its chapters on low-power management, reset and clock, the system
timer, the CPU and the interrupt matrix are all marked "to be added later", and the strings
"WFI" and "WAITI" do not occur in it. Everything about the PMU, the clock tree and sleep below
comes from ESP-IDF source and register headers, not from the manual.

---

## 1. What the idle task does today

### 1.1 The idle instruction

- `arch_cpu_idle()` calls `cpu_do_idle()` (LNX `arch/riscv/kernel/process.c:44-47`), which is
  `mb()` then `wfi` (LNX `arch/riscv/include/asm/cpuidle.h:13-22`,
  `arch/riscv/include/asm/processor.h:176-179`). This is the stock RISC-V path. No Espressif or
  local change touches it, and the kernel command line has no idle option (SPL
  `include/configs/esp32s31.h:26-30`).
- `# CONFIG_CPU_IDLE is not set` and `# CONFIG_CPU_FREQ is not set` (CFG lines 390, 396). So
  there is one idle state, no governor, and no residency statistics.
- Both harts run this loop. Hart 1 is started through SBI HSM (SBI
  `platform/generic/espressif/esp32s31/hsm.c:31-54`).

### 1.2 The tick

- `CONFIG_HZ_PERIODIC=y`, `CONFIG_HZ=250`, `# CONFIG_NO_HZ_IDLE is not set`,
  `# CONFIG_HIGH_RES_TIMERS is not set` (CFG lines 77-80, 338). Espressif's defconfig does not
  mention any of these, so this is the Kconfig default, not a decision.
- The clockevent is the systimer, one comparator per CPU, registered per CPU with
  `CLOCK_EVT_FEAT_ONESHOT` only (LNX `drivers/clocksource/timer-esp32s31-systimer.c:199-224`),
  rating 500, 16 MHz from the 40 MHz crystal (`:243-258`, SPL `spl_clk.c:172-190`). It is
  capable of tickless operation: the kernel just does not ask for it.
- The clocksource and `sched_clock` are the same 52-bit counter (`:105-111`, `:296-299`).
- Timers created by the radio OS adapter are `hrtimer`s (LNX
  `drivers/platform/espressif/esp32s31-radio-osal.c:767, 816`), but without
  `HIGH_RES_TIMERS` they expire on the 4 ms tick.

### 1.3 What wakes each hart, and how often

Estimate for the usual idle condition (Wi-Fi associated with power save off, BLE enabled and not
scanning, shell idle). Only the first row is certain; the others are from logs and need a clean
capture (section 7).

| Source | Hart | Rate | Evidence |
|---|---|---|---|
| Periodic tick | each | 250/s each, 500/s total | CFG, above |
| Wi-Fi MAC interrupt (matrix source 120), one per beacon plus broadcast frames | 1 | about 10/s | beacon interval 102400 us, `docs/logs/2026-12-12_hw-radio-first-wpa2-join.txt:124,143`; only cumulative counts were captured (`:148-149`) |
| PHY PLL tracking timer, 1000 ms period | 1 | 1/s | IDF `components/esp_phy/src/phy_common.c:65,172`; runs while any modem holds the PHY |
| Wi-Fi library timers (inside the binary) | 1 | about 1/s averaged | `stat: timers 38, callbacks run 13216` at 10520 s of uptime, same log `:147` |
| BLE interrupt (source 124), controller enabled, not scanning | 1 | 0 | `docs/logs/2026-12-12_hw-radio-stage6b-hci-dev.txt:138,140,303,305` |
| USB Serial/JTAG | 0 | only with console traffic | LNX `drivers/tty/serial/esp32_acm.c` has no timer |
| Radio driver polling | none | 0 | no delayed work or periodic timer at idle in `drivers/platform/espressif/` |

So about 500 wakeups a second, 98 % of them the tick. With the tick stopped in idle the floor
would be roughly 10 to 15 a second on hart 1 (the radio threads are bound to it, LNX
`esp32s31-radio-osal.c:262`) and close to zero on hart 0.

### 1.4 The load average of 3.0

It is not CPU use. Three threads wait for ever in `TASK_UNINTERRUPTIBLE`, which the load average
counts:

| Thread | Waits at (LNX `esp32s31-radio-osal.c`) | State |
|---|---|---|
| `s31r/timer` (runs timer callbacks) | `wait_event(s31k_timer_wq, ...)` `:844` | uninterruptible |
| `s31r/wifi` (the library's task) | queue receive, `wait_event(q->rd, ...)` `:600` | uninterruptible |
| `s31r/btdm` (the controller's task) | one of `:401` (semaphore), `:600` (queue), `:692` (event group); which one was not traced | uninterruptible |

The other radio threads already use the idle variants: `s31r/cfg` and `s31r/data` (LNX
`esp32s31-radio-cfg80211.c:1381, 1766`), `s31r/bt` and `s31r/btrx`
(`esp32s31-radio-hci.c:294, 172`). The stage 3 document recorded 2.7 for the same reason
(`docs/radio/stage3-cfg80211-scan.md:471-472`); the kernel log of stage 6a shows `state 2` for
the timer and Wi-Fi tasks (`docs/logs/2026-12-12_hw-radio-stage6a-bt-hci.txt:114,116`).

Fix: in `esp32s31-radio-osal.c` use `wait_event_idle` at `:401, :577, :600, :692, :844`,
`wait_event_idle_timeout` at `:404, :580, :603, :694`, and `schedule_timeout_idle` at `:320`.
`TASK_IDLE` and not `TASK_INTERRUPTIBLE`, because the same helpers run in the context of a
process writing to `/proc/s31radio` (through `s31r_call_on_stack`), where a signal must not
cut a library wait short. Leave `s31k_panic` (`:1433`) as it is.

### 1.5 What `wfi` gates on this chip

Not established. The evidence conflicts:

- The register that controls it is `HP_SYSTEM_CPU_WAITI_CONF_REG` at `0x20586118`: bit 0
  `CPU_WAIT_MODE_FORCE_ON`, "default: 1; Set 1 to force cpu_waiti_clk enable", bits 4:1 a delay
  "after delay waiti_clk will close" (IDF
  `components/soc/esp32s31/register/soc/hp_system_reg.h:366-384`). No ESP-IDF code for this
  chip writes it, and neither do our SPL, OpenSBI or kernel (searched). By the header, the
  clock that `wfi` could gate is forced on.
- The systimer driver says the opposite about the same boot chain: the CLINT's `MTIME`
  "freezes in WFI (FORCE_ON is intentionally not set)" and using it as clockevent ends in an
  "idle hang" (LNX `timer-esp32s31-systimer.c:205-209`; also SPL `spl_clk.c:172-175`).
- The datasheet's WAITI rows (25 mA against 91 mA running CoreMark, DS Table 5-9, p. 92) were
  measured under ESP-IDF, which leaves the register at its default. So whatever `wfi` does with
  the default setting already saves most of the dynamic CPU power. The die temperature agrees:
  two busy loops raise it by 7.5 to 8.3 C over idle
  (`docs/peripherals/2026-12-12_tsens-and-zero-dt.md:117-166`).

One `devmem 0x20586118` on the board settles what the bit is today (busybox `devmem` is in the
image). Whether clearing it saves anything measurable is a stage 0 experiment.

---

## 2. The ladder of power states

Datasheet figures are typical values at 3.3 V and 25 C, chip only, "all peripheral clocks
disabled" (DS section 5.5, p. 91-93). Our system has peripheral clocks on, the flash and the
PSRAM, so absolute numbers will be higher; the differences are what matter.

| CPU MHz | both cores WAITI | both cores CoreMark |
|---|---|---|
| 320 | 25 mA | 91 mA |
| 160 | 21 | 57 |
| 80 | 19 | 37 |
| 40 | 13 | 22 |

| Other states | mA |
|---|---|
| Wi-Fi receive (HT20 / HE20), CPU idle | 110 / 112 |
| BLE receive | 105 |
| Light sleep, all supplies enabled, GPIOs high impedance | 1 |
| Light sleep, most peripherals disabled, connected through USB | 0.07 |
| Light sleep, all peripherals disabled, data kept in HP memory | 0.05 |
| Deep sleep, LP timer and LP memory | 0.012 |

The light-sleep rows are without PSRAM. Keeping the PSRAM powered adds about 0.17 mA inside
the chip plus the PSRAM's own standby current, which the datasheet does not give (DS p. 93,
footnote 1). The datasheet states no entry or exit times.

### a. `wfi` on both harts

- Status: already there (1.1).
- Saves: the difference between a running and a waiting core, 66 mA for both at 320 MHz.
- Latency: none worth counting. State lost: none. Executed by: S-mode.
- Wake: any enabled interrupt of that hart's CLIC bank.
- Radios: unaffected.
- Open: the force-on bit (1.5).

### b. Tickless idle and fewer wakeups

- Change: `CONFIG_NO_HZ_IDLE=y` (and `CONFIG_HIGH_RES_TIMERS=y`, see below), plus the
  `TASK_IDLE` fix of 1.4. No driver change is needed for the tick itself: the clockevent is
  already one-shot and per CPU, the counter does not stop in `wfi`, and the maximum delta of
  `0x7fffffff` ticks is 134 s at 16 MHz (LNX `timer-esp32s31-systimer.c:224`).
- Saves: no datasheet figure exists. Each avoided wakeup is an interrupt entry, a timer
  reprogram and a return, all through kernel text in flash. A guess is well under 1 mA. Its
  real value is as the precondition for every deeper state: with a wakeup every 4 ms no state
  with a millisecond of overhead can ever be chosen.
- Latency, state lost: none. Executed by: S-mode.
- Radios: `HIGH_RES_TIMERS` changes the timing of every OS adapter timer from "next 4 ms tick"
  to "on time". That is closer to what the libraries were written for
  (`docs/radio/stage6b-hci-dev.md:345-348` already suspects late timer service), but it is a
  behaviour change of the radio stack and needs the scan, join and soak tests repeated.
  `NO_HZ_IDLE` can be enabled without it as a smaller first step.
- Risk: `systimer_count()` takes a global spinlock with a polling loop for each read
  (`:63-93`); tickless idle adds reads on every idle entry and exit. Expected to be fine at
  10 wakeups a second.

### c. Radio modem sleep

**Wi-Fi.** Today `esp_wifi_set_ps(WIFI_PS_NONE)` is called before start (GLUE
`s31_glue.c:786`), the kernel option `CONFIG_CFG80211_DEFAULT_PS=n` is set
(`tools/radio-payload/kernel.config`), and the library logs `pm start, type: 0`
(`docs/logs/2026-12-12_hw-radio-first-wpa2-join.txt:120`).

What the library needs from the OS adapter for `WIFI_PS_MIN_MODEM` or `MAX_MODEM`, and what
our glue has:

| Need | ESP-IDF (IDF `components/esp_wifi/esp32s31/esp_adapter.c`) | Our glue (GLUE `s31_glue.c`) |
|---|---|---|
| `_phy_enable` / `_phy_disable`: the library turns the RF off between beacons | `:641-654` | real and identical, `:460-471`, table `:568-569` |
| `_wifi_clock_enable` / `_disable` | `:381-388` | real, `:483-484` |
| Timers (`_timer_arm`, `_timer_arm_us`) | `:756-760` | real, on kernel hrtimers |
| Modem sleep default parameters | IDF `components/esp_wifi/src/wifi_init.c:407-418` | real, `:735-738` |
| `_wifi_pm_sleep_lock_acquire` / `_release` | empty unless `CONFIG_PM_ENABLE` (`:357-369`) | empty, `:566-567`; correct for modem sleep alone |
| `_slowclk_cal_get` | measured RC period | constant 30117 for a nominal 136 kHz, never measured, `:433-439` |
| Sleep retention hooks | used only with tickless idle and light sleep (`wifi_init.c:157-213, 420-472`) | stubs, `:510-513, :630-641`; not needed here |
| `sleep_modem_*`, `esp_sleep_pd_config` | light sleep only | stubs, GLUE `s31_stubs.c:206-211` |

So nothing structural is missing. The change is: make the mode a parameter instead of the
constant at `:786`, and connect cfg80211 `set_power_mgmt` to `esp_wifi_set_ps` so that
`iw dev wlan0 set power_save on|off` works and the default stays off.

- Saves: up to the difference between a receiver that is on (110 mA) and modem sleep (25 mA),
  times the fraction of time the receiver can be off. With DTIM 1 and a 102.4 ms beacon
  interval the receiver is needed for a few milliseconds per beacon.
- Latency: the library wakes itself for beacons. Cost per wake is `phy_wakeup_init` inside
  `esp_phy_enable` (IDF `components/esp_phy/src/phy_init.c:329-337`), not a full calibration;
  not measured on our port. Traffic latency rises by up to a beacon interval, as for any
  station in power save.
- State lost: none on the Linux side. Executed by: the library, in `s31r/wifi`.
- Risks, in order of likelihood:
  1. **BLE keeps the RF on anyway.** `esp_phy_enable/disable` keep a bitmask of modems, and
     the RF is only closed when the last one leaves (IDF `phy_init.c:283-293, 376-384,
     411-425`). The BLE controller takes its bit at enable and, with controller sleep off,
     never drops it (IDF
     `components/bt/porting_btdm/controller/btdm_common/src/btdm_lp.c:677-693`). So with BLE
     enabled, Wi-Fi modem sleep gates only what the Wi-Fi MAC and baseband gate themselves.
     The full gain needs BLE off or BLE sleep on.
  2. **Timing.** If the library times its beacon wake from the slow clock, the unmeasured
     136 kHz constant will make it miss beacons. Whether it uses the slow clock or the MAC's
     own timer in pure modem sleep is inside the binary.
  3. **Late service.** The beacon wake runs through a kernel thread under `PREEMPT_NONE`.
     Without `HIGH_RES_TIMERS` every timer is up to 4 ms late. Expect to need (b) first.
  4. `phy_xpd_tsens()` at the final PHY disable (IDF `phy_init.c:414`) may disturb the hwmon
     temperature driver. Not examined.

**BLE.** Controller sleep is off in the reference build the payload is made from
(`# CONFIG_BT_CTRL_SLEEP_ENABLE is not set`, `src/idf-apps/bt-hci-ref/sdkconfig:1527`), so the
sleep callbacks are never registered (IDF `btdm_lp.c:610-619`).

- How it works when on: the library calls `btdm_lp_sleep_cb` (PHY disable, IDF `btdm_lp.c:299-317`)
  and `btdm_lp_wake_up_cb` (PHY enable, `:320-342`) around its events, waking 400 us early
  (`:48-49, :612-618`).
- Low-power clock: with sleep enabled the default is the main crystal divided to 100 kHz
  (`:101, :141-145`), which keeps the 40 MHz crystal running and is accurate. Our build takes
  the RC path (`:211-212`, log line "Using 136 kHz RC as clock source") with an uncalibrated
  136000 Hz from our stub (GLUE `bt/s31_bt_rtos.c:310-331`). ESP-IDF marks the RC choice
  "use with caution" (`:147-154`).
- Needed: set `CONFIG_BT_CTRL_SLEEP_ENABLE` in `tools/idf-bt-hci-ref`, choose the main crystal
  as low-power clock, rebuild the payload. No new OS hooks.
- Unknown: whether an enabled controller that is neither scanning nor advertising keeps the
  receiver active. It raises no interrupts in that state. If it does not receive, BLE costs
  little at idle except that it holds the shared RF on for Wi-Fi (risk 1).
- The other way to release the RF is to disable the controller when `hci0` is down. That is
  not implemented: `bt disable` is refused because the OS layer cannot delete another task
  (`docs/radio/README.md`, stage 6a notes; LNX `esp32s31-radio-osal.c:278-294`).

With both radios idle today every modem clock gate is open: `modem_syscon clk_conf`
`0x7e601002`, `clk_conf1` `0x003fe7ff`, `modem_lpcon clk_conf` `0xf`, PMU `icg_modem`
`0x80000000` (`docs/logs/2026-12-12_hw-radio-first-wpa2-join.txt:144-145`). Sampling these is a
direct check of whether modem sleep gates anything.

### d. Frequency scaling at idle

- What ESP-IDF does: `rtc_clk_cpu_freq_set_config_fast` changes dividers and the source mux,
  commits with a bus update and tells the ROM the new tick constant (IDF
  `components/esp_hw_support/port/esp32s31/rtc_clk.c:521-539`). The PLL keeps running
  (`:173`). No latency figure is given; the only related constant is 124 us (IDF
  `.../private_include/pmu_param.h:515`).
- The divider table (IDF `rtc_clk.c:244-252`, `:178-197`):

| CPU | MEM | SYS | APB |
|---|---|---|---|
| 320 (CPLL) | 160 | 106.7 | 53.3 |
| 160 | 160 | 80 | 40 |
| 80 | 80 | 80 | 40 |
| 40 (crystal) | 40 | 40 | 40 |

- Who owns the clock tree here: the SPL sets 320 MHz once (SPL `spl_clk.c:133-168`). The
  kernel clock driver only reads the CPU, SYS and APB rates back (LNX
  `drivers/clk/clk-esp32s31.c:194-275`: `recalc_rate` only). Nothing changes them at run time.
- Is it independent of flash and PSRAM timing: mostly yes. In our boot chain the flash core
  clock is BBPLL/6 = 80 MHz (SPL `spl_flash.c:116-127, 258-263`; ESP-IDF's default would be the
  CPLL) and the PSRAM runs from the 500 MHz MPLL (SPL `spl_psram.c:58-123`, `spl_clk.c:31-115`).
  Both have their own dividers (IDF `soc_caps.h:367-368`). One coupling exists: ESP-IDF requires
  `cpu_freq * 4 >= psram_freq` when the CPU is at or below 80 MHz and otherwise slows the PSRAM
  around the switch (IDF `components/esp_hal_mspi/esp32s31/include/hal/mspi_ll.h:55-56`, the checks in
  `components/esp_hw_support/clk_utils.c:26-87`, called from `components/esp_pm/pm_impl.c:711, 729`). The PSRAM clock our
  SPL selected has to be read to know whether 40 MHz is allowed without that step.
- What depends on the CPU or APB rate here:
  - the clock is one mux for both harts, so this is a state of the pair, not of one hart;
  - APB moves from 53.3 to 40 MHz: UART baud (LNX `drivers/tty/serial/esp32_uart.c:777` reads
    the rate once), I2C, and every APB peripheral clocked from it. The systimer does not move
    (crystal). The USB Serial/JTAG PHY does not move (48 MHz from the BBPLL, TRM 29.3 p. 1003).
    The modem's bus clock is independent (IDF `soc_caps.h:535`);
  - the ROM delay constant that the radio libraries use: the kernel passes a fixed 320 to
    `ets_update_cpu_frequency` (LNX `esp32s31-radio.c:443-444`, GLUE `s31_glue.c:700-701`);
  - `timebase-frequency = <320000000>` for the CPU-clocked `MTIME` (LNX
    `arch/riscv/boot/dts/espressif/esp32s31.dtsi:33`); unused as long as the systimer wins;
  - `loops_per_jiffy` (delays get longer at a lower clock, the safe direction);
  - ESP-IDF's BLE controller holds a "CPU at maximum" lock whenever it is awake (IDF
    `btdm_lp.c:622`), which with controller sleep off is always. Wi-Fi sets no frequency floor
    on this chip (IDF `components/esp_wifi/src/wifi_init.c:522-530`).
- Saves: 25 to 19 mA at 80 MHz, 25 to 13 mA at 40 MHz, both cores in WAITI. Running code at
  40 MHz instead of 320 is 22 mA instead of 91, but takes eight times as long.
- Latency: two switches per idle period, unknown cost each. State lost: none. Executed by:
  S-mode is possible (HP_SYS_CLKRST is already written by the kernel clock driver).
- Framework: as an idle-only step this is a cpuidle state of the pair, not cpufreq. A cpufreq
  driver (load-based scaling while running) is a separate, later item.
- Verdict: moderate gain, several couplings into the radio stack. After (c), not before.

### e. True light sleep

ESP-IDF implements it for this chip (IDF `soc_caps.h:107-110`; code in `components/esp_sleep/`,
`sleep_modes.c` and `port/esp32s31/`). The one marked gap is access-permission retention
(`port/esp32s31/pmu_sleep.c:488-492`).

**The sequence** (IDF `components/esp_sleep/sleep_modes.c`):

1. Read the LP timer, choose which domains to power down, compute the wake time (`:1538-1637`).
2. Stall the other core, or have it save its own state (`:1480-1492`).
3. Prepare UARTs, switch the CPU to the crystal (`:1042`), disable the USB Serial/JTAG pad and
   bus clock (`:634-637`, `sleep_console.c:17-36`), program the LP timer alarm (`:2035-2055`).
4. Suspend the cache (`:878`).
5. For PSRAM: wait for transactions, optionally put the PSRAM in half sleep, hold its pins,
   move its clock from the MPLL to the crystal, stop the MPLL (`port/esp32s31/pmu_sleep.c:373-396`).
6. Set the sleep request bit and busy-wait for wake or reject (`pmu_sleep.c:414-418`). The PMU
   moves to its HP_SLEEP state: clocks gated, PLLs off (`xpd_pll = 0` always), optionally the
   crystal off and domains powered down.
7. On wake undo 5, 4, 3 in reverse (`pmu_sleep.c:439-486`), then correct the system time from
   the LP timer difference (`sleep_modes.c:1756-1768`).

**Variants, and what Linux would lose in each:**

| Variant | Powered down | Lost state | In SBI terms |
|---|---|---|---|
| e1. Clocks only | nothing; PLLs off, crystal on or off | none. Registers, caches, MMU, CLIC, both harts' state all keep power | retentive suspend |
| e2. CPU domain off (ESP-IDF default, `components/esp_pm/Kconfig:141-145`) | both cores, their cache tag memory | all hart state (CSRs, PMP, CLIC, FPU), saved by software (`port/esp32s31/sleep_cpu.c:75-213`); dirty cache lines must be written back first (`sleep_modes.c:647-658`); wake re-enters through the ROM to a stub address (`sleep_cpu.c:207`) | non-retentive suspend |
| e3. TOP domain off (off by default in ESP-IDF, `Kconfig:201-207`) | the digital peripherals | every peripheral register, restored by the REGDMA from link lists that ESP-IDF drivers build; Linux has no such lists | non-retentive, plus a retention table for every Linux driver |

Memories stay powered in all three (`pmu_sleep.c:281`). The PSRAM supply is cut only in deep
sleep (`:406-411`), so PSRAM contents survive and the die refreshes itself.

Only e1 is a sensible target. It already reaches the "1 mA" row of the datasheet; e2 and e3
are the difference between 1 mA and 0.05 mA, which no part of this board (buck converter,
LED, PSRAM, flash) will let us see.

**Who must execute it: M-mode, from internal SRAM.** Between steps 5 and 7 neither flash nor
PSRAM is usable, so no kernel text (flash today, PSRAM after the non-XIP move) and no kernel
data can be touched. OpenSBI already runs from internal SRAM at `0x2F000000`
(`docs/boot/psram-32mb-and-nonxip-plan.md`, table row 9). In our boot chain the flash clock
comes from the BBPLL, which also stops. S-mode cannot do this.

**Both harts.** The clocks and PLLs are shared, so e1 is a state of the pair. The second hart
must be parked in SRAM code before step 3, exactly the park protocol designed for flash writes
(`docs/storage/flash-driver-design.md:340-374`). Two ways to get there:

- platform-coordinated: each hart calls SBI HSM suspend with the light-sleep parameter when
  its own governor picks that state; OpenSBI enters the PMU sleep only if the other hart is
  also suspended with that parameter (or stopped) and otherwise does a plain `wfi`. Two harts
  make this a few lines of state in M-mode. This is the recommended form.
- OS-initiated mode with a `power-domains` hierarchy in the device tree, which the kernel
  driver supports (LNX `drivers/cpuidle/cpuidle-riscv-sbi.c:496-507`) but which needs more
  firmware interface for no benefit with two harts.

**How the wake time is known.** The cpuidle governor chooses a state from the next timer
event of that CPU. The idle state is marked `local-timer-stop` in the device tree, which sets
`CPUIDLE_FLAG_TIMER_STOP` (LNX `drivers/cpuidle/dt_idle_states.c:80-81`), and the core then
hands the next event to the broadcast clockevent before entering (LNX
`drivers/cpuidle/cpuidle.c:222-234`). That broadcast device must be a timer that runs in
sleep: the LP timer (section 3).

**Time it takes, by ESP-IDF's constants:**

- fixed overheads 780 us hardware plus 324 us software on the way out (IDF
  `sleep_modes.c:203-211`);
- PMU waits: analog 154 us, crystal stable 250 us, PLL stable 50 us, minimum sleep 450 us
  (IDF `pmu_param.h:499-530`);
- PSRAM half-sleep exit 150 us (IDF `components/esp_pm/Kconfig:311-324`);
- in total ESP-IDF subtracts roughly 2.0 to 2.7 ms from the requested sleep time (the formula
  at `port/esp32s31/pmu_sleep.c:76-109` with a 136 kHz slow clock; this arithmetic is ours);
- FreeRTOS only tries when it expects at least 3 ticks of idle, 30 ms at 100 Hz (IDF
  `components/freertos/Kconfig:344-349`).

For Linux this suggests entry plus exit latency of about 3 ms and a minimum residency of 20
to 30 ms, to be replaced by measured values. Our entry path will be slower than ESP-IDF's: it
adds an SBI call, the park of the other hart, and kernel code fetched from flash.

**Wake sources** (PMU enable bits, IDF `components/esp_hw_support/port/esp32s31/private_include/pmu_bit_defs.h:15-35`):
GPIO, USB (bit 3; whether this means the Serial/JTAG or the OTG peripheral was not determined),
UART0 to 3, LP GPIO, EXT1, the LP timer (bit 13), Wi-Fi (22), Wi-Fi beacon (23), BLE (25).

**The PMU is not configured.** Our boot chain never ran ESP-IDF's `pmu_init`. Of the 89
registers that differ from ESP-IDF's boot state, 53 are in the PMU
(`docs/radio/ref/diff-linux-vs-idf-boot.txt`). The ones that decide what a sleep request does:

| Register (PMU base `0x20704000`) | Under Linux | Under ESP-IDF | Diff lines |
|---|---|---|---|
| HP_SLEEP clock gate maps `+0x84..0x90` | `ffffffff` (gate nothing) | 0 | 76-79 |
| HP_SLEEP power, bias, system clock `+0x98..0xb4` | 0 | configured | 80-87 |
| HP_SLEEP crystal `+0xbc` | `80000000` (crystal stays on) | 0 | 88 |
| Domain controls `+0x120..0x138` | `0x1c`: forced on, no reset, no isolation, all seven | 0 | 94-100 |
| Memory control `+0x13c` | `ff000000` (forced on) | 0 | 101 |
| Minimum sleep `+0x15c` | 0 | `00020000` | 102 |
| HP_ACTIVE words `+0x14..0x34` | mostly 0 | configured | 55-63 |

So before the first sleep request, M-mode has to write what `pmu_init` and `pmu_sleep_init`
write (IDF `components/esp_hw_support/port/esp32s31/pmu_init.c:79-280`, `pmu_param.c:26-229`,
`components/esp_sleep/port/esp32s31/pmu_sleep.c:267-369`), including the HP_ACTIVE words: the
PMU applies them when it returns from sleep, and today they are mostly zero while the PLLs
are held on by "immediate" bits the SPL sets (SPL `spl_psram.c:64-90`). A sleep request issued
today, from any mode, is likely to come back with the PLLs off and the CPU clock gone. That
last sentence is an inference from the register values, not something read in a document.
ESP-IDF also computes the wait cycles from measured slow and fast clock periods, which we do
not have either.

**Radios in light sleep.** ESP-IDF keeps connections by combining modem sleep (c), the PM lock
calls that are empty in our glue, retention of the MAC and baseband registers if the modem
domain powers down, the modem's own wake sources (bits 22, 23, 25), and a calibrated slow
clock. In e1 without modem power-down the retention part is not needed, but everything else
is. The beacon-wake path then is: PMU wake, M-mode restore (about 1 ms), return to S-mode,
interrupt, `s31r/wifi` scheduled under `PREEMPT_NONE`, kernel text from flash. Whether the
library tolerates that latency is unknown.

---

## 3. Linux frameworks

**cpuidle.** `CONFIG_RISCV_SBI_CPUIDLE` (LNX `drivers/cpuidle/Kconfig.riscv:6-15`) with
`idle-states` nodes in the device tree. State 0 is always a plain `wfi` in S-mode (LNX
`drivers/cpuidle/cpuidle-riscv-sbi.c:307-308`); each further state is an SBI HSM suspend call
with the 32-bit `riscv,sbi-suspend-param` of its node (`:186-205`) and the standard
`entry-latency-us`, `exit-latency-us`, `min-residency-us`, `local-timer-stop` properties (LNX
`drivers/cpuidle/dt_idle_states.c:40-81`). Bit 31 of the parameter selects non-retentive
suspend, which makes the kernel save and restore its own context (`:84-88`, LNX
`arch/riscv/kernel/suspend.c:64-105`); a retentive state returns from the call like `wfi`. The
driver refuses to load when the device tree has no state besides `wfi` (`:319-323`).

**What Espressif's OpenSBI implements of HSM suspend: nothing platform-specific.** The HSM
device has `hart_start` and `hart_stop` only (SBI
`platform/generic/espressif/esp32s31/hsm.c:72-76`). The generic code then accepts only the two
default suspend types and implements both as one `wfi` in M-mode (SBI
`lib/sbi/sbi_hsm.c:392-398, 535-541`); platform-specific types return "not supported". So:

- a device tree state with parameter 0 would work today with no firmware change, but it is
  `wfi` plus the cost of an SBI call, useful only to obtain cpuidle's residency counters;
- whether an S-mode interrupt wakes a `wfi` executed in M-mode on this core is untested;
- real states need a `hart_suspend` callback in `hsm.c`, which is an OpenSBI change.

`hart_stop` already gates the clock of hart 1 and holds it in reset (SBI `hsm.c:56-70`).
Taking hart 1 offline (`echo 0 > /sys/devices/system/cpu/cpu1/online`) is therefore an
existing, coarse power state; it cannot be used while the radio threads are bound to hart 1.

**System suspend.** `CONFIG_SUSPEND=y` is already set (CFG). With the SBI system suspend
extension (SBI `lib/sbi/Kconfig:29`, kernel side LNX `arch/riscv/kernel/suspend.c:127`),
`echo mem > /sys/power/state` freezes user space, suspends devices, takes hart 1 offline and
calls firmware once on hart 0. That is the easiest context for a first true light sleep:
one hart, no races with the other, drivers quiesced, radios down by their own suspend
callbacks.

**cpufreq.** Only for scaling while running. Needs `set_rate` for the CPU root clock in
`clk-esp32s31.c` and notifiers for the consumers listed in 2d. Not part of an idle plan.

**Runtime PM for the radio.** The two useful hooks are small and specific: cfg80211
`set_power_mgmt` (2c), and a PM QoS or direct inhibit that keeps the pair out of light sleep
while the library holds its PM lock (the glue's two empty lock functions are the place to
count).

**Clockevent and clocksource in deep states.**

- The systimer counts from the crystal and keeps running in `wfi` (SPL `spl_clk.c:172-175`),
  so states a to d need no flag. In light sleep ESP-IDF treats it as stopped and repairs time
  afterwards from the LP timer (IDF `sleep_modes.c:1756-1768`); its clock is gated in the
  HP_SLEEP state and the crystal may be off.
- For e1 the light-sleep idle state gets `local-timer-stop`. The broadcast device is a new
  clockevent on the LP timer ("RTC timer", base `0x20800000`, 48-bit counter on the slow
  clock, two compare targets, runs in every sleep mode; TRM chapter 9, p. 371-372). No Linux
  driver for it exists in this tree. Its resolution is one slow clock period (about 7 us) and
  its rate is an RC oscillator that must be calibrated against the crystal at boot and
  periodically.
- The clocksource must not appear to stand still. The simplest scheme, which keeps Linux
  unaware: M-mode reads the LP timer before and after, converts the difference with the
  calibrated period, and adds it to the systimer counter through its load registers before
  returning. Whether the systimer's load mechanism can do this while comparators are armed
  was not checked. The alternative is to mark the clocksource as stopping and inject the sleep
  time from a persistent clock, which the kernel only does around system suspend, not idle.

---

## 4. Measuring without a current meter

### 4.1 The temperature sensor

- hwmon `temp1_input`, 0.4386 C per code (`docs/peripherals/2026-12-12_tsens-and-zero-dt.md:45-98`).
  Idle reads codes 139 to 142 (47.6 to 48.5 C); two busy loops reach 55.0 to 55.9 C after 60 s
  and were still rising (`:109-166`).
- Calibration against the datasheet: both cores from WAITI to CoreMark at 320 MHz is 66 mA,
  218 mW. A rise of 7.5 to 8.3 C at 60 s gives about 0.12 C per mA; settled, perhaps 0.15.
  That corresponds to 36 to 45 C/W, plausible for a QFN80 on a small board (the datasheet
  gives no thermal resistance). Weaknesses: shell loops are not CoreMark, the run was not
  settled, and the sensor sits in the die.
- Predicted drops at full residency:

| Change | mA | C | Codes |
|---|---|---|---|
| WAITI 320 MHz to 80 MHz | 6 | 0.7 to 0.9 | 2 |
| WAITI 320 MHz to 40 MHz | 12 | 1.4 to 1.8 | 3 to 4 |
| WAITI 320 MHz to light sleep | 24 | 2.9 to 3.6 | 7 to 8 |
| A receiver always on to modem sleep (if it is always on) | 85 | 10 to 13 | 23 to 29 |
| Tick removed | under 1 | under 0.15 | 0 |

- A side observation: 48 C at idle, if the room was about 24 C, is a rise of 24 C, which at 36 to
  45 C/W is 0.5 to 0.65 W, or 150 to 200 mA at 3.3 V. Ambient was not recorded and the
  sensor's absolute level has an unexplained 8 C disagreement between two methods (`:168`), so
  this is a hint, not a measurement. It is the reason this plan puts radio sleep before CPU
  states.
- Honest summary: the sensor can show the radio steps and probably the 40 MHz and light-sleep
  steps, after two to three minutes of settling and with A/B/A repetition. It cannot show
  anything below about 4 mA (one code), a 1 C change in the room is worth 8 mA, and a
  forgotten shell loop has already falsified one "idle" reading (`:334-337`).

### 4.2 Exact counters

| What | Where | Needs |
|---|---|---|
| Interrupts per second, per source and hart | two reads of `/proc/interrupts` 10 s apart | nothing |
| Whether the tick stops | the systimer line of `/proc/interrupts` falling from 250/s per hart to a few; `/proc/timer_list` | `NO_HZ_IDLE` |
| Idle time per hart | the idle column of `/proc/stat` | nothing |
| State residency and entry counts | `/sys/devices/system/cpu/cpuN/cpuidle/stateM/{time,usage,rejected}` | `CONFIG_CPU_IDLE` and a driver |
| Load average | `/proc/loadavg` reading 0.00 at idle | the `TASK_IDLE` fix |
| OS adapter timers fired, Wi-Fi events | `wifi stat` in `/proc/s31radio` | nothing |
| PHY enable and disable calls | a counter in the glue's `phy_enable_w` / `phy_disable_w` | a small payload change |
| Wi-Fi mode | the library's `pm start, type: N` line in `dmesg` | nothing |

### 4.3 Registers that prove a state

All readable with `devmem` or a debug command; none needs a boot chain change.

| State | Register | Meaning |
|---|---|---|
| `wfi` clock gating setting | `0x20586118` | bit 0 force-on, bits 4:1 delay |
| CPU clock source and divider | `0x20587000`, `0x20587004` | SOC_CLK_SEL, CPU_FREQ_CTRL0 (LNX `clk-esp32s31.c:36-37`) |
| Modem clocks gated | modem_syscon `clk_conf`, `clk_conf1`, modem_lpcon `clk_conf`; already printed by `wifi stat` | compare with the always-open values in 2c |
| Light sleep happened | PMU `+0x170` wake cause, `+0x174` reject cause, `+0x18c` bit 31 woke / bit 30 rejected, `+0x1c0` last, target and current state | offsets from IDF `components/soc/esp32s31/register/soc/pmu_reg.h` |
| Light sleep happened, and for how long | the LP timer can latch its count when the CPU is stalled or released and when the crystal powers down or up, into its buffer registers at `0x20800014..0x20` | TRM Table 9.3-1 |

### 4.4 What a USB power meter would add

It would replace section 4.1 with a number. The board is powered from USB VBUS through a
diode into an MP1605 buck converter to 3.3 V; the only LED is a WS2812B on the 5 V net, there
is no power LED and no jumper in the 3.3 V path (`docs/hardware/README.md:17, 43, 53, 69-70`).
An inline meter therefore measures chip, flash and PSRAM current scaled by the converter
(roughly 0.75 of the 3.3 V current at 5 V, depending on its efficiency), plus the converter's
own current and the idle current of the LED.

Recommendation for the owner:

- For stages 0 to 3 (differences of 5 to 100 mA): an inline USB meter that passes data and
  resolves 0.1 mA or better with logging, for example a FNIRSI FNB58 class device. It keeps the
  USB console working while measuring. A plain two-digit USB "doctor" (10 mA steps) is not
  enough.
- For stage 4 and later (1 mA and below): a source-measure tool such as a Nordic PPK2 feeding
  the 3V3 pad with USB unplugged and the console on SSH or a UART. Even then the converter's
  output stage, the PSRAM and the flash share that rail, so the datasheet's microamp rows
  will not be reproduced on this board.

---

## 5. Staged plan

Each stage ends with a measurement and can be reverted by flashing the previous kernel image
(`0x500000`) or by a runtime switch. "Boot chain" means `u-boot.itb` at flash `0x100000`,
which contains OpenSBI. It has not been rewritten on this project since the first image. A
bad one leaves no console; the ROM download mode does not depend on flash contents, so the
board can still be reflashed, but only with the BOOT button and a known-good image at hand.

| Stage | Content | Boot chain flash | Expected gain (datasheet) | Verified by |
|---|---|---|---|---|
| 0 | Baseline, no code: interrupt rates, idle temperature with ambient noted, `devmem` of the WAITI register, PMU state and clock registers; then the same with `wlan0` down, to see what the Wi-Fi receiver costs; optionally clear the WAITI force-on bit by `devmem` and watch temperature | no | none | section 4 |
| 1 | `NO_HZ_IDLE`; `TASK_IDLE` in the OS adapter; counters. Then `HIGH_RES_TIMERS` as a separate step with the radio regression tests | no | under 1 mA; enables the rest | tick rate, load 0.00, soak test unchanged |
| 2 | Wi-Fi modem sleep through `iw ... set power_save`, default off. Measure the slow clock period against the crystal once and replace the constant. BLE: build with controller sleep on the main crystal, or implement controller disable when `hci0` is down | no | up to 85 mA if the receiver is on continuously today; less if BLE holds the RF | `pm start, type: 1`, PHY disable counter, modem clock gates, interrupts per second, ping loss and latency over a soak run, temperature |
| 3 | Idle frequency step to 40 MHz as a cpuidle state of the pair, in S-mode, only with BLE asleep or off | no | 25 to 13 mA | state residency, clock registers, temperature or meter |
| 4 | OpenSBI: PMU configuration, calibrated slow clock, LP timer, park, clock and PSRAM sequence in SRAM; exposed as SBI system suspend. Linux: `echo mem > /sys/power/state` with radios down, wake by LP timer or the BOOT button. Share the park code and the flash session with stage 0 of `docs/storage/flash-driver-design.md` | **yes** | to about 1 mA plus PSRAM standby | PMU wake cause and state registers, LP timer latches, system time correct after wake, memory test across sleep, meter |
| 5 | Light sleep (e1) as a cpuidle state: `hart_suspend` in OpenSBI, LP timer clockevent as broadcast device, device tree idle state, inhibit while USB is connected or the radio holds its lock | **yes** (unless delivered together with stage 4) | as stage 4, times the idle fraction | cpuidle residency, timer accuracy, no lost wakeups |
| 6 | Radios associated across light sleep | yes | as stage 5 with Wi-Fi up | soak test with sleep enabled |

Stage 3 could be skipped if stage 2 shows the CPU share is small. Stages 4 and 5 should be
one boot chain flash each at most, tested first with a kernel that never calls the new code.

### 5.1 What "idle does light sleep" should mean first

Stages 0 to 2: idle v1. Stated plainly in whatever reports it: the idle loop stops ticking and
sleeps in `wfi` until the next real event; the radios sleep between beacons; nothing in
M-mode changes. It is the largest saving available per the datasheet and the measurement
hint, it needs no risky flash, and stage 1 is a prerequisite for everything deeper.

### 5.2 Explicitly left for later

- PMU light sleep in any form (stages 4 to 6).
- Powering down the CPU or TOP domain (e2, e3): no visible benefit on this board, large cost.
- cpufreq while running.
- Deep sleep (a reboot, in effect).

### 5.3 Why light sleep in idle with both radios connected is not near-term

1. It needs new M-mode code that reproduces, without ESP-IDF's HAL, the PMU initialisation,
   the slow clock calibration and the PSRAM and PLL sequence. None of it exists in OpenSBI,
   none can be tested in `esp-emu`, and the manual's PMU chapter is not published.
2. The radio libraries are binaries written against ESP-IDF's sleep machinery: PM locks,
   retention links, modem wake sources, a calibrated slow clock. Our glue stubs all of it.
   Each piece would be developed blind against a library that fails by silently missing
   beacons.
3. The wake path is slow here: M-mode restore, then kernel code from flash, then a kernel
   thread without preemption. BLE reception already suffers from late service under load
   (`docs/debugging/2026-12-12_ble-scan-rate-drops-with-load-on-other-cpu.md`).
4. The USB console cannot survive it (section 6).
5. Until modem sleep works (stage 2) there is nothing to gain: a receiver that is always on
   forbids sleep and dwarfs its saving.

---

## 6. Interactions with other work

**Kernel in PSRAM, 32 MB.** Light sleep keeps the PSRAM supply and the die refreshes itself;
contents survive (IDF `port/esp32s31/pmu_sleep.c:373-411`). What stops is the controller's
clock: the MPLL is switched off and the pins are held. Consequences once the kernel lives in
PSRAM: the whole sleep sequence must run from internal SRAM (already the plan), and the
resume path must bring the MPLL back and release the pins before the first instruction
returns to S-mode. PSRAM half sleep (slower refresh, 150 us to leave) is optional. States a
to d do not touch the PSRAM, apart from the frequency rule in 2d. The non-XIP kernel makes
states b to d cheaper (wake paths no longer fetched through the instruction cache from
flash) and changes nothing in this plan's order.

**Flash writes through OpenSBI.** Same machinery: park the other hart in SRAM code, suspend
the caches, do work in M-mode, resume (`docs/storage/flash-driver-design.md:340-374`). The
park and release functions and the first OpenSBI flash session should be shared. One ordering
rule to add there: a flash operation and a sleep entry must exclude each other.

**USB Serial/JTAG console.**

- In `wfi`, tickless idle, modem sleep and at 40 MHz it keeps working: its PHY runs from the
  BBPLL's 48 MHz, its registers from APB (TRM 29.3, p. 1003).
- In light sleep it does not. The BBPLL is off, and the manual says communication ceases
  without it (TRM 29.4, p. 1010). ESP-IDF does not claim light-sleep support for it on this
  chip (`SOC_USB_SERIAL_JTAG_SUPPORT_LIGHT_SLEEP` is absent from IDF `soc_caps.h`) and disables
  the pad before sleeping (IDF `components/esp_sleep/sleep_console.c:17-36`), so the host sees
  a disconnect and a new enumeration at every sleep. ESP-IDF's answer is an option that blocks
  automatic light sleep while a host is connected (IDF
  `components/esp_driver_usb_serial_jtag/Kconfig:17-20`). We need the same inhibit.
- Therefore light sleep is only usable with the console elsewhere. SSH over Wi-Fi exists
  (dropbear in the radio image) but depends on stage 6; until then a suspended board is
  reachable only by its wake sources. UART0 with a wake-on-receive (TRM 25.4.8, p. 762) is
  the practical console for stages 4 and 5 and needs an adapter on the edge pads.
- The host tools must expect the port to vanish during stage 4 tests.

**BLE reception under load, throughput work.** `HIGH_RES_TIMERS` (stage 1) changes radio
timing and may move both results; record before and after.

**Temperature driver.** The final PHY disable calls `phy_xpd_tsens()`; check the hwmon
readings stay valid once modem sleep really closes the RF.

---

## 7. Not determined by reading; to be measured on the board

1. The value of `0x20586118` under our boot chain, and whether `wfi` gates the core clock
   with it set or cleared (current or temperature difference).
2. Interrupts per second at idle, per source, with Wi-Fi associated and with `wlan0` down.
3. What the idle power is and how it divides between CPU, Wi-Fi receiver, BLE and the rest.
   This decides whether stage 3 is worth doing.
4. Whether an idle, enabled BLE controller keeps its receiver on.
5. Whether Wi-Fi modem sleep works on our OS layer at all: beacon loss, the cost of each PHY
   wake, behaviour with BLE enabled, and whether it uses the slow clock constant.
6. The real period of the RC slow clock on this board.
7. Which primitive `s31r/btdm` blocks in (only matters for confirming the load fix).
8. The cost of a CPU frequency switch, the PSRAM clock the SPL selected, and whether the
   radio libraries tolerate a changing CPU frequency.
9. Whether an S-mode interrupt wakes a `wfi` executed in M-mode on this core.
10. Whether a PMU sleep request returns at all with our PMU state (believed not, section 2e),
    and after configuration: real entry and exit times, the wake cause values, and whether the
    systimer can be advanced by the slept time.
11. What the USB host sees when the pad is disabled and re-enabled, and which peripheral the
    PMU's "USB" wake bit refers to.
12. PSRAM contents and controller state after a sleep with the MPLL off.
13. The effect of `HIGH_RES_TIMERS` on scan rates, throughput and the soak test.
