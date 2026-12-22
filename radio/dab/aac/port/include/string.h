/* R4-g. string.h for faad2: memcpy/memset/memcmp are provided by the environment (in the app — common/app/core/lib.c; on the PC — libc;
   in the trial image — port/aac_mem.c), memmove → aac_memmove (port/aac_libc.c). */
#ifndef AAC_PORT_STRING_H
#define AAC_PORT_STRING_H
#include <stddef.h>
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
void *aac_memmove(void *d, const void *s, size_t n);
#define memmove(d, s, n) aac_memmove(d, s, n)
#endif
