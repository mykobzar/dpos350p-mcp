/* Fast Rice decoder for the PC (host/dpos2), bit-exact with fpga/scope9/rice_ref.py decode()/decode_bytes().
 * Stream format: fpga/scope9/rice_enc.md §2. Input: whole packets (32-bit words, byte 0 = bits 31..24), e.g. one DPS2
 * payload. Built by host/dpos2/build_rice.sh into _rice_dec.so, used through ctypes (rice_c.py).
 *
 * long rice_decode(in, len, mid, out, cap): returns samples written to out (u8), or < 0:
 *   -1 bad packet header, -2 bad block mode, -3 more samples than cap, -4 truncated input.
 * mid >= 0: out = q = (v + quant(mid)) mod 2^B (the B-bit code of the ADC sample); mid < 0: out = v. */
#include <stdint.h>
#include <stddef.h>

#define QMAX 8

struct br { const uint8_t *p, *end; uint64_t buf; int n; };   /* buf: next bits from bit 63 down, n valid */

static inline void refill(struct br *r)
{
	if (r->n <= 32 && r->p + 4 <= r->end) {
		uint32_t w = (uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16 | (uint32_t)r->p[2] << 8 | r->p[3];
		r->buf |= (uint64_t)w << (32 - r->n);
		r->n += 32;
		r->p += 4;
	}
}

static inline uint32_t peek(const struct br *r, int k) { return (uint32_t)((r->buf >> (63 - k)) >> 1); }   /* k = 0 → 0 */
static inline void skip(struct br *r, int k) { r->buf <<= k; r->n -= k; }

static inline uint32_t take(struct br *r, int k)
{
	uint32_t v;

	refill(r);
	v = peek(r, k);
	skip(r, k);
	return v;
}

static uint32_t quant(uint32_t x, int B)
{
	int sh = 8 - B;
	uint32_t y = x + (sh ? 1u << (sh - 1) : 0);

	return y >= 256 ? (1u << B) - 1 : y >> sh;
}

/* Like rice_decode, but on an error returns the samples of the whole packets before it and the error code in *err (0 ok). */
long rice_decode_upto(const uint8_t *in, size_t len, int mid, uint8_t *out, size_t cap, long *err)
{
	struct br r = { in, in + (len & ~(size_t)3), 0, 0 };
	size_t o = 0, o_ok = 0;
#define FAIL(c) do { *err = (c); return (long)o_ok; } while (0)
	*err = 0;

	while (1) {
		uint32_t hdr, B, order, msk, add, h1 = 0, h2 = 0;
		long bits_left = (long)(r.end - r.p) * 8 + r.n;      /* refills are whole words: we are on a word boundary */
		if (bits_left < 32)
			break;
		hdr = take(&r, 16) << 16;
		hdr |= take(&r, 16);
		if (hdr >> 24 != 0xA5)
			FAIL(-1);
		B = ((hdr >> 21) & 7) + 1;
		order = (hdr >> 19) & 3;
		msk = (1u << B) - 1;
		add = mid >= 0 ? quant((uint32_t)mid, (int)B) : 0;
		for (;;) {
			uint32_t m, nb = 64, j;

			if ((long)(r.end - r.p) * 8 + r.n < 4)
				FAIL(-4);
			m = take(&r, 4);
			if (m == 0xF)
				break;
			if (m == 0xE) {
				nb = take(&r, 6);
				m = take(&r, 4);
			}
			if (m > 9)
				FAIL(-2);
			if (o + nb > cap)
				FAIL(-3);
			for (j = 0; j < nb; j++) {
				uint32_t u, v;

				if (m == 9) {
					u = 0;
				} else if (m == 8) {
					u = take(&r, (int)B);
				} else {
					refill(&r);
					if ((r.buf >> 56) == 0) {             /* q >= 8: 8 zeros, then B bits */
						skip(&r, QMAX);
						u = take(&r, (int)B);
					} else {
						int q = __builtin_clzll(r.buf);
						skip(&r, q + 1);
						u = (uint32_t)q << m | take(&r, (int)m);
					}
				}
				v = ((u >> 1) ^ (0u - (u & 1))) + (order == 0 ? 0 : order == 1 ? h1 : 2 * h1 - h2);
				v &= msk;
				h2 = h1; h1 = v;
				out[o++] = (uint8_t)((v + add) & msk);
			}
			if (r.n < 0)
				FAIL(-4);
		}
		/* END: drop the rest of the current word */
		skip(&r, r.n % 32);
		o_ok = o;
	}
#undef FAIL
	return (long)o;
}

long rice_decode(const uint8_t *in, size_t len, int mid, uint8_t *out, size_t cap)
{
	long err, n = rice_decode_upto(in, len, mid, out, cap, &err);
	return err ? err : n;
}
