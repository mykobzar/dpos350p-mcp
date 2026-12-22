/* R4-v. RDS at bit level: model stream (gen/rds.py, with error bursts and BER 1e-2) → fm_rds → result bit-exact as RdsDecoder. */
#include "tutil.h"
#include "fm_rds.h"

static fm_rds_t d;

static void summary(char *o, int cap)
{
	char ps[64] = "None", rt[256] = "None", ct[96] = "-", rtp[512] = "", af[1024] = "", pi[16] = "-", ab[16] = "None", pty[16] = "None";
	if (d.ps_ok) fm_rds_utf8(ps, sizeof ps, d.ps, 8);
	if (d.rt_ok) { fm_rds_utf8(rt, sizeof rt, d.rt, d.rt_len); snprintf(ab, sizeof ab, "%d", d.rt_ab); }
	if (d.pi >= 0) snprintf(pi, sizeof pi, "%04X", (unsigned)d.pi);
	if (d.pty >= 0) snprintf(pty, sizeof pty, "%d", d.pty);
	if (d.ct.valid)
		snprintf(ct, sizeof ct, "%04d-%02d-%02d %02d:%02d/%04d-%02d-%02d %02d:%02d/%.1f", d.ct.y, d.ct.mo, d.ct.d, d.ct.h, d.ct.mi,
		         d.ct.ly, d.ct.lmo, d.ct.ld, d.ct.lh, d.ct.lmi, d.ct.off_halfh / 2.0);
	/* RT+: by name, sorted as sorted(dict.items()) */
	const char *names[FM_RTP_N];
	int idx[FM_RTP_N], k = 0;
	char tn[FM_RTP_N][16];
	for (int i = 0; i < d.rtp_n; i++) {
		const char *nm = fm_rds_rtp_name(d.rtp_type[i]);
		if (!nm) { snprintf(tn[i], 16, "type%d", d.rtp_type[i]); nm = tn[i]; }
		names[k] = nm; idx[k++] = i;
	}
	for (int i = 0; i < k; i++) for (int j = i + 1; j < k; j++)
		if (strcmp(names[j], names[i]) < 0) { const char *t = names[i]; names[i] = names[j]; names[j] = t; int q = idx[i]; idx[i] = idx[j]; idx[j] = q; }
	for (int i = 0; i < k; i++) {
		char tx[256];
		fm_rds_utf8(tx, sizeof tx, d.rtp_txt[idx[i]], d.rtp_len[idx[i]]);
		snprintf(rtp + strlen(rtp), sizeof rtp - strlen(rtp), "%s%s=%s", i ? ";" : "", names[i], tx);
	}
	for (int c = 1; c <= 204; c++)
		if (d.af[c >> 3] >> (c & 7) & 1)
			snprintf(af + strlen(af), sizeof af - strlen(af), "%s%.1f", af[0] ? "," : "", 87.5 + 0.1 * c);
	snprintf(o, cap, "pi=%s ps=%s|rt=%s|ab=%s|nb=%u|raw=%u|unc=%u|ng=%u|pty=%s|ct=%s|rtp=%s|af=%s", pi, ps, rt, ab, d.n_blocks,
	         d.n_raw_err, d.n_uncorr, d.n_groups, pty, ct, rtp, af);
}

int main(void)
{
	long len;
	char *txt = readall(REF "/rds_bits.txt", &len), *p = txt;
	int ncase = 0;
	while (*p) {
		char name[32];
		int mb, n;
		if (sscanf(p, "%31s %d %d", name, &mb, &n) != 3) break;
		p = strchr(p, '\n') + 1;
		fm_rds_init(&d, mb);
		uint8_t *b = malloc(n);
		for (int i = 0; i < n; i++) b[i] = (uint8_t)(p[i] - '0');
		fm_rds_bits(&d, b, n);
		free(b);
		p = strchr(p, '\n') + 1;
		char *e = strchr(p, '\n');
		*e = 0;
		char got[4096];
		summary(got, sizeof got);
		CHECK(!strcmp(got, p), "%s:\n   model %s\n   C      %s", name, p, got);
		printf("  %-7s %s\n", name, got);
		p = e + 1;
		ncase++;
	}
	CHECK(ncase == 11, "cases %d", ncase);   /* V6: + rtpchg, rtpab; R4-r-2: + rtpnoab, rtpabst, rtppend, rtpcand (RT+ tag rules one by one) */
	/* MJD (annex G) */
	char *mj = readall(REF "/mjd.txt", &len);
	int mjd, y, m, dd, k = 0;
	for (char *q = mj; sscanf(q, "%d %d %d %d", &mjd, &y, &m, &dd) == 4; q = strchr(q, '\n') + 1, k++) {
		int y2, m2, d2;
		fm_rds_date(mjd, &y2, &m2, &d2);
		CHECK(y2 == y && m2 == m && d2 == dd, "MJD %d → %d-%d-%d, expected %d-%d-%d", mjd, y2, m2, d2, y, m, dd);
	}
	CHECK(k == 6, "MJD cases %d", k);
	return t_done("t_rds");
}
