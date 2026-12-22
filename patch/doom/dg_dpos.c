/* doomgeneric platform for the DPOS350P (dpos350p/docs/23_launcher_plan.md L6): /apps/DOOM.BIN, a launcher app that takes
 * over the instrument (flag 1, framework patch/plugin/takeover.h). The game's 320x200 picture is scaled x3 to 960x600 in the
 * middle of the 1022x600 LCD; on-screen controls are drawn over it and read with several fingers at once (GT911 directly).
 *   left bottom: stick (forward / back / turn), right bottom: Fire, Use;
 *   top: Menu (Esc), Enter, Y, Map, Weapon (next), Run (toggle); top right: Exit, hold ~1 s → reboot into the menu.
 * The IWAD is /doom/doom1.wad on the USB disk; config and savegames go to /doom too (syscalls.c). No sound. */
#include <stdio.h>
#include <string.h>

#include "doomgeneric.h"
#include "doomkeys.h"

#include "../plugin/takeover.h"
#include "../plugin/sigs.h"
#include "dpos_doom.h"

#define GAME_X   ((FB_W - 3 * DOOMGENERIC_RESX) / 2)   /* 31 */
#define C_LINE   0xc0c0c0
#define C_ON     0xffd040
#define C_TOP    0x202020
#define EXIT_HOLD_MS 1000

/* stick: a square in the bottom-left corner, a finger off its centre by more than STICK_DEAD presses the arrow(s) */
#define STICK_X  0
#define STICK_Y  290
#define STICK_W  330
#define STICK_H  310
#define STICK_DEAD 35

struct button { u16 x, y, w, h; u8 key; u8 toggle; const char *label; };

static const struct button btn[] = {
	{   0,   0, 100,  56, KEY_ESCAPE, 0, "Menu" },
	{ 110,   0, 100,  56, KEY_ENTER,  0, "Enter" },
	{ 220,   0,  70,  56, 'y',        0, "Y" },
	{ 300,   0,  90,  56, KEY_TAB,    0, "Map" },
	{ 400,   0, 110,  56, ']',        0, "Weapon" },   /* key_nextweapon, set in DG_Init */
	{ 790,   0, 100,  56, KEY_RSHIFT, 1, "Run" },
	{ 690, 470, 150, 130, KEY_USE,    0, "Use" },
	{ 850, 390, 172, 210, KEY_FIRE,   0, "Fire" },
};
#define N_BTN   (sizeof btn / sizeof btn[0])
#define N_KEYS  (4 + N_BTN)                /* 0..3: the stick's arrows */

static const u8 stick_key[4] = { KEY_UPARROW, KEY_DOWNARROW, KEY_LEFTARROW, KEY_RIGHTARROW };

static u8 held[N_KEYS];                    /* what the game was told */
static u8 toggled[N_BTN], touched_before[N_BTN];
static u32 exit_since;                     /* 0: Exit not held */
static struct { u8 pressed, key; } queue[32];
static u32 q_head, q_tail;

extern int key_nextweapon;

static u8 key_of(u32 slot) { return slot < 4 ? stick_key[slot] : btn[slot - 4].key; }

static void push_key(int pressed, u8 key)
{
	if (q_tail - q_head < sizeof queue / sizeof queue[0]) {
		queue[q_tail % 32].pressed = (u8)pressed;
		queue[q_tail % 32].key = key;
		q_tail++;
	}
}

