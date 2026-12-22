/* R4-g. PC: reference and comparison.
   aac_ref dec  LIB.so AUS.bin OUT.pcm [ASC-hex]  — decode with the model's faad2 (dlopen, dab/model/build/faad2) → PCM s16
   aac_ref cmp  REF.pcm TEST.pcm                  — SNR (dB), max |Δ|, share of equal samples; exit code 0 — lengths are equal */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../model/build/faad2/include/neaacdec.h"

static int16_t *readpcm(const char *fn, long *n)
{
	FILE *f = fopen(fn, "rb");
	if (!f) { perror(fn); exit(2); }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	int16_t *p = malloc((size_t)sz + 2);
	*n = (long)fread(p, 2, (size_t)sz / 2, f);
	fclose(f);
	return p;
}

int main(int argc, char **argv)
{
	if (argc >= 4 && !strcmp(argv[1], "cmp")) {
		long na, nb;
		int16_t *a = readpcm(argv[2], &na), *b = readpcm(argv[3], &nb);
		long n = na < nb ? na : nb, eq = 0;
		double se = 0, sd = 0;
		int mx = 0;
		for (long i = 0; i < n; i++) {
			int d = b[i] - a[i];
			se += (double)a[i] * a[i];
			sd += (double)d * d;
			eq += d == 0;
			if (abs(d) > mx) mx = abs(d);
		}
		if (!n || na != nb) { printf("lengths differ (%ld / %ld) — no comparison\n", na, nb); return 1; }
		if (!sd) printf("samples %ld: bit-exact\n", n);
		else printf("samples %ld; equal %.4f %%; max |Δ| %d; SNR %.1f dB\n", n, 100.0 * eq / n, mx, 10 * log10(se / sd));
		return 0;
	}
	if (argc < 5 || strcmp(argv[1], "dec")) { fprintf(stderr, "usage: see source\n"); return 2; }
	const char *hex = argc > 5 ? argv[5] : "2b118a00";
	unsigned char asc[8];
	int asc_len = 0;
	for (; hex[2 * asc_len] && asc_len < 8; asc_len++) {
		unsigned v;
		sscanf(hex + 2 * asc_len, "%2x", &v);
		asc[asc_len] = (unsigned char)v;
	}
	void *h = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
	if (!h) { printf("missing %s\n", argv[2]); return 2; }
	NeAACDecHandle (*Open)(void) = (NeAACDecHandle (*)(void))dlsym(h, "NeAACDecOpen");
	char (*Init2)(NeAACDecHandle, unsigned char *, unsigned long, unsigned long *, unsigned char *) =
		(char (*)(NeAACDecHandle, unsigned char *, unsigned long, unsigned long *, unsigned char *))dlsym(h, "NeAACDecInit2");
	void *(*Dec)(NeAACDecHandle, NeAACDecFrameInfo *, unsigned char *, unsigned long) =
		(void *(*)(NeAACDecHandle, NeAACDecFrameInfo *, unsigned char *, unsigned long))dlsym(h, "NeAACDecDecode");
	NeAACDecHandle d = Open();
	unsigned long sr;
	unsigned char ch;
	if (Init2(d, asc, (unsigned long)asc_len, &sr, &ch) < 0) { printf("init failed\n"); return 1; }
	FILE *fa = fopen(argv[3], "rb"), *fo = fopen(argv[4], "wb");
	if (!fa || !fo) { perror("open"); return 2; }
	unsigned char au[4096], l2[2];
	int ok = 0, tot = 0;
	while (fread(l2, 1, 2, fa) == 2) {
		int n = l2[0] | l2[1] << 8;
		if (fread(au, 1, (size_t)n, fa) != (size_t)n) break;
		NeAACDecFrameInfo fi;
		int16_t *pcm = Dec(d, &fi, au, (unsigned long)n);
		tot++;
		if (!fi.error && pcm && fi.samples) {
			ok++;
			fwrite(pcm, 2, fi.samples, fo);
		}
	}
	fclose(fo);
	fclose(fa);
	printf("%s: AU %d/%d with PCM\n", argv[2], ok, tot);
	return 0;
}
