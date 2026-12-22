/* ---- Decoder view, step UI1 (dpos350p/docs/28_decoder_ui.md): the firmware renders everything as usual; at the end of the frame
 * our compose_present() replaces the scope area (window 5) with our layout, keeps the firmware's open menus intact and presents.
 * The bl gfx_present at FW_PRESENT_CALL is redirected through an 8-byte jump in the image cave (RAM only, gone after reboot). */
#define VIEW_LABEL "DEC"
#ifndef CHIPS_DIR
#define CHIPS_DIR "/decoders/chips"            /* stock-patch variant: -DCHIPS_DIR='"/apps/MCP10"' (the files sit in the variant's
                                                  own folder, installed with it) */
#endif
#include "viewcore.c"                   /* frame composition, popups, text and buttons (shared with lcrview.c) */

/* layout (28 §3) */
#define ST_Y   48
#define ST_H   20
#define GR_Y   68
#define GR_H   120
#define LB_Y   188
#define LB_H   30
#define HD_Y   220
#define HD_H   30
#define PN_Y   250
#define PN_END (SCOPE_Y + SCOPE_H)
#define BTN_DEC_X   876                /* "DEC" in decoder view: right end of the panel header */
#define BTN_DEC_Y   (HD_Y + 2)

static u8 dec_view;                    /* 0 scope (firmware as is), 1 decoder layout */
static u32 dec_seq = 1;                /* +1 on every change of the decoder state (touch or PC) */


/* ---- UI2: what is on each input (28 §3.1–3.2). Samples are screen y * 64 (0..503 px, larger = higher voltage). ---- */

struct chinfo {
	u8 on, present, two_level, clipped, periodic;
	u32 min64, max64, lo64, hi64, thr64;
	u32 rises, falls;
	u64 freq_mhz;                      /* mHz, 0 if unknown */
	u32 duty_x10;                      /* 0.1 % */
};
static struct chinfo ci[2];
static u32 hist[504];


static void analyze(u32 c)
{
	struct chinfo *k = &ci[c];
	const volatile u16 *s = (const volatile u16 *)ch_samples[c];
	u32 n = REG32(FW_POINTS), i, mn = 0xffff, mx = 0, range, b, best_lo = 0, best_hi = 0, lo_bin = 0, hi_bin = 0, mid_cnt = 0;
	u32 first = 0, last = 0, high_in = 0, hyst, state, imin = 0xffffffffu, imax = 0;
	u64 fs;

	k->on = REG8(ch_base_addr[c]) != 0;
	k->present = k->two_level = k->clipped = k->periodic = 0;
	k->rises = k->falls = 0;
	k->freq_mhz = 0;
	k->duty_x10 = 0;
	if (!k->on || n < SCOPE_W || n > 201000u)
		return;
	for (i = 0; i < 504; i++)
		hist[i] = 0;
	for (i = 0; i < n; i++) {
		u32 v = s[i];
		if (v < mn) mn = v;
		if (v > mx) mx = v;
		hist[(v > TOP64 ? TOP64 : v) >> 6]++;
	}
	k->min64 = mn;
	k->max64 = mx;
	k->clipped = mn <= 64 || mx >= TOP64 - 64;
	range = mx - mn;
	/* levels: modes of the lower and upper 40 % of the range; a logic signal has most samples there (as host levels()) */
	for (b = mn >> 6; b <= mx >> 6 && b < 504; b++) {
		u32 v64 = b << 6;
		if (v64 <= mn + range * 2 / 5) {
			if (hist[b] > best_lo) { best_lo = hist[b]; lo_bin = b; }
		} else if (v64 >= mx - range * 2 / 5) {
			if (hist[b] > best_hi) { best_hi = hist[b]; hi_bin = b; }
		} else {
			mid_cnt += hist[b];
		}
	}
	k->two_level = range >= 16 * 64 && best_lo > 8 * (mid_cnt / 8 + 1) / 8 && best_hi > 8 * (mid_cnt / 8 + 1) / 8 &&
	               mid_cnt < n / 5;
	k->lo64 = k->two_level ? lo_bin << 6 : mn;
	k->hi64 = k->two_level ? hi_bin << 6 : mx;
	k->thr64 = (k->lo64 + k->hi64) / 2;
	k->present = range >= REG16(FW_PX_PER_DIV) * 64 / 5;    /* ≥ 0.2 division */
	if (!k->present)
		return;
	/* edges with 10 % hysteresis; period from the first to the last rising edge; duty over whole periods */
	hyst = (k->hi64 - k->lo64) / 10;
	state = s[0] > k->thr64;
	for (i = 1; i < n; i++) {
		u32 v = s[i];
		if (!state && v > k->thr64 + hyst) {
			state = 1;
			if (!k->rises)
				first = i;
			else {                             /* spread of the rise-to-rise intervals: periodic or not */
				u32 iv = i - last;
				if (iv < imin) imin = iv;
				if (iv > imax) imax = iv;
			}
			last = i;
			k->rises++;
		} else if (state && v + hyst < k->thr64) {
			state = 0;
			k->falls++;
		}
		if (k->rises && state)
			high_in++;
	}
	fs = (((u64)REG32(FW_SRATE_MSA + 4) << 32) | REG32(FW_SRATE_MSA));     /* Sa/s × 1000 */
	k->periodic = k->rises >= 3 && (u64)(imax - imin) * 40 <= (u64)imin + imax;   /* spread ≤ 5 % of the mean */
	if (k->rises >= 2 && last > first) {
		u32 periods = k->rises - 1;
		u32 high_part = 0;
		/* recount the high samples inside [first, last) */
		state = 1;
		for (i = first; i < last; i++) {
			u32 v = s[i];
			if (state && v + hyst < k->thr64) state = 0;
			else if (!state && v > k->thr64 + hyst) state = 1;
			high_part += state;
		}
		k->freq_mhz = fs * periods * 1000u / 1000u / (last - first);   /* (Sa/s·1000) · periods / samples = mHz */
		k->duty_x10 = (u32)((u64)high_part * 1000u / (last - first));
	}
	(void)high_in;
}


/* Status of one channel: name, presence dot, then as much as fits in `avail` px — amplitude and frequency always, levels and
 * threshold only if there is room (dropped in that order). */
static void draw_status_ch(u32 c, u32 x, u32 avail)
{
	struct chinfo *k = &ci[c];
	char line[112], *p;
	int level;

	text(x, ST_Y + 2, ch_color[c], c ? "CH2" : "CH1");
	gfx_set_color(!k->on ? C_FLAT : k->clipped ? C_CLIP : k->present ? C_OK : C_FLAT);
	gfx_fill_rect(x + 34, ST_Y + 6, 8, 8);
	if (!k->on) {
		text(x + 48, ST_Y + 2, C_DIM, "off");
		return;
	}
	for (level = 2; level >= 0; level--) {      /* 2: everything, 1: without the threshold, 0: amplitude + frequency */
		p = line;
		if (!k->present) {
			p = put_s(p, "no signal  ");
			p = put_volts(p, code_uv(c, (s32)k->min64));
		} else {
			p = put_volts(p, code_uv(c, (s32)k->hi64) - code_uv(c, (s32)k->lo64));
			if (level >= 1) {
				p = put_s(p, k->two_level ? "  0:" : "  min ");
				p = put_volts(p, code_uv(c, (s32)k->lo64));
				p = put_s(p, k->two_level ? " 1:" : " max ");
				p = put_volts(p, code_uv(c, (s32)k->hi64));
			}
			if (level >= 2) {
				p = put_s(p, "  thr ");
				p = put_volts(p, code_uv(c, (s32)k->thr64));
			}
			if (!k->periodic) {
				p = put_s(p, "  aperiodic");
			} else if (k->freq_mhz) {
				p = put_s(p, "  ");
				p = put_freq(p, k->freq_mhz);
				p = put_s(p, " ");
				p = dec_dec(p, k->duty_x10 / 10);
				*p++ = '.';
				*p++ = (char)('0' + k->duty_x10 % 10);
				*p++ = '%';
			}
			if (k->clipped)
				p = put_s(p, "  CLIP");
		}
		*p = 0;
		if ((u32)gfx_text_width(line) + 48 <= avail)
			break;
	}
	text(x + 48, ST_Y + 2, C_TEXT, line);
}

/* Mini graph lane: min/max per column, auto-scaled to the signal (range + margins), threshold as a dashed line. */
static const u16 *lane_env_min[2], *lane_env_max[2];      /* set: draw these columns instead of the live record */

static void draw_lane(u32 c, u32 lane_y, u32 lane_h)
{
	struct chinfo *k = &ci[c];
	const volatile u16 *s = (const volatile u16 *)ch_samples[c];
	u32 n = REG32(FW_POINTS), col, i, per, lo, hi, span, h = lane_h - 6, x;

	text(4, lane_y + 2, ch_color[c], c ? "CH2" : "CH1");
	if (!k->on || n < SCOPE_W || n > 201000u)
		return;
	span = k->max64 - k->min64;
	if (span < 16 * 64)
		span = 16 * 64;                          /* flat line: keep it in the middle */
	lo = k->min64 > span / 8 ? k->min64 - span / 8 : 0;
	hi = k->max64 + span / 8;
	span = hi - lo;
#define LANE_Y(v) (lane_y + 3 + (u32)((u64)(hi - ((v) < lo ? lo : (v) > hi ? hi : (v))) * h / span))
	if (k->present) {                            /* threshold, dashed */
		gfx_set_color(C_DIM);
		for (x = 40; x < SCOPE_W; x += 12)
			gfx_fill_rect(x, LANE_Y(k->thr64), 6, 1);
	}
	per = n / SCOPE_W;
	gfx_set_color(ch_color[c]);
	for (col = 0; col < SCOPE_W; col++) {
		u32 mn = 0xffff, mx = 0, y0, y1;
		if (lane_env_min[c]) {                 /* decoders: the stable snapshot (sync_and_commit) */
			mn = lane_env_min[c][col];
			mx = lane_env_max[c][col];
		} else
		for (i = col ? col * per - 1 : 0; i < (col + 1) * per; i++) {   /* + last sample of the previous column: edges join */
			u32 v = s[i];
			if (v < mn) mn = v;
			if (v > mx) mx = v;
		}
		y0 = LANE_Y(mx);
		y1 = LANE_Y(mn);
		gfx_fill_rect(col, y0, 1, (int)(y1 - y0 + 1));
	}
#undef LANE_Y
}

/* ---- UI3: panel — protocol picker, tabs, table of pulses with scrolling, statistics (28 §3.4) ---- */
enum { TAB_TABLE, TAB_VALUES, TAB_TERM, TAB_STATS, N_TABS };
static const char *const tab_name[N_TABS] = { "Table", "Values", "Terminal", "Stats" };
enum { P_SOON, P_PULSES, P_UART, P_I2C, P_SPI, P_IR, P_OW, P_LED, P_DHT, P_CAN, P_OOK, P_MB, P_DMX, P_MIDI, P_PS2, P_SWD, P_TM };
static const struct { const char *name; u8 kind, src, mode; } protos[] = {   /* src: bit 0 CH1, bit 1 CH2; mode: SPI mode */
	{ "Pulses CH1", P_PULSES, 1, 0 }, { "Pulses CH2", P_PULSES, 2, 0 }, { "Pulses CH1+2", P_PULSES, 3, 0 },
	{ "UART CH1", P_UART, 1, 0 }, { "UART CH2", P_UART, 2, 0 }, { "UART CH1+2", P_UART, 3, 0 },
	{ "I2C SCL1 SDA2", P_I2C, 3, 0 }, { "SPI m0 CK1 D2", P_SPI, 3, 0 }, { "SPI m3 CK1 D2", P_SPI, 3, 3 },
	{ "1-Wire CH1", P_OW, 1, 0 }, { "CAN CH1", P_CAN, 1, 0 }, { "IR CH1", P_IR, 1, 0 }, { "OOK 433 CH1", P_OOK, 1, 0 },
	{ "WS2812 CH1", P_LED, 1, 0 }, { "DHT CH1", P_DHT, 1, 0 }, { "Modbus CH1", P_MB, 1, 0 }, { "DMX512 CH1", P_DMX, 1, 0 },
	{ "MIDI CH1", P_MIDI, 1, 0 }, { "PS/2 CK1 D2", P_PS2, 3, 0 }, { "SWD CK1 IO2", P_SWD, 3, 0 },
	{ "SPI m1 CK1 D2", P_SPI, 3, 1 }, { "TM1637 CK1 D2", P_TM, 3, 0 },   /* appended: the indices above stay */
};
#define N_PROTOS (sizeof protos / sizeof protos[0])
static u8 dec_tab, dec_proto, picker_open;
static u32 scroll;                             /* first table row shown */

#define MAX_PULSES 4096
struct pulse { u32 start, width; u8 ch, level, partial; };
static struct pulse pulses[MAX_PULSES];
static u32 n_pulses;

