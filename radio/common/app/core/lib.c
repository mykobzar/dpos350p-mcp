/* Freestanding helpers: mem*, str*, a small snprintf. */
#include <stdarg.h>
#include "hw.h"

void *memset(void *d, int c, unsigned int n)
{
	u8 *p = d;
	u32 w = (u8)c * 0x01010101u;
	while (n && ((u32)p & 3)) { *p++ = (u8)c; n--; }
	for (; n >= 16; n -= 16, p += 16) {
		((u32 *)p)[0] = w; ((u32 *)p)[1] = w; ((u32 *)p)[2] = w; ((u32 *)p)[3] = w;
	}
	while (n--) *p++ = (u8)c;
	return d;
}

void *memcpy(void *d, const void *s, unsigned int n)
{
	u8 *dp = d;
	const u8 *sp = s;
	if ((((u32)dp | (u32)sp) & 3) == 0) {
		for (; n >= 16; n -= 16, dp += 16, sp += 16) {
			u32 a = ((const u32 *)sp)[0], b = ((const u32 *)sp)[1], c = ((const u32 *)sp)[2], e = ((const u32 *)sp)[3];
			((u32 *)dp)[0] = a; ((u32 *)dp)[1] = b; ((u32 *)dp)[2] = c; ((u32 *)dp)[3] = e;
		}
	}
	while (n--) *dp++ = *sp++;
	return d;
}

int memcmp(const void *a, const void *b, unsigned int n)
{
	const u8 *x = a, *y = b;
	for (; n; n--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

char *strchr(const char *s, int c)                 /* F1.4-Z: needed by FatFs (ff/ff.c, checking the characters of a name) */
{
	for (;; s++) {
		if (*s == (char)c)
			return (char *)s;
		if (!*s)
			return 0;
	}
}

unsigned int strlen(const char *s)
{
	const char *p = s;
	while (*p) p++;
	return (unsigned int)(p - s);
}

struct out { char *b; u32 n, size; };

static void put(struct out *o, char c)
{
	if (o->n + 1 < o->size)
		o->b[o->n] = c;
	o->n++;
}

static int kvsnprintf(char *buf, u32 size, const char *f, va_list ap)
{
	struct out o = { buf, 0, size };
	char tmp[12];
	for (; *f; f++) {
		if (*f != '%') { put(&o, *f); continue; }
		f++;
		int zero = 0, left = 0, width = 0;
		if (*f == '-') { left = 1; f++; }
		if (*f == '0') { zero = 1; f++; }
		while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
		const char *s = tmp;
		int len = 0, neg = 0;
		switch (*f) {
		case 'd': case 'u': case 'x': case 'X': {
			u32 v = va_arg(ap, u32);
			u32 base = (*f == 'x' || *f == 'X') ? 16 : 10;
			if (*f == 'd' && (s32)v < 0) { neg = 1; v = (u32)-(s32)v; }
			char *e = tmp + sizeof tmp, *p = e;
			do { u32 d = v % base; *--p = (char)(d < 10 ? '0' + d : (*f == 'X' ? 'A' : 'a') + d - 10); v /= base; } while (v);
			if (neg) *--p = '-';
			s = p; len = (int)(e - p);
			break;
		}
		case 's': s = va_arg(ap, const char *); if (!s) s = "(null)"; len = (int)strlen(s); break;
		case 'c': tmp[0] = (char)va_arg(ap, int); len = 1; break;
		case '%': tmp[0] = '%'; len = 1; break;
		default: tmp[0] = '?'; len = 1; if (!*f) f--; break;
		}
		if (!left) {
			if (zero && neg && len) { put(&o, '-'); s++; len--; width--; }
			for (; width > len; width--) put(&o, zero ? '0' : ' ');
		}
		for (int i = 0; i < len; i++) put(&o, s[i]);
		for (; left && width > len; width--) put(&o, ' ');
	}
	if (size)
		buf[o.n < size ? o.n : size - 1] = 0;
	return (int)o.n;
}

int ksnprintf(char *buf, u32 size, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = kvsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n;
}

void con_printf(int row, const char *fmt, ...)
{
	char line[CON_COLS + 1];
	va_list ap;
	va_start(ap, fmt);
	kvsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	con_line(row, line);
}

void bc(u32 mark)
{
	volatile u32 *b = (volatile u32 *)BC_ADDR;
	if (b[0] != 0x42435242u) {
		b[0] = 0x42435242u;
		b[1] = 0;
	}
	u32 n = b[1];
	b[2 + (n & 7)] = mark;
	b[1] = n + 1;
	b[10] = 0;
	dcache_clean((const void *)BC_ADDR, 64);
}
