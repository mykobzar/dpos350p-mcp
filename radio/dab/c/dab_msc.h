/* R4-a. MSC subchannel (EN 300 401 §11.3, §12, §10) and DAB+ superframe (TS 102 563 §5, §6) → AU.
   Input — soft bits of symbols l ≥ 5 (frame, l) → CIF (4 per frame) → time deinterleaving over 16 CIFs → EEP depuncturing →
   Viterbi → PRBS → logical frame (24 ms) → 5 LFs = superframe → RS(120,110) → firecode → AU + CRC → on_au(). */
#ifndef DAB_MSC_H
#define DAB_MSC_H
#include "dab_cfg.h"
#include "dab_tab.h"

typedef void (*dab_au_cb)(void *ctx, const uint8_t *au, int len);

typedef struct {
	uint8_t dac_rate, sbr, chan, ps, mps, num_au, asc[8];
	int asc_len;
} dab_sf_hdr_t;

typedef struct {
	uint32_t cif, lf, sf_total, sf_ok, au_total, au_crc_ok, rs_cw, rs_corr_bytes, rs_fail_cw;
	uint32_t previt_err, previt_bits, gaps;
} dab_msc_stat_t;

typedef struct {
	int active;
	uint16_t start, size, rate;      /* CU, CU, kbit/s */
	dab_punct_t prof[2];
	int nsoft, nbits, nbytes, s;     /* 64·size soft values; 24·R bits; 3·R bytes; R/8 RS codewords */
	int sym0, sym1;                  /* CIF symbols (0..17) carrying the subchannel */
	int64_t cif_abs, cif_next;       /* CIF currently being assembled (absolute = 4·frame + c) */
	uint32_t cif_run;                /* consecutive CIFs without a gap */
	int8_t cif[16][64 * DAB_MAX_CU];
	int8_t lf_soft[64 * DAB_MAX_CU];
	int8_t mother[4 * (DAB_MAX_LF_BITS + 6)];
	uint32_t dec[DAB_MAX_LF_BITS + 6][2];
	uint8_t enc[4 * (DAB_MAX_LF_BITS + 6)];
	uint8_t lf[5][DAB_MAX_LF_BITS / 8];
	uint32_t lf_cnt;                 /* LFs in the window (up to 5) */
	int sf_sync, sf_bad;
	uint8_t sf[5 * DAB_MAX_LF_BITS / 8], tmp[5 * DAB_MAX_LF_BITS / 8];
	dab_sf_hdr_t hdr;
	int have_hdr;
	dab_au_cb on_au;
	dab_au_cb on_lf;                 /* optional: every logical frame (bytes) — tests, data */
	void *ctx;
	dab_msc_stat_t st;
} dab_msc_t;

/* tune to an EEP subchannel (from FIG 0/1); → 0 or -1 (unsupported / does not fit DAB_MAX_*) */
int dab_msc_config(dab_msc_t *m, int start, int size, int opt, int level, dab_au_cb cb, void *ctx);
void dab_msc_symbols(const dab_msc_t *m, uint8_t *sel77);              /* which symbols are needed (+FIC) */
void dab_msc_symbol(dab_msc_t *m, uint32_t frame, int l, const int8_t *soft);
void dab_msc_lf_soft(dab_msc_t *m, const int8_t *lf_soft);           /* LF after deinterleaving (for tests) */
int dab_sf_parse(const uint8_t *sf, int s, dab_sf_hdr_t *h, int *starts, int *ends);
#endif