/* Pulses of channel c in the current record: between consecutive threshold crossings (10 % hysteresis), first/last partial. */
static void add_pulses(u32 c)
{
	struct chinfo *k = &ci[c];
	const volatile u16 *s = (const volatile u16 *)ch_samples[c];
	u32 n = REG32(FW_POINTS), i, hyst, state, start = 0;

	if (!k->on || !k->present || n < SCOPE_W || n > 201000u)
		return;
	hyst = (k->hi64 - k->lo64) / 10;
	state = s[0] > k->thr64;
	for (i = 1; i < n && n_pulses < MAX_PULSES; i++) {
		u32 v = s[i], flip = state ? v + hyst < k->thr64 : v > k->thr64 + hyst;
		if (flip) {
			pulses[n_pulses++] = (struct pulse){ start, i - start, (u8)c, (u8)state, (u8)(start == 0) };
			start = i;
			state ^= 1;
		}
	}
	if (n_pulses < MAX_PULSES)
		pulses[n_pulses++] = (struct pulse){ start, n - start, (u8)c, (u8)state, 1 };
}

static void make_pulses(void)
{
	u32 src = protos[dec_proto].src, i, j;

	n_pulses = 0;
	if (src & 1)
		add_pulses(0);
	if (src & 2) {
		u32 first2 = n_pulses;
		add_pulses(1);
		if (src & 1)                           /* CH1+2: merge by start time (insertion of the CH2 run, both sorted) */
			for (i = first2; i < n_pulses; i++)
				for (j = i; j > 0 && pulses[j - 1].start > pulses[j].start; j--) {
					struct pulse t = pulses[j];
					pulses[j] = pulses[j - 1];
					pulses[j - 1] = t;
				}
	}
}

/* ---- UI4: protocol decoders (decode.c, shared with the PC tests) ---- */
/* the compiler emits memset for zero-initialised local arrays; no C library in the plugin */
void *memset(void *d, int c, unsigned int n)
{
	unsigned char *p = d;
	while (n--)
		*p++ = (unsigned char)c;
	return d;
}

#include "decode.c"
#include "chips.c"                     /* chip level (28 UI6) */
#define MAX_EDGES  16384
#define MAX_EVENTS 4096
static uint32_t edges[2][MAX_EDGES];
static struct dec_line lines[2];
static struct dec_event events[MAX_EVENTS], ev_live[MAX_EVENTS];
static struct dec_out evout = { events, 0, MAX_EVENTS };       /* what is shown (a stable snapshot, see make_events) */

/* IR Send (below): the button in the header, the frame chosen by a tap on its row */
#define SEND_X 572
#define C_HOLD_IR 0xffd040
#define SEND_W 66
static struct dec_event ir_sel;                 /* the chosen frame (a tap on its row); none: the last one shown */
static u8 ir_sel_ok;
static u32 ir_sent_ms, ir_sent_n;
static u32 send_kind(void);
static struct dec_out live = { ev_live, 0, MAX_EVENTS };       /* what this record decodes to */
static u32 dsp_d0, dsp_len, dsp_synced, dsp_have, dsp_seq, dsp_capture;              /* shown part of the record: [d0, d0 + len) */
static u16 env_min[2][SCOPE_W], env_max[2][SCOPE_W];          /* graph of the shown part, per column */
static uint32_t uart_baud[2];                 /* UART per channel; CAN bit rate and Modbus speed in [0] */
static int mb_parity;

/* Transitions of channel c by its threshold with 10 % hysteresis (the same rule as the pulses). */
static void make_line(u32 c)
{
	struct chinfo *k = &ci[c];
	const volatile u16 *s = (const volatile u16 *)ch_samples[c];
	u32 n = REG32(FW_POINTS), i, hyst, state, m = 0;

	lines[c].t = edges[c];
	lines[c].n = 0;
	lines[c].level0 = 0;
	if (!k->on || n < SCOPE_W || n > 201000u)
		return;
	hyst = k->present ? (k->hi64 - k->lo64) / 10 : 0;
	state = s[0] > k->thr64;
	lines[c].level0 = (u8)state;
	if (!k->present)
		return;
	for (i = 1; i < n && m < MAX_EDGES; i++) {
		u32 v = s[i];
		if (state ? v + hyst < k->thr64 : v > k->thr64 + hyst) {
			edges[c][m++] = i;
			state ^= 1;
		}
	}
	lines[c].n = m;
}

/* Graph of [d0, d0 + len) per column (min/max, joined with the previous column), for both channels. */
static void build_env(u32 d0, u32 len)
{
	u32 c, col, i;

	for (c = 0; c < 2; c++) {
		const volatile u16 *s = (const volatile u16 *)ch_samples[c];
		for (col = 0; col < SCOPE_W; col++) {
			u32 a = d0 + (u32)((u64)col * len / SCOPE_W), b = d0 + (u32)((u64)(col + 1) * len / SCOPE_W), mn = 0xffff, mx = 0;
			if (col && a)
				a--;
			if (b <= a)
				b = a + 1;
			for (i = a; i < b; i++) {
				u32 v = s[i];
				if (v < mn) mn = v;
				if (v > mx) mx = v;
			}
			env_min[c][col] = (u16)mn;
			env_max[c][col] = (u16)mx;
		}
	}
}

/* The FPGA can only trigger on an edge, so every record starts somewhere inside the traffic and the picture jumps. Software
 * "trigger on the pause": find the long idle gaps on the reference line (> 10 shortest pulses — the boundary between
 * messages / transactions) and show a record only when such a gap falls into its first quarter; then show 3/4 of the record
 * from just before the gap's end, times counted from there. Until such a record comes the previous one stays on the screen.
 * A line without long gaps (a square wave, continuous traffic) is shown live, whole. */
static int ir_idle = -1;
static uint32_t chips_fed;                     /* capture_seq of the last record fed to the chip level */
static u32 sync_miss;                          /* records without a usable pause since the protocol / sample rate changed */
static u32 sync_ever, sync_key;                /* a record was synced for these settings (key = protocol + sample rate) */

static void sync_and_commit(u32 n)
{
	const struct dec_line *ref = protos[dec_proto].kind == P_UART && !(protos[dec_proto].src & 1) ? &lines[1] : &lines[0];
	u32 i, shortest = 0xffffffffu, gmax = 0, sync = 0, idle_level = protos[dec_proto].kind == P_SPI ? protos[dec_proto].mode >> 1 : protos[dec_proto].kind == P_LED || protos[dec_proto].kind == P_OOK ? 0 : 1;
	u32 d0, len, k, reach = n / 4, key = dec_proto ^ REG32(FW_SRATE_MSA) << 5;

	if (key != sync_key) {
		sync_key = key;
		sync_ever = 0;
		sync_miss = 0;
	}
	if (protos[dec_proto].kind == P_IR)
		reach = n / 2 + n / 20;                /* IR: messages are long (NEC 68 ms) — sync in the first half (a little past
		                                          the middle: a message started by the trigger begins right there) */
	if (protos[dec_proto].kind == P_IR && ir_idle >= 0)
		idle_level = (u32)ir_idle;             /* IR: either polarity, the one the decoder found */
	/* interval i: from t[i-1] (i = 0: from the record start — a pause cut by the window, its end still starts a message) */
	for (i = 0; i < ref->n; i++) {
		u32 w = ref->t[i] - (i ? ref->t[i - 1] : 0), level = (ref->level0 ^ (i & 1)) & 1;
		if (i && w < shortest)
			shortest = w;
		if (level == idle_level && w > gmax)
			gmax = w;
	}
	if (ref->n < 3 || gmax < 10 * shortest) {   /* no message boundaries: live */
		d0 = 0;
		len = n;
		dsp_synced = 0;
	} else {
		for (i = 0; i < ref->n; i++) {
			u32 w = ref->t[i] - (i ? ref->t[i - 1] : 0), level = (ref->level0 ^ (i & 1)) & 1;
			if (level == idle_level && w * 10 >= gmax * 6) {
				sync = ref->t[i];              /* end of the first long gap = start of a message */
				break;
			}
		}
		if (!sync || sync > reach) {
			/* keep the previous record on the screen; but when the trigger keeps every record in the same unusable phase
			 * (no record synced since the settings changed), do not freeze: after 8 such records show them as they are */
			if (dsp_have && (sync_ever || ++sync_miss < 8))
				return;
			if (sync_miss > 8)
				sync_miss = 8;
			d0 = 0;
			len = n;
			dsp_synced = 0;
		} else {
			d0 = sync - (sync < n / 50 ? sync : n / 50);
			len = protos[dec_proto].kind == P_IR ? n - d0 : n - reach;   /* IR: everything after the start */
			dsp_synced = 1;
			sync_ever = 1;
		}
	}
	for (i = 0, k = 0; i < live.n; i++)        /* events inside the shown part */
		if (ev_live[i].start >= d0 && ev_live[i].start < d0 + len)
			events[k++] = ev_live[i];
	evout.n = k;
	dsp_d0 = d0;
	dsp_len = len;
	dsp_have = 1;
	dsp_seq++;
	dsp_capture = capture_seq;                   /* the record this snapshot comes from */
	build_env(d0, len);
}

static void make_events(void)
{
	u32 n = REG32(FW_POINTS), c, i, j, src = protos[dec_proto].src;
	u64 fs = ((u64)REG32(FW_SRATE_MSA + 4) << 32) | REG32(FW_SRATE_MSA);

	live.n = 0;
	make_line(0);
	make_line(1);
	if (protos[dec_proto].kind != P_UART)
		uart_baud[0] = uart_baud[1] = 0;       /* CAN / Modbus put their own rate in [0] */
	switch (protos[dec_proto].kind) {
	case P_UART:
		for (c = 0; c < 2; c++) {
			u32 first = live.n, bit;
			uart_baud[c] = 0;
			if (!(src >> c & 1) || lines[c].n < 3)
				continue;
			bit = dec_uart_bit(&lines[c], fs, &uart_baud[c]);
			dec_uart(&lines[c], (u8)c, bit, 0, n, &live);
			if (capture_seq != chips_fed)      /* UART devices (PMS5003, MH-Z19, …) of this line */
				ch_feed_uart(ev_live + first, live.n - first, c, REG32(FW_TICK_MS));
			if (c == 1 && first)               /* TX+RX: merge by time */
				for (i = first; i < live.n; i++)
					for (j = i; j > 0 && ev_live[j - 1].start > ev_live[j].start; j--) {
						struct dec_event t = ev_live[j];
						ev_live[j] = ev_live[j - 1];
						ev_live[j - 1] = t;
					}
		}
		chips_fed = capture_seq;
		break;
	case P_I2C:
		dec_i2c(&lines[0], &lines[1], n, &live);
		if (capture_seq != chips_fed) {        /* each record once: the chip state (calibration, registers) builds up */
			chips_fed = capture_seq;
			ch_feed_i2c(ev_live, live.n, REG32(FW_TICK_MS));
		}
		break;
	case P_SPI:
		dec_spi(&lines[0], &lines[1], protos[dec_proto].mode, 1, n, &live);
		if (capture_seq != chips_fed) {        /* MAX7219 (mode 0), HX711 (mode 1) */
			chips_fed = capture_seq;
			ch_feed_spi(ev_live, live.n, protos[dec_proto].mode, REG32(FW_TICK_MS));
		}
		break;
	case P_TM:
		dec_tm1637(&lines[0], &lines[1], n, &live);
		if (capture_seq != chips_fed) {
			chips_fed = capture_seq;
			ch_feed_tm(ev_live, live.n, REG32(FW_TICK_MS));
		}
		break;
	case P_IR:
		ir_idle = dec_ir(&lines[0], 0, fs, n, &live);
		break;
	case P_OW:
		dec_onewire(&lines[0], 0, fs, n, &live);
		if (capture_seq != chips_fed) {
			chips_fed = capture_seq;
			ch_feed_onewire(ev_live, live.n, REG32(FW_TICK_MS));
		}
		break;
	case P_LED:
		dec_ws2812(&lines[0], 0, fs, n, &live);
		break;
	case P_DHT:
		dec_dht(&lines[0], 0, fs, n, &live);
		break;
	case P_CAN:
		dec_can(&lines[0], 0, fs, n, &live, &uart_baud[0]);
		break;
	case P_OOK:
		dec_ook(&lines[0], 0, fs, n, &live);
		break;
	case P_MB:
		mb_parity = dec_modbus(&lines[0], 0, fs, n, &live, &uart_baud[0]);
		break;
	case P_DMX:
		dec_dmx(&lines[0], 0, fs, n, &live);
		break;
	case P_MIDI: {                             /* bytes into the second half of ev_live, messages into the first */
		struct dec_out tmp = { ev_live + MAX_EVENTS / 2, 0, MAX_EVENTS / 2 };
		if (fs)
			dec_uart(&lines[0], 0, (u32)(fs * 256u / 1000u / 31250u), 0, n, &tmp);
		live.max = MAX_EVENTS / 2;
		dec_midi(tmp.ev, tmp.n, 0, &live);
		live.max = MAX_EVENTS;
		break;
	}
	case P_PS2:
		dec_ps2(&lines[0], &lines[1], fs, n, &live);
		break;
	case P_SWD:
		dec_swd(&lines[0], &lines[1], fs, n, &live);
		break;
	}
	sync_and_commit(n);
}

