# The non-XIP radio kernel hangs under fork/exec (2026-12-12)

**Status: not root-caused.** This file records the isolation that was done, so that the next
attempt starts where this one stopped. The trigger is known and reproducible, the mechanism
is not.

**CORRECTION 2026-12-14: the status above is withdrawn. Root-caused and fixed, see
"2026-12-14: root cause" at the end of this file.** The identity windows are not the cause;
points 2 to 4 of "The answer" below and the first entry of "Open, not yet answered" are
withdrawn there. The text of 2026-12-12 is left as it was written.

## The question

"Run the radio kernel from PSRAM (non-XIP)." Waveshare ESP32-S31-Zero N32R32, chip revision
v0.0, 32 MB memory node, kernel branch `esp32s31-zero/radio-wip` at `010e56cfc`, built with
`configs/radio-nonxip-usb-console.fragment` (Image 5,363,976 bytes inside a FIT, copied by
U-Boot to `0x50000000`), same SPL, OpenSBI, U-Boot, device tree and cramfs as the XIP radio
image.

Symptoms, first image (kernel `#1 SMP Sat Dec 12 13:52:00`):

- it boots: U-Boot takes the FIT path, the kernel runs from PSRAM, the shell comes up;
- 3 of the first 10 boots died within 0.5 s of `Run /sbin/init`: one oops, two silent hangs;
- on a boot that survived, `i=0; while [ $i -lt 300 ]; do /bin/true; i=$((i+1)); done` never
  finished (3 of 3 tries). The console stops; sometimes an RCU stall report for CPU 1 follows
  30 s later.

The XIP kernel built from the same sources ran the same day for hours (benchmarks, 60 scans,
20 link cycles, soak).

## The answer

Not found. What is established:

1. A non-XIP kernel **without** the radio driver (`CONFIG_ESP32S31_RADIO=n`, everything else
   the same, 32 MB, text beyond 4 MiB or not) is stable: 6 boots with the exec loop and two
   minutes of two parallel exec loops, no failure.
2. With the radio driver linked in but **never run** (`s31r_init()` returns at once, so no
   radio task, no library call, no interrupt), the kernel still hangs in the exec loop. The
   only thing left of the driver then is the identity windows that
   `arch/riscv/mm/init.c` puts into `swapper_pg_dir` and `pgd_alloc()` copies into every page
   table.
3. Which windows, and how they are mapped, decides it (table below): writable megapage
   leaves over the peripheral ranges `0x20000000` and `0x20800000` are enough to hang the
   board; the same two windows read-only, execute-only, pointing at the mask ROM, or mapped
   with 4 KiB pages do not, and a fault trace shows that nothing ever reads or writes them.
4. That does not carry over to the complete driver: with the device windows (or all six)
   mapped with 4 KiB pages and the radio running, the exec loop hangs again.
5. In a hung state read over JTAG, CPU 0 spins in `do_raw_spin_lock()` on `systimer_lock`
   with interrupts off, holding ticket `0xa91f`, while the lock word it reads is
   `0xeb30eb30` (free, 16913 acquisitions later) and CPU 1 sits in `wfi`. CPU 0 was passed
   over: its ticket was served without it noticing, or its `amoadd.w` did not take effect.
   The two oopses seen were in the slab allocator (`__slab_alloc_node` from `vm_area_dup`)
   and in the maple tree (`mas_store_prealloc`), both under `mprotect` -> `__split_vma`.
   So kernel data or atomic operations go wrong; there is no faulting access to explain it.

The board runs the XIP kernel. The non-XIP variant stays buildable.

## Procedure

Each step isolates one thing. All on the board; the emulator boots every variant.

1. **Boot loop** (`bootloop.py` in the scratch directory; the method is `scripts/boot-time.py`
   plus a command): reset through esptool, log 10 s, `echo ALIVE-$((40+2))`, then the exec
   loop, 25 s to finish. Counts boots that reach a shell and loops that complete. Three to
   five resets per variant. Control: the same loop on the XIP kernel and on the no-radio
   non-XIP kernel.
2. **Is it the radio's activity?** `CONFIG_ESP32S31_RADIO_BT_HCI_DEFER=y` (no controller
   start at boot, Wi-Fi never started): still hangs. Not the radio's interrupts or tasks.
3. **Is it the kernel size or the entry code above 4 MiB?** No-radio kernel with ext4, XFS
   and F2FS added (`handle_exception` at `0xc0445480`, in the second megapage): stable.
4. **Is it the driver's init?** `s31r_init()` returning immediately: still hangs.
5. **Is it the identity windows?** Same, with the `#ifdef CONFIG_ESP32S31_RADIO` blocks in
   `init.c` and `pgalloc.h` disabled: stable. Then subsets and protections of the windows.
6. **Does anything touch the windows?** A `pr_err` in `handle_page_fault()` for addresses
   `0x20000000..0x20bfffff`, with the windows read-only and then execute-only (any store, or
   any load, would fault): zero faults in three boots with exec loops each.
7. **Is the page-table walker picking the wrong slot** (a walk for vmalloc `0xa0000000`
   landing on the window at `0x20000000`, which without a window would be a silently
   repaired vmalloc fault)? Trace of kernel faults at `>= 0xa0000000` and `< 0x40000000` with
   read-only windows: zero.
8. **Kernel text intact?** `s31memprobe sum 50000000 51e000` against the Image file: only
   the three pages of `fs/dcache.c` that hold runtime constants, the freed init pages and
   data differ.
