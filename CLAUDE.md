# CLAUDE.md

Goal: Linux on an ESP32-S31 board (a Waveshare ESP32-S31-Zero), starting from Espressif's
preview (https://developer.espressif.com/blog/2026/12/linux-on-esp32-s31/) and extending it.

**This repo is public.** Keep host names, LAN addresses, serial numbers, MACs and credentials
out of committed files. Host-specific facts go in `CLAUDE.local.md` (gitignored).

## Read first

- `docs/upstream-notes.md`: everything the article states (repos, branches, build commands,
  flash layout, expected boot log, limitations) and what it leaves out.
- `CLAUDE.local.md`: which serial ports the boards are on, disk constraints, local tooling.

## Current state (2026-12-14)

- **Board: Waveshare ESP32-S31-Zero N32R32** (32 MB flash, 32 MB PSRAM), not Espressif's
  Function-CoreBoard-1. See `docs/hardware/README.md`. No Ethernet, no UART bridge; the only
  connection is USB Serial/JTAG. Port and reset notes are in `CLAUDE.local.md`.
- **Linux boots on it with a shell over USB** (`ttyGS1`). Init starts 2.4 s into the kernel
  log. 2 CPUs.
- **Memory: all 32 MB of PSRAM** (2026-12-12): the SPL already mapped it; the memory node of
  `esp32s31-zero.dts` now says 32 MB (`Memory: 30060K/32768K`, 26 MB free at the prompt).
  That tree hangs an R16 board. Flash: still only the first 16 MB are mapped.
  Record: `docs/boot/2026-12-12_psram-32mb-and-nonxip-result.md`.
- **The radio image exists in two variants** that differ only in the kernel slot
  (`0x500000`): XIP (`src/out-radio`, `xipImage`, **what the board runs**, build `#59`) and
  non-XIP (`src/out-radio-nonxip`, `fit_kernel.itb`: U-Boot copies the kernel to PSRAM, no
  boot loader change). The non-XIP radio kernel hung under fork/exec until 2026-12-14; that
  is root-caused and fixed and **the board now runs the non-XIP kernel** (see "Non-XIP radio
  kernel in use" below; the statement of 2026-12-12 that the hang was tied to the radio's
  identity windows is withdrawn). On the 16 MB layout switch with
  `BR_OUT=out-radio tools/radio-payload/flash-radio.sh <port> kernel-only` (or
  `BR_OUT=out-radio-nonxip`). Build of the second output: see the result record.
  `src/known-good-59/` holds the images on the board (the thermal guard of 2026-12-13),
  `src/known-good-56/` the ones after the soak fixes of the same day, without the guard,
  `src/known-good-47/` the ones after the throughput work (they have the Bluetooth stall),
  `src/known-good-36/` the ones before it, `src/known-good-30/` the ones before the power
  work, `src/known-good-28/` the 16 MB tree; each has a `RESTORE.txt`.
- **Wi-Fi throughput** (2026-12-12, kernel build `#47`, `radio-wip` at `0da6e0239`): TCP
  8.8 Mbit/s down and 4.7 up where it was 1.7 and 1.3; 11.0 and 6.8 with
  `iw dev wlan0 set txpower limit 500`. The board was CPU-bound (every frame alone through
  code several times the 32 KB instruction cache, fetched from flash), not link-bound.
  Changes: NAPI with GRO, transmit calls off the radio CPU and in batches, the library's
  RAM-resident code (`.s31iram`, 62 KB) in internal SRAM at `0x2f040000`, a wait for
  transmit buffers. Close to the access point (-15 dBm) the default 20 dBm costs retries;
  cause not determined, default unchanged. Record:
  `docs/debugging/2026-12-12_wifi-throughput.md`.
  - **The kernel and the device tree now belong together**: the DMA pool in SRAM is 64 KiB
    (was 128), the other half holds the radio code. With an older device tree the radio
    refuses to start. Flash with `flash-radio.sh <port>` (all three slots), not
    `kernel-only`, when crossing that change in either direction.
  - `iw dev wlan0 link` works (signal, counts, no bitrate: the library has no call for it).
    `echo "wifi txstat on|get" > /proc/s31radio` prints the library's transmit statistics
    (retries, time in the hardware), `wifi dump 1` its buffer statistics. `cfg rxcpu N`,
    `cfg datacpu N`, `cfg txbatch N`, `cfg tsqshift N` are switches for measurements.
  - Tools: `tools/wifi/s31udp.c` with `scripts/udp-peer.py` (UDP flood both ways),
    `tools/bench/s31cpu.c` (CPU per thread around a command), and the profiler of kernel
    branch `esp32s31-zero/debug-radio-prof` with `tools/bench/s31prof-report.py`.
  - The Bluetooth controller stall seen once in the final soak is explained and fixed
    (2026-12-13, below; "reset needed" was wrong, it recovers after 168 s). **Not
    explained:** the first boot of an intermediate kernel (`#38`) hung once (in the record
    under "What failed").
- **Wi-Fi at boot** (2026-12-12): the owner stored a network (`out/wifi/wifi.conf`,
  gitignored, never print it); the root filesystem carries it and `s31wifi` joins it about
  11 s after boot, runs DHCP, writes `/run/s31wifi.status` and rejoins after a disconnect.
  Joining anything else still needs the owner's approval.
- **Power, idle v1** (2026-12-12, `docs/power/2026-12-12_idle-stage1-2-result.md`; plan:
  `docs/power/idle-and-light-sleep-plan.md`). No current meter: judged by counters and the
  die temperature. In kernel `#36`:
  - Tickless idle (`CONFIG_NO_HZ_IDLE`, `CONFIG_HIGH_RES_TIMERS`, both in
    `tools/radio-payload/kernel.config`; no clockevent change was needed): timer interrupts
    500/s to about 30/s. The radio threads wait in `TASK_IDLE`: load average 0.1 instead of 3.0.
    **It costs about 15 % of the Wi-Fi download rate** (1.7 to 1.8 Mbit/s instead of 2.1) and
    shows no temperature change; kept because deeper idle states need it. Three config lines
    go back (`docs/debugging/2026-12-12_nohz-idle-costs-download-throughput.md`).
  - Wi-Fi modem sleep: `iw dev wlan0 set power_save on|off`, **default off**. On: die
    temperature 8 C lower at idle (49 to 41 C; about half of that needs the Bluetooth
    controller sleep below; with `wlan0` down it reads 35 C), ping from outside 220 to 270 ms on average instead of 15, throughput
    up to 10 % lower, BLE scans see two to three times as many packets.
  - Bluetooth controller sleep is on (`tools/idf-bt-hci-ref/sdkconfig.defaults`; the
    reference app must be rebuilt before a payload build): the controller releases the PHY
    between events. Scanning only was tested.
  - `devmem` reads 0 for every peripheral register; use
    `echo "r <hex address> [count]" > /proc/s31radio`. `hci0` is down after a boot until
    `s31bt up`.
- **JTAG works** through the same USB cable while Linux runs (OpenOCD
  `board/esp32s31-builtin.cfg`, select the board with `adapter serial`; command line in the
  debugging record above). `scripts/boot-time.py` times reset to prompt (5.5 s).
- **Device tree for this board** (2026-12-12): `esp32s31-zero.dts` on the kernel branch, used
  by the radio image. BOOT button as gpio-keys (GPIO61), I2C0 on GPIO52/53, UART0 on
  GPIO58/59, no Ethernet, SD described but off. Pin map with sources:
  `docs/hardware/README.md`. The hello-python and non-XIP images still use the CoreBoard-1
  tree.
- **Temperature sensor** (2026-12-12): hwmon driver `esp32s31-tsens` on the kernel branch,
  `/sys/class/hwmon/hwmon0/temp1_input` (millidegrees, eFuse correction applied) and `raw`
  (code, range DAC, offset, correction). About 48 C idle, 55 C after a minute of two busy
  loops. Record: `docs/peripherals/2026-12-12_tsens-and-zero-dt.md`.
- **Our changes live in forks**, branches `esp32s31-zero/*`:
  - `Nero7991/linux` `esp32s31-zero/v6.18`: USB Serial/JTAG console. Branch
    `esp32s31-zero/debug-bootprobe` adds a boot-time register and bandwidth probe.
  - `Nero7991/u-boot` `esp32s31-zero/v2024.07`: `console=ttyGS1`, and the SPL flash QE fix
    (without it this board's flash stays in DIO and everything runs about 4x slow).
  - Local clones: `src/linux`, `src/u-boot` (shallow, remotes `origin` = fork, `upstream`).
- **Build of what the board runs (2026-12-15): `scripts/fetch.sh`, then
  `scripts/build-radio-32m.sh`.** One Buildroot output, `src/out-radio-32m-pinned`, from
  `configs/radio-32m-nonxip.fragment` alone: SPL for the 32 MB flash, boot FIT with the
  flash-write OpenSBI, device tree, non-XIP kernel FIT with the radio payload, root
  filesystem, and `images/MANIFEST.txt` (file, offset, size, sha256, source commits).
  Every source is a commit on GitHub: kernel `Nero7991/linux` `9da1a3838`
  (`esp32s31-zero/flash-write`), U-Boot `Nero7991/u-boot` `be761e90`
  (`esp32s31-zero/flash-32mb`), OpenSBI `Nero7991/opensbi` `5864772a`
  (`esp32s31-zero/flash-write`), Buildroot `9bdc6fa` and `esp-buildroot-external` `a87fc32`
  (pinned by `scripts/fetch.sh`), esp-linux-bsp `0b3cbe2` (a branch inside the external
  tree; the script pins it with `ESP_LINUX_BSP_VERSION` on the make command line, so do not
  run a bare `make` in that output), ESP-IDF and its four radio library submodules
  (`tools/radio-payload/idf-pins.txt`, checked by `prepare-idf.sh`). The kernel source is
  the pinned commit as Buildroot downloads it, never `src/linux`; `sync-kernel.sh` refuses
  that output. Build times come from `SOURCE_DATE_EPOCH` (default: commit time of this
  repository's HEAD), so the kernel there is `#1 SMP <that time> UTC` by
  `buildroot@buildroot`: identify a kernel by the manifest, not by a build number.
  Flash: `FLASH32=1 BR_OUT=out-radio-32m-pinned tools/radio-payload/flash-radio.sh <port>`
  (device tree, kernel, root filesystem; `--dry-run` lists; `--bootchain` adds SPL and boot
  FIT and is the owner's decision). `scripts/emu-boot.py` boots an output in the emulator.
  Compared with the board's images on 2026-12-15: device tree and OpenSBI identical, SPL
  and boot FIT differ in the build time only, kernel `#44` reproduced except the time of
  its built-in initramfs entries; **the output has not been flashed**. Record, with what is
  not reproducible: `docs/build/2026-12-15_reproducible-radio-image.md`.
  To change the image: push the fork branch, move the hash in the fragment, run the
  script again (it builds what changed).
- Development outputs (not pinned, kernel from the local `src/linux` through
  `tools/radio-payload/sync-kernel.sh`): `out-radio`, `out-radio-nonxip`, `out-radio-32m`
  and the packed `out-radio-32m-nonxip`, from `radio-xip-usb-console.fragment`,
  `radio-nonxip-usb-console.fragment` and `radio-flash32m.fragment`. They still build; their
  fragments pin the base commits of 2026-12-11 (kernel `0f36d6c5`, U-Boot `0144404e`,
  Espressif's OpenSBI) and are history as far as the board's image goes. The outputs
  `out-radio`, `out-nonxip`, `out-radio-nonxip` and `out-radio-32m` were deleted on
  2026-12-17 for disk space; rebuild them from their fragments if needed. For quick
  iteration, edit under `src/<output>/build/<pkg>/` and use `make -C src/buildroot
  O=<output> <pkg>-rebuild`, then copy the change into the fork clone.
- The hello-python image: `BR_FRAGMENT=configs/hello-python-usb-console.fragment
  scripts/build.sh` (same old pins; it and `nonxip-usb-console.fragment` are historical).
- esptool 5.7.0 is in `.venv/`. It can reset the board into download mode while Linux runs,
  and partial writes work (`write-flash 0x2000 spl_app.bin`, `0x500000 xipImage`); offsets are
  in `src/buildroot/output/images/flash_args`.
- `esp-emu` v1.5.0 in `src/esp-emu/` boots the image; `--console usb-jtag` shows the USB side.
  It does not model the flash QE problem or deliver USB input.
- Factory flash backup is in `out/backup/` (verified). Records: `docs/debugging/`.
- **Performance:** plain compute is at full speed; long kernel paths (mmap, page faults, fork,
  exec) are slow because kernel text is fetched from flash through a 32 KB instruction cache.
  A non-XIP kernel (text in PSRAM) is 3x to 5x faster on those. Adopted for the radio image
  on 2026-12-14 (below). Espressif's
  own non-XIP defconfig does not boot from the published kernel (missing flash driver).
  `configs/nonxip-usb-console.fragment` plus `BR_OUT=out-nonxip` builds it; the rootfs
  mapping was hand-patched for the experiment. Benchmarks: `tools/bench/` (in the radio
  image's `/usr/bin`, with `s31memprobe`). The radio kernel in PSRAM hung on 2026-12-12 and
  works since 2026-12-14; its figures are in the entry "Non-XIP radio kernel in use".
- **Wi-Fi/BT:** decided: radio libraries inside the kernel, from ESP-IDF, our own port. Plan
  and status in `docs/radio/README.md`. Stage 0 (Wi-Fi scan under plain ESP-IDF) passed.
  Stage 1a passed: the ESP-IDF PHY library initialises from a Linux kernel thread (branch
  `esp32s31-zero/radio-wip` in `src/linux`, local only; `docs/radio/stage1a-phy-in-kernel.md`).
  Stage 2 passed (2026-12-12): the Wi-Fi libraries initialise, start in station mode and scan
  from kernel threads, access points listed in `dmesg` (`docs/radio/stage2-wifi-init-scan.md`).
  The board currently runs that experimental kernel from a second Buildroot output
  (`src/out-radio`, minimal busybox rootfs, standard flash layout with a 7 MiB kernel slot),
  not the hello-python image. `echo wifi all > /proc/s31radio` runs the scan.
  `src/known-good-26/` holds the images of kernel build #26 (CoreBoard-1 tree) for a restore
  with esptool.
  Stage 3 passed (2026-12-12): the radio is a cfg80211 fullmac station, `wlan0`; `ip link set
  wlan0 up` then `iw dev wlan0 scan` lists networks with their real information elements
  (`docs/radio/stage3-cfg80211-scan.md`).
  Stage 4 is prepared but has never joined a network (2026-12-12): connect and disconnect
  for open networks and the data path are implemented and tested only against a name that
  does not exist (`docs/radio/stage4-prep-connect-path.md`, which also has the pending
  five-minute join test and the stage 5 design note). Joining is locked by default;
  `echo "cfg join 1" > /proc/s31radio` unlocks it. Do not join any network without the
  owner's approval.
  Stage 5 (WPA2-PSK) is prepared the same way (2026-12-12): ESP-IDF's supplicant is compiled
  into the payload with its own C crypto (`tools/radio-payload/supp-sources.txt`), a connect
  takes the PSK from `NL80211_ATTR_PMK` (4-way handshake offload) or a passphrase from the
  `s31psk` prompt (`cfg psk` in `/proc/s31radio`), and `echo "wpa selftest" > /proc/s31radio`
  runs published test vectors and a made-up handshake through the supplicant on the board (44
  of 44 pass). Nothing beyond the search has run against an access point
  (`docs/radio/stage5-prep-wpa2.md`, which has the join procedure for an open and for a
  WPA2-PSK network). A passphrase must never appear in a log, a command line or a file: use
  `s31psk`, and the `secret:` step of `scripts/console-run.py`.
  **First real join passed (2026-12-12, kernel build #26):** WPA2-PSK/CCMP network, 4-way
  handshake, DHCP lease, 5 of 5 pings to the gateway (23 to 35 ms), run by the owner with
  `scripts/join-test.sh <port> <network name>` (`docs/logs/2026-12-12_hw-radio-first-wpa2-join.txt`).
  One join, one access point; open networks, PMF, WPA3 mixed, rekey, throughput and long
  runs are untested.
  **Bluetooth (2026-12-12):** BLE stage 0 passed under ESP-IDF (`docs/radio/stage0-ble.md`,
  app `tools/idf-ble-ref`). Stage 6a passed: ESP-IDF's BLE controller runs inside the kernel
  next to Wi-Fi, raw HCI from `/proc/s31radio` (`echo bt all`, `echo bt scan 10`, receive
  only), and the Wi-Fi scan still works in the same boot
  (`docs/radio/stage6a-bt-controller-in-kernel.md`; study and plan in
  `docs/radio/bt-port-study.md`). `bt disable` is refused (reboot instead).
  The payload build now also needs `src/idf-apps/bt-hci-ref/build` (from
  `tools/idf-bt-hci-ref`).
  Stage 6b passed: the controller is a standard HCI device, `hci0`, on the kernel's Bluetooth
  core (`CONFIG_BT`, LE only), registered at boot (`docs/radio/stage6b-hci-dev.md`). The image
  has no BlueZ; `s31bt` (`tools/bt/s31bt.c`, built into the rootfs by `board/radio/post-build.sh`)
  does `up`, `down`, `info`, `lescan` (passive), `mgmt info/power/watch` and prints no
  addresses; `s31btstress` is the cycle test. Registering hci0 initialises and enables the
  controller at every boot and it stays enabled (close only sends HCI Reset), holding 36 KB of
  the SRAM pool. While hci0 is up the raw `bt` commands of `/proc/s31radio` are refused.
  Passive scanning only so far: no advertising, no connections, no pairing. Nothing in the
  driver blocks a transmit request, so do not run `s31bt lescan ... active` or any
  advertising or connect command without the owner's approval.
  ESP-IDF master with S31 support is installed outside this repo (path in `CLAUDE.local.md`);
  test apps live in `src/idf-apps/`. Reference clones for the study are in `src/ref/`.

  **Soak and two fixes (2026-12-13, kernel build #56, `74443a122` on `radio-wip`):** the
  Bluetooth controller stall under traffic came back on #47 and is root-caused: on a wake
  from sleep the library has 5 to 15 us to program the modem's low-power timer, the code ran
  from flash, and a missed target spins the radio CPU for 168 s (it then recovers by itself;
  no reset is needed). The function is in internal SRAM now (`tools/radio-payload/sections.lds`,
  `iram-symbols.txt`) and a missed target is written again (`glue/bt/s31_bt_lp.c`); `bt stat`
  prints the counters (`docs/debugging/2026-12-13_bt-controller-stall.md`). Second fix: the
  station left the network at the access point's hourly group rekey when an upload had all
  transmit buffers in use (`docs/debugging/2026-12-13_wifi-group-rekey-disconnect.md`).
  Soak: 4 h 54 min of traffic with scans on the fixed builds, 3,947 controller wakes, no
  missed target, no failed transfer (`docs/radio/soak-wifi-bt-2026-12-13.md`).
  `src/known-good-56/` holds the images. Soak and capture tools: `tools/soak/`,
  `scripts/serial-log.py`, `scripts/hang-capture.sh`, `scripts/jtag-capture.sh`.

- **Heat and the thermal guard** (2026-12-13, kernel build `#59`, `radio-wip` at
  `b95c56c26`, local): the bare board idles at 53 C joined (37 C with `wlan0` down, 43 C with
  power save on), two busy CPUs or a download give 66 C, and a continuous upload at the
  default 20 dBm passed 90 C in two minutes, still rising (77 C at 15 dBm, 65 C at 5 dBm).
  The datasheet gives no die limit, only 85 C ambient. The sensor is now a thermal zone
  (`/sys/class/thermal/thermal_zone0`): passive trip 80 C mapped to a cooling device of the
  radio driver that caps the transmit power limit (20, 15, 8.5, 5, 2 dBm), critical trip
  105 C that closes `wlan0` and powers off (the board then stays halted until a reset;
  `flash-radio.sh` brings it back). With the guard the same upload stays at 74 to 83.5 C.
  At one metre from the access point lower power is also faster: 8.0 to 8.8 Mbit/s up at
  5 dBm every time, 1.8 to 8 at 20 dBm, changing between boots and within one for no known
  reason (explained and capped on 2026-12-14, next entry). The sensor driver now moves its range like the
  PHY's ROM code does. `tools/soak/signal-baseline.sh` records what the radio hears, for
  comparing before and after a heat sink. Trips are tested by flashing a device tree with
  lowered values (`dtb-only`), never by heating the chip. Do not load the transmitter at
  20 dBm for minutes on a kernel older than `#59`.
  Record: `docs/thermal/2026-12-13_heat-under-wifi-traffic.md`.

- **Upload at full transmit power, and the cap close to the access point** (2026-12-14,
  kernel build `#18` of `src/out-radio-32m`, `radio-wip` at `4282c65a5`, local; images in
  `src/known-good-32m-2/`, **what the board runs**): the upload rate at 20 dBm differs from
  boot to boot because the PHY library calibrates the crystal duty setting (analog block 97,
  register 10) at every PHY start and the result varies (39 to 55 in 22 boots): 52 to 55
  give 1.9 to 2.9 Mbit/s with the rate control at MCS 0, 48 and 51 give 6.2 to 7.4. Writing
  the register flips it in one boot (52: 2.1, 45: 7.8 to 8.6 Mbit/s). Why the register
  matters to the transmitter is not known; measured on channel 6 only, one board, one access
  point. The driver now caps the limit at 5 dBm while the access point is received at
  -30 dBm or more (off at -40 dBm; `echo "cfg near 0" > /proc/s31radio` disables it): 7.1 to
  10.6 Mbit/s up in every boot. So `iw dev wlan0 info` shows 5 dBm at the bench.
  `cfg xtalduty N` writes the register (0: the calibration; not set by default), `wifi stat`
  prints the calibrated values, `wifi txstat diag`, `caldata`, `anareg`, `anaw` are the
  probes, `tools/soak/txpower-probe.py` the measurement. Away from the access point the
  calibration lottery remains. ESP-IDF was not compared (its bootloader needs the SPL slot).
  Record: `docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md`.

- **SSH (2026-12-12):** the radio image runs dropbear (`s31sshd` from inittab), root login by
  public key only. `board/radio/post-build.sh` bakes in the builder's `~/.ssh/*.pub` (or
  `$S31_SSH_AUTHORIZED_KEYS`) and a host key kept in `out/ssh/` (gitignored). Works once the
  board is on Wi-Fi: since 2026-12-12 it joins the stored network at boot (`s31wifi`, see
  above); `cat /run/s31wifi.status` on the console gives the address.
  `scripts/join-stay.sh` is the manual way for an image without a stored network.

- **Web server and Python (2026-12-13):** the radio image runs busybox `httpd` on port 80
  (`s31web` from inittab, document root `/tmp/www` on the RAM disk, `/cgi-bin/status`).
  CPython 3.12 from the hello-python build runs when copied to `/tmp/py` (startup 1.7 s,
  9.6 MB for its HTTP server) but does not fit the 4 MiB rootfs window; having it in the
  image needs the SPL to map all 32 MB of flash. `docs/userspace/2026-12-13_python-and-httpd.md`.

- **Flash above 16 MB (2026-12-13): prepared, the SPL is not written yet.** Two things in
  the SPL limit the flash window: it maps 256 MMU pages (flash `0x100000..0x10FFFFF`), and
  the cache reads with a 3-byte address, so the top megabyte of the window is an alias of
  flash `0x000000` and more pages alone would not help. Fix: U-Boot branch
  `esp32s31-zero/flash-32mb` (`be761e90`, local, not pushed) switches the cache to `ECh`
  with a 4-byte address through the ROM call ESP-IDF uses and maps the rest at `0x41000000`,
  with a fallback to today's state. Only the SPL slot changes; U-Boot, OpenSBI and the kernel
  code do not. The same register state was set over JTAG on the running board
  (`scripts/jtag-flash-4b.sh`) and verified: whole flash read through the window, a 14.3 MiB
  cramfs with CPython, ssl and sqlite3 mounted from above 16 MB. The emulator models a 16 MB
  flash and cannot test it. Layout for 32 MB: every offset kept, root filesystem slot 16 MiB
  at `0xC00000` (a power of two: physmap rounds down), 4 MiB unassigned at the top;
  `board/radio/layout-32m.cfg`, `configs/radio-flash32m.fragment`, output `src/out-radio-32m`,
  kernel overlay on local branch `esp32s31-zero/flash-32mb` (`b08947b40`).
  Record with the flash and restore procedure and the risks:
  `docs/boot/2026-12-13_flash-32mb.md`. The boot chain as read from the board is in
  `src/known-good-bootchain/` (it equals `src/buildroot/output/images`, not
  `src/out-radio/images`, which differ in the build time only). New SPL image:
  `src/flash32/spl_app.flash32.bin`. Flash `0x1000000..0x1FFFFFF` is erased except four test
  patterns. **Writing the SPL needs the owner's decision.**

- **32 MB flash in use (2026-12-14):** the board carries an SPL that switches the cache to
  4-byte address reads and maps the whole flash (U-Boot branch `esp32s31-zero/flash-32mb`,
  previous SPL saved in `src/known-good-bootchain/` with RESTORE.txt). It runs the 32 MB layout
  image from `src/out-radio-32m` (`configs/radio-flash32m.fragment`): same offsets, rootfs slot
  16 MiB, CPython 3.12 with ssl, sqlite3, zlib and ctypes in the image. Flash it with
  `FLASH32=1 BR_OUT=out-radio-32m tools/radio-payload/flash-radio.sh <port>`. A rootfs over
  4 MiB does not boot on the old SPL. Restore sets: `src/known-good-32m-1/`,
  `src/known-good-59/`. Record: `docs/boot/2026-12-13_flash-32mb.md`.

- **Non-XIP radio kernel in use (2026-12-14):** the kernel slot holds `fit_kernel.itb`,
  kernel build `#35` of `src/out-radio-nonxip`, branch `esp32s31-zero/nonxip-radio` at
  `bf1bb2c92` (local: `flash-32mb` plus one commit); device tree and root filesystem are
  those of the 32 MB layout, unchanged. Restore sets: `src/known-good-32m-nonxip-1/` (this
  state) and `src/known-good-32m-2/` (the XIP kernel `#18`, kernel slot only).
  - **Why it hung: a CPU fault (chip revision v0.0).** An atomic instruction (AMO, or the
    `sc.w` of an LR/SC pair) within 16 bytes of the end of a 4 KiB page is not atomic
    against the other hart when the instruction prefetch behind it needs a page-table walk
    for the next page: the other hart's store to the same word is lost. The non-XIP kernel
    mapped its text with 4 KiB pages, and in the builds that hung the `amoadd.w` of
    `do_raw_spin_lock` sat 6 bytes before a page boundary (function at `0xc003ffc8`), so both
    harts could hold one spinlock. Every 4 KiB build has about 16 atomic instructions in
    such places; which ones depends on the layout, so the windows, the tick mode and every
    debug change of 2026-12-12 only moved code. Test: `/proc/s31amo` of kernel branch
    `esp32s31-zero/debug-nonxip` (`CONFIG_S31_DEBUG_AMO_EDGE`, with
    `CONFIG_S31_DEBUG_LINEAR_4K` to see it fail). Record:
    `docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md`, section of 2026-12-14.
  - **Fix:** the linear mapping, and with it the kernel text, is mapped with 4 MiB megapages
    in the non-XIP kernel (as the XIP kernel's text always was). Consequences:
    `set_memory_*()` on the linear mapping returns `-EOPNOTSUPP`; `STRICT_KERNEL_RWX`,
    `DEBUG_PAGEALLOC`, `KFENCE`, `SECRETMEM`, modules, BPF JIT and kprobes must stay off (they
    need 4 KiB kernel mappings or executable 4 KiB pages). `scripts/atomic-edge-scan.py`
    lists atomic instructions before a page or megapage boundary; `sync-kernel.sh` and
    `pack-nonxip-32m.sh` fail the build if the kernel has one before a megapage boundary.
  - **Build and switch:** `BR_OUT=out-radio-nonxip tools/radio-payload/sync-kernel.sh`, then
    `tools/radio-payload/pack-nonxip-32m.sh` (FIT from that Image and the device tree of
    `src/out-radio-32m`, into `src/out-radio-32m-nonxip/images`), then
    `FLASH32=1 BR_OUT=out-radio-32m-nonxip tools/radio-payload/flash-radio.sh <port> kernel-only`.
    Back to XIP: the same with `BR_OUT=out-radio-32m`. `src/linux` must be on the branch to
    build; `sync-kernel.sh` leaves files in the build directory that the branch no longer
    has (delete them by hand after switching from a debug branch).
  - **Speed against the XIP kernel `#18`, same image, same hour:** 300 x `/bin/true` 5.4 s
    instead of 15.8 s, `fork` 4.15 ms instead of 15.8, `vfork`+`exec` 15.0 ms instead of
    47.9, `mmap`+`munmap` 245 us instead of 1171, `python3 -c pass` 1.10 s instead of 1.75.
    A few samples at one metre: 2 MB download 22 to 30 Mbit/s (XIP 5.4 in the same hour),
    upload 9 to 10.6 Mbit/s at the 5 dBm cap. Not a measurement series; the throughput,
    thermal and power figures elsewhere in this file are from the XIP kernel.
  - **Tested (2026-12-14):** 3 x 300 `/bin/true`, Python, join at boot, 10 scans, passive BLE
    scan, and 30 minutes of exec loop (36,570 processes) plus traffic (1,253 rounds, none
    failed) plus scans, no oops or stall, 49.8 to 70.4 C. `dmesg` carries the known
    `internal SRAM exhausted` notices (570 in that half hour). Not tested: more than 30
    minutes, the periodic tick with the final layout, heat at 20 dBm on this kernel.
  - JTAG on the non-XIP kernel: kernel virtual address minus `0x70000000` is the physical
    address; `riscv set_mem_access progbuf` reads what the CPU sees, the system bus reads the
    PSRAM die behind the cache (stale for hot lines).

- **Writable flash (2026-12-14): `/data` is a JFFS2 filesystem on the top 4 MiB of the
  flash, in use.** The stage 2 boot chain is on the board (`0x100000`,
  `src/flash-write/stage2/u-boot.stage2.itb`, OpenSBI `5864772a`) and stages 2 and 3 passed
  the acceptance: 3.8 MiB usable, mount in 0.04 to 0.08 s, about 0.3 MB of RAM,
  `/usr/bin/s31data` mounts it at boot and counts boots in `/data/boots`. Every erase
  freezes both harts: 13 ms for an erased sector, 19 to 29 ms mean for one with data, 38 ms
  the longest seen; a 64-byte program 0.17 ms. Erasing all 1024 sectors takes 21 to 30 s,
  filling them 56 s under traffic. 1000 rewrites of a 1 KiB file under traffic: 138 ms
  each, 29 % fewer downloads and 20 % fewer BLE reports while it lasts, no lost ping, no
  failed download, no missed wake target. Five resets in a write loop: no damaged file.
  Rest of the flash unchanged (dump comparison). The first mount of an erased region
  formats for 18 s across the Wi-Fi join, and the address then arrives at 20 s instead of
  11. Rules: nothing periodic on `/data`, keep it far from full (a fill to the limit ran at
  19 KiB/s). Not tested: power cuts, uploads or BLE connections during erase bursts.
  RESULT section of `docs/storage/2026-12-14_flash-write-stage2-prep.md`.
  Design: flash commands run in OpenSBI (M-mode, internal SRAM) with the
  other hart parked and stalled, the predictor off and the caches suspended; Linux reaches
  them through vendor SBI functions `0x10..0x1A` and `/proc/s31flash`
  (`drivers/mtd/devices/esp32s31_flash.c`). Storage region: the top 4 MiB, flash
  `0x1C00000..0x1FFFFFF` at `0x41B00000`, 4-byte opcodes only (`0Ch`, `21h`, `12h`).
  - Stage 0 image (restore target): `src/flash-write/stage0/u-boot.stage0.itb` (accepted at `0x100000` (OpenSBI
    `6b3704ab`: JEDEC ID, status registers, a 4-byte-address read; status register 1 reads
    `00`) and kernel `#40` (`src/known-good-32m-nonxip-3/`, branch
    `esp32s31-zero/flash-write` at `c2c6ae7ba`, local, `CONFIG_MTD_ESP32S31_FLASH_WRITE=y`).
    With this OpenSBI `erase`, `program` and `cycle` answer "Not supported".
    Record: `docs/storage/2026-12-14_flash-write-stage0-prep.md` (RESULT section).
  - Stage 1 image (accepted, the restore target below stage 2):
    `src/flash-write/stage1/u-boot.stage1.itb` with `RESTORE.txt`
    (OpenSBI `3cceb28f` on `src/opensbi` branch `esp32s31-zero/flash-write`, local): erase
    and program of one scratch sector, flash `0x1E00000`, nothing else. Reviewed, run in the
    emulator in a test-only build with the range below 16 MB (branches
    `esp32s31-zero/debug-flash-write-emu` in `src/opensbi` and `src/linux`; never flash
    those). Review, risks, acceptance procedure and RESULT:
    `docs/storage/2026-12-14_flash-write-stage1-prep.md`.
  - Reference dump before any erase: `out/backup/s31_pre-stage1_32MB_2026-12-14.bin`;
    after the stage 2 acceptance: `s31_post-stage2_32MB_2026-12-14.bin` (they hold the
    Wi-Fi credentials, never copy them). `tools/storage/wincrc.py` (on the board)
    and `tools/storage/dumpcmp.py` (on a dump) print the same checksums per slot.
  - **Stages 2 and 3 are on the board and accepted (2026-12-14).** At `0x100000`:
    `src/flash-write/stage2/u-boot.stage2.itb` with `RESTORE.txt` (OpenSBI `5864772a`: the
    writable range is the whole storage window, nothing else changed; everything below
    `0x1C00000` is refused in M-mode). Kernel `#44` (`9da1a3838` on
    `esp32s31-zero/flash-write`, local) and a new root filesystem, restore set
    `src/known-good-32m-nonxip-4/`. The window is the MTD device `data` (`mtd1`, 4 KiB erase
    blocks); JFFS2 is in the kernel (no compression); `CONFIG_IO_URING` is off to keep the
    kernel text below 4 MiB (it ends 49 KB below now). `/usr/bin/s31data` (from `inittab`,
    once) mounts `/data` and counts boots in `/data/boots`; it mounts only an erased
    region, a JFFS2, or the stage 1 test leftovers after erasing them, and says what it did
    in `/run/s31data.status`. With the stage 1 chain, writes outside
    the scratch sector fail with an I/O error and `/data` is not mounted (a JFFS2 would be
    mounted read only; that path ran in the emulator only). `s31mtd`
    (`tools/storage/s31mtd.c`) classifies, erases, fills and verifies the device. The
    `erase`, `program` and `cycle` commands of `/proc/s31flash` are refused while the
    device is open or mounted. Emulator test: `tools/storage/emu-stage2.py` (needs the
    test-only OpenSBI of branch `esp32s31-zero/debug-flash-write-emu-stage2`, never flash
    it, and a kernel built with `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y`: the board kernel's
    Bluetooth task spins in the emulator and stalls RCU). Acceptance tools:
    `tools/storage/data-accept.sh`, `radio-load.sh`. Decisions, risks, the acceptance
    procedure and its RESULT: `docs/storage/2026-12-14_flash-write-stage2-prep.md`; raw
    output `docs/logs/2026-12-14_hw-flash-write-stage2-acceptance.txt`.

- **Settings on /data (2026-12-14):** the SSH host key (copied from the image at first
  boot), extra login keys (`s31keys add < key.pub`) and a Wi-Fi network set on the board
  (`s31wifi-set <name>`, asks for the passphrase, stores the derived key) live on `/data`
  and survive a new image; the image's copies are the fallback, and a `/data` network that
  fails six times gives way to the image's. The board now runs the pinned build
  (`src/known-good-32m-pinned-1/`, see `docs/build/2026-12-15_reproducible-radio-image.md`). Record: `docs/storage/2026-12-14_settings-on-data.md`.

- **ISA extensions (2026-12-15): the board runs user space built for
  `rv32imac_zicsr_zifencei_zba_zbb_zbs_zcb`** and a device tree that declares them (kernel
  code stays rv32imac; its Zbb alternatives patch in at boot). Output
  `src/out-radio-32m-isa` from `configs/radio-32m-nonxip.fragment` plus
  `configs/radio-32m-isa.fragment`; restore sets `src/known-good-32m-isa-1/` (this state until 2026-12-16)
  and `src/known-good-32m-pinned-1/`. The chip ran every Zba, Zbb, Zbs, Zcb and Zcmp
  instruction correctly (`tools/isa/s31isatest`); Zcmp is out because this toolchain's
  binutils cannot assemble it. Python imports 10 % faster, CoreMark 4 %, nothing slower;
  the whole kernel built with the extensions made pipe and mmap slower and was rejected.
  Kernel branch `esp32s31-zero/isa-ext` is pushed and pinned in the fragment. Record:
  `docs/perf/2026-12-15_isa-extensions.md`.

- **Radio heap 177.5 KiB (2026-12-16): the board runs the kernel of
  `src/out-radio-32m-sram`** (kernel slot only; device tree and root filesystem of the
  ISA image). The heap is `0x2f050000..0x2f07c600`: above `0x2f070000` the rev 0 ROM keeps
  only download buffers and the CPU 0 boot stack, unused after boot; the CPU 1 boot stack
  (`0x2f07c600..`) and the ROM data (`0x2f07e600..`) stay out. Under traffic with a BLE scan
  the 128 KiB heap refused 1,190 to 5,599 allocations per 3 minutes, the new one none (peak
  about 144 KB). Sending ordinary requests to PSRAM instead costs 15 to 19 % of the
  transfers. `echo mem > /proc/s31radio` prints the heap by kind and the refused call
  sites. Since 2026-12-17 also on the board (boot FIT at `0x100000`, heap 198,144 bytes, PMP works, storage acceptance passed; restore set `src/known-good-32m-sram-2/`): OpenSBI without the FDT PMU
  table, a 16-entry PMU event map and a 24 KiB heap ends at `0x2f02c000` and gives
  `0x2f02c000..0x2f030000` to S-mode (block B, 16 KiB more). Branches
  `esp32s31-zero/sram-heap` of the three forks (pushed 2026-12-16), fragment
  `configs/radio-32m-sram.fragment`, restore set of the kernel-only state `src/known-good-32m-sram-1/`. 3 h soak on 177.5 KiB:
  0 faults, 0 heap refusals. Record with
  the boot FIT procedure: `docs/perf/2026-12-16_sram-for-radio-heap.md`.

- **Power stage 3, idle clock step (2026-12-17): passed on the board, off by default.** A
  cpuidle state of the hart pair switches the shared CPU clock from 320 to 40 MHz when both
  harts are idle (`echo on|off > /proc/s31idle`; counters and clock read-back there).
  Kernel branch `esp32s31-zero/idle-freq` (`e1d59d702`, pushed), kernel slot only; restore
  set `src/known-good-32m-idlefreq-1/`. On: idle die temperature 4.4 to 5.6 C lower (45.4
  instead of 50 to 51 with power save off, 35.7 instead of 39.8 with it on), 95 % of the
  time at the low clock, a switch takes about 10 us; ping, throughput, BLE scan, USB
  console and Bluetooth wake targets unchanged; 30 min regression clean. Current not yet
  measured (QuickVolt on the 5V pad, procedure in
  `docs/power/2026-12-17_stage3-idle-freq-prep.md`). Not tested: BLE connections and
  advertising, the 80 MHz target on the chip.

## Next steps
## Next steps

- Radio: throughput is 9 Mbit/s down and 5 up, limited by CPU again and at full power by
  retries (`docs/debugging/2026-12-12_wifi-throughput.md`, "Open"): measure ESP-IDF's iperf
  on the same spot, test at a few metres and on other channels (the crystal duty calibration,
  `docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md`, "Open"), report it to
  Espressif. Also a soak with a wired
  peer and longer than 3 h (`docs/radio/soak-wifi-bt-2026-12-13.md`, "Not covered"),
  reconnect after loss of the access point, an open network, PMF and WPA3-mixed networks. Joining real networks still needs
  the owner's approval.
  Open items of stages 2 and 3 in `docs/radio/README.md`.
- Bluetooth stage 6c: task deletion in the kernel OS layer so that closing hci0 can really
  disable the controller (`docs/radio/bt-port-study.md`, section 9). Then 6d (static data in
  SRAM) and, with approval, 6e (first transmissions).
- Power: decide whether tickless idle stays (it costs download rate, see above); a cpuidle
  driver so that the tick is only stopped for long idle periods and residency can be
  counted; then plan stage 3 (idle frequency step) and stage 4 (PMU light sleep through
  OpenSBI, a boot chain flash). Modem sleep over hours and with the access point lost; a
  current meter (the plan names two).
- Non-XIP radio kernel (in use since 2026-12-14; pinned and in one Buildroot output since
  2026-12-15): a longer soak than 30 minutes; repeat the throughput, thermal and power
  measurements, which were all made on the XIP kernel; report the atomic instruction fault
  to Espressif (`/proc/s31amo` shows it in a minute).
- Reproducible build: flash the device tree, kernel and root filesystem of
  `src/out-radio-32m-pinned` and run the acceptance of the storage record on it (not done:
  the board still runs the hand-assembled set); whether to write its SPL and boot FIT is
  the owner's decision (they differ from the board's in the build time string only). Open
  in the record: a build in another directory or on another machine, the ESP-IDF tools.
- Atomic instructions before a page boundary in user space (11 in the root filesystem: musl
  `pthread_barrier_wait` and the `pthread_once` path, libcrypto reference counts, libatomic):
  decide whether to pad them at build time. Applies to the XIP kernel as well.

- Thermal: repeat the signal baseline and the state table once a heat sink is fitted; a
  current meter and a thermometer; a transmit power policy by signal strength once the
  measurement at distance exists; a binding document for the `esp,esp32s31-radio` node.
- Zero device tree: a driver for the WS2812 LED (GPIO60), the same tree for the other images.
- Flash and PSRAM: done (the 32 MB SPL is on the board and pinned in
  `configs/radio-32m-nonxip.fragment`).
- Early boot output (SPL, OpenSBI, U-Boot) over USB.
- Writable storage: decide stage 5 (host key, `authorized_keys`, Wi-Fi settings on
  `/data`) and stage 4 (real power cuts with a switchable supply, the reset hook inside an
  erase). Open after the acceptance: why DHCP takes 9 s longer while the first-use format
  runs, the erase time per sector over its life (38 ms seen with about ten cycles per
  sector), uploads and BLE connections during erase bursts, the read-only mount under the
  stage 1 chain on the board, a cold power cycle
  (`docs/storage/2026-12-14_flash-write-stage2-prep.md`, RESULT).
- Offer the QE fix and the ACM console change upstream to Espressif, and report that the
  non-XIP defconfig needs an unpublished kernel driver.

## Open questions

- The atomic instruction fault of the CPU (2026-12-14): what the hardware does inside is
  inferred only; whether later chip revisions have it; distance 18 bytes not measured (16
  fails, 20 passes); user space is exposed on both kernels and nothing was seen there; a
  megapage boundary inside the kernel text would be exposed again once the text grows past
  4 MiB (it ends at `0xc03fddc2`; the build check catches an instruction there).
- After some resets the board stays silent with CPU 0 in the SPL (`pc 0x2f0414ba`) and CPU 1
  in the ROM; a second esptool reset brings it up. Seen with a good kernel in the slot, so
  the "silent first reset after a hang" of 2026-12-12 is the SPL, not the kernel. Cause not
  looked for.
- Pauses of about 10 s in which nothing passes between the workstation and the board and
  nothing is lost, four in 6 h of soak, each during a download; both CPUs idle. The peer was
  a Wi-Fi station of the same access point, so the board is not shown to be the cause
  (`docs/radio/soak-wifi-bt-2026-12-13.md`). Repeat with a wired peer.
- Upload at 20 dBm: the variable between boots is found (the crystal duty calibration,
  2026-12-14), the mechanism is not: why that register changes the transmitter at full power,
  why its calibration differs between boots, whether other channels and plain ESP-IDF show
  it, and whether what is left at the best setting (a retry per frame at 20 dBm, clean below
  11 dBm) is the access point's receiver or the board's amplifier. Needs the board at a few
  metres. The drift within one boot seen on 2026-12-13 (8, 6.8, 5 Mbit/s) was not seen again
  (`docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md`).
- Thermal: no die temperature limit is published, so the trips (80 and 105 C) are choices.
  Not verified: absolute sensor accuracy (no thermometer), the critical trip at its real
  temperature, the guard in warm surroundings or with a weak signal. Readings scatter by up
  to 4 C while the transmitter works at full power.
- Bluetooth code that ESP-IDF keeps in RAM still runs from flash here (52 KB; advertising,
  connections). The stall showed that such code can have microsecond deadlines; check before
  stage 6e.

- Bluetooth controller task stuck in a wait on a baseband register (`0x2010d01c`) during a
  BLE scan under Wi-Fi traffic, once (`docs/debugging/2026-12-12_wifi-throughput.md`, "What
  failed"). Trigger not known; an exhausted radio heap at that moment is a suspect only.
- BLE reception drops by 8 to 37 % when the other CPU does memory-heavy work (a scan through
  hci0 reports 110 to 125 packets per second, the raw scan with an idle shell 132 to 154).
  Mechanism not determined; it matters for connections.
  `docs/debugging/2026-12-12_ble-scan-rate-drops-with-load-on-other-cpu.md`.

- USB console reliability (`docs/debugging/2026-12-12_usb-console-rx-loss-tx-corruption.md`):
  the duplicated and merged output was the transmit race between the cores (lock fix
  `4ef93a159`); lost input was not reproduced as a driver fault, but the driver had no flow
  control and dropped input silently once more than 1.3 MB was waiting for a slow reader
  (fixed, `88f056be9`). On radio build `#26` the tests in `scripts/console-stress.py` pass in
  both directions without pacing and `scripts/push-file.py` works (1 MB in 8 s). Still open:
  the three driver commits are on `radio-wip` only, so the hello-python and non-XIP images
  still have the race; what exactly failed on 2026-12-11 was not reproduced; a host script
  must read while it writes (flow control blocks it otherwise); kernel messages still land
  inside tty output; `read -s` echoes input that arrives before it starts, so send a
  passphrase only after the prompt appeared.
- Bluetooth: the controller library assumes its RAM lies in `0x2f000000..0x2f3fffff`
  (pointer compression). Its heap does; the payload's static data does not. Nothing has
  failed, and nothing proves it cannot (`docs/radio/bt-port-study.md`, section 4).
- The Zero's UART0 and I2C0 pins and the BOOT button were never exercised electrically
  (nothing connected, nobody pressed the button).
- Console behaviour with no USB host reading (the driver drops output after a 50 ms stall;
  untested).
- Whether faster flash or PSRAM modes are available on this board.

## Conventions

- Upstream trees and build output live in `src/` (gitignored). Never commit them. Kernel and
  U-Boot and OpenSBI changes go on the `esp32s31-zero/*` branches of our forks, pinned by
  commit in `configs/radio-32m-nonxip.fragment` once pushed. Debug-only code goes on a separate `debug-*` branch.
- Scripts in `scripts/` take the serial port as an argument; no hardcoded ports.
- Root-caused problems get `docs/debugging/YYYY-MM-DD_<slug>.md`: question, answer, procedure,
  raw evidence, rejected hypotheses, measurement traps, open items.
- Save serial captures of each first boot under `docs/logs/` (trimmed of anything private).
- No emojis and no em-dashes anywhere. Stage files by explicit path, never `git add -A`.
- Buildroot must not be built as root, and its path must not contain spaces.
