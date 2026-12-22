/* Receive delay calibration: pure computation (rxcal.h). No hardware access; the same file is built on the PC for tests
 * (mcpscope/tools/c1/scen/tests/test_f14e.py). Integers only. */
#include "rxcal.h"

/* ---- glitch samples (Ch-013 K2): second difference. For a slow sine it is ≈ 0 (1.1 MHz at a bus clock of 106…125 MHz:
 * A·(2π·f·8/fs)² < 1 code at a swing ≤ 255), a latch glitch — tens of codes. Sample n with |d2[n]| > j is counted. ---- */
u32 rxcal_glitches(const u8 *x, u32 n, u32 j)
{
	u32 i, k = 0;

	for (i = 1; i + 1 < n; i++) {
		s32 d = (s32)x[i + 1] - 2 * (s32)x[i] + (s32)x[i - 1];
		if ((u32)(d < 0 ? -d : d) > j)
			k++;
	}
	return k;
}

/* ---- band (№ 266, F1.4-V lw_band): background — median over positions, threshold background + max(64, background/2), band — positions above the threshold,
 * runs — consecutive sweep positions in the band. Background above RXCAL_BG_MAX — the edge is unusable ("glitches everywhere"). ---- */
void rxcal_band(const struct rxcal_edge *e, struct rxcal_band *b)
{
	u32 v[RXCAL_NPOS_MAX], i, j, t, n = e->n > RXCAL_NPOS_MAX ? RXCAL_NPOS_MAX : e->n, in = 0;

	memset(b, 0, sizeof *b);
	if (!n)
		return;
	for (i = 0; i < n; i++) {                 /* insertion sort: n ≤ 129 */
		t = e->bad[i];
		for (j = i; j && v[j - 1] > t; j--)
			v[j] = v[j - 1];
		v[j] = t;
	}
	b->bg = n & 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
	b->thr = b->bg + (b->bg / 2 > RXCAL_BAND_MIN ? b->bg / 2 : RXCAL_BAND_MIN);
	b->usable = b->bg <= RXCAL_BG_MAX;
	for (i = 0; i < n; i++) {
		if (e->bad[i] > b->thr) {
			if (!in) {
				b->lo[b->nruns] = e->pos[i];
				in = 1;
			}
			b->hi[b->nruns] = e->pos[i];
		} else if (in) {
			b->nruns++;
			in = 0;
		}
	}
	if (in)
		b->nruns++;
}

/* Best position of one edge: the largest min(to the edges 0/127, to the bands widened by ±step); ties — the lower position.
 * → dist (0 — band everywhere), *pos, *margin (to the nearest widened band; 255 — no bands). */
static u32 best_on_edge(const struct rxcal_band *b, u32 step, u32 *pos, u32 *margin)
{
	u32 p, k, best = 0, bp = 0, bm = 0, found = 0;

	for (p = 0; p <= RXCAL_POS_MAX; p++) {
		u32 d = p < RXCAL_POS_MAX - p ? p : RXCAL_POS_MAX - p, m = 255, inside = 0;
		for (k = 0; k < b->nruns; k++) {
			s32 lo = (s32)b->lo[k] - (s32)step, hi = (s32)b->hi[k] + (s32)step, x;
			if ((s32)p >= lo && (s32)p <= hi) {
				inside = 1;
				break;
			}
			x = (s32)p < lo ? lo - (s32)p : (s32)p - hi;
			if ((u32)x < m)
				m = (u32)x;
		}
		if (inside)
			continue;
		if (m < d)
			d = m;
		if (!found || d > best) {             /* ties — the lower position */
			found = 1;
			best = d;
			bp = p;
			bm = m;
		}
	}
	*pos = bp;
	*margin = bm > 255 ? 255 : bm;
	return best;
}

u32 rxcal_pick_lane(const struct rxcal_edge *e0, const struct rxcal_edge *e1, u32 step, struct rxcal_pick *p)
{
	const struct rxcal_edge *e[2] = { e0, e1 };
	struct rxcal_band b;
	u32 i, m[2] = { 255, 255 }, any = 0;

	memset(p, 0, sizeof *p);
	for (i = 0; i < 2; i++) {
		if (!e[i] || !e[i]->n)
			continue;
		any = 1;
		rxcal_band(e[i], &b);
		p->bg[i] = b.bg;
		p->thr[i] = b.thr;
		p->usable[i] = b.usable;
		if (b.usable)
			p->dist_e[i] = best_on_edge(&b, step, &p->pos_e[i], &m[i]);
	}
	if (!any)
		return p->why = RXP_NO_DATA;
	if (!p->usable[0] && !p->usable[1])
		return p->why = RXP_ALL_BAD;
	i = p->usable[1] && (!p->usable[0] || p->dist_e[1] > p->dist_e[0]) ? 1 : 0;   /* ties — Q0 (the reset value) */
	p->dist = p->dist_e[i];
	if (p->dist < RXCAL_MARGIN_MIN) {
		p->margin = p->dist;
		return p->why = RXP_NARROW;           /* reset values: edge 0, position 0 */
	}
	p->edge = i;
	p->pos = p->pos_e[i];
	p->margin = m[i];
	return p->why = RXP_OK;
}

/* ---- CRC-32 (zlib, reflected 0xEDB88320), 4 bits at a time — as cal.c ---- */
static const u32 crc_nib[16] = {
	0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
	0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};
static u32 crc_add(u32 c, const u8 *p, u32 n)
{
	while (n--) {
		c ^= *p++;
		c = (c >> 4) ^ crc_nib[c & 15];
		c = (c >> 4) ^ crc_nib[c & 15];
	}
	return c;
}
u32 rxcal_crc32(const u8 *p, u32 n) { return ~crc_add(0xFFFFFFFFu, p, n); }

static u32 g16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static u32 g32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void p16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void p32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

#define H_MAGIC0  0x534F5044u           /* "DPOS" — cal.h CAL_MAGIC0 */
#define H_MAGIC1  0x004C4143u           /* "CAL\0" */
#define H_TOTAL   12u
#define H_SID     16u
#define H_UC      32u
#define H_NSEC    40u
#define H_TOOL    48u
#define H_CRC     60u