9. **JTAG** on the hung board: OpenOCD `v0.12.0-esp32-20260831`,
   `board/esp32s31-builtin.cfg`, `adapter serial` set to the S31's serial so the other
   Espressif boards on the bus are not touched, `set ESP_RTOS none`, `set ESP_FLASH_SIZE 0`,
   then `halt`, `reg`, `mdw`, `step`, `resume`. It works while Linux owns the USB Serial/JTAG
   console (different USB interface). Halting disables the watchdogs (OpenOCD's halt handler).

## Evidence

Variants, all non-XIP with the 32 MB device tree, radio payload linked unless stated:

| Variant | Identity windows | Boots with a shell | Exec loops completed |
|---|---|---|---|
| radio, as designed (`#1`) | six megapages, radio running | 7 of 10 | 0 of 3 |
| Bluetooth start deferred | six megapages | 2 of 4 | 0 of 2 |
| no radio driver | none | 3 of 3 | 3 of 3, plus 2 min of two parallel loops |
| no radio driver, 5.6 MB kernel | none | 3 of 3 | 3 of 3 |
| init skipped | six megapages | 3 of 3 | 0 of 3 |
| init skipped | none | 3 of 3 | 3 of 3 |
| init skipped | `0x2f000000`, `0x2f800000` megapages | 3 of 3 | 3 of 3 |
| init skipped | `0x20000000`, `0x20400000`, `0x20800000` megapages | 3 of 3 | 1 of 3 |
| init skipped | `0x20400000` megapage | 3 of 3 | 3 of 3 |
| init skipped | `0x20000000`, `0x20800000` megapages, read-only | 12 of 12 (four builds) | 12 of 12 |
| init skipped | same, execute-only | 3 of 3 | 3 of 3, no fault traced |
| init skipped | same, writable, mapped to physical `0x2f800000` (ROM) | 3 of 3 | 3 of 3 |
| init skipped | same, writable, 4 KiB pages | 3 of 3 | 3 of 3 |
| radio running | device windows 4 KiB, SRAM and ROM megapages | 4 of 4 | 0 of 4 |
| radio running | all six windows 4 KiB | 2 of 4 | 0 of 2 |

First oops (radio as designed, 2.49 s after reset, addresses resolved with `System.map`):

```
Unable to handle kernel access to user memory without uaccess routines at virtual address 00000004
CPU: 1 UID: 0 PID: 46 Comm: mkdir Not tainted 6.18.0 #1 NONE
epc : c03eedb4 (mas_store_prealloc+0x54)  ra : c03eeda0
status: 00000120 badaddr: 00000004 cause: 0000000d
vma_complete+0xa8 <- __split_vma+0x104 <- vma_modify+0x232 <- vma_modify_flags+0x50
<- mprotect_fixup+0x8e <- do_mprotect_pkey+0x1e0 <- do_trap_ecall_u <- handle_exception
```

Second oops (all windows 4 KiB, radio running, 2.59 s):

```
Unable to handle kernel access to user memory without uaccess routines at virtual address 00000000
CPU: 0 UID: 0 PID: 41 Comm: sh Not tainted 6.18.0 #17 NONE
epc : c009c32e (__slab_alloc_node+0xc6)  badaddr: 00000000 cause: 0000000d
slab_alloc_node <- kmem_cache_alloc_noprof <- vm_area_dup+0x18 <- __split_vma+0x2e
<- vma_modify+0x232 <- vma_modify_flags <- mprotect_fixup <- do_mprotect_pkey
[   23.600192] rcu: INFO: rcu_sched detected stalls on CPUs/tasks:
[   23.602243] rcu:     1-...!: (0 ticks this GP) idle=0f4c/1/0x40000000 softirq=90/90 fqs=0
[   33.619001] rcu:     Possible timer handling issue on cpu=1 timer-softirq=49
```

JTAG, hung board (device windows 4 KiB, radio running), three halts 0.5 s apart gave the same
program counters; then single steps on CPU 0:

```
cpu0: pc c004000c (do_raw_spin_lock+0x44)  ra c0400aee (_raw_spin_lock_irqsave+0x12)
      priv 1  sstatus 00000120  a0 = a5 = c051eac8 (systimer_lock)
      a3 0000a91f (its ticket)  a4 eb30eb30 (the word it just loaded)
      after 6 steps: pc back in the loop, a3 0000a91f, a4 eb30eb30
cpu1: pc c03fb61c (arch_cpu_idle+0x8, after wfi)  ra default_idle_call  mie 0 mip 0
memory at c051eac8 read through the debugger: a91ca91c 0000000a
```

The word CPU 0 loads (`0xeb30eb30`) is the cache's current content; the debugger's value
(`0xa91ca91c`) is older and is taken to be what the PSRAM die holds behind a dirty cache
line. That reading was not verified.

Text check on a healthy boot of the first image: `1309 pages compared, 88 differ`:
`500b6000..500b8fff` (3 pages, `fs/dcache.c`: `__d_lookup_rcu` and neighbours, runtime
constants patched at boot), `50402000..50432fff` (init, freed), and pages of
`.data..ro_after_init`, `.data` and `.bss`.

## Measured and REJECTED (do not retry)

- **"The radio's interrupts or tasks corrupt something."** Hangs with the Bluetooth start
  deferred and with `s31r_init()` skipped entirely.
- **"U-Boot's copy across `0x50300000` and `0x50400000` damages the kernel"** (the plan's
  open item D.6). The text compares equal to the Image file after boot, and the no-radio
  kernel of 4.4 and 5.6 MB, which is copied across the same addresses, is stable.
- **"Kernel text above 4 MiB, or the trap entry code in the second megapage."** The 5.6 MB
  no-radio kernel has `handle_exception` at `0xc0445480` and is stable.
- **"Code runs from freed init memory"** (init text is only freed in a non-XIP kernel). The
  payload has no init sections (`objdump -h`: `.text .rodata .data .bss`), the driver's only
  `__init` function is `s31r_init`, and the hang remains with it reduced to `return 0`.
- **"The payload overrides a weak kernel symbol"** (`memcpy`, `memset`). `nm`: the payload
  exports 32 symbols, none of them among the 467 weak symbols of `vmlinux.a`.
- **"Something writes or reads through the windows by mistake"** (a stray pointer, a user
  access that normally returns `-EFAULT`). Read-only and execute-only windows: no fault at
  all in `0x20000000..0x20bfffff`.
- **"The page-table walker lands on the window slot instead of the vmalloc slot."** No
  kernel fault at vmalloc addresses with read-only windows in the way.
- **"Megapages over device memory are the problem, 4 KiB pages fix it."** True with the
  driver's init skipped (3 of 3), false with the radio running (0 of 4, and 0 of 2 with all
  six windows at 4 KiB). A kernel commit that mapped the device windows with 4 KiB pages
  was made on this evidence and removed again.
