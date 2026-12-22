/* R4-a, block 5. PAD: model AUs (aus.bin, 489) → own parser → DLS, DL+ and slide against the model. */
#include "tutil.h"
#include "../dab_pad.h"
#include "../dab_tab.h"

static dab_pad_t pad;
static char dls[8][400];
static int ndls, nslide, slide_len, ndlp;
static uint8_t slide[DAB_MOT_BODY_MAX], dlp[4][3];
static char slide_name[64];

static void on_dls(void *c, const uint8_t *raw, int n, int cs) { (void)c; if (ndls < 8) dab_text_utf8(raw, n, cs, dls[ndls++], 400); }
static void on_dlp(void *c, const uint8_t (*t)[3], int n) { (void)c; memcpy(dlp, t, 3 * n); ndlp = n; }
static void on_slide(void *c, const char *name, int ct, int cs, const uint8_t *d, int n)
{
	(void)c;
	if (!nslide++) { memcpy(slide, d, n); slide_len = n; snprintf(slide_name, 64, "%s", name); }
	printf("  slide: \"%s\", type %d/%d, %d bytes\n", name, ct, cs, n);
}

int main(void)
{
	long n, ns;
	dab_tab_init();
	dab_pad_cb_t cb = {0, on_dls, on_dlp, on_slide};
	dab_pad_init(&pad, &cb);
	uint8_t *a = readall(REF "/aus.bin", &n), *ref_slide = readall(REF "/slide.bin", &ns);
	int nau = 0;
	for (long p = 0; p + 2 <= n; nau++) {
		int l = a[p] | a[p + 1] << 8;
		dab_pad_au(&pad, a + p + 2, l);
		p += 2 + l;
	}
	printf("  AU %d; DLS CRC %u/%u, MOT DG %u/%u (model: DLS 60, MOT 35)\n", nau, pad.dls_crc_ok,
	       pad.dls_crc_ok + pad.dls_crc_bad, pad.mot_dg_ok, pad.mot_dg_ok + pad.mot_dg_bad);
	for (int i = 0; i < ndls; i++) printf("  DLS: «%s»\n", dls[i]);
	static const char *names[64] = {[1] = "ITEM.TITLE", [4] = "ITEM.ARTIST"};
	for (int i = 0; i < ndlp; i++)
		printf("  DL+: %s = «%.*s»\n", names[dlp[i][0]] ? names[dlp[i][0]] : "?", dlp[i][2] + 1, dls[ndls - 1] + dlp[i][1]);
	CHECK(ndls == 1 && !strcmp(dls[0], "El condor pasa von Simon and Garfunkel"), "DLS");
	CHECK(pad.dls_crc_ok == 60 && pad.mot_dg_ok == 35 && !pad.dls_crc_bad && !pad.mot_dg_bad, "PAD counters");
	CHECK(ndlp == 2 && dlp[0][0] == 1 && dlp[1][0] == 4, "DL+");
	CHECK(nslide >= 1 && slide_len == ns && !memcmp(slide, ref_slide, ns) && !strcmp(slide_name, "18.JPG"),
	      "slide does not match the model");
	return t_done("t_pad");
}