/* samples → time, from the record's sample rate (FW_SRATE_MSA: Sa/s × 1000) */
static u64 samples_ns(u32 n)
{
	u64 fs = ((u64)REG32(FW_SRATE_MSA + 4) << 32) | REG32(FW_SRATE_MSA);
	return fs ? (u64)n * 1000000000000ull / fs : 0;
}

static char *put_time(char *p, u64 ns)
{
	if (ns < 1000u) {
		p = dec_dec(p, (u32)ns);
		return put_s(p, " ns");
	}
	if (ns < 1000000u) {                         /* 12.345 us */
		p = dec_dec(p, (u32)(ns / 1000u));
		*p++ = '.';
		p = put_u3(p, (u32)(ns % 1000u));
		return put_s(p, " us");
	}
	if (ns < 1000000000u) {                      /* 12.345 ms */
		p = dec_dec(p, (u32)(ns / 1000000u));
		*p++ = '.';
		p = put_u3(p, (u32)(ns / 1000u % 1000u));
		return put_s(p, " ms");
	}
	p = dec_dec(p, (u32)(ns / 1000000000u));
	*p++ = '.';
	p = put_u3(p, (u32)(ns / 1000000u % 1000u));
	return put_s(p, " s");
}

#define ROW_H   18
#define TBL_Y   (PN_Y + 4)
#define ROWS_VIS ((PN_END - TBL_Y - ROW_H - 2) / ROW_H)       /* header row + rows */
#define COL_N   8
#define COL_CH  70
#define COL_T   120
#define COL_LV  290
#define COL_W   360
#define BAR_X   (SCOPE_W - 8)

static u32 n_rows(void) { return protos[dec_proto].kind == P_PULSES ? n_pulses : evout.n; }
static u32 max_scroll(void) { return n_rows() > ROWS_VIS ? n_rows() - ROWS_VIS : 0; }

static void draw_pulse_table(void)
{
	char line[48], *p;
	u32 r, i;

	text(COL_N, TBL_Y, C_DIM, "N");
	text(COL_CH, TBL_Y, C_DIM, "ch");
	text(COL_T, TBL_Y, C_DIM, "start");
	text(COL_LV, TBL_Y, C_DIM, "level");
	text(COL_W, TBL_Y, C_DIM, "width");
	gfx_set_color(C_FRAME);
	gfx_fill_rect(0, TBL_Y + ROW_H, SCOPE_W, 1);
	if (scroll > max_scroll())
		scroll = max_scroll();
	if (!n_pulses) {
		text(COL_T, TBL_Y + ROW_H + 8, C_DIM, "no pulses: no signal on the selected channel(s)");
		return;
	}
	for (r = 0; r < ROWS_VIS && scroll + r < n_pulses; r++) {
		const struct pulse *q = &pulses[scroll + r];
		u32 y = TBL_Y + ROW_H + 2 + r * ROW_H;
		p = dec_dec(line, scroll + r + 1);
		*p = 0;
		text(COL_N, y, C_DIM, line);
		text(COL_CH, y, ch_color[q->ch], q->ch ? "2" : "1");
		p = put_time(line, samples_ns(q->start));
		*p = 0;
		text(COL_T, y, C_TEXT, line);
		text(COL_LV, y, q->level ? C_OK : C_DIM, q->level ? "1" : "0");
		p = put_time(line, samples_ns(q->width));
		if (q->partial)
			p = put_s(p, "  (cut by the window)");
		*p = 0;
		text(COL_W, y, q->partial ? C_DIM : C_TEXT, line);
	}
	(void)i;
}

static char *put_hex2(char *p, u32 v) { *p++ = "0123456789ABCDEF"[v >> 4 & 15]; *p++ = "0123456789ABCDEF"[v & 15]; return p; }

/* Event text: what the label lane and the table show. */
static const char *ev_name(const struct dec_event *e)
{
	switch (e->kind) {
	case EV_UART_BYTE: return "byte";
	case EV_I2C_START: return "START";
	case EV_I2C_RESTART: return "RESTART";
	case EV_I2C_STOP: return "STOP";
	case EV_I2C_ADDR: return "address";
	case EV_I2C_DATA: return "data";
	case EV_SPI_BYTE: return "byte";
	case EV_IR_FRAME:
		switch (e->aux & 0xff) {          /* aux: protocol | bits << 8 | carrier kHz << 16 */
		case IR_NEC: return "NEC";
		case IR_SAMSUNG: return "Samsung";
		case IR_SONY: return "Sony";
		case IR_RC5: return "RC5";
		}
		break;
	case EV_IR_REPEAT: return "repeat";
	case EV_OW_RESET: return "reset";
	case EV_OW_BYTE: return "byte";
	case EV_LED: return "LED";
	case EV_DHT: return "DHT";
	case EV_MIDI: {
		u32 st = e->data & 0xff;
		static const char *const voice[8] = { "Note Off", "Note On", "Poly Press", "Control", "Program", "Ch Press", "Pitch Bend",
		                                      "" };
		static const char *const sys[16] = { "SysEx", "Time Code", "Song Pos", "Song Sel", "?", "?", "Tune Req", "SysEx end",
		                                     "Clock", "?", "Start", "Continue", "Stop", "?", "Active Sense", "Reset" };
		if (st < 0xf0)
			return (st & 0xf0) == 0x90 && !(e->data >> 16 & 0x7f) ? "Note Off" : voice[(st >> 4) & 7];
		return sys[st & 15];
	}
	case EV_DMX_BREAK: return "break";
	case EV_DMX_SLOT: return e->aux == 0 ? "start code" : "channel";
	case EV_MB_FRAME: return "frame";
	case EV_CAN_FRAME: return e->aux >> 4 & 1 ? "CAN ext" : "CAN";
	case EV_CAN_DATA: return "data";
	case EV_OOK: return "code";
	case EV_PS2: return "byte";
	case EV_SWD: return (e->aux >> 1 & 1) ? (e->aux >> 2 & 1 ? "AP read" : "AP write") : (e->aux >> 2 & 1 ? "DP read" : "DP write");
	case EV_SWD_RESET: return "line reset";
	case EV_TM_BYTE: return "byte";
	}
	return "?";
}

/* DHT reading: DHT22 — tenths, sign in bit 15 of the temperature; DHT11 — whole values in bytes 0 and 2 (tenths in 1 and 3) */
static char *dht_value(char *p, u32 d, int model)
{
	u32 rh, t, neg = 0;

	if (model == 22) {
		rh = d >> 16;
		t = d & 0x7fff;
		neg = d >> 15 & 1;
	} else {
		rh = (d >> 24) * 10 + (d >> 16 & 0xff) % 10;
		t = (d >> 8 & 0xff) * 10 + (d & 0xff) % 10;
	}
	p = put_s(p, "RH ");
	p = dec_dec(p, rh / 10);
	*p++ = '.';
	*p++ = (char)('0' + rh % 10);
	p = put_s(p, neg ? " %  T -" : " %  T ");
	p = dec_dec(p, t / 10);
	*p++ = '.';
	*p++ = (char)('0' + t % 10);
	return put_s(p, " C");
}

/* DHT11 sends whole values with zero tenths (bytes 1 and 3) — then it is read as DHT11, otherwise as DHT22 */
static int dht_model(u32 d)
{
	return (d >> 16 & 0xff) == 0 && (d & 0xff) == 0 && d >> 24 <= 100 ? 11 : 22;
}

/* 1-Wire: names of the ROM command (first byte after the reset) and of the function after Skip / Match ROM */
static const char *ow_name(u32 idx, u32 b, u32 rom_cmd)
{
	if (idx == 0)
		switch (b) {
		case 0x33: return "Read ROM";
		case 0x55: return "Match ROM";
		case 0xcc: return "Skip ROM";
		case 0xf0: return "Search ROM";
		case 0xec: return "Alarm Search";
		}
	if ((idx == 1 && rom_cmd == 0xcc) || (idx == 9 && rom_cmd == 0x55))
		switch (b) {
		case 0x44: return "Convert T";
		case 0xbe: return "Read Scratchpad";
		case 0x4e: return "Write Scratchpad";
		case 0x48: return "Copy Scratchpad";
		case 0xb8: return "Recall E2";
		case 0xb4: return "Read Power Supply";
		}
	if (idx == 1 && rom_cmd == 0x33)
		return b == 0x28 ? "family 28: DS18B20" : b == 0x10 ? "family 10: DS18S20" : b == 0x22 ? "family 22: DS1822"
		     : b == 0x01 ? "family 01: DS2401" : "family";
	if (idx == 8 && rom_cmd == 0x33)
		return "ROM CRC";
	return 0;
}

static char *put_hexn(char *p, u32 v, u32 digits)
{
	while (digits--)
		*p++ = "0123456789ABCDEF"[v >> (4 * digits) & 15];
	return p;
}

static char *put_note(char *p, u32 note)
{
	static const char *const nm[12] = { "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B" };
	p = put_s(p, nm[note % 12]);
	if (note < 12)
		return put_s(p, "-1");
	return dec_dec(p, note / 12 - 1);
}

/* PS/2 scan code set 2: the common keys */
static const char *ps2_name(u32 b)
{
	static const u8 code[] = { 0x1c, 0x32, 0x21, 0x23, 0x24, 0x2b, 0x34, 0x33, 0x43, 0x3b, 0x42, 0x4b, 0x3a, 0x31, 0x44, 0x4d,
	                           0x15, 0x2d, 0x1b, 0x2c, 0x3c, 0x2a, 0x1d, 0x22, 0x35, 0x1a,
	                           0x45, 0x16, 0x1e, 0x26, 0x25, 0x2e, 0x36, 0x3d, 0x3e, 0x46 };
	static const char keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	static char one[8];
	u32 i;

	for (i = 0; i < sizeof code; i++)
		if (code[i] == b) {
			put_s(one, "key  ");
			one[4] = keys[i];
			one[5] = 0;
			return one;
		}
	switch (b) {
	case 0xf0: return "release (next code)";
	case 0xe0: return "extended (next code)";
	case 0x29: return "Space";
	case 0x5a: return "Enter";
	case 0x76: return "Esc";
	case 0x66: return "Backspace";
	case 0x0d: return "Tab";
	case 0x12: return "Left Shift";
	case 0x59: return "Right Shift";
	case 0x14: return "Ctrl";
	case 0x11: return "Alt";
	case 0x58: return "Caps Lock";
	case 0x75: return "Up (after E0)";
	case 0x72: return "Down (after E0)";
	case 0x6b: return "Left (after E0)";
	case 0x74: return "Right (after E0)";
	case 0xaa: return "self-test passed";
	case 0xfa: return "ACK";
	case 0xfe: return "resend";
	case 0xee: return "echo";
	}
	return 0;
}

static const char *mb_fn(u32 fn)
{
	switch (fn & 0x7f) {
	case 1: return "Read Coils";
	case 2: return "Read Discrete Inputs";
	case 3: return "Read Holding Registers";
	case 4: return "Read Input Registers";
	case 5: return "Write Single Coil";
	case 6: return "Write Single Register";
	case 15: return "Write Multiple Coils";
	case 16: return "Write Multiple Registers";
	case 23: return "Read/Write Registers";
	}
	return "function";
}

static const char *swd_reg(u32 req)
{
	u32 a = req >> 1 & 0xc, ap = req >> 1 & 1, rd = req >> 2 & 1;
	if (ap)
		return a == 0 ? "CSW / AP 0x0" : a == 4 ? "TAR / AP 0x4" : a == 0xc ? "DRW / AP 0xC" : "AP 0x8";
	switch (a) {
	case 0: return rd ? "IDCODE" : "ABORT";
	case 4: return "CTRL/STAT";
	case 8: return rd ? "RESEND" : "SELECT";
	}
	return rd ? "RDBUFF" : "DP 0xC";
}