- **"User mappings collide with the windows."** `/proc/self/maps`: busybox at `0x690...`,
  the loader at `0x956...`, the stack at `0x9d...`.
- **"32 MB of memory."** The XIP kernel with the same device tree passed every test
  (`docs/boot/2026-12-12_psram-32mb-and-nonxip-result.md`). Not tested the other way round:
  a non-XIP radio kernel with a 16 MB tree.

## Measurement traps

- **Three resets per variant.** The failing variants fail in at least two of three tries, so
  "3 of 3 pass" is evidence, not proof. The single-window result for `0x20400000` in
  particular rests on three tries.
- **A variant that passes with the driver's init skipped says nothing about the running
  driver.** The 4 KiB mapping looked like the fix for 20 minutes.
- `console-run.py` gives a command 1.5 s of silence before the next one; a hung board shows
  up as `write failed: Write timeout`, not as an error from the script.
- After a hang, the first esptool reset sometimes leaves the board silent (no output at
  all); a second reset brings it back. esptool always got into download mode on a hung
  kernel (the USB Serial/JTAG block answers by itself).
- `pgrep -f name` in a wait loop matches the shell that runs the loop.
- A debug `pr_err` limited to 40 lines was used up by ordinary user-access faults
  (`__clear_user` on pages not yet present) during boot, before the test started. Filter by
  address.
- `grep -c` on a binary Image prints nothing useful; use `strings | grep -c`.

## Open, not yet answered

- Why page-table entries that nothing uses change the behaviour of the kernel at all. The
  candidates that remain are in the hardware: how the CPU's TLB or page-table walker treats
  valid supervisor leaves in the user half when kernel text is fetched from PSRAM, or an
  interaction between instruction fetches and data cache write-backs on the one PSRAM
  controller that only shows with a particular timing.
- Whether `amoadd.w` and a 16-bit store by the other core to the same word (the ticket
  lock's lock and unlock) can lose an update on this silicon when the code runs from PSRAM.
  A two-thread user-space test with the same instruction pair would answer it without a
  kernel.
- What the debugger's memory read shows: the cache or the die.
- A non-XIP radio kernel with one CPU (`maxcpus=1` needs the radio tasks moved to CPU 0),
  and with the 16 MB device tree.
- Whether Espressif's newer silicon or OpenSBI behaves the same (chip revision v0.0 here).
- Next probes worth their cost: read `sstatus`, `satp` and the page-table entries of both
  harts at the hang over JTAG, break on the first inconsistent ticket (a hardware watchpoint
  on `systimer_lock`), and run the no-radio kernel with the windows mapped and a kernel
  thread that reads them, to separate "mapped" from "used".

---

# 2026-12-14: root cause

## The question

"Root-cause why the non-XIP radio kernel boots and then hangs under fork/exec, and fix it if
the cause allows." 2026-12-14, the same board (Waveshare ESP32-S31-Zero N32R32, chip revision
v0.0), now with the SPL that maps 32 MB of flash and the 32 MB layout root filesystem. Kernel
branch `esp32s31-zero/flash-32mb` at `6acb7230e`, built non-XIP in `src/out-radio-nonxip`,
packed into a FIT with the device tree of the 32 MB layout.

Symptom numbers of this day:

- the kernel of 2026-12-12 with the driver's init skipped (`var-noinit`), on today's boot
  chain and root filesystem: 1 of 3 exec loops completed (as then);
- the branch tip as configured (tickless idle): 3 of 3 boots with their exec loops, then
  over ssh a fourth loop and 1800 processes from three parallel loops, no failure;
- the same sources with the periodic tick configured (the configuration of 2026-12-12):
  4 of 4 boots dead before a prompt or within seconds of it.

## The answer

A fault of the CPU, exposed by where the linker happened to put one instruction.

1. **On this chip an atomic instruction is not atomic when it lies just before the end of a
   page and the page after it is not in the TLB.** An `amoadd.w` whose first byte is 4 to 16
   bytes before a 4 KiB boundary, or an `lr.w`/`sc.w` pair whose `sc.w` starts 2 to 12 bytes
   before it, loses a store that the other hart makes to the same word, whenever the
   instruction prefetch behind the atomic instruction has to walk the page table for the
   next page. Further away (20 bytes for the AMO, 14 for the `sc.w`), with the AMO itself
   across the boundary (2 bytes before it), or with the next page already translated, it is
   atomic. An instruction cache miss on the next page alone does no harm.
