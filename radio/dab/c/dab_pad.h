/* R4-a. DAB+ PAD (EN 300 401 §7.4, TS 102 563 §5.4.3): X-PAD from the DSE at the start of the AU → DLS (+ DL Plus, TS 102 980) and
   MOT SlideShow (EN 301 234): assembly of data groups, header and body segments → ready JPEG/PNG in a buffer. */
#ifndef DAB_PAD_H
#define DAB_PAD_H
#include "dab_cfg.h"

typedef struct {
	void *ctx;
	void (*on_dls)(void *ctx, const uint8_t *raw, int len, int charset);           /* new text (raw bytes) */
	void (*on_dlplus)(void *ctx, const uint8_t (*tags)[3], int n);                /* type, start, length-1 */
	void (*on_slide)(void *ctx, const char *name, int ctype, int csub, const uint8_t *data, int len);
} dab_pad_cb_t;

typedef struct {
	int used, has_tid, hdr_done, blast;   /* blast: number of the last body segment, -1 — unknown */
	uint16_t tid;
	uint32_t bodysize, age;
	int ctype, csub, segsize, nseg;
	char name[64];
	uint8_t hdr[1024];
	int hdr_len;
	uint8_t segmap[DAB_MOT_BODY_MAX / 64 / 8 + 1];   /* segments ≥ 64 bytes */
	uint8_t body[DAB_MOT_BODY_MAX];
} dab_mot_obj_t;

typedef struct {
	dab_pad_cb_t cb;
	int last_app, dgli;
	uint8_t dg_dls[64];
	int dls_len, dls_on;
	uint8_t dg_mot[DAB_MOT_DG_MAX];
	int mot_len, mot_on;
	uint8_t dls_seg[8][16];
	uint8_t dls_seglen[8], dls_have, dls_charset;
	uint8_t dls_text[128], dls_last[128];
	int dls_text_len, dls_last_len;
	uint8_t dlp_tags[4][3];
	int dlp_n;
	dab_mot_obj_t mot[DAB_MOT_SLOTS];
	uint32_t mot_clock;
	uint16_t done_tid[4];
	uint32_t done_len[4];
	int done_n;
	uint32_t dls_crc_ok, dls_crc_bad, mot_dg_ok, mot_dg_bad, slides;
} dab_pad_t;

void dab_pad_init(dab_pad_t *p, const dab_pad_cb_t *cb);
void dab_pad_au(dab_pad_t *p, const uint8_t *au, int len);    /* DAB+ AU (without CRC) → PAD from DSE */
void dab_pad_feed(dab_pad_t *p, const uint8_t *pad, int len); /* X-PAD (in transmission order) + 2 bytes of F-PAD */
#endif
