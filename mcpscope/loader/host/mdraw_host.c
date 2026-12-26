/* Loader 3.0.0 menu on the PC: the REAL src/ldr_mdraw.c — menu_step (the action that waits, polls, list) and
 * menu_ui_tick (finger, questions, messages, drawing) — with the real src/ldr_ui.c and the style kit, frame buffer in memory. Included at
 * the end of host/menu_host.c, so the real ldr_apps.c, ldr_key.c, ldr_esp.c, ldr_wifi.c, ldr_menu.c are present.
 * mu_tick is loader.c run_menu without the battery, the REBOOT and the stock window call. There is no loader logic here. */
#define LDR_VERSION 0x03010000u            /* = src/loader.c (checked by the test) */

static u32 mu_usb = 1, mu_presents, mu_launches;
static char mu_last[APP_FNAME_MAX + 1];
static u32 mu_draw_ms;                     /* time one present takes: the device draws slower than the PC */
static u32 mu_prog_n, mu_prog_v[128];      /* starting << 28 | mode << 24 | secs << 16 | prog of each presented frame of a start */

static u32 ldr_batt_level_cached(void) { return l1_batt; }
static void mu_present(void);
#define MD_USB_CONNECTED() mu_usb
#define MD_NOW() ((u32)l0_tick)
#define MD_PRESENT() mu_present()

/* Every start goes through here: which folder, how many. */
static int mu_launch(const char *dir, u32 dl, const char *kind, u32 kl, u32 reason)
{
	mu_launches++;
	a_copy(mu_last, dir, dl, sizeof mu_last);
	return apps_launch(dir, dl, kind, kl, reason);
}
#define apps_launch mu_launch
#undef ldr_q_tick                          /* host/files.c puts its own finger-to-key step in front; here ldr_mdraw.c does it itself */
#include "ldr_mdraw.c"
#undef apps_launch

static void mu_present(void)
{
	mu_presents++;
	l0_tick += mu_draw_ms;
	if (ui.starting && mu_prog_n < 128)
		mu_prog_v[mu_prog_n++] = (u32)ui.starting << 28 | (u32)ui.prog_mode << 24 | (u32)ui.secs << 16 | ui.prog;
}

/* The loader enters the menu now. */
void mu_enter(void)
{
	l1_crc();
	mu_usb = 1;
	mu_presents = mu_launches = mu_draw_ms = mu_prog_n = 0;
	mu_last[0] = 0;
	ldr_note(LN_NONE);
	m_go = -1;
	menu_ui_enter();
	ldr_esp_menu_enter();
}

/* One turn of run_menu; -> MS_*. */
int mu_tick(u32 now, u32 down, u32 x, u32 y)
{
	int r;

	l1_crc();
	if ((int32_t)(now - l0_tick) > 0)
		l0_tick = now;
	ep_sync();
	now = l0_tick;
	hu_service();
	ldr_wifi_service(now, menu_nor_waiting(m_go));
	r = menu_step(now);
	if (r == MS_ON)
		menu_ui_tick(now, down, x, y);
	return r;
}