u32 rxcal_file_crc(const u8 *f, u32 total)
{
	static const u8 z[4];
	u32 c = crc_add(0xFFFFFFFFu, f, H_CRC);
	c = crc_add(c, z, 4);
	return ~crc_add(c, f + RXF_HDR, total - RXF_HDR);
}

/* Sections back to back up to the end of the file; → 1 the layout is intact. */
static int walk_ok(const u8 *f, u32 total, u32 nsec)
{
	u32 pos = RXF_HDR, i, l;

	for (i = 0; i < nsec; i++) {
		if (total - pos < 8)
			return 0;
		l = g32(f + pos + 4);
		pos += 8;
		if (l > total - pos || ((l + 3u) & ~3u) > total - pos)
			return 0;
		pos += (l + 3u) & ~3u;
	}
	return pos == total;
}

u32 rxcal_file_check(const u8 *f, u32 len, const u32 sid[4], u32 usercode)
{
	u32 total, i;

	if (!f || !len)
		return RXFC_NONE;
	if (len < RXF_HDR || g32(f) != H_MAGIC0 || g32(f + 4) != H_MAGIC1 || g16(f + 8) != 1 || g16(f + 10) != RXF_HDR)
		return RXFC_FORMAT;
	total = g32(f + H_TOTAL);
	if (total < RXF_HDR || total > len || (total & 3))
		return RXFC_FORMAT;
	if (rxcal_file_crc(f, total) != g32(f + H_CRC))
		return RXFC_CRC;
	if (!walk_ok(f, total, g16(f + H_NSEC)))
		return RXFC_FORMAT;
	for (i = 0; i < 4; i++)
		if (g32(f + H_SID + 4 * i) != sid[i])
			return RXFC_SID;
	if (g32(f + H_UC) != usercode)
		return RXFC_USERCODE;
	return RXFC_OK;
}

u32 rxcal_sec_get(const u8 *f, u32 len, u32 rate_hz, struct rxcal_sec *s)
{
	u32 pos = RXF_HDR, i, n = g16(f + H_NSEC), total = g32(f + H_TOTAL), l, v;

	(void)len;
	memset(s, 0, sizeof *s);
	for (i = 0; i < n; i++) {
		const u8 *h = f + pos;
		l = g32(h + 4);
		v = g16(h + 2);
		if (g16(h) == RXSEC_TYPE && l >= RXSEC_V1_LEN && g32(h + 8) == rate_hz) {
			memcpy(s, h + 8, l >= RXSEC_V2_LEN && v >= RXSEC_V2 ? RXSEC_V2_LEN : RXSEC_V1_LEN);
			if (l >= RXSEC_V2_LEN && v >= RXSEC_V2)
				return 2;
			s->early_mask = s->flags = s->method = 0;   /* version 1: "not checked" (Ch-013) */
			memset(s->margin, 0, sizeof s->margin);
			return 1;
		}
		pos += 8 + ((l + 3u) & ~3u);
		if (pos > total)
			break;
	}
	return 0;
}

u32 rxcal_tsec_get(const u8 *f, u32 len, u32 rate_hz, struct rxcal_tsec *t)
{
	u32 pos = RXF_HDR, i, n = g16(f + H_NSEC), total = g32(f + H_TOTAL), l;

	(void)len;
	memset(t, 0, sizeof *t);
	for (i = 0; i < n; i++) {
		const u8 *h = f + pos;
		l = g32(h + 4);
		if (g16(h) == RXT_TYPE && l >= RXT_LEN && g32(h + 8) == rate_hz) {   /* exact frequency only (Ch-013) */
			memcpy(t, h + 8, RXT_LEN);
			t->rate_hz = g32(h + 8);
			t->pclk_ring = (u16)g16(h + 24);
			t->pclk_fifo = (u16)g16(h + 26);
			t->pclk_win_lo = (u16)g16(h + 28);
			t->pclk_win_hi = (u16)g16(h + 30);
			t->pclk_rice = (u16)g16(h + 32);
			if (g16(h + 2) >= 2u) {              /* F2-O: mask — from version 2; version 1 — no mask (tflags 0) */
				t->cal_mask = h[34];
				t->tflags = h[35];
			} else
				t->cal_mask = t->tflags = 0;
			t->res1 = g32(h + 36);
			return 1;
		}
		pos += 8 + ((l + 3u) & ~3u);
		if (pos > total)
			break;
	}
	return 0;
}

/* Section of type `type` for the exact frequency → pointer to the data and length; 0 — none. */
static const u8 *sec_find(const u8 *f, u32 type, u32 rate_hz, u32 *l_out)
{
	u32 pos = RXF_HDR, i, n = g16(f + H_NSEC), total = g32(f + H_TOTAL), l;

	for (i = 0; i < n; i++) {
		const u8 *h = f + pos;
		l = g32(h + 4);
		if (g16(h) == type && l >= 4 && g32(h + 8) == rate_hz) {
			*l_out = l;
			return h + 8;
		}
		pos += 8 + ((l + 3u) & ~3u);
		if (pos > total)
			break;
	}
	return 0;
}

u32 rxcal_link_id(const u8 *f, u32 len, u32 rate_hz, u32 *duty)
{
	u32 l8, l1, c;
	const u8 *s8, *s1;

	(void)len;
	*duty = 0xFFu;
	if (!f)
		return 0;
	s8 = sec_find(f, RXSEC_TYPE, rate_hz, &l8);
	s1 = sec_find(f, RXT_TYPE, rate_hz, &l1);
	if (!s8 || !s1 || l1 < RXT_LEN)
		return 0;
	c = crc_add(0xFFFFFFFFu, s8, l8);
	c = ~crc_add(c, s1, l1);
	{
		int d = rxcal_duty_code(s1[13], s1[14]);   /* rxcal_tsec: duty_num, duty_den — bytes 13, 14 after rate_hz, dly[8], rot */
		*duty = d < 0 ? 0xFFu : (u32)d;
	}
	return c ? c : 1u;                              /* 0 — "no section"; a CRC equal to 0 — 1 */
}

