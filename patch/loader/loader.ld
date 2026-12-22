/* The cave: zero gap after "DPOS350P" (0x40093ef0) up to the generator wave-name table (0x40094ef0). */
MEMORY { cave (rwx) : ORIGIN = 0x40093f00, LENGTH = 0xfe0 }
ENTRY(loader_hook)
SECTIONS {
	.text : { *(.text.loader_hook) *(.text*) *(.rodata*) } > cave
	.data : { *(.data*) *(.bss*) *(COMMON) } > cave
	/DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}
