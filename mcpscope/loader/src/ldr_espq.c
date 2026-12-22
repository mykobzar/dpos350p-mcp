/* On-screen question before replacing the ESP module firmware - the screen part (mcpscope loader, stage L2; task L2-B, integration
 * L2-S). Per the loader spec (what the loader does, texts); view and touch protection - as in
 * ldr_ask.c. Built both for the device and for the PC.
 *
 * Integration L2-S: there is one interface - ldr_esp.h (L2-A). Everything concerning the ESP module is held by the channel ldr_esp.c: ESP_FW_APPLY (admission,
 * state read, check), polling in the menu, the question record (struct esp_q - what is shown to the operator), memory of refused
 * images and "not earlier than in 60 s" (one memory for the USB and Wi-Fi paths, S-9), "apply" and "cancel" to the ESP module. Here -
 * only the screen: show the question (ldr_q_esp_post), run it (ask_step), call the channel on the outcome, draw the lines and the result.
 *
 * The loader is the only one that sends "apply" to the ESP module (frame 10 op 2): ldr_esp_apply_send executes it only in
 * state EQ_APPLYING, and that is set only by ldr_esp_q_confirmed - a call from espq_tick on ASK_CONFIRMED (holding "update"
 * for 2 s on the shown question). The channel checks the conditions (Usl-1, battery >= 40 %, Usl-5) and the image (READY, len, crc, version, source)
 * again before sending (per the loader spec).
 *
 * What is not in the specification and how it is done (L2-B, L2-S; for approval): reason 255 for state 6 on the screen -
 * "module answered unknown" (the code has no name). */

static struct ask eqa;                         /* on-screen question (phase, touch, deadline) */

static int espq_busy(void)
{
	u32 s = ldr_esp_q()->state;

	return s == EQ_WAIT || s == EQ_APPLYING;
}

/* ---- ldr_esp.h: what the screen part provides to the channel ---- */
static int upd_busy(void);
static int delq_busy(void);
static int keyq_busy(void);                    /* L4-B: ldr_key.c */

/* The channel has already filled the record (state EQ_WAIT). There is always one on-screen question: busy with another question - refusal. */
static int ldr_q_esp_post(u32 channel, u32 now)
{
	(void)channel;
	if (upd_busy() || delq_busy() || keyq_busy())   /* L4-B: and question 3.1a */
		return 1;
	ask_begin(&eqa, now);
	return 0;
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

/* ---- screen (per the loader spec, texts) ---- */
static const char *const espq_code[] = {
	"OK", "BUSY_FPGA", "BUSY_OTHER", "TRIAL", "SIZE", "SAME", "CHIP", "IMAGE", "CRC", "VERIFY", "WRITE", "STATE",
	"MISMATCH", "NEED_DEVICE", "NOTHING", "BAD_ARG", "TIMEOUT", "NO_MEM", "CANCELLED", "BUSY_UPDATE",
};

static void espq_view(struct ask_view *v, u32 batt, u32 now)
{
	const struct esp_q *q = ldr_esp_q();
	char *d, *e;

	av_start(v, &eqa, now);
	v->ok_label = "UPDATE";
	if (q->state == EQ_APPLYING) {
		v->work = 1;
		t_cat(v->line[0], "MODULE UPDATE: sending \"apply\" to the module...", v->line[0] + AV_LEN);
		t_cat(v->line[1], "Do not power off the instrument.", v->line[1] + AV_LEN);
		v->n = 2;
		return;
	}
	if (eqa.phase == UPH_FREE) {
		t_cat(v->line[0], "MODULE UPDATE requested: lift your finger from the screen", v->line[0] + AV_LEN);
		v->n = 1;
		return;
	}
	av_add(v, "MODULE FIRMWARE UPDATE");
	e = v->line[v->n] + AV_LEN;
	if (q->run_known) {
		d = t_cat(v->line[v->n], "Now:  v", e);
		d = t_field(d, (const char *)q->run_ver, sizeof q->run_ver, e);
		d = t_cat(d, "  length ", e);
		d = t_dec(d, q->run_len, e);
		d = t_cat(d, " bytes, CRC-32 ", e);
		t_hex(d, q->run_crc, 8, e);
	} else
		t_cat(v->line[v->n], "Now:  version known, CRC unknown", e);
	v->n++;
	e = v->line[v->n] + AV_LEN;
	d = t_cat(v->line[v->n], "New:  v", e);
	t_field(d, (const char *)q->ver, sizeof q->ver, e);
	v->n++;
	e = v->line[v->n] + AV_LEN;
	d = t_cat(v->line[v->n], "      length ", e);
	d = t_dec(d, q->len, e);
	d = t_cat(d, " bytes, CRC-32 ", e);
	t_hex(d, q->crc, 8, e);
	v->n++;
	av_common(v, q->channel, batt);
	v->warn = v->n;
	av_add(v, "Do not power off the instrument while the module restarts.");
	av_answer(v, &eqa, now);
}

/* Result - as a line above the menu (per the loader spec, "result"). -> 1 if the result is bad (red bar). */
static int espq_note(char *m, u32 size)
{
	const struct esp_q *q = ldr_esp_q();
	char *d = m, *e = m + size;

	m[0] = 0;
	switch (q->state) {
	case EQ_DECLINED:
		t_cat(d, "Module update cancelled: image dropped, nothing changed", e);
		return 1;
	case EQ_TIMEOUT:
		t_cat(d, "Module update: no answer in 60 s, image dropped, nothing changed", e);
		return 1;
	case EQ_FAIL_COND:
		t_cat(d, "Module update refused: battery or state changed, nothing changed", e);
		return 1;
	case EQ_FAIL_MODULE:
		d = t_cat(d, "Module update FAILED: module answered ", e);
		t_cat(d, q->reason < sizeof espq_code / sizeof espq_code[0] ? espq_code[q->reason] : "unknown", e);
		return 1;
	case EQ_UNVERIFIED:
		t_cat(d, "Module update: apply sent, result not confirmed - the module may already be restarting into the new "
		         "firmware", e);
		return 1;
	case EQ_DONE:
		t_cat(d, "Module restarts into the new firmware. Confirm it within 5 min or it returns to the old one", e);
		return 0;
	}
	return 0;
}
