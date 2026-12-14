# 32 MB of PSRAM and the non-XIP radio kernel: result on hardware (2026-12-12)

Board: Waveshare ESP32-S31-Zero N32R32, chip revision v0.0. Plan:
`docs/boot/psram-32mb-and-nonxip-plan.md` (its last section lists what turned out wrong).
Log: `docs/logs/2026-12-12_hw-psram-32mb-and-nonxip.txt`.

## Result in short

| Stage | What | Result |
|---|---|---|
| 0b | Pattern test of the upper 16 MB through `/dev/mem`, Linux still on the lower half | pass |
| 1 | 32 MB memory node in the Zero device tree | **pass, in use** |
| 2 | Radio kernel in PSRAM (non-XIP) | **fail**: it boots, but hangs under `fork`/`exec`; not root-caused |
| extra | Join the stored network at boot (`s31wifi`), throughput | pass on the XIP image; non-XIP not measurable |

The board runs the XIP radio kernel `#30` with 32 MB and joins the stored network at boot.
The non-XIP variant builds from the same sources into its own output and is one command away
for whoever continues (see the end).

## Stage 0b: upper half, write test

Kernel `#28`, 16 MB memory node, nothing flashed. `tools/bench/s31memprobe.c` (new),
cross-compiled and copied to `/tmp` with `scripts/push-file.py`.

```
~ # /tmp/s31memprobe dev 51000000 01000000 2
dev: physical 51000000..51ffffff (16384 KiB), 2 round(s)
round 1: address 598 ms, complement 572 ms, walking 424 ms, mismatches 0
round 2: address 573 ms, complement 570 ms, walking 423 ms, mismatches 0
RESULT: PASS, 0 mismatched words
```

- Control for writes leaking into the lower half: `md5sum /usr/bin/* | md5sum` gave
  `480f64652bbfa59e8b46449a65cf4e94` before and after; `/bin/busybox` unchanged; the kernel
  kept running; no message in `dmesg`.
- What the test left behind is what it wrote last: `devmem 0x51000000` = `0x7FFFFFFF` (last
  walking-zero word), `devmem 0x51fffffc` = `0xAE000003` (complement of the address).

## Stage 1: 32 MB memory node

Kernel commit `010e56cfc` (`riscv: dts: esp32s31-zero: use all 32 MB of PSRAM`): a
`memory@50000000` node with `reg = <0x50000000 0x02000000>` in `esp32s31-zero.dts` and the
comment that said the boot loader maps 16 MB rewritten. Only the device tree slot was
written (`0x300000`, 9769 bytes); before that the three slots on the board were verified
against `src/known-good-28/` with `esptool verify-flash` (all matched).

```
[    0.000000]   Normal   [mem 0x0000000050000000-0x0000000051ffffff]
[    0.125713] Memory: 30060K/32768K available (4090K kernel code, 314K rwdata, 643K rodata, 147K init, 193K bss, 2300K reserved, 0K cma-reserved)
MemTotal:          30492 kB
MemFree:           26564 kB
```

Tests, kernel `#28` with the new device tree unless stated:

| Test | Result |
|---|---|
| Allocate and verify | `s31memprobe anon 24 10`: 24 MiB, address and complement, 10 rounds, 0 mismatches. 3458 of its 6144 pages were at or above `0x51000000` (frames `0x500ec000` to `0x51f35000`) |
| Read speed of the halves | `s31memprobe read`, 4 MiB, second and third pass: `0x50400000` 70.0 and 69.9 MB/s, `0x51400000` 70.3 and 70.4 MB/s, `0x50c00000` 68.8, `0x51c00000` 70.5 |
| `s31bench` | sequential read 4 MB 53 and 51 ns per word (78 MB/s), as with 16 MB (50 ns) |
| Wi-Fi | `s31stress 20 20`: 60 scans, all `iw exit 0`, 12 to 16 BSS; 20 link down/up cycles, all exit 0, one scan aborted on purpose (link taken down while it ran) |
| Bluetooth | `s31bt lescan 10`: 1208 reports (121 per second), 73 advertisers |
| Both | six Wi-Fi scans (13 to 15 BSS) during a 25 s BLE scan: 1748 reports, 73 advertisers |
| WPA self-test | `44 checks, 0 failed, PMK derivation 451 ms` |
| Temperature | 47.1 to 48.5 C |
| SSH server | `dropbear` running |
| SRAM pool | used 68624, peak 75456 of 131072, 0 misses, 0 kmalloc fallbacks after all of the above |
| Slab | 1468 kB after boot, 1644 to 1672 kB during and after the scans |
| Free memory | 25948 kB before, 25412 kB after |
| WARN, BUG, Oops | none. The 14 lines that matched the search were read: RCU start-up messages, `pid_max: default`, `DMA: default coherent area`, the driver's `aborted 1` statistics and the one intended `ABORTED` scan |

