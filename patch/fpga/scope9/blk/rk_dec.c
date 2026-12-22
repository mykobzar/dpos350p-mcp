/* Fast PC decoder for the block-Rice stream, formats v1 (header 0xA5, fpga/scope9/rice_enc.md) and v2 (header 0xA6,
 * rk_enc.v / rk_ref.py, docs/63 §3) in one loop. Proposed replacement of host/dpos2/rice_dec.c (that file is not changed
 * here); bit-exact with rk_ref.decode() (test: rk_dec_test.py).
 *
 * long rk_decode_upto(in, len, mid, out, cap, err): out = u16 samples; returns samples of the whole packets decoded,
 *   (rk_decode_at: also the bytes and the number of those packets — for resync after a gap, host/dpos2/dps2usb.c)
 *   *err = 0 or -1 bad header, -2 bad mode, -3 cap, -4 truncated.
 * mid >= 0: out = q = (v + m) mod 2^B with m = quant(mid) for B <= 8 (8-bit ADC codes) or mid mod 2^B for B > 8
 *   (B-bit values from block G); mid < 0: out = v.
 * Packet ends: v1 — END (0xF); v2 — END or after 16 blocks; then zeros up to the word boundary. */
#include <stddef.h>
#include <stdint.h>

#define QMAX 8

struct br { const uint8_t *p, *end; uint64_t buf; int n; };

static inline void refill(struct br *r)
{
	while (r->n <= 32 && r->p + 4 <= r->end) {
		uint32_t w = (uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16 | (uint32_t)r->p[2] << 8 | r->p[3];
		r->buf |= (uint64_t)w << (32 - r->n);
		r->n += 32;
		r->p += 4;
	}
}

static inline uint32_t take(struct br *r, int k)
{
	uint32_t v;

	if (!k)
		return 0;
	refill(r);
	v = (uint32_t)(r->buf >> (64 - k));
	r->buf <<= k;
	r->n -= k;
	return v;
}

static uint32_t quant8(uint32_t x, int B)
{
	int sh = 8 - B;
	uint32_t y = x + (sh ? 1u << (sh - 1) : 0);

	return y >= 256 ? (1u << B) - 1 : y >> sh;
}


/* One block of nb samples (T-028: the mode and the predictor order are constants in every instance, so the per-sample loop
 * has no branches on them; one refill per sample: a sample takes at most 8 + B <= 24 bits, refill leaves n >= 33 while input
 * lasts; past the end it reads zeros and r.n goes < 0, which the caller turns into -4). mode 0: m == 9 (all zeros),
 * 1: m == 8 (raw B bits), 2: Rice with parameter k. */
static inline __attribute__((always_inline))
void blk_run(struct br *r, uint32_t nb, int mode, uint32_t order, uint32_t B, uint32_t k, uint32_t msk, uint32_t add,
             uint32_t *ph1, uint32_t *ph2, uint16_t *out)
{
	uint32_t h1 = *ph1, h2 = *ph2, j;

	if (mode == 0 && order < 2) {                              /* all zeros: u = 0 → every v = (order 1: h1, order 0: 0) */
		uint16_t c = (uint16_t)(((order ? h1 : 0) + add) & msk);

		for (j = 0; j < nb; j++)
			out[j] = c;
		*ph1 = order ? h1 : 0;
		*ph2 = *ph1;
		return;
	}
	for (j = 0; j < nb; j++) {
		uint32_t u, v;

		if (mode == 0) {
			u = 0;
		} else {
			if (r->n <= 32)
				refill(r);
			if (mode == 1) {
				u = (uint32_t)(r->buf >> (64 - B));
				r->buf <<= B;
				r->n -= (int)B;
			} else if ((r->buf >> 56) == 0) {              /* q >= 8: 8 zeros, then B bits */
				r->buf <<= QMAX;
				u = (uint32_t)(r->buf >> (64 - B));
				r->buf <<= B;
				r->n -= QMAX + (int)B;
			} else {
				int q = __builtin_clzll(r->buf);
				r->buf <<= q + 1;
				u = (uint32_t)q << k;
				if (k)
					u |= (uint32_t)(r->buf >> (64 - k));
				r->buf <<= k;
				r->n -= q + 1 + (int)k;
			}
		}
		v = (u >> 1) ^ (0u - (u & 1));
		if (order == 1)
			v += h1;
		else if (order == 2)
			v += 2 * h1 - h2;
		v &= msk;
		h2 = h1;
		h1 = v;
		out[j] = (uint16_t)((v + add) & msk);
	}
	*ph1 = h1;
	*ph2 = h2;
}

#define BLOCK(r, nb, mode, order, B, k, msk, add, h1, h2, o, out) do { \
	switch (order) { \
	case 0: blk_run(&(r), nb, mode, 0, B, k, msk, add, &(h1), &(h2), (out) + (o)); break; \
	case 1: blk_run(&(r), nb, mode, 1, B, k, msk, add, &(h1), &(h2), (out) + (o)); break; \
	default: blk_run(&(r), nb, mode, 2, B, k, msk, add, &(h1), &(h2), (out) + (o)); break; \
	} \
	(o) += nb; \
} while (0)

