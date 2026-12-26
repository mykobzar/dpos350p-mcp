/* On-screen questions together - mcpscope loader, stage L2 (task L2-B, new file). Per the loader spec: there is always
 * one on-screen question; while it is on the screen (or its action is in progress: loader replacement, "apply" to the ESP module, deletion) the menu does not work,
 * writes and actions get "busy", power-off on empty battery waits. The menu tick is one for all questions. */

static int ldr_q_busy(void)
{
	return upd_busy() || espq_busy() || rstq_busy() || delq_busy() || keyq_busy();   /* L4-B: question 3.1a (ldr_key.c); 3.1.0: reset */
}

/* Menu tick (~16 ms): finger (down, x, y); the key under it - ldr_q_key() just before, used once. -> 1 - just confirmed (the action - on the next tick). */
static int ldr_q_tick(u32 now, u32 down, u32 x, u32 y)
{
	u32 press = down && !ask_last_down, release = !down && ask_last_down;
	int c;

	ask_last_down = down;
	c = upd_tick(now, down, press, release, x, y);
	c |= espq_tick(now, down, press, release, x, y);
	c |= rstq_tick(now, down, press, release, x, y);   /* 3.1.0: "reset the module" (ldr_espq.c) */
	c |= delq_tick(now, down, press, release, x, y);
	c |= keyq_tick(now, down, press, release, x, y);
	ask_key = ASK_K_NONE;
	return c;
}
