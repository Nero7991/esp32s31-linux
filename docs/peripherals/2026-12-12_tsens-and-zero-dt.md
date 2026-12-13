# Temperature sensor driver and a device tree for the ESP32-S31-Zero (2026-12-12)

Board: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0. Radio image (`src/out-radio`),
kernel branch `esp32s31-zero/radio-wip`. Kernel builds #27 (sensor driver, CoreBoard-1 tree)
and #28 (sensor driver and the Zero tree, built from the committed branch: every changed file
in the build directory was compared with the branch head). The board runs #28.
Log: `docs/logs/2026-12-12_hw-tsens-and-zero-dt.txt`.

## What was built

Kernel, three commits on `esp32s31-zero/radio-wip` (local, not pushed):

1. `hwmon: add a driver for the ESP32-S31 temperature sensor`: `drivers/hwmon/esp32s31-tsens.c`,
   option `CONFIG_SENSORS_ESP32S31_TSENS`, binding
   `Documentation/devicetree/bindings/hwmon/esp,esp32s31-tsens.yaml`, and
   `include/linux/soc/espressif/esp32s31-crit.h` (the radio libraries' critical section for
   other drivers).
2. `riscv: dts: esp32s31: add the temperature sensor`: the sensor node and three syscons (PMU,
   LP_PERI_CLKRST, MODEM_LPCON) in `esp32s31.dtsi`.
3. `riscv: dts: add the Waveshare ESP32-S31-Zero`: `esp32s31-zero.dts`.

Main repository:

- `configs/radio-xip-usb-console.fragment`: `BR2_LINUX_KERNEL_INTREE_DTS_NAME` is now
  `espressif/esp32s31-zero` (also set in `src/out-radio/.config`).
- `tools/radio-payload/kernel.config`: the sensor driver, `I2C_CHARDEV`, `INPUT`, `INPUT_EVDEV`,
  `KEYBOARD_GPIO`.
- `tools/radio-payload/flash-radio.sh`: takes the device tree file from `flash_args` instead
  of the first `esp32s31-*.dtb` in the images directory (which would have been the old
  CoreBoard-1 file).
- `tools/gpio/s31gpio.c`, built into the image by `board/radio/post-build.sh`: line
  information and values through the GPIO character device, key state through evdev.
- `docs/hardware/README.md`: the pin map with sources.

