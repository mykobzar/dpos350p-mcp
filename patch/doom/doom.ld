/* DOOM for the launcher (dpos350p/docs/23_launcher_plan.md L6), same layout as app.ld: /apps/*.BIN, header v2, region 0x43800000..0x43feffff.
 * Same conventions as plugin.ld: plugin_init first, loaded part = .text + .data, BSS cleared by the app itself. */
MEMORY { app (rwx) : ORIGIN = 0x43800000, LENGTH = 0x007f0000 }
ENTRY(plugin_init)
SECTIONS {
	.text : {
		__load_start = .;
		KEEP(*(.text.plugin_init))
		*(.text*)
		KEEP(*(.init)) KEEP(*(.fini))
		*(.rodata*)
	} > app
	.data : ALIGN(8) { *(.data*) *(.sdata*) . = ALIGN(8); __init_array_start = .; KEEP(*(.init_array*)) __init_array_end = .; __preinit_array_start = .; __preinit_array_end = .; __fini_array_start = .; KEEP(*(.fini_array*)) __fini_array_end = .; . = ALIGN(4); } > app
	__load_end = .;
	.bss (NOLOAD) : ALIGN(4) {
		__bss_start = .;
		*(.bss*) *(.sbss*) *(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > app
	__heap_start = ALIGN(16);
	__heap_end = 0x43ff0000;
	/DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}
ASSERT(plugin_init == 0x43800000, "plugin_init must be the first byte of the app")