int rxcal_duty_code(u32 num, u32 den)
{
	return num == 4 && den == 4 ? 0 : num == 5 && den == 3 ? 1 : num == 3 && den == 5 ? 2 : -1;
}

static int replaced(const u8 *h, const struct rxcal_sec *s, u32 ns, const struct rxcal_tsec *t, u32 nt)
{
	u32 i;

	if (g32(h + 4) < 4)
		return 0;
	if (g16(h) == RXSEC_TYPE) {
		for (i = 0; i < ns; i++)
			if (g32(h + 8) == s[i].rate_hz)
				return 1;
	} else if (g16(h) == RXT_TYPE) {         /* F2-O: section 1 "timing" of the frequency captured by this calibration */
		for (i = 0; i < nt; i++)
			if (g32(h + 8) == t[i].rate_hz)
				return 1;
	}
	return 0;
}

int rxcal_file_build(const u8 *old, u32 old_len, const u32 sid[4], u32 usercode, const struct rxcal_sec *s, u32 ns, u8 *out,
                     u32 cap, u32 *len)
{
	return rxcal_file_build_t(old, old_len, sid, usercode, s, ns, 0, 0, out, cap, len);
}

int rxcal_file_build_t(const u8 *old, u32 old_len, const u32 sid[4], u32 usercode, const struct rxcal_sec *s, u32 ns,
                       const struct rxcal_tsec *t, u32 nt, u8 *out, u32 cap, u32 *len)
{
	u32 pos = RXF_HDR, nsec = 0, i, n, l, k;
	static const char tool[12] = "mcpscope-rx";

	(void)old_len;
	if (cap < RXF_HDR)
		return -1;
	if (old) {
		memcpy(out, old, RXF_HDR);
		n = g16(old + H_NSEC);
		k = RXF_HDR;
		for (i = 0; i < n; i++) {               /* other sections — byte by byte, in the previous order */
			const u8 *h = old + k;
			l = 8 + ((g32(h + 4) + 3u) & ~3u);
			if (!replaced(h, s, ns, t, nt)) {
				if (l > cap - pos)
					return -1;
				memcpy(out + pos, h, l);
				pos += l;
				nsec++;
			}
			k += l;
		}
	} else {
		memset(out, 0, RXF_HDR);
		p32(out, H_MAGIC0);
		p32(out + 4, H_MAGIC1);
		p16(out + 8, 1);
		p16(out + 10, RXF_HDR);
		for (i = 0; i < 4; i++)
			p32(out + H_SID + 4 * i, sid[i]);
		p32(out + H_UC, usercode);
		memcpy(out + H_TOOL, tool, 12);
	}
	for (i = 0; i < ns; i++) {
		if (8 + RXSEC_V2_LEN > cap - pos)
			return -1;
		p16(out + pos, RXSEC_TYPE);
		p16(out + pos + 2, RXSEC_V2);
		p32(out + pos + 4, RXSEC_V2_LEN);
		memcpy(out + pos + 8, &s[i], RXSEC_V2_LEN);
		p32(out + pos + 8, s[i].rate_hz);      /* little-endian explicitly */
		pos += 8 + RXSEC_V2_LEN;
		nsec++;
	}
	for (i = 0; i < nt; i++) {                  /* F2-O: sections 1 "timing" (D/54 §3, version 2, 32 bytes) */
		if (8 + RXT_LEN > cap - pos)
			return -1;
		p16(out + pos, RXT_TYPE);
		p16(out + pos + 2, RXT_VER);
		p32(out + pos + 4, RXT_LEN);
		memcpy(out + pos + 8, &t[i], RXT_LEN);
		p32(out + pos + 8, t[i].rate_hz);
		p16(out + pos + 24, t[i].pclk_ring);
		p16(out + pos + 26, t[i].pclk_fifo);
		p16(out + pos + 28, t[i].pclk_win_lo);
		p16(out + pos + 30, t[i].pclk_win_hi);
		p16(out + pos + 32, t[i].pclk_rice);
		out[pos + 34] = t[i].cal_mask;
		out[pos + 35] = t[i].tflags;
		p32(out + pos + 36, t[i].res1);
		pos += 8 + RXT_LEN;
		nsec++;
	}
	p32(out + H_TOTAL, pos);
	p16(out + H_NSEC, nsec);
	p32(out + H_CRC, 0);
	p32(out + H_CRC, rxcal_file_crc(out, pos));
	*len = pos;
	return 0;
}

/* ---- write (Ch-013): charge → .new → read back, compare length and CRC-32 → replace. A failure before the replace — our own .new is removed,
 * the previous file is untouched. Nothing outside this file is written. ---- */
u32 rxcal_store_run(const struct rxcal_store *st, const char *name, const u8 *p, u32 n, u32 batt_pct, u8 *tmp, u32 cap)
{
	u32 got = 0;

	if (!st)
		return RXW_NO_STORE;
	if (batt_pct < RXCAL_BATT_MIN_PCT)
		return RXW_BATT;
	if (n > cap)
		return RXW_TOO_BIG;
	if (st->write_new(name, p, n)) {
		st->remove_new(name);
		return RXW_NEW;
	}
	if (st->read_new(name, tmp, cap, &got) || got != n || rxcal_crc32(tmp, got) != rxcal_crc32(p, n)) {
		st->remove_new(name);
		return RXW_READBACK;
	}
	if (st->replace(name)) {
		st->remove_new(name);                      /* our own .new — on any failure, and after a failed replace: no copies; a damaged
		                                              file is seen by its CRC ("not calibrated"), the calibration is done again
		                                              (F1.4-Z) */
		return RXW_REPLACE;
	}
	return RXW_OK;
}

static char hx(u32 v) { return (char)(v < 10 ? '0' + v : 'A' + v - 10); }
void rxcal_name(char *buf, u32 size, const u32 sid[4], u32 build)
{
	static const char pre[] = "CAL/";
	u32 k = 0, i, b;

	if (size < 4 + 32 + 1 + 8 + 4 + 1) {
		if (size)
			buf[0] = 0;
		return;
	}
	for (i = 0; pre[i]; i++)
		buf[k++] = pre[i];
	for (i = 0; i < 4; i++)
		for (b = 0; b < 8; b++)
			buf[k++] = hx((sid[i] >> (28 - 4 * b)) & 15);
	buf[k++] = '_';
	for (b = 0; b < 8; b++)
		buf[k++] = hx((build >> (28 - 4 * b)) & 15);
	buf[k++] = '.';
	buf[k++] = 'c';
	buf[k++] = 'a';
	buf[k++] = 'l';
	buf[k] = 0;
}

