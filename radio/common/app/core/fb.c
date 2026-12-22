/* Text console in the framebuffer. By default we keep drawing into the buffer DE2 already scans (the stock front buffer
 * 0x41fb8fe8, read back from the UI layer address register) — no display register is written. fb_set_scanout() can
 * point DE2 at another buffer (one register + double-buffer commit, the firmware's own sequence FUN_4003e5d8/FUN_4006314c).
 * The front buffer region is mapped normal non-cacheable (mmu.c): no cache maintenance needed for drawing. */
#include "hw.h"
#include "font.h"

#define DE_GLB_DBUFF  0x01100008u    /* mixer 0 double-buffer commit (firmware writes 1 after setup) */
#define DE_UI_ATTR    0x01104000u    /* channel 2 (UI) layer 0: attr (format << 8 | enable) */
#define DE_UI_SIZE    0x01104004u
#define DE_UI_PITCH   0x0110400Cu
#define DE_UI_TOP     0x01104010u    /* top field address = scanned buffer */
#define DE_FMT_RGB565 10u

#define STOCK_FB      0x41fb8fe8u
#define STOCK_W       1022u
#define STOCK_H       600u
#define STOCK_STRIDE  0x7fcu



#define BG_DEFAULT RGB565(10, 10, 12)
#define FG_DEFAULT RGB565(235, 235, 235)

static struct fb_info fbi;
static char text[CON_ROWS][CON_COLS], shown[CON_ROWS][CON_COLS];
static u16 rfg[CON_ROWS], rbg[CON_ROWS], sfg[CON_ROWS], sbg[CON_ROWS];
u32 fb_de_attr;                                /* raw DE2 attr read at start (diagnostics) */

const struct fb_info *fb_info(void) { return &fbi; }

/* The stock front buffer lies in sections mapped non-cacheable (mmu.c); any other buffer is write-back: clean it. */
#define NC_LO 0x41f00000u
#define NC_HI 0x42100000u
static void flush(u32 y, u32 h)
{
	u32 a = fbi.addr + y * fbi.stride, n = h * fbi.stride;
	if (a < NC_LO || a + n > NC_HI)
		dcache_clean((const void *)a, n);
}

void fb_init(void)
{
	u32 attr = REG32(DE_UI_ATTR), size = REG32(DE_UI_SIZE), pitch = REG32(DE_UI_PITCH), top = REG32(DE_UI_TOP);
	u32 w = (size & 0x1fff) + 1, h = ((size >> 16) & 0x1fff) + 1;
	fb_de_attr = attr;
	fbi.addr = STOCK_FB; fbi.width = STOCK_W; fbi.height = STOCK_H; fbi.stride = STOCK_STRIDE;
	fbi.format = FB_FMT_RGB565;
	/* trust the registers only if they describe what the firmware set up (RGB565 in DRAM, sane geometry) */
	if ((attr & 1) && ((attr >> 8) & 0x1f) == DE_FMT_RGB565 && top >= DRAM_LO && top + pitch * h <= DRAM_HI &&
	    w <= 2048 && h <= 2048 && pitch >= w * 2 && pitch < 8192) {
		fbi.addr = top; fbi.width = w; fbi.height = h; fbi.stride = pitch;
	}
	fb_fill(0, 0, fbi.width, fbi.height, BG_DEFAULT);
	for (int r = 0; r < CON_ROWS; r++) {
		rfg[r] = sfg[r] = FG_DEFAULT;
		rbg[r] = sbg[r] = BG_DEFAULT;
		for (int c = 0; c < CON_COLS; c++)
			text[r][c] = shown[r][c] = ' ';
	}
}

/* Point DE2 at another RGB565 buffer of the same geometry (applied at the next vertical blank). */
void fb_set_scanout(u32 addr)
{
	REG32(DE_UI_TOP) = addr;
	REG32(DE_GLB_DBUFF) = 1;
	fbi.addr = addr;
}

void fb_fill(u32 x, u32 y, u32 w, u32 h, u16 c)
{
	if (x >= fbi.width || y >= fbi.height)
		return;
	if (x + w > fbi.width) w = fbi.width - x;
	if (y + h > fbi.height) h = fbi.height - y;
	u32 c2 = (u32)c << 16 | c;
	for (u32 j = 0; j < h; j++) {
		u16 *p = (u16 *)(fbi.addr + (y + j) * fbi.stride + x * 2);
		u32 n = w;
		if (((u32)p & 2) && n) { *p++ = c; n--; }
		u32 *q = (u32 *)p;
		for (; n >= 2; n -= 2) *q++ = c2;
		if (n) *(u16 *)q = c;
	}
	flush(y, h);
}

static void glyph(u32 x, u32 y, char ch, u16 fg, u16 bg)
{
	if (ch < 32 || ch > 126)
		ch = '?';
	const u16 *g = font_rows[ch - 32];
	if (x + FONT_W > fbi.width || y + FONT_H > fbi.height)
		return;
	for (u32 r = 0; r < FONT_H; r++) {
		u16 *p = (u16 *)(fbi.addr + (y + r) * fbi.stride + x * 2);
		u32 bits = g[r];
		for (u32 i = 0; i < FONT_W; i++)
			p[i] = (bits & (0x8000u >> i)) ? fg : bg;
	}
}

void fb_text(u32 x, u32 y, const char *s, u16 fg, u16 bg)
{
	for (; *s; s++, x += FONT_W)
		glyph(x, y, *s, fg, bg);
	if (y < fbi.height)
		flush(y, y + FONT_H <= fbi.height ? FONT_H : fbi.height - y);
}

/* Redraw the cells of a row that differ from what is on the screen. */
static void con_sync(int r)
{
	int all = rfg[r] != sfg[r] || rbg[r] != sbg[r];
	for (int c = 0; c < CON_COLS; c++)
		if (all || text[r][c] != shown[r][c]) {
			glyph(CON_X0 + c * FONT_W, CON_Y0 + r * FONT_H, text[r][c], rfg[r], rbg[r]);
			shown[r][c] = text[r][c];
		}
	sfg[r] = rfg[r];
	sbg[r] = rbg[r];
	flush(CON_Y0 + r * FONT_H, FONT_H);
}

void con_line(int row, const char *s)
{
	if (row < 0 || row >= CON_ROWS || !fbi.addr)
		return;
	int c = 0;
	for (; c < CON_COLS && s[c]; c++)
		text[row][c] = s[c];
	for (; c < CON_COLS; c++)
		text[row][c] = ' ';
	con_sync(row);
}

void con_color(int row, u16 fg, u16 bg)
{
	if (row < 0 || row >= CON_ROWS)
		return;
	rfg[row] = fg;
	rbg[row] = bg;
	if (fbi.addr)
		con_sync(row);
}
