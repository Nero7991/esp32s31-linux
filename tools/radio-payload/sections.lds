/*
 * Coalesce the input sections of the Espressif archives so the kernel's
 * vmlinux.lds only sees .text, .s31iram, .rodata, .data and .bss. With an XIP kernel
 * anything left as an orphan section could end up with the wrong load address.
 * The start/end symbols let the driver snapshot and restore the payload's
 * writable state to run the PHY init again from scratch.
 */
SECTIONS
{
	/*
	 * .wifi*iram and .coexiram are the functions ESP-IDF keeps in internal
	 * RAM: the transmit and receive paths and the interrupt handlers. The
	 * kernel's linker script gives .s31iram an address in internal SRAM and
	 * the driver copies it there at boot. Executed in place they miss the
	 * 32 KB instruction cache on nearly every packet and refill it from
	 * flash (docs/debugging/2026-12-12_wifi-throughput.md). The section must
	 * fit the SRAM window (S31_IRAM_SIZE in asm/esp32s31_radio_map.h).
	 */
	.s31iram : {
		*(.wifi0iram .wifi0iram.* .wifirxiram .wifirxiram.*)
		*(.wifiextrairam .wifiextrairam.* .wifislpiram .wifislpiram.*)
		*(.wifislprxiram .wifislprxiram.* .wifiorslpiram .wifiorslpiram.*)
		*(.coexiram .coexiram.*)
		/*
		 * One function of the Bluetooth controller: the one that, on a
		 * wake from sleep, reads the low-power timer and writes its
		 * new target two ticks (10 to 20 us) ahead. An instruction
		 * fetch from flash between the two can take longer than the
		 * timer allows, and the controller then waits 168 s for the
		 * counter to wrap (docs/debugging/2026-12-13_bt-controller-stall.md).
		 * ESP-IDF has it in RAM with the rest of .iram1; there is no
		 * room for all of that here (see the .text rule below). The
		 * section is named by archive member and number, which a
		 * library update changes: iram-symbols.txt says which symbol
		 * must end up here and build.sh checks it.
		 */
		*libbtdm_common.a:19.o(.iram1.9)
	}
	.text : {
		*(.text .text.* .iram1 .iram1.*)
		/* The Bluetooth controller's RAM-resident code, same treatment. */
		*(.iram_adv_fast_tx .iram_adv_fast_tx.* .iram_adv_fast_tx_sleep_adv .iram_adv_fast_tx_sleep_adv.*)
		*(.iram_btslp .iram_btslp.* .iram_high_perf .iram_high_perf.*)
		*(.iram_single_sleep .iram_single_sleep.* .iram_sleep .iram_sleep.*)
		*(.iram_sleep_adv .iram_sleep_adv.* .iram_sleep_conn .iram_sleep_conn.*)
		*(.critical_iram .critical_iram.*)
	}
	.rodata : {
		*(.rodata .rodata.* .srodata .srodata.*)
		*(.rodata_wlog_error .rodata_wlog_error.* .rodata_wlog_warning .rodata_wlog_warning.*)
		*(.rodata_wlog_info .rodata_wlog_info.* .rodata_wlog_debug .rodata_wlog_debug.*)
		*(.rodata_wlog_verbose .rodata_wlog_verbose.*)
	}
	.data : {
		s31r_payload_data_start = .;
		*(.data .data.* .sdata .sdata.* .dram1 .dram1.*)
		s31r_payload_data_end = .;
	}
	.bss : {
		s31r_payload_bss_start = .;
		*(.bss .bss.* .sbss .sbss.* COMMON)
		s31r_payload_bss_end = .;
	}
	/DISCARD/ : { *(.eh_frame) *(.comment) *(.riscv.attributes) *(.note.*) *(.debug*) }
}
