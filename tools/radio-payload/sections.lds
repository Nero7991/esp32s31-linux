/*
 * Coalesce the input sections of the Espressif archives so the kernel's
 * vmlinux.lds only sees .text, .rodata, .data and .bss. With an XIP kernel
 * anything left as an orphan section could end up with the wrong load address.
 * The start/end symbols let the driver snapshot and restore the payload's
 * writable state to run the PHY init again from scratch.
 */
SECTIONS
{
	/*
	 * .wifi*iram and .coexiram are the functions ESP-IDF keeps in internal
	 * RAM (hot paths, and code that must run with the flash cache off). Here
	 * they execute in place from flash like the rest of the kernel text.
	 */
	.text : {
		*(.text .text.* .iram1 .iram1.*)
		*(.wifi0iram .wifi0iram.* .wifirxiram .wifirxiram.*)
		*(.wifiextrairam .wifiextrairam.* .wifislpiram .wifislpiram.*)
		*(.wifislprxiram .wifislprxiram.* .coexiram .coexiram.*)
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
