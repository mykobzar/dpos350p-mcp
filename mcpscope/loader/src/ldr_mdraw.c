/* Loader menu, 3.0.0: the list of items, the pages, the touch, the state given to the screen module (ldr_ui.h) and one
 * tick of all this. The pictures are drawn by ldr_ui.c with the FNIRSI style kit; the stock fonts and the stock drawing routines are not
 * used here (2.6.0: rows with a second touch within 3 s, a list moved by the finger — replaced).
 * A touch only sets m_go (or opens and closes panels, pages and messages); the start itself is done in menu_step, case MA_GO, behind
 * the gates of ldr_menu.c.
 * The same code runs on the PC (host/menu_host.c, tests/test_menu_ui.py).
 *
 * The including file provides: MD_USB_CONNECTED(), MD_NOW() (milliseconds, now), MD_PRESENT() (back buffer to the screen),
 * ldr_batt_level_cached(), LDR_VERSION; ldr_apps.c, ldr_key.c, ldr_esp.c, ldr_ask.c (t_*), ldr_q.c, ldr_text.c, ldr_menu.c. */
#include "ldr_ui.h"

typedef char md_boot_wait_same[ES_BOOT_WAIT_MS == AE_BOOT_WAIT_MS ? 1 : -1];
typedef char md_icon_size_same[APP_ICON96_BYTES == LDR_UI_ICON_BYTES ? 1 : -1];
typedef char md_about_size_same[APP_ABOUT_MAX <= LDR_UI_ABOUT_MAX ? 1 : -1];

#define MT_LONG_MS   800u                /* a touch this long on a tile opens its "i" panel */
#define MT_SWIPE_PX  80                  /* a move to the side at least this far turns the page */
#define MT_ABOUT_PX  24                  /* line pitch of the panel text */
#define MT_UP_MS     60u                 /* no finger for this long, seen at least twice: the next touch counts */
#define MT_REL_MS    20u                 /* a release: no finger in two looks or more, the first at least this long ago */
#define MT_GAP_MS    100u                /* the loop did not look at the finger for longer than this: the old state is not trusted */

/* ---- state ---- */
static u8 m_item[APPS_MAX + 1];          /* 0 — factory mode; k + 1 — apps[k] */
static u32 m_n, m_page;
static int m_go = -1;                    /* the item whose start waits for menu_nor_action (MA_GO) */
static u32 m_scans;                      /* which scan the menu was built from (apps_menu_need) */
static u32 m_list;                       /* CRC of the folder names in the order of m_item: which list this is */
static int m_info = -1;                  /* the item of the open "i" panel */
static char m_info_dir[APP_FNAME_MAX + 1];
static const char *m_about;              /* text of that panel (ldr_apps.c app_about) or 0 */
static u32 m_about_len, m_about_first;
static struct {                          /* a start under way (between menu_start_on and menu_start_off) */
	u32 on, mode, part, secs;            /* mode LDR_UI_P_*, part in percent */
	char dir[APP_FNAME_MAX + 1];
} m_st;
static ldr_ui_state ui;                  /* what is on the screen now */
static u32 ui_list, ui_sig;              /* m_list it was filled from; what it shows (menu_sig) */

enum { MT_LOCKED = 0, MT_IDLE, MT_DOWN };
static struct {
	u32 st, up_n, t_up, t0, t_end, moved, about0;
	int x0, y0, x, y;
	ldr_ui_hit_t hit;
} mt;

/* From now on nothing the finger does counts, until it was lifted (and seen lifted for MT_UP_MS). Called whenever something new appears
 * on the screen: the menu, a page, a panel, a message, a question, another list; and after every action of a touch. */
static void menu_touch_lock(void)
{
	mt.st = MT_LOCKED;
	mt.up_n = 0;
}

/* ---- list ---- */
static const struct app_info *menu_app(int k) { return k > 0 && k < (int)m_n ? &apps[m_item[k] - 1] : 0; }

