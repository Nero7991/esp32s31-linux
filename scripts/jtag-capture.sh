#!/bin/bash
# jtag-capture.sh <adapter serial> [halts]
# Halt the ESP32-S31 over its built-in USB JTAG, print for both harts the program
# counter, privilege, trap CSRs, all integer registers and 256 words of stack, then
# the modem's low-power timer, clock and timer blocks and the Bluetooth MAC's clock
# registers; resume. Repeated <halts> times (default 2), 300 ms apart; the register
# blocks other than the low-power timer only on the first halt.
#
# <adapter serial> is the USB serial number of the board's debug unit (the part of
# its /dev/serial/by-id name between "unit_" and "-if00"), so that other Espressif
# boards on the bus are left alone. Works while Linux owns the USB serial console
# (a different USB interface). Halting disables the watchdogs (OpenOCD's halt
# handler); the kernel runs on afterwards, and a halt of under a second did not
# disturb a Wi-Fi association.
#
# OpenOCD does not translate the XIP kernel's virtual addresses here (it reads
# zeros), so the stacks are read at their physical address: kernel data and stacks
# are at va - 0xc0800000 + 0x50000000 (the text is at va - 0xc0000000 + 0x40400000).
# The last block is the radio driver's allocator counters in kernel build #47; in
# another build look the symbols up (s31k_sram_fail and neighbours). scripts/symstack.py
# names the program counters and the return addresses on the stacks.
#
# Environment: OPENOCD_ESP, the directory of Espressif's OpenOCD
# (default ~/.espressif/tools/openocd-esp32/v0.12.0-esp32-20260831/openocd-esp32).
SER="$1"; N="${2:-2}"
O=${OPENOCD_ESP:-$HOME/.espressif/tools/openocd-esp32/v0.12.0-esp32-20260831/openocd-esp32}
REGS='pc priv mstatus mepc mcause mtval mie mip sstatus sepc scause stval satp ra sp gp tp t0 t1 t2 fp s1 a0 a1 a2 a3 a4 a5 a6 a7 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 t3 t4 t5 t6'
CMDS="proc hart {} { foreach t [target names] { if {[string match *lp* \$t]} continue; targets \$t; echo \"== \$t\"; foreach r {$REGS} { catch {echo [reg \$r]} }; catch { set sp [lindex [reg sp] 2]; set pa [format 0x%08x [expr {\$sp - 0x70800000}]]; echo \"-- stack at \$sp (physical \$pa)\"; echo [mdw \$pa 256] } } }
proc blocks {} { foreach t [target names] { if {[string match *lp* \$t]} continue; targets \$t; break }
  foreach {name addr n} {lp_timer_2010d000 0x2010d000 40 modem_syscon_20109c00 0x20109c00 16 modem_lpcon_2010f000 0x2010f000 16 modem_timer_20108800 0x20108800 16 bt_mac_20101000 0x20101000 8 bt_mac_20101070 0x20101070 20 bt_mac_201012a0 0x201012a0 8 osal_counters_c0858a00_phys_50058a00 0x50058a00 64} { echo \"-- \$name\"; catch {echo [mdw \$addr \$n]} } }
halt; echo \"#### halt 1\"; hart; blocks; resume"
i=2; while [ $i -le $N ]; do CMDS="$CMDS; sleep 300; halt; echo \"#### halt $i\"; hart; echo \"-- lp_timer\"; echo [mdw 0x2010d000 40]; resume"; i=$((i+1)); done
date +"jtagcap start %H:%M:%S.%N"
timeout 120 $O/bin/openocd -s $O/share/openocd/scripts -c "set ESP_RTOS none" -c "set ESP_FLASH_SIZE 0" \
  -f board/esp32s31-builtin.cfg -c "adapter serial $SER" -c "init" -c "$CMDS" -c "shutdown" 2>&1 | grep -v "^Open On-Chip\|^Licensed\|^For bug\|doxygen\|^$"
date +"jtagcap end %H:%M:%S.%N"