static char *ev_value(char *p, const struct dec_event *e, int with_char)
{
	if (e->kind == EV_I2C_START || e->kind == EV_I2C_RESTART || e->kind == EV_I2C_STOP || e->kind == EV_IR_REPEAT)
		return p;
	if (e->kind == EV_OW_RESET)
		return put_s(p, e->aux ? "presence" : "no answer");
	if (e->kind == EV_DMX_BREAK || e->kind == EV_SWD_RESET)
		return p;
	if (e->kind == EV_MIDI) {
		u32 st = e->data & 0xff, d1 = e->data >> 8 & 0x7f, d2 = e->data >> 16 & 0x7f;
		if (st >= 0xf0)
			return st == 0xf0 ? put_s(dec_dec(p, e->aux), " bytes") : st == 0xf2 ? dec_dec(p, d1 | d2 << 7) : p;
		p = put_s(p, "ch ");
		p = dec_dec(p, (st & 15) + 1);
		*p++ = ' ';
		switch (st >> 4) {
		case 0x8: case 0x9: case 0xa:
			p = put_note(p, d1);
			p = put_s(p, " v ");
			return dec_dec(p, d2);
		case 0xb:
			p = put_s(p, "CC ");
			p = dec_dec(p, d1);
			p = put_s(p, " = ");
			return dec_dec(p, d2);
		case 0xe:
			return dec_dec(p, d1 | d2 << 7);
		}
		return dec_dec(p, d1);
	}
	if (e->kind == EV_DMX_SLOT) {
		if (e->aux && e->aux < 0xffff) {
			p = dec_dec(p, e->aux);
			p = put_s(p, ": ");
			return dec_dec(p, e->data);
		}
		p = put_s(p, "0x");
		return put_hex2(p, e->data);
	}
	if (e->kind == EV_MB_FRAME) {
		p = put_s(p, "addr ");
		p = dec_dec(p, e->data & 0xff);
		p = put_s(p, " fn ");
		return dec_dec(p, e->data >> 8 & 0xff);
	}
	if (e->kind == EV_CAN_FRAME) {
		p = put_s(p, "ID ");
		p = put_hexn(p, e->data, e->aux >> 4 & 1 ? 8 : 3);
		p = put_s(p, " DLC ");
		return dec_dec(p, e->aux & 15);
	}
	if (e->kind == EV_CAN_DATA) {
		u32 k;
		for (k = 0; k < (e->aux & 0xff); k++) {
			p = put_hex2(p, e->data >> (24 - 8 * k));
			*p++ = ' ';
		}
		return p;
	}
	if (e->kind == EV_OOK) {
		p = put_s(p, "0x");
		return put_hexn(p, e->data, ((e->aux & 0xff) + 3) / 4 > 8 ? 8 : ((e->aux & 0xff) + 3) / 4);
	}
	if (e->kind == EV_SWD) {
		if (e->aux >> 8 != 1)
			return put_s(p, e->aux >> 8 == 2 ? "WAIT" : e->aux >> 8 == 4 ? "FAULT" : "no ACK");
		p = put_s(p, "0x");
		return put_hexn(p, e->data, 8);
	}
	if (e->kind == EV_LED) {                     /* sent as G, R, B */
		p = put_s(p, "R ");
		p = put_hex2(p, e->data >> 8);
		p = put_s(p, " G ");
		p = put_hex2(p, e->data >> 16);
		p = put_s(p, " B ");
		return put_hex2(p, e->data);
	}
	if (e->kind == EV_DHT)
		return dht_value(p, e->data, dht_model(e->data));
	if (e->kind == EV_IR_FRAME) {                /* address and command */
		u32 a, c, ext = 0, d = e->data;
		switch (e->aux & 0xff) {
		case IR_NEC:
		case IR_SAMSUNG:
			a = d & 0xff;
			ext = (e->aux & 0xff) == IR_NEC && ((d ^ d >> 8) & 0xff) != 0xff;
			if (ext)
				a = d & 0xffff;              /* extended NEC: 16-bit address */
			c = d >> 16 & 0xff;
			break;
		case IR_SONY: a = d >> 7; c = d & 0x7f; ext = a > 0xff; break;
		default: a = d >> 6 & 0x1f; c = d & 0x3f; break;      /* RC5 */
		}
		p = put_s(p, "A ");
		if (ext)
			p = put_hex2(p, a >> 8);
		p = put_hex2(p, a);
		p = put_s(p, " C ");
		p = put_hex2(p, c);
		if ((e->aux & 0xff) == IR_RC5)
			p = put_s(p, d >> 11 & 1 ? " T1" : " T0");
		return p;
	}
	p = put_s(p, "0x");
	p = put_hex2(p, e->data);
	if (e->kind == EV_I2C_ADDR)
		p = put_s(p, e->aux ? " R" : " W");
	if (with_char && e->kind == EV_UART_BYTE && e->data >= 32 && e->data < 127) {
		p = put_s(p, "   ");               /* the firmware font has no quote marks */
		*p++ = (char)e->data;
	}
	return p;
}

static void draw_events_table(void)
{
	char line[64], *p;
	u32 r;

	text(COL_N, TBL_Y, C_DIM, "N");
	text(COL_CH, TBL_Y, C_DIM, "ch");
	text(COL_T, TBL_Y, C_DIM, "start");
	text(COL_LV, TBL_Y, C_DIM, "event");
	text(COL_W + 40, TBL_Y, C_DIM, "value");
	text(COL_W + 220, TBL_Y, C_DIM, "info");
	gfx_set_color(C_FRAME);
	gfx_fill_rect(0, TBL_Y + ROW_H, SCOPE_W, 1);
	if (!evout.n) {
		text(COL_T, TBL_Y + ROW_H + 8, C_DIM, protos[dec_proto].kind == P_UART ? "nothing decoded: no UART frames (idle high, 8N1)"
		                                                                        : protos[dec_proto].kind == P_IR ? "nothing decoded: no NEC / Samsung / Sony / RC5 frames"
		     : protos[dec_proto].kind == P_OW ? "nothing decoded: no 1-Wire reset / slots (idle high, standard speed)"
		     : protos[dec_proto].kind == P_LED ? "nothing decoded: no WS2812 bits (idle low, 800 kHz)"
		     : protos[dec_proto].kind == P_DHT ? "nothing decoded: no DHT start + answer + 40 bits"
		     : protos[dec_proto].kind == P_CAN ? "nothing decoded: no CAN frames (RX of a transceiver, recessive high)"
		     : protos[dec_proto].kind == P_OOK ? "nothing decoded: no sync + bits (receiver output, carrier high)"
		     : protos[dec_proto].kind == P_MB ? "nothing decoded: no Modbus RTU frames (8E1 / 8N1, auto speed)"
		     : protos[dec_proto].kind == P_DMX ? "nothing decoded: no DMX512 (250 kbaud, break)"
		     : protos[dec_proto].kind == P_MIDI ? "nothing decoded: no MIDI (31250 baud, idle high)"
		     : protos[dec_proto].kind == P_PS2 ? "nothing decoded: no PS/2 frames (CLK on CH1, DATA on CH2)"
		     : protos[dec_proto].kind == P_SWD ? "nothing decoded: no SWD requests (SWCLK on CH1, SWDIO on CH2)"
		     : "nothing decoded on the selected lines");
		return;
	}
	for (r = 0; r < ROWS_VIS && scroll + r < evout.n; r++) {
		const struct dec_event *e = &events[scroll + r];
		u32 y = TBL_Y + ROW_H + 2 + r * ROW_H, color = e->flags & (DF_FRAME | DF_NACK | DF_CHECK) ? C_CLIP : C_TEXT;
		if (ir_sel_ok && e->kind == ir_sel.kind && (e->kind == EV_IR_FRAME || e->kind == EV_OOK) && e->data == ir_sel.data &&
		    e->aux == ir_sel.aux) {
			gfx_set_color(C_BTN_ON);                 /* the frame chosen for Send */
			gfx_fill_rect(0, y - 1, SCOPE_W - 12, ROW_H);
		}
		p = dec_dec(line, scroll + r + 1);
		*p = 0;
		text(COL_N, y, C_DIM, line);
		if (protos[dec_proto].kind == P_UART)
			text(COL_CH, y, ch_color[e->line & 1], e->line ? "2" : "1");
		p = put_time(line, samples_ns(e->start - dsp_d0));
		*p = 0;
		text(COL_T, y, C_TEXT, line);
		text(COL_LV, y, color, ev_name(e));
		p = ev_value(line, e, 1);
		*p = 0;
		text(COL_W + 40, y, color, line);
		p = line;
		if (e->flags & DF_FRAME) p = put_s(p, "framing error ");
		if ((e->flags & DF_NACK) && e->kind != EV_CAN_FRAME && e->kind != EV_SWD) p = put_s(p, "NACK ");
		else if (e->kind == EV_I2C_ADDR || e->kind == EV_I2C_DATA) p = put_s(p, "ACK ");
		if (e->flags & DF_CUT) p = put_s(p, "cut by the window ");
		if (e->kind == EV_SPI_BYTE) {
			p = put_s(p, "frame ");
			p = dec_dec(p, e->aux & 0xffffff);
			if (e->aux >> 24) {
				p = put_s(p, "  ");
				p = dec_dec(p, e->aux >> 24);
				p = put_s(p, " bits");
			}
		}
		if (e->flags & DF_CHECK) p = put_s(p, e->kind == EV_DHT ? "checksum failed " : "check failed ");
		if (e->kind == EV_OW_BYTE) {
			u32 k = scroll + r, rom = 0;
			const char *nm;
			while (k > 0 && events[k - 1].kind == EV_OW_BYTE)
				k--;                         /* first byte after the reset: the ROM command */
			if (events[k].aux == 0)
				rom = events[k].data;
			nm = ow_name(e->aux, e->data, rom);
			if (nm) {
				p = put_s(p, nm);
				*p++ = ' ';
			}
		}
		if (e->kind == EV_MB_FRAME) {
			u32 fn = e->data >> 8 & 0xff, len = e->data >> 16, a = e->aux;
			if (e->flags & DF_FRAME) p = put_s(p, "char error ");
			if (fn & 0x80) {
				p = put_s(p, "exception ");
				p = dec_dec(p, a & 0xff);
				*p++ = ' ';
			}
			p = put_s(p, mb_fn(fn));
			if (!(fn & 0x80) && fn >= 1 && fn <= 6 && len == 8) {      /* request: start address and count / value */
				p = put_s(p, (fn == 5 || fn == 6) ? "  reg " : "  from ");
				p = dec_dec(p, (a & 0xff) << 8 | (a >> 8 & 0xff));
				p = put_s(p, (fn == 5 || fn == 6) ? " = " : " n ");
				p = dec_dec(p, (a >> 16 & 0xff) << 8 | a >> 24);
			} else if (!(fn & 0x80) && fn <= 4 && len == 5 + (a & 0xff)) {   /* response: byte count, first register */
				p = put_s(p, "  ");
				p = dec_dec(p, a & 0xff);
				p = put_s(p, " bytes  first ");
				p = dec_dec(p, (a >> 8 & 0xff) << 8 | (a >> 16 & 0xff));
			}
			p = put_s(p, "  len ");
			p = dec_dec(p, len);
		}
		if (e->kind == EV_CAN_FRAME) {
			if (e->aux >> 5 & 1) p = put_s(p, "remote ");
			if (e->flags & DF_NACK) p = put_s(p, "no ACK ");
			if (e->flags & DF_FRAME) p = put_s(p, "stuff / form error ");
		}
		if (e->kind == EV_OOK) {
			p = dec_dec(p, e->aux & 0xff);
			p = put_s(p, " bits  T ");
			p = dec_dec(p, e->aux >> 8);
			p = put_s(p, " us");
		}
		if (e->kind == EV_PS2) {
			const char *nm = ps2_name(e->data);
			if (e->flags & DF_FRAME) p = put_s(p, "stop bit ");
			if (nm) p = put_s(p, nm);
		}
		if (e->kind == EV_SWD) {
			p = put_s(p, swd_reg(e->aux));
			if (e->flags & DF_CHECK) p = put_s(p, "  parity");
		}
		if (e->kind == EV_DHT) {
			p = put_s(p, dht_model(e->data) == 11 ? "DHT11   as DHT22: " : "DHT22   as DHT11: ");
			p = dht_value(p, e->data, dht_model(e->data) == 11 ? 22 : 11);
		}
		if (e->kind == EV_IR_FRAME) {
			p = dec_dec(p, e->aux >> 8 & 0xff);
			p = put_s(p, " bits");
		}
		if ((e->kind == EV_IR_FRAME || e->kind == EV_IR_REPEAT) && e->aux >> 16) {
			p = put_s(p, "  carrier ");
			p = dec_dec(p, e->aux >> 16 & 0xff);
			p = put_s(p, " kHz");
		}
		*p = 0;
		if (e->kind == EV_LED) {                 /* the colour itself */
			gfx_set_color((e->data >> 8 & 0xff) << 16 | (e->data >> 16 & 0xff) << 8 | (e->data & 0xff));
			gfx_fill_rect(COL_W + 220, y + 2, 40, ROW_H - 5);
			gfx_set_color(C_DIM);
			gfx_fill_rect(COL_W + 220, y + ROW_H - 3, 40, 1);
			p = put_s(line, "LED ");
			p = dec_dec(p, e->aux);
			if (e->flags & DF_CUT)
				p = put_s(p, "  cut by the window");
			*p = 0;
			text(COL_W + 270, y, e->flags ? C_CLIP : C_DIM, line);
			continue;
		}
		text(COL_W + 220, y, e->flags ? C_CLIP : C_DIM, line);
	}
}

static void draw_table(void)
{
	if (protos[dec_proto].kind == P_PULSES)
		draw_pulse_table();
	else
		draw_events_table();
	if (n_rows() > ROWS_VIS) {                   /* scroll bar */
		u32 h = PN_END - TBL_Y - ROW_H - 4, bh = h * ROWS_VIS / n_rows(), by;
		if (bh < 12)
			bh = 12;
		by = TBL_Y + ROW_H + 2 + (h - bh) * scroll / max_scroll();
		gfx_set_color(0x303030);
		gfx_fill_rect(BAR_X, TBL_Y + ROW_H + 2, 6, (int)h);
		gfx_set_color(C_DIM);
		gfx_fill_rect(BAR_X, by, 6, (int)bh);
	}
}

