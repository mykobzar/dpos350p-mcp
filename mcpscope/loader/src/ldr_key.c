/* Key held after an FPGA design load failure - error to whoever started it (mcpscope loader, stage L4, task L4-B, new file).
 * Per the loader spec (launch, step 3, item 3.1a) and the ESP module spec (key); Ch-008; mcpscope/esp/FRAMES.md 1.5 §2 (frame 10 op 6), §7
 * (words 10, 11 of DSF1). Built both for the device (loader.c) and for the PC (host/files.c).
 *
 * Rule (Ch-007): if the FPGA design did not load, the error goes back to where the load came from, and the decision about what next
 * is made there. Therefore the loader has no decision of its own: it does not retry by itself and does not power off by itself; while there is no
 * decision, the key is held (per the ESP module spec). Here - only the "key held" record and the on-screen question:
 *  - launch from the PC (APP_START) - no question; refusal with detail AL_KEY_HELD (13) - in GET_STATUS and APP_LIST (status 6), see
 *    ldr_apps.c al_key_after; the PC decides by repeating APP_START or ESP_KEY_RELEASE (ldr_esp.c);
 *  - launch by touch - question "retry / power off" (buttons RETRY / POWER OFF). The question rules are the shared ones (ldr_ask.c:
 *    free screen, first second, 2 s hold), but without a deadline: silence does not count as a decision (there is no own decision);
 *  - ESP_KEY_RELEASE (any channel) removes the question: ldr_key_seen(0) after "release key".
 * The state is visible in the menu (line ldr_key_line) and in ESP_STATE (word 11 of DSF1 - from the ESP module).
 * What is not in the specification (author's choice, L4-B): the 2 s hold is on RETRY (a new load
 * erases the FPGA chip configuration - its SRAM; the flash of the ESP module and the device is not touched), POWER OFF - by touch (power-off is
 * the safe side); the on-screen texts.
 * Return 1 L4-S (L4 review S-2, M-3, M-4): the record also follows the frame-8 "state" (DSF1) read at any moment: on entering
 * the menu (after power-on, REBOOT, watchdog timer - the record in RAM is gone, the key may have stayed held), then once per 2 s while
 * the record stands, and on ESP_STATE, ESP_KEY_RELEASE, "POWER OFF", the 0x6C lockout poll. Word 11 = 1 and no record - a record with
 * source "unknown" (KO_UNKNOWN): no question (nothing to retry, the starter is unknown, per the loader spec), a line in the menu with
 * a POWER OFF button (touch - decision of the person at the device), from the PC - ESP_KEY_RELEASE. Word 11 = 0 -
 * the record is removed (M-4: the key was released bypassing the loader - ESP module HTTP, ESP module restart). */

enum { KO_NONE = 0, KO_PC = 1, KO_MENU = 2, KO_UNKNOWN = 3 };   /* who launched (per the loader spec); 3 - unknown (return 1, S-2) */
enum { KQ_NONE = 0, KQ_ASK = 1, KQ_RETRY = 2, KQ_OFF = 3 }; /* question: none / on screen / "retry" accepted / "power off" */
#define KH_DIR_MAX   49u                      /* = APP_FNAME_MAX + 1 (ldr_apps.h; checked in ldr_apps.c) */
#define KH_KIND_MAX  16u                      /* = APP_KIND_MAX + 1 */
#define KH_WHY_MAX   96u

static struct {
	u32 on;                                   /* key held after a load failure, no decision */
	u32 origin;                               /* KO_* */
	u32 q;                                    /* KQ_* */
	u32 off_res;                              /* result of the last "power off" from the screen: KR_* (KR_OK - there was no failure) */
	u32 stock;                                /* word 10 of DSF1: stock FPGA design restored */
	u32 unv;                                  /* return 1, M-3: "release key" = OK, but DSF1 after it was not read - the record
	                                                was removed without verification (visible in the menu and in the ESP_KEY_RELEASE reply, bit 4) */
	u32 dl, kl;
	char dir[KH_DIR_MAX], kind[KH_KIND_MAX];  /* what to retry (launch by touch - the app and the FPGA design kind, as requested) */
	char shown[KH_KIND_MAX];                  /* kind of the FPGA design that was being loaded (for the screen) */
	char why[KH_WHY_MAX];                     /* failure reason (text of the launch refusal) */
	struct ask a;
} kh;

static void kh_copy(char *d, const char *s, u32 n, u32 cap)
{
	u32 i;

	for (i = 0; i < n && i + 1 < cap && s[i]; i++)
		d[i] = s[i];
	d[i] = 0;
}

static int ldr_key_held(void) { return (int)kh.on; }
static int ldr_key_asking(void) { return kh.q != KQ_NONE; }
static int keyq_busy(void) { return kh.q != KQ_NONE; }

/* The launch ended in a refusal, the ESP module answered "key held" (ldr_apps.c). origin - KO_PC / KO_MENU; dir, kind - what was launched;
 * why - refusal text; stock - word 10. Launch by touch - on-screen question (without a deadline). */
