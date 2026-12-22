/* Bump allocator over free DRAM (fw/hw_state.md §Memory map). No free().
 * Pool 0 is not handed out: it is the CSI capture buffer (fpga_csi.h CAP_BUF_LO/HI, fw/core/fpga_csi.md). */
#include "hw.h"
#include "memmap.h"
#include "bootinfo.h"                 /* pool 1 ends below the launcher's boot area while it is used (docs/57 §8) */

extern char __heap_start[], __heap_end[];
static u32 cur[2], end[2];

void *mem_alloc(u32 size, u32 align)
{
	if (!end[0]) {
		cur[0] = (u32)__heap_start; end[0] = (u32)__heap_end;
		cur[1] = MEM_POOL1_LO;       end[1] = bootinfo_pool1_hi();
	}
	if (align < 4)
		align = 4;
	for (int i = 0; i < 2; i++) {
		u32 a = (cur[i] + align - 1) & ~(align - 1);
		if (a >= cur[i] && a + size >= a && a + size <= end[i]) {
			cur[i] = a + size;
			return (void *)a;
		}
	}
	return 0;
}

/* For memmap.c (R2 deep record, docs/58): close pool 1 above what is already handed out. */
static void mem_lazy_init(void)
{
	if (!end[0]) {
		cur[0] = (u32)__heap_start; end[0] = (u32)__heap_end;
		cur[1] = MEM_POOL1_LO;       end[1] = bootinfo_pool1_hi();
	}
}

u32 mem_pool1_cur(void)
{
	mem_lazy_init();
	return cur[1];
}

void mem_pool1_close(u32 at)
{
	mem_lazy_init();
	if (at < cur[1])
		at = cur[1];
	if (at < end[1])
		end[1] = at;
}

void mem_pool1_reopen(void)
{
	mem_lazy_init();
	end[1] = bootinfo_pool1_hi();
}
