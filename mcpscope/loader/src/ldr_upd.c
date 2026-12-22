/* Loader update state machine and command admission - mcpscope loader, stage L1 (new file).
 * Per the loader spec (conditions Usl-1...Usl-5, steps 4-7; on-screen question, protection against accidental
 * touch; what the PC sees; M-2; "busy"). Built both for the device and for the PC: inputs - time, battery,
 * touch (finger on the screen, coordinates) and commands; disk - via ldr_files.c. The question is drawn by the loader (loader.c) from
 * the upd_* state - the state machine itself draws nothing.
 *
 * What is not in the specification and how it is done (L1-A, all for approval):
 *  - the 60 s for an answer are counted from accepting LOADER_UPDATE (not from the question appearing): a finger resting on the screen does not extend
 *    the wait forever;
 *  - a touch started in the first second of the question is not accepted until release (lift the finger and touch again);
 *  - "update": the touch must start on the button and not leave it; if it left, this touch no longer counts;
 *  - "cancel": the touch started on the "cancel" button (after the first second) and the finger was lifted - like the stock firmware buttons;
 *  - conditions Usl-3 (battery) and Usl-5 are checked once more before the replacement; not met - state UPD_FAIL_COND
 *    (the spec's state table has no such state - spec defect D-4).
 * L2 (task L2-B): the question rules are moved to ldr_ask.c (ask_step - the same code that was here in upd_tick); the tick of all questions -
 * ldr_q.c ldr_q_tick; LOADER_UPDATE also refuses with "busy" during a question about the ESP module or deletion (the question is always single, per the loader spec);
 * admission ldr_gate: APP_DELETE_STAT - a read, APP_DELETE and ESP_* in factory mode - detail 1. */
#include "ldr.h"

static struct {
	u32 state, channel;
	struct ask q;                              /* on-screen question (ldr_ask.c - the shared mechanism, L1 rules unchanged) */
	u32 t_end;                                 /* time of operator refusal / expiry (for "not earlier than in 60 s") */
	u32 refused;                               /* there was a refusal or silence */
	u32 cond_reason;                           /* UPD_FAIL_COND: UR_* */
	u32 batt_req;                              /* battery at request time */
	struct img_info neu;                       /* the checked and shown file */
	u32 old_known, old_len, old_crc;           /* /DPOSMCP.BIN at request time */
	u32 flags;                                 /* UF_* of the replacement outcome */
} upd;

static u32 ldr_other_busy;                     /* Usl-5: app launch, FPGA design loading, ESP module update (none in L1) */

static int upd_busy(void)
{
	return upd.state == UPD_WAIT || upd.state == UPD_REPLACING;
}

static int ldr_q_busy(void);                   /* ldr_q.c: a question of any kind is on screen or its action is in progress */

/* Step 4 and conditions: -> UR_OK - request accepted, the question will be shown as soon as the screen is free; otherwise the refusal reason. */
static u32 upd_request(u32 channel, u32 now)
{
	struct img_info ii;
	u32 lv;
	int r;

	if (ldr_mode != LDR_MENU)
		return UR_NOT_MENU;                    /* Usl-1 */
	if (upd_busy() || ldr_other_busy || ldr_q_busy())
		return UR_BUSY;                        /* Usl-5; a second request during a question or a replacement; L2: the question is always
		                                             single (per the loader spec) - also during a question about the ESP module or deletion */
	if (upd.refused && now - upd.t_end < UPD_COOLDOWN_MS)
		return UR_COOLDOWN;                    /* after a refusal - not earlier than in 60 s */
	lv = ldr_batt_level();
	if (lv == LDR_BATT_UNKNOWN)
		return UR_BATT_UNKNOWN;
	if (lv < LDR_BATT_MIN)
		return UR_BATT_LOW;                    /* Usl-3 */
	r = img_check_file(LDR_NEW, &ii);          /* Usl-2, step 4 */
	if (r == IMG_NO_FILE)
		return UR_NO_FILE;
	if (r != IMG_OK)
		return r == IMG_IO ? UR_IO : UR_BAD_FILE;
	upd.old_known = !file_len_crc(LDR_FILE, &upd.old_len, &upd.old_crc);
	if (!upd_space_ok(ii.len, (int)upd.old_known, upd.old_len))
		return UR_NO_SPACE;                    /* review N-4 */
	upd.neu = ii;
	upd.batt_req = lv;
	upd.channel = channel;
	upd.state = UPD_WAIT;
	ask_begin(&upd.q, now);
	upd.flags = 0;
	upd.cond_reason = 0;
	return UR_OK;
}

