/* PC build of the loader's screens (src/ldr_ui.c): the same drawing code, the frame buffer in RAM.
 *   fnui_host run     reads commands from stdin, one per line, fields separated by tabs ("-" = no string)
 *   fnui_host clip    send() with rectangles over every edge; fails on a write outside the frame buffer
 * Built and driven by host/fnui_shot.py.  Every string field and icon slot keeps its address, so a change of the content
 * alone is what a redraw has to see. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FNUI_HOST
#define FB_W      1022
#define FB_H      600
#define FB_STRIDE 0x7fc
#define GUARD     (64 * FB_STRIDE)
#define FB_BYTES  (FB_H * FB_STRIDE)
#define FILL      0x5aa5u
static uint16_t mem[(GUARD + FB_BYTES + GUARD) / 2];
#define FNUI_FB ((uintptr_t)mem + GUARD)
#include "../src/ldr_ui.c"

#define SLOTS 32
static uint8_t slot[SLOTS][LDR_UI_ICON_BYTES];
static char pool[128][600];
static char about[8192];
static ldr_ui_state st;

static void fill_mem(void)
{
	size_t i;

	for (i = 0; i < sizeof mem / 2; i++)
		mem[i] = FILL;
}

/* Nothing but the visible part of the frame buffer may have been written. */
static long guard_errors(void)
{
	size_t i;
	long bad = 0;

	for (i = 0; i < sizeof mem / 2; i++) {
		long off = (long)(i * 2) - GUARD;

		if (mem[i] != FILL && (off < 0 || off >= FB_BYTES || off % FB_STRIDE >= FB_W * 2))
			bad++;
	}
	return bad;
}

static int save(const char *path)
{
	FILE *f = fopen(path, "wb");
	int x, y;

	if (!f)
		return 2;
	fprintf(f, "P6\n%d %d\n255\n", FB_W, FB_H);
	for (y = 0; y < FB_H; y++)
		for (x = 0; x < FB_W; x++) {
			unsigned v = mem[(GUARD + y * FB_STRIDE) / 2 + x], r = v >> 11, g = v >> 5 & 63, b = v & 31;

			fputc((int)(r << 3 | r >> 2), f);
			fputc((int)(g << 2 | g >> 4), f);
			fputc((int)(b << 3 | b >> 2), f);
		}
	fclose(f);
	return 0;
}

/* One byte per pixel: kind | index << 4. */
static int hits(const char *path)
{
	FILE *f = fopen(path, "wb");
	int x, y;

	if (!f)
		return 2;
	for (y = 0; y < FB_H; y++)
		for (x = 0; x < FB_W; x++) {
			ldr_ui_hit_t h = ldr_ui_hit(&st, x, y);

			fputc(h.kind | h.index << 4, f);
		}
	fclose(f);
	return 0;
}

static const char *str(int k, const char *s)
{
	if (!strcmp(s, "-"))
		return 0;
	snprintf(pool[k], sizeof pool[k], "%s", s);
	return pool[k];
}

static const uint8_t *picture(const char *s)
{
	int k = atoi(s);

	return k == -2 ? ldr_ui_icon_standard : k < 0 || k >= SLOTS ? 0 : slot[k];
}

static long file_bytes(const char *path, void *d, size_t max)
{
	FILE *f = fopen(path, "rb");
	long n;

	if (!f)
		return -1;
	n = (long)fread(d, 1, max, f);
	fclose(f);
	return n;
}

static void report(uint32_t px)
{
	printf("draw %u overflow %d fallback %u ops %u\n", (unsigned)px, ui_ctx.overflow, (unsigned)ui_ctx.st_fallback,
	       (unsigned)ui_ctx.n_old);
}

