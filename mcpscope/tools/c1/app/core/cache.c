/* Cache maintenance (ARMv7, Cortex-A7: 64-byte lines in L1 D and L2). */
#include "hw.h"

#define LINE 64u

#define RANGE_OP(name, crm)                                                     \
	void name(const void *p, u32 len)                                       \
	{                                                                       \
		u32 a = (u32)p & ~(LINE - 1), e = (u32)p + len;                 \
		for (; a < e; a += LINE)                                        \
			__asm__ volatile("mcr p15, 0, %0, c7, " #crm ", 1" :: "r"(a) : "memory"); \
		__asm__ volatile("dsb" ::: "memory");                           \
	}

static RANGE_OP(op_clean, c10)        /* DCCMVAC */
static RANGE_OP(op_inval, c6)         /* DCIMVAC */
static RANGE_OP(op_clean_inval, c14)  /* DCCIMVAC */

void dcache_clean(const void *p, u32 len) { op_clean(p, len); }
/* Note: partial lines at the ends are invalidated too; callers keep DMA buffers line-aligned. */
void dcache_invalidate(void *p, u32 len) { op_inval(p, len); }
void dcache_clean_invalidate(void *p, u32 len) { op_clean_inval(p, len); }

/* Clean + invalidate every data/unified cache level by set/way (as Linux v7_flush_dcache_all). */
void dcache_clean_invalidate_all(void)
{
	u32 clidr, level;
	__asm__ volatile("dmb\n\tmrc p15, 1, %0, c0, c0, 1" : "=r"(clidr));
	u32 loc = (clidr >> 24) & 7;
	for (level = 0; level < loc; level++) {
		u32 ctype = (clidr >> (level * 3)) & 7;
		if (ctype < 2)
			continue;                                 /* no cache or I only */
		u32 ccsidr;
		__asm__ volatile("mcr p15, 2, %1, c0, c0, 0\n\tisb\n\tmrc p15, 1, %0, c0, c0, 0"
				 : "=r"(ccsidr) : "r"(level << 1));
		u32 lsh = (ccsidr & 7) + 4;
		u32 ways = ((ccsidr >> 3) & 0x3ff);
		u32 sets = ((ccsidr >> 13) & 0x7fff);
		u32 wsh = ways ? (u32)__builtin_clz(ways) : 0;
		for (int w = (int)ways; w >= 0; w--)
			for (int s = (int)sets; s >= 0; s--) {
				u32 v = (level << 1) | ((u32)w << wsh) | ((u32)s << lsh);
				__asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(v) : "memory");   /* DCCISW */
			}
	}
	__asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n\tdsb\n\tisb" :: "r"(0) : "memory");
}

void icache_invalidate_all(void)
{
	__asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n\t"     /* ICIALLU */
			 "mcr p15, 0, %0, c7, c5, 6\n\t"     /* BPIALL */
			 "dsb\n\tisb" :: "r"(0) : "memory");
}
