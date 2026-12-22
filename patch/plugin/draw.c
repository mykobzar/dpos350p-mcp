/* "Draw" — test app for the takeover framework (dpos350p/docs/23_launcher_plan.md L5), /apps/DRAW.BIN, flag 1.
 * The finger paints; the top bar has colour swatches, "Clear", seconds since start and the battery level, and the
 * framework's "Exit" button (reboot into the menu). On the instrument this checks: own loop with touch, the 1 ms tick
 * (the seconds must match a stopwatch), battery polling, and exit. */
#include "takeover.h"
#include "sigs.h"

typedef void (*poll_fn)(void);

#define BAR_H     56
#define SW_W      70                     /* swatch width; swatches from x = 8, step 80 */
#define SW_STEP   80
#define N_SW      5
#define CLEAR_X   (8 + N_SW * SW_STEP)
#define CLEAR_W   110
#define INFO_X    (CLEAR_X + CLEAR_W + 30)
#define BRUSH     3                      /* half size of the square brush */
#define C_BG      0x000000
#define C_BAR     0x202020

extern u32 __bss_start[], __bss_end[];

static const u32 swatch[N_SW] = { 0xffffff, 0xff4040, 0x40ff40, 0x4080ff, 0xffff40 };
static u32 color;
static int last_x = -1, last_y;

static void clear_canvas(void)
{
	to_target_back();
	to_set_color(C_BG);
	to_fill_rect(0, BAR_H, FB_W, FB_H - BAR_H);
}

static void dot(int x, int y)
{
	if (x < BRUSH || y < BAR_H + BRUSH || x >= FB_W - BRUSH || y >= FB_H - BRUSH)
		return;
	to_fill_rect(x - BRUSH, y - BRUSH, 2 * BRUSH + 1, 2 * BRUSH + 1);
}

/* touch_poll reads the panel every 16 ms, so join successive points of a stroke with a line of dots */
static void stroke_to(int x, int y)
{
	int dx, dy, n, i;

	to_target_back();
	to_set_color(color);
	if (last_x < 0) {
		dot(x, y);
	} else {
		dx = x - last_x;
		dy = y - last_y;
		n = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
		n = n / BRUSH + 1;
		for (i = 1; i <= n; i++)
			dot(last_x + dx * i / n, last_y + dy * i / n);
	}
	last_x = x;
	last_y = y;
}

static char *put_u(char *p, u32 v)
{
	char tmp[10];
	int n = 0;

	do
		tmp[n++] = (char)('0' + v % 10);
	while (v /= 10);
	while (n)
		*p++ = tmp[--n];
	return p;
}

static void draw_bar(u32 t0)
{
	char line[48], *p = line;
	const char *s;
	u32 i, sec = (to_ms() - t0) / 1000;

	to_target_back();
	to_set_color(C_BAR);
	to_fill_rect(0, 0, TO_EXIT_X, BAR_H);
	for (i = 0; i < N_SW; i++) {
		if (swatch[i] == color) {
			to_set_color(0x808080);
			to_fill_rect(8 + i * SW_STEP - 3, 5, SW_W + 6, BAR_H - 10);
		}
		to_set_color(swatch[i]);
		to_fill_rect(8 + i * SW_STEP, 8, SW_W, BAR_H - 16);
	}
	to_set_color(0x404040);
	to_fill_rect(CLEAR_X, 8, CLEAR_W, BAR_H - 16);
	to_set_color(0xffffff);
	to_draw_text(CLEAR_X + (CLEAR_W - to_text_width("Clear")) / 2, BAR_H / 2 - 10, "Clear");
	p = put_u(p, sec / 60);
	*p++ = ':';
	*p++ = (char)('0' + sec % 60 / 10);
	*p++ = (char)('0' + sec % 10);
	for (s = "   batt "; *s; s++)
		*p++ = *s;
	p = put_u(p, REG8(FW_BATT_LEVEL));
	*p++ = '/';
	p = put_u(p, 10);
	if (REG8(FW_CHARGING) & 1)
		for (s = " +"; *s; s++)
			*p++ = *s;
	*p = 0;
	to_draw_text(INFO_X, BAR_H / 2 - 10, line);
}

static void __attribute__((noreturn)) run(void)
{
	struct to_input in;
	u32 t0 = to_ms(), frame, i;

	color = swatch[0];
	to_target_back();
	to_set_color(C_BG);
	to_fill_rect(0, 0, FB_W, FB_H);
	for (;;) {
		frame = to_ms();
		to_frame(&in);
		if (in.y < BAR_H) {
			last_x = -1;
			if (in.event == 2) {
				for (i = 0; i < N_SW; i++)
					if (to_in_rect(in.press_x, in.press_y, 8 + i * SW_STEP, 0, SW_W, BAR_H))
						color = swatch[i];
				if (to_in_rect(in.press_x, in.press_y, CLEAR_X, 0, CLEAR_W, BAR_H))
					clear_canvas();
			}
		} else if (in.down) {
			stroke_to(in.x, in.y);
		} else {
			last_x = -1;
		}
		draw_bar(t0);
		to_present(frame);
	}
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;
	u32 i;

	for (p = __bss_start; p < __bss_end; p++)        /* the launcher loads only .text+.data */
		*p = 0;
	(void)i;
	if (fw_sigs_check(0))
		return 0;                                /* not the firmware we were built for: back to the launcher */
	run();
}
