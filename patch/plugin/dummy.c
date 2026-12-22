/* Step-3 "dummy" plugin (dpos350p/docs/22_plugin_plan.md): proves that stage 0 loads and runs a plugin.
 * No USB, no code patching, no stock calls. poll() draws its own frame counter as 16 small squares into the back
 * buffer (copied to the LCD by gfx_present every frame) in the 3-pixel strip y=45..47 between the top bar
 * (window 1: y 0..0x2c) and the scope area (window 5: from y 0x30, redrawn every frame) — no window covers it
 * (geometry from FUN_4003cf88, docs 11 §3). Square 0 is always white (locator), squares 1..16 = counter bits
 * 15..0, green = 1, dark red = 0. If the counter runs, loading, cache maintenance and the per-frame call all work. */
#include "fw2.h"

typedef void (*poll_fn)(void);

#define STRIP_Y   45
#define STRIP_H   3
#define SQ_W      8
#define SQ_STEP   12
#define STRIP_X   8
#define C_WHITE   0xffff
#define C_ONE     0x07e0
#define C_ZERO    0x7800

extern u32 __bss_start[], __bss_end[];

static u32 frames;

static void fill(u32 x, u32 w, u16 color)
{
	u32 y, i;
	for (y = STRIP_Y; y < STRIP_Y + STRIP_H; y++) {
		volatile u16 *row = (volatile u16 *)(FW_FB_BACK + y * FB_STRIDE);
		for (i = x; i < x + w; i++)
			row[i] = color;
	}
}

static void poll_dummy(void)
{
	u32 b;
	frames++;
	fill(STRIP_X, SQ_W, C_WHITE);
	for (b = 0; b < 16; b++)
		fill(STRIP_X + (b + 1) * SQ_STEP, SQ_W, frames >> (15 - b) & 1 ? C_ONE : C_ZERO);
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;

	for (p = __bss_start; p < __bss_end; p++)   /* stage 0 loads only .text+.data */
		*p = 0;
	/* minimal sanity check (full signature table is step 4): our patched stock image */
	if (REG32(0x40093ef0) != 0x534f5044 || REG32(0x40093ef4) != 0x50303533 ||   /* "DPOS350P" */
	    REG32(FW_MAIN_HOOK_SITE) != 0xeb017ddfu)                                 /* bl 0x40093f00 */
		return 0;
	return poll_dummy;
}
