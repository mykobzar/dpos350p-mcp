/* Takeover app for the launcher (/apps/*.BIN, header v2, flag 1): loaded at 0x43800000, region up to 0x43ff0000.
 * plugin_init (start.S) is the first byte; loaded part = .text + .data; BSS (with the stacks and the MMU table) is cleared
 * by start.S. Memory map: fw/hw_state.md. */
MEMORY { app (rwx) : ORIGIN = 0x43800000, LENGTH = 0x007f0000 }
ENTRY(plugin_init)
SECTIONS {
	.text : {
		__load_start = .;
		KEEP(*(.text.plugin_init))
		KEEP(*(.text.vectors))
		*(.text*)
		*(.rodata*)
	} > app
	.data : ALIGN(4) { *(.data*) . = ALIGN(4); } > app
	__load_end = .;
	.bss (NOLOAD) : ALIGN(16) {
		__bss_start = .;
		*(.bss*) *(COMMON)
		. = ALIGN(16);
		. += 0x10000; __stack_svc_top = .;     /* SVC (and SYS) 64 KB */
		. += 0x4000;  __stack_irq_top = .;     /* IRQ 16 KB */
		. += 0x1000;  __stack_exc_top = .;     /* abort / undef / FIQ 4 KB, shared: a fault there ends in a reset */
		__bss_end = .;
	} > app
	__heap_start = ALIGN(__bss_end, 4096);
	__heap_end = 0x43ff0000;
	/DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}
ASSERT(plugin_init == 0x43800000, "plugin_init must be the first byte of the app")
ASSERT(__bss_end <= 0x43ff0000, "app does not fit its region")