2. **The non-XIP kernel mapped its own text with 4 KiB pages** (on rv32 `best_map_size()`
   always returned `PAGE_SIZE`), so it has such a boundary every 4 KiB and about 16 of its
   3,900 atomic instructions sit in the exposed place in every build. Which ones depends on
   the layout. In the builds that hung, the one `amoadd.w` that takes every spinlock
   (`do_raw_spin_lock()` at `0xc003ffc8`, its `amoadd.w` at `0xc003fffa`, the next
   instruction straddling `0xc0040000`) was one of them. Two harts then got the same
   ticket, both held the lock, the lock word went out of step, and the next locker waited
   for a ticket that had already passed while the other hart went on using the lock. That
   is the "spinning on a free lock" of 2026-12-12; a lock held twice also explains the
   oopses in the slab allocator and the maple tree.
3. **The XIP kernel does not show it because its text is mapped with 4 MiB megapages**: the
   prefetch never needs a walk inside the text.
4. **Fix: map the linear mapping with megapages in the non-XIP kernel too** (kernel commit
   `bf1bb2c92` on `esp32s31-zero/nonxip-radio`). With the same layout that hung 4 of 4, it
   then passes 6 of 6, and the test of point 1 loses nothing.

The identity windows of the radio port have nothing to do with it (correction below). The
board now runs the non-XIP radio kernel.

## Procedure

In the order run. Scripts in the scratch directory unless a repository path is given; the
method is what matters.

1. **Rebuild and reproduce on today's tree.** `sync-kernel.sh` with `BR_OUT=out-radio-nonxip`,
   then `Image` plus the 32 MB layout device tree into a FIT (`gen_fit_kernel.sh`), kernel
   slot only. Reproducer: the boot loop of 2026-12-12 (reset, 10 s, `echo`, 300 x
   `/bin/true`, 25 s). Result: no hang. Control: the 2026-12-12 `var-noinit` Image on the
   same board state still hangs, so neither the new SPL nor the new root filesystem cured
   anything; the difference is in the kernel build.
2. **What differs between the builds?** `git log 010e56cfc..` touches only the driver, the
   linker script and device trees; the `.config` differs in the tick (`HZ_PERIODIC` then,
   `NO_HZ_IDLE` and `HIGH_RES_TIMERS` now) and the thermal options. Build the tip with the
   periodic tick: hangs at once. Isolates: a second configuration that fails, built from
   today's sources. (It does not show that the tick matters, see the traps.)
3. **JTAG on the hung board, both memory paths.** Registers of both harts, then the lock
   word read through the hart (`riscv set_mem_access progbuf`, physical address) and through
   the system bus (`sysbus`). Isolates what the CPU sees (the cache) from what the PSRAM die
   holds. Answers the open item "what the debugger's memory read shows".
4. **Single steps on the hung hart.** With the hart halted in the wait loop: set `pc` to the
   kernel's own `lw`, `amoadd.w` (with the addend register 0, so nothing changes) and `lr.w`
   on the lock word, step one instruction each, read the result; then step an `sfence.vma`
   and repeat. Isolates a lasting wrong view of the word (stale translation, AMO reading
   another copy) from a single wrong event in the past.
5. **Instrument the lock.** A check in `ticket_spin_lock()` that records implausible
   tickets into a buffer read over JTAG. Result: the kernel no longer hung. That was the
   hint that mattered: the failure follows the layout, not the configuration.
6. **Compare the address of `do_raw_spin_lock` over every build with a known outcome** (the
   `System.map` files of 2026-12-12 were still in the scratch directory). Isolates layout
   from everything else.
7. **A test of the instruction sequence alone** (`/proc/s31amo`, kernel branch
   `esp32s31-zero/debug-nonxip`, `CONFIG_S31_DEBUG_AMO_EDGE`): hart 0 runs the lock's three
   instructions (`c.lui`, `amoadd.w.aqrl`, `srli`) placed at a chosen distance before a page
   boundary 4000 times; hart 1 meanwhile adds 1 to the same word with an ordinary
   `amoadd.w`, or stores its lower half as the unlock does. The sum tells how many updates
   were lost. Before each call hart 0 does one of: nothing; `sfence.vma` for the next code
   page; `sfence.vma` for the data page; an instruction cache invalidation of the next code
   page (the SBI call the kernel uses). Controls: the same sequence in the middle of a page;
   one hart alone (first version of the test, no loss in any mode: the fault needs the other
   hart). Variants: distance 2 to 24 bytes, 4-byte or 2-byte instructions after the AMO, and
   an `lr.w`/`add`/`sc.w` loop.
8. **The same test with the kernel text under a megapage** (the fix applied). Isolates the
   page-table walk from the position in the page.
9. **A/B on the real symptom with identical text.** The periodic-tick build with only the
   `init.c` part of the fix (it is `__init` code, so every function of the normal text stays
   at its address; `do_raw_spin_lock` at `0xc003ffc8` in both). Six boots with exec loops.
10. **How many such places are there?** `scripts/atomic-edge-scan.py`: every `lr.w`, `sc.w`
    and `amo*.w` of an ELF file within 18 bytes before a page (or megapage) boundary.