static int menu_find(const char *dir)
{
	u32 k;

	for (k = 1; k < m_n; k++)
		if (!a_cmp(apps[m_item[k] - 1].dir, dir))
			return (int)k;
	return -1;
}

static void menu_build(void)
{
	u32 i;

	m_scans = apps_scans;
	m_n = 0;
	m_item[m_n++] = 0;
	m_list = 0xffffffffu;
	for (i = 0; i < n_apps; i++)
		if (apps_in_menu(app_order[i])) {
			const char *d = apps[app_order[i]].dir;
			m_item[m_n++] = (u8)(app_order[i] + 1);
			m_list = crc_update(m_list, (const u8 *)d, a_len(d) + 1u);
		}
	if (m_page * LDR_UI_TILES >= m_n)
		m_page = (m_n - 1u) / LDR_UI_TILES;
	if (m_info > 0)
		m_info = menu_find(m_info_dir);          /* the folder of the open panel is gone: the panel closes */
	m_go = -1;                                   /* the menu was rebuilt — the item number may have changed */
}

static void menu_rescan(void)
{
	apps_scan();
	apps_dirty = 0;
	menu_build();
}

/* ---- the state of the screen ---- */
static void menu_design(const struct app_info *a, char *d, char *e)
{
	d[0] = 0;
	if (a->dflt < a->n_designs) {
		d = t_cat(d, a->d[a->dflt].kind, e);
		if (a->n_designs > 1)
			t_dec(t_cat(d, " +", e), a->n_designs - 1u, e);
	}
}

/* The kind is not known: APP.INF is missing or was not read to its end. */
static int menu_unknown(const struct app_info *a)
{
	return a->state == AS_NO_INF || (a->state == AS_DAMAGED && a_pre(a->reason, "APP.INF"));
}

static int menu_blocked(int k, u32 now, struct ldr_blocked *b)
{
	return ldr_blocked_ui(menu_app(k), ldr_esp_seen(now) == ES_SEEN_ABSENT, ldr_batt_level_cached(), b);
}

static void menu_tile(int k, u32 now, ldr_ui_tile *t)
{
	const struct app_info *a = menu_app(k);
	struct ldr_blocked b;

	t->reason = 0;
	if (!a) {
		t->name = "Standard";
		t->text = "Factory oscilloscope firmware, unchanged";
		t->icon = ldr_ui_icon_standard;
		t->color = 1;
		t->marks = 0;
		return;
	}
	t->name = a->name[0] ? a->name : a->dir;
	t->text = a->text[0] ? a->text : 0;
	t->icon = a->has_icon96 ? app_icon96[a - apps] : 0;
	t->color = a->color;
	t->marks = 0;
	if (!menu_unknown(a))
		t->marks = (u8)((a->flags & AF_STOCK_PATCH ? LDR_UI_MARK_MOD : a->n_designs ? LDR_UI_MARK_APP | LDR_UI_MARK_FPGA
		                : LDR_UI_MARK_APP) | (a->data[0] ? LDR_UI_MARK_DATA : 0));
	if (menu_blocked(k, now, &b))
		t->reason = b.reason;
}

static void menu_info_fill(u32 now)
{
	static char design[APP_KIND_MAX + 16];
	const struct app_info *a = menu_app(m_info);
	ldr_ui_info *p = &ui.info;
	struct ldr_blocked b;

	menu_tile(m_info, now, &p->item);
	if (!a) {
		p->type = "Factory";
		p->version = "Built in";
		p->design = "Factory";
	} else {
		menu_design(a, design, design + sizeof design);
		p->type = menu_unknown(a) ? "Unknown" : a->flags & AF_STOCK_PATCH ? "Factory mod" : a->n_designs ? "FPGA app" : "App";
		p->version = a->version[0] ? a->version : "-";
		p->design = menu_unknown(a) ? "-" : design[0] ? design : "Factory";
		p->data = a->data[0] ? a->data : 0;
	}
	if (menu_blocked(m_info, now, &b)) {         /* last: the text is one buffer for all items */
		p->block = b.text;
		p->block_kind = (u8)b.kind;
	}
	p->about = m_about;
	p->about_len = (u16)m_about_len;
	p->about_first = (u16)m_about_first;
}

