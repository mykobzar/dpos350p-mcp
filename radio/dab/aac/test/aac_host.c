/* R4-g. PC: decoding of AUs from dab/c (dab_c_aus.bin: u16 LE length + bytes) by the faad2 port (same configuration and same
   stubs as on A7) → PCM s16 (interleaved channels, only frames with samples — as dab_host) + arena report.
   aac_host AUS.bin OUT.pcm [ASC-hex]   (default ASC 2b118a00 — hr4, SBR stereo 48 kHz, frame 960) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aac_dab.h"

extern unsigned aac_port_nwarn;

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "usage: %s AUS.bin OUT.pcm [ASC-hex]\n", argv[0]); return 2; }
	const char *hex = argc > 3 ? argv[3] : "2b118a00";
	uint8_t asc[8];
	int asc_len = 0;
	for (; hex[2 * asc_len] && asc_len < 8; asc_len++) {
		unsigned v;
		sscanf(hex + 2 * asc_len, "%2x", &v);
		asc[asc_len] = (uint8_t)v;
	}
	FILE *fa = fopen(argv[1], "rb"), *fo = fopen(argv[2], "wb");
	if (!fa || !fo) { perror("open"); return 2; }
	aac_dab_info_t in;
	aac_arena_stats_t s0, s1, s2;
	if (aac_dab_open(asc, asc_len, &in)) { printf("open: error\n"); return 1; }
	aac_arena_stats(&s0);
	printf("open: %u Hz, %u ch.; arena after Init2: in use %u B (%u blocks), top %u\n",
	       in.rate, in.channels, s0.inuse, s0.nlive, s0.hwm);
	uint8_t au[4096], l2[2];
	int ok = 0, tot = 0, nps = 0, nsbr = 0;
	long samples = 0;
	while (fread(l2, 1, 2, fa) == 2) {
		int n = l2[0] | l2[1] << 8;
		if (fread(au, 1, (size_t)n, fa) != (size_t)n) break;
		const int16_t *pcm = aac_dab_decode(au, n, &in);
		tot++;
		nps += in.ps;
		nsbr += in.sbr;
		if (pcm) {
			ok++;
			fwrite(pcm, 2, in.samples, fo);
			samples += in.samples;
		}
	}
	aac_arena_stats(&s1);
	aac_dab_close();
	aac_arena_stats(&s2);
	fclose(fo);
	fclose(fa);
	printf("AU %d/%d with PCM, %u Hz, %u ch., %.2f s; SBR %d, PS %d frames; faad2 warnings %u\n", ok, tot, in.rate,
	       in.channels, in.channels && in.rate ? (double)samples / in.channels / in.rate : 0.0, nsbr, nps, aac_port_nwarn);
	printf("arena %u B: top (HWM) %u B, peak in use %u B, in use while running %u B (%u blocks), allocations %u, failures %u; "
	       "after close in use %u\n", s1.size, s1.hwm, s1.peak_inuse, s1.inuse, s1.nlive, s1.nalloc, s1.nfail, s2.inuse);
	return ok ? 0 : 1;
}
