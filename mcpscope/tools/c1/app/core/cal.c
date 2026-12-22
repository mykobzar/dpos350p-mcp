/* Calibration file C3 in RAM: check and read (cal.h, dpos350p/docs/54_cal_format.md). Never writes anything. */
#include "cal.h"

#define SID_BASE 0x01C23800u            /* 🟡 U-Boot cpu_sun4i.h / cpu_info.c sunxi_get_sid (see cal.h) */

_Static_assert(sizeof(struct cal_hdr) == CAL_HDR_SIZE, "cal_hdr");
_Static_assert(sizeof(struct cal_timing) == 32, "cal_timing");
_Static_assert(sizeof(struct cal_buscorr) == 36, "cal_buscorr");
_Static_assert(sizeof(struct cal_az_entry) == 12, "cal_az_entry");
_Static_assert(sizeof(struct cal_sc_entry) == 16, "cal_sc_entry");
_Static_assert(sizeof(struct cal_metrics) == 24, "cal_metrics");
_Static_assert(sizeof(struct cal_pclk) == 16, "cal_pclk");
_Static_assert(sizeof(struct cal_lanes) == 40, "cal_lanes");

struct sec_hdr { u16 type, version; u32 len; };

static const u8 *file;
static u32 file_len;
static int state = CAL_NONE;
static struct cal_lane8 lane8;          /* scope8 CPU bus correction (cal_lane8_build) */
static u32 lane8_on;

