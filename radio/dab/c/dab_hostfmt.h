/* R4-a. PC only: prints the ensemble in the format of the reference ens.txt (test/dump_ref.py). */
#ifndef DAB_HOSTFMT_H
#define DAB_HOSTFMT_H
#include <stdio.h>
#include "dab_fic.h"
#include "dab_tab.h"

static void ens_label(const uint8_t *raw, int cs, char *out)
{
	int n = dab_text_utf8(raw, 16, cs, out, 64);
	while (n > 0 && out[n - 1] == ' ')
		out[--n] = 0;
}

static void ens_print(FILE *f, const dab_ens_t *e)
{
	char lab[64];
	ens_label(e->label, e->label_charset, lab);
	fprintf(f, "%04X %02X %+.1f %04d-%02d-%02d %02d:%02d:%02d.%03d %s\n", e->eid, e->ecc, e->lto_half * 0.5, e->year,
	        e->month, e->day, e->hour, e->minute, e->second, e->ms, lab);
	uint32_t last = 0;
	for (int k = 0; k < e->nsvc; k++) {         /* in ascending SId order */
		const dab_service_t *s = 0;
		for (int i = 0; i < e->nsvc; i++)
			if (e->svc[i].has_comp && e->svc[i].sid > last && (!s || e->svc[i].sid < s->sid))
				s = &e->svc[i];
		if (!s)
			break;
		last = s->sid;
		const dab_comp_t *c = &s->comp[0];
		const dab_subch_t *sc = c->tmid != 3 ? &e->subch[c->subch] : 0;
		lab[0] = 0;
		if (s->has_label)
			ens_label(s->label, s->charset, lab);
		fprintf(f, "%X %d %d %d %d %d %d %d %s\n", s->sid, c->tmid, c->ty, sc ? c->subch : -1,
		        sc && sc->used ? sc->start : -1, sc && sc->eep ? sc->size : -1, sc && sc->eep ? sc->rate : -1,
		        s->pty != 0xFF ? s->pty : -1, lab);
	}
}
#endif
