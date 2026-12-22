/* DRAM map and the deep-record area for R2 (docs/58_memory_map.md). Evidence for every fixed address: fw/hw_state.md §8,
 * core/app.ld, core/hw.h, core/fb.c, core/mmu.c, core/fpga_csi.c; stock addresses from dpos350p/dpos_named.c via hw_state.md.
 *
 * Used (never handed to R2):
 *   app image + BSS     0x43800000 .. __bss_end            (app.ld; stacks and the MMU table are in BSS)
 *   own heap            __heap_start .. 0x43FF0000         (app.ld; mem_alloc pool A — whole, it has no free())
 *   crash + breadcrumbs 0x43FF0000 .. 0x43FF1000           (hw.h CRASH_ADDR, BC_ADDR)
 *   framebuffer         sections 0x41F00000 .. 0x42100000  (mmu.c non-cacheable; stock front buffer 0x41fb8fe8, fb.c)
 *                       + the buffer DE2 really scans, if fb_init found another one
 *   pool 1, handed out  0x42F00000 .. mem_pool1_cur()      (hw.h, mem.c; e.g. the DPS2 stream ring of stream.c)
 *   stock CSI target    0x42df76d4 .. + 8 × 0x2134         only while CH_BUFA still points there (hw_state.md §7)
 *   memmap_reserve()    e.g. boot info / calibration left by the launcher (docs/57)
 * Not used by default: 0x40000000..0x40100000 (stock image, dead after takeover, kept out "just in case" as before;
 * MM_USE_LOW_MB 1 adds it, 🟡). Everything else is free for R2. */
#include "memmap.h"
#include "bootinfo.h"

#ifndef MM_USE_LOW_MB
#define MM_USE_LOW_MB 0
#endif

#define FB_SEC_LO      0x41F00000u
#define FB_SEC_HI      0x42100000u
#define CRASH_HI       0x43FF1000u
#define STOCK_CSI_LO   0x42df7000u              /* 0x42df76d4 rounded down to 4 KiB */
#define STOCK_CSI_HI   0x42e09000u              /* 0x42df76d4 + 8 × 0x2134 = 0x42e08074, rounded up */
#define CSI_CH_BUFA    0x01CB4050u              /* fpga_csi.c CH_BUFA: address >> 2 */
#define CCU_BUS_GATE1  0x01C20064u              /* bit 8 = CSI (fpga_csi.c) */
#define CCU_BUS_RST1   0x01C202C4u

extern char __load_start[], __bss_end[], __heap_start[], __heap_end[];

static struct mm_region tab[MM_MAX_REGIONS];
static u32 ntab, problems;
static struct mm_region usr[MM_MAX_USR];        /* memmap_reserve() rows: build() adds them every time (T-039) */
static u32 nusr;
static struct mm_why why1;                      /* first problem check() found (T-039) */
static struct mm_extent rec[MM_REC_MAX_EXT];
static u32 nrec;

static int add(u32 lo, u32 hi, u8 kind, const char *name)
{
	if (ntab >= MM_MAX_REGIONS || hi <= lo)
		return -1;
	tab[ntab++] = (struct mm_region){ lo, hi, kind, name };
	return 0;
}

static int overlaps(u32 a0, u32 a1, u32 b0, u32 b1) { return a0 < b1 && b0 < a1; }

/* The stock firmware's last CSI frame target: excluded only while the CSI still points there (our driver moves BUFA
 * into pool 0 on its first use). Peripheral read only if its clock gate and reset are on. */
static int stock_csi_live(void)
{
	u32 a;
	if (!(REG32(CCU_BUS_GATE1) & (1u << 8)) || !(REG32(CCU_BUS_RST1) & (1u << 8)))
		return 0;
	a = REG32(CSI_CH_BUFA) << 2;
	return a >= STOCK_CSI_LO && a < STOCK_CSI_HI;
}

static void sort_tab(void)
{
	for (u32 i = 1; i < ntab; i++)
		for (u32 j = i; j > 0 && tab[j].lo < tab[j - 1].lo; j--) {
			struct mm_region t = tab[j];
			tab[j] = tab[j - 1];
			tab[j - 1] = t;
		}
}

