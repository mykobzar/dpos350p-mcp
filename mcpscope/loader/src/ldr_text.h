/* Screen texts and questions of loader 3.0.0: what ldr_ui.* shows, chosen from the state of the loader.
 * The texts for the PC (al_msg, r->text, GET_STATUS) are separate and unchanged: no function here reads or writes them.
 * All functions are static (loader.c is one unit); the implementation is
 * ldr_text.c, included after ldr_apps.c / ldr_apps_dev.c / ldr_stockpatch_dev.c / ldr_esp.c and before the menu.
 * This header: include it after ldr_ask.c and before ldr_espq.c, ldr_appdel.c, ldr_key.c.
 *
 * One menu tick (loader.c run_menu):
 *     down = finger on the screen;
 *     ldr_q_key(down ? ldr_ui_hit(&s, cx, cy).kind : LDR_UI_NONE);     s = the state drawn last, (cx, cy) = the point NOW
 *     confirmed = ldr_q_tick(now, down, cx, cy);
 *     if (ldr_note_poll())  menu_rescan();                             outcome of a question: becomes the message
 *     ... menu touch only when !ldr_q_busy() && !confirmed ...
 *     fill s (tiles, header); s.msg = 0; s.held_msg = s.held_key = 0; s.panel = NONE or INFO;
 *     if (!ldr_q_ui(&s, now))  ldr_note_ui(&s);
 *     ldr_ui_draw(&s);
 * All strings put into the state are static buffers here: valid until the next call of the same function. */
#ifndef LDR_TEXT_H
#define LDR_TEXT_H
#include "ldr_ui.h"

struct app_info;                               /* ldr_apps.h */

/* ---- questions ---- */

/* The key under the finger in this tick (LDR_UI_LEFT, LDR_UI_RIGHT; everything else counts as "outside the keys"). To be called in
 * every tick before ldr_q_tick, with the point where the finger is now (not where it was pressed): the hold of 2 s is broken when the
 * finger leaves the key. ldr_q_tick uses it once and forgets it: a missing call can never confirm or cancel anything. */
static void ldr_q_key(u32 kind);

/* Fills the question, work or "power is held" part of the state.
 *  - a question or its work is on: s->panel = LDR_UI_PANEL_ASK and s->ask, or (waiting for the finger to be lifted) s->msg with
 *    panel NONE; returns 1. The menu does not work then (ldr_q_busy); the caller draws no other message and starts nothing;
 *  - the module keeps the power on and no question is shown: s->held_msg and s->held_key; returns 0. An open "i" panel stays;
 *  - otherwise nothing is touched; returns 0. */
static int ldr_q_ui(ldr_ui_state *s, u32 now);

/* The held line has its key "Power off": touch it (LDR_UI_POWER_OFF, one touch) -> ldr_key_off_tap() (ldr_key.c, as in 2.6.0).
 * While a confirmed "Retry" waits for its start (ldr_key_retry_pending()) ldr_q_ui returns 1 with no panel and no message: the
 * accepted view is the tile of that app as it starts (s->starting), which the caller sets. */

/* ---- outcome: the message field ---- */

/* The place of a refusal or outcome. {name} is the name given by ldr_note_start / ldr_note_name, {d} by ldr_note_design.
 * "_NB": the power button does not work now (the caller has just set al_lock_pending). */
