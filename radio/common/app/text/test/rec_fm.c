/* R4-z. PC only: raw RDS codes (PS, RT, RT+) from a Pluto recording via fm/c (the fm/c sources are not changed).
   rec_fm recording.cs16 out.txt — input as in fm_host --R 1 (shift −250 kHz, ×16, fm_rx does ÷4 itself).
   Output: PS pi hex / RT hex / RTP type hex — every new version of a string. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fm_rx.h"

static fm_rx_t rx;

static void hex(FILE *f, const uint8_t *b, int n)
{
	for (int i = 0; i < n; i++)
		fprintf(f, "%02x", b[i]);
	fputc('\n', f);
}

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "rec_fm rec.cs16 out.txt\n"); return 2; }
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 2; }
	fseek(f, 0, SEEK_END);
	long n = ftell(f) / 4;
	fseek(f, 0, SEEK_SET);
	int16_t *iq = malloc(n * 4);
	if (fread(iq, 4, n, f) != (size_t)n) return 2;
	fclose(f);
	for (long i = 0; i < n; i++) {
		int32_t xr = iq[2 * i] * 16, xi = iq[2 * i + 1] * 16, yr, yi;
		switch (i & 3) {
		case 0: yr = xr; yi = xi; break;
		case 1: yr = xi; yi = -xr; break;
		case 2: yr = -xr; yi = -xi; break;
		default: yr = -xi; yi = xr; break;
		}
		iq[2 * i] = (int16_t)(yr > 32767 ? 32767 : yr < -32768 ? -32768 : yr);
		iq[2 * i + 1] = (int16_t)(yi > 32767 ? 32767 : yi < -32768 ? -32768 : yi);
	}
	fm_rx_cfg_t c;
	fm_rx_default(&c, 1e6, 2);
	if (fm_rx_init(&rx, &c)) return 2;
	FILE *o = fopen(argv[2], "w");
	uint8_t ps[8], rt[64], tp[2][64];
	int have_ps = 0, rt_n = -1, tp_n[2] = {-1, -1};
	static int16_t aud[1 << 16];
	for (long i = 0; i < n; i += 1532) {
		int k = n - i < 1532 ? (int)(n - i) : 1532;
		fm_rx_feed(&rx, iq + 2 * i, k);
		fm_rx_audio(&rx, aud, 1 << 15);
		const fm_rds_t *d = &rx.rds;
		if (d->ps_ok && (!have_ps || memcmp(ps, d->ps, 8))) {
			memcpy(ps, d->ps, 8);
			have_ps = 1;
			fprintf(o, "PS %04X ", (unsigned)d->pi);
			hex(o, ps, 8);
		}
		if (d->rt_ok && (d->rt_len != rt_n || memcmp(rt, d->rt, d->rt_len))) {
			rt_n = d->rt_len;
			memcpy(rt, d->rt, rt_n);
			fprintf(o, "RT ");
			hex(o, rt, rt_n);
		}
		for (int j = 0; j < 2; j++) {
			int ty = j ? 4 : 1, len;
			const uint8_t *p = fm_rds_rtp(d, ty, &len);
			if (p && (len != tp_n[j] || memcmp(tp[j], p, len))) {
				tp_n[j] = len;
				memcpy(tp[j], p, len);
				fprintf(o, "RTP %d ", ty);
				hex(o, p, len);
			}
		}
	}
	fclose(o);
	printf("%s: PI %04X, blocks %u\n", argv[1], (unsigned)(rx.rds.pi < 0 ? 0 : rx.rds.pi), rx.rds.n_blocks);
	return 0;
}
