# Upstream notes: Espressif's ESP32-S31 Linux preview

Extracted 2026-12-11 from
[Linux on a Microcontroller: The ESP32-S31](https://developer.espressif.com/blog/2026/12/linux-on-esp32-s31/)
(Mahavir Jain and Shreyash Bubane, 2026-12-10). Paraphrased, with short quotes for log lines.
Anything marked "not stated" is absent from the article and still has to be found in the repos.
None of this has been verified on our hardware yet.

## Hardware

- Board: machine model `Espressif ESP32-S31-Function-CoreBoard-1` (from the kernel log). The
  article says device trees exist for two S31 boards without naming the second.
- CPU: 2 x RISC-V rv32imafc at 320 MHz plus a low-power core. The FPU is not used yet; the
  toolchain targets rv32imac, so floating point is soft.
- MMU: Sv32. Interrupts: CLIC behind an interrupt matrix. CLINT present, unused by Linux.
- On-chip SRAM: 512 KB at `0x2F000000`. 256 KB of it is reserved as the default DMA pool.
- PSRAM: 16 MB on the boards used (up to 32 MB), mapped at `0x50000000`.
- NOR flash: 16 MB on the boards used (up to 32 MB), mapped at `0x40000000`.
- Peripherals on the chip: GbE MAC (RGMII), Wi-Fi 6, BLE 5.4, 802.15.4, USB OTG HS,
  USB Serial/JTAG, SDIO, CAN FD, I2C, SPI, UART, LCD, camera.
- Not stated: wiring, pin numbers, which UART carries the console, Ethernet PHY, power.

## Source

| Component | Repo | Branch |
|---|---|---|
| Linux 6.18 | https://github.com/espressif/linux | `integration/v6.18-esp32s31` |
| U-Boot 2024.07 | https://github.com/espressif/u-boot | `integration/v2024.07-esp32s31` |
| OpenSBI 1.6 | https://github.com/espressif/opensbi | `integration/v1.6-esp32s31` |
| Buildroot fork | https://github.com/espressif/buildroot | `integration/v2025.02` |
| Buildroot external tree, defconfigs | https://github.com/espressif/esp-buildroot-external | `buildroot/v2025.02-esp32s31` |
| Board support, image tools | https://github.com/espressif/esp-linux-bsp | `integration/v1.0-esp32s31` |
| Examples | https://github.com/espressif/esp-linux-examples | `main` |
| Emulator | https://github.com/espressif/esp-emulator | not stated |

- The article builds against upstream Buildroot `2025.02.19`, not the fork.
- Toolchain: multilib `riscv64-esp-linux-musl`, GCC 14.1.1, downloaded by Buildroot.
- No commit hashes or tags are given. Record the ones we build from.
- ESP-IDF is not involved.
- Independent ports, not affiliated with Espressif: https://github.com/GrieferPig/esp32-s31-linux
  and https://github.com/annoyedmilk/esp32-s31-linux
- Issues: https://github.com/espressif/esp-linux-examples/issues

## Build and flash (as given)

```bash
git clone https://github.com/espressif/esp-buildroot-external.git -b buildroot/v2025.02-esp32s31
git clone https://gitlab.com/buildroot.org/buildroot.git -b 2025.02.19
cd buildroot
make BR2_EXTERNAL=../esp-buildroot-external \
    espressif_esp32s31_function_core_board_nor_hello_python_defconfig
make
esptool --chip esp32s31 -p /dev/ttyUSB0 -b 921600 write-flash 0x0 output/images/s31_full_flash.bin
```

- Host needs the usual [Buildroot prerequisites](https://buildroot.org/downloads/manual/manual.html#requirement).
- esptool must support ESP32-S31; it is found on `PATH` or through `ESP_ESPTOOL`. Minimum
  version: not stated.
- Console: 115200 baud.
- The defconfig name for the standard (non-Python) image: not stated. List
  `esp-buildroot-external/configs/` to find it.
- Emulator, no hardware needed:
  `esp-emu --chip esp32s31 --firmware output/images/s31_full_flash.bin --psram-size 16M --net user`
  (guest gets DHCP, host reachable at 192.168.4.1). Install steps: not stated.
  `--psram-size 32M` is accepted and is what the Zero's device tree needs (32 MB memory node;
  with 16M that tree hangs the emulated kernel early, as it would an R16 board).

## Flash layout (hello-python image)

| Offset | Contents | Used | Slot |
|---|---|---|---|
| `0x002000` | U-Boot SPL, loaded by the ROM | 37 KB | up to 1 MB |
| `0x100000` | FIT: OpenSBI, U-Boot, U-Boot DT | 253 KB | 2 MB |
| `0x300000` | Linux device tree | 9 KB | 2 MB |
| `0x500000` | Kernel, XIP at `0x40400000` | 3.58 MB | 4 MB |
| `0x900000` | cramfs rootfs, mapped at `0x40800000` | 6.9 MB | 7 MB |

The standard image keeps a 4 MB rootfs slot at `0xC00000` instead.

## Boot chain and expected log

ROM -> U-Boot SPL (in SRAM at `0x2f040000`) -> OpenSBI -> U-Boot -> Linux (XIP from flash,
data in PSRAM).

```
ESP-ROM:esp32s31-20251218
load:0x2f040000,len:0x9444
entry 0x2f040000
U-Boot SPL 2024.07
flash-qio: QIO @ 80 MHz enabled
Trying to boot from NOR
OpenSBI: ESP32-S31 firmware active
U-Boot 2024.07
DRAM:  320 KiB (effective 16.3 MiB)
## Flattened Device Tree blob at 40200000
Loading Device Tree to 50ffa000, end 50fff4cb ... OK
Starting kernel ...
[    0.000000] Linux version 6.18.0 (riscv64-esp-linux-musl-gcc 14.1.1 ...)
Machine model: Espressif ESP32-S31-Function-CoreBoard-1
SBI specification v2.0 detected
esp32s31-systimer: 16000000 Hz clocksource+clockevent, irq 11
smp: Brought up 1 node, 2 CPUs
Memory: 13964K/16384K available (2784K kernel code, 144K rwdata, 441K rodata, 144K init, 107K bss, 2012K reserved)
Starting ESP Linux example: hello-python
Hello, ESP Linux! This is Python 3.12.15 on riscv32
~ #
```

Timing from reset: kernel jump at 2.1 s (2.0 s is the U-Boot countdown, `CONFIG_BOOTDELAY=0`
removes it), init 1.8 s later, Python greeting 3.9 s after that, prompt at 8.5 s. About 3 s
without the countdown and the greeting.

## What works, per the article

- Both cores online, CPU hotplug through `/sys/devices/system/cpu/cpu1/online`.
- Ethernet with DHCP (`udhcpc -i eth0`), I2C, GPIO, pinctrl.
- SD/MMC and USB OTG drivers are in the tree; hardware validation is not stated.
- BusyBox, CPython 3.12 (`.pyc` only, trimmed stdlib), `http.server`, paho-mqtt, `fork()`.
- CoreMark 788.76 iterations/s (2.46 CoreMark/MHz), one core, `-O2`.
- About 10 MB free after boot; a Python process with a server in it takes 5 to 6 MB.

## Limitations and Espressif's stated next steps

- No Wi-Fi, Bluetooth or 802.15.4 under Linux yet.
- No FPU use.
- Rootfs is read-only cramfs. Writable storage (JFFS2, SD, NAND, NFS) is planned and would
  move the kernel from XIP to PSRAM.
- No secure boot, flash/PSRAM encryption, crypto acceleration or TEE yet.
- 32 MB flash/PSRAM variants in one image are planned.
- Kernel size options in use: `CONFIG_CC_OPTIMIZE_FOR_SIZE`, `CONFIG_SLUB_TINY`.
- The article calls the software a preview, not a product.

## Checked against the repos (2026-12-11)

- `esp-buildroot-external` at `a87fc32`: its README tells users to build with Espressif's
  Buildroot fork (`integration/v2025.02`, `9bdc6fa` when fetched), described as v2025.02 plus
  Espressif patches. This contradicts the article's upstream `2025.02.19`. We use the fork.
- The README flashes at 1152000 baud and suggests 460800 if unstable; the article uses 921600.
- Defconfigs in `configs/`: `function_core_board_1`, `function_core_board_1_xip_nor`,
  `function_core_board_nonxip`, `function_core_board_nor_{blink,hello_python,hello_world,sd_rootfs,system_dashboard}`,
  `korvo_1`, `korvo_1_xip_nor` (all prefixed `espressif_esp32s31_`). The second board is the
  ESP32-S31-Korvo-1.
- Console: `inittab` and `esp-example-target.conf` use `ttyS0` at 115200.
- Toolchain URL in the defconfig: `riscv64-esp-linux-musl-14.1.1_20260922`, kernel headers 6.6.
- esptool 5.7.0 accepts `--chip esp32s31`; 5.0.2 was not tested.
- Emulator: `espressif/esp-emulator` publishes release binaries; v1.5.0 has an
  `x86_64-unknown-linux-gnu` tarball containing a single `esp-emu` binary.