static void ldr_key_held_set(u32 origin, const char *dir, u32 dl, const char *kind, u32 kl, const char *shown,
                             const char *why, u32 stock, u32 now)
{
	kh_copy(kh.shown, shown, KH_KIND_MAX, sizeof kh.shown);
	kh.on = 1;
	kh.origin = origin;
	kh.stock = stock;
	kh_copy(kh.dir, dir, dl, sizeof kh.dir);
	kh_copy(kh.kind, kind, kl, sizeof kh.kind);
	kh.dl = dl < sizeof kh.dir ? dl : sizeof kh.dir - 1;
	kh.kl = kl < sizeof kh.kind ? kl : sizeof kh.kind - 1;
	kh_copy(kh.why, why, KH_WHY_MAX, sizeof kh.why);
	kh.off_res = KR_OK;
	kh.unv = 0;
	if (origin == KO_MENU) {
		ask_begin(&kh.a, now);
		kh.a.forever = 1;                     /* silence is not a decision (the loader has no decision of its own) */
		kh.q = KQ_ASK;
	} else
		kh.q = KQ_NONE;
}

/* The ESP module said the key is released (held = 0) - after "release key" (ESP_KEY_RELEASE, "POWER OFF") or in the "state"
 * after loading (ldr_apps.c). The record and the question are removed. held = 1 - nothing changes. */
static void ldr_key_seen(u32 held)
{
	if (held || !kh.on)
		return;
	kh.on = 0;
	kh.q = KQ_NONE;
	kh.off_res = KR_OK;                       /* the launch refusal text is checked by ldr_apps.c itself (al_key_sync) */
}

/* Return 1 L4-S (S-2, M-4): the frame-8 "state" was read - word 11 held (key held), word 10 stock, word 2 state (4 -
 * FPGA design loading in progress: the key is held legitimately). held = 0 - the record is removed; held = 1, no record and no loading - a record with
 * source "unknown" (no question). The read also clears the "without verification" mark (M-3). */
#define KH_ST_LOADING 4u                      /* = AE_ST_LOADING (ldr_apps.h; FRAMES.md §7: word 2 - load state) */
static void ldr_key_dsf(u32 held, u32 stock, u32 state)
{
	kh.unv = 0;
	if (!held) {
		ldr_key_seen(0);
		return;
	}
	if (kh.on || state == KH_ST_LOADING)
		return;
	ldr_key_held_set(KO_UNKNOWN, "", 0, "", 0, "", "power key found pressed by the ESP module (frame 8 state)", stock, 0);
}

/* Return 1 L4-S (M-3, a recorded choice): the ESP module answered OK to "release key" (0.15.0 always releases,
 * main.c btn_cmd_release), but the frame-8 "state" after it was not read - the record is removed (otherwise "Standard" would refuse
 * with the key released), and this is marked: a line in the menu, bit 4 of the ESP_KEY_RELEASE reply; the next DSF1 read decides. */
static void ldr_key_released_unverified(void)
{
	ldr_key_seen(0);
	kh.unv = 1;
}

/* L4-S: "retry" chosen and not yet taken - a NOR action is waiting (the Wi-Fi channel takes nothing new, no ESP module polling). */
static int ldr_key_retry_pending(void)
{
	return kh.q == KQ_RETRY;
}

/* loader.c run_menu: the operator chose "retry" - take what to launch (the launch is there too, with the ESP module window closed). -> 1. */
static int ldr_key_take_retry(char *dir, u32 *dl, char *kind, u32 *kl)
{
	if (kh.q != KQ_RETRY)
		return 0;
	kh_copy(dir, kh.dir, kh.dl, KH_DIR_MAX);
	kh_copy(kind, kh.kind, kh.kl, KH_KIND_MAX);
	*dl = kh.dl;
	*kl = kh.kl;
	kh.q = KQ_NONE;                           /* question removed; the "key held" record stays until the retry result */
	return 1;
}

/* Menu tick. -> 1 - "retry" just confirmed. "Power off" is executed on the next tick (screen "releasing"). */
static int keyq_tick(u32 now, u32 down, u32 press, u32 release, u32 x, u32 y)
{
	int ev;

	if (kh.q == KQ_OFF) {
		u32 k = ldr_esp_key_release_send(now);   /* frame 10 op 6; with KR_OK the record is removed (ldr_key_seen) */
		if (k != KR_OK || kh.on) {               /* not released: question again - the operator decides */
			kh.off_res = k == KR_OK ? KR_REFUSED : k;
			ask_begin(&kh.a, now);
			kh.a.forever = 1;
			kh.q = kh.on && kh.origin != KO_UNKNOWN ? KQ_ASK : KQ_NONE;   /* return 1, S-2: "unknown" - a line again */
		}
		return 0;
	}
	if (kh.q != KQ_ASK)
		return 0;
	ev = ask_step(&kh.a, now, down, press, release, x, y);
	if (ev == ASK_CONFIRMED) {
		kh.q = KQ_RETRY;
		return 1;
	}
	if (ev == ASK_DECLINED)
		kh.q = KQ_OFF;                         /* "POWER OFF" (right button, touch) */
	return 0;
}

