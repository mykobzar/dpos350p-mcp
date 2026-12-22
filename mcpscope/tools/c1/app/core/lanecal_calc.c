/* Calibration of lane zeros and gains: pure computation (lanecal.h; Ch-019 §5). Built in the app and on the PC (tests). Integers. */
#include "lanecal.h"
#include "rxcal.h"

typedef long long lc_s64;

static u16 g16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 g32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void p16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void p32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static lc_s64 rdiv(lc_s64 a, lc_s64 b)   /* a / b rounding half away from zero (b > 0) */
{
	return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b);
}

/* All lanes — to the mean amplitude Ā and the mean zero C̄: G = Ā / A, O = C̄ − 128 − G·(C − 128) (section 2: y = 128 + (x − 128)·G + O).
 * The mean zero is not touched: the common channel zero is the "zeros" section (autozero, PC), here only the lane mismatch. */
int lanecal_coef(const s32 amp_q8[8], const s32 mean_q8[8], u32 rate_hz, struct lc_sec *s, u32 *bad)
{
	lc_s64 sa = 0, sc = 0, ga, cm;
	u32 l;

	*bad = 0;
	memset(s, 0, sizeof *s);
	s->rate_hz = rate_hz;
	for (l = 0; l < 8; l++) {
		if (amp_q8[l] <= 0)
			*bad |= 1u << l;
		sa += amp_q8[l];
		sc += mean_q8[l];
	}
	if (*bad)
		return -1;
	ga = (sa + 4) / 8;                                  /* Ā, codes × 256 */
	cm = rdiv(sc, 8);                                   /* C̄ */
	for (l = 0; l < 8; l++) {
		lc_s64 g14 = rdiv(ga * 16384, amp_q8[l]);        /* G × 16384 */
		lc_s64 dg = g14 - 16384, o8;
		o8 = cm - 128 * 256 - rdiv(g14 * (mean_q8[l] - 128 * 256), 16384);
		if ((dg < 0 ? -dg : dg) * 1000000 > (lc_s64)LC_GAIN_LIM_PPM * 16384 || o8 > LC_OFF_LIM_Q8 || o8 < -LC_OFF_LIM_Q8 ||
		    g14 <= 0 || g14 > 65535)
			*bad |= 1u << l;
		s->bus[l].gain_q14 = (u16)(g14 > 0 && g14 <= 65535 ? g14 : 16384);
		s->bus[l].offset_q8 = (short)(o8 > 32767 ? 32767 : o8 < -32768 ? -32768 : o8);
	}
	return *bad ? -1 : 0;
}

/* Corrected code by section 2 (D/54 §3; the PC corrects the same way): 128 + (x − 128)·g/16384 + o/256, x and the result — codes × 256. */
s32 lanecal_cor_q8(s32 x_q8, const struct lc_bus *b)
{
	return (s32)(128 * 256 + rdiv((lc_s64)(x_q8 - 128 * 256) * b->gain_q14, 16384) + b->offset_q8);
}

/* Threshold of the raw lane code for corrected level L: min{x : (x − 128)·g + 64·o ≥ (L − 128)·16384} (exact, integers), 256 — none. */
u32 lanecal_thr(u32 L, const struct lc_bus *b)
{
	lc_s64 rhs = ((lc_s64)L - 128) * 16384 - 64 * (lc_s64)b->offset_q8;
	u32 lo = 0, hi = 256;
	if (b->gain_q14 == 0)
		return rhs <= 0 ? 0u : 256u;
	while (lo < hi) {                                  /* the correction is monotonic (g > 0): binary search */
		u32 m = (lo + hi) / 2;
		if (((lc_s64)m - 128) * b->gain_q14 >= rhs)
			hi = m;
		else
			lo = m + 1;
	}
	return lo;
}

void lanecal_thr16(u32 lvl, u32 hyst, const struct lc_bus *place[8], u16 th[16])
{
	static const struct lc_bus id = { 0, 16384 };
	u32 lo = lvl > hyst ? lvl - hyst : 0, p;
	for (p = 0; p < 8; p++) {
		const struct lc_bus *b = place && place[p] ? place[p] : &id;
		th[p] = (u16)lanecal_thr(lvl, b);
		th[8 + p] = (u16)lanecal_thr(lo, b);
	}
}

/* ---- file (D/54 §2: 64-byte header, sections {u16 type, u16 version, u32 length, data up to 4}) ---- */
#define H_TOTAL 12u
#define H_NSEC  40u
#define H_CRC   60u
#define H_SID   16u
#define H_UC    32u
#define H_TOOL  48u

