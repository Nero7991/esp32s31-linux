# Radio stage 6a: ESP-IDF's Bluetooth controller inside the Linux kernel, raw HCI (2026-12-12)

## The question

"Link the Bluetooth controller library into the kernel payload next to Wi-Fi, initialise and
enable it from a kernel thread through a new `/proc/s31radio` command, send HCI Reset, Read
BD_ADDR and Read Local Version Information, and print the Command Complete events in `dmesg`.
No `hci_dev` yet. Wi-Fi scanning must still work in the same boot."

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: Linux 6.18 fork, local branch
`esp32s31-zero/radio-wip` at `ec0f1aec2`; ESP-IDF `2ef4b3a9` sources; `esp32s31-bt-lib`
`0db451f4`, `esp-phy-lib` `65cc4d05`, `esp-coex-lib` `5c9ffdea`, Wi-Fi library `b24ed8ad`.
Reference under plain ESP-IDF, same board, about half an hour earlier (`stage0-ble.md`): init 5.5 ms,
enable 87 to 122 ms, 70 advertisers and 170 reports per second in a passive scan, RSSI -95 to
-45 dBm.

## The answer

Done, and one step further: the controller also receives. From a fresh boot:

```
~ # echo bt all > /proc/s31radio          # init, enable, the three commands
s31radio: bt: esp_bt_controller_init returned 0 (0x0) after 17226 us, status 1
s31radio: bt: esp_bt_controller_enable returned 0 (0x0) after 99831 us, status 2
s31radio: bt: event len 6: 04 0e 03 01 00 00
s31radio: bt: event len 7: 04 0e 04 05 03 0c 00
s31radio: bt: reset (opcode 0x0c03): answered after 3275 us, status 0x00
s31radio: bt: event len 15: 04 0e 0c 05 01 10 00 0e 00 00 0e e5 02 00 00
s31radio: bt: read local version (opcode 0x1001): answered after 1546 us, status 0x00
s31radio: bt: event len 13: 04 0e 0a 05 09 10 00 xx xx xx xx xx xx
s31radio: bt: read bd_addr (opcode 0x1009): answered after 1598 us, status 0x00
~ # echo bt scan 10 > /proc/s31radio      # passive LE scan, receive only
s31radio: bt: passive scan 10 s: 1392 advertising reports in 1392 events, 66 advertisers (16 public, 50 random), rssi -96 to -46 dBm
~ # ip link set wlan0 up; iw dev wlan0 scan | grep -c ^BSS
15
```

(The lines are from sequence A below, where the three steps were typed one by one.) Read Local
Version says HCI version `0x0e`, LMP version `0x0e`, manufacturer `0x02e5` (Espressif). The
address bytes are blanked by the driver.

Six passive scans in three boots gave 1392 to 1438 reports from 66 to 69 advertisers per 10 s,
RSSI -96 to -46 dBm, with Wi-Fi never used, started, scanning in between, or started first.
`iw dev wlan0 scan` listed 13 to 16 BSS in the same boots, before and after Bluetooth use.
No WARN, BUG, Oops or payload abort in any of the final-code runs.

What does not work: `esp_bt_controller_disable()` (the driver refuses `bt disable`), and one
library self-check had to be replaced. Both are below. No `hci_dev`: registering one needs the
kernel's Bluetooth core configured in and a send path through a radio thread, which is not
trivial; it is stage 6b in `bt-port-study.md`.

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local, not pushed):

| Commit | Content |
|---|---|
| `a9d5ddc9b` | `drivers/irqchip/irq-esp-intmtx.c`: `INTMTX_MAX_SRC` 127 to 169. The controller uses source 133 |
| `c32ca6ed0` | `drivers/platform/espressif/esp32s31-radio.c`, `.h`: `bt` commands, `s31k_bt_rx()`, command helper with a completion, advertising report counter |
| `ec0f1aec2` | `bt disable` refused unless forced |

Main repository, uncommitted:

- `tools/radio-payload/build.sh` (Bluetooth archives, second reference build, `BT=0` switch),
  `bt-sources.txt` (new: fifteen ESP-IDF sources compiled unmodified), `glue/bt/s31_bt_rtos.c`
  (new: FreeRTOS queue, semaphore, mutex and task calls, `esp_intr_alloc`, heap, small stubs),
  `glue/bt/s31_bt.c` (new: entry points `s31b_*`, the replaced self-check, `esp_read_mac`),
  `glue/s31_glue.c` (`esp_timer_is_active`, `esp_timer_get_expiry_time`, system start
  factored into `s31_system_init()`), `glue/s31_kernel.h`, `imports.txt` (`s31k_bt_rx`),
  `exports.txt`, `sections.lds` (the controller's RAM-code sections).
- `tools/idf-bt-hci-ref/` (new): controller-only ESP-IDF app. Its build directory
  (`src/idf-apps/bt-hci-ref/build`) supplies `compile_commands.json` and `sdkconfig.h` for the
  Bluetooth sources. It was built but **not run on the board**.
- `tools/idf-ble-ref/` (new, stage 0).

How to build and run:

```
(cd src/idf-apps && mkdir -p bt-hci-ref && cp -r ../../tools/idf-bt-hci-ref/. bt-hci-ref/ &&
 cd bt-hci-ref && . <esp-idf>/export.sh && idf.py --preview set-target esp32s31 && idf.py build)
tools/radio-payload/build.sh
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
tools/radio-payload/flash-radio.sh <port> kernel-only
# on the board
echo bt all > /proc/s31radio        # or: bt init, bt enable, bt test
echo bt scan 10 > /proc/s31radio    # passive scan, counts only
echo "bt hci 01 03 0c 00" > /proc/s31radio   # any command as H4 bytes
echo bt stat > /proc/s31radio
dmesg | grep 's31radio: bt'
```

### How the controller is put together

ESP-IDF's own controller sources are compiled as they are (`bt.c`, `btdm_broker.c`, the porting
layer under `components/bt/porting_btdm`, the VHCI transport `hci_driver_standard.c`,
`btbb_init.c`), including its OS layer `btdm_osal_freertos.c`. That file is written against
FreeRTOS queues, semaphores, mutexes, `esp_timer`, `esp_intr_alloc` and `heap_caps_malloc`;
the glue provides those calls (about twenty) on the kernel imports that already existed for
Wi-Fi. One kernel import was added (`s31k_bt_rx`). The kernel OS layer itself
(`esp32s31-radio-osal.c`) was not changed.

| Piece | Linux side |
|---|---|
| Event queues, semaphores | `s31k_queue_*`; a semaphore is a queue of one-byte items so that its count can be read and "give" works from interrupt handlers |
| Mutexes | `s31k_mutex_*` (recursive, no timeout) |
| Callouts | `esp_timer` on `s31k_timer_*`: kernel hrtimer, callback in the radio timer thread |
| Controller task `btdm` | kernel thread on CPU 1, 16 KiB kernel stack (4096 asked) |
| Interrupts | sources 127, 124, 133 as kernel interrupt numbers 8, 9, 10, each its own Linux interrupt on CPU 1 |
| Heap | internal SRAM pool only |
| System start | `s31_system_init()`: ROM CPU frequency, coexistence adapter, `coex_pre_init()`, once, from whichever radio is initialised first |
| HCI | `esp_vhci_host_send_packet()` from the command thread; `notify_host_recv` calls `s31k_bt_rx()` from the controller task |

Size: payload text 537856 to 816270, data 7080 to 7328, bss 18309 to 18821. vmlinux text
4461028, data 372666, bss 185872. xipImage 5064460 bytes (4777740 before), sha256
`a74ac1aa39f30100...`.

## Procedure

1. Trial link of the three archives with the fifteen sources outside the payload: 287 KB of
   text, 33 names missing, all ordinary ESP-IDF services. Decided to keep ESP-IDF's OS layer
   and supply FreeRTOS calls, instead of writing a new OS layer.
2. A controller-only ESP-IDF build for the compile commands (the NimBLE build compiles a
   different transport driver and defines `CONFIG_BT_NIMBLE_ENABLED` in `sdkconfig.h`).
3. Payload link through `build.sh`: every symbol accounted for on the first attempt.
4. First run with the console on: assertion in the broker self-check. Root cause and fix:
   `docs/debugging/2026-12-12_bt-broker-selfcheck-internal-ram.md`.
5. `bt init`, `bt enable`, `bt test` one at a time with the register line after each, compared
   with the ESP-IDF capture.
6. Passive scan as the receive test; first result zero reports with the MAC interrupt busy,
   fixed by setting the event masks (below).
7. Sequences from fresh boots with the console quiet: A (Bluetooth first, then Wi-Fi, scans
   interleaved), B (Wi-Fi first, then Bluetooth, forced disable, second enable), final kernel.
   Controls: Wi-Fi scan counts before and after, `dmesg` searched for WARN, BUG, Oops, ABORT,
   "reports in the second after the scan was disabled" to show the scan really stops.

## Evidence

`docs/logs/2026-12-12_hw-radio-stage6a-bt-hci.txt` has the three sequences. Complete console
captures are in `out/ble0/` (not in git).

Bring-up, Bluetooth first (sequence A):