static int run(void)
{
	char line[4096], *a[20];

	fill_mem();
	while (fgets(line, sizeof line, stdin)) {
		int n = 0, i, k;
		char *p = line;

		line[strcspn(line, "\n")] = 0;
		for (i = 0; i < 20; i++)
			a[i] = "-";
		while (p && n < 20) {
			a[n++] = p;
			p = strchr(p, '\t');
			if (p)
				*p++ = 0;
		}
		if (!strcmp(a[0], "clear")) {
			memset(&st, 0, sizeof st);
		} else if (!strcmp(a[0], "icon")) {
			if (file_bytes(a[2], slot[atoi(a[1]) % SLOTS], LDR_UI_ICON_BYTES) != LDR_UI_ICON_BYTES)
				return 2;
		} else if (!strcmp(a[0], "head")) {            /* version bat module pc n page pages */
			st.version = str(0, a[1]);
			st.bat = (uint8_t)atoi(a[2]);
			st.module = (uint8_t)atoi(a[3]);
			st.pc = (uint8_t)atoi(a[4]);
			st.n_tiles = (uint8_t)atoi(a[5]);
			st.page = (uint8_t)atoi(a[6]);
			st.pages = (uint8_t)atoi(a[7]);
		} else if (!strcmp(a[0], "tile") || !strcmp(a[0], "item")) {   /* i icon color marks name text reason */
			ldr_ui_tile *t;

			i = atoi(a[1]);
			t = a[0][0] == 'i' ? &st.info.item : &st.tile[i % 8];
			k = a[0][0] == 'i' ? 1 : 2 + i % 8 * 3;
			if (a[0][0] == 'i')
				k = 30;
			t->icon = picture(a[2]);
			t->color = (uint8_t)atoi(a[3]);
			t->marks = (uint8_t)atoi(a[4]);
			t->name = str(k, a[5]);
			t->text = str(k + 1, a[6]);
			t->reason = str(k + 2, a[7]);
		} else if (!strcmp(a[0], "press")) {
			st.press.kind = (uint8_t)atoi(a[1]);
			st.press.index = (uint8_t)atoi(a[2]);
		} else if (!strcmp(a[0], "prog")) {
			st.starting = (uint8_t)atoi(a[1]);
			st.prog_mode = (uint8_t)atoi(a[2]);
			st.prog = (uint16_t)atoi(a[3]);
			st.secs = (uint8_t)atoi(a[4]);
		} else if (!strcmp(a[0], "msg")) {
			st.msg_kind = (uint8_t)atoi(a[1]);
			st.msg = str(40, a[2]);
		} else if (!strcmp(a[0], "held")) {
			st.held_msg = str(41, a[1]);
			st.held_key = str(42, a[2]);
		} else if (!strcmp(a[0], "panel")) {
			st.panel = (uint8_t)atoi(a[1]);
		} else if (!strcmp(a[0], "info")) {            /* type version design data block block_kind */
			st.info.type = str(50, a[1]);
			st.info.version = str(51, a[2]);
			st.info.design = str(52, a[3]);
			st.info.data = str(53, a[4]);
			st.info.block = str(54, a[5]);
			st.info.block_kind = (uint8_t)atoi(a[6]);
		} else if (!strcmp(a[0], "about")) {           /* file first */
			long m = strcmp(a[1], "-") ? file_bytes(a[1], about, sizeof about) : 0;

			if (m < 0)
				return 2;
			st.info.about = m ? about : 0;
			st.info.about_len = (uint16_t)m;
			st.info.about_first = (uint16_t)atoi(a[2]);
		} else if (!strcmp(a[0], "ask")) {    /* title body line l0 v0 l1 v1 warn warn_kind left right secs dead held */
			ldr_ui_ask *q = &st.ask;

			q->title = str(60, a[1]);
			q->body = str(61, a[2]);
			q->line = str(62, a[3]);
			q->label[0] = str(63, a[4]);
			q->value[0] = str(64, a[5]);
			q->label[1] = str(65, a[6]);
			q->value[1] = str(66, a[7]);
			q->warn = str(67, a[8]);
			q->warn_kind = (uint8_t)atoi(a[9]);
			q->left = str(68, a[10]);
			q->right = str(69, a[11]);
			q->has_secs = strcmp(a[12], "-") != 0;
			q->secs = (uint8_t)atoi(a[12]);
			q->dead = (uint8_t)atoi(a[13]);
			q->held = (uint16_t)atoi(a[14]);
		} else if (!strcmp(a[0], "draw")) {
			report(ldr_ui_draw(&st));
		} else if (!strcmp(a[0], "full")) {
			ldr_ui_invalidate();
			report(ldr_ui_draw(&st));
		} else if (!strcmp(a[0], "about?")) {
			ldr_ui_about(&st, &i, &k);
			printf("about %d %d\n", i, k);
		} else if (!strcmp(a[0], "save")) {
			if (save(a[1]))
				return 2;
		} else if (!strcmp(a[0], "hits")) {
			if (hits(a[1]))
				return 2;
		} else if (!strcmp(a[0], "guard")) {
			printf("guard %ld\n", guard_errors());
		} else {
			fprintf(stderr, "unknown command %s\n", a[0]);
			return 2;
		}
	}
	return 0;
}

/* One rectangle over the edges: exactly the pixels inside the buffer are written, each with its own value. */
static int clip_one(int x, int y, int w, int h)
{
	uint16_t *px = malloc((size_t)w * (size_t)h * 2);
	size_t i, n = sizeof mem / 2;
	int bad = 0;

	for (i = 0; i < (size_t)w * (size_t)h; i++)
		px[i] = (uint16_t)(i % 65000u + 1u);
	memset(mem, 0, sizeof mem);
	ui_send(0, x, y, w, h, px);
	for (i = 0; i < n; i++) {
		long off = (long)(i * 2) - GUARD, row = off / FB_STRIDE, col = off % FB_STRIDE / 2;
		int in = off >= 0 && row < FB_H && col < FB_W && col >= x && col < x + w && row >= y && row < y + h;
		uint16_t want = in ? px[(row - y) * w + (col - x)] : 0;

		if (mem[i] != want)
			bad++;
	}
	free(px);
	if (bad)
		printf("clip %d,%d %dx%d: %d wrong pixels\n", x, y, w, h, bad);
	return bad != 0;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "run"))
		return run();
	if (argc == 2 && !strcmp(argv[1], "clip")) {
		int bad = clip_one(0, 0, FB_W, 64) | clip_one(-7, -5, 40, 20) | clip_one(FB_W - 9, 10, 40, 8) | clip_one(10, FB_H - 3, 16, 40) |
		          clip_one(FB_W - 1, FB_H - 1, 64, 64) | clip_one(FB_W, 0, 8, 8) | clip_one(0, FB_H, 8, 8) | clip_one(-20, 0, 8, 8) |
		          clip_one(0, -20, 8, 8) | clip_one(-3, -3, FB_W + 6, FB_H + 6);

		printf("clip %s\n", bad ? "FAILED" : "ok");
		return bad;
	}
	return 2;
}
