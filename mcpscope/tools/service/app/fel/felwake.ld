/* SRAM of the V3s/R11 that is free while the CPU is in FEL mode: 0x8000 code, 0x9000 request and answer, 0xA000 data.
 * The same places are used by xfel 1.4.0 (chips/v3s_s3.c); the boot ROM keeps its stacks and buffers below 0x8000. */
ENTRY(_start)
SECTIONS
{
	. = 0x8000;
	.text : { KEEP(*(.text.start)) *(.text .text.* .rodata .rodata.*) }
	__end = .;
	.data : { *(.data .data.* .bss .bss.* COMMON) }
	ASSERT(SIZEOF(.data) == 0, "no data in RAM: the image is loaded once and run many times")
	ASSERT(__end <= 0x9000, "too large")
	/DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) *(.ARM.exidx*) }
}