Not done from the plan: the `CONFIG_MEMTEST` boot (stage 1b), and the soak "with a memory
hog".

## Stage 2: non-XIP radio kernel

### What was built

- `board/radio/linux-nonxip-cramfs.fragment`: kernel options (XIP off, EFI and ZICBOM off,
  cramfs on `mtd-rom`, forced command line).
- `configs/radio-nonxip-usb-console.fragment`: the differences to the XIP radio image,
  merged after `configs/radio-xip-usb-console.fragment`.
- `board/radio/post-image-nonxip.sh`: FIT with kernel and device tree, cramfs, standard
  layout; fails the build if the FIT is larger than the 7 MiB kernel slot or the device
  tree has no `rootfs` flash node.
- `scripts/build.sh` (several fragments, optional make targets),
  `tools/radio-payload/sync-kernel.sh` (image name from the output's configuration),
  `tools/radio-payload/flash-radio.sh` (kernel file from `flash_args`, `dtb-only`).
- Choice: **a second Buildroot output, `src/out-radio-nonxip`** (7.5 GB; 110 GB were free),
  not a switch inside `src/out-radio`, so both images exist side by side and switching is a
  write of one slot.

Sizes: `Image` 5,363,976 bytes, `fit_kernel.itb` 5,374,512 bytes (73.2 % of the 7 MiB slot),
against `xipImage` 5,572,364 bytes. `vmlinux`: text 4,352,024, data 998,024, bss 201,569
(XIP: 4,939,854 / 384,762 / 197,928). The configuration came out identical to the plan's
scratch build.

### What works

- **The boot path, with no boot loader change.** The image in the emulator, composed with the
  boot chain of `src/out-radio`, shows `FIT image found`, `Loading Kernel Image to 50000000`,
  `Loading Device Tree to 50ffa000`. On the board there is no boot loader output, but the
  kernel that comes up reports itself as the non-XIP build and its text in memory equals the
  Image file, so U-Boot took the FIT path and the copy across `0x50300000` and `0x50400000`
  did no harm.
- `Memory: 25196K/32768K available (4096K kernel code, 323K rwdata, 611K rodata, 202K init,
  197K bss, 7164K reserved)`, `Freeing unused kernel image (initmem) memory: 196K`, root on
  `mtd:rootfs` (cramfs, read-only), command line as forced.
- At the prompt: MemTotal 25800 kB, free 21692 kB.
- `wlan0` and `hci0` register, the Bluetooth controller initialises, the temperature sensor
  probes, and with the stored network in the root filesystem it associated and got an
  address 11.05 s after boot.
- Reset to prompt 4.75 to 4.91 s (XIP: 5.42 to 5.65 s).

### What fails

- 3 of the first 10 boots died within half a second of `Run /sbin/init`: one oops in
  `mas_store_prealloc` under `mprotect`, two silent hangs.
- On a boot that reached the shell, 300 times `/bin/true` in a loop never finished (3 of 3),
  nor did two background loops. With the network join at boot added, the next boot hung
  during its first commands and two further boots did not answer at all.
- So none of these could be run: the benchmarks, 20 scans, the BLE scan, both together, the
  WPA self-test, the link cycles, the soak.
- The isolation is in `docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md`. In one
  paragraph: the same kernel without the radio driver is stable; with the driver linked in
  but never run it hangs; the only part of the driver that is then active is the identity
  windows in the page tables, and the outcome depends on which windows exist and how they
  are mapped, although nothing accesses them. With the radio running, no mapping variant
  that was tried is stable. Over JTAG the hung kernel shows CPU 0 spinning on
  `systimer_lock` with a ticket that was passed over. The cause is not known.

The plan's concern that kernel text is now writable could not be judged: the kernel was not
stable enough to compare behaviour.

## Before and after

Measured the same day on the same board. XIP numbers: kernel `#28` (stage 1, not joined to a
network) unless marked `#30` (final image, joined). "n/m" is not measurable: the kernel hung.

| | XIP, 16 MB (`#28`, before) | XIP, 32 MB | Non-XIP, 32 MB |
|---|---|---|---|
| `Memory:` line | 13704K/16384K, 2272K reserved | 30060K/32768K, 2300K reserved | 25196K/32768K, 7164K reserved |
| MemTotal | 14136 kB | 30492 kB | 25800 kB |
| Free at the prompt | 9780 kB | 26580 kB | 21692 kB |
| Free, joined, after the soak | 9204 kB (earlier soak, `#26`) | 25576 kB (`#30`) | n/m |
| Kernel image in flash | 5,572,364 | 5,572,364 | 5,374,512 |
| Reset to shell prompt | not measured | 5.42 to 5.65 s (5 runs) | 4.75 to 4.91 s (4 runs) |
| of that, before the kernel | | 1.96 to 1.99 s | 2.35 to 2.37 s |
| kernel uptime at the prompt | | 3.46 to 3.66 s | 2.40 to 2.56 s |
| `mmap`+`munmap` 4K | 809 us (2026-12-11) | 804 and 808 us | n/m |
| `mmap`+touch+`munmap` | 1635 us | 1674 and 1676 us | n/m |
| first-touch page fault | 126 us | 103 and 108 us | n/m |
| `fork`+exit+wait | 11.5 ms | 11.8 ms | n/m (hangs) |
| `vfork`+`exec /bin/true` | 36 ms | 38.7 and 38.3 ms | n/m (hangs) |
| pipe write+read 64 B | 11 us | 13.8 and 12.0 us | n/m |
| `getppid` | 1.47 us | 1.51 us | n/m |
| Sequential read 4 MB | 80 MB/s | 78 MB/s | n/m |
| Wi-Fi download, upload | 2.2 and 1.5 Mbit/s (`#26`) | 2.12 and 1.35 Mbit/s (`#30`, 8 cycles) | n/m |
| Ping to the gateway, average | 13 ms, 26 to 41 ms with a BLE scan | 15 to 17 ms, 27 to 28 ms with a BLE scan | n/m |
| BLE reports per 25 s under traffic | 778 to 1041 | 874 to 907 | n/m |
| SRAM pool peak under traffic | 130704, 74 fallbacks | 130816, 78 fallbacks | n/m |

The 16 MB benchmark column is the 2026-12-11 measurement with the 2.4 MB kernel
(`docs/debugging/2026-12-11_userspace-slow-xip-icache.md`); the 32 MB column is the 5.4 MB
radio kernel. The two agree within a few percent, so neither the larger kernel nor the
memory size changes the cost of the long kernel paths. The 3x to 5x that a kernel in PSRAM
would bring is still only shown for the 2.4 MB kernel without the radio.

The 0.7 s shorter boot of the non-XIP kernel is 0.38 s more before the kernel (the copy of
5.4 MB) and about 1.05 s less inside it.

## Wi-Fi at boot (`s31wifi`), final image

Root filesystem rebuilt with the stored network (`out/wifi/wifi.conf`, installed by
`board/radio/post-build.sh`), kernel `#30`:

```
~ # cat /proc/uptime; cat /run/s31wifi.status
35.71 60.51
11.12 connected A.B.C.D/24
~ # ping -c 5 -q <gateway> | tail -2
5 packets transmitted, 5 packets received, 0% packet loss
round-trip min/avg/max = 32.573/43.676/58.155 ms
```

- `ip addr show wlan0` has one `inet` line, carrier 1.
- After `iw dev wlan0 disconnect` (at 63.1 s): carrier 0, `s31wifi` started a new connect at
  67.7 s, the driver reported `connected after 2720 ms` at 70.6 s, the status file read
  `73.49 connected A.B.C.D/24`, and five more pings to the gateway were answered. One
  `udhcpc` remained.
- `ssh root@<board>` from the workstation works.
- Soak, 8 cycles with a BLE scan in every second one: 8 of 8, every ping answered, download
  1982 to 2228 kbit/s (mean 2119), upload 1142 to 1579 kbit/s (mean 1347; 1519 without and
  1175 with a BLE scan), carrier 1 throughout, free memory 24.4 to 25.0 MB. Same figures as
  with 16 MB: memory was not what limits throughput.

`s31wifi` needed no change. Three things seen that are not faults of the script:

- The status file keeps saying `connected` until the loop's next look, up to 5 s after the
  link went down.
- `iw dev wlan0 link` prints the connection and then `command failed: Not supported (-95)`:
  the driver has no station information call.
- `echo "wpa selftest" > /proc/s31radio` returns `Resource busy` while associated.

## What failed, and why

- Stage 2, see above. Cause unknown.
- A kernel commit that mapped the radio's device windows with 4 KiB pages
  (`a52822a75`, local) was made when that looked like the fix, shown not to be one, and
  removed from the branch before anything was pushed. The branch head is `010e56cfc`.
- The first reset after a hang twice left the board without any output; the next reset
  worked. Every reset and every flash went through esptool's own reset; BOOT was never
  needed.

## Not verified

- Anything on the non-XIP kernel beyond boot, memory figures and one network join.
- `CONFIG_MEMTEST` at boot over 32 MB; behaviour over hours with memory above 16 MB in use
  by the page cache and the network stack (the soak ran 4 minutes with 25 MB free).
- Whether the boot loader on the board is byte-identical to a build in this tree:
  `esptool verify-flash` of `spl_app.bin` and `u-boot.itb` from `src/out-radio/images`
  against the board reported a mismatch for both. They were flashed on 2026-12-11 from the
  hello-python output of the same commits; SPL and U-Boot embed build times. Not flashed,
  not investigated further.
- The 32 MB device tree on an R16 board (expected to hang, from the emulator).
- A press of the BOOT button, UART0 output, as before.

## Images and switching

On the board now: SPL and U-Boot untouched; `0x300000` `esp32s31-zero.dtb` (32 MB),
`0x500000` `xipImage` `#30`, `0xC00000` `rootfs.cramfs` with the benchmark tools,
`s31memprobe` and the stored network. A copy is in `src/known-good-30/`.

```
# XIP radio image (what runs now); kernel only, the other two slots are shared
BR_OUT=out-radio tools/radio-payload/flash-radio.sh <port> kernel-only

# non-XIP radio kernel (boots, hangs under load)
BR_OUT=out-radio-nonxip tools/radio-payload/flash-radio.sh <port> kernel-only

# back to the state before this work: 16 MB tree, kernel #28, its root filesystem
.venv/bin/esptool --chip esp32s31 -p <port> -b 921600 --after watchdog-reset write-flash \
    0x300000 src/known-good-28/esp32s31-zero.dtb \
    0x500000 src/known-good-28/xipImage \
    0xC00000 src/known-good-28/rootfs.cramfs
```

Building:

```
# XIP (as before)
BR_OUT=out-radio BR_FRAGMENT=configs/radio-xip-usb-console.fragment \
    scripts/build.sh espressif_esp32s31_function_core_board_1_xip_nor_defconfig
BR_OUT=out-radio tools/radio-payload/sync-kernel.sh

# non-XIP, new output. The pinned kernel commit has no Zero device tree and no radio
# driver, so the branch is copied in before the kernel is configured.
export BR_OUT=out-radio-nonxip
export BR_FRAGMENT="configs/radio-xip-usb-console.fragment configs/radio-nonxip-usb-console.fragment"
D=espressif_esp32s31_function_core_board_1_xip_nor_defconfig
scripts/build.sh $D linux-extract
tools/radio-payload/sync-kernel.sh --no-build
scripts/build.sh $D linux-configure
tools/radio-payload/sync-kernel.sh          # applies kernel.config, builds everything
# afterwards only: BR_OUT=out-radio-nonxip tools/radio-payload/sync-kernel.sh
```

The whole non-XIP output built in 11 minutes.

## Tools added

- `tools/bench/s31memprobe.c`: `dev` (pattern test of a physical range through `/dev/mem`),
  `anon` (allocate and verify, with a count of pages in the upper half), `read` (read speed
  of a physical range), `sum` (one hash per page, to compare kernel text in memory with the
  Image file). In the root filesystem with `s31bench`, `s31bench2` and `s31mm`
  (`board/radio/post-build.sh`).
- `scripts/boot-time.py <port> [runs]`: reset through esptool, time to the shell prompt,
  kernel uptime at the prompt.
- JTAG: OpenOCD with `board/esp32s31-builtin.cfg` works on this board while Linux runs; the
  command line is in the debugging file.

## CORRECTION 2026-12-14: stage 2 is root-caused and fixed

Stage 2 ("fail, not root-caused") is superseded. The hang was a CPU fault that the kernel's
own page tables exposed, not the radio's identity windows: on this chip (revision v0.0) an
atomic instruction just before the end of a 4 KiB page loses the other hart's update when
the prefetch behind it needs a page-table walk, the non-XIP kernel mapped its text with
4 KiB pages, and in the builds of 2026-12-12 the `amoadd.w` of the spinlock sat in that
place. With the linear mapping in megapages (kernel commit `bf1bb2c92`, branch
`esp32s31-zero/nonxip-radio`) the non-XIP radio kernel is stable and is what the board runs.
Record: `docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md`, section of 2026-12-14.

Withdrawn from this file: "the outcome depends on which windows exist and how they are
mapped" (the variants moved one function across a page boundary) and "With the radio
running, no mapping variant that was tried is stable".

The column that could not be measured, on the 32 MB layout image (kernel `#35` non-XIP
against `#18` XIP, same device tree and root filesystem, joined to the network, 2026-12-14):

| | XIP `#18` | Non-XIP `#35` |
|---|---|---|
| 300 x `/bin/true` from the shell | 15.8 s (52.7 ms each) | 5.4 s (18.0 ms each) |
| `python3 -c pass`, second and third run | 1.73 and 1.80 s | 1.10 and 1.10 s |
| `mmap`+`munmap` 4K | 1171 us | 245 us |
| `mmap`+touch+`munmap` | 2662 us | 502 us |
| first-touch page fault | 157 us | 108 us |
| `fork`+exit+wait | 15.8 ms | 4.15 ms |
| `vfork`+`exec /bin/true` | 47.9 ms | 15.0 ms |
| pipe write+read 64 B | 12.1 us | 13.5 us |
| `getppid` | 1.63 us | 2.11 us |
| `MemTotal` | not read | 25756 kB |
| 2 MB download, 531 kB upload (5 dBm cap, -18 dBm) | 5.4 Mbit/s down (one sample) | 22 to 30 down, 9.0 to 10.6 up (three each) |

The XIP figures are higher than those of 2026-12-12 (804 us, 11.8 ms, 38.5 ms). Why was not
examined (another kernel build, another root filesystem with more daemons, the board joined
to the network); both columns here were measured in the same state, minutes apart.
Building and switching: `tools/radio-payload/pack-nonxip-32m.sh`.