/* ---- integer lane shift, 0x0130 (F1.4-R): integers — no floating point (libgcc soft-float is not part of the app: Thumb code
 * that the "pins" gate does not analyse; of libgcc only the 64-bit divisions remain, already in the build) ---- */
typedef long long rx_s64;
#define RX_ONE 0x40000000LL                     /* 1.0 in Q30 */

/* sin(2π t / 2^32), Q30: a quarter by symmetry, x = (π/2)·a in Q30, series up to x^11 (remainder < 1e-7). */
static s32 rx_sin(u32 t)
{
	u32 q = t >> 30, r = t & 0x3FFFFFFFu, a = (q & 1u) ? 0x40000000u - r : r;
	rx_s64 x = ((rx_s64)a * 1686629713LL) >> 30, x2 = (x * x) >> 30, s;
	s = 27;                                     /* 1/11! */
	s = 2959 - ((x2 * s) >> 30);                /* 1/9! */
	s = 213044 - ((x2 * s) >> 30);              /* 1/7! */
	s = 8947849 - ((x2 * s) >> 30);             /* 1/5! */
	s = 178956971 - ((x2 * s) >> 30);           /* 1/3! */
	s = RX_ONE - ((x2 * s) >> 30);
	s = (x * s) >> 30;
	return (s32)(q >= 2u ? -s : s);
}

static void rx_sc(u64 ph, s32 *s, s32 *c)       /* Q20 */
{
	u32 t = (u32)(ph >> 32);
	*s = (rx_sin(t) + 512) >> 10;
	*c = (rx_sin(t + 0x40000000u) + 512) >> 10;
}

/* frac(x · rn / rd) in Q64 without 128-bit numbers: multiplication modulo by doubling, then long division. rd < 2^42, rn < 2^40
 * (F2-O: was 2^32 — tone K3 CLK1·449 > 2^32; with rn < 2^32 the high bits are 0 — the result as before). */
static u64 rx_phase(u64 x, u64 rn, u64 rd)
{
	u64 p = x % rd, r = 0, f = 0;
	int i;
	for (i = 39; i >= 0; i--) {
		r <<= 1;
		if (r >= rd)
			r -= rd;
		if (rn >> i & 1u) {
			r += p;
			if (r >= rd)
				r -= rd;
		}
	}
	for (i = 0; i < 64; i++) {
		r <<= 1;
		f <<= 1;
		if (r >= rd) {
			r -= rd;
			f |= 1u;
		}
	}
	return f;
}

static rx_s64 rx_atan_q30(rx_s64 z)                    /* z ∈ [0, 1] (Q30) → radians Q30 */
{
	rx_s64 r = z, add = 0, r2, s;
	if (z > 444749673LL) {                      /* tg(π/8): atan z = π/4 + atan((z − 1)/(z + 1)) */
		r = ((z - RX_ONE) << 30) / (z + RX_ONE);
		add = 843314857LL;
	}
	r2 = (r * r) >> 30;
	s = 56512727;                               /* 1/19 … 1/3: series up to r^19, remainder < 1e-9 at |r| ≤ 0.414 */
	s = 63161283 - ((r2 * s) >> 30);
	s = 71582788 - ((r2 * s) >> 30);
	s = 82595525 - ((r2 * s) >> 30);
	s = 97612893 - ((r2 * s) >> 30);
	s = 119304647 - ((r2 * s) >> 30);
	s = 153391689 - ((r2 * s) >> 30);
	s = 214748365 - ((r2 * s) >> 30);
	s = 357913941 - ((r2 * s) >> 30);
	s = RX_ONE - ((r2 * s) >> 30);
	return add + ((r * s) >> 30);
}

static s32 rx_atan2_turn(rx_s64 y, rx_s64 x)           /* turns Q32, (−0.5; 0.5] */
{
	rx_s64 ay = y < 0 ? -y : y, ax = x < 0 ? -x : x, a, z, big;
	if (!ax && !ay)
		return 0;
	big = ax > ay ? ax : ay;
	while (big >= (1LL << 32)) {
		ax >>= 1;
		ay >>= 1;
		big >>= 1;
	}
	if (ay <= ax) {
		z = (ay << 30) / ax;
		a = rx_atan_q30(z);
	} else {
		z = (ax << 30) / ay;
		a = 1686629713LL - rx_atan_q30(z);
	}
	if (x < 0)
		a = 3373259426LL - a;
	if (y < 0)
		a = -a;
	a = (a * 683565276LL) >> 30;                /* 2/π in Q30: radians Q30 → turns Q32 */
	return a > 0x7FFFFFFFLL ? 0x7FFFFFFF : (s32)a;
}

struct rxfit { s32 sm, cm, ym16, a16, b16; rx_s64 anum, bnum, dt; u32 cnt, thr16; };   /* dt = det >> 20 (F2-T) */

static int rx_in(const struct rxfit *f, u32 y, s32 s, s32 c)    /* sample accepted by the previous fit (|residual| ≤ thr16/16 codes) */
{
	rx_s64 e = ((rx_s64)y << 4) - f->ym16 - (((rx_s64)f->a16 * (s - f->sm) + (rx_s64)f->b16 * (c - f->cm)) >> 20);
	return e <= (rx_s64)f->thr16 && e >= -(rx_s64)f->thr16;
}

/* One fit pass y = a·sin + b·cos + c over the accepted samples: means, then centred sums, a 2×2 solution (a16, b16 — codes
 * ×16 per unit of sin/cos) and numerators anum, bnum — angle = atan2(bnum, anum). f — the previous fit or 0 (all samples). */
