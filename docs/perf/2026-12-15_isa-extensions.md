# Zba, Zbb, Zbs and Zcb for the kernel and user space (2026-12-15)

Board: Waveshare ESP32-S31-Zero N32R32 (ESP32-S31 rev v0.0), boot chain unchanged (SPL
`spl_app.flash32.bin`, stage 2 boot FIT). Reference ("A"): the pinned build
`src/out-radio-32m-pinned` (restore set `src/known-good-32m-pinned-1/`), everything
`-march=rv32imac_zicsr_zifencei`, device tree `rv32imac_zicsr_zifencei`.

## The question

The owner chose to try `rv32imac_zba_zbb_zbs_zcb_zcmp` (plus `zicsr_zifencei`; no F, no ABI
change, no Zcmt, no Espressif extensions) for the kernel and user space, because ESP-IDF
builds code for this chip with `rv32imafcb_zicsr_zifencei_zcb_zcmp_zcmt_xesploop_xespv2p2`
and kernel text (4.36 MB) and all user space run from PSRAM through a 32 KB instruction
cache per core. Does the chip implement them, what can the toolchain and kernel use, and is
the result faster?

## The answer

The chip executes every instruction of Zba, Zbb, Zbs, Zcb and Zcmp correctly (about 500
million checks against C reference code, from two threads per CPU and from a signal
handler), but this toolchain's assembler (binutils 2.42) cannot assemble Zcmp, so the
build uses `rv32imac_zicsr_zifencei_zba_zbb_zbs_zcb`. The image that passed is variant
**C**: user space compiled with the extensions, the device tree declaring them (kernel Zbb
alternatives patched in at boot), kernel code itself left rv32imac. It is faster where code
size and bit operations matter (Python import 10 % faster, Python start 4 %, CoreMark 4 %)
and no measurement got worse. Compiling the whole kernel with the extensions (variant
**B**) made pipe round trips 53 % and mmap 13 % slower and was rejected.

## Evidence that the chip implements the extensions

**Datasheet** (`docs/hardware/esp32-s31_datasheet_en.pdf`, pre-release v0.6, section
4.1.1.1 "High-Performance CPU"):

```
   • RV32IMAFC ISA (instruction set architecture)
   • Zc extensions (Zcb, Zcmp, and Zcmt)
   • Zb extensions
   • Custom AI and DSP extension (XespV)
   • Custom hardware loop instructions (XespLoop)
```

**TRM** (`docs/hardware/esp32-s31_technical_reference_manual_en.pdf`, pre-release v0.2):
the HP CPU chapter is a placeholder ("Chapter 2 High-Performance CPU [to be added later]").
Its only `misa` table is the LP CPU's (I, M, A, C; B "Reserved = 0"). No list of HP CPU
extensions and no errata in it; the datasheet refers to an "ESP32-S31 Series SoC Errata"
document, which is not in the repository.

**ESP-IDF master `2ef4b3a9`**: `components/soc/esp32s31/include/soc/soc_caps.h` has
`SOC_CPU_HAS_ZC_EXTENSIONS`, `SOC_CPU_HAS_FPU`, `SOC_CPU_HAS_HWLOOP`, `SOC_CPU_HAS_PIE`;
`components/soc/project_include.cmake` builds S31 code for `rv32imafcb` plus
`_zcb_zcmt_zcmp`. ESP-IDF knows Zcmp faults on other Espressif cores
(`SOC_CPU_ZCMP_WORKAROUND`: "executing cm.push may re-enable interrupts even when
mstatus.mie = 0" on C5, C61, H4, P4; `SOC_CPU_ZCMP_PUSH_REVERSED`, `SOC_CPU_ZCMP_POPRET_ISSUE`
on the same four). The S31 sets none of the three.

