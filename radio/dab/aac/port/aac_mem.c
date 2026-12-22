/* R4-g. memcpy/memset/memcmp — only for the trial image (test/). In the app they come from common/app/core/lib.c,
   do NOT include this file there (duplicate definition). The algorithm is as in core/lib.c (16-byte words when aligned),
   so that the instruction count in the emulator matches the app. */
#include <stddef.h>
#include <stdint.h>

void *memset(void *d, int c, size_t n)
{
	uint8_t *p = d;
	uint32_t w = (uint8_t)c * 0x01010101u;
	while (n && ((uintptr_t)p & 3)) { *p++ = (uint8_t)c; n--; }
	for (; n >= 16; n -= 16, p += 16) {
		((uint32_t *)(void *)p)[0] = w; ((uint32_t *)(void *)p)[1] = w;
		((uint32_t *)(void *)p)[2] = w; ((uint32_t *)(void *)p)[3] = w;
	}
	while (n--) *p++ = (uint8_t)c;
	return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
	uint8_t *dp = d;
	const uint8_t *sp = s;
	if ((((uintptr_t)dp | (uintptr_t)sp) & 3) == 0) {
		for (; n >= 16; n -= 16, dp += 16, sp += 16) {
			const uint32_t *a = (const uint32_t *)(const void *)sp;
			uint32_t *b = (uint32_t *)(void *)dp;
			uint32_t x = a[0], y = a[1], z = a[2], w = a[3];
			b[0] = x; b[1] = y; b[2] = z; b[3] = w;
		}
	}
	while (n--) *dp++ = *sp++;
	return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	for (; n; n--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}
