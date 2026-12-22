/* R4-g. Trial NEON Viterbi image for the emulator (base as in the app). */
ENTRY(vt_run)
SECTIONS
{
	. = 0x43800000;
	.text : { *(.text .text.*) }
	.rodata : ALIGN(8) { *(.rodata .rodata.*) }
	.data : ALIGN(8) { *(.data .data.*) }
	.bss (NOLOAD) : ALIGN(16) { *(.bss .bss.* COMMON) . = ALIGN(16); __bss_end = .; }
	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