static void upd_end_refused(u32 state, u32 now)
{
	upd.state = state;
	upd.refused = 1;
	upd.t_end = now;
	upd.q.holding = 0;
	upd.q.touch = 0;
}

/* Step 6 (after confirmation): conditions once more, then the replacement. */
static void upd_replace(void)
{
	u32 lv = ldr_batt_level();

	int space = upd_space_ok(upd.neu.len, (int)upd.old_known, upd.old_len);

	if (lv == LDR_BATT_UNKNOWN || lv < LDR_BATT_MIN || ldr_other_busy || ldr_mode != LDR_MENU || !space) {
		upd.cond_reason = lv == LDR_BATT_UNKNOWN ? UR_BATT_UNKNOWN : lv < LDR_BATT_MIN ? UR_BATT_LOW
		                : ldr_mode != LDR_MENU ? UR_NOT_MENU : !space ? UR_NO_SPACE : UR_BUSY;
		upd.state = UPD_FAIL_COND;
		return;
	}
	upd.state = upd_fs_replace(&upd.neu, (int)upd.old_known, upd.old_len, upd.old_crc, &upd.flags) ? UPD_FAIL_COPY
	                                                                                                 : UPD_DONE;
}

/* One menu tick (~16 ms): down - finger on the screen, (x, y) - where; press / release - relative to the previous tick (ldr_q_tick).
 * -> 1 if just confirmed (the loader draws "replacing"; the replacement itself - on the next tick, state
 * UPD_REPLACING). The question rules - ask_step (ldr_ask.c), the same as in L1. */
static int upd_tick(u32 now, u32 down, u32 press, u32 release, u32 x, u32 y)
{
	int ev;

	if (upd.state == UPD_REPLACING) {
		upd_replace();
		return 0;
	}
	if (upd.state != UPD_WAIT)
		return 0;
	ev = ask_step(&upd.q, now, down, press, release, x, y);
	if (ev == ASK_TIMEOUT)
		upd_end_refused(UPD_TIMEOUT, now);     /* no answer - same as a refusal */
	else if (ev == ASK_DECLINED)
		upd_end_refused(UPD_DECLINED, now);
	else if (ev == ASK_CONFIRMED) {
		upd.state = UPD_REPLACING;             /* Usl-4: operator confirmed */
		return 1;
	}
	return 0;
}

/* How many ms are left to hold "update" (for the bar on the screen); 0 - not being held. */
static u32 upd_hold_ms(u32 now)
{
	return upd.state == UPD_WAIT && upd.q.holding ? now - upd.q.hold_t : 0;
}

/* ---- commands LOADER_UPDATE and LOADER_UPDATE_STAT (per the loader spec); reply layout - from L1-A ---- */
static const struct ldr_desc *upd_self;        /* descriptor of the running loader (loader.c) */

static void upd_put_build(u8 *o, const char *b)
{
	u32 i;
	for (i = 0; i < 16; i++)
		o[i] = (u8)b[i];
}