/* As rk_decode_upto, and *used = bytes of the whole packets decoded (from in), *packets = their number (both may be 0). */
/* As rk_decode_at, but at most max_packets whole packets (0 = no limit). */
long rk_decode_n(const uint8_t *in, size_t len, int mid, uint16_t *out, size_t cap, long *err, size_t *used, size_t *packets,
                 size_t max_packets)
{
	struct br r = { in, in + (len & ~(size_t)3), 0, 0 };
	size_t o = 0, o_ok = 0, u_ok = 0, n_ok = 0;
	*used = 0;
	*packets = 0;
#define FAIL(c) do { *err = (c); *used = u_ok; *packets = n_ok; return (long)o_ok; } while (0)
	*err = 0;
	for (;;) {
		uint32_t hdr, B, order, msk, add, h1 = 0, h2 = 0, kb, v2, nblk = 0;
		if ((long)(r.end - r.p) * 8 + r.n < 32)
			break;
		hdr = take(&r, 16) << 16;
		hdr |= take(&r, 16);
		if (hdr >> 24 == 0xA5) {
			v2 = 0;
			B = ((hdr >> 21) & 7) + 1;
			order = (hdr >> 19) & 3;
		} else if (hdr >> 24 == 0xA6) {
			v2 = 1;
			B = ((hdr >> 20) & 15) + 1;
			order = (hdr >> 18) & 3;
		} else
			FAIL(-1);
		if (B < 4)
			FAIL(-1);
		kb = (v2 && B > 8) ? B - 8 : 0;
		msk = (1u << B) - 1;
		add = mid < 0 ? 0 : B <= 8 ? quant8((uint32_t)mid & 255, (int)B) : (uint32_t)mid & msk;
		for (;;) {
			uint32_t m, nb = 64, k;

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
			k = kb + m;
			if (m == 9)
				BLOCK(r, nb, 0, order, B, k, msk, add, h1, h2, o, out);
			else if (m == 8)
				BLOCK(r, nb, 1, order, B, k, msk, add, h1, h2, o, out);
			else
				BLOCK(r, nb, 2, order, B, k, msk, add, h1, h2, o, out);
			if (r.n < 0)
				FAIL(-4);
			/* v2: the packet is always 16 blocks (rk_enc.v bip == 15, fixed in hardware); v1 (rice_enc, PKT_BLOCKS 16..256
			 * in the schemes) has no count: it ends only with END, so nothing is limited here (T-018: not the same bug) */
			if (v2 && ++nblk == 16)
				break;
		}
		r.buf <<= r.n % 32;                            /* zeros up to the word boundary */
		r.n -= r.n % 32;
		o_ok = o;
		u_ok = (size_t)(r.p - in) - (size_t)r.n / 8;
		n_ok++;
		if (max_packets && n_ok >= max_packets)
			break;
	}
#undef FAIL
	*used = u_ok;
	*packets = n_ok;
	return (long)o;
}

long rk_decode_at(const uint8_t *in, size_t len, int mid, uint16_t *out, size_t cap, long *err, size_t *used, size_t *packets)
{
	return rk_decode_n(in, len, mid, out, cap, err, used, packets, 0);
}

long rk_decode_upto(const uint8_t *in, size_t len, int mid, uint16_t *out, size_t cap, long *err)
{
	size_t u, k;
	return rk_decode_at(in, len, mid, out, cap, err, &u, &k);
}
