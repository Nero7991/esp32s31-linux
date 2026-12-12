/*
 * Coalesce the input sections of the Espressif archives so the kernel's
 * vmlinux.lds only sees .text, .rodata, .data and .bss. With an XIP kernel
 * anything left as an orphan section could end up with the wrong load address.
 * The start/end symbols let the driver snapshot and restore the payload's
 * writable state to run the PHY init again from scratch.
 */
SECTIONS
{
	.text : { *(.text .text.* .iram1 .iram1.*) }
	.rodata : { *(.rodata .rodata.* .srodata .srodata.*) }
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
