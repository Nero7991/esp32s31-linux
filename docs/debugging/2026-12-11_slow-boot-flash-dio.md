# Slow boot on the ESP32-S31-Zero: flash stuck in DIO (2026-12-11)

## The question

"Investigate the slow boot." On a Waveshare ESP32-S31-Zero N32R32 (ESP32-S31NRV32 rev v0.0,
32 MB flash JEDEC `c8 40 19`, 32 MB PSRAM) running the hello-python image (linux `122cae9` plus
the USB console patch, u-boot `f3763a5`, opensbi `0a3ea69`), `/sbin/init` started 7.3 s into
the kernel log and the Python greeting came about 20 s after reset. Espressif's article gives
1.8 s from kernel entry to init and a prompt at 8.5 s.

## The answer

The SPL could not set the flash chip's Quad Enable bit, so it logged "QE set failed, staying
DIO" on UART0 (which we cannot see) and left the memory-mapped flash read path in DIO at
40 MHz, 5.8 MB/s. The kernel and the cramfs userspace both execute in place from flash, so
everything ran about 4x slow. This flash ignores the two-byte WRSR (`0x01`) the ROM helper
sends; writing status register 2 on its own with WRSR2 (`0x31`) works. Fixed in our u-boot
fork, commit `0144404e`: init now starts at 2.7 s.

## Procedure

1. Pull the full `dmesg` over the USB console and list gaps between timestamps. Isolates one
   slow driver from uniform slowness. Result: no single gap, everything stretched.
2. Time primitive workloads from the shell (`time sh -c` loops, `dd`, `md5sum`). Separates
   kernel-only work from userspace. Result: both slow.
3. Read the SPL sources (`board/espressif/esp32s31/spl_clk.c`, `spl_flash.c`, `spl_psram.c`)
   for what the boot chain is supposed to configure and the register values that prove it.
4. Add a temporary kernel `late_initcall` probe (branch `esp32s31-zero/debug-bootprobe` in our
   linux fork) that prints those registers and times: a 4M-iteration two-instruction spin
   (CPU clock, cache hot), PSRAM memset/memcpy/read (PSRAM bandwidth), and a 1 MiB read of
   mapped flash (flash bandwidth). Each timing controls for the others: the spin touches no
   memory, the PSRAM tests touch no flash.
5. Compare registers against the SPL's intended values. Only the flash ones were off.
6. Read the flash status register with esptool: QE clear.
7. Set QE with `esptool write-flash-status --bytes 2 --non-volatile 0x0200` and reboot with the
   unmodified SPL. Isolates "QE not set" as the only cause, with no code change.
8. Patch the SPL, then A/B/A on the same kernel: stock SPL with QE clear, fixed SPL, stock SPL.

## Evidence

Full probe output: `docs/logs/2026-12-11_hw-bootprobe-dio-vs-qio.txt`.

| Measurement | QE clear (stock SPL) | QE set |
|---|---|---|
| `flash_ctrl0` (0x20587064) | `00000181` (XTAL, /1) | `00000ba1` (BBPLL/6 = 80 MHz) |
| `spi0_user2` read command | `0xbb` (DIO) | `0xeb` (QIO) |
| 1 MiB mapped flash read | 182102 us (5.8 MB/s) | 41453 us (25 MB/s) |
| spin, 4M iterations | 31996 us | 26088 us |
| PSRAM memset 2 MiB | 52156 us | 34865 us |
| PSRAM read 2 MiB | 40414 us | 26977 us |
| `Run /sbin/init` | 7.29 s | 2.67 s |
| `random: crng init done` | 14.65 s | 4.77 s |

Clock registers were correct in both cases: `soc_clk_sel=1` (CPLL), `lp_cpll_div=0x81`
(40 MHz x 8 = 320 MHz), cpu/mem/sys/apb dividers 0/1/2/1, `psram_sram_clk=0x00030103`
(MPLL 500 / 4 = 125 MHz).

A/B/A with the same probe kernel, only the SPL at 0x2000 changed:

```
== stock SPL, QE clear
bootprobe: reg 20587064 flash_ctrl0 = 00000181
bootprobe: flash read 1 MiB in 183985 us
[    7.676703] Run /sbin/init as init process
== fixed SPL
bootprobe: reg 20587064 flash_ctrl0 = 00000ba1
bootprobe: flash read 1 MiB in 40904 us
[    2.673660] Run /sbin/init as init process
== stock SPL again (QE is non-volatile, so it stays fast)
bootprobe: flash read 1 MiB in 40893 us
[    2.687347] Run /sbin/init as init process
```

