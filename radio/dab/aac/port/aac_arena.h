/* R4-g. Static arena for faad2 (malloc/free/calloc/realloc without libc and without the app heap).
   One instance per program; not thread-safe (the app has no interrupts). Alignment 16 B. */
#ifndef AAC_ARENA_H
#define AAC_ARENA_H
#include <stddef.h>
#include <stdint.h>

#ifndef AAC_ARENA_SIZE
#define AAC_ARENA_SIZE (192u * 1024u)   /* README §3: peak for DAB+ stereo SBR + ps_info (mono+PS) + margin */
#endif

typedef struct {
	uint32_t size;        /* AAC_ARENA_SIZE */
	uint32_t hwm;         /* highest used boundary (bytes from arena start, including block headers) */
	uint32_t inuse;       /* in use now (including headers) */
	uint32_t peak_inuse;  /* highest "in use" */
	uint32_t nalloc;      /* malloc/calloc/realloc calls that returned memory */
	uint32_t nlive;       /* live blocks */
	uint32_t nfail;       /* failures (arena too small) — must be 0 */
} aac_arena_stats_t;

void aac_arena_reset(void);                     /* free everything (after NeAACDecClose or on failure) */
void aac_arena_stats(aac_arena_stats_t *st);
/* Out of memory: if a buffer is set (__builtin_setjmp from aac_dab.c), aac_malloc/calloc/realloc do not return NULL
   (faad2 does not check it) but do __builtin_longjmp(buf, 1). Without a buffer — NULL (outside faad2). */
void aac_arena_set_jmp(void **buf);
/* test only: arena ceiling in bytes (≤ AAC_ARENA_SIZE; 0 — whole arena) */
void aac_arena_test_limit(uint32_t bytes);
#endif