static void build(void)
{
	const struct fb_info *f = fb_info();
	u32 fb_lo = f->addr, fb_hi = f->addr + f->stride * f->height;
	u32 p1 = mem_pool1_cur();

	ntab = 0;
	add((u32)__load_start, (u32)__bss_end, MM_APP, "app image + bss");
	add(((u32)__heap_start + 4095u) & ~4095u, (u32)__heap_end, MM_HEAP, "own heap");
	add(CRASH_ADDR, CRASH_HI, MM_CRASH, "crash record + breadcrumbs");
	add(FB_SEC_LO, FB_SEC_HI, MM_FB, "framebuffer sections (non-cacheable)");
	if (fb_lo && (fb_lo < FB_SEC_LO || fb_hi > FB_SEC_HI))
		add(fb_lo & ~4095u, (fb_hi + 4095u) & ~4095u, MM_FB, "framebuffer (DE2 scanout)");
	if (p1 > MEM_POOL1_LO)
		add(MEM_POOL1_LO, (p1 + 4095u) & ~4095u, MM_POOL1, "pool 1 handed out");
	if (bootinfo_pool1_hi() < MEM_POOL1_HI)
		add(bootinfo_pool1_hi(), MEM_POOL1_HI, MM_RESERVED, "launcher boot area (docs/57)");
	if (stock_csi_live())
		add(STOCK_CSI_LO, STOCK_CSI_HI, MM_STOCK_CSI, "stock CSI DMA target");
	if (!MM_USE_LOW_MB)
		add(DRAM_LO, MEM_POOL0_LO, MM_DEAD, "stock image (kept out)");
	for (u32 i = 0; i < nusr; i++)
		add(usr[i].lo, usr[i].hi, usr[i].kind, usr[i].name);
}

static void note(u32 bad, u8 what, u32 lo, u32 hi, u8 ka, u8 kb)
{
	if (!bad)
		why1 = (struct mm_why){ what, ka, kb, 0, lo, hi };
}

/* Count problems; the first one goes to why1. A row of kind MM_DEAD is free memory kept out on purpose: anything may lie on
 * it (memmap_reserve() allows that too). Two framebuffer rows may overlap each other by design; MM_REC rows are ours. */
static u32 check(void)
{
	u32 bad = 0;
	why1 = (struct mm_why){ 0 };
	if (ntab >= MM_MAX_REGIONS) {               /* add() may have dropped a row: the map is not complete */
		note(bad, MM_WHY_FULL, 0, 0, 0, 0);
		bad++;
	}
	for (u32 i = 0; i < ntab; i++) {
		if (tab[i].lo < DRAM_LO || tab[i].hi > DRAM_HI) {
			note(bad, MM_WHY_OUTSIDE, tab[i].lo, tab[i].hi, tab[i].kind, 0);
			bad++;
		}
		for (u32 j = i + 1; j < ntab; j++) {
			u8 a = tab[i].kind, b = tab[j].kind;
			if (a == MM_REC || b == MM_REC || a == MM_DEAD || b == MM_DEAD || (a == MM_FB && b == MM_FB))
				continue;
			if (overlaps(tab[i].lo, tab[i].hi, tab[j].lo, tab[j].hi)) {
				note(bad, MM_WHY_OVERLAP, tab[j].lo > tab[i].lo ? tab[j].lo : tab[i].lo,
				     tab[j].hi < tab[i].hi ? tab[j].hi : tab[i].hi, a, b);
				bad++;
			}
		}
	}
	if ((u32)__bss_end > (u32)__heap_end || (u32)__heap_end > CRASH_ADDR) {
		note(bad, MM_WHY_LAYOUT, (u32)__bss_end, (u32)__heap_end, MM_APP, MM_HEAP);
		bad++;
	}
	return bad;
}

int memmap_init(void)
{
	nrec = 0;
	build();
	sort_tab();
	problems = check();
	return (int)problems;
}

const struct mm_region *memmap_table(u32 *n)
{
	if (n)
		*n = ntab;
	return tab;
}

int memmap_reserve(u32 lo, u32 hi, const char *name)
{
	if (lo < DRAM_LO || hi > DRAM_HI || hi <= lo || nusr >= MM_MAX_USR)
		return -1;
	lo &= ~4095u;
	hi = (hi + 4095u) & ~4095u;
	for (u32 i = 0; i < ntab; i++)
		if (tab[i].kind != MM_DEAD && overlaps(lo, hi, tab[i].lo, tab[i].hi))
			return -1;
	if (add(lo, hi, MM_RESERVED, name))
		return -1;
	usr[nusr++] = (struct mm_region){ lo, hi, MM_RESERVED, name };
	sort_tab();
	return 0;
}

