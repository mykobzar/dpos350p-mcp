/* RADIO, R4-e: scan frequency plan by levels (rule R1-I, model common/model/fplan2/fplan2.py; computation — dsp/fplan2.c).
 * Replaces the strict freqplan.py rule and the fallback "without DVB-T images" (R4): fs is good for a channel if the interference (aliases,
 * lane-interleaving images with cal/uncal suppression per the calibration result, offset tones) raises the floor in the ±100 kHz band
 * by no more than 1 dB; if there is no such fs — the fs with the smallest rise are good (±0.1 dB). Scan channels are laid out over fs by a greedy
 * cover (clock changes — by the number of groups). The level table comes only from a measurement on CH2 snapshots at three fs (rf_ctl.c J_MEAS);
 * before the measurement and with an empty one — empty (R4-r-2). Integers only here (radio/ is built soft). */
#include "radio.h"

static u8 cov[RF_NCH][(RF_NFS + 7) / 8];

void rf_plan_cov_ch(u32 c, u32 fs_max)
{
	static s16 r[RF_NFS];
	s32 mn = 10000;
	u32 n = 0, any = 0;

	if (fs_max > RF_FS_CEIL)
		fs_max = RF_FS_CEIL;
	for (u32 j = 0; j < RF_NFS; j++) {
		u32 fs = RF_FS_MIN + j * RF_FS_STEP;
		s32 v = fs <= fs_max && RF_FS_RX_OK(fs) ? fp2_rise_db10(RF_CH_HZ(c) / 1000u, 100u, fs) : 10000;   /* V5b: only fs with receive settings */
		r[j] = (s16)(v > 10000 ? 10000 : v);
		if (v < mn)
			mn = v;
		n++;
	}
	for (u32 j = 0; j < n; j++)
		any |= r[j] <= 10;
	for (u32 j = 0; j < RF_NFS; j++) {
		/* good: rise ≤ 1 dB or no more than the best + 2 dB. V2: with "≤ 1 dB, otherwise the best ±0.1 dB" an empty band (rise 0.3…4 dB at
		 * different fs — differences below the measurement accuracy) gave almost every channel its own fs: 40 clock changes per scan */
		int ok = r[j] < 10000 && r[j] <= (mn + 20 > 10 ? mn + 20 : 10);
		if (ok)
			cov[c][j >> 3] |= (u8)(1u << (j & 7));
		else
			cov[c][j >> 3] &= (u8)~(1u << (j & 7));
	}
}

/* fs_of[ch] — the channel fs (0 — no good fs). Greedy cover: the fs good for the largest number of not yet covered channels
 * (on a tie — the larger one). → number of groups. */
#define RF_PLAN_GMAX 6
u32 rf_plan_groups(u32 fs_max, u32 fs_of[RF_NCH])
{
	u32 ngr = 0, left = 0, nfs, gfs[RF_PLAN_GMAX];

	if (fs_max > RF_FS_CEIL)
		fs_max = RF_FS_CEIL;
	nfs = fs_max >= RF_FS_MIN ? (fs_max - RF_FS_MIN) / RF_FS_STEP + 1 : 0;
	for (u32 c = 0; c < RF_NCH; c++) {
		u32 any = 0;
		for (u32 j = 0; j < nfs && !any; j++)
			any = cov[c][j >> 3] >> (j & 7) & 1u;
		fs_of[c] = any;
		left += any;
	}
	while (left && ngr < RF_PLAN_GMAX) {
		u32 best = 0, bn = 0;
		for (u32 j = 0; j < nfs; j++) {
			u32 n = 0;
			for (u32 c = 0; c < RF_NCH; c++)
				n += fs_of[c] == 1u && (cov[c][j >> 3] >> (j & 7) & 1u);
			if (n >= bn && n) {
				bn = n;
				best = j;
			}
		}
		if (!bn)
			break;
		for (u32 c = 0; c < RF_NCH; c++)
			if (fs_of[c] == 1u && (cov[c][best >> 3] >> (best & 7) & 1u)) {
				fs_of[c] = RF_FS_MIN + best * RF_FS_STEP;
				left--;
			}
		gfs[ngr] = RF_FS_MIN + best * RF_FS_STEP;
		ngr++;
	}
	/* V2: groups (clock changes per scan) — no more than RF_PLAN_GMAX; the other channels go to that of the chosen fs where the floor rise is smaller */
	for (u32 c = 0; c < RF_NCH && left; c++) {
		s32 bv = 0x7FFFFFFF;
		if (fs_of[c] != 1u)
			continue;
		for (u32 g = 0; g < ngr; g++) {
			s32 v = fp2_rise_db10(RF_CH_HZ(c) / 1000u, 100u, gfs[g]);
			if (v < bv) {
				bv = v;
				fs_of[c] = gfs[g];
			}
		}
		left--;
	}
	return ngr;
}