/* The item that is starting or waits for its start, or −1. */
static int menu_starting(void)
{
	return m_st.on ? menu_find(m_st.dir) : al_std_request ? 0 : al_pend.on ? menu_find(al_pend.dir)
	     : ldr_key_retry_pending() ? menu_find(kh.dir) : m_go;
}

static u32 sig_str(u32 c, const char *s)
{
	return s ? crc_update(c, (const u8 *)s, a_len(s) + 1u) : crc_update(c, (const u8 *)"\1", 1);
}

/* What a touch can mean on this screen: another value — something appeared or went away. */
static u32 menu_sig(void)
{
	u32 w[4];

	w[0] = m_list;
	w[1] = m_page;
	w[2] = ui.panel;
	w[3] = (u32)m_info;
	return sig_str(sig_str(sig_str(crc_update(0xffffffffu, (const u8 *)w, sizeof w), ui.msg), ui.held_msg), ui.held_key);
}

static int hit_same(ldr_ui_hit_t a, ldr_ui_hit_t b) { return a.kind == b.kind && a.index == b.index; }

/* Fills ui from the state of the loader and draws what changed. */
static void menu_draw(u32 now)
{
	u32 i, es_st = ldr_esp_seen(now), sig;
	static char ver[16];
	int st = menu_starting();

	for (i = 0; i < sizeof ui; i++)
		((u8 *)&ui)[i] = 0;
	if (st >= 0) {
		m_page = (u32)st / LDR_UI_TILES;
		m_info = -1;
	}
	t_ver(ver, LDR_VERSION, ver + sizeof ver);
	ui.version = ver;
	i = ldr_batt_level_cached();
	ui.bat = (u8)(i > 10 ? 0 : i * 10u);
	ui.module = es_st == ES_SEEN_OK ? LDR_UI_MODULE_OK : es_st == ES_SEEN_ABSENT ? LDR_UI_MODULE_ABSENT : LDR_UI_MODULE_STARTING;
	ui.pc = MD_USB_CONNECTED() ? 1 : 0;
	ui.page = (u8)m_page;
	ui.pages = (u8)((m_n + LDR_UI_TILES - 1u) / LDR_UI_TILES);
	for (i = 0; i < LDR_UI_TILES && m_page * LDR_UI_TILES + i < m_n; i++)
		menu_tile((int)(m_page * LDR_UI_TILES + i), now, &ui.tile[i]);
	ui.n_tiles = (u8)i;
	if (st >= 0) {
		i = (u32)st % LDR_UI_TILES;
		ui.tile[i].reason = 0;
		ui.starting = (u8)(i + 1u);
		ui.prog_mode = (u8)(m_st.on ? m_st.mode : LDR_UI_P_GO);
		ui.prog = (u16)(m_st.on ? m_st.part * 10u : 1000u);
		ui.secs = (u8)m_st.secs;
	}
	if (m_info >= 0) {
		ui.panel = LDR_UI_PANEL_INFO;
		menu_info_fill(now);
	}
	if (!ldr_q_ui(&ui, now))
		ldr_note_ui(&ui);
	ui_list = m_list;
	sig = menu_sig();
	if (sig != ui_sig) {                         /* a finger that is down now, or comes down before it was up, does nothing */
		ui_sig = sig;
		menu_touch_lock();
	}
	if (mt.st == MT_DOWN && !mt.moved && (mt.hit.kind == LDR_UI_TILE || mt.hit.kind == LDR_UI_PREV || mt.hit.kind == LDR_UI_NEXT ||
	    mt.hit.kind == LDR_UI_BACK || mt.hit.kind == LDR_UI_START) && hit_same(mt.hit, ldr_ui_hit(&ui, mt.x, mt.y)))
		ui.press = mt.hit;
	if (ldr_ui_draw(&ui))
		MD_PRESENT();
	mt.t_end = MD_NOW();
}