u32 lanecal_sec_get(const u8 *f, u32 len, u32 rate_hz, struct lc_sec *s)
{
	u32 n, k = RXF_HDR, i, l;
	if (!f || len < RXF_HDR)
		return 0;
	n = g16(f + H_NSEC);
	for (i = 0; i < n && k + 8 <= len; i++) {
		const u8 *h = f + k;
		l = g32(h + 4);
		if (l > len - k - 8)                 /* review F2-T: no overflow of k + 8 + l (bounds as in walk_ok), valid even without rxcal_file_check */
			return 0;
		if (g16(h) == LC_SEC_TYPE && g16(h + 2) == LC_SEC_VER && l >= LC_SEC_LEN_V1 && g32(h + 8) == rate_hz) {   /* another version of section 2 — not our format */
			u32 b;
			memset(s, 0, sizeof *s);
			s->rate_hz = rate_hz;
			if (l >= LC_SEC_LEN && h[8 + 41] == 1u) {      /* Sh4: link to RXCAL */
				s->rxcal_id = g32(h + 8 + 36);
				s->duty = h[8 + 40];
				s->linked = 1;
			}
			for (b = 0; b < 8; b++) {
				s->bus[b].offset_q8 = (short)g16(h + 12 + 4 * b);
				s->bus[b].gain_q14 = g16(h + 14 + 4 * b);
			}
			return 1;
		}
		k += 8 + ((l + 3u) & ~3u);
	}
	return 0;
}

static int replaced(const u8 *h, const struct lc_sec *s, u32 ns)
{
	u32 i;
	if (g16(h) != LC_SEC_TYPE || g32(h + 4) < 4)
		return 0;
	for (i = 0; i < ns; i++)
		if (g32(h + 8) == s[i].rate_hz)
			return 1;
	return 0;
}

int lanecal_file_build(const u8 *old, u32 old_len, const u32 sid[4], u32 usercode, const struct lc_sec *s, u32 ns, u8 *out,
                       u32 cap, u32 *len)
{
	u32 pos = RXF_HDR, nsec = 0, i, n, l, k, b;
	static const char tool[12] = "mcpscope-lc";

	if (cap < RXF_HDR)
		return -1;
	if (old) {
		if (old_len < RXF_HDR)
			return -1;
		memcpy(out, old, RXF_HDR);
		n = g16(old + H_NSEC);
		k = RXF_HDR;
		for (i = 0; i < n; i++) {                       /* other sections — byte by byte, in the former order */
			const u8 *h = old + k;
			l = 8 + ((g32(h + 4) + 3u) & ~3u);
			if (k + l > old_len)
				return -1;
			if (!replaced(h, s, ns)) {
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
		p32(out, 0x534F5044u);                          /* "DPOS" */
		p32(out + 4, 0x004C4143u);                      /* "CAL\0" */
		p16(out + 8, 1);
		p16(out + 10, RXF_HDR);
		for (i = 0; i < 4; i++)
			p32(out + H_SID + 4 * i, sid[i]);
		p32(out + H_UC, usercode);
		memcpy(out + H_TOOL, tool, 12);
	}
	for (i = 0; i < ns; i++) {
		if (8 + LC_SEC_LEN > cap - pos)
			return -1;
		p16(out + pos, LC_SEC_TYPE);
		p16(out + pos + 2, LC_SEC_VER);
		p32(out + pos + 4, LC_SEC_LEN);
		p32(out + pos + 8, s[i].rate_hz);
		for (b = 0; b < 8; b++) {
			p16(out + pos + 12 + 4 * b, (u16)s[i].bus[b].offset_q8);
			p16(out + pos + 14 + 4 * b, s[i].bus[b].gain_q14);
		}
		p32(out + pos + 8 + 36, s[i].rxcal_id);       /* Sh4: link to RXCAL */
		out[pos + 8 + 40] = s[i].duty;
		out[pos + 8 + 41] = s[i].linked ? 1u : 0u;
		out[pos + 8 + 42] = out[pos + 8 + 43] = 0;
		pos += 8 + LC_SEC_LEN;
		nsec++;
	}
	p32(out + H_TOTAL, pos);
	p16(out + H_NSEC, nsec);
	p32(out + H_CRC, 0);
	p32(out + H_CRC, rxcal_file_crc(out, pos));
	*len = pos;
	return 0;
}