static int rx_pass(const u8 *x, u32 n, u64 p0, u64 dp, const struct rxfit *f, struct rxfit *o)
{
	rx_s64 Ss = 0, Sc = 0, Sy = 0, Sss = 0, Scc = 0, Ssc = 0, Sys = 0, Syc = 0, det;
	u32 j, cnt = 0;
	u64 ph = p0;
	s32 s, c;

	for (j = 0; j < n; j++, ph += dp) {
		rx_sc(ph, &s, &c);
		if (f && !rx_in(f, x[j], s, c))
			continue;
		Ss += s;
		Sc += c;
		Sy += x[j];
		cnt++;
	}
	if (cnt < n / 2)
		return -1;
	o->sm = (s32)(Ss / (rx_s64)cnt);
	o->cm = (s32)(Sc / (rx_s64)cnt);
	o->ym16 = (s32)((Sy << 4) / (rx_s64)cnt);
	o->cnt = cnt;
	for (j = 0, ph = p0; j < n; j++, ph += dp) {
		rx_s64 ds, dc, dy;
		rx_sc(ph, &s, &c);
		if (f && !rx_in(f, x[j], s, c))
			continue;
		ds = s - o->sm;
		dc = c - o->cm;
		dy = ((rx_s64)x[j] << 4) - o->ym16;
		Sss += ds * ds;
		Scc += dc * dc;
		Ssc += ds * dc;
		Sys += dy * ds;
		Syc += dy * dc;
	}
	Sss >>= 23;
	Scc >>= 23;
	Ssc >>= 23;
	Sys >>= 23;
	Syc >>= 23;
	det = Sss * Scc - Ssc * Ssc;
	if ((det >> 20) <= 0)
		return -1;
	o->anum = Sys * Scc - Syc * Ssc;
	o->bnum = Syc * Sss - Sys * Ssc;
	o->dt = det >> 20;
	o->a16 = (s32)(o->anum / (det >> 20));
	o->b16 = (s32)(o->bnum / (det >> 20));
	return 0;
}

/* F2-O: second pass threshold — max(4 codes, 3 RMS of the first pass residual): with noise ~ the threshold, clipping at 4 codes shifted the phase
 * (model: noise ±4 → −0.13 sample). Shared by rxcal_sine_delta and rxcal_sine_fit (F2-T). */
static void rx_thr2(const u8 *x, u32 n, u64 p0, u64 dp, struct rxfit *f0)
{
	u32 j;
	u64 r2 = 0, v, x0 = 0, b;
	u64 ph;
	s32 s, c;
	for (j = 0, ph = p0; j < n; j++, ph += dp) {
		rx_s64 e;
		rx_sc(ph, &s, &c);
		e = ((rx_s64)x[j] << 4) - f0->ym16 - (((rx_s64)f0->a16 * (s - f0->sm) + (rx_s64)f0->b16 * (c - f0->cm)) >> 20);
		r2 += (u64)(e * e);
	}
	v = r2 / n;                             /* RMS² in (codes·16)² */
	for (b = 1ull << 62; b; b >>= 2)        /* integer square root */
		if (x0 + b <= v) {
			v -= x0 + b;
			x0 = (x0 >> 1) + b;
		} else
			x0 >>= 1;
	f0->thr16 = 3u * (u32)x0 > (u32)RXCAL_FIT_THR * 16u ? 3u * (u32)x0 : (u32)RXCAL_FIT_THR * 16u;
}

int rxcal_sine_delta(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, s32 *delta)
{
	u64 p0 = rx_phase(ts * 16u + slot, rn, rd), dp = rx_phase(8, rn, rd), period = (rd << 16) / rn;
	struct rxfit f0, f1;
	rx_s64 q, rs = 0;
	u32 j;
	u64 ph;
	s32 s, c;

	if (n < 64 || !rn || !rd || rd >= (1ULL << 42) || rn >= (1ULL << 32))
		return -1;
	if (rx_pass(x, n, p0, dp, 0, &f0))
		return -1;
	rx_thr2(x, n, p0, dp, &f0);
	if (rx_pass(x, n, p0, dp, &f0, &f1))
		return -1;
	q = (rx_s64)f1.a16 * f1.a16 + (rx_s64)f1.b16 * f1.b16;
	if (q < (rx_s64)RXCAL_AMP_MIN * RXCAL_AMP_MIN * 256)    /* amplitude < 8 codes (a16, b16 — codes × 16) */
		return -1;
	for (j = 0, ph = p0; j < n; j++, ph += dp) {          /* residual over the accepted samples: > 35 % of the amplitude — not a sine */
		rx_s64 e;
		rx_sc(ph, &s, &c);
		if (!rx_in(&f0, x[j], s, c))
			continue;
		e = ((rx_s64)x[j] << 4) - f1.ym16 - (((rx_s64)f1.a16 * (s - f1.sm) + (rx_s64)f1.b16 * (c - f1.cm)) >> 20);
		rs += e * e;
	}
	if (rs * 8000 > (rx_s64)f1.cnt * q * 980)
		return -1;
	*delta = (s32)(((rx_s64)rx_atan2_turn(f1.bnum, f1.anum) * (rx_s64)period) >> 32);   /* δ, Q16 samples: y = A·sin(w(t + δ)) */
	return 0;
}

/* F2-T (lanecal.c, Ch-019): the same fit as rxcal_sine_delta (two passes, the second without outliers), but the result is the amplitude and the offset
 * y = C + A·sin(…), codes × 256. → 0; −1 — not a sine (the same rules). */
static u64 rx_isqrt(u64 v)
{
	u64 r = 0, b = 1ULL << 62;
	while (b > v)
		b >>= 2;
	while (b) {
		if (v >= r + b) {
			v -= r + b;
			r = (r >> 1) + b;
		} else
			r >>= 1;
		b >>= 2;
	}
	return r;
}

