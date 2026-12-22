/* R4-g. Trial images of fm/c for the emulator (base address as in the app). */
ENTRY(emu_mem)
SECTIONS
{
	. = 0x43800000;
	.text : { *(.text .text.*) }
	.rodata : ALIGN(8) { *(.rodata .rodata.*) }
	.data : ALIGN(8) { *(.data .data.*) }
	.bss (NOLOAD) : ALIGN(16) { *(.bss .bss.* COMMON) . = ALIGN(16); __bss_end = .; }
	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