Shell timings before the fix, for comparison later: 200000-iteration `while` loop 97 s;
10000-iteration `for` loop with `:` 1.68 s user; `dd bs=1 count=100000` zero to null 3.7 s;
`dd bs=1M count=64` 2.1 s; 20 MB through `md5sum` 8.3 s user.

## Measured and REJECTED (do not retry)

- "CPU still on the 40 MHz crystal." Rejected: `soc_clk_sel=1`, `lp_cpll_div=0x81`, and the spin
  loop runs 8M instructions in 32 ms (250 M instructions/s).
- "Caches disabled." Rejected: `l1_icache_ctrl` and `l1_dcache_ctrl` read 0 (no bus shut).
- "PSRAM misconfigured for the 32 MB part." Rejected as the cause: clock registers match the
  SPL's 125 MHz setting and bandwidth is 40 to 50 MB/s in the slow case. (PSRAM timings also
  improved about 1.5x after the fix, because the test code itself runs from flash.)
- "One driver stalls the boot." Rejected: largest single kernel gap was 1.1 s, and the gaps
  shrank uniformly after the fix.
- "Userspace instructions trapped and emulated in firmware." Considered when a shell loop
  looked 100x too slow; not needed to explain the numbers once flash bandwidth was measured.
  Not separately tested.

## Measurement traps hit

- `devmem` from userspace returns 0 for every peripheral register on hardware (it returned
  real values in the emulator). Do not use it; read registers from kernel context.
- esptool 5.7.0 `read-flash-status` on the S31 returns inconsistent values (`0x0200`,
  `0x2000`, `0x4000200`, `0xc80000200200` for the same or adjacent states) and
  `write-flash-status` to clear QE appeared to fail on read-back but had worked. Trust the
  SPL's behaviour (`flash_ctrl0` after boot), not esptool's read-back.
- A first "verification" of the SPL fix was invalid: QE was still set from the manual esptool
  write, so the stock SPL would have been fast too. Hence the A/B/A run.
- The first probe build failed to link (`__udivdi3`, 64-bit division on rv32) and the old
  `xipImage` was flashed without noticing; the missing `bootprobe` lines gave it away.
- A probe line "psram re-read 64 KiB in 8 us" is meaningless: the compiler dropped the loop.
- No debugfs in this kernel, so `clk_summary` and regmap dumps are unavailable.

## Open, not yet answered

- Whether the existing `s31_flash_cmd()` in the SPL (which writes `SPI1_USER = 0`) really
  sends its reset commands. The new helper sets `USR_COMMAND` explicitly.
- How our 2.7 s compares with Espressif's reference board in like-for-like terms; the article
  quotes 1.8 s from kernel entry to init, and our log timestamps start slightly differently.
- Whether 120 MHz flash or a faster PSRAM mode is available on this board.
- **Userspace still looks slow after the fix.** Re-run on the final image (init at 2.38 s):

  | Workload | Before | After |
  |---|---|---|
  | `while` loop with `$((i+1))`, 10000 iterations | 5.09 s | 2.46 s |
  | `for i in $(seq 10000); do :; done` | 1.68 s user | 0.98 s user |
  | `dd bs=1 count=100000` zero to null | 3.73 s | 1.68 s |
  | 20 MB `head -c | md5sum` | 8.26 s user | 3.83 s user |

  About 100 us per no-op shell iteration is roughly 30000 CPU cycles at 320 MHz, far more
  than an interpreter loop should need. Not explained by this fix. Untested candidates:
  instruction cache misses on code executing in place from flash (25 MB/s), TLB refill cost
  for 4 KiB user pages, or trap-and-emulate in firmware. The article's CoreMark figure
  (788.76 iterations/s) is the reference to reproduce next; it is a small-footprint benchmark.
  Log: `docs/logs/2026-12-11_hw-boot-after-qe-fix.txt`.

## CORRECTION (2026-12-11, later)

The open item "userspace still looks slow after the fix" is answered in
`2026-12-11_userspace-slow-xip-icache.md`: long kernel code paths refetch code from flash
through a 32 KB instruction cache. The "trap-and-emulate" and "TLB refill" candidates listed
above were measured there and rejected.
