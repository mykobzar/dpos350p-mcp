/* R4-g. faad2 allocator over a static arena: contiguous blocks, 16-byte header, first fit,
   merging adjacent free blocks during the search; freeing the last block lowers the top. faad2 makes few calls
   (≈ 40 per decoder open, none during decoding), so a linear scan is sufficient. */
#include "aac_arena.h"
#include <string.h>

#define HDR 16u
typedef struct { uint32_t size, used, pad0, pad1; } blk_t;     /* size — whole block including header, multiple of 16 */

static uint8_t arena[AAC_ARENA_SIZE] __attribute__((aligned(16)));
static uint32_t top;                                          /* end of the last block */
static aac_arena_stats_t st = { AAC_ARENA_SIZE, 0, 0, 0, 0, 0, 0 };
static uint32_t lim = AAC_ARENA_SIZE;
static void **jmpbuf;

void aac_arena_set_jmp(void **buf)
{
	jmpbuf = buf;
}

void aac_arena_test_limit(uint32_t bytes)
{
	lim = bytes && bytes < AAC_ARENA_SIZE ? bytes : AAC_ARENA_SIZE;
}

#ifdef __SANITIZE_ADDRESS__
void __asan_handle_no_return(void);      /* as in the ASan longjmp interceptor: unpoison abandoned stack frames */
#endif

static void *fail(void)
{
	st.nfail++;
	if (jmpbuf) {
		void **b = jmpbuf;
		jmpbuf = 0;
#ifdef __SANITIZE_ADDRESS__
		__asan_handle_no_return();
#endif
		__builtin_longjmp(b, 1);
	}
	return 0;
}

static blk_t *at(uint32_t off) { return (blk_t *)(void *)(arena + off); }

void aac_arena_reset(void)
{
	top = 0;
	st.inuse = 0;
	st.nlive = 0;
}

void aac_arena_stats(aac_arena_stats_t *out)
{
	*out = st;
}

static void account(uint32_t sz)
{
	st.inuse += sz;
	st.nlive++;
	st.nalloc++;
	if (st.inuse > st.peak_inuse)
		st.peak_inuse = st.inuse;
	if (top > st.hwm)
		st.hwm = top;
}

void *aac_malloc(size_t n)
{
	if (n == 0)
		n = 1;
	if (n > lim)
		return fail();
	uint32_t need = ((uint32_t)n + HDR + 15u) & ~15u;
	for (uint32_t off = 0; off < top; off += at(off)->size) {
		blk_t *b = at(off);
		if (b->used)
			continue;
		while (off + b->size < top && !at(off + b->size)->used)   /* merge free neighbours on the right */
			b->size += at(off + b->size)->size;
		if (off + b->size == top) {                               /* free tail — return it to the top */
			top = off;
			break;
		}
		if (b->size >= need) {
			if (b->size - need >= 2 * HDR) {                      /* split off the remainder */
				blk_t *r = at(off + need);
				r->size = b->size - need;
				r->used = 0;
				b->size = need;
			}
			b->used = 1;
			account(b->size);
			return arena + off + HDR;
		}
	}
	if (top > lim || need > lim - top)
		return fail();
	blk_t *b = at(top);
	b->size = need;
	b->used = 1;
	top += need;
	account(need);
	return (uint8_t *)b + HDR;
}

void aac_free(void *p)
{
	if (!p)
		return;
	uint32_t off = (uint32_t)((uint8_t *)p - arena) - HDR;
	blk_t *b = at(off);
	b->used = 0;
	st.inuse -= b->size;
	st.nlive--;
	if (off + b->size == top)
		top = off;
}

void *aac_calloc(size_t m, size_t n)
{
	if (n && m > (size_t)AAC_ARENA_SIZE / n)
		return fail();
	void *p = aac_malloc(m * n);
	if (p)
		memset(p, 0, m * n);
	return p;
}

void *aac_realloc(void *p, size_t n)
{
	if (!p)
		return aac_malloc(n);
	if (n == 0) {
		aac_free(p);
		return 0;
	}
	uint32_t have = at((uint32_t)((uint8_t *)p - arena) - HDR)->size - HDR;
	if (n <= have)
		return p;
	void *q = aac_malloc(n);
	if (q) {
		memcpy(q, p, have);
		aac_free(p);
	}
	return q;
}
