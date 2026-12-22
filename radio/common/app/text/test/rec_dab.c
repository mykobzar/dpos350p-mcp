/* R4-z. PC only: raw DAB text bytes from the 7B recording via dab/c (the dab/c sources are not changed, only built).
   rec_dab recording.cs16 out.txt out_null.f32
   Pass 1 (FIC): ensemble label and the labels of all services (bytes + charset), 1536 null-symbol powers (null_acc).
   Pass 2…: each DAB+ service separately -> all DLS (raw bytes + charset).
   Output format (lines): ENS cs hex / SVC sid cs hex / DLS sid cs hex. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dab_rx.h"

static dab_rx_t rx;
static FILE *fo;
static uint32_t cur_sid;
static uint8_t last[128];
static int last_n = -1, last_cs;

static void hex(const uint8_t *b, int n)
{
	for (int i = 0; i < n; i++)
		fprintf(fo, "%02x", b[i]);
	fputc('\n', fo);
}

static void on_dls(void *c, const uint8_t *raw, int n, int cs)
{
	(void)c;
	if (n == last_n && cs == last_cs && !memcmp(raw, last, n))
		return;
	memcpy(last, raw, n);
	last_n = n;
	last_cs = cs;
	fprintf(fo, "DLS %X %d ", cur_sid, cs);
	hex(raw, n);
}

static void run(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); exit(2); }
	static int16_t buf[2 * 65536];
	size_t have, off;
	while ((have = fread(buf, 4, 65536, f)) > 0)
		for (off = 0; off < have;) {
			off += dab_rx_feed(&rx, buf + 2 * off, have - off);
			dab_rx_run(&rx);
		}
	fclose(f);
}

int main(int argc, char **argv)
{
	if (argc < 4) { fprintf(stderr, "rec_dab rec.cs16 out.txt out_null.f32\n"); return 2; }
	fo = fopen(argv[2], "w");
	dab_rx_cb_t cb = {0};
	cb.pad.on_dls = on_dls;
	dab_rx_init(&rx, &cb);
	run(argv[1]);
	static dab_ens_t E;
	E = rx.ens;
	if (E.has_label) { fprintf(fo, "ENS %d ", E.label_charset); hex(E.label, 16); }
	for (int i = 0; i < E.nsvc; i++)
		if (E.svc[i].has_label) { fprintf(fo, "SVC %X %d ", E.svc[i].sid, E.svc[i].charset); hex(E.svc[i].label, 16); }
	FILE *fn = fopen(argv[3], "wb");
	fwrite(rx.ofdm.null_acc, sizeof(float), DAB_K, fn);
	fclose(fn);
	printf("frames %u, services %d\n", rx.ofdm.st.frames, E.nsvc);
	for (int i = 0; i < E.nsvc; i++) {
		dab_service_t *s = &E.svc[i];
		if (!s->has_comp || s->comp[0].tmid != 0 || s->comp[0].ty != 63)
			continue;
		dab_subch_t sc = E.subch[s->comp[0].subch];
		dab_rx_init(&rx, &cb);
		if (dab_rx_select_subch(&rx, sc.start, sc.size, sc.opt, sc.level) != 1)
			continue;
		cur_sid = s->sid;
		last_n = -1;
		run(argv[1]);
		printf("  %X: DLS CRC %u\n", s->sid, rx.pad.dls_crc_ok);
	}
	fclose(fo);
	return 0;
}