/* ---- progress of a start ---- */
/* From here to menu_start_off the tile of this folder shows the progress, whatever apps_scan does to the list. */
static void menu_start_on(const char *dir)
{
	a_copy(m_st.dir, dir, a_len(dir), sizeof m_st.dir);
	m_st.on = 1;
	m_st.mode = LDR_UI_P_GO;
	m_st.part = 100;
	m_st.secs = 0;
	m_go = -1;
}

static void menu_start_off(void)
{
	m_st.on = 0;
	menu_touch_lock();
}

/* mode LDR_UI_P_*, part 0…1000, secs — left (LDR_UI_P_WAIT). Draws only when a shown number changed. */
static void menu_prog(u32 mode, u32 part, u32 secs)
{
	if (part > 1000u)
		part = 1000u;
	part /= 10u;
	if (!m_st.on || (mode == m_st.mode && part == m_st.part && secs == m_st.secs))
		return;
	m_st.mode = mode;
	m_st.part = part;
	m_st.secs = secs;
	if (m_scans != apps_scans)                   /* apps_precheck read /apps again: the item numbers may be others */
		menu_build();
	menu_draw(MD_NOW());
}

/* ---- touch ---- */
static void menu_info_open(int k)
{
	const struct app_info *a = menu_app(k);

	if (k < 0 || k >= (int)m_n)
		return;
	m_info = k;
	m_info_dir[0] = 0;
	m_about = 0;
	if (a) {
		a_copy(m_info_dir, a->dir, a_len(a->dir), sizeof m_info_dir);
		m_about = apps_about((u32)(a - apps));
	}
	m_about_len = m_about ? a_len(m_about) : 0;
	m_about_first = 0;
}

static void menu_page_to(int p)
{
	if (p >= 0 && (u32)p * LDR_UI_TILES < m_n)
		m_page = (u32)p;
}

/* A touch asked for the start of item k: only noted (m_go); the start — menu_step MA_GO. A blocked item: its sentence as the message. */
static void menu_want(int k, u32 now)
{
	if (k < 0 || k >= (int)m_n)
		return;
	if (ldr_note_blocked(menu_app(k), ldr_esp_seen(now) == ES_SEEN_ABSENT, ldr_batt_level_cached()))
		return;
	m_go = k;
}

/* The finger was lifted without having moved, on the same thing it came down on. */
static void menu_tapped(ldr_ui_hit_t h, u32 now)
{
	int k = (int)(m_page * LDR_UI_TILES + h.index);

	switch (h.kind) {
	case LDR_UI_TILE:
		menu_want(k, now);
		break;
	case LDR_UI_CORNER:
		menu_info_open(k);
		break;
	case LDR_UI_PREV:
		menu_page_to((int)m_page - 1);
		break;
	case LDR_UI_NEXT:
		menu_page_to((int)m_page + 1);
		break;
	case LDR_UI_BACK:
		m_info = -1;
		break;
	case LDR_UI_START:
		menu_want(m_info, now);
		m_info = -1;
		break;
	case LDR_UI_CLOSE:
		ldr_note_close();
		break;
	case LDR_UI_POWER_OFF:
		ldr_key_off_tap();                       /* the decision of the person at the device (ldr_key.c) */
		break;
	}
}

