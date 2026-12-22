/* RADIO, R6: MOT SlideShow slide (baseline JPEG) -> RGB565 for the DAB MAIN picture area (320 × 240), in parts.
 * Decoder — TJpgDec R0.03 (ChaN), third_party/tjpgd (source, version, licence, checksums — THIRD_PARTY.md); the decoder files
 * are unmodified except for the tjpgdcnf.h switches (JD_FORMAT 1 — RGB565, JD_FASTDECODE 1). Here tjpgd.c is included whole so that
 * the jd_decomp() loop (all MCUs in one call, ≈ 10–20 ms on the A7 🟡) runs ONE MCU ROW per dabm_jpg_step() call — in the same
 * order mcu_load / mcu_output / restart as in jd_decomp. No malloc: 8 KB pool, two picture buffers of 320 × 240. */
#include "dabm_jpg.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "third_party/tjpgd/tjpgd.c"
#pragma GCC diagnostic pop

#define OW 320
#define OH 240

static JDEC jd;
static uint8_t pool[8192] __attribute__((aligned(8)));
static uint16_t out[2][OW * OH];
static uint8_t back;                          /* buffer being decoded into */
static uint16_t ow[2], oh[2];
static struct { const uint8_t *p; uint32_t n, pos; } src;
static unsigned int jx, jy, jmx, jmy;
static uint16_t jrst, jrsc;

static size_t in_fn(JDEC *d, uint8_t *buf, size_t n)
{
	(void)d;
	uint32_t left = src.n - src.pos;
	if (n > left)
		n = left;
	if (buf)
		for (size_t i = 0; i < n; i++)
			buf[i] = src.p[src.pos + i];
	src.pos += (uint32_t)n;
	return n;
}

static int out_fn(JDEC *d, void *bm, JRECT *r)
{
	(void)d;
	const uint16_t *s = (const uint16_t *)bm;
	uint32_t w = (uint32_t)r->right - r->left + 1;
	for (uint32_t y = r->top; y <= r->bottom; y++, s += w) {
		if (y >= OH)
			continue;
		for (uint32_t x = 0; x < w; x++)
			if (r->left + x < OW)
				out[back][y * OW + r->left + x] = s[x];
	}
	return 1;
}

int dabm_jpg_start(const uint8_t *data, uint32_t len)
{
	src.p = data;
	src.n = len;
	src.pos = 0;
	if (jd_prepare(&jd, in_fn, pool, sizeof pool, 0) != JDR_OK)
		return -1;
	uint8_t sc = 0;                                    /* downscale 1/2, 1/4, 1/8 — to fit into 320 × 240 */
	while (sc < 3 && (((uint32_t)jd.width + (1u << sc) - 1) >> sc > OW || ((uint32_t)jd.height + (1u << sc) - 1) >> sc > OH))
		sc++;
	if (((uint32_t)jd.width + (1u << sc) - 1) >> sc > OW || ((uint32_t)jd.height + (1u << sc) - 1) >> sc > OH)
		return -2;
	jd.scale = sc;
	jmx = jd.msx * 8u;
	jmy = jd.msy * 8u;
	jd.dcv[2] = jd.dcv[1] = jd.dcv[0] = 0;
	jrst = jrsc = 0;
	jx = jy = 0;
	ow[back] = (uint16_t)((jd.width + (1u << sc) - 1) >> sc);
	oh[back] = (uint16_t)((jd.height + (1u << sc) - 1) >> sc);
	return 0;
}

int dabm_jpg_step(void)                            /* one MCU row (as the body of jd_decomp) */
{
	if (jy >= jd.height)
		return 0;
	for (jx = 0; jx < jd.width; jx += jmx) {
		if (jd.nrst && jrst++ == jd.nrst) {
			if (restart(&jd, jrsc++) != JDR_OK)
				return -1;
			jrst = 1;
		}
		if (mcu_load(&jd) != JDR_OK)
			return -1;
		if (mcu_output(&jd, out_fn, jx, jy) != JDR_OK)
			return -1;
	}
	jy += jmy;
	if (jy < jd.height)
		return 1;
	back ^= 1;                                    /* done: display this buffer, the next decode goes into the other */
	return 0;
}

const uint16_t *dabm_jpg_out(uint16_t *w, uint16_t *h)
{
	*w = ow[back ^ 1];
	*h = oh[back ^ 1];
	return out[back ^ 1];
}
