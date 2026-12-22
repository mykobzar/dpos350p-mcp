/* R4-g. Trial image for the emulator: same base as the app (common/app/core/app.ld, ORIGIN 0x43800000). */
ENTRY(aac_t_open)
SECTIONS
{
	. = 0x43800000;
	.text : { KEEP(*(.text.aac_t_*)) *(.text .text.*) }
	.rodata : ALIGN(8) { *(.rodata .rodata.*) }
	.data : ALIGN(8) { *(.data .data.*) }
	__load_end = .;
	.bss (NOLOAD) : ALIGN(16) { __bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(16); __bss_end = .; }
	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