static const u32 crc_nib[16] = {        /* CRC-32 (zlib, reflected 0xEDB88320), 4 bits at a time */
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

#ifndef CAL_SID_HOST                            /* PC tests (host/tests/test_cal_apply.py) give their own */
void cal_sid_read(u32 sid[4])
{
	for (u32 i = 0; i < 4; i++)
		sid[i] = REG32(SID_BASE + 4 * i);
}
#endif

void cal_clear(void)
{
	file = 0;
	file_len = 0;
	state = CAL_NONE;
	lane8_on = 0;
}

int cal_state(void) { return state; }

const struct cal_hdr *cal_header(void) { return state == CAL_OK ? (const struct cal_hdr *)file : 0; }

/* Walk sections: → 0 if the layout is broken. */
static int walk_ok(const u8 *p, u32 total, u32 nsec)
{
	u32 pos = CAL_HDR_SIZE;
	for (u32 i = 0; i < nsec; i++) {
		const struct sec_hdr *s = (const struct sec_hdr *)(p + pos);
		if (total - pos < sizeof *s)
			return 0;
		pos += sizeof *s;
		if (s->len > total - pos)
			return 0;
		pos += (s->len + 3u) & ~3u;
		if (pos > total)
			return 0;
	}
	return pos == total;
}

int cal_load(const void *pv, u32 len, const u32 sid[4], u32 usercode)
{
	const u8 *p = pv;
	const struct cal_hdr *h = pv;
	static const u8 zero4[4];
	u32 c;

	cal_clear();
	if (!p || ((unsigned long)p & 3) || len < CAL_HDR_SIZE || len > CAL_MAX_SIZE)
		return state = p ? CAL_BAD_FORMAT : CAL_NONE;
	if (h->magic[0] != CAL_MAGIC0 || h->magic[1] != CAL_MAGIC1 || h->version != CAL_VERSION ||
	    h->hdr_size != CAL_HDR_SIZE || h->total_len < CAL_HDR_SIZE || h->total_len > len || (h->total_len & 3))
		return state = CAL_BAD_FORMAT;
	c = crc_add(0xFFFFFFFFu, p, 60);
	c = crc_add(c, zero4, 4);
	c = ~crc_add(c, p + CAL_HDR_SIZE, h->total_len - CAL_HDR_SIZE);
	if (c != h->crc)
		return state = CAL_BAD_CRC;
	if (!walk_ok(p, h->total_len, h->n_sections))
		return state = CAL_BAD_FORMAT;
	if (sid && (h->sid[0] != sid[0] || h->sid[1] != sid[1] || h->sid[2] != sid[2] || h->sid[3] != sid[3]))
		return state = CAL_SID_MISMATCH;
	if (usercode && h->usercode != usercode)
		return state = CAL_USERCODE_MISMATCH;
	file = p;
	file_len = h->total_len;
	return state = CAL_OK;
}

static int rate_typed(u16 type)
{
	return type == CAL_TIMING || type == CAL_BUSCORR || type == CAL_LUT || type == CAL_METRICS || type == CAL_RXDELAY ||
	       type == CAL_PCLK || type == CAL_LANES;
}

/* Smallest valid payload of a rate section: a shorter one is skipped when choosing (SEC-T-038 item 7) — it must not win
 * over a valid section of another rate. */
static u32 min_len(u16 type)
{
	switch (type) {
	case CAL_TIMING:  return sizeof(struct cal_timing);
	case CAL_BUSCORR: return sizeof(struct cal_buscorr);
	case CAL_METRICS: return sizeof(struct cal_metrics);
	case CAL_RXDELAY: return sizeof(struct cal_rxdelay);
	case CAL_PCLK:    return sizeof(struct cal_pclk);
	case CAL_LANES:   return sizeof(struct cal_lanes);
	case CAL_LUT:     return 12u + 8u * 2u * 256u * 2u;
	default:          return 0;
	}
}

/* One pass over the sections. For a rate-typed section and rate_hz != CAL_ANY the best one wins (2026-11-14):
 * the exact rate, then rate 0 («any»), then the nearest rate (a tie → the lower rate, nearer the ADC datasheet);
 * equal ones → the first in the file. *sec_rate = rate_hz of the chosen section (0 = «any»). */
static const void *pick(u16 type, u32 rate_hz, u32 channel, u32 *len, u32 *sec_rate)
{
	const struct cal_hdr *h = cal_header();
	const void *best = 0;
	u32 pos = CAL_HDR_SIZE, best_len = 0, best_rate = 0;
	u64 best_score = ~0ull;

	if (!h)
		return 0;
	for (u32 i = 0; i < h->n_sections; i++) {
		const struct sec_hdr *s = (const struct sec_hdr *)(file + pos);
		const u8 *pl = file + pos + sizeof *s;
		u32 r = 0;
		u64 score = 0;
		pos += sizeof *s + ((s->len + 3u) & ~3u);
		if (s->type != type || s->version != 1 || s->len < min_len(type))
			continue;
		if (type == CAL_PCLK && ((const struct cal_pclk *)pl)->win_hi <= ((const struct cal_pclk *)pl)->win_lo)
			continue;                           /* empty window: not a window (SEC-T-038 item 6) */
		if (channel != CAL_ANY && (type == CAL_AUTOZERO || type == CAL_SCALE) && s->len >= 1 && pl[0] != channel)
			continue;
		if (rate_typed(type) && s->len >= 4)
			r = *(const u32 *)pl;
		if (rate_hz != CAL_ANY && r && r != rate_hz) {
			u32 d = r > rate_hz ? r - rate_hz : rate_hz - r;
			score = 2 + 2 * (u64)d + (r > rate_hz);   /* nearest; the lower one first on a tie */
		} else if (rate_hz != CAL_ANY && !r && rate_typed(type))
			score = 1;
		if (score < best_score) {
			best = pl;
			best_len = s->len;
			best_rate = r;
			best_score = score;
			if (!score)
				break;
		}
	}
	if (best) {
		if (len)
			*len = best_len;
		if (sec_rate)
			*sec_rate = best_rate;
	}
	return best;
}

const void *cal_section(u16 type, u32 rate_hz, u32 channel, u32 *len)
{
	return pick(type, rate_hz, channel, len, 0);
}

u32 cal_section_rate(u16 type, u32 rate_hz)
{
	u32 r = CAL_ANY;
	return pick(type, rate_hz, CAL_ANY, 0, &r) ? r : CAL_ANY;
}

const struct cal_rxdelay *cal_rxdelay(u32 rate_hz)
{
	u32 n;
	const struct cal_rxdelay *x = cal_section(CAL_RXDELAY, rate_hz, CAL_ANY, &n);
	return x && n >= sizeof *x ? x : 0;
}

int cal_has_type(u16 type)
{
	const struct cal_hdr *h = cal_header();
	u32 pos = CAL_HDR_SIZE;

	if (!h)
		return 0;
	for (u32 i = 0; i < h->n_sections; i++) {
		const struct sec_hdr *s = (const struct sec_hdr *)(file + pos);
		if (s->type == type)
			return 1;
		pos += sizeof *s + ((s->len + 3u) & ~3u);
	}
	return 0;
}

const struct cal_pclk *cal_pclk(u32 rate_hz)
{
	u32 n;
	const struct cal_pclk *x = cal_section(CAL_PCLK, rate_hz, CAL_ANY, &n);
	return x && n >= sizeof *x ? x : 0;
}

const struct cal_timing *cal_timing(u32 rate_hz)
{
	u32 n;
	const struct cal_timing *t = cal_section(CAL_TIMING, rate_hz, CAL_ANY, &n);
	return t && n >= sizeof *t ? t : 0;
}

const struct cal_buscorr *cal_buscorr(u32 rate_hz)
{
	u32 n;
	const struct cal_buscorr *b = cal_section(CAL_BUSCORR, rate_hz, CAL_ANY, &n);
	return b && n >= sizeof *b ? b : 0;
}

/* AUTOZERO and SCALE: u8 channel, u8, u16 count, then entries */
static const void *entry(u16 type, u32 channel, u32 vdiv_idx, u32 esize)
{
	u32 n;
	const u8 *p = cal_section(type, CAL_ANY, channel, &n);
	if (!p || n < 4)
		return 0;
	u32 cnt = *(const u16 *)(p + 2);
	if (cnt > (n - 4) / esize)
		return 0;
	for (u32 i = 0; i < cnt; i++)
		if (p[4 + i * esize] == vdiv_idx)
			return p + 4 + i * esize;
	return 0;
}

const struct cal_az_entry *cal_autozero(u32 channel, u32 vdiv_idx)
{
	return entry(CAL_AUTOZERO, channel, vdiv_idx, sizeof(struct cal_az_entry));
}

/* Autozero entry for a coupling (section byte 1: 0 DC, 1 AC, 255 any): an exact coupling first, then «any». */
const struct cal_az_entry *cal_autozero_cpl(u32 channel, u32 coupling, u32 vdiv_idx)
{
	const struct cal_hdr *h = cal_header();
	const struct cal_az_entry *any = 0;
	u32 pos = CAL_HDR_SIZE;

	if (!h)
		return 0;
	for (u32 i = 0; i < h->n_sections; i++) {
		const struct sec_hdr *s = (const struct sec_hdr *)(file + pos);
		const u8 *pl = file + pos + sizeof *s;
		pos += sizeof *s + ((s->len + 3u) & ~3u);
		if (s->type != CAL_AUTOZERO || s->version != 1 || s->len < 4 || pl[0] != channel ||
		    (pl[1] != coupling && pl[1] != 255))
			continue;
		u32 cnt = *(const u16 *)(pl + 2);
		if (cnt > (s->len - 4) / sizeof(struct cal_az_entry))
			continue;
		for (u32 k = 0; k < cnt; k++) {
			const struct cal_az_entry *e = (const struct cal_az_entry *)(pl + 4 + k * sizeof *e);
			if (e->vdiv_idx != vdiv_idx)
				continue;
			if (pl[1] == coupling)
				return e;
			if (!any)
				any = e;
		}
	}
	return any;
}

const struct cal_sc_entry *cal_scale(u32 channel, u32 vdiv_idx)
{
	return entry(CAL_SCALE, channel, vdiv_idx, sizeof(struct cal_sc_entry));
}

const s16 *cal_lut(u32 rate_hz, u32 *flip)
{
	u32 n;
	const u8 *p = cal_section(CAL_LUT, rate_hz, CAL_ANY, &n);
	if (!p || n < 12 + 8 * 2 * 256 * 2 || p[4] != 8 || p[5] != 2 || *(const u16 *)(p + 6) != 256)
		return 0;
	if (flip)
		*flip = p[8];
	return (const s16 *)(p + 12);
}

/* Bus places depend on the ADC clock and the PCLK window of the rate (old scope_cal records: cycles differ between settings):
 * unlike the other rate sections, a lanes section of ANOTHER rate is not used — only the exact rate or «any» (0)
 * (SEC-T-055 F-3, docs/54 §8). Without it the table keeps the design's order and no cycles (buscorr / lut still apply). */
const struct cal_lanes *cal_lanes(u32 rate_hz)
{
	u32 n;
	const struct cal_lanes *x = cal_section(CAL_LANES, rate_hz, CAL_ANY, &n);
	if (!x || n < sizeof *x || (x->rate_hz && rate_hz != CAL_ANY && x->rate_hz != rate_hz))
		return 0;
	u32 seen = 0;
	for (u32 l = 0; l < 8; l++) {
		if (x->cycles[l] > CAL_LANES_CYC_MAX || x->cycles[l] < -CAL_LANES_CYC_MAX)
			return 0;                           /* not a bus place this core can apply: a damaged or wrong section */
		if (x->order[l] < 8)
			seen |= 1u << x->order[l];
	}
	if ((x->flags & 2u) && seen != 0xFFu)
		return 0;                               /* order: not a permutation of the 8 buses */
	return x;
}

/* out = clamp(round(16·(128 + ((x·256 + lut − 32768)·g / 16384 + off) / 256)), 0..4080), integer only (calfile.lane_table
 * mirrors it bit for bit): the product is rounded half up (floor of + 8192), the result too (floor of + 8). */
static u16 lane_code(u32 x, s32 lut_q8, u32 g14, s32 off_q8)
{
	long long d = (long long)((s32)(x << 8) + lut_q8 - 32768) * (long long)g14;
	long long q8 = 32768 + ((d + 8192) >> 14) + off_q8;
	long long y = (q8 + (1 << (7 - CAL_L8_Q))) >> (8 - CAL_L8_Q);
	return (u16)(y < 0 ? 0 : y > (255 << CAL_L8_Q) ? (255 << CAL_L8_Q) : y);
}

u32 cal_lane8_build(u32 rate_hz)
{
	const struct cal_buscorr *bc = cal_buscorr(rate_hz);
	const struct cal_lanes *ln = cal_lanes(rate_hz);
	const s16 *lut;
	u32 flip = 0, used = 0;

	lane8_on = 0;
	if (!bc && !ln)
		return 0;                               /* a file without the bus sections: as before T-055 */
	lut = cal_lut(rate_hz, &flip);
	used = (bc ? CAL_L8_BUSCORR : 0) | (lut ? CAL_L8_LUT : 0) | (ln ? CAL_L8_LANES : 0);
	for (u32 l = 0; l < 8; l++) {
		u32 g = bc && bc->bus[l].gain_q14 ? bc->bus[l].gain_q14 : 16384u;   /* gain 0: not a gain (as corr_regs) */
		s32 o = bc ? bc->bus[l].offset_q8 : 0;
		static const u8 ord0[8] = { 1, 4, 0, 7, 3, 6, 2, 5 };   /* the design's order (p1frame.c order8) */
		lane8.cyc[l] = ln ? ln->cycles[l] : 0;
		lane8.ord[l] = ln && (ln->flags & 2u) ? ln->order[l] : ord0[l];
		for (u32 p = 0; p < 2; p++)
			for (u32 x = 0; x < 256; x++)
				lane8.tab[l][p][x] = lane_code(x, lut ? lut[(l * 2u + ((p ^ flip) & 1u)) * 256u + x] : 0, g, o);
	}
	lane8_on = 1;
	return used;
}

const struct cal_lane8 *cal_lane8(void) { return lane8_on && state == CAL_OK ? &lane8 : 0; }

void cal_lane8_off(void) { lane8_on = 0; }

static void put32(u8 *o, u32 v) { o[0] = (u8)v; o[1] = (u8)(v >> 8); o[2] = (u8)(v >> 16); o[3] = (u8)(v >> 24); }

u32 cal_get(const u8 *in, u32 in_len, u8 *out, u32 out_cap)
{
	const struct cal_hdr *h = cal_header();
	u32 off = 0, max = 0xFFFFFFFFu, n = 0;

	if (out_cap < CAL_GET_HDR)
		return 0;
	if (in_len >= 4)
		off = in[0] | (u32)in[1] << 8 | (u32)in[2] << 16 | (u32)in[3] << 24;
	if (in_len >= 8)
		max = in[4] | (u32)in[5] << 8 | (u32)in[6] << 16 | (u32)in[7] << 24;
	out[0] = (u8)state;
	out[1] = h ? (u8)h->version : 0;
	out[2] = (u8)CAL_HDR_SIZE;
	out[3] = 0;
	put32(out + 4, h ? h->crc : 0);
	put32(out + 8, h ? file_len : 0);
	if (h && off < file_len) {
		n = file_len - off;
		if (n > max)
			n = max;
		if (n > out_cap - CAL_GET_HDR)
			n = out_cap - CAL_GET_HDR;
		for (u32 i = 0; i < n; i++)
			out[CAL_GET_HDR + i] = file[off + i];
	}
	put32(out + 12, off);
	put32(out + 16, n);
	return CAL_GET_HDR + n;
}