static u32 upd_stat(u8 *o, u32 now)
{
	u32 i, left = 0;

	for (i = 0; i < UPD_STAT_LEN; i++)
		o[i] = 0;
	if (upd.state == UPD_WAIT)
		left = ask_left_s(&upd.q, now);
	o[0] = (u8)upd.state;
	o[1] = (u8)left;
	o[2] = (u8)upd.channel;
	o[3] = (u8)upd.flags;
	o[4] = (u8)upd.cond_reason;
	o[5] = (u8)(upd.state == UPD_WAIT ? upd.q.phase : 0);
	o[6] = (u8)upd.batt_req;
	p32(o + 8, upd.neu.len);
	p32(o + 12, upd.neu.crc);
	p32(o + 16, upd.neu.has_desc);
	p32(o + 20, upd.neu.version);
	upd_put_build(o + 24, upd.neu.build);
	p32(o + 40, upd.old_known);
	p32(o + 44, upd.old_len);
	p32(o + 48, upd.old_crc);
	if (upd_self) {
		p32(o + 52, upd_self->version);
		for (i = 0; i < 4; i++)
			p32(o + 56 + 4 * i, upd_self->build[i]);
	}
	return UPD_STAT_LEN;
}

static const char *const upd_why[] = {
	"", "not in the loader menu (factory mode or an app)", "busy (update or start in progress)",
	"refused or unanswered less than 60 s ago", "battery below 4/10", "battery not measured",
	"no /DPOSMCP.BIN.new", "/DPOSMCP.BIN.new is not a valid loader image", "disk read error",
	"not enough free space on the disk for the replacement",
};

/* -> protocol status; r->out - state (like LOADER_UPDATE_STAT). */
static int upd_cmd(uint16_t cmd, u32 channel, struct cmd_result *r, u32 now)
{
	u32 why;

	if (cmd == C_LOADER_UPDATE_STAT) {
		r->out_len = upd_stat(r->out, now);
		return OK;
	}
	why = upd_request(channel, now);
	if (why != UR_OK) {
		r->detail = (uint16_t)why;
		r->text = upd_why[why];
		return why == UR_BUSY ? E_BUSY : why == UR_NO_FILE || why == UR_BAD_FILE ? E_BAD_ARG : E_STATE;
	}
	r->out_len = upd_stat(r->out, now);
	return OK;
}

/* ---- admission of all commands (M-2, "busy") - called first for every command over any channel ----
 * In factory mode - only reads and REBOOT (per the loader spec): a list of allowed ones, the rest - refusal. */
#define C_PING_        0x0001
#define C_GET_INFO_    0x0002
#define C_GET_STATUS_  0x0003
#define C_LINK_STATS_  0x0004
#define C_APP_LIST_    0x0510
#define C_APP_START_   0x0511
#define C_BATTERY_     0x0514
#define C_MEM_READ_    0x0F10

static int ldr_read_only_cmd(uint16_t cmd)
{
	switch (cmd) {
	case C_PING_: case C_GET_INFO_: case C_GET_STATUS_: case C_LINK_STATS_:
	case C_FILE_LIST: case C_FILE_READ: case C_FILE_CRC:
	case C_APP_LIST_: case C_BATTERY_: case C_MEM_READ_: case C_LOADER_UPDATE_STAT:
	case 0x0523:                                   /* L2: APP_DELETE_STAT - a read (per the loader spec) */
	case C_REBOOT:
		return 1;
	}
	return 0;
}

static int ldr_gate(uint16_t cmd, struct cmd_result *r)
{
	if (ldr_mode != LDR_MENU && !ldr_read_only_cmd(cmd)) {
		if (cmd == 0x0522 || (cmd >= 0x0530 && cmd <= 0x0539))
			r->detail = 1;                     /* L2: APP_DELETE, ESP_* - detail 1 (per the loader spec) */
		r->text = "factory mode: only reading and REBOOT (S8 2.2)";
		return E_STATE;
	}
	if (cmd == C_APP_START_ && (upd_busy() || ldr_q_busy())) {
		r->text = upd_busy() ? "busy: loader update in progress" : "busy: a question is on the screen";
		return E_BUSY;
	}
	return OK;
}
