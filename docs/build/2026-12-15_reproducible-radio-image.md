# The board's image from pinned commits, in one build (2026-12-15)

Board: Waveshare ESP32-S31-Zero N32R32. Before this, what the board runs was assembled by
hand: an SPL built outside Buildroot, a boot FIT with the OpenSBI blob swapped in, a kernel
built from the local `src/linux` checkout, and a pack step over two Buildroot outputs.

## Result

`scripts/fetch.sh` and `scripts/build-radio-32m.sh` build all five images from commits that
exist on GitHub, into `src/out-radio-32m-pinned/images`, with a manifest. Compared with
what the board holds (confirmed with `esptool verify-flash`):

| Slot | Result |
|---|---|
| `0x002000` SPL | 41 bytes differ: the build time string and the image's checksum and digest |
| `0x100000` boot FIT | 10 bytes differ: FIT time stamp and U-Boot's build time string; the OpenSBI blob is identical |
| `0x300000` device tree | identical |
| `0x500000` kernel FIT | differs through the kernel banner (`#1 ... buildroot@buildroot` instead of `#44 ...`); built with the old banner the kernel differs from `#44` in 35 bytes (time of the built-in initramfs entries, build ID) |
| `0xC00000` root filesystem | same 1040 files; differences are build times, the output directory's name and the header of the `.pyc` files |

Two builds of the same state give the same bytes (all five sha256 equal). The new boot
chain, kernel and root filesystem boot to the shell in the emulator. **Nothing was written
to the board**; it still runs the hand-assembled set.

## Prerequisites

- A Linux host with what Buildroot needs (compiler, make, git, rsync, cpio, unzip, bc, ...),
  CMake and Python 3. Not root, no spaces in the path, about 9 GB for the output plus the
  download cache (`src/buildroot/dl`, 11 GB here with the other images' downloads).
- `.venv/bin/esptool` 5.7.0 or later (`python3 -m venv .venv && .venv/bin/pip install
  esptool`): the packaging step needs `--chip esp32s31`.
- ESP-IDF with esp32s31 support at commit `2ef4b3a9efb42740056f535aa2ff3312f8434c38`, with
  submodules, tools installed (`./install.sh esp32s31`), in `~/esp/s31-master` or wherever
  `IDF_PATH_S31` points. `tools/radio-payload/idf-pins.txt` lists that commit and the four
  submodules that hold Espressif's binary radio libraries; `prepare-idf.sh` refuses any
  other state. The libraries are read from the ESP-IDF tree and are never copied into this
  repository, and neither is anything linked from them.
- For the root filesystem, from outside the repository (optional, the build works without):
  `out/wifi/wifi.conf` (`scripts/wifi-creds.py`), `out/ssh/` (host key, made on the first
  build) and the builder's `~/.ssh/*.pub` or `$S31_SSH_AUTHORIZED_KEYS`. See
  `board/radio/post-build.sh`.
- For `scripts/emu-boot.py` only: `esp-emu` 1.5.0 unpacked in `src/esp-emu/`.

## The command sequence

```
scripts/fetch.sh               # Buildroot 9bdc6fa and esp-buildroot-external a87fc32 into src/
scripts/build-radio-32m.sh     # everything; prints the manifest at the end
scripts/emu-boot.py --work <scratch directory>        # optional: boot it in the emulator
FLASH32=1 BR_OUT=out-radio-32m-pinned tools/radio-payload/flash-radio.sh <port> --dry-run
```

`build-radio-32m.sh` runs four steps (each can be named as an argument to run alone):

1. `toolchain`: configures `src/out-radio-32m-pinned` from
   `configs/radio-32m-nonxip.fragment` on top of
   `espressif_esp32s31_function_core_board_1_xip_nor_defconfig`, installs the toolchain and
   unpacks the kernel source of the pinned commit.
2. `payload`: `tools/radio-payload/prepare-idf.sh` checks the ESP-IDF commits and builds the
   two reference apps (`tools/idf-radio-ref`, `tools/idf-bt-hci-ref`) in
   `<output>/idf-apps`; `tools/radio-payload/build.sh` links the payload object with the
   output's own toolchain into `<output>/radio-payload/`; the object is copied into the
   kernel build directory as `esp32s31-radio-payload.o_shipped`.
3. `images`: the full Buildroot build. U-Boot `be761e90` gives the SPL for the 32 MB flash
   and, with OpenSBI `5864772a`, `u-boot.itb`; the kernel is configured with
   `tools/radio-payload/kernel.config` as one of its fragment files;
   `board/radio/post-image-32m.sh` packs the kernel FIT and checks the 32 MB layout.
4. `manifest`: checks that the pinned versions are the ones that were built, that every
   option of `kernel.config` is in the kernel's `.config`, that the kernel was linked with
   the payload of step 2, and runs `scripts/atomic-edge-scan.py` (no atomic instruction
   within 18 bytes before a megapage boundary of the kernel text). Only then it writes
   `images/MANIFEST.txt` and `images/SHA256SUMS`. `flash-radio.sh` refuses this output
   without the sums and compares the files with them before writing.

### Decisions

- **The kernel source is the pinned commit as Buildroot downloads it, not `src/linux`.**
  The other option was to keep copying from the local clone and fail when its HEAD differs
  from the pin. That check would not see uncommitted or untracked files (the copy step
  takes those on purpose), it would make a clean checkout need a clone of the fork in a
  certain state, and the build directory would still be the old base commit with files
  copied over it. With the pin in the fragment the build directory's name is the commit
  and nothing local can get in. `sync-kernel.sh` stays the development tool and refuses
  the pinned output (marker file `.s31-pinned`).
- **One fragment, complete by itself.** The three radio fragments of the development
  outputs build on each other and pin the base commits of 2026-12-11; an edit to one of
  them would have changed the board's image without saying so. They still work and are
  history as far as the board's image goes (`hello-python-usb-console.fragment` and
  `nonxip-usb-console.fragment` as well).
