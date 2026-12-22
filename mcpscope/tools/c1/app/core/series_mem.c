/* P-9 B1b: series memory (series_mem.h). The second chunk is taken from the memory map (memmap_rec_claim — the same allocation as for R2, docs/58):
 * the map itself excludes the app, the heap, the crash record, the frame buffer (and the one DE2 actually shows), the handed-out pool 1,
 * the loader area and the stock firmware's CSI target while CH_BUFA points there (memmap.c build). Of the chunks handed out, the
 * largest outside pool 0 is taken; the others are released together with it (memmap_rec_release). Map with errors or nothing free — pool 0 only.
 * Pitfall: before the app's first capture the stock firmware's CSI target (0x42df7000 … 0x42e09000) splits the second chunk —
 * it is smaller then (276 frames of 8 lines instead of 298), and "fits" in the SERIES_ARM reply says so honestly. */
#include "series_mem.h"
#include "memmap.h"
#include "fpga_csi.h"

static int claimed;

void series_mem_put(void)
{
	if (claimed)
		memmap_rec_release();
	claimed = 0;
}

void series_mem_get(u32 fb, struct ser_mem *m)
{
	struct mm_extent e[MM_REC_MAX_EXT];

	series_mem_put();
	m->base1 = CAP_BUF_LO;
	m->n1 = fb ? (CAP_BUF_HI - CAP_BUF_LO) / fb : 0;
	m->base2 = m->n2 = 0;
	if (!fb)
		return;
	memset(e, 0, sizeof e);
	if (!memmap_rec_claim(e, MM_REC_MAX_EXT, 64, fb))
		return;                                 /* refused: e[] is the reason, not chunks */
	claimed = 1;
	for (u32 i = 0; i < MM_REC_MAX_EXT && e[i].len; i++) {   /* the largest first (memmap.c gaps) */
		u32 a = e[i].addr, z = e[i].addr + e[i].len;
		if (a < CAP_BUF_HI && z > CAP_BUF_LO)
			continue;                           /* pool 0 is the first chunk */
		if (a < CAP_BUF_LO || z > MEM_POOL1_HI || (a & 63) || e[i].len < fb)
			continue;
		m->base2 = a;
		m->n2 = e[i].len / fb;
		return;
	}
	series_mem_put();
}