/* An entry without files on the disk, for the pictures; mu_build then shows them until the next scan. */
int mu_add(const char *dir, const char *name, const char *text, const char *version, u32 state, u32 flags, const char *kinds,
           u32 design_st, const char *data, u32 color, const u8 *icon, const char *about, u32 about_len, u32 about_crc)
{
	struct app_info *a;
	u32 j = 0;

	if (n_apps >= APPS_MAX)
		return -1;
	a = &apps[n_apps];
	memset(a, 0, sizeof *a);
	a_copy(a->dir, dir, a_len(dir), sizeof a->dir);
	a_copy(a->name, name, a_len(name), sizeof a->name);
	a_copy(a->text, text, a_len(text), sizeof a->text);
	a_copy(a->version, version, a_len(version), sizeof a->version);
	a_copy(a->data, data, a_len(data), sizeof a->data);
	a_copy(a->about, about, a_len(about), sizeof a->about);
	a->about_len = about_len;
	a->about_crc = about_crc;
	a->state = (u8)state;
	a->flags = (u8)flags;
	a->color = (u8)color;
	while (*kinds && j < APP_DESIGNS_MAX) {
		u32 l = 0;
		while (kinds[l] && kinds[l] != '\n')
			l++;
		a_copy(a->d[j].kind, kinds, l, sizeof a->d[j].kind);
		a->d[j++].st = (u8)design_st;
		kinds += l + (kinds[l] == '\n');
	}
	a->n_designs = (u8)j;
	a->dflt = j ? 0 : 0xFF;
	if (icon) {
		memcpy(app_icon96[n_apps], icon, APP_ICON96_BYTES);
		a->has_icon96 = 1;
	}
	app_order[n_apps] = (u8)n_apps;
	return (int)n_apps++;
}
void mu_clear(void) { n_apps = 0; }
void mu_build(void) { apps_scans++; }          /* menu_step sees a new scan and builds the list */
void mu_env(u32 batt, u32 usb, u32 poll_seen, u32 poll_fails)
{
	l1_batt = batt;
	mu_usb = usb;
	es.poll_seen = poll_seen;
	es.poll_fails = poll_fails;
	es.poll_t = l0_tick;                       /* the next poll is a second away: the value stays for the picture */
	es.dsf_due = 0;
	es.open = 0;
}
void mu_start_shown(const char *dir) { if (dir) menu_start_on(dir); else menu_start_off(); }
void mu_prog(u32 mode, u32 part, u32 secs) { menu_prog(mode, part, secs); }
void mu_set_draw_ms(u32 ms) { mu_draw_ms = ms; }
void mu_note(u32 place) { ldr_note(place); }
void mu_window(u32 open) { es.open = open; es.last_tx = l0_tick; }
void mu_mode_menu(void) { ldr_mode = LDR_MENU; ldr_other_busy = 0; }   /* after a jump into an app: the test goes on as if it had come back */
u32 mu_seen(u32 now) { return ldr_esp_seen(now); }
const char *mu_msg(void) { return ui.msg ? ui.msg : ""; }
const char *mu_held(void) { return ui.held_msg ? ui.held_msg : ""; }
const char *mu_held_key(void) { return ui.held_key ? ui.held_key : ""; }
const char *mu_launched(void) { return mu_last; }
u32 mu_hit(int x, int y) { ldr_ui_hit_t h = ldr_ui_hit(&ui, x, y); return h.kind | (u32)h.index << 8; }
u32 mu_progress(u32 i) { return i < mu_prog_n ? mu_prog_v[i] : 0; }
int mu_blocked(int k) { struct ldr_blocked b; return menu_blocked(k, l0_tick, &b); }
int mu_dir_index(const char *dir) { return menu_find(dir); }

enum { MU_N = 0, MU_PAGE, MU_GO, MU_INFO, MU_LAUNCHES, MU_PRESENTS, MU_STARTING, MU_MODE, MU_PROG, MU_SECS, MU_PANEL, MU_PRESS, MU_ABOUT,
       MU_PROG_N, MU_TILES, MU_WAITING, MU_LDR_MODE, MU_TICK, MU_PRESS_INDEX };
int64_t mu_get(int what)
{
	switch (what) {
	case MU_N: return m_n;
	case MU_PAGE: return m_page;
	case MU_GO: return m_go;
	case MU_INFO: return m_info;
	case MU_LAUNCHES: return mu_launches;
	case MU_PRESENTS: return mu_presents;
	case MU_STARTING: return ui.starting;
	case MU_MODE: return ui.prog_mode;
	case MU_PROG: return ui.prog;
	case MU_SECS: return ui.secs;
	case MU_PANEL: return ui.panel;
	case MU_PRESS: return ui.press.kind;
	case MU_ABOUT: return ui.info.about_first;
	case MU_PROG_N: return mu_prog_n;
	case MU_TILES: return ui.n_tiles;
	case MU_WAITING: return menu_nor_waiting(m_go);
	case MU_LDR_MODE: return ldr_mode;
	case MU_TICK: return l0_tick;
	case MU_PRESS_INDEX: return ui.press.index;
	}
	return -1;
}
