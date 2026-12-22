/* R4-e, PC only. Pluto recording (cs16, 2.048 MS/s) → stream of RADIO design frames (R1 §4.1, kind 4), as the DDC would deliver it
   at ADC clock fs and R2: Fo = fs·(1 + ppm·1e-6)/(16·R2) in transmitter time (ppm — drift of the device ADC clock),
   plus a frequency shift −f_c·ppm·1e-6 (the same drift in the NCO). Resampling — sinc × Kaiser 64 taps, 8192 phases (nearest;
   time error ≤ 1/16384 sample → ≈ −77 dB), double. The CIC2 stage (−1.7 dB droop at the band edge at R2 12) is NOT modelled.
   mkradio IN.cs16 OUT.rad FS R2 [--ppm X] [--rms R] [--sec S] [--fc HZ] [--drop K] [--dup K] [--epoch-at N]
     --drop K: every K-th block is lost (number skipped, the next one has bit 6 "gap"); --dup K: every K-th frame is repeated;
     --epoch-at N: from frame N — a new epoch (as START), numbers from 0. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NT 64
#define PH 8192
#define NS 1532

static float tab[PH + 1][NT];

static double i0(double x)
{
	double s = 1, t = 1;
	for (int k = 1; k < 60; k++) { t *= x * x / 4 / ((double)k * k); s += t; }
	return s;
}

int main(int argc, char **argv)
{
	if (argc < 5) { fprintf(stderr, "mkradio IN.cs16 OUT.rad FS R2 [--ppm X] [--rms R] [--sec S] [--fc HZ] [--drop K] [--dup K] [--epoch-at N]\n"); return 2; }
	const char *in = argv[1], *out = argv[2];
	double fs = atof(argv[3]), ppm = 0, rms_t = 1000, sec = 1e9, fc = 190.64e6;
	int r2 = atoi(argv[4]), drop = 0, dup = 0;
	long epoch_at = -1;
	for (int i = 5; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "--ppm")) ppm = atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--rms")) rms_t = atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--sec")) sec = atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--fc")) fc = atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--drop")) drop = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "--dup")) dup = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "--epoch-at")) epoch_at = atol(argv[i + 1]);
	}
	FILE *f = fopen(in, "rb");
	if (!f) { perror(in); return 1; }
	fseek(f, 0, SEEK_END);
	long nb = ftell(f), n = nb / 4;
	fseek(f, 0, SEEK_SET);
	if (n > (long)(sec * 2048000)) n = (long)(sec * 2048000);
	int16_t *x = malloc((size_t)n * 4);
	if (fread(x, 4, (size_t)n, f) != (size_t)n) { fprintf(stderr, "read\n"); return 1; }
	fclose(f);
	double ms = 0;
	long nm = n < 2048000 ? n : 2048000;
	for (long i = 0; i < nm; i++) ms += (double)x[2 * i] * x[2 * i] + (double)x[2 * i + 1] * x[2 * i + 1];
	double gain = rms_t / sqrt(ms / nm / 2);           /* rms over I (and Q) */
	double fci = 0.47, beta = 8.0;
	for (int p = 0; p <= PH; p++) {
		double mu = (double)p / PH;
		for (int k = 0; k < NT; k++) {
			double t = k - (NT / 2 - 1) - mu, u = t / (NT / 2);
			double w = fabs(u) < 1 ? i0(beta * sqrt(1 - u * u)) / i0(beta) : 0;
			tab[p][k] = (float)((fabs(t) < 1e-12 ? 2 * fci : sin(2 * M_PI * fci * t) / (M_PI * t)) * w * gain);
		}
	}
	double fo = fs * (1 + ppm * 1e-6) / (16.0 * r2), ratio = 2048000.0 / fo;   /* inputs per output */
	double dphi = -2 * M_PI * fc * ppm * 1e-6 / fo;
	FILE *fo_ = fopen(out, "wb");
	if (!fo_) { perror(out); return 1; }
	uint8_t fr[6144];
	long m = 0, nfr = 0, nsat = 0, written = 0;
	uint16_t no = 0;
	uint8_t epoch = 1;
	int gap = 0;
	uint64_t ts0 = 123456789;
	for (;;) {
		int sat = 0;
		int16_t *d = (int16_t *)(fr + 16);
		int ok = 1;
		for (int j = 0; j < NS; j++, m++) {
			double pos = m * ratio;
			long i0_ = (long)floor(pos);
			double mu = pos - i0_;
			int p = (int)(mu * PH + 0.5);
			long s = i0_ - (NT / 2 - 1);
			if (s + NT > n) { ok = 0; break; }
			double re = 0, im = 0;
			const float *h = tab[p];
			for (int k = 0; k < NT; k++) {
				long q = s + k;
				if (q < 0) continue;
				re += h[k] * x[2 * q];
				im += h[k] * x[2 * q + 1];
			}
			double ph = dphi * m, c = cos(ph), sn = sin(ph);
			double yr = re * c - im * sn, yi = re * sn + im * c;
			long a = lround(yr), b = lround(yi);
			if (a > 32767 || a < -32768 || b > 32767 || b < -32768) sat = 1, nsat++;
			d[2 * j] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
			d[2 * j + 1] = (int16_t)(b > 32767 ? 32767 : b < -32768 ? -32768 : b);
		}
		if (!ok) break;
		if (epoch_at >= 0 && nfr == epoch_at) { epoch++; no = 0; gap = 0; }
		int lose = drop && nfr > 0 && nfr % drop == 0;
		if (!lose) {
			uint64_t ts = ts0 + (uint64_t)no * NS * (uint64_t)r2;
			uint8_t *hd = fr;
			hd[0] = 0x46; hd[1] = 0x23; hd[2] = 0x14; hd[3] = (uint8_t)((gap ? 0x40 : 0) | (sat ? 0x80 : 0));
			hd[4] = (uint8_t)no; hd[5] = (uint8_t)(no >> 8);
			for (int i = 0; i < 5; i++) hd[6 + i] = (uint8_t)(ts >> (8 * i));
			hd[11] = (uint8_t)r2; hd[12] = 12; hd[13] = epoch; hd[14] = 0;
			uint8_t xx = 0;
			for (int i = 0; i < 15; i++) xx ^= hd[i];
			hd[15] = xx;
			fwrite(fr, 1, sizeof fr, fo_);
			written++;
			if (dup && nfr % dup == dup - 1) { fwrite(fr, 1, sizeof fr, fo_); written++; }
			gap = 0;
		} else
			gap = 1;
		no++;
		nfr++;
	}
	fclose(fo_);
	printf("mkradio: fs %.3f MS/s, R2 %d → Fo %.6f MS/s (ppm %+.1f, shift %+.1f Hz), %ld blocks (%ld frames in file, %.2f s), "
	       "gain %.3f, saturated samples %ld\n", fs / 1e6, r2, fo / 1e6, ppm, -fc * ppm * 1e-6, nfr, written,
	       (double)m / fo, gain, nsat);
	return 0;
}
