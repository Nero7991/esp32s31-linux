#!/bin/bash
# jtag-flash-4b.sh <adapter serial>
# Test aid for the 32 MB flash work (docs/boot/2026-12-13_flash-32mb.md). On a running
# board whose SPL maps only 16 MB of flash, do over the built-in USB JTAG what the new
# SPL does at boot, without writing anything to the flash:
#
#   1. halt both harts (so that no cache miss can happen between the register writes),
#   2. switch the cache controller's read command from EBh with a 3-byte address to ECh
#      with a 4-byte address: SPIMEM0 USER2 = 0x700000ec, RD_STATUS = 0x0f000000 (mode
#      byte as its own 8-bit phase), CACHE_FCTRL |= 2 (CACHE_USR_ADDR_4BYTE). These are
#      the values the ROM's esp_rom_spiflash_cache_mode_config() leaves,
#   3. write flash MMU entries 0x100..0x1ef = 0x1000 | (0x10 + entry), so that flash
#      0x1100000..0x1ffffff appears at 0x41000000..0x41efffff,
#   4. resume.
#
# All of it is register state: a reset puts the board back as the SPL leaves it. If the
# flash did not answer ECh the kernel would die at its next cache miss; reset it with
# esptool (halting disables the watchdogs, they will not do it).
#
# <adapter serial> is the USB serial number of the board's debug unit (the part of its
# /dev/serial/by-id name between "unit_" and "-if00"), so that other Espressif boards on
# the bus are left alone.
# Environment: OPENOCD_ESP, the directory of Espressif's OpenOCD
# (default ~/.espressif/tools/openocd-esp32/v0.12.0-esp32-20260831/openocd-esp32).
SER="${1:?usage: jtag-flash-4b.sh <adapter serial>}"
O=${OPENOCD_ESP:-$HOME/.espressif/tools/openocd-esp32/v0.12.0-esp32-20260831/openocd-esp32}
CMDS='proc rd {a} { return [lindex [read_memory $a 32 1] 0] }
proc regs {t} { echo "-- $t"; foreach {n a} {ctrl 0x20500008 user 0x20500018 user1 0x2050001c user2 0x20500020 rd_status 0x2050002c cache_fctrl 0x2050003c} { echo [format "%-11s %08x" $n [rd $a]] } }
foreach t [target names] { if {[string match *lp* $t]} continue; targets $t; break }
halt
foreach t [target names] { if {[string match *lp* $t]} continue; echo "$t [$t curstate]" }
regs before
if {([rd 0x20500020] & 0xffff) != 0xeb} { echo "read command is not EBh, nothing changed"; resume; shutdown }
mww 0x2050002c 0x0f000000
mww 0x20500020 0x700000ec
mww 0x2050003c [expr {[rd 0x2050003c] | 2}]
for {set i 0x100} {$i < 0x1f0} {incr i} { mww 0x20500380 $i; mww 0x2050037c [expr {0x1000 | (0x10 + $i)}] }
regs after
foreach i {0xff 0x100 0x1ef 0x1f0} { mww 0x20500380 $i; echo [format "mmu entry %03x = %08x" $i [rd 0x2050037c]] }
resume'
date +"jtag start %H:%M:%S.%N"
timeout 120 "$O/bin/openocd" -s "$O/share/openocd/scripts" -c "set ESP_RTOS none" -c "set ESP_FLASH_SIZE 0" \
  -f board/esp32s31-builtin.cfg -c "adapter serial $SER" -c "init" -c "$CMDS" -c "shutdown" 2>&1 |
  grep -v "^Open On-Chip\|^Licensed\|^For bug\|doxygen\|^$" | sed "s/$SER/<serial>/g"
date +"jtag end %H:%M:%S.%N"
