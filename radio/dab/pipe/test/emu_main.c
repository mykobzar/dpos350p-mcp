/* R4-e. Trial A7 image (not for the device): chain entry points for the emulator (test/pipe_emu.py, unicorn).
   The caller puts data into its own memory and calls the functions per AAPCS (r0-r3 → r0). Build flags — as in the app (dsp/). */
#include "dab_pipe.h"

static dab_pipe_t P;
static dp_rs_t RS;                       /* separate resampler: hash of outputs (bit-exact comparison with the PC) */
static uint32_t hash = 2166136261u;
static int16_t rs_out[2 * DP_RS_OUT_MAX];

int t_init(uint32_t fs, int r2, uint32_t sid, uint32_t flags);
int t_frame(const uint8_t *fr);
uint32_t t_work(void);
int t_read(int16_t *dst, int n);
void t_status(dab_pipe_status_t *s);
uint32_t t_rs_hash(const uint8_t *fr);
int t_rs_check(const int16_t *x, int n);
int t_select(uint32_t sid);
void t_retune(void);
uint32_t t_sizeof(void);

int t_init(uint32_t fs, int r2, uint32_t sid, uint32_t flags)
{
	dab_pipe_cfg_t c = { .fs_hz = fs, .r2 = r2, .sco_track = (int)(flags & 1), .aud_ff = (int)(flags >> 1 & 1) };
	dab_pipe_init(&P, &c);
	dp_rs_init(&RS, fs, r2);
	return dab_pipe_select(&P, sid);
}

int t_select(uint32_t sid) { return dab_pipe_select(&P, sid); }
void t_retune(void) { dab_pipe_retune(&P); }
uint32_t t_sizeof(void) { return sizeof P; }

int t_frame(const uint8_t *fr) { return dab_pipe_frame(&P, fr, DP_FRAME); }

/* → unit kind | flags: 0x100 FIC decoded, 0x200 CIF assembled, 0x400 superframe, 0x800 end of OFDM frame,
   0x1000 AU queued, 0x2000 PRS (frame acquired for the first time/again) */
uint32_t t_work(void)
{
	uint32_t fib = P.rx.fic.fib_total, cif = P.rx.msc.st.cif, sf = P.rx.msc.st.sf_total, fr = P.rx.ofdm.st.frames;
	uint32_t au = P.st.au_in, rs = P.rx.ofdm.st.ls_n > 0;
	double tm = P.rx.ofdm.st.t_meas;
	uint32_t w = (uint32_t)dab_pipe_work(&P);
	if (P.rx.fic.fib_total != fib) w |= 0x100;
	if (P.rx.msc.st.cif != cif) w |= 0x200;
	if (P.rx.msc.st.sf_total != sf) w |= 0x400;
	if (P.rx.ofdm.st.frames != fr) w |= 0x800;
	if (P.st.au_in != au) w |= 0x1000;
	if (P.rx.ofdm.st.t_meas != tm || (!rs && P.rx.ofdm.st.ls_n > 0)) w |= 0x2000;
	return w;
}

int t_read(int16_t *dst, int n) { return dab_pipe_audio_read(&P, dst, n); }
void t_status(dab_pipe_status_t *s) { dab_pipe_status(&P, s); }

uint32_t t_rs_hash(const uint8_t *fr)
{
	int m = dp_rs_run(&RS, (const int16_t *)(const void *)(fr + 16), DP_NSMP, rs_out, 0xFFFFFFFFu, 0);
	const uint8_t *b = (const uint8_t *)rs_out;
	for (int i = 0; i < 4 * m; i++)
		hash = (hash ^ b[i]) * 16777619u;
	return hash;
}

/* NEON kernel against the scalar one on n windows x (n × NT IQ samples), all 257 phases → number of mismatches */
int t_rs_check(const int16_t *x, int n)
{
	int bad = 0;
	for (int i = 0; i < n; i++)
		for (int p = 0; p <= DP_RS_PH; p++) {
			int16_t a[2], b[2];
			dp_rs_dot(x + 2 * i, RS.h[p], a);
			dp_rs_dot_c(x + 2 * i, RS.h[p], b);
			bad += a[0] != b[0] || a[1] != b[1];
		}
	return bad;
}
