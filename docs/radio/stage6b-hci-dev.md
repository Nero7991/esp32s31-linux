# Radio stage 6b: the Bluetooth controller as a standard HCI device, hci0 (2026-12-12)

## The question

"Expose the controller as a standard Linux Bluetooth HCI device: `CONFIG_BT` (LE only), an
`hci_dev` with open, close, flush and send, `hci_recv_frame` from the controller's receive
callback. Respect the controller's flow control (it asserts when it has no buffer for a
command), do not disable it on close (disable does not work), set the right quirks and a valid
public address. Minimal userspace for testing. Test: up, version and address through the stack,
a passive LE scan through the stack, 20 up/down cycles and 20 scans with memory figures, Wi-Fi
scan in the same boot in both orders, and one BLE scan overlapping a Wi-Fi scan. Scanning only:
no advertising, no connections, no pairing; Wi-Fi never joins."

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Software: Linux 6.18 fork, local branch
`esp32s31-zero/radio-wip` at `3c5fe7da4`; payload unchanged from stage 6a (ESP-IDF `2ef4b3a9`,
`esp32s31-bt-lib` `0db451f4`). Stage 6a for reference, same board, about an hour earlier: raw
passive scan 139 to 144 reports per second, 66 to 69 advertisers, RSSI -96 to -46 dBm.

## The answer

Done. `hci0` is registered at boot and behaves like any controller:

```
~ # s31bt info                         # after boot, nothing touched
hci0: bus virtual, flags 0x0: DOWN
address: xx:xx:xx:xx:xx:xx (set, not shown)
features: 00 00 00 00 60 00 00 00 (BR/EDR not supported, LE supported)
~ # s31bt up; s31bt info
hci0 up: ok
hci0: bus virtual, flags 0x5: UP RUNNING
version: hci 0x0e rev 0x0000, lmp 0x0e subversion 0x0000, manufacturer 0x02e5
read bd_addr: not zero, equal to the address the kernel holds, universal address
le buffers: 10 packets of 517 bytes
~ # s31bt lescan 10                    # raw HCI socket, passive
lescan passive extended 10 s: 1141 reports in 1141 events (114 per second), 63 advertisers (15 public, 48 random), rssi -95 to -45 dBm, 0 reports in the second after disable
~ # s31bt mgmt watch 10                # the kernel's own passive scan, management events
mgmt watch 10 s: 396 Device Found events, 55 advertisers (13 public, 42 random), rssi -93 to -45 dBm, 0 other events
~ # s31bt mgmt info
mgmt version 1.23
index list: 1 controller: hci0
hci0: address xx:xx:xx:xx:xx:xx (set), version 0x0e, manufacturer 0x02e5, class 000000, name empty
supported settings 0x0041be1b: powered connectable discoverable bondable le advertising secure-conn debug-keys privacy static-addr phy-configuration ll-privacy
current settings 0x00400201: powered le ll-privacy
```

20 of 20 up/down cycles and 20 of 20 scans pass with the SRAM pool at the same 66448 bytes
before and after and Slab at 1576 and 1580 kB. `iw dev wlan0 scan` lists 12 to 17 BSS in the
same boots, with Bluetooth started first or Wi-Fi started first. With both scanning at once
nothing fails: the BLE scan gets 72 reports per second instead of 116 and two of the three
Wi-Fi scans take 4.6 and 4.9 s instead of 2.5 s. No WARN, BUG, Oops, payload abort or
assertion in any run. No quirk is needed.

What is not as good as it could be:

- Through the stack the scan reports 110 to 125 packets per second where the raw `/proc` scan
  reports 132 to 154 in the same minutes. Not a driver loss: reception drops whenever the other
  CPU works on memory. Record: `docs/debugging/2026-12-12_ble-scan-rate-drops-with-load-on-other-cpu.md`.
- The controller is initialised and enabled at every boot (the Bluetooth core powers a new
  device on once) and stays enabled, because disabling it still does not work. Closed, it sits
  in standby after an HCI Reset: its MAC interrupt count stays 0. It keeps 36 KB of the 128 KB
  SRAM pool.
- No BlueZ in the image. The test tool is our own (`tools/bt/s31bt.c`).

## What was built

Kernel, `src/linux` branch `esp32s31-zero/radio-wip` (local, not pushed):

