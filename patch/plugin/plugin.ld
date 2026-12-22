/* Stage-1 plugin layout (dpos350p/docs/22_plugin_plan.md step 1).
 * 0x43100000..0x431fffff  code + data + bss (1 MB); loaded part = .text + .data, entry (plugin_init) at offset 0
 * 0x43200000..0x43ffffff  snapshot area (21_protocol.md §5.2), not described here
 * 0x430f0000              stage-0 FIL object (below us) */
MEMORY { plugin (rwx) : ORIGIN = 0x43100000, LENGTH = 0x00100000 }
ENTRY(plugin_init)
SECTIONS {
	.text : {
		__load_start = .;
		KEEP(*(.text.plugin_init))
		*(.text*)
		*(.rodata*)
	} > plugin
	.data : ALIGN(4) { *(.data*) . = ALIGN(4); } > plugin
	__load_end = .;
	.bss (NOLOAD) : ALIGN(4) {
		__bss_start = .;
		*(.bss*) *(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > plugin
	/DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}
__snap_base = 0x43200000;
ASSERT(ADDR(.text) == 0x43100000 && plugin_init == 0x43100000, "plugin_init must be the first byte of the image")
ASSERT(__bss_end <= __snap_base, "plugin code+data+bss overlap the snapshot area at 0x43200000")
ASSERT(__load_end - 0x43100000 <= 0x00800000, "loaded part exceeds the stage-0 limit of 8 MB")
