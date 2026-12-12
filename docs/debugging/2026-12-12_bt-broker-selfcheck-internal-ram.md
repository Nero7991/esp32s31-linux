# esp_bt_controller_init() asserts in the kernel: the library checks for internal RAM addresses

## The question

2026-12-12. "Why does `esp_bt_controller_init()` stop in an assertion the first time it is
called from the Linux kernel, when the same sources and libraries initialise under ESP-IDF on
the same board?"

Hardware: Waveshare ESP32-S31-Zero (ESP32-S31 rev v0.0). Build: Linux 6.18 fork, branch
`esp32s31-zero/radio-wip`, kernel build #14, payload with ESP-IDF `2ef4b3a9` Bluetooth sources
and `esp32s31-bt-lib` `0db451f4`. Symptom: `echo bt init > /proc/s31radio` never returns;
kernel log:

```
s31radio: BTDM_INIT: I (13687) BTDM_INIT: BTDM version [2857eac]
s31radio: bt: bt assertion id:8366, params: 0x1, 0xc0845648
s31radio: PAYLOAD ABORT: 0 at btdm_log.c:493 in s31radio (cpu1)
```

## The answer

`r_btdm_broker_linear_selfcheck()` in `libbtdm_common.a` verifies where the feature dispatch
tables of `components/bt/controller/esp32s31/btdm_broker.c` were linked. Its test for "is in
RAM" is `(address & 0xffc00000) == 0x2f000000`, the 4 MiB window of the chip's internal SRAM.
A table declared as a RAM table must be in that window, and so must every function it lists.
In the kernel the payload's data is kernel memory at `0xc08...` and its code runs from flash at
`0xc02...`, so the first RAM table fails the check.

Fix used: `btdm_broker.c` is compiled with
`-Dr_btdm_broker_linear_selfcheck=s31b_broker_selfcheck`, and the glue's function checks the
table format only. Init then returns 0 and the controller works (stage 6a).

## Procedure

1. Run with the console on (no `dmesg -n 1`): the assertion text and the kernel's call trace
   appear. With the console quiet the shell just hangs, because the payload's abort path does
   not return and the writer waits for the command thread.
2. Resolve the trace with `System.map` (nearest symbol below each address):
   `__assert_func` < `wr_btdm_compressed_assert_x2` < `r_btdm_broker_linear_selfcheck` <
   `btdm_broker_init` < `esp_bt_controller_init` < `s31b_init`.
3. Read `btdm_broker_init()` in the source: it calls the self-check once per table, with
   `false` for `_xxx_linear_broker_flash` and `true` for `_xxx_linear_broker_ram`. The first
   RAM table is the fourth call, `_btdm_hal_linear_broker_ram`.
4. Disassemble the self-check from the linked payload
   (`objdump -d -r --disassemble=r_btdm_broker_linear_selfcheck src/radio-payload/work/linked.o`).
   Four assertions, ids `0x20ae` to `0x20b1`:

   | Id | Decimal | Condition that must hold |
   |---|---|---|
   | `0x20ae` | 8366 | `((table & 0xffc00000) == 0x2f000000) == is_ram` |
   | `0x20af` | 8367 | upper half of each entry's first word is `0xc55c` |
   | `0x20b0` | 8368 | `((entry & 0xffc00000) == 0x2f000000) == is_ram` |
   | `0x20b1` | 8369 | for RAM tables: `(function & 0xffc00000) == 0x2f000000` for every function in every entry |

5. Match with the log: id 8366, parameters `is_ram = 1`, table `0xc0845648`, which is inside
   the payload's data (`s31r_payload_data_start` is `0xc0845240` in `System.map`).
6. Decide what can be satisfied. Tables and entries could be placed in SRAM; the functions
   cannot without running code from SRAM. So the check has to be replaced whatever else is
   done.

## Evidence

Call trace as printed and as resolved:

