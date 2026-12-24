/* Shared on-screen question mechanism - mcpscope loader, stage L2 (task L2-B, new file).
 * Per the loader spec: protection against accidental touch, 60 s; the question is always single;
 * texts. Built both for the device and for the PC. The question rules are those that were in the loader update state machine
 * (ldr_upd.c of stage L1, upd_tick), moved here unchanged; three questions use them: loader update (ldr_upd.c),
 * ESP module firmware replacement (ldr_espq.c), app deletion (ldr_appdel.c):
 *  - the question appears only when the screen is free: finger on the screen - wait until it is lifted, and another 0.5 s (UPD_FREE_MS);
 *  - a touch started in the first second of display (UPD_IGNORE_MS) is not accepted until release;
 *  - "yes" (UPDATE / DELETE): the touch started on the button and did not leave it for 2 s in a row (UPD_HOLD_MS); if it left, the touch
 *    no longer counts;
 *  - "cancel": the touch started on the "cancel" button (after the first second) and the finger was lifted;
 *  - 60 s (UPD_ANSWER_MS) from accepting the request - no answer, same as a refusal.
 * 3.0.0: the rules above are unchanged, only the places of the keys are new: the safe key at the left, the action at the
 * right, drawn by ldr_ui.c. Which key is under the finger comes from ldr_ui_hit() through ldr_q_key(), not from (x, y) here.
 * Also here - strings for the screen (t_cat, t_dec, t_ver, t_field) and the common part of the question panel. */
#include "ldr_ui.h"

struct ask {
	u32 phase;                                 /* UPH_FREE - waiting for a free screen; UPH_SHOWN - question on screen */
	u32 t_req, t_shown, free_since;
	u32 finger_seen;                           /* finger was on the screen after the request */
	u32 free_on;                               /* free_since is valid: finger lifted */
	u32 touch;                                 /* 0 none / not accepted, 1 started on "yes", 2 on "cancel", 3 outside buttons */
	u32 hold_t, holding;                       /* holding "yes" */
	u32 last_t;                                /* time of the previous tick (rework 1 L2-S) */
	u32 forever;                               /* L4-B: no deadline - silence does not count as an answer (question 3.1a, ldr_key.c) */
};
/* Rework 1 L2-S ("update" review, touches during a long ESP command): more than ASK_GAP_MS passed between ticks - the tick
 * was held by long work (ESP_* command up to ~6...9 s, "apply"), a finger release during that time is not seen. The touch is reset:
 * hold and "cancel" count only from a new touch - two "yes" presses separated by a long command do not become
 * a 2 s hold. */
#define ASK_GAP_MS 100u

/* Rework 2 L2-S (review D-1): the time difference is signed. The question start (t_req) is set by the PC command with its own now (proto_cmd), while
 * the menu tick takes now earlier, before usb_service: t_req can be 1...2 ms later than the tick's now, and unsigned now - t_req ~ 4*10^9 removed
 * the question in the very first tick as "no answer" (and ASK_GAP_MS reset the touch). A negative difference means "not started yet". */
static int32_t ask_dt(u32 now, u32 t)
{
	return (int32_t)(now - t);
}
enum { ASK_NOTHING = 0, ASK_CONFIRMED = 1, ASK_DECLINED = 2, ASK_TIMEOUT = 3 };

static u32 ask_last_down;                      /* finger on the screen in the previous tick (one screen - one variable) */

/* The key under the finger in this tick; ldr_q_tick clears it: a tick without ldr_q_key counts as "outside the keys". */
enum { ASK_K_NONE = 0, ASK_K_OK = 1, ASK_K_NO = 2 };
static u32 ask_key;

static void ldr_q_key(u32 kind)
{
	ask_key = kind == LDR_UI_RIGHT ? ASK_K_OK : kind == LDR_UI_LEFT ? ASK_K_NO : ASK_K_NONE;
}

/* Request accepted: the question will be shown as soon as the screen is free. */
static void ask_begin(struct ask *a, u32 now)
{
	a->phase = UPH_FREE;
	a->t_req = now;
	a->t_shown = 0;
	a->finger_seen = ask_last_down;
	a->free_on = 0;
	a->free_since = 0;
	a->touch = 0;
	a->holding = 0;
	a->hold_t = 0;
	a->last_t = now;
	a->forever = 0;
}

/* One question tick (~16 ms). press / release - the finger has just touched / been lifted (by ask_last_down of the previous tick).
 * The place of the finger is ask_key; (x, y) stay in the call for the unchanged callers (ldr_upd.c).
 * -> ASK_*. After ASK_CONFIRMED, ASK_DECLINED, ASK_TIMEOUT the question is removed - the caller changes its own state. */