**On the board** (`tools/isa/`, `tools/isa/build.sh <out>` builds a static `s31isatest`):
one assembly function per instruction (`isa-ops.S`, `zcmp-ops.S`), compared with plain C
compiled for rv32imac (`s31isatest.c`; `build.sh` fails if the reference uses any
instruction under test, if an instruction is missing, or if a `c.*`/`cm.*` form is not
2 bytes), plus compiler-generated uses (`isa-cgen.c`, built with the extensions; `build.sh`
checks that GCC emitted them). Edge values and random pairs; Zcmp checks the exact stack
layout of `cm.push` for five register lists and two stack adjustments (s11 at sp-4 down to
ra lowest, the Zcmp 1.0 order, not the reversed order of the C5/P4 fault), that `cm.pop`
restores exactly the listed registers, `cm.popret` and `cm.popretz` return (popretz with
a0 = 0), `cm.mvsa01`/`cm.mva01s` for two register pairs. Then the same from a SIGALRM
handler every 2 ms while the main thread runs, then four threads, two pinned to each CPU
with `sched_setaffinity`, for 10 s.

Instructions: sh1add sh2add sh3add; andn orn xnor min minu max maxu rol ror rori clz ctz
cpop sext.b sext.h zext.h orc.b rev8; bclr bclri bset bseti binv binvi bext bexti; c.lbu
c.lhu c.lh c.sb c.sh c.zext.b c.sext.b c.zext.h c.sext.h c.not c.mul; cm.push cm.pop
cm.popret cm.popretz cm.mvsa01 cm.mva01s.

On kernel A (device tree without the extensions: the hardware executes them anyway):

```
main thread                  checks 180498, failures 0
main, interrupted            checks 10101210, failures 0
signal handler (843 runs)    checks 14932902, failures 0
thread 0 on CPU 0            checks 76626810, failures 0
                             rounds 3447, not on its CPU 0, context switches 1 voluntary 1238 involuntary
thread 1 on CPU 1            checks 77738310, failures 0
                             rounds 3497, not on its CPU 0, context switches 0 voluntary 1296 involuntary
thread 2 on CPU 0            checks 76582350, failures 0
                             rounds 3445, not on its CPU 0, context switches 1 voluntary 1236 involuntary
thread 3 on CPU 1            checks 77627160, failures 0
                             rounds 3492, not on its CPU 0, context switches 0 voluntary 1322 involuntary
PASS
c.lhu at +1    got 00003322 want 00003322 ok
c.lh at +3     got 00005544 want 00005544 ok
c.sh at +1     got 44beef11 want 44beef11 ok
lw at +1       got 55443322 want 55443322 ok
```

The same PASS on kernels B and C. The last four lines: misaligned Zcb halfword accesses
work (no signal, and the kernel's misaligned-access emulator, which does not decode Zcb,
was not involved).

## Toolchain

GCC 14.1.1 (`esp-linux-14.1.1_20260922`) accepts
`-march=rv32imac_zicsr_zifencei_zba_zbb_zbs_zcb_zcmp -mabi=ilp32`, and picks the same
multilib (`lib32/ilp32`) and sysroot as for rv32imac. Its assembler does not:

```
Error: rv32imac_zicsr_zifencei_zca_zcb_zcmp_zba_zbb_zbs: unknown prefixed ISA extension `zcmp'
Error: unrecognized opcode `cm.push {ra,s0-s4},-32'
```

GNU as 2.42.0.20240618 knows Zcb, not Zcmp. `s31isatest` therefore assembles
`zcmp-ops.S` with ESP-IDF's `riscv32-esp-elf-as` 2.47 (`-mno-arch-attr`, so that the musl
linker accepts the object). For the image Zcmp is out until the toolchain has a newer
binutils. Notes for then: GCC 14 emits `cm.push`/`cm.popret` only at `-Os` (seen in a test
function: at `-O2` only `cm.mvsa01`/`cm.mva01s`); the kernel is built `-Os`, user space
`-O2`. Zcmp excludes Zcd: there is no D in user space, but the kernel's assembler
`-march` is `rv32imafdcv...` (CONFIG_FPU), so Zcmp there also needs that changed. Linux
has no device tree binding and no hwprobe key for Zcmp or Zcmt; Zcmt needs its `jvt` CSR
switched per task, which Linux does not do.

## What the image uses

