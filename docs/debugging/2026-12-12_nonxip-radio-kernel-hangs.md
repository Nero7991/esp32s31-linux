# The non-XIP radio kernel hangs under fork/exec (2026-12-12)

**Status: not root-caused.** This file records the isolation that was done, so that the next
attempt starts where this one stopped. The trigger is known and reproducible, the mechanism
is not.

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