enum {
	LN_NONE = 0,
	/* start refused by the state of the loader */
	LN_LOCK_PENDING,                           /* al_lock_pending: apps_precheck, menu_start and apps_cmd for "Standard" */
	LN_KEY_HELD,                               /* the module keeps the power on: "Standard" (screen, PC), an app without a design */
	/* the folder */
	LN_NO_APP, LN_DAMAGED, LN_NO_INF, LN_NOT_APP,     /* apps_precheck; LN_DAMAGED also for a->reason (AL_FW) and every AL_SP_ROW,
	                                                     AL_SP_RESULT */
	LN_NO_KIND,                                /* al_select: both texts */
	LN_DESIGN_MISSING, LN_DESIGN_DAMAGED,      /* al_select: DS_MISSING / others; apps_launch_do likewise */
	/* battery */
	LN_BATT_UNKNOWN,                           /* al_batt_ok, sp_launch */
	LN_BATT_LOW,                               /* via ldr_note_batt() */
	/* loading the FPGA design (al_load_design), in the order of the code */
	LN_ESP_ABSENT,                             /* "ESP does not answer" */
	LN_ESP_SILENT,                             /* silent in the transfer, no answer to ARM */
	LN_ESP_REFUSED, LN_ESP_REFUSED_NB,         /* al_esp_fail of transfer, image check, arm, LOAD */
	LN_FPGA_UNKNOWN,                           /* AK_UNKNOWN */
	LN_LOCK_SET, LN_LOCK_SET_NB,               /* lock 0x6C not read back */
	LN_LOAD_SILENT, LN_LOAD_SILENT_NB,         /* no answer to LOAD; _NB when locked */
	LN_ESP_BUSY, LN_ESP_BUSY_NB,
	LN_LOAD_TIME, LN_LOAD_TIME_NB,             /* the load did not end; _NB when locked */
	LN_FPGA_FAILED,                            /* via ldr_note_fpga(stock) */
	LN_FPGA_FAILED_NB,
	/* after the load */
	LN_IDENT, LN_IDENT_NB,                     /* the design is not the expected one; _NB when al_unlock() < 0 (cd < 0) */
	LN_LOCK_NOT_CLEARED,
	LN_CAL_READ, LN_CAL_NEEDED,
	LN_APP_ENDED,
	/* factory mods (ldr_stockpatch.c) */
	LN_SP_DESIGN, LN_SP_ISO, LN_SP_DISK, LN_SP_STATE, LN_SP_NOR, LN_SP_BASE, LN_SP_BACK,
	/* without an app */
	LN_UNLOCKED,                               /* apps_lock_poll: the power button works again */
	LN_KEY_RELEASED,                           /* al_key_sync: the load had failed, the module let the power key go */
	LN_LOWBATT_FAILED,                         /* lb_shutdown_if_empty: the instrument did not turn off */
	LN_PLACES                                  /* the outcomes of the questions follow, set by ldr_note_poll() */
};

/* A start begins, from the screen or from the PC: the old message goes away, {name} = dir until ldr_note_name(). dl = length.
 * Called where al_msg is cleared (apps_precheck), and with "Standard" before its two refusals. */
static void ldr_note_start(const char *dir, u32 dl);
static void ldr_note_name(const char *name);       /* the folder was found: its name= ("" keeps the folder name) */
static void ldr_note_design(const char *kind);     /* the FPGA design that is being loaded */

static void ldr_note(u32 place);                   /* LN_*: the message from now on; next to every al_fail(). LN_NONE: none */
static void ldr_note_batt(u32 need, u32 have);     /* LN_BATT_LOW; both in percent */
static void ldr_note_fpga(u32 stock);              /* LN_FPGA_FAILED; stock = al_rep[AR_STOCK] */

/* Once per tick after ldr_q_tick: the end of a question (loader update, module update, delete) becomes the message; also the
 * release of the power key without a check. Returns 1 when files were deleted (or may have been): read /apps again. */
static int ldr_note_poll(void);

/* Puts the last outcome into s->msg / s->msg_kind; returns 1 when there is one (s is not touched otherwise). While the question
 * about a failed start is shown, or "Power off" can be touched for it, the reason of that start is not shown again. */
static int ldr_note_ui(ldr_ui_state *s);
static void ldr_note_close(void);                  /* the message field was touched (LDR_UI_CLOSE) */
static const char *ldr_note_who(void);             /* {name} of the last start (ldr_key.c takes it for its question) */

/* ---- tiles ---- */

struct ldr_blocked {
	const char *reason;                        /* the words on the tile (ldr_ui_tile.reason) */
	const char *text;                          /* the sentence: "i" panel (info.block), message after a touch */
	u32 kind;                                  /* LDR_UI_WARN / LDR_UI_ERROR */
};
/* Why this item cannot start. a = 0: "Standard" (never blocked here). esp_absent: ldr_esp_seen(now) == ES_SEEN_ABSENT; batt: level
 * 0..10 (ldr_batt_level_cached()). Returns 0: can start. b->text is built only for the asked item: one buffer, valid until the next
 * call. */
static int ldr_blocked_ui(const struct app_info *a, u32 esp_absent, u32 batt, struct ldr_blocked *b);
/* A blocked tile was touched: its sentence becomes the message. Returns 0 when the item is not blocked (any more). */
static int ldr_note_blocked(const struct app_info *a, u32 esp_absent, u32 batt);

/* ---- battery empty (lb_shutdown_if_empty) ---- */
static void ldr_lowbatt_key(u32 on);               /* every tick: lb_decide() == LBD_KEY; the held line then says "Battery empty" */
static void ldr_lowbatt_ui(ldr_ui_state *s);       /* LBD_OFF: the panel shown for 3 s before the instrument turns off */

#endif
