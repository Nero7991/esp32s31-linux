# Wi-Fi and Bluetooth port

Decision (2026-12-11, by the repo owner): run Espressif's radio libraries inside the Linux
kernel in supervisor mode, the architecture of GrieferPig's independent port
(https://github.com/GrieferPig/esp32-s31-linux), but built from Espressif's standard ESP-IDF
libraries and headers, as our own port on our kernel fork.

Background and the full technical map: `radio-port-study.md` (source reading only; nothing in
it was built or run).

## Libraries

Binary-only, Apache-2.0, fetched from Espressif at the commits ESP-IDF pins. Not committed
here, and neither are linked payloads or flash images that contain them.

| Repo | Contents | Commit pinned by ESP-IDF `2ef4b3a9` |
|---|---|---|
| `espressif/esp32-wifi-lib` | Wi-Fi MAC and stack | `b24ed8ad` |
| `espressif/esp-phy-lib` | PHY | `65cc4d05` |
| `espressif/esp-coex-lib` | Wi-Fi/BT coexistence | `5c9ffdea` |
| `espressif/esp32s31-bt-lib` | Bluetooth controller | `0db451f4` |

Whether a GPL-2.0 kernel image with these linked in may be distributed is an open legal
question. Until it is settled, publish source and fetch scripts only.

## Stages

0. Radio works on this board under plain ESP-IDF. **Wi-Fi done, see below. BLE done
   2026-12-12: a passive scan under ESP-IDF sees 70 advertisers, RSSI -95 to -45 dBm; register,
   interrupt, heap and timing capture in `stage0-ble.md`.**
1. Payload links into the kernel; PHY calibration runs from a kernel thread.
   **1a done 2026-12-11: `register_chipv7_phy` returns 0 from a kernel thread, see
   `stage1a-phy-in-kernel.md`.** Not done: the rest of `esp_phy_enable`, any RF check, a
   proper (per-process) identity mapping, the F-state handling.
2. Wi-Fi init and scan results in `dmesg`. **Done 2026-12-12: `esp_wifi_init_internal`,
   `esp_wifi_start` and a station scan run from kernel threads and list 8 to 10 access points,
   see `stage2-wifi-init-scan.md`.** Not done: a same-hour comparison with ESP-IDF, deinit,
   power save, anything that transmits beyond a scan.
3. cfg80211 scan (`iw dev wlan0 scan`). **Done 2026-12-12: `wlan0` on a fullmac wiphy,
   `ip link set wlan0 up/down` starts and stops the library, `iw dev wlan0 scan` lists 12 to 18
   BSS with the real beacon and probe response elements, see `stage3-cfg80211-scan.md`.**
   Not done: anything about regulatory beyond declaring channels 1 to 11 at 20 dBm.
4. Connect to an open AP, data path. **Prepared 2026-12-12, not yet run against a network:
   cfg80211 connect and disconnect for open networks, station events with reason code
   mapping, transmit and receive through `esp_wifi_internal_tx` and
   `esp_wifi_internal_reg_rxcb`, see `stage4-prep-connect-path.md`.** Tested only with a
   network name that does not exist: 93 of 93 attempts end with ESP-IDF reason 201 and a
   cfg80211 connect timeout, no leak, no WARN over 83 connects, 91 scans and 22 up/down cycles
   in one boot. Never associated: no authentication, no frame sent or received for real.
   Joining is locked by default (`echo "cfg join 1" > /proc/s31radio` unlocks it). The
   five-minute test for the first real join is in that file.
5. WPA2-PSK. **Prepared 2026-12-12, not yet run against a network: ESP-IDF's supplicant
   (33 source files, its own C crypto, no mbedTLS) is compiled into the payload and registers
   the real callback table; the wiphy announces TKIP, CCMP, BIP-CMAC and the 4-way handshake
   offload; a connect takes the PSK from `NL80211_ATTR_PMK` or a passphrase from `cfg psk` in
   `/proc/s31radio` (the `s31psk` prompt), never logged; see `stage5-prep-wpa2.md`.** Tested
   without a network: 44 of 44 self-test checks on the board (`echo "wpa selftest" >
   /proc/s31radio`: the IEEE 802.11i and RFC 6070 PBKDF2 vectors, PRF, MIC, AES key wrap, and a
   complete made-up handshake with group rekey through the supplicant's state machine against
   host-computed frames), 34 connects with a key to a name that does not exist in one boot
   (reason 201 each, no leak, no WARN), open connect, scan and BLE scan in the same boot.
   Never associated: the library has not yet called `wpa_sta_connect`, no EAPOL frame and no
   key has passed between library and supplicant. Payload text +51 kB, xipImage +57 kB (74.6 %
   of the slot). The procedure for the first real join, open and WPA2-PSK, is in that file.
   **First real join passed (2026-12-12):** WPA2-PSK/CCMP, handshake, DHCP and ping, see the
   result section at the end of `stage5-prep-wpa2.md`.
   First soak (16 minutes of traffic with BLE scans, no drop, no leak, but about 2 Mbit/s
   and the radio heap running out): `soak-wifi-2026-12-12.md`.
   **Throughput (2026-12-12, kernel `#47`): TCP 8.8 Mbit/s down and 4.7 up, 11.0 and 6.8
   with the transmit power limited to 5 dBm, from 1.7 and 1.3.** The board was CPU-bound;
   see "Working with the data path" below and
   `docs/debugging/2026-12-12_wifi-throughput.md`.
   **Soak with Bluetooth scans (2026-12-13, kernel `#56`):** the Bluetooth controller stall
   of the day before came back on `#47`, 5 minutes in, and is root-caused and fixed (a
   library function with a 5 to 15 us deadline ran from flash; it is in internal SRAM now,
   and a missed target is written again:
   `docs/debugging/2026-12-13_bt-controller-stall.md`). A disconnect at the access point's
   hourly group rekey under upload was found and fixed as well
   (`docs/debugging/2026-12-13_wifi-group-rekey-disconnect.md`). 4 h 54 min of traffic with
   scans on the fixed builds: 3,947 controller wakes without a missed target, no failed
   transfer or scan, memory flat. Open: pauses of about 10 s with nothing lost, four in
   6 h; 87 C after two minutes of uploads only. Record: `soak-wifi-bt-2026-12-13.md`.
6. Bluetooth controller with HCI. Study: `bt-port-study.md` (libraries, what they need,
   HCI interface and its mapping to `hci_dev`, coexistence with Wi-Fi, plan 6a to 6f).
   **6a done 2026-12-12: ESP-IDF's BLE controller is linked into the payload next to Wi-Fi,
   `esp_bt_controller_init` and `_enable` return 0 from a kernel thread, HCI Reset, Read Local
   Version and Read BD_ADDR answer in 1.5 to 5 ms, a passive scan reports about 1400
   advertising packets from 66 to 69 advertisers in 10 s, and `iw dev wlan0 scan` still works
   in the same boot, in either order; see `stage6a-bt-controller-in-kernel.md`.** Not done: an
   `hci_dev` (needs `CONFIG_BT`), disable and deinit (the driver refuses `bt disable`),
   anything that transmits. One library self-check is replaced
   (`docs/debugging/2026-12-12_bt-broker-selfcheck-internal-ram.md`); whether the controller's
   static data must live in internal SRAM is open.
   **6b done 2026-12-12: the controller is `hci0` on the kernel's Bluetooth core (LE only,
   +356 KB of xipImage). Up, down, version and address through the stack, passive LE scans
   through a raw HCI socket (110 to 125 reports per second, 58 to 66 advertisers in 10 s, RSSI
   -95 to -44 dBm) and through the kernel's own passive scan, 20 up/down cycles and 20 scans
   without a leak, Wi-Fi scan in the same boot in both orders, and a BLE scan overlapping
   Wi-Fi scans (both complete, each slower); see `stage6b-hci-dev.md`.** Not done: BlueZ in
   the image (our own tool `s31bt` instead), a close that disables the controller (it is
   enabled from boot and stays so), anything that transmits. Open: reception drops when the
   other CPU works on memory
   (`docs/debugging/2026-12-12_ble-scan-rate-drops-with-load-on-other-cpu.md`).