| Commit | Content |
|---|---|
| `3c5fe7da4` | `drivers/platform/espressif/esp32s31-radio-hci.c` (new), `esp32s31-radio.c`, `.h`, `Kconfig`, `Makefile`: hci0, the two threads, `bt register`, `bt stat` counters, raw `bt` commands refused while hci0 is up |

Main repository, uncommitted:

- `tools/radio-payload/kernel.config`: `CONFIG_BT=y`, `BT_LE=y`, `BT_BREDR`, `BT_RFCOMM`,
  `BT_BNEP`, `BT_HIDP`, `BT_LE_L2CAP_ECRED`, `BT_MSFTEXT`, `BT_AOSPEXT` off,
  `ESP32S31_RADIO_BT_HCI=y`, `ESP32S31_RADIO_BT_HCI_DEFER` off.
- `configs/radio-xip-usb-console.fragment`: `BR2_ROOTFS_POST_BUILD_SCRIPT`.
- `board/radio/post-build.sh` (new): compiles `s31bt` into the target tree.
- `tools/bt/s31bt.c` (new): the test tool. `board/radio/rootfs_overlay/usr/bin/s31btstress`
  (new): the cycle and scan test.
- The payload sources (`tools/radio-payload/glue`, `build.sh`, `imports.txt`, `exports.txt`)
  did not change: the two calls of stage 6a are all the driver needs.

How to build and run:

```
BR_FRAGMENT=configs/radio-xip-usb-console.fragment BR_OUT=out-radio scripts/build.sh \
    espressif_esp32s31_function_core_board_1_xip_nor_defconfig     # picks up the post-build script
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh
tools/radio-payload/flash-radio.sh <port>
# on the board
s31bt info; s31bt up; s31bt lescan 10; s31bt mgmt watch 10; s31bt down
s31btstress 20 20 3
echo bt stat > /proc/s31radio; dmesg | grep 'hci: '
```

### The driver

| `hci_dev` | What it does |
|---|---|
| registration | `hci_alloc_dev()`, bus `HCI_VIRTUAL`, `hci_register_dev()` from the driver's init (late initcall), or on `echo bt register > /proc/s31radio` with `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y`. The core then powers the device on once, runs its init sequence (21 commands) and powers it off 2 s later |
| `open` | `esp_bt_controller_init()` and `_enable()` if this boot has not done so, under `s31r_lock` (the lock Wi-Fi bring-up takes); then received packets go to the core |
| `close` | received packets go back to the raw path, one HCI Reset is sent and awaited. The controller stays enabled. Nothing is freed |
| `flush` | empties the transmit queue |
| `send` | prepends the H4 type byte and queues the skb. Commands and ACL data; anything else is refused |
| transmit thread `s31r/bt` | a radio task on the radio CPU for good (`s31k_run`): the only context that calls `esp_vhci_host_send_packet()`. Also runs open and close |
| receive | `s31k_bt_rx()` in the controller task copies the packet into a 32 KiB FIFO and wakes `s31r/btrx` on the other CPU, which allocates the skb and calls `hci_recv_frame()` |

Decisions, and why:

- **Flow control.** `esp_vhci_host_check_send_available()` is true whenever the controller is
  enabled, so it cannot be the gate. The driver reads Num_HCI_Command_Packets from every
  Command Complete and Command Status event and sends a command only while that credit is
  above zero. A command that has waited 2 s is dropped and counted (`dropped`, `err_tx`); it is
  never forced into the controller. In all tests: `held for credit 0, dropped 0`, credit 5
  when idle. The core sends one command at a time anyway; the gate is for raw socket users.
  ACL data is passed on relying on the core's accounting against LE Read Buffer Size (10
  packets of 517 bytes); that path has never run because no connection was made.
- **Close does not disable.** `esp_bt_controller_disable()` leaves the controller task on a
  freed queue (stage 6a). Close sends HCI Reset instead, which stops scanning and returns the
  link layer to standby. Evidence that this is idle: interrupt source 124 (Bluetooth MAC)
  counts 0 over 5 s with hci0 down, and `0 reports in the second after disable` on every scan.
  The PHY stays enabled for Bluetooth; the power cost was not measured.
- **Open at boot.** `hci_register_dev()` always schedules a power-on, so a registered device
  means an initialised and enabled controller from 3.5 s after power-up (48 ms init, 372 ms
  enable, with the console printing and the PHY calibration inside the enable; 18 ms and
  17 ms with the console quiet and Wi-Fi started first, sequence W). Refusing that
  first open was considered and rejected: the core then keeps the device in its setup state
  and hides it from the management interface.