int rxcal_sine_fit(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, s32 *amp_q8, s32 *mean_q8)
{
	u64 p0 = rx_phase(ts * 16u + slot, rn, rd), dp = rx_phase(8, rn, rd);
	struct rxfit f0, f1;
	rx_s64 q, det, a8, b8;
	s32 d;

	if (rxcal_sine_delta(x, n, ts, slot, rn, rd, &d))              /* the same refusals: too few samples, amplitude < 8, not a sine */
		return -1;
	if (rx_pass(x, n, p0, dp, 0, &f0))
		return -1;
	rx_thr2(x, n, p0, dp, &f0);                                   /* the same second-pass threshold as rxcal_sine_delta */
	if (rx_pass(x, n, p0, dp, &f0, &f1))
		return -1;
	det = f1.dt;
	a8 = (f1.anum << 4) / det;                                    /* codes × 256 per unit of sin (Q20) */
	b8 = (f1.bnum << 4) / det;
	q = a8 * a8 + b8 * b8;
	*amp_q8 = (s32)rx_isqrt((u64)q);
	*mean_q8 = (s32)(((rx_s64)f1.ym16 << 4) - ((a8 * f1.sm + b8 * f1.cm) >> 20));
	return 0;
}

/* ---- F2-O (Ch-013 K3): K3 tone measure — weighted fit y = a·sin + b·cos + c with a Blackman–Harris window (4 terms, side
 * lobes −92 dB): the K3 waveform and the DAC images give other tones in the bus stream (no closer than 110 frame bins, gen_sine.py) — without the window their
 * leakage into the phase of the measured tone reaches tens of ps (by calculation); with the window — below 0.1 ps. The weighted least squares solves 3×3 exactly
 * (the negative frequency of its own tone is taken into account), the price — noise √(ENBW = 2.0) times larger than least squares without a window. ---- */
#define RX_BH0 385204879LL                      /* 0,35875 · 2^30 */
#define RX_BH1 524297395LL                      /* 0,48829 */
#define RX_BH2 151698245LL                      /* 0,14128 */
#define RX_BH3 12541305LL                       /* 0,01168 */

static u32 rx_bh4(u32 j, u32 n)                /* window at point j of n (periodic), Q15 */
{
	u32 t = (u32)(((u64)j << 32) / n);
	rx_s64 w = RX_BH0 - ((RX_BH1 * rx_sin(t + 0x40000000u)) >> 30) + ((RX_BH2 * rx_sin(2u * t + 0x40000000u)) >> 30) -
	           ((RX_BH3 * rx_sin(3u * t + 0x40000000u)) >> 30);
	return w <= 0 ? 0u : (u32)(w >> 15);
}

static int rx_wfit(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, s32 *delta)
{
	/* F2-O3: tone threshold — RXCAL_K3_AMP_MIN (4 codes): on the device the bus stream noise is 1.0…1.4 codes, the RMS of the fitted amplitude ≈ 0.02 code
	 * (frame of 12 272 samples, window), so 4 codes — "tone present" with a ×200 margin; the measuring tone on the device is 12 codes (the generator filter
	 * at 21.9 MHz passes 0.39 — `38` stage G, pin 41 = 1), a threshold of 8 gave a margin of only ×1.5. */
	u64 p0 = rx_phase(ts * 16u + slot, rn, rd), dp = rx_phase(8, rn, rd), ph, period = (rd << 16) / rn;
	rx_s64 Sw = 0, Sws = 0, Swc = 0, Swy = 0, Css = 0, Ccc = 0, Csc = 0, Csy = 0, Ccy = 0, sm, cm, ym, det, an, bn, mx, a16, b16;
	u32 j, w;
	s32 s, c;
	int k;

	for (j = 0, ph = p0; j < n; j++, ph += dp) {
		rx_sc(ph, &s, &c);
		w = rx_bh4(j, n);
		Sw += w;
		Sws += (rx_s64)w * (s >> 6);              /* sin, cos Q14 */
		Swc += (rx_s64)w * (c >> 6);
		Swy += (rx_s64)w * x[j];
	}
	if (Sw <= 0)
		return -1;
	sm = Sws / Sw;
	cm = Swc / Sw;
	ym = (Swy << 4) / Sw;
	for (j = 0, ph = p0; j < n; j++, ph += dp) {
		rx_s64 ds, dc, dy;
		rx_sc(ph, &s, &c);
		w = rx_bh4(j, n);
		ds = (s >> 6) - sm;
		dc = (c >> 6) - cm;
		dy = ((rx_s64)x[j] << 4) - ym;
		Css += (rx_s64)w * ds * ds;
		Ccc += (rx_s64)w * dc * dc;
		Csc += (rx_s64)w * ds * dc;
		Csy += (rx_s64)w * ds * dy;
		Ccy += (rx_s64)w * dc * dy;
	}
	mx = Css > Ccc ? Css : Ccc;
	for (k = 0; mx >= (1LL << 30); k++)
		mx >>= 1;
	Css >>= k;
	Ccc >>= k;
	Csc >>= k;
	Csy >>= k;
	Ccy >>= k;
	det = Css * Ccc - Csc * Csc;
	if ((det >> 20) <= 0)
		return -1;
	an = Csy * Ccc - Ccy * Csc;                 /* a·det, b·det (a, b — codes·16 per 1/16384 of the sine) */
	bn = Ccy * Css - Csy * Csc;
	a16 = an / (det >> 14) ;                    /* codes·16 per unit of the sine, accurate to 2^-6 */
	b16 = bn / (det >> 14);
	if (a16 * a16 + b16 * b16 < (rx_s64)RXCAL_K3_AMP_MIN * RXCAL_K3_AMP_MIN * 256)
		return -1;
	*delta = (s32)(((rx_s64)rx_atan2_turn(bn, an) * (rx_s64)period) >> 32);
	return 0;
}

int rxcal_tone2_phase(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn1, u64 rn2, u64 rd, s32 *d1, s32 *d2)
{
	if (n < 256 || !rn1 || !rn2 || rn2 <= rn1 || !rd || rd >= (1ULL << 42) || rn2 >= (1ULL << 40))
		return -1;
	return rx_wfit(x, n, ts, slot, rn1, rd, d1) || rx_wfit(x, n, ts, slot, rn2, rd, d2) ? -1 : 0;
}

static rx_s64 rx_wrap(rx_s64 x, rx_s64 p)       /* x modulo p in (−p/2; p/2] */
{
	x %= p;
	if (x > p / 2)
		x -= p;
	if (x <= -(p - p / 2))
		x += p;
	return x;
}