Details, risks and size estimates per stage are in section 5 of the study.

## Stage 0 result (2026-12-11)

ESP-IDF master `2ef4b3a9` installed separately from the older trees (`install.sh esp32s31`),
`examples/wifi/scan` built with `idf.py --preview set-target esp32s31` and
`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`, flashed over the Linux image, then Linux restored.

- 12 access points found, RSSI from -31 to -83 dBm. The on-board antenna path works.
- `pp rom version: 395df10`, `net80211 rom version: 395df10`, `wifi firmware version: 7775782`,
  `phy_version 102,c74ba24,Sep 24 2026`, `mac_version: HAL_MAC_ESP32AX_764`.
- Chip revision v0.0. PHY init to station mode took about 90 ms (log timestamps 415 to 505).
- IDF heap at start: 372 KiB + 16 KiB of internal RAM, 31 KiB RTC RAM.
- Log (network names and addresses redacted): `docs/logs/2026-12-11_idf-wifi-scan-stage0.txt`.

### Reference capture (`tools/idf-radio-ref`)

An ESP-IDF app that dumps HP_SYS_CLKRST, HP_ALIVE_SYS, LP_AON_CLKRST, PMU, MODEM_SYSCON,
MODEM_LPCON and the core 0 interrupt matrix at boot, after `esp_wifi_init()`, after
`esp_wifi_start()` and after a scan. Output: `ref/idf-2ef4b3a9-wifi-regs.txt`.

