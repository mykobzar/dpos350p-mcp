/* RADIO, R4-e: check of dsp/fplan2.c on the PC against the fplan2.py reference (results.json). PC only.
 * Input (stdin): lines "L scenario mode n" and n lines "f hw lvl" (full-precision table from fplan2.table_*), then channels
 * "C kind f label". Output: "R scenario mode label fs_best ni_best des_best good3" — compared by host/t_fplan2.py. */
#include <stdio.h>
#include "radio.h"
double fp2_ni(double fc, double hw, double fs);
double fp2_n0(double hw, double fs);
void fp2_load(int n, const double *f, const double *hw, const double *lvl);
static double F[64], H[64], L[64];
int main(void)
{
	char tag[8], sc[8], md[8], lab[16], kind[8];
	int n = 0;
	double f;
	while (scanf("%7s", tag) == 1) {
		if (!__builtin_strcmp(tag, "L")) {
			scanf("%7s %7s %d", sc, md, &n);
			for (int i = 0; i < n; i++) scanf("%lf %lf %lf", &F[i], &H[i], &L[i]);
			fp2_load(n, F, H, L);
			fp2_mode(!__builtin_strcmp(md, "cal") ? FP2_CAL : !__builtin_strcmp(md, "cal95") ? FP2_CAL95 : FP2_UNCAL);
		} else if (!__builtin_strcmp(tag, "C")) {
			scanf("%7s %lf %15s", kind, &f, lab);
			double hw = !__builtin_strcmp(kind, "fm") ? 0.1 : 0.768, mn = 1e9, ni[301];
			int good3 = 0, ib = 0;
			for (int i = 0; i < 301; i++) {
				double fs = 800.0 + 0.5 * i;
				ni[i] = fp2_ni(f, hw, fs);
				if (ni[i] < mn) mn = ni[i];
				if (ni[i] - fp2_n0(hw, fs) <= 3) good3++;
			}
			for (int i = 0; i < 301; i++) if (ni[i] <= mn + 0.1) ib = i;
			printf("R %s %s %s %.1f %.6f %.6f %d\n", sc, md, lab, 800.0 + 0.5 * ib, ni[ib], ni[ib] - fp2_n0(hw, 800.0 + 0.5 * ib), good3);
			for (int i = 0; i < 301; i++) printf("N %s %s %s %.1f %.6f\n", sc, md, lab, 800.0 + 0.5 * i, ni[i]);
		}
	}
	return 0;
}