```
s31radio: bt: s_ticks_per_us (rom) 40, free sram 131072
s31radio: BTDM_INIT: I (15473) BTDM_INIT: BTDM version [2857eac]
s31radio: BTDM_SLEEP: I (15474) BTDM_SLEEP: Using 136 kHz RC as clock source
s31radio: bt esp_intr_alloc source, flags: 0000007f 00000408
s31radio: interrupt source 127 -> irq 28 on cpu1 (affinity 0)
s31radio: BLE_CTRL_INIT: I (15479) BLE_CTRL_INIT: BLE controller compile version [fa8c337]
s31radio: BTDM_INIT: I (15487) BTDM_INIT: BTDM controller init OK
s31radio: bt: esp_bt_controller_init returned 0 (0x0) after 17226 us, status 1
s31radio: bt init: modem_conf=0000001d syscon clk_conf=7e601002 clk_conf1=00070080 power_st=64646400
s31radio: phy_init: I (17075) phy_init: phy_version 102,c74ba24,Sep 24 2026,10:10:07
s31radio: phy_init: W (17077) phy_init: failed to load RF calibration data (0x1101), falling back to full calibration
s31radio: phy: libbtbb version: c9cd63c, Sep 24 2026, 10:10:11
s31radio: interrupt source 124 -> irq 30 on cpu1 (affinity 0)
s31radio: task btdm: stack 16384 (asked 4096) prio 23 core 0 -> cpu1
s31radio: bt: esp_bt_controller_enable returned 0 (0x0) after 99831 us, status 2
s31radio: bt enable: modem_conf=0000001d syscon clk_conf=7e601002 clk_conf1=003fe080 power_st=64646400
s31radio: interrupt source 133 -> irq 32 on cpu1 (affinity 0)
```

Against ESP-IDF:

| | ESP-IDF | Linux |
|---|---|---|
| init | 5.5 ms | 17.2 ms alone, 16.2 ms after Wi-Fi (92.8 ms with the console printing) |
| enable | 87 ms, 122 ms (with PHY calibration) | 99.8 ms alone, 18.3 ms after Wi-Fi had calibrated |
| `modem_syscon` clk_conf, clk_conf1 after init | `7e601002`, `00070080` | same |
| clk_conf1 after enable | `003fe080` | same |
| `modem_syscon`, `modem_lpcon` power state | `64646400`, `66660000` | same |
| `modem_lpcon+0x18` after init / enable | `0b` / `0f` | `0e` / `0e` alone; `0b` / `0f` after Wi-Fi |
| interrupt sources | 127, 124, 133 | 127, 124, 133 |
| HCI command round trip | not measured | 1.5 to 5 ms |
| passive scan, reports per second | 170 | 139 to 144 |
| advertisers | 70 in 15 s, 72 in 33 s | 66 to 69 in 10 s |
| RSSI range | -95 to -45, -97 to -45 dBm | -93..-96 to -46 dBm |
| memory | 26.8 KB init, 31.3 KB enable (heap) | 36.2 KB init, 36.3 KB enable, 38.1 KB peak (SRAM pool, includes block headers and glue objects) |

Scans (10 s each):

