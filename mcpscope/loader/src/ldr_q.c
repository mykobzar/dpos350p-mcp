/* On-screen questions together - mcpscope loader, stage L2 (task L2-B, new file). Per the loader spec: there is always
 * one on-screen question; while it is on the screen (or its action is in progress: loader replacement, "apply" to the ESP module, deletion) the menu does not work,
 * writes and actions get "busy", power-off on empty battery waits. The menu tick is one for all questions. */

static int ldr_q_busy(void)
{
	return upd_busy() || espq_busy() || delq_busy() || keyq_busy();   /* L4-B: question 3.1a (ldr_key.c) */
}

/* Menu tick (~16 ms): finger (down, x, y). -> 1 - just confirmed (the action - on the next tick). */
static int ldr_q_tick(u32 now, u32 down, u32 x, u32 y)
{
	u32 press = down && !ask_last_down, release = !down && ask_last_down;
	int c;

	ask_last_down = down;
	c = upd_tick(now, down, press, release, x, y);
	c |= espq_tick(now, down, press, release, x, y);
	c |= delq_tick(now, down, press, release, x, y);
	c |= keyq_tick(now, down, press, release, x, y);
	return c;
}

/* View of the new question (ESP firmware or app deletion) for the screen; -> 0 - no new questions. batt - level 0...10 for the "Battery" line. */
static int ldr_q_view(struct ask_view *v, u32 batt, u32 now)
{
	if (espq_busy()) {
		espq_view(v, batt, now);
		return 1;
	}
	if (delq_busy()) {
		delq_view(v, batt, now);
		return 1;
	}
	if (keyq_busy()) {                         /* L4-B: "retry / power off" (3.1a) */
		keyq_view(v, batt, now);
		return 1;
	}
	return 0;
}
