/* The loader's screens (src/ldr_ui.c with the style kit) as one unit of the loader models: the questions are answered through the REAL
 * layout and hit test (ldr_ui_hit). Linked by host/ldrmodel.py UI_SOURCES into every model that includes host/files.c. */
#include <stdint.h>
#define FNUI_HOST
#define FB_W      1022
#define FB_H      600
#define FB_STRIDE 0x7fc
static uint16_t ui_unit_fb[FB_H * FB_STRIDE / 2];
#define FNUI_FB ((uintptr_t)ui_unit_fb)
#include "../src/ldr_ui.c"

const void *ui_unit_frame(void) { return ui_unit_fb; }

/* Lines the text needs in its place (at most 2 are drawn, the rest would end in "..."): 0 message field, 1 held line with its key,
 * 2 warning field of a panel, 3 body of a panel (4 there); 4 - 1 when it fits the tile as a reason. */
static box_t place_of(const ldr_ui_state *s, int i) { return place(s, i); }
int ui_unit_lines(int place, const char *s)
{
	fn_ctx *c = &ui_ctx;

	ui_init();
	if (place == 4) {
		static const ldr_ui_state paged_menu = { .pages = 2, .n_tiles = 8 };       /* the narrowest tile */
		return fn_text_width(F15, s) <= place_of(&paged_menu, 0).w - 2 * PAD;
	}
	return para(0, place < 2 ? TX : LB, 0, 0, 0, place == 0 ? 1014 - 32 : place == 1 ? 926 - 164 - 32 : place == 2 ? PW - 56 : PW - 32, 9, 0, s,
	            FN_TEXT, FN_BG);
}