s32 rxcal_tone2_rel(s32 d1, s32 d2, s32 d1r, s32 d2r, u32 p1, u32 p2, s32 *lf)
{
	rx_s64 r1 = rx_wrap((rx_s64)d1 - d1r, p1), r2 = rx_wrap((rx_s64)d2 - d2r, p2), m = r1 - r2, rel;
	m = m >= 0 ? (m + p2 / 2) / p2 : -((-m + p2 / 2) / p2);
	rel = r2 + m * (rx_s64)p2;
	if (lf)
		*lf = (s32)(r1 - rel);
	return (s32)rel;
}

s32 rxcal_delta_rel(s32 d, s32 dref, u32 period)
{
	rx_s64 x = (rx_s64)d - dref, p = period;
	if (!p)
		return (s32)x;
	while (x > p / 2)
		x -= p;
	while (x < -p / 2)
		x += p;
	return (s32)x;
}

s32 rxcal_median3(const s32 v[3], u32 *agree)
{
	s32 a = v[0], b = v[1], c = v[2], t;
	if (a > b)
		t = a, a = b, b = t;
	if (b > c)
		t = b, b = c, c = t;
	if (a > b)
		t = a, a = b, b = t;
	*agree = (b - a <= RXCAL_EARLY_TOL || c - b <= RXCAL_EARLY_TOL) ? 1u : 0u;
	return b;
}

u32 rxcal_early_pick(const s32 rel[8], u32 skip, u32 cur, u32 *mask)
{
	u32 l, bad = 0, nm = cur & 0xFFu;
	for (l = 0; l < 8; l++) {
		s32 d0;
		if (skip >> l & 1)
			continue;
		d0 = rel[l] - ((cur >> l & 1) ? RXCAL_WORD : 0);   /* δ with bit 0: the "earlier" bit gives +8 */
		if (d0 <= RXCAL_EARLY_TOL && d0 >= -RXCAL_EARLY_TOL)
			nm &= ~(1u << l);
		else if (d0 + RXCAL_WORD <= RXCAL_EARLY_TOL && d0 + RXCAL_WORD >= -RXCAL_EARLY_TOL)
			nm |= 1u << l;
		else
			bad |= 1u << l;
	}
	*mask = nm;
	return bad;
}

u32 rxcal_early_same(const s32 a[8], const s32 b[8], u32 skip)
{
	u32 l, bad = 0;
	for (l = 0; l < 8; l++) {
		s32 d = b[l] - a[l];
		if (!(skip >> l & 1) && (d > RXCAL_EARLY_TOL || d < -RXCAL_EARLY_TOL))
			bad |= 1u << l;
	}
	return bad;
}


/* ---- lane clocks (Ch-013 K3, F2-O): integers ---- */
s32 rxcal_frac_word(s32 rel)
{
	s32 w = RXCAL_WORD, h = RXCAL_WORD / 2;
	while (rel > h)
		rel -= w;
	while (rel <= -h)
		rel += w;
	return rel;
}

u32 rxcal_tap_q16(u32 clk0_hz)
{
	return (u32)(((u64)RXCAL_TAP_PS * clk0_hz * 10u * RXCAL_Q16 + 500000000000ull) / 1000000000000ull);
}

static void sort_s32(s32 *v, u32 n)
{
	u32 i, j;
	for (i = 1; i < n; i++) {
		s32 t = v[i];
		for (j = i; j && v[j - 1] > t; j--)
			v[j] = v[j - 1];
		v[j] = t;
	}
}

static s32 median_sorted(const s32 *v, u32 n)
{
	if (!n)
		return 0;
	return n & 1 ? v[n / 2] : (s32)(((rx_s64)v[n / 2 - 1] + v[n / 2]) / 2);
}

s32 rxcal_median_mask(const s32 v[8], u32 mask)
{
	s32 w[8];
	u32 l, n = 0;
	for (l = 0; l < 8; l++)
		if (mask >> l & 1)
			w[n++] = v[l];
	sort_s32(w, n);
	return median_sorted(w, n);
}

int rxcal_k3_mean(const s32 *v, u32 n, s32 *mean)
{
	s32 w[RXCAL_K3_PAIRS_MAX], m;
	rx_s64 sum = 0;
	u32 i, k = 0;

	if (!n || n > RXCAL_K3_PAIRS_MAX)
		return -1;
	memcpy(w, v, n * sizeof *v);
	sort_s32(w, n);
	m = median_sorted(w, n);
	for (i = 0; i < n; i++) {
		s32 d = v[i] - m;
		if (d <= RXCAL_K3_OUTLIER && d >= -RXCAL_K3_OUTLIER) {
			sum += v[i];
			k++;
		}
	}
	if (2 * k < n || !k)
		return -1;
	*mean = (s32)(sum >= 0 ? (sum + k / 2) / (rx_s64)k : -((-sum + k / 2) / (rx_s64)k));
	return 0;
}

u32 rxcal_k3_round(const s32 e[8], u32 use, u32 tap, const u8 pos[8], s32 steps[8], s32 *target, u32 *oor)
{
	u32 l, conv = 0;
	s32 m = rxcal_median_mask(e, use);

	*target = m;
	*oor = 0;
	for (l = 0; l < 8; l++) {
		s32 d, s, np;
		steps[l] = 0;
		if (!(use >> l & 1) || !tap)
			continue;
		d = e[l] - m;                           /* > 0 — the lane is late: clock earlier ("earlier" steps, s < 0) */
		if (d <= (s32)tap && d >= -(s32)tap) {
			conv |= 1u << l;
			continue;
		}
		s = (s32)((d >= 0 ? (rx_s64)d + tap / 2 : (rx_s64)d - tap / 2) / (rx_s64)tap);
		s = -s;
		if (s > (s32)RXCAL_K3_STEP_MAX)
			s = RXCAL_K3_STEP_MAX;
		if (s < -(s32)RXCAL_K3_STEP_MAX)
			s = -(s32)RXCAL_K3_STEP_MAX;
		np = (s32)pos[l] + s;
		if (np < 0 || np > (s32)RXCAL_POS_MAX) {
			*oor |= 1u << l;
			np = np < 0 ? 0 : (s32)RXCAL_POS_MAX;
			s = np - (s32)pos[l];
		}
		steps[l] = s;
	}
	return conv;
}

