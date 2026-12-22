/* R4-a. Tables and channel coding, port of the model's dab_std.py / dab_fic.py. */
#include "dab_tab.h"
#include "dab_fft.h"

uint8_t dab_prs_ph[DAB_K];
uint16_t dab_fmap_pos[DAB_K];
uint8_t dab_conv_out[128];
uint8_t dab_prbs_bytes[DAB_MAX_LF_BITS / 8];

/* EN §14.3.2, tables 39/40 (Mode I) */
static const uint8_t H[4][32] = {
	{0,2,0,0,0,0,1,1,2,0,0,0,2,2,1,1,0,2,0,0,0,0,1,1,2,0,0,0,2,2,1,1},
	{0,3,2,3,0,1,3,0,2,1,2,3,2,3,3,0,0,3,2,3,0,1,3,0,2,1,2,3,2,3,3,0},
	{0,0,0,2,0,2,1,3,2,2,0,2,2,0,1,3,0,0,0,2,0,2,1,3,2,2,0,2,2,0,1,3},
	{0,1,2,1,0,3,3,2,2,3,2,1,2,1,3,2,0,1,2,1,0,3,3,2,2,3,2,1,2,1,3,2}};
static const uint8_t PRS_I[48] = {0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3,
	0,3,2,1,0,3,2,1,0,3,2,1,0,3,2,1,0,3,2,1,0,3,2,1};
static const uint8_t PRS_N[48] = {1,2,0,1,3,2,2,3,2,1,2,3,1,2,3,3,2,2,2,1,1,3,1,2,
	3,1,1,1,2,2,1,0,2,2,3,3,0,2,1,3,3,3,3,0,3,0,1,1};
static const uint8_t ORDER[8] = {0, 4, 2, 6, 1, 5, 3, 7};
static uint32_t pi_mask[25];             /* bit b (0..31) = position in vector PI_x */

static int kpos(int k) { return k < 0 ? k + 768 : k + 767; }

void dab_tab_init(void)
{
	dab_fft_init();
	for (int blk = 0; blk < 48; blk++) {
		int kp = blk < 24 ? -768 + 32 * blk : 1 + 32 * (blk - 24);
		for (int j = 0; j < 32; j++)
			dab_prs_ph[kpos(kp + j)] = (uint8_t)((H[PRS_I[blk]][j] + PRS_N[blk]) & 3);
	}
	int a = 0, n = 0;
	for (int i = 0; i < 2048; i++) {
		if (a >= 256 && a <= 1792 && a != 1024)
			dab_fmap_pos[n++] = (uint16_t)kpos(a - 1024);
		a = (13 * a + 511) % 2048;
	}
	static const uint8_t G[4] = {0133, 0171, 0145, 0133};
	for (int r = 0; r < 128; r++) {
		uint8_t o = 0;
		for (int g = 0; g < 4; g++)
			{
			int v = r & G[g], par = 0;
			while (v) {
				par ^= v & 1;
				v >>= 1;
			}
			o = (uint8_t)(o << 1 | par);
		}
		dab_conv_out[r] = o;
	}
	for (int x = 1; x <= 24; x++) {
		uint32_t m = 0;
		for (int r = 0; r < 8; r++)
			m |= 1u << (r * 4);
		for (int j = 0; j < x; j++)
			m |= 1u << (ORDER[j % 8] * 4 + 1 + j / 8);
		pi_mask[x] = m;
	}
	uint16_t s = 0x1FF;                  /* register x^9+x^5+1, all ones; bit 8 — the model's s[8] */
	for (int i = 0; i < DAB_MAX_LF_BITS / 8; i++) {
		uint8_t byte = 0;
		for (int j = 0; j < 8; j++) {
			int b = ((s >> 8) ^ (s >> 4)) & 1;
			byte = (uint8_t)(byte << 1 | b);
			s = (uint16_t)(((s << 1) | b) & 0x1FF);
		}
		dab_prbs_bytes[i] = byte;
	}
}

int dab_punct_len(const dab_punct_t *prof, int nprof)
{
	int n = 12;
	for (int i = 0; i < nprof; i++)
		n += prof[i].n * 4 * (8 + prof[i].pi);
	return n;
}

int dab_depuncture(const int8_t *in, int8_t *mother, const dab_punct_t *prof, int nprof)
{
	int i = 0, o = 0;
	for (int p = 0; p < nprof; p++) {
		uint32_t m = pi_mask[prof[p].pi];
		for (int b = 0; b < 4 * prof[p].n; b++)
			for (int j = 0; j < 32; j++)
				mother[o++] = (m >> j & 1) ? in[i++] : 0;
	}
	for (int j = 0; j < 24; j++)                   /* PI_X = 1100 × 6 */
		mother[o++] = (j & 3) < 2 ? in[i++] : 0;
	return i;
}