Sizes: xipImage 5478156 bytes (#26) to 5572364 (#27 and #28), 75.9 % of the 7 MiB slot: 94 KB
more for the sensor driver, i2c-dev, the input layer and gpio-keys together (not split up).
rootfs.cramfs 3256320 to 3260416 bytes.

## Temperature sensor

### How the sensor works and who uses it

- `TSENS_CTRL` (0x20818000): `OUT` in bits 7:0, `POWER_UP` bit 22. Clock gate and reset in
  `LP_PERICLKRST_TSENS_CTRL` (0x20710030, bits 30 and 31).
- T = 0.4386 * OUT - 27.88 * offset - 20.52 (TRM 35.4.6 and ESP-IDF
  `temperature_sensor_ll.h`). ESP-IDF's driver then subtracts the eFuse value
  `EFUSE_TEMP_CALIBRATION` (10 bits, sign and magnitude, tenths of a degree,
  `EFUSE_RD_SYS_PART1_DATA4` bits 9:0) divided by 10.
- offset is the range, -2 to 2, set by a 4-bit DAC value (5, 7, 15, 11, 10 for -2 to 2) in an
  analog register: block `I2C_SARADC` (0x69), register 6, bits 3:0. That register is not on
  the bus; it is reached through the analog I2C master at 0x2010f800 ("regi2c"), whose clock
  gate is `MODEM_LPCON` clk_conf bit 2 and whose slave needs `PMU_ANA_PERI_PWR_CTRL`
  (0x20704208) bits 30 (power) and 31 (reset released).
- **Who powered it up in the earlier hand measurement: the PHY library.** Our payload does not
  compile ESP-IDF's `phy_override.c`, so the library's own versions of the hooks are linked
  (`nm` of the payload: `phy_set_tsens_power`, `phy_get_tsens_value`, `phy_set_tsens_range`,
  `phy_tsens_read_init` are local text symbols from libphy). Disassembled:
  `phy_tsens_read_init` sets bit 0 of 0x20818018, bit 30 of 0x20710030 and calls
  `phy_set_tsens_power(1)`, which sets bit 22 of `TSENS_CTRL`; `phy_get_tsens_value` jumps to
  the mask ROM's `phy_tsens_temp_read_local` and `phy_set_tsens_range` to the ROM's
  `phy_tsens_dac_cal`. So the PHY reads the sensor and sets its range with ROM code, and keeps
  its own idea of the range.
- The range the PHY leaves is the default one: the last transfer on analog I2C master 0 before
  this work read `0x002f0669` (slave 0x69, register 6, read, data 0x2f: DAC 15, offset 0).
  The offset assumed in the hand measurement was right.

### What the driver does

- At probe, and whenever it finds `POWER_UP` clear, it does what ESP-IDF's
  `temperature_sensor_power_acquire()` does: releases the analog I2C slave from reset if the
  PMU bits are not both set, enables the clock, pulses the reset, sets `POWER_UP`, writes the
  default range (DAC 15) and waits 300 us.
- For every conversion it reads the DAC value through regi2c and `OUT` in one critical
  section, and converts with the offset that belongs to that DAC value. A range change by
  the PHY is followed.
- It never writes the range of a sensor that is already powered and it does not re-range at
  the ends of a range as ESP-IDF's HAL does (`temperature_sensor_hal_get_degree`). Reason:
  the PHY's ROM code tracks the range itself; changing it underneath would shift the PHY's
  temperature by 28 C per step.
- Value: `(4386 * OUT - 278800 * offset - 205200) / 10 - 100 * calibration` millidegrees.
  ESP-IDF truncates the first term to whole degrees before subtracting the correction; the
  driver keeps the fraction, so the two can differ by up to 1 C.
- Locking: the analog I2C master is used by the radio libraries inside their critical section
  (`phy_i2c_enter_critical` is `s31k_crit_enter` in our port; under ESP-IDF the temperature
  driver and the PHY share `regi2c_enter_critical` the same way). The driver takes that
  section through `esp32s31-crit.h` when `CONFIG_ESP32S31_RADIO` is set, and only disables
  preemption otherwise. If the analog I2C clock is off it switches it on for the transfer and
  back off, inside the section.
- No dependency on the radio driver at run time: the sensor driver probes at device initcall
  time, the radio driver starts in a late initcall. At every boot the probe finds the sensor
  off and sets it up itself.

### Evidence

Probe, build #28 (the radio is not yet initialised at this point):

```
[    2.311136] esp32s31-tsens 20818000.temperature-sensor: found ctrl 00000000 clk 00000000 pmu 40000000 (powered up here); range dac 15 offset 0, calibration -67 (0.1 C), code 130
```

`ctrl 00000000 clk 00000000`: nothing before Linux powers the sensor. `pmu 40000000`: the
analog I2C slave is powered but held in reset; the driver releases it. Calibration -67 means
the correction adds 6.7 C.

Idle and load, build #27, radio initialised, `wlan0` up but not associated, columns of `raw`
are code, DAC, offset, calibration:

```
idle, 60 s apart from the scans, one sample every 10 s
142 15 0 -67   48461
141 15 0 -67   48022
140 15 0 -67   48022
140 15 0 -67   47584
140 15 0 -67   47584
139 15 0 -67   47584

two busy loops (while :; do :; done) started, one sample every 10 s
140 15 0 -67   47584   (before)
147 15 0 -67   50654
149 15 0 -67   51531
152 15 0 -67   52847
154 15 0 -67   53724
155 15 0 -67   54163
157 15 0 -67   55040   (60 s)
158 15 0 -67   55478   (70 s)

loops killed, one sample every 10 s
150 15 0 -67   51970
148 15 0 -67   51092
146 15 0 -67   50215
145 15 0 -67   49777
144 15 0 -67   49338
143 15 0 -67   48899
```

Repeated on the final image, build #28, fresh boot, radio initialised, `wlan0` still down:

```
idle, 150 s after the shell came up, one sample every 10 s
140 15 0 -67   47584
140 15 0 -67   47584
140 15 0 -67   47584
140 15 0 -67   47584

two busy loops, one sample every 10 s
148 15 0 -67   51092
151 15 0 -67   52408
154 15 0 -67   53724
156 15 0 -67   54601
158 15 0 -67   55478
159 15 0 -67   55917   (60 s)
```

Idle 47.6 C, 55.9 C after 60 s of two busy loops (41.0 C and 49.2 C without the eFuse
correction).

Comparison with the hand measurement (register reads through `/proc/s31radio` on build #26:
`OUT` 159 idle, about 49 C, and about 56 C after one minute of two busy loops, both without
the eFuse correction):

| | hand, #26 | driver, #27 | driver, #28 |
|---|---|---|---|
| idle code | 159 | 139 to 142 | 140 |
| idle, formula without correction | 49.2 C | 40.4 to 41.8 C | 40.9 C |
| idle, with correction (+6.7 C) | (55.9 C) | 47.1 to 48.5 C | 47.6 C |
| rise after 60 s of two busy loops | about 7 C | 7.5 C (code 140 to 157) | 8.3 C (code 140 to 159) |

The rise under load agrees. The idle level does not: 17 to 20 codes (about 8 C) lower here.
The range setting was the same in both cases (DAC 15). The likely cause is the state of the
board: the hand measurement was taken on a board that had been up for a long time and was
associated to a Wi-Fi network, this one a few minutes after a reset with the radio only
scanning. That explanation was not tested (joining a network was out of scope here).

Radio in the same boot, build #28:

```
~ # ip link set wlan0 up; sleep 2; iw dev wlan0 scan | grep -c '^BSS'
11
~ # s31bt up; s31bt lescan 5 | tail -1
hci0 up: ok
lescan passive extended 5 s: 584 reports in 584 events (117 per second), 63 advertisers (15 public, 48 random), rssi -93 to -41 dBm, 0 reports in the second after disable
~ # dmesg | grep -c -E 'WARN|BUG|Oops|not readable'
0
```

Concurrency check, build #28: a shell loop reading `temp1_input` as fast as it can while a
passive BLE scan and a Wi-Fi scan run, against the same loop reading `/proc/uptime`:

```
no loop:            lescan 8 s: 935 reports (117 per second), 64 advertisers
loop on /proc/uptime: lescan 8 s: 818 reports (102 per second), 48 advertisers
loop on temp1_input:  lescan 8 s: 812 reports (101 per second), 49 advertisers
loop on temp1_input:  lescan 8 s: 823 reports (103 per second), 49 advertisers
loop on temp1_input:  iw dev wlan0 scan: 13 BSS
```

The loop lowers the BLE report rate by the same amount whatever it reads. That is the known
effect of load on the other CPU
(`docs/debugging/2026-12-12_ble-scan-rate-drops-with-load-on-other-cpu.md`), not the sensor.
No `range register not readable` message and no WARN in any boot.

Cost of a read: 2000 reads of `temp1_input` from a shell loop took 15.1 s, 2000 reads of the
`name` attribute next to it 16.5 s (a second loop was running, see traps). The conversion is
not measurable against the cost of the system calls.

### Assumed, and the error it can cause

- **Range.** The driver trusts the DAC value it reads and the table of ESP-IDF. It does not
  move the range. In the default range ESP-IDF states an error below 1 C from -10 to 80 C;
  above 80 C the reading is still produced but outside the range the table is specified for,
  and the 8-bit code saturates at 255 (91 C before correction). If the PHY moves the range
  the driver follows; whether the PHY's ROM code ever does was not observed.
- **Calibration.** Applied as ESP-IDF's `esp_driver_tsens` does. Whether the PHY applies the
  same correction internally is unknown and does not matter for the hwmon value.
- **The formula's absolute accuracy** was not checked against a thermometer.
- `TSENS_CLK_CONF` bit 0 ("regbank clock gating enable"): ESP-IDF's driver does not set it for
  this chip and neither does ours; the PHY sets it later. The sensor answers without it.
- The libphy code also sets bits 23 and 9 at offset 0x18 of the sensor block. In ESP-IDF's
  register header those bit positions belong to `TSENS_CTRL` (offset 0), not to the register
  at 0x18. Not followed up.

### Not verified

- A boot with no radio driver in the kernel (`CONFIG_ESP32S31_RADIO=n`). The probe path that
  runs before the radio exists was exercised at every boot, the `!RADIO` variant of the lock
  header was not compiled.
- The power-up path after the radio has switched the sensor off (`phy_xpd_tsens`): the radio
  did not switch it off in these boots.
- A range other than the default one.
- Temperatures above 56 C.
- The BOOT line reads through evdev, not through the GPIO character device: gpio-keys holds
  the line, so a character device request returns `Resource busy` (shown below). The
  character device does show the line as claimed, input, active low.
- No thermal zone (the image has `CONFIG_THERMAL` off; the node has `#thermal-sensor-cells`).

## Device tree for the Zero

### Pin facts

`docs/hardware/README.md` has the table with the source of each pin. In short: BOOT GPIO61,
LED GPIO60, UART0 GPIO58 (TX) and GPIO59 (RX), I2C on GPIO52 and GPIO53 (40-pin connector),
SD on GPIO20 to GPIO25 (40-pin connector), USB Type-C on GPIO33 and GPIO34, RESET on CHIP_PU.

### What the board file contains

- `model = "Waveshare ESP32-S31-Zero"`, `compatible = "waveshare,esp32-s31-zero",
  "esp,esp32s31"`.
- USB Serial/JTAG console: the node is in `esp32s31.dtsi` (always enabled), alias `serial1`.
  The console arguments still come from U-Boot (`console=ttyS0 console=ttyGS1`).
- `gpio-keys` with the BOOT button: GPIO61, active low, `BTN_0`, 20 ms debounce.
- I2C0 enabled on GPIO52 (SDA) and GPIO53 (SCL) with internal pull-ups (the board's are not
  fitted). These are the pins the vendor's I2C example uses. They are on the 40-pin
  connector, not on the castellated pads, and nothing else in the tree uses them.
- UART0 enabled on its default pads, as before (U-Boot's `console=ttyS0` and the getty on
  `ttyS0` need it).
- USB OTG host enabled as before (solder pads only).
- SD: pins and controller properties described, `status = "disabled"` (no socket).
- No Ethernet: the `emac` node stays disabled, which also frees GPIO5 to GPIO19 that the
  CoreBoard-1 tree claimed for RGMII.
- WS2812 LED and RESET button: comment only. A WS2812 needs a timed bit stream (RMT or SPI);
  there is no driver for either here.
- Everything the radio driver needs is in `esp32s31.dtsi` and unchanged: the DMA pool
  shortened to leave the radio heap, the interrupt matrix. The radio driver has no node.

### Memory and flash: still 16 MB, on purpose

The board has 32 MB of PSRAM and 32 MB of flash. The tree keeps `memory@50000000` at 16 MB
and the root filesystem window from the BSP overlay. Reason: U-Boot's SPL maps exactly 16 MB
of PSRAM (`PSRAM_VADDR_START 0x50000000`, `PSRAM_VADDR_END 0x51000000` in
`board/espressif/esp32s31/spl_psram.h`) and the flash image is built for 16 MB
(`flash_args`: `--flash-size 16MB`). Declaring 32 MB to the kernel without changing the SPL
would hand it addresses with nothing mapped behind them. Changing the SPL was out of scope
(no SPL or U-Boot flashing in this task).

### How U-Boot finds the device tree

`include/configs/esp32s31.h`: `fdt_addr=0x40200000`, `xipboot=... booti ${kernel_addr} -
${fdt_addr}`. The flash is mapped at 0x40000000 from flash offset 0x100000, so that address
is flash offset 0x300000. U-Boot reads whatever blob is there; the file name plays no role.
U-Boot's own device tree is a different one, inside `u-boot.itb`. So the change is only: the
Buildroot option, which the BSP's `post-image.sh` uses for the merged file and for the name in
`flash_args`, and `flash-radio.sh`.

The root filesystem flash node still comes from the BSP overlay
`esp32s31-function-core-board-1-test-generic.dtbo`. It targets `/soc` by path and applies to
the Zero tree unchanged; the name is misleading but the content is not board specific.

### Evidence, build #28

```
Linux esp32s31 6.18.0 #28 SMP Sat Dec 12 13:01:52 MST 2026 riscv32 GNU/Linux
~ # cat /proc/device-tree/model; tr '\0' ' ' < /proc/device-tree/compatible
Waveshare ESP32-S31-Zero
waveshare,esp32-s31-zero esp,esp32s31
[    0.125682] Memory: 13704K/16384K available (4090K kernel code, 314K rwdata, 643K rodata, 147K init, 193K bss, 2272K reserved, 0K cma-reserved)
[    1.550740] 2038a000.serial: ttyS0 at MMIO 0x2038a000 (irq = 14, base_baud = 2500000) is a ESP32S3 UART
[    2.203488] 20391000.syscon: ttyGS1 at MMIO 0x20391000 (irq = 15, base_baud = 0) is a ESP32S3 ACM
[    2.255353] physmap-flash 40b00000.flash: physmap platform flash device: [mem 0x40b00000-0x40efffff]
[    2.614711] esp-i2c 20385000.i2c: ESP I2C adapter registered at (ptrval), 100000 Hz, IRQ 24
[    2.632953] input: gpio-keys as /devices/platform/gpio-keys/input/input0
~ # s31gpio info 60 61; s31gpio get 61; s31gpio key /dev/input/event0 256; grep BOOT /proc/interrupts
gpiochip0: 20583000.gpio, 62 lines
line 60: name "" consumer "" free input
line 61: name "" consumer "BOOT" used input active-low
line 61: name "" consumer "BOOT" used input active-low value: Resource busy
/dev/input/event0 (gpio-keys): key 256 is released
 61:          0          0 esp-gpio  61 Edge      BOOT
~ # i2cdetect -y 0
(all 112 addresses "--", 0.27 s)
~ # ps | grep dropbear
   45 root     /usr/sbin/dropbear -F -s -r /etc/dropbear_host_key
~ # iw dev wlan0 link
Not connected.
```

- The BOOT button was read idle only. Nobody was there to press it: the released state, the
  claimed line and the registered interrupt are verified, a press is not.
- `i2cdetect` shows an empty bus, the expected result with nothing connected. That proves the
  controller runs and gets no acknowledge; it does not prove that the signals reach GPIO52 and
  GPIO53.
- UART0: the driver probes and `ttyS0` is a console; no adapter is connected, so nothing was
  seen on the pins.

## Failures and their causes

- None that stopped a boot. Builds #27 and #28 each booted at the first attempt (#28 was flashed twice); the
  known-good images of #26 in `src/known-good-26/` were not needed.
- `s31bt lescan` failed once with `Network is down`: `hci0` was down after the reboot;
  `s31bt up` first.
- No root-caused bug in this work, so no `docs/debugging/` file.

## Measurement traps

- **A shell loop left running.** `kill %1` after `loop & s31bt ... ` killed the wrong job when
  commands overlapped on the console, and a `temp1_input` read loop kept running through the
  next measurements. The "idle" value of that run (code 150) and its load run are not idle
  values and are not used above. Check `jobs` before an idle measurement, or reboot.
- `console-run.py` sends the next command after 1.5 s of silence; a command that prints late
  (a scan, a timed loop) needs an explicit `wait:N`, otherwise outputs interleave.
- The first code after power-up is low (131 and 140 in the probe lines, against 140 to 146 a
  few seconds later): it is taken 300 us after power-up, 2.4 s after reset, and the chip is
  still warming up from the download mode it was flashed in. Do not use the probe line as an
  idle value.
- `cat /etc/s31wifi.conf | wc -c` printing 63 does not mean the file exists: with `2>&1` it
  counts the error message.

## Open

- Why the hand-measured idle code (159) was higher than the idle codes here (139 to 142).
- Whether the PHY ever changes the range, and what it does above 80 C.
- The upper 16 MB of PSRAM and flash.
- A driver for the LED.
- The same device tree for the hello-python and non-XIP images (they still use the
  CoreBoard-1 tree and its fragment).

## CORRECTION 2026-12-13

Found while measuring heat under Wi-Fi traffic
(`docs/thermal/2026-12-13_heat-under-wifi-traffic.md`). The claims above are left as written;
these are withdrawn or settled:

- **Withdrawn: "the PHY ... keeps its own idea of the range" and "changing it underneath would
  shift the PHY's temperature by 28 C per step".** The ROM code (`phy_tsens_temp_read_local`)
  reads the range register before every conversion, and `phy_tsens_dac_cal` moves the range
  when the result is outside the one in use. The driver may move the range too. Since kernel
  `#58` it does, by the same rule (commit `d1a78c028`).
- **Settled: "whether the PHY's ROM code ever does [move the range] was not observed" and
  "what it does above 80 C".** It does: under a continuous upload the register went from 15
  to 7 at a reading of 84.4 C, and readings in the two ranges agree. With Wi-Fi power save on
  the register went back to 15.
- **Settled: the idle code measured by hand (159) against the driver's (139 to 142).** It is
  the state of the radio: code 116 with `wlan0` down, 129 to 134 joined with power save on,
  147 to 154 joined with power save off, in one boot. Not a sensor error.
- **Changed: the `raw` attribute** prints a fifth field, the number of range changes made by
  the driver, and takes an offset (-2 to 2) or `auto` for comparing ranges.
- **Changed: "No thermal zone".** There is one since `#59`.

