/* Screens of loader 3.0.0: drawing and hit test from one plain description of the state.
 * No device reads here and no sentences chosen here: the caller fills ldr_ui_state; only the fixed labels of the design
 * ("Loader", "PC", "No module", "Module starts", "Loading", "Starting", "Type", "Version", "FPGA design",
 * "Extra data", "Back", "Start", "i", "No description", "No answer cancels in") are in the module.
 *
 * Use: zero a ldr_ui_state (every "none" is 0), fill it, call ldr_ui_draw() after each change; when it returns non-zero,
 * show the back buffer. Strings, icons and the about text are only pointed to and must stay unchanged during the call.
 * The content is compared by value from call to call, so the same buffer with new content is redrawn. */
#ifndef LDR_UI_H
#define LDR_UI_H
#include <stdint.h>

#define LDR_UI_TILES       8                      /* one page */
#define LDR_UI_ICON_BYTES  4608                   /* 96 x 96, 4 bits, coverage 0..15, left pixel in the high nibble */
#define LDR_UI_ABOUT_MAX   4096                   /* bytes of the about text that are shown */
#define LDR_UI_CANCEL_PX   20                     /* a touch that moves further does not start */

enum { LDR_UI_MARK_MOD = 1, LDR_UI_MARK_APP = 2, LDR_UI_MARK_FPGA = 4, LDR_UI_MARK_DATA = 8 };
enum { LDR_UI_MODULE_OK, LDR_UI_MODULE_STARTING, LDR_UI_MODULE_ABSENT };
enum { LDR_UI_INFO_MSG, LDR_UI_WARN, LDR_UI_ERROR };                 /* neutral (grey), orange, red */
enum { LDR_UI_P_WAIT, LDR_UI_P_LOAD, LDR_UI_P_GO,                    /* "Module starts" + seconds, "Loading" + percent, "Starting" */
       LDR_UI_P_LOADING, LDR_UI_P_BUSY };                            /* D2: "Loading", "Module busy", without a number */
enum { LDR_UI_PANEL_NONE, LDR_UI_PANEL_INFO, LDR_UI_PANEL_ASK };

/* What a point of the screen means; also what is drawn as pressed (ldr_ui_state.press). */
enum {
	LDR_UI_NONE, LDR_UI_TILE, LDR_UI_CORNER /* "i" */, LDR_UI_PREV, LDR_UI_NEXT, LDR_UI_BACK, LDR_UI_START,
	LDR_UI_ABOUT /* the text to move with the finger */, LDR_UI_CLOSE /* closes the message field */,
	LDR_UI_LEFT, LDR_UI_RIGHT /* question keys: safe one, hold one */, LDR_UI_POWER_OFF
};
typedef struct { uint8_t kind, index; } ldr_ui_hit_t;                /* index: tile 0..7 for TILE and CORNER, else 0 */

typedef struct {
	const char *name;                /* word for word; cut with "..." when wider than its place */
	const char *text;                /* 0: "No description" */
	const char *reason;              /* not 0: cannot start; the tile is dimmed and shows these words */
	const uint8_t *icon;             /* LDR_UI_ICON_BYTES; 0: the built-in "no icon" */
	uint8_t color;                   /* 0..7: FN_APP0..FN_APP7 */
	uint8_t marks;                   /* LDR_UI_MARK_* */
} ldr_ui_tile;

typedef struct {
	ldr_ui_tile item;                /* name, text, icon, color of the item (marks and reason are not drawn) */
	const char *type, *version, *design;   /* values of the rows; 0: the row value is empty */
	const char *data;                /* 0: no "Extra data" row */
	const char *block;               /* not 0: the sentence why it cannot start; there is no Start key then */
	uint8_t block_kind;              /* LDR_UI_WARN, LDR_UI_ERROR */
	const char *about;               /* 0: none. ASCII, empty line = new paragraph; need not end with 0 */
	uint16_t about_len;
	uint16_t about_first;            /* first line shown; limited to the last page */
} ldr_ui_info;

typedef struct {
	const char *title;
	const char *body;                /* wrapped, second colour */
	const char *line;                /* one unwrapped line in the first colour (a file name, the last failure) */
	const char *label[2], *value[2]; /* rows; label 0: no row */
	const char *warn;                /* warning field, at most two lines */
	uint8_t warn_kind;
	const char *left, *right;        /* key labels; left 0: no keys */
	uint8_t has_secs, secs;          /* "No answer cancels in NN s" */
	uint8_t dead;                    /* first second: key words grey */
	uint16_t held;                   /* 0: not held; 1..1000: part of the hold time done */
} ldr_ui_ask;

typedef struct {
	const char *version;             /* of the loader, in the header */
	uint8_t bat;                     /* percent; red under 20 */
	uint8_t module;                  /* LDR_UI_MODULE_* */
	uint8_t pc;                      /* a PC is connected */
	uint8_t n_tiles;                 /* tiles of this page, 0..8 */
	uint8_t page, pages;             /* page 0..pages-1; pages 0 or 1: no page keys */
	ldr_ui_tile tile[LDR_UI_TILES];
	ldr_ui_hit_t press;              /* TILE, PREV, NEXT, BACK, START: drawn pressed; NONE: nothing */
	uint8_t starting;                /* 0: none, else 1 + index of the tile that is starting; the others are dimmed */
	uint8_t prog_mode;               /* LDR_UI_P_* */
	uint16_t prog;                   /* bar 0..1000 */
	uint8_t secs;                    /* LDR_UI_P_WAIT */
	const char *msg;                 /* message field at the top edge, closed by a touch */
	uint8_t msg_kind;
	const char *held_msg;            /* the line that stays while the module keeps the power on */
	const char *held_key;            /* 0: no key, else its label ("Power off") */
	uint8_t panel;                   /* LDR_UI_PANEL_* */
	ldr_ui_info info;
	ldr_ui_ask ask;
} ldr_ui_state;

extern const uint8_t ldr_ui_icon_standard[LDR_UI_ICON_BYTES];        /* built-in "Standard" entry */

/* Composes into the back frame buffer: the whole frame the first time and after ldr_ui_invalidate(), else what changed.
 * Returns the number of pixels written (0: nothing changed). */
uint32_t ldr_ui_draw(const ldr_ui_state *s);
/* Someone else wrote to the back frame buffer: the next ldr_ui_draw() is a whole frame. */
void ldr_ui_invalidate(void);
/* The meaning of the point (x, y) on the screen that ldr_ui_draw(s) shows. */
ldr_ui_hit_t ldr_ui_hit(const ldr_ui_state *s, int x, int y);
/* Lines of the about text of s->info and how many of them are shown (both 0 without a text): for moving it. */
void ldr_ui_about(const ldr_ui_state *s, int *lines, int *shown);

#endif
