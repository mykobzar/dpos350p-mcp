/* R4-g. stdlib.h for faad2 without libc: malloc/free/calloc/realloc → static arena (port/aac_arena.c), qsort → aac_qsort.
   Names are renamed by macros so that on the PC they do not override the test program's own malloc. */
#ifndef AAC_PORT_STDLIB_H
#define AAC_PORT_STDLIB_H
#include <stddef.h>
void *aac_malloc(size_t n);
void *aac_calloc(size_t m, size_t n);
void *aac_realloc(void *p, size_t n);
void aac_free(void *p);
void aac_qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
#define malloc(n) aac_malloc(n)
#define calloc(m, n) aac_calloc(m, n)
#define realloc(p, n) aac_realloc(p, n)
#define free(p) aac_free(p)
#define qsort(b, n, s, c) aac_qsort(b, n, s, c)
static inline int abs(int x) { return x < 0 ? -x : x; }
#endif