- In those blocks Wi-Fi bring-up changes only five registers: `modem_lpcon+0x20`
  (0 to `0x66660000`), `modem_syscon+0x0c` (0 to `0x64646400`), `modem_syscon+0x14`
  (0 to `0x0038e7ff`), `modem_syscon+0x18` (0 to `0x10003800`), `pmu+0x208`
  (`0xc0000000` to `0x80000000`). PHY registers themselves were not dumped.
- Wi-Fi allocates interrupt sources 120 and 122 only (both mapped to CPU line 17).
- `esp_wifi_init()` 56 ms, `esp_wifi_start()` 193 ms. Internal heap used: about 49 KB at
  init, 52 KB after start, 55 KB peak during a scan.

The same blocks read under our Linux (`/proc/s31regs` on the debug kernel,
`ref/linux-0f36d6c5-boot-regs.txt`) differ from ESP-IDF's boot state in 89 registers outside the interrupt matrix
(`ref/diff-linux-vs-idf-boot.txt`): most of the PMU block (ESP-IDF runs its PMU init, our SPL
does not), the modem low-power clock control, and several HP clock gates. **Stage 1 has to
reproduce ESP-IDF's PMU and modem clock setup before the PHY can be expected to work.** Which
of the differences matter is not determined.

Still to record for stage 0: PHY/analog (regi2c) state if a later stage needs it.

## Working with the data path (throughput work, 2026-12-12)

Record: `docs/debugging/2026-12-12_wifi-throughput.md`.

- Receive: the library's callback copies a frame into an skb and queues it; a threaded
  NAPI instance (`napi/wlan0-0`) passes the frames to the stack with GRO. Transmit:
  `s31r/data` hands up to eight queued frames to the library and frees them together.
  Both threads run on the CPU that is not the radio CPU.
- The sections the Wi-Fi libraries mark for RAM (`.wifi0iram`, `.wifirxiram`,
  `.wifiextrairam`, `.wifislpiram`, `.wifislprxiram`, `.wifiorslpiram`, `.coexiram`) are
  one section of the payload, `.s31iram`, linked at `0x2f040000` in internal SRAM
  (`S31_IRAM_BASE`, 64 KiB, 62008 bytes used) and copied there by the driver at boot
  (`iram: ... bytes of radio code in internal SRAM` in `dmesg`). The DMA pool in
  `esp32s31.dtsi` shrank to 64 KiB for it: **kernel and device tree must be flashed
  together**, the radio refuses to start on a device tree that still hands the range out.
  If a library update makes the section larger than the window the kernel link fails with
  a message.
- `iw dev wlan0 link` and `station dump`: signal and counts. No bitrate.
- `iw dev wlan0 set txpower limit <mBm>` (200 to 2000), `set txpower auto` (20 dBm). Close
  to the access point 500 gave 40 to 45 % more upload than the default.
