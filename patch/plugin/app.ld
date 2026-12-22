/* Application for the launcher (dpos350p/docs/23_launcher_plan.md L1): /apps/*.BIN, header v2, region 0x43800000..0x43feffff.
 * Same conventions as plugin.ld: plugin_init first, loaded part = .text + .data, BSS cleared by the app itself. */
MEMORY { app (rwx) : ORIGIN = 0x43800000, LENGTH = 0x007f0000 }
ENTRY(plugin_init)
SECTIONS {
	.text : {
		__load_start = .;
		KEEP(*(.text.plugin_init))
		*(.text*)
		*(.rodata*)
	} > app
	.data : ALIGN(4) { *(.data*) . = ALIGN(4); } > app
	__load_end = .;
	.bss (NOLOAD) : ALIGN(4) {
		__bss_start = .;
		*(.bss*) *(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > app
	__heap_start = ALIGN(16);
	__heap_end = 0x43ff0000;
	/DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}
ASSERT(plugin_init == 0x43800000, "plugin_init must be the first byte of the app")