/* Label lane between the graph and the panel: one block per event at its time, its value when it fits. */
static void draw_labels(void)
{
	u32 n = REG32(FW_POINTS), i;
	char line[24], *p;

	if (protos[dec_proto].kind == P_PULSES || !n || !dsp_len)
		return;
	for (i = 0; i < evout.n; i++) {
		const struct dec_event *e = &events[i];
		if (e->kind == EV_CAN_DATA)
			continue;                          /* same span as its frame: the frame's label only */
		u32 x0 = (u32)((u64)(e->start - dsp_d0) * SCOPE_W / dsp_len), x1 = (u32)((u64)(e->end > dsp_d0 ? e->end - dsp_d0 : 0) * SCOPE_W / dsp_len), w;
		u32 color = e->flags & (DF_FRAME | DF_NACK | DF_CHECK) ? C_CLIP : e->kind == EV_I2C_START || e->kind == EV_I2C_RESTART ? C_OK
		          : e->kind == EV_I2C_STOP ? 0x8080ff : e->kind == EV_I2C_ADDR ? 0xffa040 : ch_color[e->line & 1];
		if (x1 >= SCOPE_W)
			x1 = SCOPE_W - 1;
		w = x1 > x0 ? x1 - x0 : 1;
		if (w < 3) {                             /* too narrow: a tick */
			gfx_set_color(color);
			gfx_fill_rect(x0, LB_Y + 4, 2, LB_H - 8);
			continue;
		}
		gfx_set_color(color);
		gfx_fill_rect(x0, LB_Y + 4, (int)w, 2);
		gfx_fill_rect(x0, LB_Y + LB_H - 6, (int)w, 2);
		gfx_fill_rect(x0, LB_Y + 4, 1, LB_H - 8);
		gfx_fill_rect(x0 + w - 1, LB_Y + 4, 1, LB_H - 8);
		p = ev_value(line, e, 0);
		if (p == line)                           /* no value: S / P for I2C, else the event's name */
			p = put_s(line, e->kind == EV_I2C_STOP ? "P" : e->kind <= EV_I2C_STOP ? "S" : ev_name(e));
		*p = 0;
		if ((u32)gfx_text_width(line) + 4 < w)
			text(x0 + 3, LB_Y + 8, color, line);
	}
}

/* Terminal: the bytes of the UART as text, both channels in their colours, wrapped at the panel width. */
static void draw_terminal(void)
{
	static char row[160];
	u32 i, x = COL_N, y, rows = (PN_END - TBL_Y) / ROW_H, line_no = 0, total_lines = 1, cw = 9;

	if (protos[dec_proto].kind != P_UART) {
		text(COL_N, TBL_Y + 8, C_DIM, "Terminal shows UART text: choose UART CH1 / CH2 / CH1+2.");
		return;
	}
	/* count lines first, then draw the last `rows` of them */
	for (i = 0, x = COL_N; i < evout.n; i++) {
		u32 ch = events[i].data;
		if (events[i].flags & DF_CUT)
			continue;                          /* cut by the end of the record: not a character */
		if (ch == '\n' || x + cw > SCOPE_W - 12) {
			total_lines++;
			x = COL_N;
			if (ch == '\n')
				continue;
		}
		x += cw;
	}
	line_no = total_lines > rows ? total_lines - rows : 0;
	(void)row;
	for (i = 0, x = COL_N, y = 0; i < evout.n; i++) {
		u32 ch = events[i].data;
		char one[2] = { 0, 0 };
		if (events[i].flags & DF_CUT)
			continue;
		if (ch == '\n' || x + cw > SCOPE_W - 12) {
			y++;
			x = COL_N;
			if (ch == '\n')
				continue;
		}
		if (y >= line_no) {
			one[0] = ch >= 32 && ch < 127 ? (char)ch : ch == '\r' ? ' ' : '.';
			text(x, TBL_Y + (y - line_no) * ROW_H, ch_color[events[i].line & 1], one);
		}
		x += cw;
	}
}

static void draw_stats(void)
{
	char line[112], *p;
	u32 c, lv, y = TBL_Y;

	if (protos[dec_proto].kind != P_PULSES) {
		u32 i, cnt[32] = { 0 }, err = 0;
		for (i = 0; i < evout.n; i++) {
			cnt[events[i].kind & 31]++;
			err += (events[i].flags & (DF_FRAME | DF_NACK | DF_CHECK)) != 0;
		}
		p = put_s(line, protos[dec_proto].name);
		p = put_s(p, ":  events ");
		p = dec_dec(p, evout.n);
		p = put_s(p, "   errors / NACK ");
		p = dec_dec(p, err);
		*p = 0;
		text(COL_N, y, C_TEXT, line);
		y += ROW_H;
		for (c = 0; c < 2 && protos[dec_proto].kind == P_UART; c++)
			if (protos[dec_proto].src >> c & 1) {
				p = put_s(line, c ? "CH2 speed " : "CH1 speed ");
				p = uart_baud[c] ? dec_dec(p, uart_baud[c]) : put_s(p, "-");
				p = put_s(p, " baud (auto)   bytes ");
				for (i = 0, lv = 0; i < evout.n; i++)
					lv += events[i].line == c;
				p = dec_dec(p, lv);
				*p = 0;
				text(COL_N, y, ch_color[c], line);
				y += ROW_H;
			}
		if (protos[dec_proto].kind == P_I2C) {
			p = put_s(line, "START ");
			p = dec_dec(p, cnt[EV_I2C_START] + cnt[EV_I2C_RESTART]);
			p = put_s(p, "   STOP ");
			p = dec_dec(p, cnt[EV_I2C_STOP]);
			p = put_s(p, "   addresses ");
			p = dec_dec(p, cnt[EV_I2C_ADDR]);
			p = put_s(p, "   data bytes ");
			p = dec_dec(p, cnt[EV_I2C_DATA]);
			*p = 0;
			text(COL_N, y, C_TEXT, line);
			y += ROW_H;
		}
		if (protos[dec_proto].kind == P_OW || protos[dec_proto].kind == P_LED || protos[dec_proto].kind == P_DHT) {
			u32 pres = 0;
			for (i = 0; i < evout.n; i++)
				pres += events[i].kind == EV_OW_RESET && events[i].aux;
			p = line;
			if (protos[dec_proto].kind == P_OW) {
				p = put_s(p, "resets ");
				p = dec_dec(p, cnt[EV_OW_RESET]);
				p = put_s(p, "   with presence ");
				p = dec_dec(p, pres);
				p = put_s(p, "   bytes ");
				p = dec_dec(p, cnt[EV_OW_BYTE]);
			} else if (protos[dec_proto].kind == P_LED) {
				p = put_s(p, "LEDs ");
				p = dec_dec(p, cnt[EV_LED]);
				p = put_s(p, "   bit 1.25 us, G R B, MSB first");
			} else {
				p = put_s(p, "readings ");
				p = dec_dec(p, cnt[EV_DHT]);
				p = put_s(p, "   DHT22 tenths / DHT11 whole values");
			}
			*p = 0;
			text(COL_N, y, C_TEXT, line);
			y += ROW_H;
		}
		if (protos[dec_proto].kind >= P_CAN) {
			p = line;
			switch (protos[dec_proto].kind) {
			case P_CAN:
				p = put_s(p, "bit rate ");
				p = uart_baud[0] ? dec_dec(p, uart_baud[0]) : put_s(p, "-");
				p = put_s(p, " (auto)   frames ");
				p = dec_dec(p, cnt[EV_CAN_FRAME]);
				break;
			case P_MB:
				p = put_s(p, "speed ");
				p = uart_baud[0] ? dec_dec(p, uart_baud[0]) : put_s(p, "-");
				p = put_s(p, mb_parity == 2 ? " baud 8E1 (auto)   frames " : " baud 8N1 (auto)   frames ");
				p = dec_dec(p, cnt[EV_MB_FRAME]);
				break;
			case P_DMX:
				p = put_s(p, "packets ");
				p = dec_dec(p, cnt[EV_DMX_BREAK]);
				p = put_s(p, "   slots ");
				p = dec_dec(p, cnt[EV_DMX_SLOT]);
				p = put_s(p, "   250 kbaud 8N2");
				break;
			case P_MIDI:
				p = put_s(p, "messages ");
				p = dec_dec(p, cnt[EV_MIDI]);
				p = put_s(p, "   31250 baud");
				break;
			case P_OOK:
				p = put_s(p, "codes ");
				p = dec_dec(p, cnt[EV_OOK]);
				break;
			case P_PS2:
				p = put_s(p, "bytes ");
				p = dec_dec(p, cnt[EV_PS2]);
				p = put_s(p, "   device to host, set 2 names");
				break;
			case P_TM:
				p = put_s(p, "bytes ");
				p = dec_dec(p, cnt[EV_TM_BYTE]);
				p = put_s(p, "   LSB first, CLK on CH1, DIO on CH2");
				break;
			case P_SWD:
				p = put_s(p, "transfers ");
				p = dec_dec(p, cnt[EV_SWD]);
				p = put_s(p, "   line resets ");
				p = dec_dec(p, cnt[EV_SWD_RESET]);
				break;
			}
			*p = 0;
			text(COL_N, y, C_TEXT, line);
			y += ROW_H;
		}
		if (protos[dec_proto].kind == P_IR) {
			p = put_s(line, "frames ");
			p = dec_dec(p, cnt[EV_IR_FRAME]);
			p = put_s(p, "   repeat codes ");
			p = dec_dec(p, cnt[EV_IR_REPEAT]);
			p = put_s(p, "   input: IR receiver output (TSOP), either polarity");
			*p = 0;
			text(COL_N, y, C_TEXT, line);
			y += ROW_H;
		}
		p = put_s(line, "edges CH1 ");
		p = dec_dec(p, lines[0].n);
		p = put_s(p, "  CH2 ");
		p = dec_dec(p, lines[1].n);
		p = put_s(p, "   window ");
		p = put_time(p, samples_ns(REG32(FW_POINTS)));
		*p = 0;
		text(COL_N, y + ROW_H / 2, C_DIM, line);
		return;
	}

	for (c = 0; c < 2; c++) {
		struct chinfo *k = &ci[c];
		if (!(protos[dec_proto].src >> c & 1))
			continue;
		text(COL_N, y, ch_color[c], c ? "CH2" : "CH1");
		if (!k->on || !k->present) {
			text(COL_CH + 20, y, C_DIM, k->on ? "no signal" : "off");
			y += ROW_H * 2;
			continue;
		}
		p = line;
		p = put_s(p, "f ");
		p = k->freq_mhz ? put_freq(p, k->freq_mhz) : put_s(p, "-");
		p = put_s(p, "   duty ");
		p = dec_dec(p, k->duty_x10 / 10);
		*p++ = '.';
		*p++ = (char)('0' + k->duty_x10 % 10);
		p = put_s(p, " %   edges ");
		p = dec_dec(p, k->rises);
		*p++ = '/';
		p = dec_dec(p, k->falls);
		*p = 0;
		text(COL_CH + 20, y, C_TEXT, line);
		y += ROW_H;
		for (lv = 0; lv < 2; lv++) {           /* whole pulses only */
			u32 i, cnt = 0, mn = 0xffffffffu, mx = 0;
			u64 sum = 0;
			for (i = 0; i < n_pulses; i++)
				if (pulses[i].ch == c && pulses[i].level == lv && !pulses[i].partial) {
					u32 w = pulses[i].width;
					cnt++;
					sum += w;
					if (w < mn) mn = w;
					if (w > mx) mx = w;
				}
			p = line;
			p = put_s(p, lv ? "level 1: " : "level 0: ");
			p = dec_dec(p, cnt);
			if (cnt) {
				p = put_s(p, "  min ");
				p = put_time(p, samples_ns(mn));
				p = put_s(p, "  avg ");
				p = put_time(p, samples_ns((u32)(sum / cnt)));
				p = put_s(p, "  max ");
				p = put_time(p, samples_ns(mx));
			}
			*p = 0;
			text(COL_CH + 20, y, C_TEXT, line);
			y += ROW_H;
		}
		y += ROW_H / 2;
	}
	p = put_s(line, "window ");
	p = put_time(p, samples_ns(REG32(FW_POINTS)));
	*p = 0;
	text(COL_N, PN_END - ROW_H - 2, C_DIM, line);
}

/* Protocol picker: a grid over the panel, like the firmware's popup menus. */
#define PK_COLS 4
#define PK_W    220
#define PK_H    34
#define PK_X0   12
#define PK_Y0   (PN_Y + 8)
static void draw_picker(void)
{
	u32 i;

	gfx_set_color(0x202020);
	gfx_fill_rect(0, HD_Y + HD_H, SCOPE_W, PN_END - HD_Y - HD_H);
	for (i = 0; i < N_PROTOS; i++) {
		u32 x = PK_X0 + i % PK_COLS * (PK_W + 12), y = PK_Y0 + i / PK_COLS * (PK_H + 8);
		char line[40], *p = put_s(line, protos[i].name);
		if (!(protos[i].kind != P_SOON))
			p = put_s(p, " (soon)");
		*p = 0;
		gfx_set_color(i == dec_proto ? C_BTN_ON : (protos[i].kind != P_SOON) ? C_BTN : 0x262626);
		gfx_fill_rect(x, y, PK_W, PK_H);
		text(x + 10, y + 8, (protos[i].kind != P_SOON) ? C_TEXT : 0x707070, line);
	}
}