| Part | Built for | How |
|---|---|---|
| User space (busybox, CPython, OpenSSL, SQLite, dropbear, iw, libnl, zlib, libffi, the repository's tools) | `rv32imac_zicsr_zifencei_zba_zbb_zbs_zcb` | `GCC_TARGET_ARCH` on the make command line (below) |
| Device tree | declares `zba zbb zbs zca zcb` | kernel branch `esp32s31-zero/isa-ext`, commit `5a2af64aa` |
| Kernel code | `rv32imac_zicsr_zifencei` as before | `CONFIG_RISCV_ISA_EXTRA_MARCH` left empty |
| Kernel alternatives | Zbb versions of strlen, strcmp, strncmp, the bitops, checksums, patched in at boot | `CONFIG_RISCV_ISA_ZBB=y` (was already on), declared in the device tree |
| hwprobe, `/proc/cpuinfo` | `isa: rv32imac_zicsr_zifencei_zaamo_zalrsc_zca_zcb_zba_zbb_zbs` | device tree |
| musl (`libc.so`, `ld-musl`), libgcc_s, libatomic, libstdc++ | rv32imac, unchanged | prebuilt in Espressif's external toolchain; Buildroot copies them |
| Radio payload | unchanged (byte-identical object, sha256 `c9854a45...`) | `tools/radio-payload/build.sh` passes its own `-march=rv32imafc -mabi=ilp32f`; the ESP-IDF libraries are built by ESP-IDF with its own flags. Nothing needed |
| Boot chain | not written | |

**Why `GCC_TARGET_ARCH`.** Buildroot derives `-march` from `BR2_RISCV_ISA_*`, which knows
only I, M, A, F, D, C, V. `BR2_TARGET_OPTIMIZATION` is the documented way to add flags, but
the toolchain wrapper inserts it before its own `-march=rv32imac_zicsr_zifencei`
(`toolchain/toolchain-wrapper.c`, `BR_ARCH` comes after `BR_ADDITIONAL_CFLAGS`), and the
last `-march` wins. Seen with `BR2_DEBUG_WRAPPER=2`:

```
'-mabi=ilp32' '-fstack-protector-strong' '-Wl,--build-id=none' '-ffile-prefix-map=...'
'-march=rv32imac_zicsr_zifencei' '-fPIE' '-pie' ... <the package's own flags>
```

`GCC_TARGET_ARCH` (set in `arch/arch.mk.riscv`) feeds both the wrapper's `-march` and the
flags Buildroot uses to ask the external toolchain for its sysroot; a make command-line
variable overrides it. No package of this image reads it otherwise (valgrind, ffmpeg, dpdk,
libargon2 and gcc do; none is built). The wrapper keeps out of the way of anything that
passes its own `-march` (kernel, U-Boot, OpenSBI, the radio payload). It cannot be set from
a fragment, so `configs/radio-32m-isa.fragment` carries a line `# make: VAR=value` and
`scripts/build-radio-32m.sh` passes such lines on every make command line and prints them
in the manifest (as it does with `ESP_LINUX_BSP_VERSION`). A bare `make` in that output
would rebuild nothing with other flags, but a rebuilt wrapper would lose the setting: use
the script.

**What stays rv32imac.** musl's `memcpy`, `memset`, `strlen`, `malloc` and the rest, and
libgcc's soft-float and 64-bit division routines, are the prebuilt rv32imac code. They are
hot in this image: `s31bench` shows `malloc/free 64B` at 13.6 us and `memcpy 4K` at 9.2 us
on both images. Getting them built with the extensions means a Buildroot-built toolchain
(`BR2_TOOLCHAIN_BUILDROOT_MUSL`, GCC and musl from source) instead of Espressif's prebuilt
one; not tried. Compatibility is not affected: rv32imac code runs on these cores, and
nothing in the ABI changes (ilp32, soft-float).

## Kernel (Linux v6.18, branch `esp32s31-zero/flash-write` at `9da1a3838`)

- `-march` is built in `arch/riscv/Makefile` from Kconfig only: `rv32ima`, `fd` with
  CONFIG_FPU, `c`, `v`, `_zicsr_zifencei`, `_zacas`/`_zabha` when the toolchain has them;
  C files get it with F, D and V removed. No option adds Zba, Zbb, Zbs or Zcb: upstream
  uses them only through alternatives, so one kernel runs on every RV32/RV64 core.
- `CONFIG_RISCV_ISA_ZBB` (default y, on in A already): Zbb `strlen`/`strcmp`/`strncmp`,
  `__ffs`/`__fls`/`ffs`/`fls` and the checksum code, patched in at boot when the device
  tree lists `zbb`. `CONFIG_RISCV_ISA_ZBA` is only used by `runtime-const.h` for 64-bit
  constants (nothing on rv32); it was off in A, on now. `CONFIG_RISCV_ISA_ZBC` and
  `CONFIG_RISCV_ISA_ZBKB` are on but the device tree does not list zbc or zbkb (the
  datasheet says only "Zb extensions"; not tested). There is no Kconfig option for Zbs or
  Zcb; the kernel knows `zcb` (`cpufeature.c`) for hwprobe only. Alternatives need a
  non-XIP kernel: this one is.
- Branch `esp32s31-zero/isa-ext` (local, not pushed), on `9da1a3838`:
  - `5a2af64aa riscv: dts: esp32s31: declare Zba, Zbb, Zbs and Zcb`: `riscv,isa` and
    `riscv,isa-extensions` of both CPU nodes in `esp32s31.dtsi` (all S31 boards); a comment
    names F, Zcmp, Zcmt, Xesploop and Xespv, which have no binding or are not used.
  - `ef154f845 riscv: CONFIG_RISCV_ISA_EXTRA_MARCH`: a string appended to `-march` for the
    whole kernel. Empty by default; measured with `_zba_zbb_zbs_zcb` (variant B, below) and
    left empty in the image.
- `board/radio/linux-isa-ext.fragment`: `CONFIG_RISCV_ISA_ZBA=y`, `CONFIG_RISCV_ISA_ZBB=y`.
- Guard: `scripts/atomic-edge-scan.py --page 0x400000` passes (C: 3760 atomic
  instructions, none within 18 bytes before a megapage boundary; B: 3761, none). `_etext`:
  A and C `0xc03f4082` (text 4,363,292 bytes), B `0xc03e8082` (4,313,076); all below 4 MiB.

## Code size (`.text`)

| Object | A (rv32imac) | B and C user space, B kernel | Change |
|---|---:|---:|---:|
| `vmlinux` (variant B; C equals A) | 4,141,186 | 4,092,034 | -1.19 % |
| `bin/busybox` | 527,548 | 518,764 | -1.67 % |
| `libpython3.12.so.1.0` | 1,832,758 | 1,818,540 | -0.78 % |
| `libcrypto.so.3` | 1,634,744 | 1,605,458 | -1.79 % |
| `rootfs.cramfs` | 14,974,976 | 14,909,440 | -0.44 % |

Instructions of the new extensions in variant B's `vmlinux`: 18,156 Zb, 11,850 Zcb; busybox
1,420 and 3,235; libpython 5,283 and 3,102. The saving is small because most code is
neither bit manipulation nor byte/halfword access, and Zcb's forms need registers x8 to
x15.

## A/B measurements

Same board, same spot, same access point, near-AP transmit cap and thermal guard on. One
"round" (`round.sh`, kept with the raw logs in the session scratch directory): 300 x
`/bin/true` (fork, exec, wait), `s31mm fork 300 / mmap 2000 / fault 2000 / getppid 20000 /
pipe 5000` (the image's own binary), `python3 -c pass` (after one warm-up) and
`python3 -c "import ssl, sqlite3, json"`, CoreMark 1.01 built twice with the same toolchain
(`-O2 -static`, rv32imac and with the extensions; both binaries run on every image),
`s31bench` lines, a TCP download of 8 MB and an upload of 4 MB with busybox `wget` against
`scripts/soak-server.py` on the workstation, and a 10 s passive BLE scan (`s31bt lescan
10`). Order of the passes: A, B, A, B, C, A, C (each pass three rounds after a fresh flash
and boot; 3 x 3 rounds of A in all). Median, then min..max; times in ms unless noted.

| Metric | A median (min..max), n=9 | C median (min..max), n=6 | C/A | B median (min..max), n=6 | B/A |
|---|---|---|---:|---|---:|
| 300 x `/bin/true` | 4504 (4460..4618) | 4461 (4435..4507) | 0.99 | 4540 (4499..4544) | 1.01 |
| fork, us/op | 3771 (3708..4069) | 3707 (3679..3761) | 0.98 | 3785 (3765..4016) | 1.00 |
| mmap+munmap, us/op | 169.3 (162.5..174.4) | 171.7 (167.1..179.2) | 1.01 | 190.4 (183.7..201.9) | 1.12 |
| page fault, us/op | 99.3 (91.3..119.1) | 98.2 (91.5..125.0) | 0.99 | 106.2 (99.9..111.1) | 1.07 |
| getppid, ns/op | 1276 (1219..1325) | 1273 (1244..1286) | 1.00 | 1288 (1215..1473) | 1.01 |
| pipe 64 B round trip, ns/op | 11605 (9672..13729) | 10666 (9585..11810) | 0.92 | 17744 (17549..18050) | **1.53** |
| `python3 -c pass` | 1084 (1056..1159) | 1041 (1018..1088) | **0.96** | 1057 (1035..1077) | 0.98 |
| import ssl, sqlite3, json | 3843 (3512..3931) | 3465 (3349..3836) | **0.90** | 3477 (3313..3786) | 0.90 |
| CoreMark, rv32imac binary, it/s | 874.1 (866.9..878.1) | 873.6 (865.0..876.9) | 1.00 | | |
| CoreMark, extensions binary, it/s | 909.3 (905.1..912.1) | 909.0 (904.2..912.9) | 1.00 | | |
| TCP download, Mbit/s | 35.4 (33.9..37.9) | 37.7 (36.1..38.3) | 1.06 | 37.3 (36.0..38.7) | 1.05 |
| TCP upload, Mbit/s | 19.1 (15.6..22.9) | 20.8 (17.8..22.6) | 1.09 | 21.9 (21.1..22.9) | 1.15 |
| BLE passive scan, reports/s | 53.5 (47..56), n=6 | 53.5 (51..57) | 1.00 | (not recorded) | |
| `s31bench` malloc/free 64 B, ns | 13560 (13054..13777) | 13231 (12733..13621) | 0.98 | 13741 | 1.01 |
| `s31bench` memcpy 4 KiB, ns | 9264 (9145..9737) | 9207 (9182..9935) | 0.99 | 9230 | 1.00 |
| die temperature at round end, mC | 58987 | 57233 | | 61838 | |

- **CoreMark** is the compiler's effect alone: the extensions binary is 4.0 % faster
  (909 against 874 it/s, spread under 1 %) on every image. The image does not change
  CoreMark (the binaries are static, the kernel is not involved).
- **Python**: import of ssl, sqlite3 and json 10 % faster with the new user space on
  either kernel (B and C alike), start 4 %. 4 of the 6 C import times and 5 of the 6 C
  start times are below the lowest of the 9 A values. That is code size and Zbb in
  libpython, libcrypto and libsqlite3.
- **Wi-Fi**: medians 6 and 9 % higher on C, ranges overlap; not shown beyond noise.
- **BLE scan rate**: the same. Passes B1, A2 and B2 have no BLE figure (`hci0` is down
  after a boot until `s31bt up`; `round.sh` did not do that yet; in A1 it was still up from
  earlier work).
- **Kernel paths** (fork, exec, mmap, faults, syscalls): unchanged on C, which runs A's
  kernel code with the Zbb alternatives patched in; pipe 8 % faster, inside A's spread.
- **Variant B** (whole kernel compiled with `_zba_zbb_zbs_zcb`): pipe 53 % slower, mmap
  12 %, faults 7 %, against 1.2 % less kernel text. See "Measured and rejected".

## Regression on the final image (variant C)

| Check | Result |
|---|---|
| Boot, join | 18 s from the watchdog reset to SSH; joined the stored network (`/run/s31wifi.status` "connected", from the image's settings) |
| 10 Wi-Fi scans | 11, 12, 13, 13, 13, 14, 17, 17, 17, 18 BSS |
| Bluetooth | `s31bt up` ok; passive `lescan 10`: 520 reports, 52 per second, 56 advertisers |
| `/data` | mounted rw (jffs2); `data-accept.sh files` (104 entries), `check` (102 files) ok, `clean` ok; `/data` holds `boots` and `ssh` as before |
| httpd | `/cgi-bin/status` 200 |
| SSH | dropbear with the host key of `/data`, key login |
| Python | `import ssl, sqlite3, json, zlib, ctypes, hashlib`: OpenSSL 3.4.1, SQLite 3.48.0, sha256 and crc32 correct |
| `s31isatest 10` | PASS |
| 30 min mixed load | `soak-mixed.sh <peer> 14 8 8` (third run, see "Measurement traps"): 44 cycles (pings 10/10 each, 22 passive BLE scans all with reports), 17 back-to-back 25 s BLE scans all ok, 42 rounds of hci0 down/up plus `scancycle 20` with 0 failed commands; 645 back-to-back traffic rounds (2 MB down, 531 kB up each), 0 failed; 1800 of 1800 pings to the gateway (slowest 3.4 s, during Wi-Fi scans, as on the pinned image); 35 `python3 -c pass` and Wi-Fi scans, 0 failed; 6540 processes from `execloop.sh`; no disconnect; die temperature at most 67.3 C, cooling state 0 |
| Kernel log | no Oops, BUG, WARNING, RCU stall, `Unable to handle`, tx timeout or JFFS2 message, in dmesg nor in the USB console log of the run. Present as on the pinned image: `regulatory.db` not found, the PHY's full calibration at boot, and `internal SRAM exhausted (1702 bytes asked)` under load (known, `docs/debugging/2026-12-12_wifi-throughput.md`) |

## Board state

The board runs variant C (`src/out-radio-32m-isa`, manifest of 2026-12-16 01:24:35 UTC
`SOURCE_DATE_EPOCH`, kernel FIT sha256 `a1947fa5...`, root filesystem `23815589...`, device
tree `1ca23e26...`). Copies with `RESTORE.txt`: `src/known-good-32m-isa-1/`. Back to the
pinned rv32imac image: `src/known-good-32m-pinned-1/RESTORE.txt`. `/data` was never
reformatted; it kept its host key and boot counter across the 9 writes of this work (6 of
all three slots, 1 of the device tree, 2 of a kernel FIT), and was remounted read only
before each one.

## Atomic instructions before a page boundary

The chip fault of `docs/debugging/2026-12-12_nonxip-radio-kernel-hangs.md` (an AMO or
LR/SC 4 to 16 bytes before a 4 KiB boundary whose next page is not in the TLB is not
atomic) depends on where code lands, and smaller code moves it.

Kernel: see above, no megapage boundary is exposed (C's kernel code equals A's).

User space, `scripts/atomic-edge-scan.py --page 4096` over every ELF file of the target
tree (82 files, 937 atomic instructions in both):

```
A (pinned)                              B and C (extensions)
libatomic.so.1.2.0  __atomic_or_fetch_1   2   same (prebuilt)
libc.so / ld-musl   pthread_barrier_wait  16, 8  same (prebuilt)
libc.so / ld-musl   __pthread_once_full   10, 2  same (prebuilt)
libcrypto.so.3      BIO_free              4   (moved away)
libcrypto.so.3      EVP_KEM_up_ref        2   (moved away)
                                              libcrypto.so.3 amoadd.w.rl, 16 bytes,
                                              near OSSL_PROVIDER_get0_default_search_path
```

(musl's `libc.so` and `ld-musl-riscv32-sf.so.1` are one file and counted twice by the
scan.) 11 exposed places before, 10 after: the prebuilt ones stay where they were,
libcrypto's two moved away and a third came in. The function name next to the libcrypto
hit is the nearest exported symbol of a stripped library, not necessarily the function the
instruction belongs to. Exposure of user space is open as before.

## Measured and REJECTED (do not retry)

- **"Compile the whole kernel for the extensions" (variant B,
  `CONFIG_RISCV_ISA_EXTRA_MARCH="_zba_zbb_zbs_zcb"`).** 1.2 % less kernel text, and slower:
  pipe round trip 17.7 us against 11.6 (6 rounds each, ranges 17.5..18.1 and 9.7..13.7),
  mmap 190 against 169 us, faults 106 against 99. Separated with two kernel FITs packed by
  hand (`gen_fit_kernel.sh` of esp-linux-bsp; the device tree is inside the FIT) and the
  same static `s31mm` binary on the same B root filesystem, three runs each:

  | Kernel code | Device tree | pipe, us/op | mmap, us/op |
  |---|---|---|---|
  | A (rv32imac) | A (no extensions) | 11.4 to 11.6 | 167 to 172 |
  | B (extensions) | B (extensions) | 17.8 to 18.7 | 179 to 184 |
  | B (extensions) | A (no alternatives) | 21.0 to 21.3 | 172 to 180 |
  | A (rv32imac) | B (alternatives) | 9.4 to 9.6 | 176 to 182 |

  So the slowdown comes with the compiled kernel code, not with the alternatives, and the
  alternatives alone make the pipe faster. Why code that is 1.2 % smaller is slower on the
  pipe path is not determined (a different layout of the hot code in a 2-way 32 KB
  instruction cache is a guess, not measured).

## Measurement traps

- **`soak-mixed.sh` stalls when nobody reads the USB console.** It writes every line to
  `/dev/ttyGS1` as well, and the console driver has flow control since `88f056be9`: with
  no host reading the port the writers block. The first 30-minute run stopped all load
  after 3.5 minutes (log silent from t 530 to 850, board otherwise fine, processes asleep
  with `ttyGS1` open) and went on the moment `scripts/serial-log.py` opened the port. That
  run was stopped and the soak started again with the logger running. Run the soak with
  the console logger, as the earlier soaks did.
- **Stopping a soak during a BLE scan leaves the controller scanning.** The stalled run was
  stopped with SIGTERM while `s31bt lescan 25` ran; `s31bt` has no signal handler, so scan
  enable stayed on, and every later scan failed with `le set extended scan parameters
  (0x2041): status 0x0c` (Command Disallowed) until `s31bt down; s31bt up`. In the second
  run all 265 scans of phases a and b1 failed for that reason, while the 43 rounds of phase
  b2 (which do down/up first) passed. Reproduced on purpose: `s31bt lescan 20 &`, kill it
  after 3 s, `s31bt lescan 3` gives status 0x0c, down/up clears it. Not related to the ISA
  change; the third run started with a clean controller.
- **busybox `wget --post-file` stops at the first NUL byte** of the file: a 2 MB upload of
  random bytes sent 72 bytes and "measured" 130 Mbit/s. The upload file is base64 text.
- **The device tree in flash at `0x300000` is not the one this kernel boots with.** The
  non-XIP kernel FIT carries its own device tree (`fdt-1`, loaded at `0x50f00000`). Writing
  A's device tree to `0x300000` under kernel B changed nothing (`/proc/cpuinfo` still
  listed zba); the crossover had to be done with repacked FITs.
- **`hci0` is down after every boot** until `s31bt up`; a scan then prints no rate. Passes B1,
  A2 and B2 have no BLE figure for that reason.
- Wi-Fi rates are far above the 9 Mbit/s of the XIP records
  (`docs/debugging/2026-12-12_wifi-throughput.md`): this is the non-XIP kernel; compare only
  within this table.
- `s31bench`'s "spin" line (9 against 6 ns) is the benchmark binary compiled differently,
  not the image: ignore it.

## Not verified

- Zcmp in compiled code (only hand-written `cm.*` in `s31isatest`): no compiler output was
  run. Zcmt, F, Xesploop, Xespv were not tested.
- Whether Zbc or Zbkb exist ("Zb extensions" in the datasheet is not specific).
- The ESP32-S31 errata document; behaviour of later chip revisions.
- The variant B pipe and mmap slowdown is measured, not explained.
- A user space whose musl and libgcc are built with the extensions (needs a Buildroot-built
  toolchain).
- Power or temperature effect: round-end temperatures differ by 2 to 3 C between passes,
  within the spread of earlier records; not a measurement.
- Longer soak than 30 minutes, and the first-boot behaviour of an image with a fresh
  `/data`.

## Files

- `tools/isa/`: `s31isatest.c`, `isa-ops.S`, `zcmp-ops.S`, `isa-cgen.c`, `build.sh`.
- `configs/radio-32m-isa.fragment`, `board/radio/linux-isa-ext.fragment`.
- `scripts/build-radio-32m.sh`: `S31_FRAGMENT` (several fragments), `# make:` lines, the
  kernel option check over every kernel fragment of this repository.
- Build: `S31_FRAGMENT="configs/radio-32m-nonxip.fragment configs/radio-32m-isa.fragment"
  BR_OUT=out-radio-32m-isa scripts/build-radio-32m.sh` (output 8.6 GB).
- Kernel: local branch `esp32s31-zero/isa-ext` (`5a2af64aa`, `ef154f845`); the fragment
  takes it from the local clone (`$(TOPDIR)/../linux`). Before this image can be the
  pinned one, the branch must be pushed and the URL set back to the fork.
