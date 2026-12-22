/* R4-a. FIC (EN 300 401 §11.2, §10, §5.2) and FIG 0/0, 0/1, 0/2, 0/9, 0/10, 0/17, 1/0, 1/1 → ensemble. */
#ifndef DAB_FIC_H
#define DAB_FIC_H
#include "dab_cfg.h"

typedef struct {
	uint8_t used, eep;          /* eep: 1 — long form (EEP), 0 — short form (UEP, index only) */
	uint8_t opt, level, uep_idx;
	uint16_t start, size, rate; /* CU, CU, kbit/s */
} dab_subch_t;

typedef struct { uint8_t tmid, ty, subch, ps; } dab_comp_t;

typedef struct {
	uint32_t sid;
	uint8_t has_comp, ncomp, has_label, charset, pty;   /* pty 0xFF — no FIG 0/17 */
	dab_comp_t comp[4];
	uint8_t label[16];
} dab_service_t;

typedef struct {
	uint16_t eid, cif_count;
	uint8_t has_eid, has_label, label_charset, has_ecc, ecc, has_time;
	int8_t lto_half;            /* local time offset, half-hours */
	uint8_t label[16];
	uint16_t year; uint8_t month, day, hour, minute, second; uint16_t ms;
	uint32_t figs0, figs1;      /* which FIG 0/x and 1/x extensions have been seen (bits) */
	dab_subch_t subch[64];
	dab_service_t svc[DAB_MAX_SERVICES];
	int nsvc;
} dab_ens_t;

typedef struct {
	int8_t mother[4 * 774];
	uint32_t dec[774][2];
	uint8_t bits[96], enc[4 * 774];
	uint32_t fib_ok, fib_total, previt_err, previt_bits;
} dab_fic_t;

/* soft: 9216 soft bits of symbols 2,3,4 of one frame; fibs_out (may be NULL): 12 × 32 bytes; ok_out: 12 CRC flags */
int dab_fic_decode(dab_fic_t *f, const int8_t *soft, dab_ens_t *e, uint8_t *fibs_out, uint8_t *ok_out);
void dab_fib_parse(dab_ens_t *e, const uint8_t *fib);
dab_service_t *dab_ens_find(dab_ens_t *e, uint32_t sid);
extern const char *const dab_pty_names[32];
#endif