/* Fingers → wanted keys → key events for the game; battery; Exit. */
static void read_input(void)
{
	struct to_point p[TO_MAX_POINTS];
	u8 want[N_KEYS], in_btn[N_BTN];
	u32 n = to_read_points(p), i, k;
	int on_exit = 0;

	memset(want, 0, sizeof want);
	memset(in_btn, 0, sizeof in_btn);
	for (i = 0; i < n; i++) {
		int dx = p[i].x - (STICK_X + STICK_W / 2), dy = p[i].y - (STICK_Y + STICK_H / 2);
		if (to_in_rect(p[i].x, p[i].y, TO_EXIT_X, TO_EXIT_Y, TO_EXIT_W, TO_EXIT_H))
			on_exit = 1;
		if (to_in_rect(p[i].x, p[i].y, STICK_X, STICK_Y, STICK_W, STICK_H)) {
			want[0] |= dy < -STICK_DEAD;
			want[1] |= dy > STICK_DEAD;
			want[2] |= dx < -STICK_DEAD;
			want[3] |= dx > STICK_DEAD;
		}
		for (k = 0; k < N_BTN; k++)
			if (to_in_rect(p[i].x, p[i].y, btn[k].x, btn[k].y, btn[k].w, btn[k].h))
				in_btn[k] = 1;
	}
	for (k = 0; k < N_BTN; k++) {
		if (btn[k].toggle) {
			if (in_btn[k] && !touched_before[k])
				toggled[k] ^= 1;
			want[4 + k] = toggled[k];
		} else {
			want[4 + k] = in_btn[k];
		}
		touched_before[k] = in_btn[k];
	}
	for (k = 0; k < N_KEYS; k++)
		if (want[k] != held[k]) {
			held[k] = want[k];
			push_key(want[k], key_of(k));
		}
	to_housekeeping(n != 0);
	if (!on_exit)
		exit_since = 0;
	else if (!exit_since)
		exit_since = to_ms() | 1;
	else if (to_ms() - exit_since >= EXIT_HOLD_MS)
		to_exit();
}

static void outline(u32 x, u32 y, u32 w, u32 h)
{
	to_fill_rect(x, y, w, 2);
	to_fill_rect(x, y + h - 2, w, 2);
	to_fill_rect(x, y, 2, h);
	to_fill_rect(x + w - 2, y, 2, h);
}

static void label(u32 x, u32 y, u32 w, u32 h, const char *s)
{
	to_draw_text((s16)(x + (w - (u32)to_text_width(s)) / 2), (u16)(y + h / 2 - 10), s);
}

static void draw_controls(void)
{
	u32 k, cx = STICK_X + STICK_W / 2, cy = STICK_Y + STICK_H / 2;

	to_target_back();
	for (k = 0; k < N_BTN; k++) {
		const struct button *b = &btn[k];
		if (b->y == 0) {                       /* top row: filled */
			to_set_color(held[4 + k] ? 0x806020 : C_TOP);
			to_fill_rect(b->x, b->y, b->w, b->h);
		}
		to_set_color(held[4 + k] ? C_ON : C_LINE);
		outline(b->x, b->y, b->w, b->h);
		label(b->x, b->y, b->w, b->h, b->label);
	}
	to_set_color(C_LINE);
	outline(STICK_X, STICK_Y, STICK_W, STICK_H);
	to_fill_rect(cx - STICK_DEAD, cy - 1, 2 * STICK_DEAD, 2);
	to_fill_rect(cx - 1, cy - STICK_DEAD, 2, 2 * STICK_DEAD);
	to_set_color(C_ON);
	if (held[0]) to_fill_rect(cx - 20, STICK_Y + 10, 40, 8);
	if (held[1]) to_fill_rect(cx - 20, STICK_Y + STICK_H - 18, 40, 8);
	if (held[2]) to_fill_rect(STICK_X + 10, cy - 20, 8, 40);
	if (held[3]) to_fill_rect(STICK_X + STICK_W - 18, cy - 20, 8, 40);
	to_draw_exit();
	if (exit_since) {                          /* hold progress */
		u32 t = to_ms() - exit_since;
		to_set_color(C_ON);
		to_fill_rect(TO_EXIT_X, TO_EXIT_Y + TO_EXIT_H - 6, TO_EXIT_W * (t < EXIT_HOLD_MS ? t : EXIT_HOLD_MS) / EXIT_HOLD_MS, 6);
	}
}

/* ---- doomgeneric ---- */
void DG_Init(void)
{
	key_nextweapon = ']';
	to_target_back();
	to_set_color(0x000000);
	to_fill_rect(0, 0, FB_W, FB_H);
}

