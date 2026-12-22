/* R4-g. What faad2 is missing from libc (except mem{cpy,set,cmp}, provided by the environment): memmove, qsort, fprintf counter. */
#include <stddef.h>
#include <stdint.h>

unsigned aac_port_nwarn;

void *aac_memmove(void *d, const void *s, size_t n)
{
	uint8_t *dp = d;
	const uint8_t *sp = s;
	if (dp < sp) {
		if ((((uintptr_t)dp | (uintptr_t)sp) & 3) == 0)          /* faad2: real_t buffers, aligned */
			for (; n >= 4; n -= 4, dp += 4, sp += 4)
				*(uint32_t *)(void *)dp = *(const uint32_t *)(const void *)sp;
		while (n--) *dp++ = *sp++;
	}
	else if (dp > sp) {
		if ((((uintptr_t)dp | (uintptr_t)sp | n) & 3) == 0)
			for (; n >= 4; n -= 4)
				*(uint32_t *)(void *)(dp + n - 4) = *(const uint32_t *)(const void *)(sp + n - 4);
		while (n--) dp[n] = sp[n];
	}
	return d;
}

/* Insertion sort: faad2 sorts ≤ 64 elements (sbr_fbt.c — SBR bands) and only while parsing the SBR header.
   For integer keys the result is the same as with any qsort. */
void aac_qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
	uint8_t *a = base, tmp[16];
	if (sz > sizeof tmp)
		return;                                   /* in faad2 sz = 1 or 4 */
	for (size_t i = 1; i < n; i++) {
		size_t j = i;
		for (size_t k = 0; k < sz; k++) tmp[k] = a[i * sz + k];
		while (j > 0 && cmp(a + (j - 1) * sz, tmp) > 0) {
			for (size_t k = 0; k < sz; k++) a[j * sz + k] = a[(j - 1) * sz + k];
			j--;
		}
		for (size_t k = 0; k < sz; k++) a[j * sz + k] = tmp[k];
	}
}