/* ---- F2-U5: block "rx_cal" of GET_CAPS (rxcal_caps_fmt, rxcal.h) ---- */
struct cw { char *b; u32 size, n, over; };

static void cw_c(struct cw *w, char ch)
{
	if (w->n + 1 >= w->size) {
		w->over = 1;
		return;
	}
	w->b[w->n++] = ch;
}

static void cw_s(struct cw *w, const char *s)
{
	while (*s)
		cw_c(w, *s++);
}

static void cw_u(struct cw *w, u32 v)
{
	char t[10];
	u32 k = 0;
	do
		t[k++] = (char)('0' + v % 10u);
	while ((v /= 10u) && k < sizeof t);
	while (k)
		cw_c(w, t[--k]);
}

static void cw_i(struct cw *w, int v)
{
	if (v < 0) {
		cw_c(w, '-');
		cw_u(w, (u32)-(v + 1) + 1u);
	} else
		cw_u(w, (u32)v);
}

/* Quoted text: no longer than RXCAL_CAPS_STR, if longer — the first RXCAL_CAPS_STR − 3 and "..."; quote → ', \ → /, bytes < 0x20 and
 * ≥ 0x7F → ? (UTF-8 is not written: the app's texts are ASCII) — the JSON is valid for any text. */
static void cw_q(struct cw *w, const char *s)
{
	u32 len = 0, k, lim;
	if (!s)
		s = "";
	while (s[len] && len <= RXCAL_CAPS_STR)
		len++;
	lim = len > RXCAL_CAPS_STR ? RXCAL_CAPS_STR - 3u : len;
	cw_c(w, '"');
	for (k = 0; k < lim; k++) {
		unsigned char ch = (unsigned char)s[k];
		cw_c(w, ch == '"' ? '\'' : ch == '\\' ? '/' : ch < 0x20u || ch >= 0x7Fu ? '?' : (char)ch);
	}
	if (lim < len)
		cw_s(w, "...");
	cw_c(w, '"');
}

u32 rxcal_caps_fmt(char *buf, u32 size, const struct rxcal_caps_in *in)
{
	struct cw w = { buf, size, 0, 0 };
	if (!size)
		return 0;
	cw_s(&w, ",\"rx_cal\":{\"cmd\":");
	cw_u(&w, in->cmd);
	cw_s(&w, ",\"apply\":");
	cw_q(&w, in->apply);
	cw_s(&w, ",\"rate_ksps\":");
	cw_u(&w, in->rate_ksps);
	cw_s(&w, ",\"why\":");
	cw_q(&w, in->why);
	cw_s(&w, ",\"timing\":");
	cw_q(&w, in->timing);
	cw_s(&w, ",\"timing_why\":");
	cw_q(&w, in->twhy);
	cw_s(&w, ",\"timing_mask\":");
	cw_i(&w, in->timing_mask);
	cw_s(&w, ",\"job\":");
	cw_q(&w, in->job);
	cw_s(&w, ",\"job_why\":");
	cw_q(&w, in->job_why);
	cw_s(&w, ",\"write\":");
	cw_u(&w, in->write);
	cw_s(&w, in->disk_write ? ",\"disk_write\":true" : ",\"disk_write\":false");
	cw_s(&w, ",\"method2\":\"not made\",\"job_duty\":");
	cw_i(&w, in->job_duty);
	cw_s(&w, ",\"ver_wrong\":");                  /* Sh4: bus data unusable — wrong samples (|x − sine| > T) in the check; −1 — no check refusal */
	cw_i(&w, in->ver_wrong);
	cw_s(&w, ",\"ver_span\":");                   /* code swing in the check (hi − lo) of the refused lane; −1 — none */
	cw_i(&w, in->ver_span);
	cw_c(&w, '}');
	if (w.over) {
		buf[0] = 0;
		return 0;
	}
	buf[w.n] = 0;
	return w.n;
}

/* ---- Sh4: check of the chosen position — residual from a sine of known frequency (rxcal.h) ---- */
int rxcal_wrong(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, u32 *wrong, u32 *emax16, u32 *lo, u32 *hi)
{
	u64 p0, dp;
	struct rxfit f0, f1;
	rx_s64 q;
	u32 j, it, w = 0, em = 0, l = 255, h = 0;
	u64 ph;
	s32 s, c;

	*wrong = *emax16 = *lo = *hi = 0;
	if (n < 64 || !rn || !rd || rd >= (1ULL << 42) || rn >= (1ULL << 32))
		return -1;
	p0 = rx_phase(ts * 16u + slot, rn, rd);
	dp = rx_phase(8, rn, rd);
	if (rx_pass(x, n, p0, dp, 0, &f0))
		return -1;
	for (it = 0; it < 3; it++) {                  /* fit over the accepted samples: outliers (wrong samples) do not pull it */
		f0.thr16 = RXCAL_WRONG_REJ16;
		if (rx_pass(x, n, p0, dp, &f0, &f1))
			return -1;
		f0 = f1;
	}
	q = (rx_s64)f0.a16 * f0.a16 + (rx_s64)f0.b16 * f0.b16;
	if (q < (rx_s64)RXCAL_AMP_MIN * RXCAL_AMP_MIN * 256)    /* amplitude < 8 codes — no signal */
		return -1;
	for (j = 0, ph = p0; j < n; j++, ph += dp) {
		rx_s64 e;
		u32 a;
		rx_sc(ph, &s, &c);
		e = ((rx_s64)x[j] << 4) - f0.ym16 - (((rx_s64)f0.a16 * (s - f0.sm) + (rx_s64)f0.b16 * (c - f0.cm)) >> 20);
		a = (u32)(e < 0 ? -e : e);
		if (a > RXCAL_WRONG_T16)
			w++;
		if (a > em)
			em = a;
		if (x[j] < l)
			l = x[j];
		if (x[j] > h)
			h = x[j];
	}
	*wrong = w;
	*emax16 = em;
	*lo = l;
	*hi = h;
	return 0;
}