```
[<c0224b7c>] __assert_func+0x1e
[<c0225428>] wr_btdm_compressed_assert_x2+0x3a
[<c02b43fa>] r_btdm_broker_linear_selfcheck+0xd6
[<c0225188>] btdm_broker_init+0x78
[<c0224dd4>] esp_bt_controller_init+0xa4
[<c022800c>] s31b_init+0x150
[<c021ce1a>] s31b_do_init+0x4a
```

Start of the self-check (a0 = table, a1 = is_ram):

```
lui   a5,0xffc00
and   a5,a5,a0
lui   a4,0xd1000        ; -0x2f000000
add   a5,a5,a4
seqz  a5,a5             ; 1 if the table is in 0x2f000000..0x2f3fffff
bne   a5,a1,.L2         ; .L2: assert 0x20ae (table, is_ram)
```

After the change, same board, kernel build #15:

```
s31radio: BTDM_INIT: I (13795) BTDM_INIT: BTDM version [2857eac]
s31radio: BTDM_SLEEP: I (13803) BTDM_SLEEP: Using 136 kHz RC as clock source
s31radio: BLE_CTRL_INIT: I (13834) BLE_CTRL_INIT: BLE controller compile version [fa8c337]
s31radio: BTDM_INIT: I (13857) BTDM_INIT: BTDM controller init OK
s31radio: bt: esp_bt_controller_init returned 0 (0x0) after 92839 us, status 1
```

## Measured and REJECTED (do not retry)

- "A missing or stubbed OS function makes init fail." Init never got that far: the broker
  check is the first call in `esp_bt_controller_init()`.
- "The broker tables are corrupt or built for another library version."
  `btdm_broker_init()` compares the library's compile version (`fa8c337`) first and returns
  -1 on a mismatch; it passed. The magic check (id 8367) was never reached.
- "Moving the tables into internal SRAM is enough." Assertion `0x20b1` wants the functions
  there as well.

## Measurement traps hit

- With `dmesg -n 1` the failure is invisible: the command thread stops in the abort path, the
  writing shell blocks, and typed commands are echoed but nothing runs. It looks like a dead
  board. `esptool` can still reset it (`--after watchdog-reset`). For a first run of new
  payload code, leave the console on.
- The library's weak default for `wr_btdm_compressed_assert_x2` is overridden by ESP-IDF's
  `btdm_log.c`, which prints through `esp_rom_printf`. That name resolves to the mask ROM's
  printf unless the payload defines it; the glue defines it so the text reaches the kernel
  log. Without that the id would have been lost.
- The assertion id is printed in decimal (8366), the code compares hex constants (`0x20ae`).
- The kernel trace has no frame pointers to follow here: it lists every stack word that looks
  like a code address. `s31k_timer_arm_us+0xa5` between `esp_bt_controller_init` and
  `s31b_init` is such a leftover (an odd offset, and that function is not on this path).

## Not determined, open

- Why the library wants this placement: code that must run with the flash cache off (sleep,
  interrupt paths) is the usual reason under ESP-IDF, and none of that applies in an XIP
  kernel; it was not confirmed for each table.
- **The same window appears in pointer arithmetic elsewhere in the library** (169 instructions
  load `0x2f000000`, most to rebuild an address from a 20-bit field shifted by 2). Objects
  referenced that way must be in the window. The controller's heap is (internal SRAM pool).
  The payload's static data is not, and whether any static object is referenced that way is
  not settled: a pattern search of the disassembly found no place where the address of a data
  symbol is shifted, and init, enable, HCI commands and passive scans work. A wrong decode
  would read or write `0x2f000000 + (address & 0x3ffffc)`, for the payload's data that is
  inside the kernel's DMA pool, for its bss the ROM data area at the top of SRAM. The proper
  fix is in `docs/radio/bt-port-study.md`, section 4.
- `r_btdm_broker_indexed_selfcheck` is declared in `btdm_broker.c` but not called in this
  configuration; it was not looked at.

## Corrections

None yet.