/* One look at the finger. off — the menu does not work now: a question, or an action waits (one touch never starts two things). */
static void menu_touch(u32 now, u32 down, int x, int y, int off)
{
	int dx, dy;

	if (off || m_list != ui_list || now - mt.t_end > MT_GAP_MS)
		menu_touch_lock();
	if (mt.st == MT_LOCKED) {
		if (down) {
			mt.up_n = 0;
			return;
		}
		if (!mt.up_n++)
			mt.t_up = now;
		if (mt.up_n >= 2 && now - mt.t_up >= MT_UP_MS && !off)
			mt.st = MT_IDLE;
		return;
	}
	if (mt.st == MT_IDLE) {
		if (!down)
			return;
		mt.st = MT_DOWN;
		mt.hit = ldr_ui_hit(&ui, x, y);
		mt.x = mt.x0 = x;
		mt.y = mt.y0 = y;
		mt.t0 = now;
		mt.up_n = 0;
		mt.moved = 0;
		mt.about0 = m_about_first;
		return;
	}
	if (down) {
		mt.up_n = 0;
		mt.x = x;
		mt.y = y;
	} else {
		/* The panel is read at most once per 16 ms and may lose a resting finger for one reading, and two looks may be one reading:
		 * until the finger is gone for certain nothing starts, nothing is locked, the long press waits for a look with the finger. */
		if (!mt.up_n++)
			mt.t_up = now;
		if (mt.up_n < 2 || now - mt.t_up < MT_REL_MS)
			return;
	}
	dx = mt.x - mt.x0;
	dy = mt.y - mt.y0;
	if (dx * dx + dy * dy >= LDR_UI_CANCEL_PX * LDR_UI_CANCEL_PX)
		mt.moved = 1;                            /* for good: coming back does not make it a tap again */
	if (down) {
		if (mt.hit.kind == LDR_UI_ABOUT && m_info >= 0) {
			int lines, shown, f = (int)mt.about0 - dy / MT_ABOUT_PX;
			ldr_ui_about(&ui, &lines, &shown);
			if (f > lines - shown)
				f = lines - shown;
			m_about_first = (u32)(f < 0 ? 0 : f);
		} else if (!mt.moved && (mt.hit.kind == LDR_UI_TILE || mt.hit.kind == LDR_UI_CORNER) && now - mt.t0 >= MT_LONG_MS) {
			menu_info_open((int)(m_page * LDR_UI_TILES + mt.hit.index));
			menu_touch_lock();
		}
		return;
	}
	if (!mt.moved) {
		if (hit_same(mt.hit, ldr_ui_hit(&ui, mt.x, mt.y)))
			menu_tapped(mt.hit, now);
	} else if (m_info < 0 && (mt.hit.kind == LDR_UI_TILE || mt.hit.kind == LDR_UI_CORNER || mt.hit.kind == LDR_UI_NONE)) {
		if (dx <= -MT_SWIPE_PX && -dx > 2 * (dy < 0 ? -dy : dy))
			menu_page_to((int)m_page + 1);
		if (dx >= MT_SWIPE_PX && dx > 2 * (dy < 0 ? -dy : dy))
			menu_page_to((int)m_page - 1);
	}
	menu_touch_lock();
}

/* ---- one tick of the screen: finger, questions, messages, drawing ---- */
static void menu_ui_tick(u32 now, u32 down, u32 x, u32 y)
{
	int confirmed;

	ldr_q_key(down ? ldr_ui_hit(&ui, (int)x, (int)y).kind : LDR_UI_NONE);
	confirmed = ldr_q_tick(now, down, x, y);     /* all questions, shared tick */
	if (ldr_note_poll())
		menu_rescan();                           /* there may be fewer folders now */
	al_key_sync();                               /* L4-B: the record was removed — the refusal text is not "KEY HELD" */
	menu_touch(MD_NOW(), down, (int)x, (int)y, ldr_q_busy() || confirmed || menu_nor_waiting(m_go));
	menu_draw(now);
}

/* Entry into the menu: the screen belongs to somebody else until now, and the finger may be on it. */
static void menu_ui_enter(void)
{
	menu_rescan();
	m_page = 0;
	m_info = -1;
	m_st.on = 0;
	ldr_ui_invalidate();
	menu_touch_lock();
	mt.t_end = MD_NOW();
}