/* ---- screen (Latin letters - loader font; per the loader spec screen texts) ---- */
static void keyq_view(struct ask_view *v, u32 batt, u32 now)
{
	char *d, *e;

	av_start(v, &kh.a, now);
	v->ok_label = "RETRY";
	v->no_label = "POWER OFF";
	if (kh.q == KQ_RETRY || kh.q == KQ_OFF) {
		v->work = 1;
		t_cat(v->line[0], kh.q == KQ_RETRY ? "RETRY: loading the FPGA design again..."
		                                   : "POWER OFF: releasing the module key...", v->line[0] + AV_LEN);
		t_cat(v->line[1], kh.q == KQ_RETRY ? "Do not power off the instrument."
		                                   : "The instrument turns off now.", v->line[1] + AV_LEN);
		v->n = 2;
		return;
	}
	if (kh.a.phase == UPH_FREE) {
		t_cat(v->line[0], "FPGA DESIGN LOAD FAILED: lift your finger from the screen", v->line[0] + AV_LEN);
		v->n = 1;
		return;
	}
	av_add(v, "FPGA DESIGN LOAD FAILED - POWER IS HELD BY THE MODULE KEY");
	e = v->line[v->n] + AV_LEN;
	d = t_cat(v->line[v->n], "App:    /apps/", e);
	d = t_field(d, kh.dir, sizeof kh.dir, e);
	if (kh.shown[0]) {
		d = t_cat(d, "  design ", e);
		t_field(d, kh.shown, sizeof kh.shown, e);
	}
	v->n++;
	e = v->line[v->n] + AV_LEN;
	d = t_cat(v->line[v->n], "Why:    ", e);
	t_field(d, kh.why, sizeof kh.why, e);
	v->n++;
	av_add(v, kh.stock ? "The stock FPGA design is back." : "The stock FPGA design is NOT back.");
	v->warn = v->n;
	av_add(v, "The power button does not work: only the ESP module key keeps the instrument on.");
	av_add(v, "RETRY - load the design again. POWER OFF - release the key, the instrument turns off.");
	if (kh.off_res != KR_OK)
		av_add(v, kh.off_res == KR_UNSUPPORTED ? "POWER OFF failed: module firmware cannot release the key (< 0.15.0)"
		         : kh.off_res == KR_NO_ANSWER ? "POWER OFF failed: no answer from the module"
		                                      : "POWER OFF failed: the module refused or the key is still pressed");
	e = v->line[v->n] + AV_LEN;
	d = t_cat(v->line[v->n], "Battery: ", e);
	d = t_dec(d, batt * 10u, e);
	t_cat(d, "%", e);
	v->n++;
	av_add(v, "No time limit: the key stays pressed until you choose.");
}

/* Line in the menu while the key is held and there is no question (per the loader spec: "the state is visible in the menu"). -> 0 - no line. */
static const char *ldr_key_line(void)
{
	if (!kh.on && kh.unv && kh.q == KQ_NONE)  /* return 1, M-3 */
		return "Key released by the module (op 6 OK); key state not read back (frame 8)";
	if (!kh.on || kh.q != KQ_NONE)
		return 0;
	if (kh.origin == KO_UNKNOWN)              /* return 1, S-2: POWER OFF button on the right (ldr_key_off_button) */
		return kh.off_res == KR_OK ? "KEY HELD by the ESP module (source unknown)"
		                           : "KEY HELD (source unknown): POWER OFF failed";
	return kh.origin == KO_PC ? "KEY HELD by the ESP module after a failed load: PC decides (APP_START or ESP_KEY_RELEASE)"
	                          : "KEY HELD by the ESP module after a failed load: start an app with a design, or power off";
}

/* Return 1 L4-S (S-2): the "source unknown" line has a POWER OFF button. -> 1 - it does. */
static int ldr_key_off_button(void)
{
	return kh.on && kh.origin == KO_UNKNOWN && kh.q == KQ_NONE;
}

/* Touch of the line's POWER OFF button (decision of the person at the device): "release key" - on the next question tick (keyq_tick,
 * screen "POWER OFF: releasing the module key..."), like the question's "POWER OFF". -> 1 - accepted. */
static int ldr_key_off_tap(void)
{
	if (!ldr_key_off_button())
		return 0;
	kh.q = KQ_OFF;
	return 1;
}

/* Return 1 L4-S (S-2): GET_STATUS text with the "source unknown" record (detail 13 is set by loader.c). -> 0 - not that one. */
static const char *ldr_key_status_text(void)
{
	return kh.on && kh.origin == KO_UNKNOWN && kh.q == KQ_NONE
	       ? "loader: KEY HELD by the ESP module (source unknown): ESP_KEY_RELEASE, or APP_START with a design" : 0;
}
