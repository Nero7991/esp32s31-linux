# Userspace still slow after the flash fix: kernel text fetched from flash (2026-12-11)

## The question

"Investigate why userspace is still slow." Waveshare ESP32-S31-Zero N32R32, hello-python image
from our forks (linux `0f36d6c5`, u-boot `0144404e`, opensbi `0a3ea69`), flash in QIO 80 MHz
(`2026-12-11_slow-boot-flash-dio.md` already fixed). Symptoms: a no-op shell loop costs about
100 us per iteration; `while` loop with `$((i+1))`, 10000 iterations, 2.46 s.

## The answer

Plain computation is at full speed. What is slow is every operation that runs a long kernel
code path: `mmap`+`munmap` 0.8 ms, a page fault 0.13 ms, `fork` 12 ms, `exec` 37 ms. The
kernel executes in place from flash and each core has a 32 KB instruction cache (TRM 5.3.3.2),
so those paths keep refetching code from flash at about 25 MB/s. Running the same kernel from
PSRAM instead (non-XIP) makes them 3x to 5x faster with nothing else changed. They are still
slow in absolute terms, because PSRAM is also a slow backing store for a 32 KB cache. This is
the evidence-backed explanation, not a counter-level proof: the chip's cache miss counters
read 0 on this silicon.

No fix is committed. The candidate fix is to ship a non-XIP kernel (see "Open").

## Procedure

1. `s31bench` (userspace, static): separates raw CPU speed, aligned and misaligned access,
   cache-resident and cache-missing memory access, division, atomics, syscalls and libc calls.
   Each line isolates one mechanism; the spin loop touches no memory and is the CPU control.
2. `s31bench2`: malloc with and without a pinned allocation (isolates allocator bouncing to
   `mmap`), `mmap`/`munmap` with and without touching the page, first-touch page faults,
   `fork`, `exec`, pipes, with `getrusage` fault counts.
3. Same run with `cpu1` offline: isolates cross-CPU IPIs (remote TLB flush).
4. Kernel instrumentation: per-function call counts and time of the vendor SBI cache ecalls
   (`/proc/s31cache`), and boot-time timings of TLB flush, SBI ecall, `fence.i`, icache sync,
   `clear_page`, page and slab allocation.
5. Tick profiler (`CONFIG_PROFILING`, `profile=6` via `CONFIG_CMDLINE_EXTEND`), `/proc/profile`
   dumped with `hexdump` on the target and mapped with `System.map` on the host.
6. A/B: the same kernel commit built non-XIP (text in PSRAM, FIT image), same cramfs-on-flash
   root, same benchmarks. Only where kernel text lives changes.
7. Hardware cache counters (`CACHE_L1_*_ACS_{HIT,MISS}_CNT`, enable at `0x2C000180`).

Sources: `tools/bench/`. Raw numbers: `docs/logs/2026-12-11_hw-userspace-benchmarks.txt`.

## Evidence

Userspace primitives (XIP kernel):

```
spin (2 insn)              20000000 ops  195461 us       9 ns/op     3 cycles at 320 MHz
aligned load L1             4000000 ops   65823 us      16 ns/op
misaligned load L1            40000 ops     896 us      22 ns/op     not trapped
seq read 4MB (word)         1048576 ops   53179 us      50 ns/op     80 MB/s from PSRAM
random read 4MB              200000 ops  149274 us     746 ns/op     data cache miss
syscall getppid              100000 ops  144106 us    1441 ns/op
malloc/free 64B              200000 ops 5556040 us   27780 ns/op     outlier, see below
```

Kernel-path operations, XIP against non-XIP, per operation:

| Operation | XIP (flash) | Non-XIP (PSRAM) | Ratio |
|---|---|---|---|
| `mmap`+`munmap` 4K, untouched | 809 us | 231 us | 3.5 |
| `mmap`+touch+`munmap` | 1635 us | 486 us | 3.4 |
| first-touch page fault | 126 us | 94 us | 1.3 |
| `fork`+exit+wait | 11.5 ms | 3.8 ms | 3.0 |
| `vfork`+`exec /bin/true` | 36 ms | 14.7 ms | 2.5 |
| malloc/free 16 B (fresh heap) | 33 us | 14.7 us | 2.3 |
| pipe write+read 64 B | 11 us | 12.5 us | 0.9 |
| `getppid` | 1.47 us | 1.26 us | 1.2 |

Short paths (pipe, `getppid`) do not change: they fit in the instruction cache either way.

