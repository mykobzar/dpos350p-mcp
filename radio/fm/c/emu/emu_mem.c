/* R4-g. memcpy/memset for the trial images (in the app — common/app/core/lib.c). */
#include <stddef.h>
#include <stdint.h>
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void emu_mem(void);
void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void emu_mem(void) {}
