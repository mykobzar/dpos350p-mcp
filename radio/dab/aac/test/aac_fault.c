/* R4-g (rework). Failures without crashes: (1) arena too small → clean code AAC_DAB_E_ARENA (jump from aac_malloc), then E_DEAD,
   after a new open it works bit-exact again; (2) own-stack canary → AAC_DAB_E_STACK.
   aac_fault AUS.bin REF.pcm   (REF — PCM of a full run, e.g. ref_fixed.pcm; ASC 2b118a00). Exit code 0 — everything as expected.
   Builds (mk.sh fault): build/fault/aac_fault_asan (ASan+UBSan, no own stack) and build/fault/aac_fault (own stack, canary). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aac_dab.h"

static const uint8_t ASC[4] = {0x2b, 0x11, 0x8a, 0x00};
static uint8_t *aus;
static long aus_len;
static int fails;
#define EXPECT(c, ...) do { if (!(c)) { fails++; printf("  WRONG: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* run over all AUs; → number of frames with PCM; *first_err — first error code (0 — none), *at — AU number; out — PCM or NULL */
static int run(int *first_err, int *at, FILE *out, int *after_err)
{
	aac_dab_info_t in;
	int ok = 0, k = 0;
	*first_err = 0;
	*after_err = 0;
	for (long p = 0; p + 2 <= aus_len; k++) {
		int n = aus[p] | aus[p + 1] << 8;
		const int16_t *pcm = aac_dab_decode(aus + p + 2, n, &in);
		p += 2 + n;
		if (pcm) {
			ok++;
			if (out) fwrite(pcm, 2, in.samples, out);
		} else if (in.error && !*first_err) {
			*first_err = in.error;
			*at = k;
		} else if (*first_err && !*after_err) {
			*after_err = in.error;
		}
	}
	return ok;
}

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "usage: %s AUS.bin REF.pcm\n", argv[0]); return 2; }
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 2; }
	fseek(f, 0, SEEK_END); aus_len = ftell(f); fseek(f, 0, SEEK_SET);
	aus = malloc((size_t)aus_len);
	if (fread(aus, 1, (size_t)aus_len, f) != (size_t)aus_len) return 2;
	fclose(f);
	aac_dab_info_t in;
	int e, at, after, r;

	/* 1. sweep of the arena ceiling: 1…124 KB in 1 KB steps — jumps from different allocation sites (Open, Init2, first SBR frame) */
	int n_open = 0, n_dec = 0, n_ok = 0;
	for (uint32_t lim = 1024; lim <= 124 * 1024; lim += 1024) {
		aac_arena_test_limit(lim);
		r = aac_dab_open(ASC, 4, &in);
		if (r) {
			EXPECT(r == AAC_DAB_E_ARENA, "ceiling %u: open returned %d", lim, r);
			EXPECT(aac_dab_status() == AAC_DAB_E_CLOSED, "ceiling %u: status %d after a failed open", lim, aac_dab_status());
			r = run(&e, &at, NULL, &after);
			EXPECT(r == 0 && e == AAC_DAB_E_CLOSED, "ceiling %u: decode without open: %d frames, code %d", lim, r, e);
			n_open++;
			continue;
		}
		r = run(&e, &at, NULL, &after);
		aac_arena_stats_t st;
		aac_arena_stats(&st);
		if (e == AAC_DAB_E_ARENA) {
			EXPECT(after == AAC_DAB_E_DEAD, "ceiling %u: after E_ARENA code %d (expected E_DEAD)", lim, after);
			EXPECT(aac_dab_status() == AAC_DAB_E_ARENA, "ceiling %u: status %d", lim, aac_dab_status());
			EXPECT(st.nfail >= 1, "ceiling %u: nfail 0", lim);
			n_dec++;
		} else {
			EXPECT(e == 0 && r == 488, "ceiling %u: code %d, frames %d", lim, e, r);
			n_ok++;
		}
	}
	printf("  arena ceiling 1…124 KB: failure in open %d, failure in decode %d (then E_DEAD), sufficient %d; no crashes\n",
	       n_open, n_dec, n_ok);
	EXPECT(n_open > 0 && n_dec > 0, "both failure kinds not covered");

	/* 2. after the failures — full ceiling, new open: result bit-exact with the reference */
	aac_arena_test_limit(0);
	r = aac_dab_open(ASC, 4, &in);
	EXPECT(r == 0, "open after failures: %d", r);
	FILE *fo = tmpfile();
	r = run(&e, &at, fo, &after);
	long n = ftell(fo);
	rewind(fo);
	char *a = malloc((size_t)n), *b = malloc((size_t)n + 1);
	FILE *fr = fopen(argv[2], "rb");
	long nr = fr ? (long)fread(b, 1, (size_t)n + 1, fr) : -1;
	EXPECT(fread(a, 1, (size_t)n, fo) == (size_t)n, "read tmp");
	int same = nr == n && !memcmp(a, b, (size_t)n);
	printf("  after failures, new open: frames %d, PCM %ld B, bit-exact with the reference: %s\n", r, n, same ? "yes" : "NO");
	EXPECT(same && r == 488, "recovery");
	fclose(fo);
	if (fr) fclose(fr);
	uint32_t used = aac_dab_stack_used();
	aac_dab_close();

	/* 3. canary (own stack only): working part of the stack = depth + 512 → canary hit; + 2048 → not hit */
	if (used) {
		printf("  own stack: depth %u B of %u\n", used, AAC_STACK_SIZE);
		aac_dab_test_stack_limit(used + 512);
		aac_dab_open(ASC, 4, &in);
		r = run(&e, &at, NULL, &after);
		printf("  working stack %u B (canary %u B at the bottom): code %d at AU %d, then %d\n", used + 512, AAC_STACK_CANARY, e, at, after);
		EXPECT(e == AAC_DAB_E_STACK && after == AAC_DAB_E_DEAD, "canary did not trigger");
		aac_dab_test_stack_limit(used + 2048);
		aac_dab_open(ASC, 4, &in);
		r = run(&e, &at, NULL, &after);
		printf("  working stack %u B: code %d, frames %d\n", used + 2048, e, r);
		EXPECT(e == 0 && r == 488, "false canary trigger");
		aac_dab_test_stack_limit(AAC_STACK_SIZE);
		aac_dab_close();
	} else {
		printf("  own stack disabled (AAC_NO_OWN_STACK) — the canary is checked in the build without ASan\n");
	}
	printf("aac_fault: %s\n", fails ? "FAIL" : "OK");
	free(a); free(b); free(aus);
	return fails ? 1 : 0;
}
