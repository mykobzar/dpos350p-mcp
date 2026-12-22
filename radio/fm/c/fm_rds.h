/* R4-v. RDS: bit stream (after differential decoding) → blocks → groups → station fields. One-to-one port of the model
   rds.RdsDecoder (EN 50067 / IEC 62106 🟡 from memory, RT+ — RDS Forum R06/040_1): syndrome = r mod g, sync on two
   hits at a distance that is a multiple of 26, burst correction ≤ max_burst bits (table of 1024 syndromes), loss of sync
   > 70 % bad of 50, PI (2 matches), PS (each position — 2 repeats), PTY/TP/TA/MS, RT A/B, 2B, CT (MJD, annex G),
   AF method A, ODA 3A, RT+ (any group by AID 0x4BD7). Strings — RDS codes (table E.1); fm_rds_utf8() — to UTF-8. */
#ifndef FM_RDS_H
#define FM_RDS_H
#include "fm_cfg.h"

#define FM_RTP_N 8                  /* number of distinct RT+ types stored */

typedef struct {
	int valid;
	int y, mo, d, h, mi;            /* UTC */
	int ly, lmo, ld, lh, lmi;       /* local = UTC + offset */
	int off_halfh;                  /* offset, half-hours (signed) */
} fm_rds_ct_t;

typedef struct {
	/* data-link layer */
	uint32_t tab[1024];             /* error syndrome → error vector (0 — none) */
	uint32_t reg, nbits;
	int synced, pos, cnt;
	uint32_t hit_n[16];
	uint8_t hit_p[16];
	int nhits;
	uint8_t hist[50];
	int hist_n, hist_i, hist_bad;
	uint16_t blk[4];
	uint8_t blk_ok[4];
	uint32_t n_blocks, n_raw_err, n_uncorr, n_groups;
	/* fields (-1 / 0 — none) */
	int32_t pi, pi_cand;
	int pty, tp, ta, ms;
	uint8_t ps_c[8], ps_n[8];
	uint8_t ps[9];                  /* E.1 codes, ps_ok = 1 — present */
	int ps_ok;
	int16_t rt_c[64];               /* -1 — none */
	int16_t rt_cand[64];            /* character that arrived instead of a known one: accepted if it arrived twice in a row (-1 — none) */
	uint32_t rt_seen[64], rt_tick, rt_chg;   /* group-2 number of the last reception of the character; of the last accepted replacement */
	int rt_ab_cur;                  /* -1 — none */
	uint8_t rt[65];
	int rt_len, rt_ok, rt_ab;
	uint32_t rt_ver;                /* +1 on every new RT assembly */
	fm_rds_ct_t ct;
	uint8_t af[26];                 /* bit field of codes 1..204 */
	uint16_t oda_aid[16];           /* group type → AID (0 — none) */
	int rtp_have;
	int rt_pend;                    /* V6: the text is changing (A/B change or character replacement) and not yet received completely — do not apply RT+ tags */
	uint8_t rtp_raw[2][3];          /* (type, start, length) */
	uint8_t rtp_type[FM_RTP_N];
	uint8_t rtp_len[FM_RTP_N];
	uint8_t rtp_txt[FM_RTP_N][65];
	int rtp_n;
	uint16_t groups_seen[16][2];
} fm_rds_t;

void fm_rds_init(fm_rds_t *d, int max_burst);       /* max_burst 0..5 (model: 2) */
void fm_rds_bits(fm_rds_t *d, const uint8_t *bits, int n);
static inline void fm_rds_bit(fm_rds_t *d, int b) { uint8_t v = (uint8_t)b; fm_rds_bits(d, &v, 1); }
uint16_t fm_rds_syndrome(uint32_t r26);
int fm_rds_utf8(char *out, int cap, const uint8_t *codes, int n);   /* → length (without the 0) */
const char *fm_rds_rtp_name(int type);              /* 1 ITEM.TITLE, 2 ITEM.ALBUM, 4 ITEM.ARTIST, 31 PROGRAMME.HOMEPAGE, otherwise NULL */
const uint8_t *fm_rds_rtp(const fm_rds_t *d, int type, int *len);   /* RT+ text of tag type, or NULL */
void fm_rds_date(int mjd, int *y, int *m, int *d);   /* annex G */
#endif
