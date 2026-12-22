/* R4-e. Trial image of the chain for the emulator: base as in the app (common/app/core/app.ld, ORIGIN 0x43800000). */
ENTRY(t_init)
SECTIONS
{
	. = 0x43800000;
	.text : { KEEP(*(.text.t_*)) *(.text .text.*) }
	.rodata : ALIGN(8) { *(.rodata .rodata.*) }
	.data : ALIGN(8) { *(.data .data.*) }
	.bss (NOLOAD) : ALIGN(16) { __bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(16); __bss_end = .; }
	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