- **`BR2_REPRODUCIBLE=y` and `SOURCE_DATE_EPOCH`** (default: commit time of this
  repository's HEAD; the manifest prints it). The kernel banner is therefore
  `#1 SMP <that time> UTC`, built by `buildroot@buildroot`: a kernel is identified by the
  manifest, no longer by a build number.
- **esp-linux-bsp** (the packaging tools) is taken from a branch by the external tree, with
  no configuration option. The script passes `ESP_LINUX_BSP_VERSION=<commit>` on every
  make command line and the manifest step fails if another version was built. A bare
  `make` in that output would fetch the branch: use the script.
- **The radio libraries come from the ESP-IDF submodules** (`build.sh` default; `LIBS=`
  still takes separate clones). The copies in `src/ref/libs` used so far are byte-identical
  to them.

## Manifest of the build of 2026-12-15

```
offset         bytes  sha256                                                            file
0x002000       38912  1ec3b23f609531fadac53489959aaca5df38977a0121569f01964b88f158f078  spl_app.bin
0x100000      270792  9201ca7eabd629aaf27996e86fbb3211a567c63f4d2430513b6c392261a2c7d9  u-boot.itb
0x300000       10422  2459ccd41de5a9f2e8ce3b832f471681b1ed82dfad4679ac9ce697f1d23b94c5  esp32s31-zero.dtb
0x500000     5416884  cd29f206f3a252403b7d719f77d6e21c4221929fe8251c21ddfd0348a947174c  fit_kernel.itb
0xC00000    14974976  2ace2b00b55b900203d95ea4c43ca1a18ad5ad27207143b442ae8ec047b0fdc9  rootfs.cramfs
-            5405696  987836ba54e23e13c7fc5b4fb59ee2592b3ae5a503b89eec0f050e261e3544d3  Image
-           27557888  2bbc06b64c6f85498521fc3b0661dfa170b9d34c25025950158bd2c34715071f  s31_full_flash.bin
-            2721064  c9854a45b8e97e76d98c242eb4f77fe232e4b0960b61513be58a160ae222645a  ../radio-payload/esp32s31-radio-payload.o

kernel: #1 SMP Mon Dec 14 19:17:30 UTC 2026
SOURCE_DATE_EPOCH=1797275850 (2026-12-14 19:17:30 UTC)

sources:
  esp32s31-linux (this repository)  4b56e6a525b2f15999860df4cacff57d908b96a3 plus uncommitted changes
  https://github.com/Nero7991/linux.git  9da1a38387d087e7ce1ca3e3a70164804fc78136
  https://github.com/Nero7991/u-boot.git  be761e90cbec7a0dc04144a42d72447be5b681d8
  https://github.com/Nero7991/opensbi.git  5864772a9ff5b637be8c64c19808df91221c31bc
  https://github.com/espressif/buildroot.git  9bdc6fa4d46f96675e8264075de1162ad3f62739
  https://github.com/espressif/esp-buildroot-external.git  a87fc32d29d383450fc92bce4357d45a258c183a
  https://github.com/espressif/esp-linux-bsp.git  0b3cbe2324bee043c5dcf4b5d76f8a22357101fa
  toolchain  https://dl.espressif.com/dl/toolchains/preview/riscv64/14.1.1_20260922/riscv64-esp-linux-musl-14.1.1_20260922-x86_64-linux-gnu.tar.xz
  esp-idf  2ef4b3a9efb42740056f535aa2ff3312f8434c38
  esp32-wifi-lib  b24ed8ad3ff6fdc332a2576ea0b60276ee273696
  esp-phy-lib  65cc4d05b72ed6ae99beecd64950474054a09764
  esp-coex-lib  5c9ffdeae3c0ec601c59cf740c950ab558dfe1ab
  esp32s31-bt-lib  0db451f4dd1e89d4e90d365cad5b6b3fbce0f6d3
```

"Uncommitted changes" are the files of this work (the fragment and the scripts themselves).
`s31_full_flash.bin` and `rootfs.cramfs` hold the stored Wi-Fi settings and SSH keys of the
build machine; their sums mean nothing elsewhere.

The fork commits and the esp-linux-bsp, Buildroot and external tree commits were checked
with `git ls-remote` against GitHub on 2026-12-15 (branches `esp32s31-zero/flash-write` of
linux and opensbi, `esp32s31-zero/flash-32mb` of u-boot are at exactly these commits).

Host of this build: Ubuntu 22.04, gcc 11.4.0, CMake 4.1.1, 24 threads; ESP-IDF's compiler
`riscv32-esp-elf-gcc esp-16.2.0_20261109`. Output 8.6 GB; `/` went from 61 GB to 52 GB free.

## Procedure of the comparison

1. **The reference is what the board holds.** `esptool verify-flash` (read only) of the five
   reference files against the board, then a watchdog reset; SSH and httpd answered again
   13 s after it. `/data` was remounted read only before the reset. The reset itself adds
   one to the boot count in `/data/boots` (7 to 8): that is the image's own doing at every
   boot.

```
Verifying 0x9800 (38912) bytes at 0x00002000 in flash against 'src/known-good-bootchain/spl_app.flash32.bin'...
Verification successful (digest matched).
Verifying 0x421c8 (270792) bytes at 0x00100000 in flash against 'src/flash-write/stage2/u-boot.stage2.itb'...
Verification successful (digest matched).
Verifying 0x28b8 (10424) bytes at 0x00300000 in flash against 'src/known-good-32m-nonxip-5/esp32s31-zero.dtb'...
Verification successful (digest matched).
Verifying 0x52a7b4 (5416884) bytes at 0x00500000 in flash against 'src/known-good-32m-nonxip-5/fit_kernel.itb'...
Verification successful (digest matched).
Verifying 0xe47000 (14970880) bytes at 0x00c00000 in flash against 'src/known-good-32m-nonxip-5/rootfs.cramfs'...
Verification successful (digest matched).
```

2. **Byte comparison** of each new image with its reference: every run of differing bytes
   listed with its surroundings (a few lines of Python; `cmp -l` gives the same).
3. **Inside the containers**: the OpenSBI blob (`images/fw_dynamic.bin`) against
   `src/flash-write/stage2/fw_dynamic.bin`; both root filesystems unpacked with `cramfsck -x`
   under fakeroot and compared with `diff -r`; the kernel `.config` files compared.
4. **The kernel with the old banner**, to separate the banner from everything else: a copy
   of the new kernel build directory, `.version` set to 43, a `date` in front of `PATH`
   that prints `Mon Dec 14 10:29:19 MST 2026`, no `KBUILD_BUILD_*` variables, built by the
   same user on the same machine; `Image` compared with the one inside the board's FIT.
   The copy was deleted afterwards.
5. **Twice the same**: `linux-dirclean uboot-dirclean opensbi-dirclean busybox-dirclean
   dropbear-dirclean` in the output, the whole script again, `sha256sum -c` against the
   sums of the first build.
6. **Emulator**: `scripts/emu-boot.py`.

## Evidence

### SPL (`spl_app.bin` against `src/known-good-bootchain/spl_app.flash32.bin`)

```
sizes 38912 38912
differing bytes: 41 in 3 runs
0x007352..0x007353  A: -Boot SPL 2024.07 (Dec 13 2026 -
                     B: -Boot SPL 2024.07 (Dec 14 2026 -
0x00735c..0x007367  A: 2024.07 (Dec 13 2026 - 18:35:56 -0700)
                     B: 2024.07 (Dec 14 2026 - 19:17:30 +0000)
0x0097df..0x009800  (33 bytes: the checksum byte and the SHA-256 digest that end the image)
```

Cause: U-Boot's build time string; checksum and digest follow from it. With
`SOURCE_DATE_EPOCH` the string is always UTC, so the board's string (local time, `-0700`)
cannot be produced by the pinned build; the code is the same.

### Boot FIT (`u-boot.itb` against `src/flash-write/stage2/u-boot.stage2.itb`)

```
sizes 270792 270792
differing bytes: 10 in 3 runs
0x00004d..0x000050  hex A 1ca614  B 2040ca      (FIT timestamp 0x6b1ca614 and 0x6b2040ca)
0x03bdf9..0x03bdfa  A: ...U-Boot 2024.07 (Dec 11 2026 -
                     B: ...U-Boot 2024.07 (Dec 14 2026 -
0x03be03..0x03be0e  A: 2024.07 (Dec 11 2026 - 18:40:32 -0700)
                     B: 2024.07 (Dec 14 2026 - 19:17:30 +0000)
```

`fw_dynamic.bin` is byte-identical to the blob that was put into the board's image by
hand. U-Boot proper was built from `0144404e` on the board and from `be761e90` here; the
two commits differ in SPL files only and the binary shows it: the build time string is the
only difference. The new FIT time stamp is `SOURCE_DATE_EPOCH`.

### Device tree

Identical (sha256 `2459ccd4...`).

### Kernel (`fit_kernel.itb` against `src/known-good-32m-nonxip-5/fit_kernel.itb`)

As built, the FIT differs in 281,554 bytes: the banner is one byte shorter and has another
user, host and time, which moves the read-only data behind it and with it every reference
into it. The kernel `.config` of the new build equals the one of build `#44` line for line,
and the payload object is byte-identical to the one linked into `#44`
(sha256 `c9854a45...`), although it was built in another directory from newly built
reference apps and with the libraries from the ESP-IDF submodules.

With the old banner (procedure step 4) the `Image` differs from the board's in 35 bytes:

```
sizes 5405696 5405696
differing bytes: 35 in 4 runs
0x41c4d9..0x41c4de  A: ...6B20275700000000      B: ...6B21E5A200000000
0x41c54d..0x41c552  A: ...6B20275700000000      B: ...6B21E5A200000000
0x41c5c9..0x41c5ce  A: ...6B20275700000000      B: ...6B21E5A200000000
0x4c75f0..0x4c7604  (20 bytes after "GNU": the build ID)
```

The first three are the modification time of the three entries of the kernel's built-in
initramfs (`/dev`, `/dev/console`, `/root`), the time of the build as a hexadecimal number
in the cpio header (`0x6b202757` is 2026-12-14 10:28:55 MST); the build ID is a hash over
the image. In the pinned build that time is `SOURCE_DATE_EPOCH`. So the source the board's
kernel was built from by copying files over the old base is the pinned commit, and nothing
else went into it.

### Root filesystem (`rootfs.cramfs`, 14,974,976 bytes against 14,970,880)

Both hold the same 1040 files. The Wi-Fi settings, the host key and `authorized_keys` are
identical. What differs:

| Files | Difference | Cause |
|---|---|---|
| `bin/busybox` | banner `BusyBox v1.37.0 ()` instead of `(2026-12-14 10:13:39 MST)`, the data behind it moved by 23 bytes; `.text` has the same size, the configuration is the same | busybox leaves the time out in a reproducible build |
| `usr/lib/libcrypto.so.3` | 6 bytes, `built on:` time | `SOURCE_DATE_EPOCH` |
| `usr/lib/libpython3.12.so.1.0` | 5 bytes, build date and time | the same |
| `usr/bin/sqlite3`, `usr/lib/libnl-*.so` (5 files) | a run of `X` that is 7 characters longer, and the string table offsets behind it | libtool writes the build directory into the run path, Buildroot blanks it with `X`: its length is the length of the output directory's name (`out-radio-32m-pinned` against `out-radio-32m`). The run path is empty in both |
| `lib/libstdc++.so.6.0.33-gdb.py` | two paths of the build directory | a toolchain file for gdb, copied with the library; unused on the board |
| 482 `.pyc` files | bytes 4 to 15 of the header: flags 3 and a source hash instead of flags 0, source time and size; the code after the header is identical in 481 | with `SOURCE_DATE_EPOCH` set CPython writes hash-based `.pyc` files |
| `_sysconfigdata__linux_riscv32-linux-gnu.pyc` | also 27 paths of the build directory | CPython's record of its own build |

The `.pyc` change is the only one that touches behaviour, so it was tested: the same
CPython version (Buildroot's host Python 3.12.9) imported 127 modules (json, http.server,
asyncio, subprocess, urllib.request, zipfile, ...) from the unpacked new image's library
directory, which holds no `.py` file, through `SourcelessFileLoader`. Not run on the
board.

### Twice the same

```
spl_app.bin: OK
u-boot.itb: OK
esp32s31-zero.dtb: OK
fit_kernel.itb: OK
rootfs.cramfs: OK
```

after U-Boot, OpenSBI, the kernel, busybox and dropbear were built again from their
sources and everything was packed again, in the same directory.

### Emulator

`scripts/emu-boot.py --work <dir>`, esp-emu 1.5.0: the new SPL, boot FIT, device tree and
kernel FIT at their offsets in a 16 MB image; the root filesystem is the new target tree
packed again without CPython, OpenSSL, SQLite, the Wi-Fi settings and the SSH keys (3.4 MB;
the emulator's flash ends at 16 MB, the image's own root filesystem does not fit), with one
more inittab job that prints the lines below.

```
flash-qio: QIO @ 80 MHz enabled
OpenSBI: ESP32-S31 firmware active
U-Boot 2024.07 (Dec 14 2026 - 19:17:30 +0000)
[    0.000000] Linux version 6.18.0 (buildroot@buildroot) (riscv64-esp-linux-musl-gcc (esp-linux-14.1.1_20260922) 14.1.1 20240710, GNU ld (esp-linux-14.1.1_20260922) 2.42.0.20240618) #1 SMP Mon Dec 14 19:17:30 UTC 2026
[    6.877988] s31flash: OpenSBI flash functions 00010007, storage window flash 01c00000 length 00400000
[    6.878868] s31flash: erase and program accepted for flash 01c00000 length 00400000
[    6.885290] s31flash: mtd1 "data": flash 01c00000 length 00400000, 4 KiB sectors, writable
[    6.944579] Run /sbin/init as init process
EMUBOOT cmdline: earlycon=sbi console=ttyS0 console=ttyGS1 root=mtd:rootfs rootfstype=cramfs ro swiotlb=128
EMUBOOT cpus: 2
EMUBOOT mem: MemTotal:          25780 kB
EMUBOOT root: mtd:rootfs / cramfs ro,relatime 0 0
EMUBOOT mtd: mtd0: 01000000 01000000 "rootfs"
EMUBOOT mtd: mtd1: 00400000 00001000 "data"
EMUBOOT data: not mounted: the region holds data that is neither JFFS2 nor the stage 1 test patterns; left untouched (...)
EMUBOOT wlan0: present
EMUBOOT shells: 2
EMUBOOT DONE
emulator boot: PASS (37 s)
```

The same script on the development output `out-radio-nonxip` (the board's kernel `#44`
with the old boot chain) passes as well and says `OpenSBI has no flash functions` there:
the difference between the two runs is the new OpenSBI, as intended. `/data` is not
mounted in the emulator because its flash ends at 16 MB and the window lies above.

## What is not reproducible, and why

- **The root filesystem across machines.** It carries the Wi-Fi settings, the SSH host
  key and the builder's public keys, on purpose. Its other contents depend on the
  **name of the output directory** (the `X` runs and three files with build paths above):
  the same path gives the same bytes, another path does not. Not fixed; it would take
  patches to libtool's or Buildroot's handling of run paths.
- **The board's exact bytes.** The board's SPL, U-Boot and kernel carry local build times
  and, in the kernel, the builder's user and host name and a build counter. The pinned
  build cannot and should not produce those. Equivalence is shown above instead.
- **ESP-IDF's tools.** The payload is compiled with the `riscv32-esp-elf-gcc` that ESP-IDF's
  `install.sh` chose for the pinned commit (`esp-16.2.0_20261109` here). The commit pins the
  tool version through `tools/tools.json`, but nothing here checks the installed compiler.
  The payload came out byte-identical to the one of 2026-12-14 on this machine.
- **The host.** Host compiler, CMake, Python and the libraries Buildroot's host packages
  link against are whatever the machine has. Buildroot checks the hashes of the package
  sources it downloads; the toolchain is a dated archive from Espressif's server, and the
  build fails if that URL goes away (keep `src/buildroot/dl`).
- **GitHub.** The forks must keep the pinned commits reachable (do not force-push the
  `esp32s31-zero/*` branches without moving the pins).

## Measured and rejected (do not retry)

- **"Give the kernel the old banner with `KBUILD_BUILD_VERSION`, `KBUILD_BUILD_TIMESTAMP`,
  `KBUILD_BUILD_USER` and `KBUILD_BUILD_HOST` and it will equal `#44`."** It does not:
  575,717 bytes differ. The kernel holds the banner twice. `init/version.o` is compiled
  with the two variables as they are in the environment, empty when unset (the board's
  kernel has `# SMP ` followed by nothing there), and only `init/version-timestamp.o` gets
  the counter and the date. Setting the variables makes the first copy 28 bytes longer and
  moves the data behind it. To get the old layout the variables must be unset, with
  `.version` and a substituted `date` supplying the values (step 4).
- **"The libraries in `src/ref/libs` may differ from ESP-IDF's submodules."** They do not:
  all 15 archives are byte-identical, same commits.

## Measurement traps

- The first comparison of the kernel FIT (281,554 differing bytes) looks like another
  source. It is one byte of banner length. Compare `.config`, the payload and the symbol
  list (`System.map` had the same set of symbols, addresses apart) before
  concluding anything from a byte count.
- `esptool verify-flash` prints the device tree as 10424 bytes; the file has 10422.
  esptool pads to four bytes; the two bytes after the file in the flash are `0xff`.
- The emulator's USB console shows nothing of the SPL, OpenSBI and U-Boot; they print on
  UART0. `emu-boot.py` takes UART0 through `--uart-tcp` into a second log.
- `emu-boot.py` first counted shells with a pattern for `-sh` and found none: the shells
  that `getty -n -l /bin/sh` starts appear as `/bin/sh --` in `ps`.

## Open, not yet answered

- The pinned images have not run on the board. Recommended test, owner's decision; it
  writes the device tree (identical), the kernel and the root filesystem and leaves the
  boot chain alone:

  ```
  FLASH32=1 BR_OUT=out-radio-32m-pinned tools/radio-payload/flash-radio.sh <port>
  ```

  then the checks of `tools/storage/data-accept.sh` and a `python3 -c "import ssl, sqlite3,
  json"` on the board (the `.pyc` files changed their header). Back:
  `src/known-good-32m-nonxip-5/RESTORE.txt`.
- Writing the pinned SPL and boot FIT (`--bootchain`) would change the build time strings
  on the board and nothing else. No functional reason to do it; it would make the board's
  flash equal to a manifest. Owner's decision.
- A build in a directory of another name, on another machine, or by another user was not
  made. Expected to differ in the root filesystem only (see above); not measured.
- Whether the output still builds from an empty `src/buildroot/dl` (all downloads from
  the network) was not tested: the cache was reused. The three fork commits were fetched
  from GitHub by this build (new archives in the cache); everything else came from the cache.
- `scripts/fetch.sh` for a new clone was tested only as far as fetching one of the two
  pinned commits by hash into a scratch directory; the existing clones were left alone.

## RESULT (2026-12-15): the pinned build runs on the board

With the owner's approval the device tree, kernel and root filesystem of
`src/out-radio-32m-pinned` were written (`flash-radio.sh`, boot chain not written; the
board keeps the SPL and stage 2 boot FIT it had). Copies: `src/known-good-32m-pinned-1/`.

| Check | Result |
|---|---|
| Boot | kernel `#1 SMP Mon Dec 14 19:17:30 UTC 2026`; `mtd1 "data"` writable; `/data` mounted (region was jffs2), boot counter continued |
| Settings | joined from the image's network; dropbear with the host key of `/data` (the same key, so ssh clients saw no change) |
| Python | `import ssl, sqlite3, json, zlib, ctypes` in 4.7 s, OpenSSL 3.4.1 (the hash-based `.pyc` files work) |
| Regression | 300 x `/bin/true`; three scans 18, 23, 24 BSS; passive BLE scan 50 reports per second; httpd `/cgi-bin/status` 200 |
| /data | `data-accept.sh files`, `check` (102 files), `clean`: ok |
| Kernel log | no JFFS2 warning or error, no Oops, BUG, WARNING or RCU stall |