- `/proc/s31radio`: `wifi txstat on`, `wifi txstat get`, `wifi txstat off` (the library's
  transmit statistics for best effort traffic: retries, block ACKs, time in the hardware;
  `get` needs `on` first), `wifi dump N` (the library prints its own counters: 1 buffers, 2
  rx/tx, 4 hardware, 8 diagnostics, 16 power save), `cfg rxcpu N`, `cfg datacpu N`,
  `cfg txbatch N` (1 to 32), `cfg tsqshift N` (0 leaves TCP's default). `wifi stat` prints
  the waits for a transmit buffer, the frames sent in batches and the time spent in the
  radio interrupt handlers.
- Measuring: `scripts/soak-server.py <addr> <port>` and `scripts/udp-peer.py rx <addr>
  <port>` on the host; on the board `s31udp tx <addr> <port> <seconds> [size]`, `s31udp rx
  <port> <seconds>` with `udp-peer.py tx <board> <port> <seconds> [size] [Mbit/s]`, and
  `s31cpu <command>` for the CPU share of every thread. They are not in the root
  filesystem; build them static and copy them to `/tmp` (build lines in the sources).
- Soaking: `tools/soak/soak-cycle.sh` and `soak-harsh.sh` run on the board (copy to `/tmp`)
  and print one line of counters per cycle on the USB console. On the host,
  `scripts/serial-log.py` keeps the console log (the only process on the port),
  `scripts/hang-capture.sh` watches ping and console and, on a hang, captures both harts and
  the modem registers over JTAG (`scripts/jtag-capture.sh`, named by `scripts/symstack.py`)
  before anybody resets the board. A board that spins may come back by itself: wait three
  minutes. Throughput between two sessions of the same build differs by up to 25 %; compare
  builds back to back only.
- An EAPOL-Key frame that finds no free transmit buffer (an upload keeps them full) is held
  and sent by the data thread before the next data frame (`glue/supp/s31_supp.c`); `dmesg`
  says `held EAPOL-Key frame sent after N us`.
- Profiling: kernel branch `esp32s31-zero/debug-radio-prof` adds `/proc/s31prof` (`echo
  700 > /proc/s31prof`, run the load, `echo 0`, `cat /proc/s31prof`), and
  `tools/bench/s31prof-report.py <samples> <System.map>` makes the table.

## Transmit power and the thermal guard (2026-12-13)

Record: `docs/thermal/2026-12-13_heat-under-wifi-traffic.md`.

- The default limit is 20 dBm (the library's). `iw dev wlan0 set txpower limit <mBm>` sets
  it; the library knows the steps 2, 5, 7, 8.5, 11, 13, 14, 15, 16.5, 18 and 20 dBm and
  rounds down (1000 gives 8.5 dBm, shown as 8). Not kept over a reboot.
- Since kernel `#59` the driver is a thermal cooling device, `s31-wifi-txpower`
  (`/sys/class/thermal/cooling_device0`): states 0 to 4 cap the limit at 20 (no cap), 15,
  8.5, 5 and 2 dBm. The passive trip of the chip's thermal zone (80 C on the ESP32-S31-Zero)
  drives it; a limit set with `iw` stays in force below the cap. While the guard works,
  `iw dev wlan0 info` shows the capped value and changes every few seconds.
  `echo "wifi stat" > /proc/s31radio` prints the state and the number of changes.
- At the critical trip (105 C) `wlan0` is closed and stays closed until the next boot
  (opening it returns "Resource busy"), then the system powers off.
- One metre from the access point a TCP upload carries 7 to 10.6 Mbit/s at 5 dBm every
  time and anything from 1.9 to 8.6 at 20 dBm, and heats the chip past 90 C at 20 dBm
  without the guard. The variable between boots is the crystal duty setting the PHY library
  calibrates at every PHY start (analog block 97, register 10; 2026-12-14,
  `docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md`). Compare transmit
  settings by alternating them in one boot, never across boots.
- Since kernel `#18` of the 32 MB output the driver caps the limit at 5 dBm while the access
  point is received at -30 dBm or more and lifts the cap at -40 dBm (three readings two
  seconds apart). `echo "cfg near 0|1" > /proc/s31radio` switches it; `wifi stat` prints its
  state. The lowest of this cap, the thermal cap and the `iw` setting is in force.
- `echo "cfg xtalduty N" > /proc/s31radio` (1 to 63, `wlan0` up) writes the crystal duty
  register in place of the calibrated value and keeps it across channel changes; 0 goes
  back to the calibration. `wifi stat` prints what the PHY calibrated at this boot. On this
  board on channel 6, 45 is good and 50 and 52 to 56 are bad at 20 dBm. Not set by default.
- Probes: `wifi txstat diag` (after `wifi txstat on`: where transmit exchanges failed, the
  rate the rate control stood at per frame, receive counters; it clears the library's
  hardware counters), `caldata`, `anareg`, `anaw <block> <host> <register> <value>`.
  `tools/soak/txpower-probe.py` on the board runs upload steps at given limits against
  `scripts/soak-server.py` and prints them with signal, temperature and cooling state.
  A payload built with `CAL_INJECT=<file>` starts the PHY with stored calibration data.
- `tools/soak/signal-baseline.sh <host:port>` prints signal, scan, transmit statistics and
  Bluetooth reception in one block, for comparing antenna situations.
- `echo "wpa selftest" > /proc/s31radio` is refused with "Resource busy" while joined; run
  it right after `iw dev wlan0 disconnect`.

## Working with power save (power stage 2, 2026-12-12)

Result and numbers: `docs/power/2026-12-12_idle-stage1-2-result.md`.

- `iw dev wlan0 set power_save on|off`, `iw dev wlan0 get power_save`. On is ESP-IDF's
  `WIFI_PS_MIN_MODEM` (the station sleeps between DTIM beacons), off is `WIFI_PS_NONE`. The
  default is off (`CONFIG_CFG80211_DEFAULT_PS=n`); the state survives a reconnect and a
  down/up of `wlan0`, not a reboot. With it on, traffic that arrives unasked waits for a
  beacon (ping from outside: 220 to 270 ms on average), and BLE scans see two to three
  times as many packets.
- `echo "wifi stat" > /proc/s31radio` prints a `stat: power save` line: the mode the library
  reports and how often it called its PHY enable and disable hooks (about 8 per second
  with modem sleep on).
- The Bluetooth controller is built with sleep (`CONFIG_BT_CTRL_SLEEP_ENABLE` and the main
  crystal as low-power clock, in `tools/idf-bt-hci-ref/sdkconfig.defaults`): it releases the
  PHY between its events. The boot log says `Bluetooth modem sleep is enabled`. A payload
  build needs the reference app rebuilt from that file.
- Peripheral registers cannot be read with `devmem` (user space reads 0). Use
  `echo "r <hex address> [count]" > /proc/s31radio` and `dmesg`.

## Working with the stage 5 preparation code (WPA2-PSK)

- A key for `iw dev wlan0 connect`: `s31psk` asks for the passphrase without echo and hands it
  to the driver (`cfg psk <passphrase or 64 hex digits>` in `/proc/s31radio`); it is used by
  the next accepted connect and then forgotten (`s31psk -c`, or `wlan0` down, forgets it too).
  Without a key the connect is for an open network, as in stage 4. Never put a real passphrase
  on a command line or through `console-run.py` as a command; use its `secret:` step.
- A connect request with `NL80211_ATTR_PMK` (what `wpa_supplicant -D nl80211` sends to a driver
  with the 4-way handshake offload) is accepted; `s31nlconn wlan0 <name> -` sends one with the
  PSK read from standard input (`tools/wifi/s31nlconn.c`).
- The join lock is unchanged: while locked only names starting with `s31-no-such` are accepted
  and the payload refuses the step to authentication.
- `echo "wpa selftest" > /proc/s31radio`: the supplicant self-test; result line
  `wpa: selftest: 44 checks, 0 failed`, details with `dmesg | grep selftest`. Refused (-EBUSY)
  while a scan or a connect runs. `s31wpatest [n]`: connects with a key that never join.
- `wifi stat` prints two more lines: `stat: security` (key set or not, connects with a key)
  and `stat: supplicant` (hook calls, EAPOL frames, keys installed, handshakes).
- Payload: the supplicant sources are in `supp-sources.txt`, their configuration in
  `glue/supp-config/sdkconfig.h` and `SUPP_FLAGS` in `build.sh`, the glue in
  `glue/supp/s31_supp.c`. The supplicant's debug output must stay compiled out (it dumps
  keys). `gen-supp-vectors.py` regenerates the self-test vectors.

## Working with the stage 6b code (Bluetooth HCI device)

- Kernel: `drivers/platform/espressif/esp32s31-radio-hci.c`; `CONFIG_BT` and friends are in
  `tools/radio-payload/kernel.config`. hci0 is registered at boot, which makes the Bluetooth
  core power it on once: the controller is initialised and enabled about 3.5 s after power-up
  and stays enabled. Closing hci0 sends an HCI Reset (standby, no scan).
  `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y` registers it on `echo bt register > /proc/s31radio`
  instead; that is the only way to have Wi-Fi initialised before Bluetooth.
- Rootfs: `s31bt` (source `tools/bt/s31bt.c`, compiled by `board/radio/post-build.sh`):
  `s31bt up`, `down`, `info`, `cmd OGF OCF [bytes]`, `lescan [seconds] [active] [dup]`,
  `mgmt info`, `mgmt power on|off`, `mgmt watch seconds`. Scans are passive unless `active` is
  given; `active` transmits scan requests and needs the owner's approval. It prints counts
  and RSSI, never addresses or names. `s31btstress [cycles] [scans] [seconds]` is the cycle
  and leak test.
- `s31bt scancycle COUNT [ON_MS [OFF_MS]]` switches passive scanning on and off COUNT
  times. Each start wakes the controller from sleep, so `s31bt scancycle 300 30 30` is 300
  wakes in 30 s: the reproducer for the stall of 2026-12-13.
- `echo bt stat > /proc/s31radio` prints `bt: lp timer: wake waits N, targets missed N,
  rescued N in N tries, not rescued N, rescue on`. "Missed" must stay 0 while the library's
  wake function is in internal SRAM (`tools/radio-payload/iram-symbols.txt`; the payload
  build fails if it is not). `echo "bt lp 0" > /proc/s31radio` switches the rescue off
  (a missed target then stalls the radio CPU for 168 s), `bt lp 1` on again. A payload built
  with `BT_LP_DEBUG=1` adds timing histograms and a probe of the timer (`bt lp 2`, `bt lp 3`);
  not for an image that is kept.
- `echo bt stat > /proc/s31radio` also prints the hci0 counters (`hci: stat:` lines: opens,
  closes, command credit, held and dropped commands, receive FIFO, time spent in the receive
  call). The other raw `bt` commands are refused while hci0 is up.
- Comparing scan rates: alternate the variants in one script and keep the shell idle; any
  memory-heavy work on CPU 0 lowers the count. MemFree lags several seconds behind after a
  burst of socket use.

## Working with the stage 6a code (Bluetooth)

- `/proc/s31radio`: `bt init`, `bt enable`, `bt test` (HCI Reset, Read Local Version, Read
  BD_ADDR), `bt all` (the three), `bt scan [seconds]` (passive LE scan, receive only: sets the
  event masks, scans, prints report and advertiser counts and the RSSI range),
  `bt hci <hex bytes>` (one command as an H4 packet, for example `bt hci 01 03 0c 00`),
  `bt stat`. They work with `wlan0` up or down. Events are printed with addresses blanked.
- There is no way back from enabled: `bt disable` is refused (it needs task deletion in the
  kernel OS layer). Reboot to get an idle radio.
- A first run of changed payload code should be made with the console on (no `dmesg -n 1`):
  an assertion inside the payload stops the command thread and the shell with it, and with a
  quiet console that looks like a dead board. `esptool --after watchdog-reset read-mac`
  resets it.
- Payload: `tools/radio-payload/build.sh` now also needs the controller-only reference build
  `src/idf-apps/bt-hci-ref/build` (from `tools/idf-bt-hci-ref`) and links `libble_app.a`,
  `libbtdm_common.a` and `libbtbb.a` from `src/ref/libs`. `BT=0 build.sh` builds the Wi-Fi-only
  payload of the earlier stages. Sources compiled from ESP-IDF: `bt-sources.txt`; glue:
  `glue/bt/`.
- ESP-IDF reference apps: `tools/idf-ble-ref` (NimBLE observer, register capture, stage 0),
  `tools/idf-bt-hci-ref` (controller only, raw HCI; built, not yet run on the board). They
  overwrite the SPL at `0x2000`; write `spl_app.bin` back afterwards.

## Working with the stage 4 preparation code

- `iw dev wlan0 connect <name>` (open; with a key since stage 5, see above),
  `iw dev wlan0 disconnect`. The answer
  comes as an event: keep `iw event -t` running, or use `iw dev wlan0 connect -w`.
- While joining is locked, only names starting with `s31-no-such` are passed to the library
  and the payload refuses to authenticate. `echo "cfg join 1" > /proc/s31radio` unlocks.
- A scan request while a connect runs gets -EBUSY.
- `/proc/s31radio`: `cfg txforce 0|1` (carrier on, frames go to the library unassociated),
  `cfg rxinject N` (synthetic ARP requests into the receive path; give `wlan0` 192.0.2.2/24
  first to see the stack answer), `wifi stat` prints connection, event, tx and rx counters.
- `s31conn [connects] [cycles]` in the rootfs: the connect stress test (never joins).
- `iw dev wlan0 scan` can wait for ever if the scan is aborted within milliseconds (an `iw`
  limitation, `docs/debugging/2026-12-12_iw-scan-hangs-on-immediate-abort.md`); scripts
  should prefer `scan trigger` plus `scan dump`.

## Working with the stage 3 code

- Kernel: `drivers/platform/espressif/esp32s31-radio-cfg80211.c` (wiphy, `wlan0`, scan through
  a command thread on the radio CPU). `CONFIG_CFG80211` and friends are in
  `tools/radio-payload/kernel.config`.
- Rootfs: `iw` and the helpers in `board/radio/rootfs_overlay/usr/bin` (`s31scan`: scan
  summary without network names; `s31p`: paced print with addresses blanked; `s31stress`:
  scan and down/up loop with memory snapshots).
- `ip link set wlan0 up`, `iw dev wlan0 scan [passive] [freq ...] [flush]`,
  `ip link set wlan0 down`. `/proc/s31radio` still works; while `wlan0` is up it only takes
  `wifi scan`, `wifi stat`, `cfg synth 0|1`, `cfg verbose 0|1`.
- A write to `/proc/s31radio` pins the writing shell to CPU 0 for good; keep that in mind
  when a test depends on where the shell runs.

## Working with the stage 2 code

- Kernel: branch `esp32s31-zero/radio-wip` of `src/linux`, local only. OS services for the
  payload in `drivers/platform/espressif/esp32s31-radio-osal.c`, commands in
  `esp32s31-radio.c`: `echo wifi all > /proc/s31radio` (or `wifi init`, `wifi start`,
  `wifi scan [xN]`, `wifi stop`, `wifi stat`, `phyen`). Results go to the kernel log; run
  `dmesg -n 1` first so the USB console does not slow the radio threads down.
- Payload: `tools/radio-payload/build.sh` links the Wi-Fi libraries, ESP-IDF sources listed in
  `idf-sources.txt` (compiled from `~/esp/s31-master`, needs the `tools/idf-radio-ref` build
  for its `compile_commands.json`) and `glue/`. `imports.txt` is the list of kernel functions
  the payload may use.
- Image: a second Buildroot output, `BR_OUT=out-radio` with
  `configs/radio-xip-usb-console.fragment` (standard layout, 7 MiB kernel slot, busybox
  rootfs). `BR_OUT=out-radio tools/radio-payload/sync-kernel.sh`, then
  `tools/radio-payload/flash-radio.sh <port>`.
- `scripts/console-run.py` runs a list of shell commands on the board and logs the console.

## Working with the stage 1 code

- Kernel: branch `esp32s31-zero/radio-wip` of the linux fork clone (`src/linux`), local only.
  Driver in `drivers/platform/espressif/`, test interface `/proc/s31radio`
  (`echo clk`, then `echo phy`; running `phy` without `clk` hangs the calling CPU in ROM).
- `tools/radio-payload/build.sh` links `libphy.a` and the ROM symbols into the object the
  kernel consumes (output in `src/radio-payload/`, gitignored); `sync-kernel.sh` copies the
  branch into the Buildroot kernel build directory.
- `tools/idf-phy-ref`: ESP-IDF app that runs only the PHY init and prints its arguments,
  result and timing.