static int picker_hit(u32 x, u32 y)
{
	u32 i;

	for (i = 0; i < N_PROTOS; i++) {
		u32 bx = PK_X0 + i % PK_COLS * (PK_W + 12), by = PK_Y0 + i / PK_COLS * (PK_H + 8);
		if (x >= bx && x < bx + PK_W && y >= by && y < by + PK_H)
			return (int)i;
	}
	return -1;
}

#define PROTO_X 4
#define PROTO_W 170
#define TAB_X0  186
#define TAB_W   92
#define TAB_STEP 96

static void draw_header(void)
{
	char line[40], *p;
	u32 i;

	gfx_set_color(C_FRAME);
	gfx_fill_rect(0, HD_Y, SCOPE_W, 1);
	gfx_set_color(C_BAR);
	gfx_fill_rect(0, HD_Y + 1, SCOPE_W, HD_H - 1);
	p = put_s(line, protos[dec_proto].name);
	p = put_s(p, " v");
	*p = 0;
	button_w(PROTO_X, BTN_DEC_Y, PROTO_W, line, picker_open ? 1 : 0);
	for (i = 0; i < N_TABS; i++)
		button_w(TAB_X0 + i * TAB_STEP, BTN_DEC_Y, TAB_W, tab_name[i], i == dec_tab);
	if (send_kind())
		button_w(SEND_X, BTN_DEC_Y, SEND_W, "Send", ir_sel_ok);
	if (send_kind() && ir_sent_n && REG32(FW_TICK_MS) - ir_sent_ms < 2000)
		text(BTN_DEC_X - 230, BTN_DEC_Y + 4, C_HOLD_IR, "sent");
	else if (protos[dec_proto].kind != P_PULSES)
		text(BTN_DEC_X - 230, BTN_DEC_Y + 4, dsp_synced ? C_OK : C_DIM, dsp_synced ? "sync: pause" : "live");
	p = put_s(line, "frame ");
	p = dec_dec(p, view_last_ms);
	*p++ = '/';
	p = dec_dec(p, view_max_ms);
	p = put_s(p, " ms");
	*p = 0;
	text(BTN_DEC_X - 120, BTN_DEC_Y + 4, C_DIM, line);
	button(BTN_DEC_X, BTN_DEC_Y, "DEC", 1);
}

/* ---- UI6: Values — cards of the recognised chips (chips.c) ---- */
static struct ch_card cards[CH_MAX_DEV];
static u32 chips_loaded;
static uint32_t chips_err_line;
static char chips_err_file[40];

#define CARD_W 468
#define CARD_GAP 14

static void draw_card_text(const struct ch_card *c, u32 x, u32 y)
{
	u32 r, j, w = c->cols * 11u + 12;

	gfx_set_color(0x183018);                   /* a text display: green glass */
	gfx_fill_rect(x, y, w, c->rows * ROW_H + 8);
	for (r = 0; r < c->rows; r++)
		for (j = 0; j < c->cols && c->item[r][j]; j++) {
			char one[2] = { c->item[r][j], 0 };
			if (one[0] != ' ')
				text(x + 6 + j * 11, y + 4 + r * ROW_H, 0xb0ffb0, one);
		}
}

static void draw_card_bitmap(const struct ch_card *c, u32 x, u32 y)
{
	u32 row, col;

	gfx_set_color(0x000000);
	gfx_fill_rect(x, y, 256 + 4, c->height * 2u + 4);
	gfx_set_color(0x80d0ff);
	for (row = 0; row < c->height; row++)       /* horizontal runs of lit pixels, ×2 */
		for (col = 0; col < 128;) {
			u32 start;
			while (col < 128 && !(c->bitmap[(row >> 3) * 128 + col] >> (row & 7) & 1))
				col++;
			start = col;
			while (col < 128 && (c->bitmap[(row >> 3) * 128 + col] >> (row & 7) & 1))
				col++;
			if (col > start)
				gfx_fill_rect(x + 2 + start * 2, y + 2 + row * 2, (col - start) * 2, 2);
		}
}

static void draw_values(void)
{
	char line[80], *p;
	u32 n, i, j, x = COL_N, y = TBL_Y, h;

	if (!chips_loaded) {
		text(COL_N, TBL_Y + 8, C_DIM, "No chip descriptions on the disk (" CHIPS_DIR "/*.chip, read only here).");
		text(COL_N, TBL_Y + 8 + ROW_H, C_DIM, "Writing there is not allowed.");
		if (chips_err_file[0]) {
			p = put_s(line, "syntax error: ");
			p = put_s(p, chips_err_file);
			p = put_s(p, " line ");
			p = dec_dec(p, (u32)chips_err_line);
			*p = 0;
			text(COL_N, TBL_Y + 8 + 2 * ROW_H, C_CLIP, line);
		}
		return;
	}
	if (protos[dec_proto].kind != P_I2C && protos[dec_proto].kind != P_UART && protos[dec_proto].kind != P_OW &&
	    protos[dec_proto].kind != P_SPI && protos[dec_proto].kind != P_TM) {
		text(COL_N, TBL_Y + 8, C_DIM, "Chip values work with I2C, UART, 1-Wire, SPI and TM1637: choose one of them.");
		return;
	}
	n = ch_cards(cards, CH_MAX_DEV, REG32(FW_TICK_MS));
	if (!n) {
		u32 k2 = protos[dec_proto].kind;
		u32 bus = k2 == P_I2C ? 0 : k2 == P_UART ? 1 : k2 == P_OW ? 2 : k2 == P_SPI ? 3 : 4;
		p = put_s(line, bus == 0 ? "No I2C devices answered yet (" : bus == 1 ? "No UART sensor frames yet ("
		                : bus == 2 ? "No 1-Wire devices yet (" : bus == 3 ? "No SPI devices yet (" : "No TM1637 traffic yet (");
		p = dec_dec(p, ch_count_bus(bus));
		p = put_s(p, " descriptions for this bus).");
		*p = 0;
		text(COL_N, TBL_Y + 8, C_DIM, line);
		return;
	}
	for (i = 0; i < n; i++) {
		const struct ch_card *c = &cards[i];
		h = c->kind == CK_TEXT ? (u32)c->rows * ROW_H + 12 : c->kind == CK_BITMAP ? (u32)c->height * 2u + 8
		  : (u32)(c->n_items + 1) / 2 * ROW_H;
		h += ROW_H + CARD_GAP;
		if (c->kind == CK_FIELDS && !c->n_items)
			h = 2 * ROW_H + CARD_GAP;
		if (y + h > PN_END) {                  /* next column */
			if (x > COL_N)
				break;
			x = COL_N + CARD_W + CARD_GAP;
			y = TBL_Y;
		}
		p = put_s(line, c->title);
		p = put_s(p, "  ");
		p = put_s(p, c->where);
		p = put_s(p, c->chip < 0 ? "" : c->sure ? "  confirmed" : "  by address");
		p = put_s(p, "   ");
		p = dec_dec(p, c->age_ms / 1000);
		p = put_s(p, " s ago");
		*p = 0;
		gfx_set_color(0x262626);
		gfx_fill_rect(x - 4, y, CARD_W, ROW_H);
		text(x, y + 1, c->chip < 0 ? C_DIM : c->sure ? C_OK : C_TEXT, line);
		y += ROW_H + 2;
		if (c->kind == CK_TEXT) {
			draw_card_text(c, x, y);
		} else if (c->kind == CK_BITMAP) {
			draw_card_bitmap(c, x, y);
		} else if (!c->n_items) {
			p = put_s(line, c->chip < 0 ? "no description for this address;  transactions " : "transactions ");
			p = dec_dec(p, c->n_tx);
			*p = 0;
			text(x, y, C_DIM, line);
		} else {
			for (j = 0; j < c->n_items; j++)    /* two columns of values */
				text(x + (j & 1) * (CARD_W / 2), y + (j / 2) * ROW_H, C_TEXT, c->item[j]);
		}
		y += h - ROW_H - 2;
	}
}

static void draw_panel(void)
{
	if (picker_open) {
		draw_picker();
		return;
	}
	switch (dec_tab) {
	case TAB_TABLE: draw_table(); break;
	case TAB_STATS: draw_stats(); break;
	case TAB_TERM: draw_terminal(); break;
	case TAB_VALUES: draw_values(); break;
	}
}

static void draw_decoder(void)
{
	u32 c, lanes = 0, lane[2], y;

	for (c = 0; c < 2; c++) {
		analyze(c);
		if (ci[c].on)
			lane[lanes++] = c;
	}
	gfx_set_color(C_BG);
	gfx_fill_rect(SCOPE_X, SCOPE_Y, SCOPE_W, SCOPE_H);
	gfx_set_font((const void *)fonts[0]);
	/* status bar: one half per channel */
	gfx_set_color(C_BAR);
	gfx_fill_rect(0, ST_Y, SCOPE_W, ST_H);
	if (ci[1].on) {                            /* both on: half each; CH2 off: a small corner for it */
		draw_status_ch(0, 4, SCOPE_W / 2 - 8);
		draw_status_ch(1, SCOPE_W / 2 + 4, SCOPE_W / 2 - 8);
	} else {
		draw_status_ch(0, 4, SCOPE_W - 110);
		draw_status_ch(1, SCOPE_W - 96, 92);
	}
	make_pulses();
	make_events();
	for (c = 0; c < 2; c++) {
		int snap = protos[dec_proto].kind != P_PULSES && dsp_have;
		lane_env_min[c] = snap ? env_min[c] : 0;
		lane_env_max[c] = snap ? env_max[c] : 0;
	}
	/* mini graph: one lane per enabled channel */
	for (c = 0, y = GR_Y; c < lanes; c++, y += GR_H / lanes) {
		if (c) {
			gfx_set_color(C_FRAME);
			gfx_fill_rect(0, y, SCOPE_W, 1);
		}
		draw_lane(lane[c], y, GR_H / lanes);
	}
	gfx_set_color(C_FRAME);
	gfx_fill_rect(0, LB_Y, SCOPE_W, 1);
	draw_labels();
	draw_header();
	draw_panel();
}



/* ---- IR Send (24 INSTR 6): a received frame → the generator keyed by GEN_KEY (square carrier, output parked low) ----
 * Timings as the decoder expects: NEC 9000/4500 + 32 × (560, 560 | 1690) + 560; Samsung 4500/4500 the same; Sony 2400/600 +
 * bits × (1200 | 600, 600), three frames 45 ms apart; RC5 Manchester 889 µs halves, MSB first ("1" = off then on). */

static u32 ir_encode(u32 proto, u32 data, u32 bits, u32 *lead)
{
	u32 n = 0, k, i, used;
#define K_PUT(us) do { if (n < KEY_MAX) key_us[n++] = (u16)(us); } while (0)
	*lead = 2000;
	switch (proto) {
	case IR_NEC:
	case IR_SAMSUNG:
		K_PUT(proto == IR_NEC ? 9000 : 4500);
		K_PUT(4500);
		for (k = 0; k < 32; k++) {
			K_PUT(560);
			K_PUT(data >> k & 1 ? 1690 : 560);
		}
		K_PUT(560);
		K_PUT(2000);
		break;
	case IR_SONY:
		if (bits != 15 && bits != 20)
			bits = 12;
		for (i = 0; i < 3; i++) {
			K_PUT(2400);
			K_PUT(600);
			used = 3000;
			for (k = 0; k < bits; k++) {
				u32 m = data >> k & 1 ? 1200 : 600;
				K_PUT(m);
				K_PUT(600);
				used += m + 600;
			}
			if (i < 2 && n)
				key_us[n - 1] = (u16)(45000 - used + 600);   /* frames start 45 ms apart */
		}
		key_us[n - 1] = 2000;
		break;
	case IR_RC5: {
		u32 run = 0, cur = 0, first = 1;
		if (bits != 14)
			bits = 14;
		for (k = bits; k-- > 0;) {
			u32 b = data >> k & 1, h;
			for (h = 0; h < 2; h++) {
				u32 lv = b ? h : !h;             /* "1": off then on */
				if (lv == cur) {
					run += 889;
					continue;
				}
				if (first && !cur)
					*lead += run;                /* leading "off" halves */
				else
					K_PUT(run);
				first = 0;
				cur = lv;
				run = 889;
			}
		}
		if (cur)
			K_PUT(run);
		K_PUT(2000);
		break;
	}
	default:
		return 0;
	}
#undef K_PUT
	return n;
}