/* Free stretches between used rows (tab sorted, rows may overlap), aligned, ≥ min_ext; largest first. */
static u32 gaps(struct mm_extent *e, u32 max, u32 align, u32 min_ext)
{
	struct mm_extent all[MM_MAX_REGIONS + 1];
	u32 n = 0, pos = DRAM_LO;
	if (align < 64 || (align & (align - 1)))
		align = 64;
	for (u32 i = 0; i <= ntab; i++) {
		u32 lo = i < ntab ? tab[i].lo : DRAM_HI, hi = i < ntab ? tab[i].hi : DRAM_HI;
		if (i < ntab && tab[i].kind == MM_REC)
			continue;
		if (lo > pos) {
			u32 a = (pos + align - 1) & ~(align - 1), b = lo & ~(align - 1);
			if (b > a && b - a >= min_ext && n < MM_MAX_REGIONS + 1)
				all[n++] = (struct mm_extent){ a, b - a };
		}
		if (hi > pos)
			pos = hi;
	}
	for (u32 i = 1; i < n; i++)
		for (u32 j = i; j > 0 && all[j].len > all[j - 1].len; j--) {
			struct mm_extent t = all[j];
			all[j] = all[j - 1];
			all[j - 1] = t;
		}
	if (n > max)
		n = max;
	for (u32 i = 0; i < n; i++)
		e[i] = all[i];
	return n;
}

u32 memmap_free_bytes(u32 align, u32 min_ext)
{
	struct mm_extent e[MM_REC_MAX_EXT];
	u32 n, t = 0;
	if (!ntab)
		memmap_init();
	n = gaps(e, MM_REC_MAX_EXT, align, min_ext);
	for (u32 i = 0; i < n; i++)
		t += e[i].len;
	return t;
}

u32 memmap_rec_claim(struct mm_extent *ext, u32 max, u32 align, u32 min_ext)
{
	u32 t = 0;
	if (max > MM_REC_MAX_EXT)
		max = MM_REC_MAX_EXT;
	if (nrec) {
		why1 = (struct mm_why){ MM_WHY_CLAIMED, 0, 0, 0, 0, 0 };
		problems = 0;
		goto fail;
	}
	/* fresh view: pool 1 cursor, framebuffer and the CSI may have changed since memmap_init. build() adds the launcher area
	 * and the memmap_reserve() rows itself (before T-039 the MM_RESERVED rows were also copied over the new table, so the
	 * launcher area stood twice → check() counted the overlap → no record on every C4 start, r7 S6/S7). */
	build();
	sort_tab();
	problems = check();
	if (problems)
		goto fail;
	mem_pool1_close((mem_pool1_cur() + 4095u) & ~4095u);
	nrec = gaps(rec, max, align, min_ext);
	for (u32 i = 0; i < nrec; i++) {
		ext[i] = rec[i];
		t += rec[i].len;
		add(rec[i].addr, rec[i].addr + rec[i].len, MM_REC, "Р2 record");
	}
	sort_tab();
	if (nrec)
		return t;
	mem_pool1_reopen();
	why1 = (struct mm_why){ MM_WHY_NO_GAP, 0, 0, 0, min_ext, align };
fail:
	if (max >= 2) {                             /* the reason for the caller (memmap.h) */
		ext[0] = (struct mm_extent){ why1.what, problems };
		ext[1] = (struct mm_extent){ why1.lo, why1.hi };
		if (max >= 3)
			ext[2] = (struct mm_extent){ why1.kind_a, why1.kind_b };
	}
	return 0;
}

void memmap_rec_release(void)
{
	u32 j = 0;
	for (u32 i = 0; i < ntab; i++)
		if (tab[i].kind != MM_REC)
			tab[j++] = tab[i];
	ntab = j;
	nrec = 0;
	mem_pool1_reopen();
}

/* 1 if [lo, hi) touches any claimed R2 extent (owner.c) */
int memmap_rec_overlaps(u32 lo, u32 hi)
{
	for (u32 i = 0; i < nrec; i++)
		if (lo < rec[i].addr + rec[i].len && rec[i].addr < hi)
			return 1;
	return 0;
}

int memmap_in_rec(u32 addr, u32 len)
{
	for (u32 i = 0; i < nrec; i++)
		if (addr >= rec[i].addr && len <= rec[i].len && addr - rec[i].addr <= rec[i].len - len)
			return 1;
	return 0;
}