static int ask_step(struct ask *a, u32 now, u32 down, u32 press, u32 release, u32 x, u32 y)
{
	(void)x;
	(void)y;
	if (ask_dt(now, a->last_t) > (int32_t)ASK_GAP_MS) {
		a->touch = 0;                          /* tick delayed: a touch before the delay no longer counts */
		a->holding = 0;
		press = release = 0;
	}
	a->last_t = now;
	if (!a->forever && ask_dt(now, a->t_req) >= (int32_t)UPD_ANSWER_MS) {
		a->holding = 0;
		a->touch = 0;
		return ASK_TIMEOUT;                    /* no answer - same as a refusal */
	}
	if (a->phase == UPH_FREE) {                /* the question appears only when the screen is free */
		if (down) {
			a->finger_seen = 1;
			a->free_on = 0;
			return ASK_NOTHING;
		}
		if (a->finger_seen && !a->free_on) {
			a->free_on = 1;
			a->free_since = now;
		}
		if (a->finger_seen && now - a->free_since < UPD_FREE_MS)
			return ASK_NOTHING;
		a->phase = UPH_SHOWN;
		a->t_shown = now;
		a->touch = 0;
		a->holding = 0;
		return ASK_NOTHING;                    /* in the tick the question appears, the touch is not counted: finger lifted */
	}
	if (press) {
		if (now - a->t_shown < UPD_IGNORE_MS)
			a->touch = 0;                      /* first second: touch not accepted until release */
		else
			a->touch = ask_key == ASK_K_OK ? 1 : ask_key == ASK_K_NO ? 2 : 3;
		a->holding = 0;
	}
	if (down && a->touch == 1) {
		if (ask_key != ASK_K_OK) {
			a->touch = 0;                      /* left the button - countdown reset, the touch no longer counts */
			a->holding = 0;
		} else if (!a->holding) {
			a->holding = 1;
			a->hold_t = now;
		} else if (now - a->hold_t >= UPD_HOLD_MS) {
			a->holding = 0;
			a->touch = 0;
			return ASK_CONFIRMED;              /* Usl-4: operator confirmed */
		}
	}
	if (release) {
		int no = a->touch == 2;
		a->touch = 0;
		a->holding = 0;
		if (no)
			return ASK_DECLINED;
	}
	return ASK_NOTHING;
}

/* How many seconds are left to answer (for the screen and STAT). */
static u32 ask_left_s(const struct ask *a, u32 now)
{
	int32_t e = ask_dt(now, a->t_req);

	if (e < 0)
		e = 0;                                 /* question started "later" than the tick's now (D-1) - all the time is left */
	return e < (int32_t)UPD_ANSWER_MS ? (UPD_ANSWER_MS - (u32)e + 999u) / 1000u : 0;
}

/* ---- strings for the screen (from loader.c L1, unchanged) ---- */
static char *t_cat(char *d, const char *s, char *end)
{
	while (*s && d + 1 < end)
		*d++ = *s++;
	*d = 0;
	return d;
}

static char *t_dec(char *d, u32 v, char *end)
{
	char tmp[12];
	int n = 0;

	do
		tmp[n++] = (char)('0' + v % 10);
	while ((v /= 10) && n < 11);
	while (n && d + 1 < end)
		*d++ = tmp[--n];
	*d = 0;
	return d;
}

static char *t_ver(char *d, u32 v, char *end)
{
	d = t_dec(d, v >> 24, end);
	d = t_cat(d, ".", end);
	d = t_dec(d, (v >> 16) & 0xff, end);
	d = t_cat(d, ".", end);
	return t_dec(d, v & 0xffff, end);
}

/* A field from foreign data (DSU1 versions +76/+108, APP.INF fields) - no longer than n bytes, up to the first zero; non-printable bytes
 * (< 0x20, >= 0x7F) - "?" (per the loader spec, screen texts; as the ESP module does for JSON, upd_logic.c safe). */
static char *t_field(char *d, const char *s, u32 n, char *end)
{
	u32 i;

	for (i = 0; i < n && s[i] && d + 1 < end; i++) {
		u8 c = (u8)s[i];
		*d++ = c >= 0x20 && c < 0x7F ? (char)c : '?';
	}
	*d = 0;
	return d;
}

/* ---- the question panel (ldr_ui.h ldr_ui_ask), common part of the four questions ----
 * The strings of the shown question; one question at a time, one set of buffers. */
static struct {
	char title[80], body[224], line[64], val[2][56], warn[128];
} qs;

static void q_ui_panel(ldr_ui_state *s, const char *title)
{
	volatile u8 *b = (volatile u8 *)&s->ask;       /* no memset in the loader */
	u32 i;

	for (i = 0; i < sizeof s->ask; i++)
		b[i] = 0;
	s->msg = 0;
	s->panel = LDR_UI_PANEL_ASK;
	s->ask.title = title;
}

/* The confirmed action is in progress. warn = 0: no warning. */
static void q_ui_work(ldr_ui_state *s, const char *title, const char *warn)
{
	q_ui_panel(s, title);
	s->ask.warn = warn;
	s->ask.warn_kind = LDR_UI_WARN;
}

/* The question waits for a free screen: only a sentence in the message field. -> 1 - yes. */
static int q_ui_wait(ldr_ui_state *s, const struct ask *a, const char *text, u32 kind)
{
	if (a->phase != UPH_FREE)
		return 0;
	s->panel = LDR_UI_PANEL_NONE;
	s->msg = text;
	s->msg_kind = (u8)kind;
	return 1;
}

/* The question itself: safe key at the left (a touch), action at the right (hold), countdown unless it waits forever. */
static void q_ui_ask(ldr_ui_state *s, const struct ask *a, u32 now, const char *title, const char *left, const char *right)
{
	q_ui_panel(s, title);
	s->ask.left = left;
	s->ask.right = right;
	s->ask.warn_kind = LDR_UI_WARN;
	s->ask.dead = now - a->t_shown < UPD_IGNORE_MS;
	if (a->holding) {
		u32 h = now - a->hold_t;
		s->ask.held = (u16)(h >= UPD_HOLD_MS ? 1000u : h * 1000u / UPD_HOLD_MS + (h < UPD_HOLD_MS / 1000u));
	}
	if (!a->forever) {
		s->ask.has_secs = 1;
		s->ask.secs = (u8)ask_left_s(a, now);
	}
}

/* "Asked from the PC over USB." -> the end of the text, for more sentences. */
static char *q_asked(u32 channel, char *e)
{
	return t_cat(qs.body, channel == CH_WIFI ? "Asked from the PC over Wi-Fi." : "Asked from the PC over USB.", e);
}