Kernel primitives, hot loop, XIP:

```
sbi ecall (get spec version)   2441 ns/op
local_flush_tlb_all             282 ns/op
icache_sync_range 4K          12850 ns/op
icache_sync_all              170565 ns/op
clear_page                     3757 ns/op
alloc_page+free                3882 ns/op
kmalloc(128)+kfree             8515 ns/op
ktime_get_ns                   1549 ns/op
```

`malloc`: musl's allocator returns an empty group to the kernel, so a lone malloc/free pair
turns into `mmap`/`munmap` and page faults. With one allocation of the same size kept alive
it costs 0.9 to 1.5 us. That is why the shell loop is slow.

Tick profile of the `mmap` workloads (XIP): no hot spot. Largest non-idle entries out of about
15000 busy samples: `_raw_write_lock_irqsave` 965, `__pi_memset` 577, `call_rcu` 496,
`do_trap_ecall_u` 443, then dozens of functions with 50 to 300 samples each (maple tree, VMA,
slab, RCU, rmap).

## Measured and REJECTED (do not retry)

- "CPU clock is low." Spin loop: 3 cycles per iteration at 320 MHz.
- "Misaligned accesses trap to firmware." 22 ns against 16 ns aligned.
- "Cross-CPU TLB-flush IPIs." With `cpu1` offline `mmap`+`munmap` was 954 us (2 CPUs: 683 to
  809 us). No improvement.
- "TLB flush is slow." 282 ns for a full local flush.
- "Vendor SBI cache-flush ecalls on every mapping." 9 `icache_sync_range` calls (1.7 ms total)
  during the whole `s31bench2` run; `icache_sync_all` 0 calls.
- "Page clearing in PSRAM dominates page faults." `clear_page` is 3.8 us of a 126 us fault.
- "One slow kernel function." The profile is flat.
- "LR/SC or AMO emulated." Atomic add 65 ns.

## Measurement traps hit

- `CACHE_L1_*_ACS_HIT/MISS_CNT` read 0 for every bus on chip revision v0.0, with the enable
  bits set and reading back (`ctrl=0x000000ff`, `clkgate=1`, `date=0x02503310`). Do not rely
  on them.
- `sbrk()` in musl only supports `sbrk(0)`, so the "brk grow+shrink" line (200 ns) measures
  nothing.
- A probe line timing a loop whose result is unused measures nothing (compiler removes it).
- `make linux-rebuild` blocks forever on a Kconfig prompt when new symbols appear and stdin is
  a terminal. Run `make olddefconfig` in the kernel build dir first and give make `</dev/null`.
  One run sat for 50 minutes and then the script flashed stale images.
- A command chain using `;` after a failed build flashed the previous kernel twice. Chain with
  `&&` and check for the new log lines.
- After `esptool --after watchdog-reset` the board once stayed silent until reset again.
- Sending a file through the USB console as base64 lost data (the here-document ended early).
  The console's receive path drops bytes under sustained input. Files go in via the rootfs.
- Espressif's `espressif_esp32s31_function_core_board_nonxip_defconfig` does not boot to a
  shell from the published sources: its kernel fragment needs `CONFIG_SPI_ESP_MSPI` and a
  flash device tree node that are not in `espressif/linux` at `122cae9`, so `mtd:rootfs` is
  missing and the kernel panics. The A/B test used a non-XIP kernel with an `mtd-rom` cramfs
  root added by hand (node at `0x40700000`, forced command line).
- The host's CMake 4 rejects Buildroot's `host-lzo`; `CMAKE_POLICY_VERSION_MINIMUM=3.5`.

## Open, not yet answered

- Make non-XIP the default: needs the rootfs mapping done properly (device tree node and
  bootargs in our forks), and costs about 2.4 MB of RAM for kernel text. Enabling the full
  32 MB of PSRAM first would make that cost irrelevant.
- Remaining slowness with text in PSRAM (231 us `mmap`+`munmap`). Candidates: instruction
  cache still too small for the path, with PSRAM at 125 MHz as backing store; data cache
  (64 KB, shared by both cores) misses on kernel data; `CONFIG_SLUB_TINY` and
  `CC_OPTIMIZE_FOR_SIZE`; `ktime_get_ns` at 1.5 us. None measured separately.
- Whether PSRAM can run faster than 125 MHz on this board.
- CoreMark has not been run for comparison with the article's 788.76 iterations/s.
- The USB console receive data loss.
