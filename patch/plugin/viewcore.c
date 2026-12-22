/* Shared by the views that replace the scope area (decview.c — protocol analyzer, lcrview.c — LCR meter): the firmware renders
 * everything as usual; at the end of the frame compose_present() lets the view draw the scope area (window 5), keeps the
 * firmware's open menus intact and presents. The bl gfx_present at FW_PRESENT_CALL goes through an 8-byte jump in the image
 * cave (RAM only, gone after reboot). The including view defines VIEW_LABEL and, after the include, view_active() / view_draw(). */
static int view_active(void);
static void view_draw(void);

#define gfx_present    ((void (*)(void))FW_GFX_PRESENT)
#define gfx_set_color  ((void (*)(u32))FW_GFX_SET_COLOR)
#define gfx_fill_rect  ((void (*)(u32, u32, int, int))FW_GFX_FILL_RECT)
#define gfx_draw_text  ((void (*)(s16, u16, const char *))FW_GFX_TEXT)
#define gfx_text_width ((int (*)(const char *))FW_GFX_TEXT_WIDTH)
#define gfx_set_font   ((void (*)(const void *))FW_GFX_SET_FONT)
#define FW_DRAW_TARGET 0x40095498u    /* u32 g_draw_target (gfx_target_back stores &g_fb_back there) */
#define FW_GFX_COLOR   0x42e6865cu    /* 12 bytes of current colour state (gfx_set_color) */
#define FW_GFX_FONT    0x42e68c74u    /* current font pointer */
#define FW_TEXT_CENTER 0x42e68be0u    /* u8: draw_text centres glyphs */
#define FW_TEXT_GAP    0x42e68be2u    /* s16: extra spacing between glyphs */
#define POPUP_SAVE     0x43600100u    /* free DRAM (below the app region, above the MCP response buffer) */
#define C_BG     0x000000
#define C_BAR    0x202420
#define C_FRAME  0x404440
#define C_TEXT   0xffffff
#define C_DIM    0xa0a0a0
#define C_CH1    0xffff00
#define C_CH2    0x00ffff
#define C_BTN    0x303848
#define C_BTN_ON 0x1f4f8f

#define BTN_SCOPE_X 4                  /* "DEC" in scope view: top-left of the scope area */
#define BTN_SCOPE_Y 52

#define BTN_W  70
#define BTN_H  26

static u32 view_frames, view_last_ms, view_max_ms;   /* our drawing per frame, ms */
static const u32 fonts[6] = { 0x42e658d8u, 0x42e65418u, 0x42e66258u, 0x42e64f58u, 0x42e64a98u, 0x42e66bd8u };

struct rect { u16 x, y, w, h; };

/* Open windows other than the permanent panels 1..5 (menus, keyboards, sliders) that overlap the scope area. */
static u32 popups(struct rect *r, u32 max)
{
	u32 i, n = 0;

	for (i = 0; i < 20 && n < max; i++) {
		u8 id = REG8(FW_WIN_STACK + i);
		u32 w = FW_WIN_TABLE + id * 14u;
		if (id == 0 || id <= 5 || !REG8(w))
			continue;
		r[n].x = REG16(w + 6);
		r[n].y = REG16(w + 8);
		r[n].w = REG16(w + 10);
		r[n].h = REG16(w + 12);
		if (r[n].x < SCOPE_X + SCOPE_W && r[n].y < SCOPE_Y + SCOPE_H && r[n].y + r[n].h > SCOPE_Y && r[n].w && r[n].h)
			n++;
	}
	return n;
}

/* Copy a rectangle of the back buffer to/from the save area (keeps the firmware's menu pixels across our drawing). */
static u32 save_rect(const struct rect *r, u8 *buf, int restore)
{
	u32 y, x0 = r->x, x1 = r->x + r->w > FB_W ? FB_W : r->x + r->w, y1 = r->y + r->h > FB_H ? FB_H : r->y + r->h;
	u32 n = (x1 - x0) * 2, used = 0;

	for (y = r->y; y < y1; y++, used += n) {
		u8 *row = (u8 *)FW_FB_BACK + y * FB_STRIDE + x0 * 2;
		if (restore)
			copy_bytes(row, buf + used, n);
		else
			copy_bytes(buf + used, row, n);
	}
	return used;
}

