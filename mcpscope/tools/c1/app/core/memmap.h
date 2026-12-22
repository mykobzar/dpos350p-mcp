/* DRAM map of the bare app and the deep-record area for mode R2 (docs/58_memory_map.md, docs/51 1.6).
 * After takeover all 64 MiB of DRAM are ours (fw/hw_state.md §8). memmap_init() builds the table of what is in use
 * (app image + BSS, own heap, framebuffer as DE2 scans it, crash record, pool 1 as far as mem_alloc used it, regions the
 * launcher passed), checks that nothing overlaps; memmap_rec_claim() hands the rest out as a list of extents for R2. */
#ifndef MEMMAP_H
#define MEMMAP_H
#include "hw.h"

enum mm_kind {
	MM_DEAD = 0,      /* stock firmware image/data/stacks: dead after takeover, free for us */
	MM_APP,           /* our image + BSS (stacks, MMU table) */
	MM_HEAP,          /* own heap after BSS (mem_alloc pool A) */
	MM_POOL1,         /* mem_alloc pool B: the part already handed out */
	MM_FB,            /* framebuffer scanned by DE2 */
	MM_CRASH,         /* crash record + breadcrumbs (survive a watchdog reset) */
	MM_RESERVED,      /* memmap_reserve(): e.g. boot info / calibration from the launcher (docs/57) */
	MM_STOCK_CSI,     /* last stock CSI DMA target: excluded while the CSI may still write there */
	MM_REC,           /* claimed for R2 */
};

struct mm_region { u32 lo, hi; u8 kind; const char *name; };
struct mm_extent { u32 addr, len; };

#define MM_MAX_REGIONS 24
#define MM_REC_MAX_EXT 8
#define MM_MAX_USR     4                        /* memmap_reserve() rows */

#define MEMMAP_WHY 1                            /* struct mm_why, mm_claim_why_text (T-039) */
/* Why the table is not usable / why memmap_rec_claim() gave nothing (T-039): the first problem found. */
enum mm_why_code {
	MM_WHY_NONE = 0,
	MM_WHY_OVERLAP,   /* two rows in use overlap: [lo, hi) is the common part, kind_a/kind_b the two rows */
	MM_WHY_OUTSIDE,   /* a row [lo, hi) of kind_a lies outside DRAM */
	MM_WHY_LAYOUT,    /* app.ld layout: __bss_end (lo) above __heap_end (hi) or the heap over the crash record */
	MM_WHY_FULL,      /* the table is full: a row may be missing */
	MM_WHY_CLAIMED,   /* already claimed (memmap_rec_release first) */
	MM_WHY_NO_GAP,    /* no free stretch ≥ min_ext (lo) at align (hi) */
};
struct mm_why { u8 what, kind_a, kind_b, pad; u32 lo, hi; };

static inline const char *mm_kind_name(u32 k)
{
	static const char *const n[] = { "dead", "app", "heap", "pool1", "fb", "crash", "reserved", "stock-csi", "rec" };
	return k < sizeof n / sizeof n[0] ? n[k] : "?";
}

/* Build the table; → 0 ok, else the number of problems found (overlaps, outside DRAM); details in memmap_table(). */
int memmap_init(void);
const struct mm_region *memmap_table(u32 *n);
/* Mark [lo, hi) as used (4 KiB rounded out) for good: every later memmap_init()/memmap_rec_claim() keeps it out.
 * → 0 ok, -1 overlaps something in use / outside DRAM / table full. */
int memmap_reserve(u32 lo, u32 hi, const char *name);
/* Claim every free stretch of DRAM of at least min_ext bytes, each aligned to `align` (power of 2, ≥ 64), largest first,
 * at most max extents. Pool 1 of mem_alloc is closed at its current end (later allocations go to the heap only).
 * The caller must not have CSI capture / the CSI ring / a buffer stream running in pool 0 (they use the same memory).
 * → total bytes claimed. 0 = nothing claimed: already claimed, problems in the table or nothing free; then (if max ≥ 2)
 * ext[0] = { enum mm_why_code, number of problems }, ext[1] = { lo, hi } and (max ≥ 3) ext[2] = { kind_a, kind_b } of the
 * first problem (struct mm_why) — the caller can name the reason without another call into memmap. */
u32 memmap_rec_claim(struct mm_extent *ext, u32 max, u32 align, u32 min_ext);
/* Text of a failed memmap_rec_claim (ext as it left it, max ≥ 3) for the error answer: ≤ 63 characters (proto.c send_error
 * sends 64 bytes of text). → detail word: enum mm_why_code | min(problems, 255) << 8. */
int ksnprintf(char *buf, u32 size, const char *fmt, ...);   /* lib.c (also in hw.h; PC harnesses with their own hw.h) */
static inline u16 mm_claim_why_text(const struct mm_extent *e, char *buf, u32 size)
{
	u32 w = e[0].addr, n = e[0].len, lo = e[1].addr, hi = e[1].len;
	const char *ka = mm_kind_name(e[2].addr), *kb = mm_kind_name(e[2].len);
	if (w == MM_WHY_OVERLAP)
		ksnprintf(buf, size, "memmap: %u problems, overlap %s/%s at %08x", n, ka, kb, lo);
	else if (w == MM_WHY_OUTSIDE)
		ksnprintf(buf, size, "memmap: %u problems, %s row outside DRAM at %08x", n, ka, lo);
	else if (w == MM_WHY_LAYOUT)
		ksnprintf(buf, size, "memmap: %u problems, app layout bss %08x heap %08x", n, lo, hi);
	else if (w == MM_WHY_FULL)
		ksnprintf(buf, size, "memmap: %u problems, table full", n);
	else if (w == MM_WHY_CLAIMED)
		ksnprintf(buf, size, "memmap: record memory already claimed");
	else
		ksnprintf(buf, size, "no free memory for the record (memmap: no %u KiB stretch)", lo >> 10);
	return (u16)(w | (n < 255 ? n : 255) << 8);
}
void memmap_rec_release(void);              /* give pool 1 back to mem_alloc; extents no longer ours */
int memmap_rec_overlaps(u32 lo, u32 hi);    /* 1 if [lo, hi) touches a claimed extent (owner.c) */
int memmap_in_rec(u32 addr, u32 len);       /* 1 if [addr, addr+len) lies inside one claimed extent */
u32 memmap_free_bytes(u32 align, u32 min_ext);   /* what memmap_rec_claim would give now (no side effects) */

/* mem.c: pool 1 cursor control for memmap (not for apps) */
u32 mem_pool1_cur(void);                    /* first byte not handed out yet */
void mem_pool1_close(u32 at);               /* mem_alloc stops handing pool 1 out at `at` (≥ cursor) */
void mem_pool1_reopen(void);
#endif