- **Event masks.** After its own Reset the core sets the event mask and the LE event mask as
  part of its init, so reports arrive. After the Reset at close the masks are back at the
  controller's defaults; the raw `bt scan` command sets them itself.
- **Start-up event.** When the controller task starts, once per boot, it sends
  `04 0e 03 01 00 00` (Command Complete, opcode 0, no status byte). The core logs
  `Bluetooth: hci0: Unexpected cc 0x0000 with no status`. The driver keeps that one event
  (it still takes its credit).
- **Quirks: none.** The features say BR/EDR not supported (`60` in byte 4) and the core
  treats the controller as LE only. The supported-commands bitmap matches what the controller
  answers: the init sequence completes without an error line. Read BD_ADDR returns a non-zero
  address with neither the local nor the group bit set, so `HCI_QUIRK_INVALID_BDADDR` is not
  set. The glue derives it from the eFuse base address plus one (stage 6a); the answer was not
  compared with the eFuse value byte for byte in this stage.
- **Raw commands.** While hci0 is up, `/proc/s31radio` refuses `bt init/enable/test/scan/hci`
  with -EBUSY. With hci0 down they work as in stage 6a.

### Userspace

BlueZ was not built. In Buildroot `bluez5_utils` needs `libglib2` and `dbus`; from their usual
sizes that is several megabytes installed, against 1.13 MB of room left in the 4 MiB cramfs
window (an estimate, not a measurement). `hciconfig` and `hcitool` alone need neither library
at run time and could be built by hand; not tried. Instead `s31bt` (26 KB, no library) speaks
the same three kernel interfaces:

| Command | Interface | BlueZ counterpart |
|---|---|---|
| `s31bt up`, `down` | `HCIDEVUP`, `HCIDEVDOWN` ioctls | `hciconfig hci0 up/down` |
| `s31bt info` | `HCIGETDEVINFO`, then raw commands | `hciconfig -a`, `hcitool cmd` |
| `s31bt cmd OGF OCF ...` | raw HCI socket | `hcitool cmd` |
| `s31bt lescan [s] [active] [dup]` | raw HCI socket, passive by default | `hcitool lescan --passive` |
| `s31bt mgmt info`, `mgmt power on/off` | management socket | `btmgmt info`, `btmgmt power` |
| `s31bt mgmt watch s` | management socket: Add Advertisement Patterns Monitor, then count Device Found events | receive-only stand-in for `btmgmt find -l` |

`btmgmt find` makes the kernel scan actively (scan requests are transmitted). With an
advertisement monitor registered the kernel scans passively, without an accept list, and
reports every advertisement as `MGMT_EV_ADV_MONITOR_DEVICE_FOUND`; that is what `mgmt watch`
uses. `s31bt` prints no address, no name and no advertising data.

`s31bt lescan` tries the legacy scan commands first, as `hcitool` does. After the kernel's
init they are refused with status `0x0c` (the init uses extended advertising commands), and
the tool continues with LE Set Extended Scan Parameters and Enable. That is why the lines say
"extended".

## Procedure

1. Kernel configuration and a first build with `BT_HCI_DEFER=y`, so that the first boot did
   not touch the controller by itself. Console on.
2. Wi-Fi first: `wlan0` up, a scan, then `bt register`. Worked at the first attempt (W0).
3. Up, info, scan, management interface, Wi-Fi scan with hci0 up.
4. The report rate through the stack against the raw path, and the experiments of the
   debugging record. One of them moved `hci_recv_frame()` out of the controller task.
5. Final build with hci0 registered at boot. From a fresh boot: sequence F (Bluetooth first,
   Wi-Fi, overlap), `s31btstress 20 20 3`, Wi-Fi scan, error search. Reset, final state.
   Controls: Wi-Fi scan counts before, during and after; `0 reports in the second after
   disable`; the MAC interrupt count with hci0 down; raw scan in the same boot.

## Evidence

`docs/logs/2026-12-12_hw-radio-stage6b-hci-dev.txt` has the sequences. Complete captures are
in `out/bt6b/` (not in git).

