/* R4-g. Substitute for dab_viterbi in dab_fic.c/dab_msc.c (build vitneon.mk: -Ddab_viterbi=vit_both only for them):
   every chain call is computed both by the scalar and by the NEON version, decisions dec[] and bits are compared; summary at exit.
   VIT_DUMP=file — append the first VIT_DUMP_N (default 40; -1 — all) calls of each kind for the ARM check:
   int32 nsteps, int8 mother[4·nsteps], uint32 crc32(dec, 8·nsteps), uint8 out[(nsteps−6+7)/8] (expected — PC scalar). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../dab_vit.h"
#include "../dab_vit_neon.h"

static long n_calls, n_steps, n_bad;
static FILE *fd;
static int nd_fic, nd_msc, nd_max = 40;

static uint32_t crc32(const uint8_t *p, size_t n)
{
	uint32_t c = 0xFFFFFFFFu;
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = c >> 1 ^ (0xEDB88320u & -(c & 1));
	}
	return ~c;
}

static void report(void)
{
	printf("  vit_both: Viterbi calls %ld (steps %ld), NEON ≠ scalar: %ld\n", n_calls, n_steps, n_bad);
	if (fd) fclose(fd);
	if (n_bad) _exit(1);
}

void vit_both(const int8_t *mother, int nsteps, uint32_t (*dec)[2], uint8_t *out)
{
	static uint32_t (*d2)[2];
	static uint8_t *o2;
	static int cap;
	if (!n_calls) {
		atexit(report);
		const char *p = getenv("VIT_DUMP");
		if (p) fd = fopen(p, "wb");
		if (getenv("VIT_DUMP_N")) nd_max = atoi(getenv("VIT_DUMP_N"));
	}
	if (nsteps > cap) {
		cap = nsteps;
		d2 = realloc(d2, sizeof(*d2) * (size_t)cap);
		o2 = realloc(o2, (size_t)cap / 8 + 1);
	}
	dab_viterbi(mother, nsteps, dec, out);
	dab_viterbi_neon(mother, nsteps, d2, o2);
	n_calls++;
	n_steps += nsteps;
	if (memcmp(dec, d2, sizeof(*d2) * (size_t)nsteps) || memcmp(out, o2, (size_t)(nsteps - 6 + 7) / 8))
		n_bad++;
	int *nd = nsteps == 774 ? &nd_fic : &nd_msc;
	if (fd && (nd_max < 0 || *nd < nd_max)) {
		int32_t n = nsteps;
		uint32_t c = crc32((const uint8_t *)dec, 8 * (size_t)nsteps);
		fwrite(&n, 4, 1, fd);
		fwrite(mother, 1, 4 * (size_t)nsteps, fd);
		fwrite(&c, 4, 1, fd);
		fwrite(out, 1, (size_t)(nsteps - 6 + 7) / 8, fd);
		(*nd)++;
	}
}