/* Square carrier on the generator (amplitude and offset as set), then the frame now (the main loop waits ~70..140 ms). */
/* GEN_KEY list for one long "on" (split into 65 535 µs pieces joined by zero steps — no restart), then the "off" tail */
static void key_one_on(u32 on_us, u32 tail_us)
{
	key_n = 0;
	do {
		u32 c = on_us > 65535 ? 65535 : on_us;
		if (key_n)
			key_us[key_n++] = 0;
		key_us[key_n++] = (u16)c;
		on_us -= c;
	} while (on_us && key_n + 3 < KEY_MAX);
	key_us[key_n++] = (u16)tail_us;
}

/* Without a carrier (a TSOP-like line, wired to a receiver's output, or the analyzer's own test): the frame as our own waveform —
 * a 3 ms idle head, the frame (marks = active level), idle up to the period (Sony: frames 45 ms apart, 3 of them); start at
 * address 0, stop in the head of the next period: the stopped output holds the idle level. active_low: idle 3 V, mark 0 V. */
#define BB_HEAD 3000u
static int ir_send_bb(u32 proto, u32 lead, u32 n, u32 active_low, u32 record_lead)
{
	u32 i, k, content = 0, reps = 1, per_min, f, N = 1900, span, pos, head, frame_n = n - 1, on_us;
	u64 per_ns, t_ns = 0;

	if (proto == IR_SONY) {                      /* one frame: up to the gap before the second one */
		for (i = 1; i < n; i += 2)
			if (key_us[i] >= 10000)
				break;
		frame_n = i;
		reps = 3;
	}
	for (i = 0; i < frame_n; i++)
		content += key_us[i];
	head = BB_HEAD + (lead > 2000 ? lead - 2000 : 0);      /* RC5: its leading "off" halves */
	per_min = proto == IR_SONY ? 45000 : head + content + 10000;
	if (per_min < head + content + 3000)
		per_min = head + content + 3000;
	f = 1000000u / per_min;
	if (!f)
		f = 1;
	per_ns = 1000000000ull / f;
	REG8(GEN_WAVE) = 1;
	REG32(GEN_FREQ) = f;
	REG32(GEN_AMPL) = 3000;                      /* 0 … 3 V */
	REG32(GEN_OFFSET) = 1500;
	REG32(GEN_DUTY) = 500;
	gen_apply();
	span = REG32(FW_GEN_SPAN);
	if (span == 0 || span > 0x3000)
		span = 8000;
	{
		u16 hi = (u16)(0x2000 + span), lo = (u16)(0x2000 - span), idle = active_low ? hi : lo, mark = active_low ? lo : hi;
		u32 seg_end, lvl = 0;
		pos = 0;
		t_ns = (u64)head * 1000;
		seg_end = (u32)(t_ns * N / per_ns);
		while (pos < seg_end && pos < N)
			REG16(FW_GEN_BUF + 2 * pos++) = idle;
		for (k = 0; k < frame_n; k++, lvl ^= 1) {
			t_ns += (u64)key_us[k] * 1000;
			seg_end = (u32)((t_ns * N + per_ns / 2) / per_ns);
			while (pos < seg_end && pos < N)
				REG16(FW_GEN_BUF + 2 * pos++) = (k & 1) ? idle : mark;
		}
		while (pos < N)
			REG16(FW_GEN_BUF + 2 * pos++) = idle;
		(void)lvl;
	}
	REG16(FW_GEN_N) = (u16)N;
	gen_upload();                                /* plays from address 0: the idle head */
	key_method = 0;
	key_flags = 0;
	key_us[0] = 0;
	key_us[1] = 0;
	key_n = 2;
	key_lead = 0;
	key_run();                                   /* stop at once, still in the head: idle */
	on_us = (u32)((reps * per_ns + (u64)BB_HEAD * 500) / 1000);   /* the frames, then half of the next head */
	key_one_on(on_us, record_lead ? 60000 : 2000);
	key_lead = record_lead ? record_lead : 1000;
	if (record_lead) {
		key_flags = 16 | 32;
		key_pending = 1;
	} else {
		key_run();
	}
	return (int)on_us;
}

/* mode: 0 with the carrier (an IR LED), 1 without — TSOP-like (idle high), 2 without — active high */
static int ir_send_ex(u32 proto, u32 data, u32 bits, u32 khz, u32 record_lead, u32 mode)
{
	static const u8 def_khz[5] = { 0, 38, 38, 40, 36 };
	u32 lead, n;

	if (proto < 1 || proto > 4 || mode > 2)
		return -1;
	if (!khz || khz > 100)
		khz = def_khz[proto];
	n = ir_encode(proto, data, bits, &lead);
	if (!n)
		return -1;
	if (mode) {
		int r = ir_send_bb(proto, lead, n, mode == 1, record_lead);
		ir_sent_ms = REG32(FW_TICK_MS);
		ir_sent_n++;
		return r < 0 ? r : (int)n;
	}
	REG8(GEN_WAVE) = 1;                          /* square */
	REG32(GEN_FREQ) = khz * 1000;
	REG32(GEN_DUTY) = 500;
	gen_apply();
	key_method = 0;
	key_flags = 8 | 64;                          /* park low, restart and stop low first */
	key_lead = lead;
	key_n = (u16)n;
	if (record_lead) {                           /* for a self-test: in the next acquisition wait, after the pre-trigger part */
		key_flags |= 16 | 32;                    /* STOP after it, skip a stale record */
		key_lead = record_lead;
		key_us[n - 1] = 60000;                   /* a long tail: the record finishes inside the run, before STOP */
		key_pending = 1;
	} else {
		key_run();
	}
	ir_sent_ms = REG32(FW_TICK_MS);
	ir_sent_n++;
	return (int)n;
}

/* as received: with the carrier if it was seen, else as a TSOP output */
static int ir_send(u32 proto, u32 data, u32 bits, u32 khz) { return ir_send_ex(proto, data, bits, khz, 0, khz ? 0 : 1); }

/* the frame to send: the chosen one, else the last IR frame / OOK code shown */
static u32 send_kind(void) { return protos[dec_proto].kind == P_IR ? EV_IR_FRAME : protos[dec_proto].kind == P_OOK ? EV_OOK : 0; }

static const struct dec_event *ir_pick(void)
{
	u32 i, k = send_kind();
	if (ir_sel_ok && ir_sel.kind == k)
		return &ir_sel;
	for (i = evout.n; i-- > 0;)
		if (k && events[i].kind == k)
			return &events[i];
	return 0;
}

/* ---- OOK 433 MHz Send: the code to a transmitter module's DATA input (0 / 3 V; the module makes the carrier) ----
 * One period in the generator buffer: the sync's low part (31 T, padded so the period has a whole-hertz rate), the bits MSB
 * first ("1" = 3 T high + 1 T low, "0" = 1 T + 3 T), the sync pulse (T high) — as dec_ook reads it. GEN_KEY: start at address
 * 0, play repeats + 1 periods, stop inside the next low part — the stopped output holds a low sample: the transmitter is off. */
static int ook_send(u32 code, u32 bits, u32 t_us, u32 repeats, u32 record_lead)
{
	u32 units, k, f, n, i, b, span = 8000, pos = 0, on_us;
	u64 per_ns;

	if (bits < 8 || bits > 32 || t_us < 80 || t_us > 2000 || !repeats || repeats > 50)
		return -1;
	units = 32 + 4 * bits;
	k = 1900 / units;                            /* samples per T (room left for the padding) */
	if (!k)
		return -1;
	f = (u32)(1000000ull * k / ((u64)units * t_us * k));   /* frames per second, rounded down */
	if (!f)
		f = 1;
	n = (u32)((1000000ull * k + (u64)f * t_us / 2) / ((u64)f * t_us));   /* samples in a period with T exact */
	if (n > 2000 || n < units * k)
		return -1;
	REG8(GEN_WAVE) = 1;                          /* square path; then our own buffer */
	REG32(GEN_FREQ) = f;
	REG32(GEN_AMPL) = 3000;                      /* 0 … 3 V logic */
	REG32(GEN_OFFSET) = 1500;
	REG32(GEN_DUTY) = 500;
	gen_apply();
	span = REG32(FW_GEN_SPAN);
	if (span == 0 || span > 0x3000)
		span = 8000;
#define OOK_PUT(level, cnt) do { for (i = 0; i < (cnt) && pos < n; i++) REG16(FW_GEN_BUF + 2 * pos++) = (u16)(level ? 0x2000 + span : 0x2000 - span); } while (0)
	/* the period starts low (the sync's low part): stopped at the start or between frames, the output is low — the transmitter
	 * is off; the sync pulse ends the period, so the first frame has no sync before it — one extra frame */
	OOK_PUT(0, n - units * k + 31 * k);          /* sync low + the padding */
	for (b = bits; b-- > 0;) {
		u32 one = code >> b & 1;
		OOK_PUT(1, (one ? 3 : 1) * k);
		OOK_PUT(0, (one ? 1 : 3) * k);
	}
	OOK_PUT(1, k);                               /* the next frame's sync pulse */
#undef OOK_PUT
	REG16(FW_GEN_N) = (u16)n;
	per_ns = 1000000000ull / f;
	gen_upload();
	key_method = 0;
	key_flags = 0;
	key_us[0] = 0;
	key_us[1] = 0;
	key_n = 2;
	key_lead = 0;
	key_run();                                   /* stop at once: low */
	/* repeats + 1 periods, then a quarter of the next period's low part */
	on_us = (u32)(((repeats + 1) * per_ns + (per_ns * 8 * k) / n) / 1000);
	key_lead = record_lead ? record_lead : 1000;
	key_one_on(on_us, record_lead ? 60000 : 2000);
	if (record_lead) {
		key_flags = 16 | 32;
		key_pending = 1;
	} else {
		key_run();
	}
	ir_sent_ms = REG32(FW_TICK_MS);
	ir_sent_n++;
	return (int)on_us;
}

/* Touches: our buttons in both views; in the decoder view every touch inside our area is ours (unless a firmware menu is open —
 * then the firmware handles everything, so a tap outside its menu still closes it). A finger moved by more than DRAG_MIN over
 * the table scrolls it (rows follow the finger); otherwise the release is a tap. Runs after touch_step (MCP taps too). */
#define DRAG_MIN 10
static u8 touch_ours, dragging;
static u32 press_scroll;


static void dec_tap(u32 x, u32 y)
{
	u32 i;
	int k;

	if (in_rect(x, y, BTN_DEC_X, BTN_DEC_Y, BTN_W, BTN_H)) {
		dec_view = 0;
		picker_open = 0;
		dec_seq++;
		win_invalidate(1, 0x14);               /* the firmware redraws its panels over our layout */
		return;
	}
	if (in_rect(x, y, PROTO_X, BTN_DEC_Y, PROTO_W, BTN_H)) {
		picker_open ^= 1;
		return;
	}
	if (picker_open) {
		k = picker_hit(x, y);
		if (k >= 0 && (protos[k].kind != P_SOON)) {
			dec_proto = (u8)k;
			dec_seq++;
			scroll = 0;
		}
		if (k < 0 || (protos[k].kind != P_SOON))
			picker_open = 0;                   /* a tap beside the grid closes it; "soon" items keep it open */
		return;
	}
	for (i = 0; i < N_TABS; i++)
		if (in_rect(x, y, TAB_X0 + i * TAB_STEP, BTN_DEC_Y, TAB_W, BTN_H)) {
			dec_tab = (u8)i;
			dec_seq++;
			return;
		}
	if (send_kind() && in_rect(x, y, SEND_X, BTN_DEC_Y, SEND_W, BTN_H)) {
		const struct dec_event *e = ir_pick();
		if (e && e->kind == EV_IR_FRAME)
			ir_send(e->aux & 0xff, e->data, e->aux >> 8 & 0xff, e->aux >> 16 & 0xff);
		else if (e)
			ook_send(e->data, e->aux & 0xff, e->aux >> 8, 8, 0);
		return;
	}
	if (send_kind() && dec_tab == TAB_TABLE && y >= TBL_Y + ROW_H + 2 && y < PN_END) {
		u32 k = scroll + (y - TBL_Y - ROW_H - 2) / ROW_H;      /* a row: choose this frame for Send (again: unchoose) */
		if (k < evout.n && events[k].kind == send_kind()) {
			int same = ir_sel_ok && ir_sel.data == events[k].data && ir_sel.aux == events[k].aux;
			ir_sel = events[k];
			ir_sel_ok = !same;
			dec_seq++;
		}
	}
}

