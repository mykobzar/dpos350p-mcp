/* mcpscope loader (stage L1). BASIS: patch/plugin/plugin.ld (r7j, sha256 prefix 82f9f855b37ed097); added:
 * image descriptor .rodata.ldr_desc - right after plugin_init, within the first 4096 bytes of the body (per the loader spec; ldr.h LDR_DESC_SCAN).
 * 0x43100000..0x431fffff  code + data + bss (1 MB); loaded part = .text + .data, entry (plugin_init) at offset 0
 * 0x43200000..            free DRAM (r7j: snapshot / design staging), PROTO_TX_ADDR 0x43400000 */
MEMORY { plugin (rwx) : ORIGIN = 0x43100000, LENGTH = 0x00100000 }
ENTRY(plugin_init)
SECTIONS {
	.text : {
		__load_start = .;
		KEEP(*(.text.plugin_init))
		. = ALIGN(4);
		__ldr_desc = .;
		KEEP(*(.rodata.ldr_desc))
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
ASSERT(ldr_self_desc == __ldr_desc && __ldr_desc - 0x43100000 + 40 <= 4096, "the descriptor must be in the first 4096 bytes")
ASSERT(__bss_end <= __snap_base, "loader code+data+bss overlap 0x43200000")
ASSERT(__load_end - 0x43100000 <= 0x00800000, "loaded part exceeds the stage-0 limit of 8 MB")
ASSERT(sp_rr_end - sp_rr_start <= 0x1000, "2.5.0: the restart routine exceeds SP_RR_CODE_MAX (0x43ff8000..0x43ff8fff, below the move list)")
ASSERT((sp_rr_end - sp_rr_start) % 4 == 0, "2.5.0: the restart routine is copied in words")