Boot of the final image (kernel #21):

```
[    0.421366] Bluetooth: Core ver 2.22
[    0.423150] Bluetooth: HCI device and connection manager initialized
[    0.425917] Bluetooth: HCI socket layer initialized
[    0.431260] Bluetooth: L2CAP socket layer initialized
[    3.508492] s31radio: hci: hci0 registered
[    3.567896] s31radio: bt: esp_bt_controller_init returned 0 (0x0) after 47974 us, status 1
[    3.964738] s31radio: bt: esp_bt_controller_enable returned 0 (0x0) after 371994 us, status 2
[   25.206264] s31radio: hci: stat: hci0 registered, closed, opens 1, closes 1 (reset failed 0), credits 5, tx queue 0
[   25.208722] s31radio: stat: interrupt 9 source 124 irq 30 on count 0
[   30.273559] s31radio: stat: interrupt 9 source 124 irq 30 on count 0
```

Scans through hci0 (`s31bt lescan`, passive, interval and window 100 ms, no duplicate filter):

| Boot | State | Seconds | Reports | Per second | Advertisers (public, random) | RSSI dBm |
|---|---|---|---|---|---|---|
| W0 (#18) | Wi-Fi first, wlan0 up | 10 | 1102 | 110 | 61 (15, 46) | -93 to -44 |
| W0 | after a Wi-Fi scan | 10 | 1124 | 112 | 61 (15, 46) | -93 to -45 |
| W (#19) | Wi-Fi first, wlan0 up | 10 | 1170 | 117 | 65 (15, 50) | -93 to -44 |
| W | after a Wi-Fi scan | 10 | 1235 | 123 | 66 (16, 50) | -94 to -44 |
| F (#21) | Bluetooth first, Wi-Fi never used | 10 | 1141 | 114 | 63 (15, 48) | -95 to -45 |
| F | powered through the management socket | 5 | 576 | 115 | 58 (15, 43) | -92 to -45 |
| F | wlan0 up, after a Wi-Fi scan | 10 | 1225 | 122 | 66 (15, 51) | -121 to -44 |
| F | during three Wi-Fi scans | 12 | 859 | 72 | 62 (15, 47) | -92 to -44 |
| F | alone again | 12 | 1393 | 116 | 64 (15, 49) | -95 to -44 |
| F | stress, 20 scans | 3 each | 337 to 406 | 112 to 135 | 46 to 64 | -94 to -44 |

Kernel-driven passive scan (`s31bt mgmt watch 10`, the kernel's duplicate filter on): 396 and
414 Device Found events from 55 advertisers, RSSI -96 to -45 dBm (builds #21). Raw `/proc`
scan with hci0 down, boot W0: 1341 and 1349 reports in 10 s, 66 advertisers.

Wi-Fi, `iw dev wlan0 scan | grep -c ^BSS`: W0 14, 13; W 14, 14; F 12, 15 before the overlap,
15, 16, 17 during the BLE scan, 16, 16, 16 after it, 13 after the stress run.

Overlap (sequence F): a 12 s BLE scan started, three Wi-Fi scans started 2 s into it.

```
wifi scan 1 during the BLE scan: 15 bss
wifi scan 2 during the BLE scan: 16 bss
wifi scan 3 during the BLE scan: 17 bss
overlapped: lescan passive extended 12 s: 859 reports in 859 events (72 per second), 62 advertisers (15 public, 47 random), rssi -92 to -44 dBm, 0 reports in the second after disable
alone: lescan passive extended 12 s: 1393 reports in 1393 events (116 per second), 64 advertisers (15 public, 49 random), rssi -95 to -44 dBm, 0 reports in the second after disable
s31radio: cfg80211: scan 3: done after 4949 ms          (during the BLE scan)
s31radio: cfg80211: scan 4: done after 4557 ms          (during the BLE scan)
s31radio: cfg80211: scan 5: done after 2470 ms          (the BLE scan had ended)
s31radio: cfg80211: scan 6: done after 2470 ms          (alone)
```

The third Wi-Fi scan ran after the BLE scan was over (2 + 4.9 + 4.6 s is nearly the 12 s), so
the overlap covers two Wi-Fi scans. A second run of the same script (build #21, earlier boot)
gave 74 reports per second overlapped against 120 alone, Wi-Fi scans of 4932 and 4555 ms, 14,
15, 15 BSS.

Stress (`s31btstress 20 20 3`, sequence F, after everything above):

| Snapshot | hci0 opens / closes | Commands sent | Events received | SRAM used / peak | Slab kB | MemFree kB |
|---|---|---|---|---|---|---|
| before | 4 / 4 | 124 | 5966 | 66448 / 75280 | 1576 | 9832 |
| after 20 up/down cycles | 24 / 24 | 564 | 6406 | 66448 / 75280 | 1580 | 9844 |
| after 20 scans, still up | 25 / 24 | 666 | 13574 | 66448 / 75280 | 1580 | 9768 |
| end, down | 25 / 25 | 672 | 13580 | 66448 / 75280 | 1584 | 9716 |
| end, 15 s later | 25 / 25 | 672 | 13580 | 66448 / 75280 | 1580 | 9756 |

`up/down cycles: 20 of 20 ok`; held for credit 0, dropped 0, bad 0, no memory 0, fifo full 0,
reset failed 0 throughout. The 20 cycles take 5 s. SRAM is 66448 rather than 36288 because
Wi-Fi had been started in that boot; the Wi-Fi library keeps its 30 KB after `wlan0` goes
down. KernelStack 392 kB in every snapshot.

### Sizes and memory

| | Before (stage 6a, build #17) | After (build #21) | Difference |
|---|---|---|---|
| xipImage | 5064460 | 5420812 | +356352, 74 % of the 7 MiB slot (1919220 bytes free) |
| vmlinux text | 4461028 | 4797450 | +336422 |
| vmlinux data | 372666 | 383294 | +10628 |
| vmlinux bss | 185872 | 193896 | +8024 |
| rootfs.cramfs | 3043328 | 3059712 | +16384, 73 % of the 4 MiB window |
| payload text / data / bss | 816270 / 7328 / 18821 | same | 0 |
| MemTotal | 14160 kB | 14144 kB | -16 kB |
| SRAM pool after boot | 0 | 36288, peak 38112 | the controller, from boot |

Where the kernel growth sits (archive totals of the build): `net/bluetooth` 260062 bytes of
text, `crypto/` 95149 (there was no `CONFIG_CRYPTO` before: AES, CMAC, ECB, ECDH with ECC,
SHA-256, HMAC, DRBG, jitter entropy), the driver `esp32s31-radio-hci.o` 3768. xipImage sha256
`0fe93831cf9ca4cd...`, rootfs `dc4e8ed2e35e40fd...`.

`Memory:` line of the boot log, final image: `13712K/16384K available (3981K kernel code, 313K
rwdata, 612K rodata, 146K init, 189K bss, 2264K reserved)`. The last such line on record from
before Bluetooth is from the stage 4 image (no Bluetooth payload either): `13732K/16384K
available (3426K kernel code, 302K rwdata, 558K rodata, 145K init, 179K bss, 2244K reserved)`.

Memory after boot, idle, final image: MemFree 10636 kB, MemAvailable 10244 kB, Slab 1452 kB.

## Failures and their causes

- **`Bluetooth: hci0: Unexpected cc 0x0000 with no status`** at the first open (build #18).
  The controller's start-up event, see above. Kept in the driver from build #19.
- **Fewer reports through the stack than raw.** Root-caused as far as "any memory traffic on
  the other CPU reduces reception"; see the debugging record. The driver change made on the
  way (FIFO and receive thread) halves the time taken from the controller task per packet
  (422 to 212 us) and does not change the rate.
- **MemFree looked like a leak**: 600 kB lower after 40 runs of `s31bt info`, Slab unchanged.
  It was back 10 s after the last command (10204 kB against 10144 to 10236 at the start).
  Something frees with a delay; which allocation was not determined. `s31btstress` takes its
  last snapshot after 15 s for that reason.
- **Legacy scan commands refused** once the kernel has run its init: `s31bt cmd 0x08 0x000b
  00 a0 00 a0 00 00 00` answers `opcode 0x200b status 0x0c`. Expected by the specification;
  the tool falls back to the extended commands.
- Nothing asserted, nothing hung, the board never needed a manual reset.

## Measurement traps hit

- Single scans differ by up to 8 % with nothing changed. Compare alternating rounds.
- MemFree lags by seconds after bursts of socket use (above).
- The error search `grep -i 'WARN\|BUG\|Oops\|ABORT'` matches the Wi-Fi statistics line
  `... aborted 0 ...`. A count of 1 after `wifi stat` is that line.
- `s31btstress` clears the kernel log; a later `dmesg | grep` only sees what came after. The
  script keeps matching lines in its own output.
- With the console on, init and enable take 48 and 372 ms at boot; quiet, 18 and 17 ms (W).
  The 100 ms PHY calibration of stage 6a is inside whichever radio is enabled first.
- Advertiser counts are distinct addresses, most of them random and some rotating; 3 s scans
  see 46 to 64, 10 s scans 61 to 66. Two scans printed an RSSI minimum of -121 and -123 dBm,
  one report each, not followed up.
- `mgmt watch` counts a management address type; the first version of the tool had public
  and random swapped in that mode only (38 public, 14 random in an early run). Fixed.
- Stage 6a's numbers were taken about an hour earlier with an idle shell; counts between
  the two stages are not comparable to the last percent.

## Not determined, open

- Why memory traffic on the other CPU costs reception (debugging record).
- BlueZ itself (`hciconfig`, `hcitool`, `btmgmt`, `btmon`, `bluetoothd`) was not run against
  hci0. `s31bt` uses the same kernel interfaces, but it is our own code on both ends.
- The command credit gate and the two-second drop have never fired; they are untested code.
  So is the ACL transmit path, the ACL receive path, and the FIFO overrun path.
- `s31k_bt_rx()` from interrupt context: the code allows it; the library has only ever
  called it from the controller task.
- Suspend, rfkill, `hci_unregister_dev()` (the driver cannot be removed).
- Power drawn with the controller enabled and idle from boot.
- Behaviour with a Wi-Fi connection (never joined) and with anything that transmits on the
  Bluetooth side.
- The two open items of stage 6a that 6b did not touch: static data outside the SRAM window,
  the slow clock constant.
- With `BT_HCI_DEFER=y` and no `bt register`, the raw path was not retested in this stage.

## What a later stage needs for advertising and connections

1. **Permission to transmit.** Nothing in the driver prevents it: `btmgmt advertising on`,
   `s31bt lescan 10 active` or a connect request would go straight to the controller. The
   only guard today is that nobody asks.
2. **Timing (the main risk).** The link layer's code runs from flash on a CPU whose reception
   already suffers from memory traffic on the other core, under `PREEMPT_NONE` with `HZ=250`.
   A connection has deadlines per connection event. Expect to need the controller's
   interrupt path in internal SRAM (as ESP-IDF's linker script arranges), the controller task
   at real-time priority, and possibly `CONFIG_PREEMPT` and high-resolution timers.
3. **Close that really disables** (stage 6c): task deletion in the OS layer and interrupt
   slot reuse, so that `hdev->close` can call `esp_bt_controller_disable()` and the SRAM
   comes back. Until then a connection that is up when hci0 goes down is only ended by the
   Reset.
4. **ACL data.** The transmit path exists and relies on the core's buffer accounting; test it
   with a connection, including the controller's behaviour when its msys buffers run out
   (`esp_vhci_host_send_packet()` asserts there too).
5. **Security.** The controller cannot do P-256 (`wr_base_registry_genEccKeyPair` returns -1);
   the kernel's SMP brings its own ECDH (`CONFIG_CRYPTO_ECDH` is in). The supported-commands
   bitmap should be checked for the two commands before pairing is tried.
6. **A host.** `bluetoothd` needs D-Bus and glib, which do not fit the 4 MiB rootfs window.
   Either a larger rootfs (the flash has 32 MB, the layout uses 16) or more of `s31bt`
   (`btmgmt`-style advertising and connection commands are a few dozen lines each).
7. **Coexistence under traffic.** Overlapping scans share the air roughly half and half
   without errors. Nothing is known about a Wi-Fi connection next to a BLE connection.

## State of the board

Linux radio image, kernel build #21 (`3c5fe7da4`, xipImage sha256 `0fe93831cf9ca4cd...`) at
`0x500000`, rootfs with `s31bt` and `s31btstress` at `0xC00000`, device tree as before; SPL and
U-Boot not touched. (Build #21 was made just before the commit; the commit differs from the
built source in one comment line.) Reset after the last command: shell on the USB console, `hci0` DOWN, `wlan0`
DOWN, Wi-Fi library not initialised. The Bluetooth controller is enabled (it is at every boot
now) and in standby: no scan, MAC interrupt count 0.