11. **Acceptance** of the fixed image and the comparison with the XIP kernel (below).

## Evidence

Address of `do_raw_spin_lock` in every build whose outcome is on record. Its `amoadd.w` is
at +0x32; "distance" is from that instruction to the next 4 KiB boundary.

| Build | `do_raw_spin_lock` | AMO at | Distance | Exec loops completed |
|---|---|---|---|---|
| 12-12 Bluetooth deferred (`var-defer`) | `c003ffc8` | `c003fffa` | 6 | 0 of 2 |
| 12-12 init skipped, six windows (`var-noinit`) | `c003ffc8` | `c003fffa` | 6 | 0 of 3 (1 of 3 on 12-14) |
| 12-12 init skipped, three device windows (`var-win-periph`) | `c003ffc8` | `c003fffa` | 6 | 1 of 3 |
| 12-12 all windows 4 KiB, radio running (`var-all4k`) | `c003ffc8` | `c003fffa` | 6 | 0 of 2 |
| 12-14 tip, periodic tick (`var-periodic`) | `c003ffc8` | `c003fffa` | 6 | 0 of 4 |
| 12-12 no windows (`var-nomap`) | `c003ff9c` | `c003ffce` | 50 | 3 of 3 |
| 12-12 no radio | `c003feac` | `c003fede` | 290 | 3 of 3 |
| 12-12 no radio, 5.6 MB | `c003fdd4` | `c003fe06` | 506 | 3 of 3 |
| 12-12 window `0x20400000` only | `c003ffa8` | `c003ffda` | 38 | 3 of 3 |
| 12-12 read-only windows, 4 KiB windows, SRAM and ROM windows, windows to ROM | `c003ffb0` | `c003ffe2` | 30 | 12 of 12, 3 of 3, 3 of 3, 3 of 3 |
| 12-12 execute-only windows, fault trace builds | `c0040008`, `c003fffc`, `c003ffe4` | next page | over 4000 | all |
| 12-14 tip, tickless (`var-base`) | `c0040d44` | `c0040d76` | 650 | 3 of 3, then 1800 processes |
| 12-14 periodic tick with lock instrumentation | `c00402f0` | elsewhere | | all |
| 12-14 periodic tick, megapage linear mapping, same text (`var-periodic-ab`) | `c003ffc8` | `c003fffa` | 6 | 6 of 6 |

Every build that hung has the function at `0xc003ffc8`; no build that passed with 4 KiB
pages has it there. The window variants of 2026-12-12 changed the size of
`sync_kernel_mappings()` (inlined into `pgd_alloc()`), which moved everything behind it.

The code in the failing layout (`objdump -d vmlinux`):

```
c003fff8:  6741          lui     a4,0x10
c003fffa:  06e5272f      amoadd.w.aqrl a4,a4,(a0)
c003fffe:  01075693      srli    a3,a4,0x10        <- bytes c003fffe..c0040001
c0040002:  0742          slli    a4,a4,0x10
c0040006:  fee688e3      beq     a3,a4,c003fff6    <- got the lock
c004000a:  4398          lw      a4,0(a5)          <- wait loop
```

JTAG, hung board, periodic-tick build (full capture:
`docs/logs/2026-12-14_jtag-nonxip-hang.txt`):

```
cpu1: pc c004000c (do_raw_spin_lock+0x44)  a0 = a5 = c0528ad8 (systimer_lock)
      a3 0000284d (its ticket)  a4 f9dbf9db (the word it just loaded: free)  sstatus 00000120
      stack: systimer_count <- sched_clock <- update_rq_clock <- sched_tick
             <- update_process_times <- tick_handle_periodic <- systimer_isr
cpu0: pc c004002c (same loop)  a0 c1fe8a00 (a run queue lock)  a3 000032b3  a4 32b432b2
      stack: sched_balance_rq <- sched_balance_softirq <- handle_softirqs
lock word c0528ad8, physical 50528ad8:
  through the hart (progbuf):   f9dbf9db   last counter value next to it 3827053b
  through the system bus:       284c284c   last counter value next to it 050d6347
systimer snapshot register (20399044): 3827053b
single steps on cpu1 and on cpu0, pc set by hand, lock address in a0/a5:
  lw -> f9dbf9db   amoadd.w of 0 -> f9dbf9db   lr.w -> f9dbf9db
  after sfence.vma: amoadd.w of 0 -> f9dbf9db   lw -> f9dbf9db
```

- CPU 1 waits for owner `0x284d` on a lock that is free at `0xf9db` and still in use by
  CPU 0, which in turn waits for a run queue lock that CPU 1 holds. Same picture as on
  2026-12-12 (ticket `0xa91f`, word `0xeb30eb30`).
