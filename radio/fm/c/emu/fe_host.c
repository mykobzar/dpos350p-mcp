/* R4-g. PC: the same fe_main.c, input — an int16 IQ file, output — audio and MPX (int16) + result (fe_res_t) — for comparison with A7.
   fe_host IQ.bin FS_IN NHB STEREO OUT_PREFIX */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
typedef struct {
	int32_t pi, ps_ok, rt_ok, rt_len, pty, n_blocks, n_raw_err, n_uncorr, frames, aud_drop, stereo, rds_sync;
	uint8_t ps[8], rt[64];
	float cn_m2m4, cn_mpx, f_off, pilot_hz, blend, rds_phase, rds_snr, dev_peak;
} fe_res_t;
int fe_init(uint32_t fs_in_hz, int nhb, int stereo);
uint32_t fe_run(const int16_t *iq, uint32_t n, int16_t *aud, uint32_t aud_cap, int16_t *mpx, uint32_t mcap, uint32_t *mpx_got);
void fe_result(fe_res_t *r);

int main(int argc, char **argv)
{
	if (argc < 6) return 2;
	FILE *f = fopen(argv[1], "rb");
	if (!f) return 2;
	fseek(f, 0, SEEK_END);
	long n = ftell(f) / 4;
	fseek(f, 0, SEEK_SET);
	int16_t *iq = malloc((size_t)n * 4);
	if (fread(iq, 4, (size_t)n, f) != (size_t)n) return 2;
	fclose(f);
	int st = atoi(argv[4]);
	if (fe_init((uint32_t)atol(argv[2]), atoi(argv[3]), st)) return 3;
	uint32_t acap = (uint32_t)(n / 4 + 100000), mcap = (uint32_t)n, mg;
	int16_t *aud = malloc((size_t)acap * 4), *mpx = malloc((size_t)mcap * 2);
	uint32_t na = fe_run(iq, (uint32_t)n, aud, acap, mpx, mcap, &mg);
	fe_res_t r;
	fe_result(&r);
	char p[512];
	snprintf(p, sizeof p, "%s.aud", argv[5]); f = fopen(p, "wb"); fwrite(aud, 2, (size_t)na * (st ? 2 : 1), f); fclose(f);
	snprintf(p, sizeof p, "%s.mpx", argv[5]); f = fopen(p, "wb"); fwrite(mpx, 2, mg, f); fclose(f);
	snprintf(p, sizeof p, "%s.res", argv[5]); f = fopen(p, "wb"); fwrite(&r, sizeof r, 1, f); fclose(f);
	printf("host: audio %u, MPX %u, PI %04X\n", na, mg, (unsigned)r.pi);
	return 0;
}