void DG_DrawFrame(void)
{
	static u16 line[3 * DOOMGENERIC_RESX];
	const pixel_t *src = DG_ScreenBuffer;
	u32 x, y, r;

	for (y = 0; y < DOOMGENERIC_RESY; y++, src += DOOMGENERIC_RESX) {
		for (x = 0; x < DOOMGENERIC_RESX; x++) {
			u32 c = src[x];                    /* XRGB 8:8:8 → RGB565 */
			u16 v = (u16)((c >> 8 & 0xf800) | (c >> 5 & 0x07e0) | (c >> 3 & 0x001f));
			line[3 * x] = line[3 * x + 1] = line[3 * x + 2] = v;
		}
		for (r = 0; r < 3; r++)
			memcpy((u8 *)FW_FB_BACK + (3 * y + r) * FB_STRIDE + GAME_X * 2, line, sizeof line);
	}
	read_input();
	draw_controls();
	to_gfx_present();
}

void DG_SleepMs(uint32_t ms)
{
	u32 t0 = to_ms(), spin;

	for (spin = 0; to_ms() - t0 < ms && spin < 1000000u * (ms + 1); spin++)
		;
}

uint32_t DG_GetTicksMs(void) { return to_ms(); }

int DG_GetKey(int *pressed, unsigned char *key)
{
	if (q_head == q_tail)
		return 0;
	*pressed = queue[q_head % 32].pressed;
	*key = queue[q_head % 32].key;
	q_head++;
	return 1;
}

void DG_SetWindowTitle(const char *title) { (void)title; }

/* ---- exit / error screen ---- */
static void show_lines(const char *head)
{
	static char buf[DG_LOG_SIZE + 1];
	static char *ln[256];
	unsigned n = dg_log_len < DG_LOG_SIZE ? dg_log_len : DG_LOG_SIZE, start = dg_log_len - n, i, cnt = 0, first;

	for (i = 0; i < n; i++)
		buf[i] = dg_log[(start + i) % DG_LOG_SIZE];
	buf[n] = 0;
	ln[cnt++] = buf;
	for (i = 0; i < n; i++)
		if (buf[i] == '\n') {
			buf[i] = 0;
			if (cnt < 256)
				ln[cnt++] = buf + i + 1;
		}
	to_target_back();
	to_set_color(0x000000);
	to_fill_rect(0, 0, FB_W, FB_H);
	to_set_color(0xffd040);
	to_draw_text(20, 20, head);
	to_set_color(0xffffff);
	first = cnt > 22 ? cnt - 22 : 0;              /* the last 22 lines */
	for (i = first; i < cnt; i++) {
		if (strlen(ln[i]) > 90)
			ln[i][90] = 0;
		to_draw_text(20, (u16)(70 + (i - first) * 22), ln[i]);
	}
}

void dg_exit_screen(int code)
{
	struct to_point p[TO_MAX_POINTS];
	char head[64];
	u32 n, i, since = 0;

	if (code == 0)
		to_exit();
	snprintf(head, sizeof head, "DOOM stopped (code %d). Hold Exit to restart.", code);
	show_lines(head);
	for (;;) {
		int on_exit = 0;
		n = to_read_points(p);
		for (i = 0; i < n; i++)
			on_exit |= to_in_rect(p[i].x, p[i].y, TO_EXIT_X, TO_EXIT_Y, TO_EXIT_W, TO_EXIT_H);
		to_housekeeping(n != 0);
		if (!on_exit)
			since = 0;
		else if (!since)
			since = to_ms() | 1;
		else if (to_ms() - since >= EXIT_HOLD_MS)
			to_exit();
		to_draw_exit();
		to_gfx_present();
		DG_SleepMs(16);
	}
}

/* ---- entry ---- */
extern u32 __bss_start[], __bss_end[];

__attribute__((section(".text.plugin_init"), used))
void *plugin_init(void)
{
	static char *argv[] = { "doom", "-iwad", "doom1.wad", 0 };
	volatile u32 *p;
	u32 i;
	FILE *f;

	for (p = __bss_start; p < __bss_end; p++)        /* the launcher loads only .text+.data */
		*p = 0;
	(void)i;
	if (fw_sigs_check(0))
		return 0;                                /* not the firmware we were built for: back to the launcher */
	f = fopen("doom1.wad", "rb");
	if (!f) {
		printf("Put the shareware doom1.wad into the folder /doom on the instrument's USB disk.\n");
		dg_exit_screen(2);
	}
	fclose(f);
	doomgeneric_Create(3, argv);
	for (;;)
		doomgeneric_Tick();
}