- The value read through the hart is the current one (the counter value stored next to the
  lock equals the systimer's snapshot register). The system bus shows what the PSRAM die
  holds: the line as it was last written back. Second capture of the day, another boot:
  ticket `0x7197`, word `0x690f690f` on both paths (the line had just been written back).
- In the hung state an AMO, a load and an `lr.w` all read the same, current value, before
  and after `sfence.vma`: nothing lasting is wrong. The damage is one event in the past.

How one lost update gives exactly this picture. Lock free at `T.T` (next, owner). Hart A's
`amoadd.w` reads `T.T`; hart B's `amoadd.w` gets in between and makes it `T+1.T`, B has
ticket T and enters; A's write, computed from what it read, stores `T+1.T` again, and A
also has ticket T and enters. A unlocks: `T+1.T+1`. B unlocks: owner becomes `T+2`, the
word is `T+1.T+2`. The next locker reads ticket `T+1` against owner `T+2` and waits for an
owner that will not come back for 65,535 acquisitions; its own increment makes the word
`T+2.T+2`, free, and the other hart carries on alone.

The test of the sequence alone, kernel text under 4 KiB pages. Lost updates of hart B out
of the number it made while hart A ran 4000 times (raw output:
`docs/logs/2026-12-14_hw-amo-page-edge-4k.txt`; hart A's own additions were never lost):

| Sequence, AMO or `sc.w` N bytes before the boundary | nothing | next code page out of the TLB | same, B stores the lower half | data page out of the TLB | I-cache of next page invalidated |
|---|---|---|---|---|---|
| AMO, middle of a page | 0 | 0 | 0 | 0 | 0 |
| AMO, 2 (straddles), 4-byte / 2-byte followers | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| AMO, 4 | 1 / 1 | 2001 / 4000 | 2000 / 0 | 1 / 0 | 1 / 0 |
| AMO, 6 (the kernel's case) | 1 / 1 | 2001 / 4000 | 2000 / 0 | 0 / 0 | 0 / 0 |
| AMO, 8 | 0 / 1 | 1998 / 3 | 2000 / 4000 | 1 / 0 | 0 / 0 |
| AMO, 10 | 1 / 0 | 2001 / 0 | 2679 / 4000 | 0 / 0 | 10 / 0 |
| AMO, 12 | 0 / 0 | 1999 / 4000 | 2666 / 2000 | 11 / 0 | 0 / 0 |
| AMO, 14 | 0 / 0 | 2000 / 4013 | 2000 / 2000 | 0 / 0 | 0 / 0 |
| AMO, 16 | 0 / 0 | 2000 / 4000 | 1999 / 1998 | 0 / 0 | 0 / 0 |
| AMO, 20 and 24 | 0 | 0 | 0 | 0 | 0 |
| `sc.w`, 2 | 11 | 4010 | 2000 | 0 | 0 |
| `sc.w`, 4, 6, 8, 10, 12 | 0 to 1 | 3999 to 4000 | 1 | 0 to 1 | 0 to 1 |
| `sc.w`, 14, 16, 18, 20 | 0 | 0 | 0 | 0 | 0 |

- With the next code page out of the TLB one update of hart B is lost in every second call
  or in every call. The small numbers in the other columns are the walks that happen by
  themselves (the TLB is small and the test evicts the entry now and then).
- The first run of the same test (another build) agrees in every row except three cells
  with 2-byte instructions behind the AMO: at 6 bytes 1 lost then, 4000 here; at 8 bytes 1
  and 3; at 10 bytes 11 and 0. With compressed instructions behind the AMO the outcome
  depends on something not controlled here.
- The same test with the text under one megapage (`bf1bb2c92`): 0 lost in all 155 runs
  (`docs/logs/2026-12-14_hw-amo-page-edge-megapage.txt`).

A/B with identical text (periodic tick, `do_raw_spin_lock` at `0xc003ffc8`, `systimer_lock`
at `0xc0528ad8` in both; the first symbol that differs is in the init text at `0xc03fdbcc`):

| Linear mapping | Boots with a shell | Exec loops completed |
|---|---|---|
| 4 KiB pages (`var-periodic`) | 0 of 4 (three silent, one RCU stall for CPU 1) | 0 |
| megapages (`var-periodic-ab`) | 6 of 6 | 6 of 6 |

Page directory read over JTAG, entries `0x300..0x307` (the linear mapping): before
`147ffc01 147ff801 ...` (pointers to page tables), after `140000ef 141000ef ... 147000ef`
(megapage leaves).

Atomic instructions within 18 bytes before a boundary (`scripts/atomic-edge-scan.py`):

```
var-periodic/vmlinux: 3886 atomic instructions, 16 within 18 bytes before a 0x1000 boundary
  c002cffa   6 bytes before the boundary  amoadd.w       in ttwu_do_activate
  c003fffa   6 bytes before the boundary  amoadd.w.aqrl  in do_raw_spin_lock
  c0054ffe   2 bytes before the boundary  amoor.w        in rcu_sched_clock_irq
  c0067ff6  10 bytes before the boundary  amoadd.w       in futex_wake_mark
  ... 12 more
var-base/vmlinux (the tickless build that passed): 3924 atomic instructions, 16 within 18 bytes
  c0014ff2  14 bytes before the boundary  amoadd.w       in refcount_inc
  c0020ff4  12 bytes before the boundary  sc.w           in tryinc_node_nr_active
  ... 14 more
megapage boundaries: non-XIP kernel 0, XIP kernel #18 (src/out-radio-32m) 0
root filesystem of the 32 MB image, 81 ELF files, 937 atomic instructions, 11 before a 4 KiB boundary:
  libc.so (musl)   lr.w/sc.w in pthread_barrier_wait (16 and 8 bytes) and in the pthread_once path (10 and 2)
  libcrypto.so.3   amoadd.w in BIO_free (4), EVP_KEM_up_ref (2)
  libatomic.so.1   lr.w in __atomic_or_fetch_1 (2)
```

So the tickless build that passed every test on this day was not sound either: it had a
reference count increment in the exposed place, only not the spinlock.

## Acceptance of the fixed image (kernel `#35`, `bf1bb2c92`, non-XIP, 32 MB layout)

Flashed with `FLASH32=1 BR_OUT=out-radio-32m-nonxip tools/radio-payload/flash-radio.sh <port>
kernel-only`; device tree and root filesystem on the board unchanged. Tickless configuration
as on the branch.

| Test | Result |
|---|---|
| 3 x 300 `/bin/true` | 5.39, 5.39, 5.41 s |
| `python3 -c pass` | exit 0; 1.75 s first run, 1.10 and 1.10 s |
| Join at boot | `connected` 8.2 and 11.3 s after boot |
| 2 MB download | 2,000,000 bytes, exit 0 |
| 10 Wi-Fi scans | 10 of 10, 21 to 32 BSS |
| `s31bt up`, `s31bt lescan 10` (passive) | ok; 514 reports, 54 advertisers |
| 30 minutes mixed load | see below |
| ssh, httpd afterwards | ssh ok, `GET /cgi-bin/status` 200 |

Mixed load, 1800 s, all at once: `tools/soak/execloop.sh` (36,570 processes),
`tools/soak/trafficloop.sh` against `scripts/soak-server.py` (1,253 rounds of 2 MB down and
531 kB up, none failed), and 65 rounds of `python3 -c pass`, a Wi-Fi scan (11 to 13 BSS) and
a 10 s passive BLE scan (310 to 371 reports), none failed. Die temperature 49.8 to 70.4 C
(transmit power capped at 5 dBm by the driver, access point at -18 dBm). At the end:
uptime 1844 s, 0 disconnects, `tx queued 637506, sent 637506, errors 0`, Bluetooth wake waits
65 with 0 missed, MemFree 16.1 MB, Slab 1.8 MB.

`dmesg` after it (760 lines): no oops, BUG, warning, RCU stall or transmit timeout. It has
570 lines `s31radio: internal SRAM exhausted (1702 bytes asked)`: the radio's pool
overflowing into `kmalloc` (10,326 misses, 8,728 overflow allocations, 0 live at the end).
The message is known from the XIP kernel under traffic
(`docs/debugging/2026-12-12_wifi-throughput.md`); the rate was not compared.

Against the XIP kernel `#18` (`src/known-good-32m-2/xipImage` in the same slot, same device
tree and root filesystem, measured between the two non-XIP runs):

| | XIP `#18` | Non-XIP `#35` | Factor |
|---|---|---|---|
| 300 x `/bin/true` from the shell | 15.80, 15.85, 15.85 s | 5.39, 5.39, 5.41 s | 2.9 |
| `python3 -c pass`, runs 2 and 3 | 1.73, 1.80 s | 1.10, 1.10 s | 1.6 |
| `fork`+exit+wait (`s31bench2`) | 15.75 ms | 4.15 ms | 3.8 |
| `vfork`+`exec /bin/true`+wait | 47.9 ms | 15.0 ms | 3.2 |
| `mmap`+`munmap` 4K | 1171 us | 245 us | 4.8 |
| `mmap`+touch+`munmap` 4K | 2662 us | 502 us | 5.3 |
| first-touch page fault | 157 us | 108 us | 1.5 |
| pipe write+read 64 B | 12.1 us | 13.5 us | 0.9 |
| `getppid` (`s31mm`) | 1.63 us | 2.11 us | 0.8 |
| 2 MB download, timed on the board | 2.99 s (5.4 Mbit/s), one sample | 1.16 s; later 0.53, 0.66, 0.71 s (22 to 30 Mbit/s) | |
| 531 kB upload at the 5 dBm cap | not timed | 0.43, 0.47, 0.40 s (9.0 to 10.6 Mbit/s) | |
| passive BLE scan, 10 s | 375 reports | 514 reports | |

The two cheapest system calls are slower on the non-XIP kernel (`getppid` 2.11 against
1.63 us); not examined. The throughput figures are a handful of samples at one metre from the
access point, not a measurement series.

Images: `src/known-good-32m-nonxip-1/` with `RESTORE.txt`.

## Measured and REJECTED (do not retry)

- **"The identity windows cause it"** (the conclusion of 2026-12-12). Every hang of that
  day has `do_raw_spin_lock` at `0xc003ffc8` and every pass has it elsewhere (table above):
  the window variants moved the code. With megapages for the kernel and all six windows as
  designed, the layout that hung passes 6 of 6. A build with the windows as designed and
  the function at another address was stable under 4 KiB pages as well (`var-base`).
- **"The periodic tick causes it, tickless idle cures it."** It looked that way for an hour
  (tickless 4 of 4, periodic 0 of 4). The periodic build with a debug call added to the
  lock path passed every boot and three parallel exec loops; what changed was the address
  of the lock function.
- **"The new SPL or the new root filesystem cured it."** The 2026-12-12 `var-noinit` Image
  still completes 1 of 3 exec loops on today's boot chain and root filesystem.
- **"A stale or wrong TLB entry, or the AMO reading another copy of the word, on the hung
  hart."** Single steps on the hung hart: `lw`, `amoadd.w` and `lr.w` read the same current
  value before and after `sfence.vma`.
- **"The debugger's older value is a second copy that the AMO used"** (an alias of the PSRAM
  page under another bus address). `0x52528ac0` and `0x53528ac0` read `0addbad0` (not
  mapped), `0x54...` and `0x58...` fault. The older value is the die behind a dirty cache
  line, nothing more.
- **"Zicbop or another alternative is patched into the non-XIP text."** The device tree
  declares `rv32imac_zicsr_zifencei` only; nothing is patched.
- **"The cache maintenance calls into the ROM (SBI vendor call from `flush_icache_pte()`)
  disturb the other hart."** Not tested by itself and not needed: the sequence test fails
  without any such call and passes with one in every iteration under a megapage.
- **"An instruction cache miss behind the AMO is enough."** Column 5 of the table: no loss
  beyond the background.
- **"The AMO fails by itself at the page end"** (one hart). First version of the test,
  20,000 calls per mode, one hart: no wrong result in any mode. It needs the other hart's
  write in the window.

## Measurement traps

- **Three boots per variant are not the problem; one variant per layout is.** Every variant
  of 2026-12-12 was a different binary, and the property that decided the outcome (the
  address of one function relative to a page boundary) changed with each of them. A result
  that flips when unrelated code is added is a layout effect until shown otherwise: compare
  `System.map` across the passing and the failing builds before believing a correlation.
- **Instrumenting the failing path removed the failure** (the call moved the function).
- `sync-kernel.sh` copies files that differ from the base branch. A file put back to the
  base content, a deleted new file and a changed Makefile stay in the build directory:
  the next build still had the debug call and failed to link. Remove them by hand.
- The system bus (`riscv set_mem_access sysbus`) reads the PSRAM die, not the cache. A hot
  kernel line can be minutes old there. Use `progbuf` with the physical address
  (`va - 0x70000000` for the non-XIP kernel) to see what the CPU sees. OpenOCD's read of a
  virtual address returned the die's content too.
- `pgrep -f name` in a wait loop matches the shell that runs the loop (hit again; the note
  of 2026-12-12 was right there). `pkill -f name` kills that shell the same way, with the
  rest of the command line unrun.
- After a reset the board once stayed silent with a good kernel in the slot. JTAG: CPU 0 in
  the SPL (`pc 0x2f0414ba`, M-mode, `satp` 0), CPU 1 in the ROM. That is the "first reset
  after a hang leaves the board silent" of 2026-12-12, and it is not the kernel. A second
  esptool reset brought it up. Cause not looked for.
- The first plausibility check in the lock (queue behind me must be empty) fired 331 times
  in one boot on correct values: with two harts the other one can release and queue again
  before the check reads the word.

## Corrections

- **CORRECTION 2026-12-14 to "The answer", points 2 to 4, and to the result table of
  2026-12-12** (withdrawn): the identity windows in the page tables do not change the
  behaviour of the kernel. The table is correct as measured; its second column is not what
  decided the outcome. The same goes for the statement in
  `docs/boot/2026-12-12_psram-32mb-and-nonxip-result.md` that "the outcome depends on which
  windows exist and how they are mapped".
- **CORRECTION to point 5** (kept, completed): CPU 0 was passed over because the lock had
  been taken by both harts at once earlier. "Its `amoadd.w` did not take effect" was close:
  an `amoadd.w` overwrote the other hart's.
- **CORRECTION to "Open": "Why page-table entries that nothing uses change the behaviour"**
  (withdrawn, they do not). "Whether `amoadd.w` and a 16-bit store by the other core can
  lose an update when the code runs from PSRAM": yes, but the condition is the page-table
  walk of the prefetch, not PSRAM. "What the debugger's memory read shows": the die through
  the system bus, the cache through the hart.
- **CORRECTION to CLAUDE.md of 2026-12-12 and 2026-12-13**: "tied to the radio's identity
  windows in the page tables" is withdrawn.

## Open, not yet answered

- **User space is exposed on both kernels.** User pages are 4 KiB. The root filesystem has
  11 atomic instructions in the exposed place (list above). A failure needs two threads on
  two harts working on the same word at that instruction while the next page is out of the
  TLB; nothing in the image is known to do that often, and nothing was seen. Not fixable in
  the kernel. Candidates: pad those functions when the libraries are built, or one CPU for
  programs that need it.
- **What the hardware does inside** is inferred, not known: the page-table walk for the
  prefetched page seems to take the data bus between the read and the write of the AMO (and
  the `sc.w` succeeds although the other hart wrote). No RTL, no erratum sheet. Whether
  later chip revisions behave the same. Worth a report to Espressif with `/proc/s31amo`.
- Distance 18 was not measured (16 fails, 20 passes; the scan flags up to 18). Only
  `amoadd.w` and `lr.w`/`sc.w` were measured; the scan treats every AMO alike.
- Megapage boundaries inside the kernel text stay exposed. The text ends below 4 MiB today
  (`_etext` `0xc03fddc2`), so there is none; `sync-kernel.sh` and `pack-nonxip-32m.sh` fail
  the build if an atomic instruction ever sits within 18 bytes before one (XIP kernel too).
- Code that the kernel maps with 4 KiB pages would be exposed: modules, BPF JIT, kprobes.
  All are off in this configuration; keep them off or look again.
- `set_memory_*()` on the linear mapping now returns `-EOPNOTSUPP` on this configuration
  (a megapage cannot be split on rv32). Nothing in the image calls it;
  `STRICT_KERNEL_RWX`, `DEBUG_PAGEALLOC`, `SECRETMEM` and `KFENCE` cannot be turned on
  without bringing the 4 KiB mapping back.
- The XIP kernel's linear mapping (its data in RAM is megapage mapped, the rest of RAM
  4 KiB) was left alone. Its text has no exposed instruction, measured by the scan, not by
  a soak aimed at it.
- Whether the four 10 s pauses and the single controller stalls on the XIP kernel's open
  list have anything to do with exposed atomics in user space or at a megapage boundary:
  not examined. The scan says the XIP kernel text has none.
- The SPL that stays silent after some resets (trap above).