/* ---- one tick of the menu before the finger: the action that waits, the module polls, the list ---- */
/* Start of an item from the screen. -> 1 — factory mode selected (the menu is over); 0 — refusal, the menu stays. */
static int menu_start(u32 k)
{
	u32 it = m_item[k], dl;
	char dir[APP_FNAME_MAX + 1];

	if (!it) {
		if (ldr_key_held()) {                    /* L4-B: "Standard" does not load an FPGA design — the key would stay held */
			ldr_note_start("Standard", 8);
			ldr_note(LN_KEY_HELD);
			al_fail(AL_KEY_HELD, "power key held by the ESP module: Standard refused (start an app with a design)", 0);
			return 0;
		}
		if (!al_lock_pending)
			return 1;
		/* while the 0x006C lock may be set, "Standard" cannot be selected —
		 * the stock firmware will not clear it, and the loader poll will stop */
		ldr_note_start("Standard", 8);
		ldr_note(LN_LOCK_PENDING);
		al_fail(AL_LOCK_PENDING, "power-button lock 0x6C still on: Standard refused until it clears", 0);
		return 0;
	}
	/* the name — into its own buffer before apps_precheck: that one re-reads /apps and rewrites apps[] */
	dl = a_len(apps[it - 1].dir);
	a_copy(dir, apps[it - 1].dir, dl, sizeof dir);
	menu_start_on(dir);
	apps_launch(dir, dl, "", 0, LBI_REASON_SCREEN);        /* apps_launch sets ldr_other_busy itself */
	menu_start_off();
	menu_rescan();
	return 0;
}

enum { MS_ON = 0, MS_FACTORY = 1, MS_AGAIN = 2 };

/* -> MS_FACTORY — factory mode was selected, the menu is over; MS_AGAIN — a start was refused after a long time, begin the tick anew;
 * MS_ON. The conditions are those of ldr_menu.c; order as in 2.6.0. */
static int menu_step(u32 now)
{
	if (m_go >= 0 && (ldr_q_busy() || ldr_mode != LDR_MENU))
		m_go = -1;                               /* question on the screen: the menu does not work */
	switch (menu_nor_action(now, m_go)) {
	case MA_STD:
		al_std_request = 0;
		ldr_mode = LDR_FACTORY;
		ldr_other_busy = 0;                      /* factory mode: Cond-1 and M-2 refuse by themselves */
		return MS_FACTORY;
	case MA_PEND:
		menu_start_on(al_pend.dir);
		apps_run_pending();                      /* returns only on a refusal */
		menu_start_off();
		menu_rescan();
		return MS_AGAIN;
	case MA_RETRY: {                             /* L4-B: the operator chose "retry" — the same load again */
		char kd[KH_DIR_MAX], kk[KH_KIND_MAX];
		u32 kdl, kkl;

		if (ldr_key_take_retry(kd, &kdl, kk, &kkl)) {
			menu_start_on(kd);
			apps_launch(kd, kdl, kk, kkl, LBI_REASON_SCREEN);   /* on a refusal with the key — the question again (ldr_key.c) */
			menu_start_off();
		}
		menu_rescan();
		return MS_AGAIN;
	}
	case MA_GO: {
		int h = m_go;

		m_go = -1;
		/* what blocks it may have come up while the start waited (module gone, battery): the sentence, not a start */
		if (!ldr_note_blocked(menu_app(h), ldr_esp_seen(now) == ES_SEEN_ABSENT, ldr_batt_level_cached()) && menu_start((u32)h)) {
			ldr_mode = LDR_FACTORY;
			return MS_FACTORY;
		}
		break;
	}
	}
	if (menu_polls(now, m_go))                   /* L2-A poll once per 1 s (DSF1 — S-2), lock 0x6C — when nothing waits */
		menu_build();
	switch (apps_menu_need(m_scans, now, ldr_q_busy())) {
	case 2:
		menu_rescan();
		break;
	case 1:
		menu_build();
		break;
	}
	return MS_ON;
}