static void dec_touch(void)
{
	static struct rect pr[8];
	u8 ev = REG8(FW_TOUCH_EVENT), down = REG8(FW_TOUCH_DOWN);
	u32 x = REG16(FW_TOUCH_PRESS_X), y = REG16(FW_TOUCH_PRESS_X + 2), cy = REG16(FW_TOUCH_CUR_X + 2);

	if (ev == 1) {                             /* press: decide whether this touch is ours */
		touch_ours = 0;
		if (popups(pr, 8))
			return;
		if (dec_view ? in_rect(x, y, SCOPE_X, SCOPE_Y, SCOPE_W, SCOPE_H) : in_rect(x, y, BTN_SCOPE_X, BTN_SCOPE_Y, BTN_W, BTN_H)) {
			touch_ours = 1;
			dragging = 0;
			press_scroll = scroll;
		}
	}
	if (!touch_ours)
		return;
	if (ev)
		REG8(FW_TOUCH_EVENT) = 0;              /* the touch is ours */
	if (down && dec_view && !picker_open && dec_tab == TAB_TABLE && y >= PN_Y) {
		int d = (int)cy - (int)y;
		if (d > DRAG_MIN || d < -DRAG_MIN) {   /* finger up → later rows, like any list */
			int t = (int)press_scroll - d / ROW_H;
			dragging = 1;
			scroll = t < 0 ? 0 : (u32)t > max_scroll() ? max_scroll() : (u32)t;
		}
	}
	if (ev == 2) {
		touch_ours = 0;
		if (dragging)
			return;
		if (!dec_view) {
			dec_view = 1;
			dec_seq++;
		}
		else
			dec_tap(x, y);
	}
}



/* ---- UI6: chip descriptions from the disk (read only: nothing is written to the instrument's flash) ---- */
static void chips_reload(void)
{
	u32 n, len;

	ch_clear();
	chips_loaded = 0;
	chips_err_file[0] = 0;
	if (ff_opendir(fdir, CHIPS_DIR) != 0)
		return;
	for (;;) {
		const char *nm = (const char *)finf + FILINFO_FNAME;
		char path[FILE_PATH], *p;
		u32 k;
		int r;
		if (ff_readdir(fdir, finf) != 0 || !nm[0])
			break;
		if (finf[FILINFO_FATTRIB] & 0x10)
			continue;
		for (k = 0; nm[k]; k++)
			;
		if (k < 5 || !((nm[k - 5] == '.') && (nm[k - 4] | 0x20) == 'c' && (nm[k - 3] | 0x20) == 'h' &&
		               (nm[k - 2] | 0x20) == 'i' && (nm[k - 1] | 0x20) == 'p'))
			continue;                          /* only NAME.chip */
		if (k + sizeof CHIPS_DIR + 1 >= sizeof path)
			continue;
		p = put_s(path, CHIPS_DIR "/");
		p = put_s(p, nm);
		*p = 0;
		if (ff_open(ffil, path, FA_READ) != 0)
			continue;
		len = fsize(ffil);
		if (len > sizeof fbuf || ff_read(ffil, fbuf, len, &n) != 0 || n != len) {
			ff_close(ffil);
			continue;
		}
		ff_close(ffil);
		r = ch_load((const char *)fbuf, len, &chips_err_line);
		if (r < 0) {
			if (!chips_err_file[0]) {          /* the first broken file is shown */
				for (k = 0; nm[k] && k + 1 < sizeof chips_err_file; k++)
					chips_err_file[k] = nm[k];
				chips_err_file[k] = 0;
			}
			continue;
		}
		chips_loaded += (u32)r;
	}
	ff_closedir(fdir);
}

/* ---- UI5: the decoder over the protocol (28 §4; 21 §5.8) ----
 *   DECODE_PROTOS                  → u8 n, n × { u8 kind, u8 src, u8 len, name }   (kind 0 = not ready yet)
 *   DECODE_SET  u8 mask, u8 proto, u8 tab, u8 view   (mask bit 0 proto, 1 tab, 2 view) → state as DECODE_GET
 *   DECODE_GET                     → state (40 bytes, see decode_state)
 *   DECODE_EVENTS u32 from, u16 max → u32 snap_seq, u32 total, u16 count, u16 0, u32 window start, count × 20-byte event
 * Decoding runs while the decoder view is on (it is part of drawing); the events are the shown snapshot. */
#define C_DECODE_PROTOS 0x0600
#define C_DECODE_SET    0x0601
#define C_DECODE_GET    0x0602
#define C_DECODE_EVENTS 0x0603
#define C_DECODE_VALUES 0x0604                 /* → u16 chips loaded, u16 0, text (chips.h ch_values_text) */
#define C_DECODE_CHIPS  0x0605                 /* reload /decoders/chips → u16 loaded, u16 error line, error file\0, names\n */
#define C_IR_SEND       0x0606                 /* u8 protocol (0: the frame chosen on the screen / the last shown), u8 bits, u8 carrier kHz
                                                  (0: by protocol), u8 mode (0 carrier, 1 no carrier idle high as TSOP, 2 no carrier
                                                  active high, 0xFF as received), u32 data as the decoder gives it, [u32 record lead µs: queue
                                                  for the next acquisition and STOP after it — a self-test] → u8 protocol, bits, kHz, 0,
                                                  u16 durations, u16 0, u32 sent total µs, u32 max lateness µs */
#define C_OOK_SEND      0x0607                 /* u32 code (MSB first), u8 bits (0: the code chosen on the screen / the last shown), u8 repeats,
                                                  u16 T µs, [u32 record lead µs] → u32 code, u8 bits, u8 repeats, u16 T, u32 on µs, u32 frame rate Hz */

static void decode_state(uint8_t *o)
{
	u64 fs = ((u64)REG32(FW_SRATE_MSA + 4) << 32) | REG32(FW_SRATE_MSA);
	u32 i;

	for (i = 0; i < 48; i++)
		o[i] = 0;
	o[0] = dec_proto; o[1] = dec_tab; o[2] = dec_view; o[3] = (uint8_t)dsp_synced;
	put32(o + 4, dec_seq);
	put32(o + 8, dsp_seq);
	put32(o + 12, protos[dec_proto].kind == P_PULSES ? n_pulses : evout.n);
	put32(o + 16, dsp_d0);
	put32(o + 20, dsp_len);
	put32(o + 24, (u32)fs);
	put32(o + 28, (u32)(fs >> 32));
	put32(o + 32, uart_baud[0]);
	put32(o + 36, uart_baud[1]);
	put32(o + 40, dsp_capture);                  /* the snapshot's record and the current one: equal = the snapshot is fresh */
	put32(o + 44, capture_seq);
}

static int decview_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *o = r->out;
	u32 i, k, from, max, total;

	switch (cmd) {
	case C_OOK_SEND: {
		u32 code, bits, rep, t;
		int on;
		if (n < 8)
			return E_BAD_LEN;
		code = get32(p);
		bits = p[4];
		rep = p[5] ? p[5] : 8;
		t = get16(p + 6);
		if (!bits) {
			const struct dec_event *e = protos[dec_proto].kind == P_OOK ? ir_pick() : 0;
			if (!e) {
				r->text = "no OOK code on the screen (bits 0)";
				return E_BAD_ARG;
			}
			code = e->data;
			bits = e->aux & 0xff;
			t = t ? t : e->aux >> 8;
		}
		on = ook_send(code, bits, t ? t : 350, rep, n >= 12 ? get32(p + 8) : 0);
		if (on < 0) {
			r->text = "bits 8..32, T 80..2000 us, repeats 1..50";
			return E_BAD_ARG;
		}
		put32(o, code);
		o[4] = (uint8_t)bits;
		o[5] = (uint8_t)rep;
		o[6] = (uint8_t)(t ? t : 350);
		o[7] = (uint8_t)((t ? t : 350) >> 8);
		put32(o + 8, (u32)on);
		put32(o + 12, REG32(GEN_FREQ));
		r->out_len = 16;
		return OK;
	}
	case C_IR_SEND: {
		u32 proto, data, bits, khz, mode;
		int k2;
		if (n < 8)
			return E_BAD_LEN;
		proto = p[0];
		bits = p[1];
		khz = p[2];
		mode = p[3];
		data = get32(p + 4);
		if (!proto) {
			const struct dec_event *e = protos[dec_proto].kind == P_IR ? ir_pick() : 0;
			if (!e) {
				r->text = "no IR frame on the screen (protocol 0)";
				return E_BAD_ARG;
			}
			proto = e->aux & 0xff;
			bits = e->aux >> 8 & 0xff;
			if (mode == 0xff)                    /* as received */
				mode = e->aux >> 16 & 0xff ? 0 : 1;
			khz = khz ? khz : e->aux >> 16 & 0xff;
			data = e->data;
		}
		if (mode == 0xff)
			mode = 0;
		k2 = ir_send_ex(proto, data, bits, khz, n >= 12 ? get32(p + 8) : 0, mode);
		if (k2 < 0) {
			r->text = "protocol 1 NEC, 2 Samsung, 3 Sony, 4 RC5";
			return E_BAD_ARG;
		}
		o[0] = (uint8_t)proto;
		o[1] = (uint8_t)bits;
		o[2] = (uint8_t)(mode ? 0 : REG32(GEN_FREQ) / 1000);
		o[3] = 0;
		o[4] = (uint8_t)k2;
		o[5] = (uint8_t)(k2 >> 8);
		o[6] = o[7] = 0;
		put32(o + 8, key_total);
		put32(o + 12, key_late);
		r->out_len = 16;
		return OK;
	}
	case C_DECODE_PROTOS:
		o[0] = (uint8_t)N_PROTOS;
		for (i = 0, k = 1; i < N_PROTOS; i++) {
			const char *nm = protos[i].name;
			u32 len = 0;
			while (nm[len])
				len++;
			o[k++] = protos[i].kind;
			o[k++] = protos[i].src;
			o[k++] = (uint8_t)len;
			for (u32 j = 0; j < len; j++)
				o[k++] = (uint8_t)nm[j];
		}
		r->out_len = k;
		return OK;
	case C_DECODE_SET:
		if (n < 4)
			return E_BAD_LEN;
		if ((p[0] & 1 && (p[1] >= N_PROTOS || protos[p[1]].kind == P_SOON)) || (p[0] & 2 && p[2] >= N_TABS)) {
			r->text = "protocol not ready / no such tab";
			return E_BAD_ARG;
		}
		if (p[0] & 1 && dec_proto != p[1]) {
			dec_proto = p[1];
			scroll = 0;
			dsp_have = 0;                      /* a new protocol: no snapshot yet */
			dec_seq++;
		}
		if (p[0] & 2 && dec_tab != p[2]) {
			dec_tab = p[2];
			dec_seq++;
		}
		if (p[0] & 4 && dec_view != (p[3] != 0)) {
			dec_view = p[3] != 0;
			picker_open = 0;
			if (!dec_view)
				win_invalidate(1, 0x14);
			dec_seq++;
		}
		decode_state(o);
		r->out_len = 48;
		return OK;
	case C_DECODE_GET:
		decode_state(o);
		r->out_len = 48;
		return OK;
	case C_DECODE_EVENTS:
		if (n < 6)
			return E_BAD_LEN;
		from = get32(p);
		max = get16(p + 4);
		total = protos[dec_proto].kind == P_PULSES ? n_pulses : evout.n;
		put32(o, dsp_seq);
		put32(o + 4, total);
		put32(o + 12, dsp_d0);                 /* the snapshot's own window: times of these events count from here */
		for (i = 0, k = 16; from + i < total && i < max && k + 20 <= MAX_RESP; i++, k += 20) {
			if (protos[dec_proto].kind == P_PULSES) {      /* pulses as events: kind 0, level in data, partial in flags */
				const struct pulse *q = &pulses[from + i];
				put32(o + k, q->start); put32(o + k + 4, q->start + q->width);
				o[k + 8] = 0; o[k + 9] = q->ch; o[k + 10] = q->partial ? DF_CUT : 0; o[k + 11] = 0;
				put32(o + k + 12, q->level); put32(o + k + 16, q->width);
			} else {
				const struct dec_event *e = &events[from + i];
				put32(o + k, e->start); put32(o + k + 4, e->end);
				o[k + 8] = e->kind; o[k + 9] = e->line; o[k + 10] = e->flags; o[k + 11] = 0;
				put32(o + k + 12, e->data); put32(o + k + 16, e->aux);
			}
		}
		put16(o + 8, i);
		put16(o + 10, 0);
		r->out_len = k;
		return OK;
	case C_DECODE_VALUES:
		put16(o, (uint16_t)chips_loaded);
		put16(o + 2, 0);
		r->out_len = 4 + ch_values_text((char *)o + 4, MAX_RESP - 4, REG32(FW_TICK_MS));
		return OK;
	case C_DECODE_CHIPS:
		chips_reload();
		put16(o, (uint16_t)chips_loaded);
		put16(o + 2, (uint16_t)(chips_err_file[0] ? chips_err_line : 0u));
		k = 4;
		for (i = 0; chips_err_file[i]; i++)
			o[k++] = (uint8_t)chips_err_file[i];
		o[k++] = 0;
		for (i = 0; i < ch_count(); i++) {
			const char *nm = ch_name(i);
			while (*nm && k + 2 < MAX_RESP)
				o[k++] = (uint8_t)*nm++;
			o[k++] = '\n';
		}
		r->out_len = k;
		dec_seq++;
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* the view interface viewcore.c and mcp10.c use */
static int view_active(void) { return dec_view; }
static void view_draw(void) { draw_decoder(); }
static void view_touch(void) { dec_touch(); }
static void view_init(void) { chips_reload(); }
static int view_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r) { return decview_cmd(cmd, p, n, r); }
