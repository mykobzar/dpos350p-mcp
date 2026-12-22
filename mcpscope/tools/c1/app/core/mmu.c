/* Own MMU table (short descriptors, 1 MB sections, flat 1:1). Stock table: 0x42e38000, all 4 GB strongly ordered except
 * SRAM 0..1 MB and DRAM 0x40000000..0x44000000 write-back, domain 0 manager (FUN_40042a60, hw_state.md §2).
 * Ours: peripherals Device + XN, DRAM normal WB-WA, framebuffer sections normal non-cacheable, everything else faults. */
#include "hw.h"

#define SEC        0x00002u
#define B          0x00004u
#define C          0x00008u
#define XN         0x00010u
#define AP_RW      0x00c00u      /* AP[1:0] = 11: full access */
#define TEX1       0x01000u
#define S_DEVICE   (SEC | B | XN | AP_RW)                /* shareable Device */
#define S_NORMAL   (SEC | TEX1 | C | B | AP_RW)          /* normal, outer+inner WB write-allocate */
#define S_NC       (SEC | TEX1 | AP_RW)                  /* normal non-cacheable */

static u32 ttb[4096] ALIGNED(16384);

/* sections holding the stock front buffer 0x41fb8fe8 + 1022*600*2: 0x41f, 0x420 */
#define FB_SEC_LO 0x41fu
#define FB_SEC_HI 0x420u

#ifndef MMU_OWN
#define MMU_OWN 1      /* own table works with the fixed order (DACR manager until TLB is clean), checked on the device 2026-11-08 */
#endif

/* CP15 state at entry, for the screen / MEM_READ: SCTLR (V already cleared by start.S), ACTLR, TTBCR, TTBR0, DACR, PRRR,
 * NMRR, stock VBAR */
u32 mmu_diag[8];

/* Why the first own-table attempt hung (2026-11-08, breadcrumbs 0x1032 → never 0x1033), hw_state.md §1a:
 * the stock table marks every section XN (0xc12 | attr << 2, FUN_400429e4) and works only because domain 0 is manager
 * (DACR = 3, XN not checked). We wrote TTBR0 and then DACR = 1 (client) BEFORE TLBIALL: the TLB still held the stock
 * entries (XN = 1) for our code and vectors, the ISB refetched the next instruction through such an entry → prefetch
 * abort; the vector fetch faults the same way → endless abort loop, no crash record, watchdog reset.
 * Fixed order: switch the table and flush the TLB while still manager; only then client. */
void mmu_init(void)
{
	u32 i, sctlr;
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(mmu_diag[0]));
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(mmu_diag[1]));
	__asm__ volatile("mrc p15, 0, %0, c2, c0, 2" : "=r"(mmu_diag[2]));
	__asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(mmu_diag[3]));
	__asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(mmu_diag[4]));
	__asm__ volatile("mrc p15, 0, %0, c10, c2, 0" : "=r"(mmu_diag[5]));
	__asm__ volatile("mrc p15, 0, %0, c10, c2, 1" : "=r"(mmu_diag[6]));
	extern u32 vbar_stock;
	mmu_diag[7] = vbar_stock;                   /* read in start.S before ours was set */
	if (!MMU_OWN) {
		__asm__ volatile("mcr p15, 0, %0, c3, c0, 0\n\tisb" :: "r"(3u) : "memory");   /* DACR manager, as the firmware */
		return;
	}
	for (i = 0; i < 4096; i++) {
		if (i < 0x400)
			ttb[i] = (i << 20) | S_DEVICE;          /* SRAM, peripherals, DE, ... */
		else if (i < 0x440)
			ttb[i] = (i << 20) | ((i >= FB_SEC_LO && i <= FB_SEC_HI) ? S_NC : S_NORMAL);
		else
			ttb[i] = 0;                             /* fault: catches stray pointers */
	}
	bc(0x1031);
	dcache_clean(ttb, sizeof ttb);                  /* table to memory by address (walks are non-cacheable) */
	dcache_clean_invalidate_all();                  /* old dirty lines out */
	bc(0x1032);
	/* 1. new table + TLB flush while domain 0 is still MANAGER (stale stock entries have XN = 1) */
	__asm__ volatile(
		"mcr p15, 0, %1, c3, c0, 0\n\t"          /* DACR = 3 (manager), same as the firmware */
		"mcr p15, 0, %0, c2, c0, 2\n\t"          /* TTBCR = 0: TTBR0 only, short descriptors */
		"mcr p15, 0, %2, c2, c0, 0\n\t"          /* TTBR0, walks non-cacheable (as the firmware's) */
		"isb\n\t"
		"mcr p15, 0, %0, c8, c7, 0\n\t"          /* TLBIALL */
		"mcr p15, 0, %0, c7, c5, 6\n\t"          /* BPIALL */
		"dsb\n\tisb" :: "r"(0), "r"(3u), "r"((u32)ttb) : "memory");
	bc(0x1033);
	/* 2. SCTLR: our descriptors use TEX/C/B directly (TRE = 0) and AP[0] as permission (AFE = 0) */
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
	sctlr |= (1u << 0) | (1u << 2) | (1u << 11) | (1u << 12);           /* M, C, Z, I */
	sctlr &= ~((1u << 1) | (1u << 13) | (1u << 25) | (1u << 28) | (1u << 29) | (1u << 30));  /* A, V, EE, TRE, AFE, TE */
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tisb\n\t"
			 "mcr p15, 0, %1, c8, c7, 0\n\t"         /* TLBIALL again: entries cached under the old TRE/AFE */
			 "dsb\n\tisb" :: "r"(sctlr), "r"(0) : "memory");
	bc(0x1034);
	/* 3. only now client: every TLB entry comes from our table (no XN on DRAM) */
	__asm__ volatile("mcr p15, 0, %0, c3, c0, 0\n\tisb" :: "r"(1u) : "memory");
	bc(0x1035);
	icache_invalidate_all();
	/* lines of the framebuffer fetched speculatively while it was still write-back: drop them */
	dcache_clean_invalidate((void *)(FB_SEC_LO << 20), (FB_SEC_HI - FB_SEC_LO + 1) << 20);
	bc(0x1036);
}
