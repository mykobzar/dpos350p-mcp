/* On-screen question before replacing the ESP module firmware - the screen part (mcpscope loader, stage L2; task L2-B, integration
 * L2-S). Per the loader spec (what the loader does, texts); view and touch protection - as in
 * ldr_ask.c. Built both for the device and for the PC.
 *
 * Integration L2-S: there is one interface - ldr_esp.h (L2-A). Everything concerning the ESP module is held by the channel ldr_esp.c: ESP_FW_APPLY (admission,
 * state read, check), polling in the menu, the question record (struct esp_q - what is shown to the operator), memory of refused
 * images and "not earlier than in 60 s" (one memory for the USB and Wi-Fi paths, S-9), "apply" and "cancel" to the ESP module. Here -
 * only the screen: show the question (ldr_q_esp_post), run it (ask_step), call the channel on the outcome, fill the question panel.
 *
 * The loader is the only one that sends "apply" to the ESP module (frame 10 op 2): ldr_esp_apply_send executes it only in
 * state EQ_APPLYING, and that is set only by ldr_esp_q_confirmed - a call from espq_tick on ASK_CONFIRMED (holding "update"
 * for 2 s on the shown question). The channel checks the conditions (Usl-1, battery >= 40 %, Usl-5) and the image (READY, len, crc, version, source)
 * again before sending (per the loader spec).
 *
 * 3.1.0 (T8, Ch-050): the second question of this file - "reset the module" (ESP_FACTORY_RESET). After the reset and a restart the
 * ESP module raises the setup access point with the published password, so a person at the instrument has to agree. The same
 * split: the record and the frame are in ldr_esp.c (frame 11 op 5 goes out only in state RQ_SENDING, set only by
 * ldr_esp_rst_confirmed - a call from rstq_tick on ASK_CONFIRMED); here - only the screen. */

static struct ask eqa;                         /* on-screen question (phase, touch, deadline) */
static struct ask rqa;                         /* 3.1.0: the same for "reset the module" */

static int espq_busy(void)
{
	u32 s = ldr_esp_q()->state;

	return s == EQ_WAIT || s == EQ_APPLYING;
}

static int rstq_busy(void)
{
	u32 s = ldr_esp_rst_q()->state;

	return s == RQ_WAIT || s == RQ_SENDING;
}

/* ---- ldr_esp.h: what the screen part provides to the channel ---- */
static int upd_busy(void);
static int delq_busy(void);
static int keyq_busy(void);                    /* L4-B: ldr_key.c */

/* The channel has already filled the record (state EQ_WAIT). There is always one on-screen question: busy with another question - refusal. */
static int ldr_q_esp_post(u32 channel, u32 now)
{
	(void)channel;
	if (upd_busy() || delq_busy() || keyq_busy() || rstq_busy())   /* L4-B: and question 3.1a; 3.1.0: and the reset question */
		return 1;
	ask_begin(&eqa, now);
	return 0;
}

/* 3.1.0. The channel has already set RQ_WAIT, so rstq_busy() is true here: only the other questions are asked. */
static int ldr_q_rst_post(u32 now)
{
	if (upd_busy() || espq_busy() || delq_busy() || keyq_busy())
		return 1;
	ask_begin(&rqa, now);
	return 0;
}

static void ldr_q_rst_view(u32 now, u8 *secs_left, u8 *phase)
{
	*secs_left = (u8)ask_left_s(&rqa, now);
	*phase = (u8)rqa.phase;
}

static void ldr_q_esp_view(u32 now, u8 *secs_left, u8 *phase)
{
	*secs_left = (u8)ask_left_s(&eqa, now);
	*phase = (u8)eqa.phase;
}

/* Menu tick. -> 1 - just confirmed (screen "sending apply"; the "apply" itself - on the next tick). */
static int espq_tick(u32 now, u32 down, u32 press, u32 release, u32 x, u32 y)
{
	int ev;
	u32 s = ldr_esp_q()->state;

	if (s == EQ_APPLYING) {
		ldr_esp_apply_send(now);               /* conditions again, "state", "apply" (channel, class B) */
		return 0;
	}
	if (s != EQ_WAIT)
		return 0;
	ev = ask_step(&eqa, now, down, press, release, x, y);
	if (ev == ASK_TIMEOUT)
		ldr_esp_q_refused(EQ_TIMEOUT, now);    /* "cancel" to the ESP module, refusal memory (channel) */
	else if (ev == ASK_DECLINED)
		ldr_esp_q_refused(EQ_DECLINED, now);
	else if (ev == ASK_CONFIRMED) {
		ldr_esp_q_confirmed();
		return 1;
	}
	return 0;
}

/* ---- screen (the outcome - ldr_text.c) ---- */
static void espq_ui(ldr_ui_state *s, u32 now)
{
	const struct esp_q *q = ldr_esp_q();

	if (q->state == EQ_APPLYING) {
		q_ui_work(s, "Updating the module", "Do not power off.");
		return;
	}
	if (q_ui_wait(s, &eqa, "Update the module? Lift your finger to answer.", LDR_UI_INFO_MSG))
		return;
	q_ui_ask(s, &eqa, now, "Update the module?", "Cancel", "Update: hold 2 s");
	q_asked(q->channel, qs.body + sizeof qs.body);
	s->ask.body = qs.body;
	t_field(qs.val[0], (const char *)q->run_ver, sizeof q->run_ver, qs.val[0] + sizeof qs.val[0]);
	t_field(qs.val[1], (const char *)q->ver, sizeof q->ver, qs.val[1] + sizeof qs.val[1]);
	s->ask.label[0] = "Now";
	s->ask.value[0] = qs.val[0][0] ? qs.val[0] : "Not known";
	s->ask.label[1] = "New";
	s->ask.value[1] = qs.val[1];
	s->ask.warn = "Do not power off while the module restarts.";
}

/* ---- 3.1.0: "reset the module" ---- */
/* Menu tick. -> 1 - just confirmed (screen "Resetting the module"; the frame itself - on the next tick). */
static int rstq_tick(u32 now, u32 down, u32 press, u32 release, u32 x, u32 y)
{
	int ev;
	u32 s = ldr_esp_rst_q()->state;

	if (s == RQ_SENDING) {
		ldr_esp_rst_send(now);                 /* conditions again, "state", frame 11 op 5 (channel) */
		return 0;
	}
	if (s != RQ_WAIT)
		return 0;
	ev = ask_step(&rqa, now, down, press, release, x, y);
	if (ev == ASK_TIMEOUT)
		ldr_esp_rst_refused(RQ_TIMEOUT, now);
	else if (ev == ASK_DECLINED)
		ldr_esp_rst_refused(RQ_DECLINED, now);
	else if (ev == ASK_CONFIRMED) {
		ldr_esp_rst_confirmed();
		return 1;
	}
	return 0;
}

/* Texts: the text list of the loader, section 8. */
static void rstq_ui(ldr_ui_state *s, u32 now)
{
	if (ldr_esp_rst_q()->state == RQ_SENDING) {
		q_ui_work(s, "Resetting the module", "Do not power off.");
		return;
	}
	if (q_ui_wait(s, &rqa, "Reset the module? Lift your finger to answer.", LDR_UI_INFO_MSG))
		return;
	q_ui_ask(s, &rqa, now, "Reset the module?", "Cancel", "Reset: hold 2 s");
	t_cat(q_asked(CH_USB, qs.body + sizeof qs.body), " The module forgets the home network and both passwords.",
	      qs.body + sizeof qs.body);
	s->ask.body = qs.body;
	s->ask.warn = "After its restart the module opens a setup network with a public password. Anyone nearby can then set it up.";
}