/* text inside the decoder area only: what does not fit before SCOPE_W is cut (else it lands on the firmware's right panel,
 * which is not redrawn there, and stays) */
static void text(u32 x, u32 y, u32 color, const char *s)
{
	static char cut[160];
	u32 n = 0;

	if (x >= SCOPE_W)
		return;
	if (x + (u32)gfx_text_width(s) > SCOPE_W) {
		while (s[n] && n + 1 < sizeof cut) {
			cut[n] = s[n];
			cut[n + 1] = 0;
			if (x + (u32)gfx_text_width(cut) > SCOPE_W)
				break;
			n++;
		}
		cut[n] = 0;
		s = cut;
	}
	gfx_set_color(color);
	gfx_draw_text((s16)x, (u16)y, s);
}

static void button_w(u32 x, u32 y, u32 w, const char *label, int style)   /* style: 0 normal, 1 selected, 2 disabled */
{
	gfx_set_color(style == 1 ? C_BTN_ON : style == 2 ? 0x262626 : C_BTN);
	gfx_fill_rect(x, y, w, BTN_H);
	text(x + (w - (u32)gfx_text_width(label)) / 2, y + 3, style == 2 ? 0x707070 : C_TEXT, label);
}

static void button(u32 x, u32 y, const char *label, int on) { button_w(x, y, BTN_W, label, on); }

static char *dec_dec(char *p, u32 v)
{
	char t[10];
	int n = 0;

	do
		t[n++] = (char)('0' + v % 10);
	while (v /= 10);
	while (n)
		*p++ = t[--n];
	return p;
}

#define FW_VDIV_TABLE 0x40545d58u      /* u64 µV per division at 1X, by vdiv index (10 §5.3) */
#define FW_PX_PER_DIV 0x40544e88u      /* u16, 63 */
#define TOP64  (503u * 64)
#define C_OK   0x30c030
#define C_FLAT 0x606060
#define C_CLIP 0xe03030

static const u32 ch_base_addr[2] = { FW_CH1_BASE, FW_CH2_BASE }, ch_pos_addr[2] = { FW_CH1_POS, FW_CH2_POS },
                 ch_samples[2] = { FW_CH1_SAMPLES, FW_CH2_SAMPLES }, ch_color[2] = { C_CH1, C_CH2 };

/* Voltage of a sample value (screen y * 64) on channel c, µV — the firmware's formula (21 §9a): (y − pos) / px_per_div × V/div × probe. */
static s64 code_uv(u32 c, s32 y64)
{
	u32 base = ch_base_addr[c], idx = REG8(base + CH_OFF_VDIV), probe = REG8(base + CH_OFF_PROBE);
	u64 uvdiv = *(volatile u64 *)(FW_VDIV_TABLE + 8 * (idx > 12 ? 12 : idx)) * (probe == 1 ? 10u : probe == 2 ? 100u : 1u);
	s32 pos = (s32)REG32(ch_pos_addr[c]);
	u32 ppd = REG16(FW_PX_PER_DIV) ? REG16(FW_PX_PER_DIV) : 63;

	return ((s64)y64 - (s64)pos * 64) * (s64)uvdiv / (s64)(64 * ppd);
}

/* ---- text helpers ---- */
static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; return p; }

static char *put_u3(char *p, u32 v)              /* three digits with leading zeros */
{
	*p++ = (char)('0' + v / 100 % 10);
	*p++ = (char)('0' + v / 10 % 10);
	*p++ = (char)('0' + v % 10);
	return p;
}