void dab_conv_encode(const uint8_t *bits, int nbits, uint8_t *out)
{
	int st = 0;
	for (int i = 0; i < nbits + 6; i++) {
		int b = i < nbits ? (bits[i >> 3] >> (7 - (i & 7))) & 1 : 0;
		int r = b << 6 | st;
		uint8_t o = dab_conv_out[r];
		for (int g = 0; g < 4; g++)
			out[4 * i + g] = (o >> (3 - g)) & 1;
		st = r >> 1;
	}
}

int dab_eep_profile(int opt, int level, int size, dab_punct_t prof[2])
{
	int n, rate;
	if (level < 0 || level > 3)
		return 0;
	if (opt == 0) {
		static const uint8_t div[4] = {12, 8, 6, 4}, P[4][2] = {{24, 23}, {14, 13}, {8, 7}, {3, 2}};
		n = size / div[level];
		int L1[4] = {6 * n - 3, 2 * n - 3, 6 * n - 3, 4 * n - 3}, L2[4] = {3, 4 * n + 3, 3, 2 * n + 3};
		prof[0].n = (uint16_t)L1[level]; prof[0].pi = P[level][0];
		prof[1].n = (uint16_t)L2[level]; prof[1].pi = P[level][1];
		rate = 8 * n;
	} else if (opt == 1) {
		static const uint8_t div[4] = {27, 21, 18, 15}, P[4][2] = {{10, 9}, {6, 5}, {4, 3}, {2, 1}};
		n = size / div[level];
		prof[0].n = (uint16_t)(24 * n - 3); prof[0].pi = P[level][0];
		prof[1].n = 3; prof[1].pi = P[level][1];
		rate = 32 * n;
	} else
		return 0;
	if (n < 1 || rate * 24 > DAB_MAX_LF_BITS || size > DAB_MAX_CU)
		return 0;
	return rate;
}

uint16_t dab_crc16(const uint8_t *d, int n, uint16_t poly, uint16_t init)
{
	uint16_t c = init;
	for (int i = 0; i < n; i++) {
		c ^= (uint16_t)(d[i] << 8);
		for (int j = 0; j < 8; j++)
			c = (c & 0x8000) ? (uint16_t)((c << 1) ^ poly) : (uint16_t)(c << 1);
	}
	return c;
}

int dab_crc_ok(const uint8_t *d, int n)
{
	return n > 2 && (uint16_t)~dab_crc16(d, n - 2, 0x1021, 0xFFFF) == (d[n - 2] << 8 | d[n - 1]);
}

int dab_firecode_ok(const uint8_t *sf)
{
	return dab_crc16(sf + 2, 9, 0x782F, 0) == (sf[0] << 8 | sf[1]);
}

/* EBU Latin (EN 300 401 annex C / TS 101 756 table 1) — the same characters as in the model (dab_fic.EBU) 🟡 */
static const struct { uint8_t c; uint16_t u; } EBU[] = {
	{0x80, 0xE1}, {0x81, 0xE0}, {0x82, 0xE9}, {0x83, 0xE8}, {0x84, 0xED}, {0x85, 0xEC}, {0x86, 0xF3},
	{0x87, 0xF2}, {0x88, 0xFA}, {0x89, 0xF9}, {0x8A, 0xD1}, {0x8B, 0xC7}, {0x8C, 0x15E}, {0x8D, 0xDF},
	{0x8E, 0xA1}, {0x8F, 0x132}, {0x90, 0xE2}, {0x91, 0xE4}, {0x92, 0xEA}, {0x93, 0xEB}, {0x94, 0xEE},
	{0x95, 0xEF}, {0x96, 0xF4}, {0x97, 0xF6}, {0x98, 0xFB}, {0x99, 0xFC}, {0x9A, 0xF1}, {0x9B, 0xE7},
	{0x9C, 0x15F}, {0xC1, 0xC1}, {0xC2, 0xC0}, {0xC3, 0xC9}, {0xC4, 0xC8}, {0xD1, 0xC2}, {0xD2, 0xC4},
	{0xD3, 0xCA}, {0xD4, 0xCB}, {0xD6, 0xD4}, {0xD7, 0xD6}, {0xD8, 0xDB}, {0xD9, 0xDC}};

int dab_text_utf8(const uint8_t *src, int n, int charset, char *dst, int dstmax)
{
	int o = 0;
	for (int i = 0; i < n && o + 4 < dstmax; i++) {
		uint32_t u = src[i];
		if (charset == 15) {
			dst[o++] = (char)src[i];
			continue;
		}
		if (charset != 4) {
			if (u >= 0x20 && u < 0x7F)
				;
			else {
				uint32_t m = '?';
				for (unsigned j = 0; j < sizeof EBU / sizeof EBU[0]; j++)
					if (EBU[j].c == u)
						m = EBU[j].u;
				u = m;
			}
		}
		if (u < 0x80)
			dst[o++] = (char)u;
		else {
			dst[o++] = (char)(0xC0 | u >> 6);
			dst[o++] = (char)(0x80 | (u & 63));
		}
	}
	dst[o] = 0;
	return o;
}