| Boot | Wi-Fi state | Reports | Advertisers (public, random) | RSSI |
|---|---|---|---|---|
| A | never used | 1392 | 66 (16, 50) | -96 to -46 |
| A | wlan0 up, after two Wi-Fi scans | 1437 | 69 (17, 52) | -94 to -46 |
| A | wlan0 down again | 1402 | 66 (17, 49) | -93 to -46 |
| B | wlan0 up first, then Bluetooth | 1438 | 68 (17, 51) | -95 to -46 |
| final | never used | 1393 | 66 (16, 50) | -93 to -46 |
| earlier boot (build #15) | wlan0 up | 1429 | 67 (17, 50) | -93 to -46 |

Wi-Fi in the same boots, `iw dev wlan0 scan | grep -c ^BSS`: 15, 16, 16 (A); 16, 16, 14 (B);
13 (final); 15, 17 (build #15).

Counters at the end of sequence A:

```
s31radio: bt: controller status 2, events 4253, not events 0
s31radio: stat: sram pool 131072 bytes, used 66448, peak 72096, allocs 8989, misses 0; kmalloc overflow 0 allocs, 0 bytes live
s31radio: stat: interrupt 1 source 120 irq 36 off count 192
s31radio: stat: interrupt 8 source 127 irq 28 on count 0
s31radio: stat: interrupt 9 source 124 irq 30 on count 4534
s31radio: stat: interrupt 10 source 133 irq 32 on count 0
s31radio: stat: handlers: longest 484 us, interrupted user mode 0 times (0 with FS on), left FS dirty 0 times
s31radio: stat: task switches out of radio tasks 4644, with FS dirty 1
```

Disable (sequence B, before the command was made to refuse):

```
s31radio: task delete of btdm from s31radio: not supported, task left alive
s31radio: bt: esp_bt_controller_disable returned 0 (0x0), status 1
s31radio: bt esp_intr_alloc source, flags: 0000007c 00000408
s31radio: task btdm: stack 16384 (asked 4096) prio 23 core 0 -> cpu1
s31radio: bt: esp_bt_controller_enable returned 0 (0x0) after 10038 us, status 2
s31radio: bt: passive scan 5 s: no advertising report
```

## Measured and REJECTED (do not retry)

- "The Bluetooth OS layer has to be rewritten for Linux." ESP-IDF's `btdm_osal_freertos.c`
  runs unmodified on about twenty FreeRTOS, esp_timer and interrupt calls.
- "The controller's code that ESP-IDF keeps in RAM must be in RAM." It runs from flash here
  (for HCI and passive scanning); the only thing that insisted was the self-check.
- "No advertising reports means the receiver does not work." The first scan reported nothing
  while source 124 fired 1516 times in 10 s. After HCI Reset the event mask leaves LE Meta
  events off; with Set Event Mask (`ff ff ff ff ff ff ff 3f`) and LE Set Event Mask (`1f`)
  the reports arrive. `bt scan` now sends both.
- "`esp_bt_controller_disable()` can be used to stop the radio." It returns 0 but leaves the
  controller task blocked on a queue that has been freed, and after a second enable the
  receive path is dead (the interrupt shim asks for the source under a new number while the
  old registration exists). Refused by the driver now.
- "Bluetooth needs its own PHY bring-up." `esp_phy_enable(PHY_MODEM_BT)` shares the Wi-Fi
  path; either radio may come first.
- "Source 127 cannot be mapped (limit of the interrupt driver)." 127 was the last one
  accepted; 133 was the one refused. The limit is 169 now.

## Measurement traps hit

- Console quiet plus a payload abort looks like a dead board (see the debugging record). The
  first run of new code should be made with the console on.
- With the console on, `esp_bt_controller_init` took 92.8 ms instead of 17 ms: the library's
  log lines are printed synchronously over USB.
- The last `rc=0` of `bt enable` appears in the log before the controller task has hooked
  source 133 and sent its first event; those lines come a few milliseconds later.
- `s31p` takes a command, not standard input: `dmesg | grep ... | s31p` prints nothing and
  does not complain. Use `s31p sh -c "dmesg | grep ..."`.
- The scan counter only handles events that carry one report (all 8500 seen did). An event
  with several reports is counted but its RSSI and address are skipped.
- The advertiser count is the number of distinct addresses, and most addresses here are
  random (50 of 66), some of them rotating. It is not a count of devices.
- ESP-IDF's numbers are from half an hour earlier and a 15 s and a 33 s scan; rates are
  comparable, counts are not.
- `bt stat` after sequence A shows "events 4253" while the three scans report 4231 reports:
  the difference is the command answers and the start-up event.

## Not determined, open

- Why Linux sees about 140 reports per second and ESP-IDF saw 170. Candidates: the hour, or
  receive windows lost to late task or timer service under `PREEMPT_NONE` and `HZ=250`. A
  same-minute comparison needs the ESP-IDF app flashed again.
- Whether any of the controller's static data is referenced through the library's compressed
  pointers (`bt-port-study.md`, section 4). Nothing seen; not excluded.
- Anything that transmits: active scan, advertising, connections. Not tried, by instruction.
- The slow clock frequency handed to the controller is a constant, not measured.
- Disable, deinit, and enabling twice (needs task deletion in the kernel OS layer).
- The controller-only ESP-IDF app (`tools/idf-bt-hci-ref`) was not run on the board, so there
  is no ESP-IDF capture of the same three raw commands to compare byte for byte.
- Behaviour with Wi-Fi and Bluetooth scanning at the same instant, and any coexistence
  scheme under traffic.
- Bluetooth interrupts were never seen arriving in user mode in these runs (the counter stayed
  0); the F-register handling around handlers is the Wi-Fi code path, unchanged.
- Licence question of the linked image, unchanged from the README.

## State of the board

Linux radio image, kernel build #17 (`ec0f1aec2`, xipImage sha256 `a74ac1aa39f30100...`) at
`0x500000`, device tree and rootfs as before. The SPL at `0x2000` was rewritten once today from
`src/buildroot/output/images/spl_app.bin` after the ESP-IDF runs (the SPL of the hello-python
image build, which the earlier stage records say is the one on the board; not compared byte
for byte with what was there). Rebooted after the last test: shell on the USB console, `wlan0` down, no radio
initialised.