static char *put_volts(char *p, s64 uv)
{
	u64 a;

	if (uv < 0) {
		*p++ = '-';
		uv = -uv;
	}
	a = (u64)uv;
	if (a >= 1000000u) {                         /* 1.23 V */
		u32 h = (u32)(a / 10000u);
		p = dec_dec(p, h / 100);
		*p++ = '.';
		*p++ = (char)('0' + h / 10 % 10);
		*p++ = (char)('0' + h % 10);
		return put_s(p, " V");
	}
	if (a >= 1000u) {                            /* 123.4 mV */
		u32 t = (u32)(a / 100u);
		p = dec_dec(p, t / 10);
		*p++ = '.';
		*p++ = (char)('0' + t % 10);
		return put_s(p, " mV");
	}
	p = dec_dec(p, (u32)a);
	return put_s(p, " uV");
}

static char *put_freq(char *p, u64 mhz)
{
	if (mhz >= 1000000000u) {                    /* ≥ 1 MHz */
		u32 khz = (u32)(mhz / 1000000u);
		p = dec_dec(p, khz / 1000);
		*p++ = '.';
		p = put_u3(p, khz % 1000);
		return put_s(p, " MHz");
	}
	if (mhz >= 1000000u) {                       /* ≥ 1 kHz */
		u32 hz = (u32)(mhz / 1000u);
		p = dec_dec(p, hz / 1000);
		*p++ = '.';
		p = put_u3(p, hz % 1000);
		return put_s(p, " kHz");
	}
	p = dec_dec(p, (u32)(mhz / 1000u));
	*p++ = '.';
	p = put_u3(p, (u32)(mhz % 1000u));
	return put_s(p, " Hz");
}

static int in_rect(u32 x, u32 y, u32 rx, u32 ry, u32 rw, u32 rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }

/* Called instead of gfx_present at the end of every main-loop frame (ui_render_and_present). */
void compose_present(void)
{
	static struct rect pr[8];
	u32 saved_target = REG32(FW_DRAW_TARGET), saved_font = REG32(FW_GFX_FONT), t0 = REG32(FW_TICK_MS);
	u8 saved_color[12], saved_center = REG8(FW_TEXT_CENTER);
	u16 saved_gap = REG16(FW_TEXT_GAP);
	u32 i, n, used = 0;

	copy_bytes(saved_color, (const volatile u8 *)FW_GFX_COLOR, 12);
	REG32(FW_DRAW_TARGET) = FW_FB_BACK;
	REG8(FW_TEXT_CENTER) = 0;
	REG16(FW_TEXT_GAP) = 2;                    /* glyph spacing as the firmware menus use (gfx_set_mode(2): 59 of 119 calls) */
	n = popups(pr, 8);
	for (i = 0; i < n; i++)
		used += save_rect(&pr[i], (u8 *)POPUP_SAVE + used, 0);
	if (view_active()) {
		view_frames++;
		view_draw();
	} else {
		gfx_set_font((const void *)fonts[0]);
		button(BTN_SCOPE_X, BTN_SCOPE_Y, VIEW_LABEL, 0);   /* the way back into our view */
	}
	for (i = 0, used = 0; i < n; i++)
		used += save_rect(&pr[i], (u8 *)POPUP_SAVE + used, 1);
	copy_bytes((u8 *)FW_GFX_COLOR, saved_color, 12);
	REG32(FW_GFX_FONT) = saved_font;
	REG8(FW_TEXT_CENTER) = saved_center;
	REG16(FW_TEXT_GAP) = saved_gap;
	REG32(FW_DRAW_TARGET) = saved_target;
	view_last_ms = REG32(FW_TICK_MS) - t0;
	if (view_last_ms > view_max_ms)
		view_max_ms = view_last_ms;
	gfx_present();
}

/* Redirect the frame's present to compose_present (only if the code is exactly what we expect). */
static void install_present_hook(void)
{
	u32 cpsr;

	if (REG32(FW_PRESENT_CALL) != PRESENT_CALL_OLD || REG32(FW_CAVE_STUB) || REG32(FW_CAVE_STUB + 4))
		return;
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	REG32(FW_CAVE_STUB) = 0xe51ff004u;          /* ldr pc, [pc, #-4] */
	REG32(FW_CAVE_STUB + 4) = (u32)compose_present;
	REG32(FW_PRESENT_CALL) = PRESENT_CALL_NEW;  /* bl FW_CAVE_STUB */
	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
}
