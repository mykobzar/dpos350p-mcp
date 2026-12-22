/* DPOS-PC protocol (dpos350p/docs/21) over the ESP SPI link, for the bare core: host/dposlib `Dpos('wifi')` works against it.
 * Port of patch/plugin/esplink.c without firmware calls; frame handling is fw/core/proto.c (copy of the plugin's).
 * Commands: PING, GET_INFO ("bare0", caps MEM_READ), GET_STATUS (frame = ms/20, battery), GET_LINK_STATS (in proto.c), MEM_READ (DRAM 0x40000000..0x44000000),
 * REBOOT (sys_reset after the answer is confirmed), and for throughput tests:
 *   0x0F40 STREAM_START  u32 total_bytes (0 = until STOP), u32 frame_bytes (0 = 8172), u32 gap_us (0 = 20), u32 clk (enum spi_esp_clk, 0 = keep)
 *                        → u32 sclk_hz. The stream (SPI frames type 4) runs between the exchanges, ESP_STREAM_SLICE_US at a time, with ESP_STREAM_SETTLE_US before each exchange.
 *   0x0F41 STREAM_STOP   → the STREAM_STAT payload.
 *   0x0F42 STREAM_STAT   → u32 running, frame, gap_us, sclk_hz, frames, errors, sent_lo, sent_hi, elapsed_us, next_word,
 *                          spi xfers, timeouts, guard_refusals, link_ok, link_fail,
 *                          flow_on, credit_cap, status_polls, status_fails, credit_wait_us, esp_overruns (ESP 0.10.2),
 *                          temp_polls, temp_poll_fails (status exchanges for the ESP temperature, ESP 0.13.3).
 *   0x0F43 SPI_CLOCK     u32 clk → u32 sclk_hz (the link itself, also for the plain exchange).
 * 0x0F50..0x0F57: scope8 register access, CSI capture, buffer stream, buffer write — fpga_cmds.c, fw/core/fpga_csi.md.
 * Idle cost: with no client on the ESP one short exchange every ESP_IDLE_MS; a connected but quiet client every ESP_QUIET_MS. */
#include "hw.h"
#include "spi_esp.h"
#include "proto.h"
#include "fpga_cmds.h"
#include "usb_musb.h"                   /* USB_INIT_* */
#include "p2rec.h"                      /* R2 DEEP_* 0x0210..0x0213 (docs/58) */
#include "stream.h"                     /* protocol-v2 stream 0x0020..0x0023 (A3) */
#include "bootinfo.h"                  /* GET_STATUS: launcher state, SID (docs/57) */
#include "cal.h"                       /* GET_CAL 0x0011 (docs/54) */
#include "cal_apply.h"                 /* GET_STATUS 59: calibration applied (docs/54 §4) */
#include "cmds_v2.h"                    /* stage 1.3: GET_CAPS, CH_*, TB_*, AUTOZERO (docs/53) */
#include "events.h"                     /* events between responses (docs/45 §0.5) */
#include "analog.h"                     /* GET_STATUS: settings_seq, channels, rate */
#include "ms5351.h"                     /* GET_STATUS 59 bit 5: CLK0 not known */
#include "c1_cmds.h"                    /* S1: the test app's command set, GET_INFO, GET_CAPS */

#define C_GET_CAL       0x0011          /* u32 offset, u32 max_len (optional) → cal_get (docs/54, 45) */
#define C_REBOOT        0x0512
/* The app owns the USB state (screen button too); default: no USB. */
__attribute__((weak)) int app_usb_set(int on) { (void)on; return -1; }
#define C_USB_MODE      0x0513          /* u8 1 = USB on (usb_init), 0 = off (usb_deinit) [, u32 usb_init flags] → u8 state; as the old plugin's USB_MODE */
u32 app_usb_flags = USB_INIT_LATE_FADDR;  /* flags for the next usb_init (USB_INIT_*), set by USB_MODE. LATE_FADDR: the stock order (FADDR before the status stage) never enumerated on the PC (2026-11-08) */
#define C_STREAM_START  0x0F40
#define C_STREAM_STOP   0x0F41
#define C_STREAM_STAT   0x0F42
#define C_SPI_CLOCK     0x0F43
#define CAP_MEM_READ    (1u << 0)
#define CAP_FPGA_CSI    (1u << 18)      /* 0x0F50..0x0F57 (fw/core/fpga_csi.md) */

#define ESP_CLK_DEFAULT SPI_ESP_40M     /* reads (control, status) at 40 MHz = the ESP slave spec */
#define ESP_CLK_DATA    SPI_ESP_100M    /* write-only data frames: 100 MHz (2026-11-08: 3 min / 1.5 GB, 0 bad CRC, 8.31 MB/s to the PC;
                                           60 MHz for everything broke the replies). SPI_CLOCK 0x0F43 changes both */
#define ESP_IDLE_MS     250u
#define ESP_QUIET_MS    10u
#define ESP_LINGER_MS   8u              /* after activity keep asking: the PC's next request comes within ms */
#define ESP_HOT_MS      1000u           /* T-050: this long after the PC's last request the poll reads the whole 4 KB window; an open but silent
                                         * connection is polled with the small one (a 4 KB read is 0.8 ms of every 10) */
#define ESP_SILENT_BUSY_MS 80u          /* poll period then: 10 ms polls cost ~9 % of a P1 series (1 ms each), a request waits up to this long */
#define ESP_BUDGET_US   20000u          /* per esp_poll() for the exchange loop */
#define ESP_STREAM_SLICE_US 60000u
#define ESP_STREAM_SETTLE_US 2500u      /* before an exchange during a stream: the ESP (0.10.1) sends UDP from the SPI task and
                                         * handles frames in order; a request behind unsent frames would be answered too late */
#define ESP_REPLY       4096u
#define ESP_REPLY_IDLE  256u
#define ESP_ACK_READ    256u
#define ESP_GAP_US      20u     /* 2026-11-08: 20 us best at 40 MHz (4.38 MB/s useful, 0 lost); 80 was the old default */
#define ESP_REPLY_WAIT_US 400u
#define ESP_FRAME_WAIT_US 1200u         /* after a data frame: the ESP takes ~0.9 ms to store it (docs/32 §7b) */

static u32 reply[ESP_REPLY / 4];
static u32 seq, taken, conn, credit, fails, last_ms, active_ms, dseq, pend, link_ok, link_fail, reboot_pending, inited;
static u32 cur_base;                    /* S1 (finding No. 122): base of the last reply — acknowledge only ahead of it */
static u32 t_status_ms;                 /* last ESP status poll for the temperature (GET_STATUS 38) */
#define ESP_TEMP_MS 2000u
static struct spi_esp_flow tf;          /* only for these status exchanges: flow control is the streams' own */

/* One type-5 status exchange every ESP_TEMP_MS: idle, and between the slices of an ESP stream (the streams' own flow
 * control polls status too, but not every stream has it on). Polls and failures go to STREAM_STAT 21/22. */
static void temp_poll(u32 now)
{
	if (now - t_status_ms < ESP_TEMP_MS)
		return;
	t_status_ms = now;
	spi_esp_status(&tf, 20);
}
static const u8 *out_frame;
static u32 out_len, out_off;
#define ESP_EV_BATCH_MAX 8192u          /* T-050: events go to the ESP client in batches (frames one after another in one piece) */
#define ESP_EV_BATCH_N   64u            /* send at once when this many wait (EV_SLOTS keep the rest) ... */
#define ESP_EV_BATCH_MS  80u            /* ... or when it would have waited this long by the next poll (the upper bound of an event's delay
                                         * while the PC is silent: 80 ms + one exchange, the same as the poll period ESP_SILENT_BUSY_MS) */
static u8 evbuf[ESP_EV_BATCH_MAX];      /* event frames for the ESP client (docs/45 §0.5) */
static u32 ev_wait_ms;                  /* when events began to wait (valid while ev_waiting) */
static u8 ev_waiting;
static u32 ev_cur;
static u8 ev_out;                       /* out_frame is an event (not a response to the PC): T-050, not client activity */
static enum spi_esp_clk clk_now = ESP_CLK_DEFAULT;
static struct spi_esp_stream stream;
u32 esp_why;                            /* last failing exchange step, for reading with MEM_READ */

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* What runs now (GET_STATUS busy bits). Optional modules are weak: linked in or not. */
int p1_busy(void) __attribute__((weak));
int p4_busy(void) __attribute__((weak));
static u32 activity(void)
{
	return (p1_busy && p1_busy() ? 1u : 0u) | (p2_recording() ? 2u : 0u) | (stream_running() ? 4u : 0u) |
	       (p4_busy && p4_busy() ? 8u : 0u);
}

/* The delay to the next poll as esp_poll() will choose it (silent open connection with a series running: ESP_SILENT_BUSY_MS). */
static u32 ev_next_poll_ms(u32 now)
{
	if (!activity())
		return ESP_EV_BATCH_MS;         /* nothing runs: no reason to hold events back (the series just ended) */
	return now - active_ms >= ESP_HOT_MS ? ESP_SILENT_BUSY_MS : ESP_QUIET_MS;
}

/* ---- platform side of proto.c ---- */

void proto_out(const uint8_t *frame, uint32_t len)
{
	out_frame = frame;
	ev_out = 0;
	out_len = len;
	out_off = 0;
	pend = 0;
}

static u32 stream_stat(u8 *o)
{
	u32 v[23], i;

	v[0] = stream.running; v[1] = stream.frame; v[2] = stream.gap_us; v[3] = spi_esp_hz();
	v[4] = stream.frames; v[5] = stream.errors; v[6] = (u32)stream.sent; v[7] = (u32)(stream.sent >> 32);
	v[8] = stream.running ? time_us() - stream.t0_us : stream.t1_us - stream.t0_us; v[9] = stream.next_word;
	v[10] = spi_esp_stats.xfers; v[11] = spi_esp_stats.timeouts; v[12] = spi_esp_stats.guard_refusals;
	v[13] = link_ok; v[14] = link_fail;
	v[15] = stream.fl.on; v[16] = stream.fl.cap; v[17] = stream.fl.polls; v[18] = stream.fl.poll_fail;
	v[19] = stream.fl.wait_us; v[20] = stream.fl.overruns;     /* flow control (ESP 0.10.2 credit) */
	v[21] = tf.polls; v[22] = tf.poll_fail;                     /* temperature status polls / failures (ESP 0.13.3 "DST1") */
	for (i = 0; i < 23; i++)
		put32(o + 4 * i, v[i]);
	return 92;
}

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 a, len;

	{                                   /* S1: only the test app's commands; its own GET_INFO and GET_CAPS (c1_cmds.c) */
		int c1 = c1_cmd(cmd, p, n, r);
		if (c1 != E_UNKNOWN_CMD)
			return c1;
	}
	switch (cmd) {
	case C_GET_INFO: {
		const struct fb_info *fb = fb_info();
		static const char build[16] = "bare0";

		memset(o, 0, 64);
		o[0] = PROTO_MAJOR; o[1] = PROTO_MINOR;
		o[2] = (u8)MAX_REQ; o[3] = (u8)(MAX_REQ >> 8);
		put32(o + 4, MAX_RESP);
		put32(o + 8, CAP_MEM_READ | CAP_FPGA_CSI);
		put32(o + 12, 0x00000001);
		memcpy(o + 16, build, 16);
		put32(o + 32, 0x20250619);
		put32(o + 36, 0);
		if (fb) {
			o[40] = (u8)fb->width; o[41] = (u8)(fb->width >> 8);
			o[42] = (u8)fb->height; o[43] = (u8)(fb->height >> 8);
			o[44] = (u8)fb->stride; o[45] = (u8)(fb->stride >> 8);
			o[46] = (u8)fb->format;
			put32(o + 56, fb->addr);        /* snap_base: where the screen is, for MEM_READ */
			put32(o + 60, fb->stride * fb->height);
		}
		o[47] = 2;
		r->out_len = 64;
		return OK;
	}
	case C_GET_STATUS:                  /* 0..39: v2 layout (docs/45 appendix «GET_STATUS v2»), 40..57 SID + calibration (docs/54), 58.. launcher (docs/57) */
		memset(o, 0, 40);
		put32(o, time_ms() / 20);
		{                               /* v2 fields in the 21 layout (host dposlib.proto.Status), docs/45 §0.3 */
			u32 act = activity(), ch = 0;
			u64 msa = (u64)analog_rate_ksps() * 1000000u;   /* srate in mSa/s */
			struct an_ch c;
			put32(o + 4, analog_settings_seq());            /* settings_seq */
			put32(o + 8, ev_frames_ready());                /* capture_seq: +1 per ready P1 frame / CAPTURE */
			o[12] = act ? 0 : 1;                            /* run_state: 0 something runs, 1 stop */
			o[15] = (u8)act;                                /* busy: bit0 P1, bit1 P2 recording, bit2 P3 stream, bit3 P4 */
			for (u32 i = 0; i < AN_CH; i++) {
				analog_ch_get((int)i, &c);
				ch |= (u32)(c.on != 0) << i;
			}
			put32(o + 20, ch);                              /* ch_enabled bits */
			put32(o + 28, (u32)msa);
			put32(o + 32, (u32)(msa >> 32));
			{                                               /* s16 ESP chip temp ×10 °C (ESP 0.13.3 status "DST1"); 0x8000 = not known / > 10 s old */
				s32 t = -32768;
				u32 fan, age;
				if (!spi_esp_temp(&t, &fan, &age) || age > 10000 || t < -32767 || t > 32767)
					t = -32768;
				o[38] = (u8)t; o[39] = (u8)((u32)t >> 8);
			}
		}
		o[14] = 255;                    /* mode (stock scope modes): none in the bare app */
		o[16] = (u8)batt_level();
		o[17] = (u8)batt_guard_state(); /* 0 ok, 1 low (2/10), 2 streams stopped (1/10 for 30 s) — docs/51 1.1 */
		{                               /* battery estimate (docs/64; docs/45 appendix «GET_STATUS v2»): 13 code, 18 mV, 24 %, 25 flags, 26 min, 36 mV comp */
			u32 mv = batt_mv(), mvc = batt_mv_comp(), mn = batt_minutes();
			o[13] = (u8)(batt_code_q8() >> 8);
			o[18] = (u8)mv; o[19] = (u8)(mv >> 8);
			o[24] = mv ? (u8)batt_pct() : 255;
			o[25] = (u8)batt_flags();
			o[26] = (u8)mn; o[27] = (u8)(mn >> 8);
			o[36] = (u8)mvc; o[37] = (u8)(mvc >> 8);
		}
		{                               /* 40..55 chip SID (4 × u32 LE), 56 cal_state, 57 SID source — docs/54 §SID */
			static u32 sid[4], sid_src;
			const struct bootinfo *bi = bootinfo();
			const char *bt = bootinfo_text();
			u32 k = 60;
			if (!sid_src && bi && (bi->flags & BI_F_SID)) {
				memcpy(sid, bi->sid, sizeof sid);   /* the launcher read it (docs/57 §5) */
				sid_src = 2;
			}
			if (!sid_src) {
				cal_sid_read(sid);      /* read once, on the first GET_STATUS: never at start (0x01C23800 🟡, docs/57 §5) */
				sid_src = 1;
			}
			for (u32 i = 0; i < 4; i++)
				put32(o + 40 + 4 * i, sid[i]);
			o[56] = (u8)cal_state();
			o[57] = (u8)sid_src;        /* 1 read by the app; 2 from the launcher (bootinfo) */
			o[58] = (u8)bootinfo_state();   /* 0 none (old launcher), 1 ok, 2 bad block (ignored) */
			o[59] = (u8)(cal_apply_result()->state | ((cal_apply_result()->done & CA_VERIFIED) ? 0x80 : 0) |
			             (cal_apply_result()->other_rate ? 0x40 : 0) | (ms5351_clk0_failed() ? 0x20 : 0));   /* bit 5: CLK0 not known (MS5351M no ACK, W-3) */   /* /cal applied: 0 not yet, 1 yes, 2 skipped, 3 error, 4 partial; bit 7 read back; bit 6 sections of another rate (docs/54 §4) */
			for (u32 i = 0; bt && bt[i] && k < 60 + 95; i++)
				o[k++] = (u8)bt[i];         /* bootinfo_text(), no NUL: the length says where it ends */
			r->out_len = k;
		}
		return OK;
	case C_GET_CAL:                     /* state + file bytes; "without calibration" until the loader hands a file (docs/57) */
		if (n != 0 && n != 4 && n != 8)
			return E_BAD_LEN;
		r->out_len = cal_get(p, n, o, MAX_RESP);
		return OK;
	case C_MEM_READ:
		if (n != 8)
			return E_BAD_LEN;
		a = get32(p);
		len = get32(p + 4);
		if (len > MAX_RESP || a < DRAM_LO || a >= DRAM_HI || len > DRAM_HI - a) {
			r->text = "DRAM 0x40000000..0x44000000 only";
			return E_RANGE;
		}
		memcpy(o, (const void *)a, len);
		r->out_len = len;
		return OK;
	case C_USB_MODE:
		if (n < 1)
			return E_BAD_ARG;
		if (n >= 5)
			app_usb_flags = p[1] | p[2] << 8 | p[3] << 16 | (u32)p[4] << 24;
		o[0] = (u8)app_usb_set(p[0] ? 1 : 0);
		r->out_len = 1;
		return OK;
	case C_REBOOT:
		reboot_pending = 1;             /* after the PC has the answer */
		return OK;
	case C_STREAM_START: {
		if (batt_guard_state() == 2) {
			r->text = "battery 1/10: streams stopped until it is charged";
			return E_STATE;
		}
		if (p2_recording()) {           /* T-057: its 60 ms slices leave the CSI ring of the record unpolled (p2rec.c start) */
			r->text = P2_NO_ESP_STREAM;
			return E_BUSY;
		}
		u32 total = n >= 4 ? get32(p) : 0, frame = n >= 8 ? get32(p + 4) : 0;
		u32 gap = n >= 12 ? get32(p + 8) : 0, clk = n >= 16 ? get32(p + 12) : 0;

		if (clk >= SPI_ESP_CLK_N)
			return E_BAD_ARG;
		if (clk && spi_esp_set_clock((enum spi_esp_clk)clk)) {
			r->text = "clock refused";
			return E_STATE;
		}
		if (clk)
			clk_now = (enum spi_esp_clk)clk;
		bstream_stop();
		stream_stop();
		spi_esp_stream_start(&stream, total, frame, gap ? gap : ESP_GAP_US);
		put32(o, spi_esp_hz());
		r->out_len = 4;
		return OK;
	}
	case C_STREAM_STOP:
		if (stream.running) {
			stream.running = 0;
			stream.t1_us = time_us();
		}
		r->out_len = stream_stat(o);
		return OK;
	case C_STREAM_STAT:
		r->out_len = stream_stat(o);
		return OK;
	case C_SPI_CLOCK:                   /* u32 clk [, u32 data clk for write-only frames] */
		if ((n != 4 && n != 8) || get32(p) == 0 || get32(p) >= SPI_ESP_CLK_N || (n == 8 && get32(p + 4) >= SPI_ESP_CLK_N))
			return E_BAD_ARG;
		if (spi_esp_set_clocks((enum spi_esp_clk)get32(p), n == 8 ? (enum spi_esp_clk)get32(p + 4) : SPI_ESP_KEEP)) {
			r->text = "clock refused";
			return E_STATE;
		}
		clk_now = (enum spi_esp_clk)get32(p);
		put32(o, spi_esp_hz());
		r->out_len = 4;
		return OK;
	}
	/* R2 deep record (p2rec.c, docs/58): DEEP_READ opens a stream of source 4 (the record) */
	if (cmd >= C_DEEP_START && cmd <= C_DEEP_READ) {
		if (cmd == C_DEEP_START || cmd == C_DEEP_READ) {
			stream.running = 0;
			bstream_stop();
		}
		return p2_cmd(cmd, p, n, r);
	}
	/* A3: protocol-v2 stream; one stream on the bus at a time */
	if (cmd >= C_STREAM2_OPEN && cmd <= C_STREAM2_STAT) {
		if (cmd == C_STREAM2_OPEN) {
			stream.running = 0;
			bstream_stop();
		}
		return stream_cmd(cmd, p, n, r);
	}
	{
		int e2 = cmds_v2(cmd, p, n, r);
		if (e2 != E_UNKNOWN_CMD)
			return e2;
	}
	if (cmd == 0x0F54 && !p2_recording())   /* BUF_STREAM (fpga_cmds.c) takes the bus; during a record it is refused there
	                                           (T-057): a refused command stops no other stream */
		stream_stop();
	return fpga_cmd(cmd, p, n, r);
}

int esp_pattern_running(void)
{
	return stream.running;
}

/* ---- the exchange (as esplink.c) ---- */


/* Bytes of the reply into the protocol while no response is pending. 1 = more bytes left in this reply. */
static int take(void)
{
	u32 base = reply[3], len = reply[4], off, k;
	const u8 *d = (const u8 *)reply + 28;

	if (reply[2] != conn) {             /* a new client on the module: a fresh stream */
		/* S1, finding No. 122 (the loader L4-A does the same, mcpscope/loader/src/ldr_wifi.c wl_new_conn): client bytes — from the base
		 * of the reply (the client may have connected to the loader already: in r8 taken = 0 with base > 0 took no bytes at all); the data
		 * frame number — from the number the ESP module remembers (word 6), otherwise the ESP module would drop a matching number as a repeat */
		conn = reply[2];
		taken = conn ? base : 0;
		dseq = reply[6];
		pend = 0;
		out_frame = 0;
		proto_init();
		fpga_cmds_reset();              /* scope8 writes need a fresh FPGA_ARM from each client */
		ev_cur = ev_head();             /* events from now on */
	}
	cur_base = base;
	if (!conn)
		return 0;                       /* no client: bytes of the departed one are not executed */
	credit = reply[5];
	if (pend && reply[6] == dseq) {     /* the module has our frame: on to the next piece */
		out_off += pend;
		pend = 0;
		if (out_off == out_len)
			out_frame = 0;
	}
	proto_select(0);                    /* the ESP uses the default protocol context */
	if (!out_frame && conn) {           /* events between responses (docs/45 §0.5) */
		int urgent;
		u32 np = ev_pending(ev_cur, &urgent), now = time_ms();

		if (!np)
			ev_waiting = 0;
		else if (!ev_waiting) {
			ev_waiting = 1;
			ev_wait_ms = now;
		}
		/* T-050: a P1 series posts an event per segment (450/s): one exchange for each would eat the time the series needs, and
		 * every one of them kept the loop "active" for ESP_LINGER_MS. While the PC is silent per-segment events wait and go in
		 * one batch; anything else (frame state, settings, battery) and any event while the PC is active go at once. */
		if (np && (urgent || now - active_ms < ESP_LINGER_MS || np >= ESP_EV_BATCH_N || now - ev_wait_ms + ev_next_poll_ms(now) >= ESP_EV_BATCH_MS)) {
			u32 k = 0, n;

			while (k + EV_FRAME_MAX <= ESP_EV_BATCH_MAX && (n = ev_next(&ev_cur, evbuf + k)) != 0)
				k += n;
			if (k) {
				proto_out(evbuf, k);
				ev_out = 1;
				ev_waiting = 0;
			}
		}
	}
	while (!out_frame) {
		off = taken - base;
		if (off >= len)
			return 0;
		k = len - off;
		if (k > proto_room())
			k = proto_room();
		proto_feed(d + off, k);
		taken += k;
	}
	return taken - base < len;
}

/* One piece of the pending response. It stays pending until a reply confirms it; a lost frame goes again with the same number. */
static void send_piece(void)
{
	u32 k;

	if (!out_frame)
		return;
	k = pend;
	if (!k) {
		k = out_len - out_off;
		if (k > SPI_ESP_MAXDATA - 32)
			k = SPI_ESP_MAXDATA - 32;
		if (k > credit)
			k = credit;
		if (!k)
			return;
		if (!++dseq)
			dseq = 1;
		pend = k;
	}
	spi_esp_frame(3, dseq, out_frame + out_off, k, ESP_GAP_US);
}

static int exchange(u32 want)
{
	/* S1, No. 122: acknowledge only if more was taken than the ESP module knows; otherwise 0 (a stale "taken" would make a new client
	 * skip its first bytes; ldr_wifi.c wl_xchg) */
	if (spi_esp_request(++seq, taken != cur_base ? taken : 0, want, out_frame ? ESP_FRAME_WAIT_US : ESP_REPLY_WAIT_US, reply, &esp_why)) {
		link_ok++;
		return 1;
	}
	link_fail++;
	return 0;
}

/* Battery guard (docs/51 1.1, 2026-11-08: the scope died mid-test on a PC cable): level <= 1 for 30 s → stop every
 * stream and refuse new ones until level >= 3; level 2 → warning state. Measured LRADC only (batt_mv() != 0). */
#define BG_STOP_MS 30000u
static u32 bg_state, bg_since;

int batt_guard_state(void) { return (int)bg_state; }

/* Extra load over the idle app for the battery estimate (docs/64 §2): 🟡 rough until measured (docs/64 "measurements" 2–3). */
#define LOAD_ESP_STREAM_MA 300u          /* ESP sending a stream over Wi-Fi */
#define LOAD_FAN_FULL_MA   150u          /* fan 100 % over its idle level (40 %) */

static void batt_load_hint(void)
{
	u32 ma = 0, fan;
	s32 t;
	u32 age;
	if (bstream_running() || (stream_running() && !stream_on_usb()))
		ma += LOAD_ESP_STREAM_MA;
	if (spi_esp_temp(&t, &fan, &age) && age <= 10000) {
		u32 pct = fan & 0xff;
		if (pct > 40)
			ma += (pct - 40) * LOAD_FAN_FULL_MA / 60;
	}
	batt_set_load_ma(ma);
}

void batt_guard(void)
{
	u32 lv, now = time_ms();
	batt_load_hint();
	if (!batt_mv())
		return;
	lv = batt_level_guard();                /* the lower of the old rule and the estimate: never later than before (docs/64) */
	if (lv <= 1) {
		if (!bg_since)
			bg_since = now | 1;             /* 0 means "no mark" */
		if (bg_state < 2 && now - bg_since >= BG_STOP_MS) {
			stream_stop();                  /* protocol-v2 stream (and the CSI ring under it) */
			bstream_stop();                 /* buffer → ESP */
			stream.running = 0;             /* old pattern stream */
			fpga_gen_safe(0);               /* generator output off (T-044, rule 23) */
			bg_state = 2;
		}
	} else {
		bg_since = 0;
		if (bg_state == 2 && lv >= 3)
			bg_state = 0;
	}
	if (bg_state != 2)
		bg_state = lv <= 2 ? 1 : 0;
}

/* T-050: an event batch is out and the PC is silent: it is confirmed by the next poll (the same exchange that sends the next
 * batch), not by an exchange of its own right after — such per-batch exchanges cost a P1 series ~7 %. */
static int ev_lazy(void)
{
	return out_frame && ev_out && time_ms() - active_ms >= ESP_HOT_MS;
}

/* For the app's idle decision (core_idle): anything that must not wait 1 ms between esp_poll() calls. T-050/F-1: a running R1/R4
 * series too (p1_busy/p4_busy): with an open silent connection nothing else keeps the loop awake and the WFI to the 1 ms tick
 * would cost a series ~30 % (330/s instead of 450/s with USB off). */
int esp_busy(void)
{
	return (out_frame && !ev_lazy()) || (activity() & (1u | 8u)) || reboot_pending || stream.running || bstream_running() || stream_running() ||
	       time_ms() - active_ms < ESP_LINGER_MS;
}

/* T-041: the CSI ring of a R2 record wants a poll at least every half frame (3.1 ms at 1000 MS/s, the top rate; 128 lines), but one pass
 * of the exchange loop below lingers ESP_LINGER_MS after the PC's last request and may run to ESP_BUDGET_US — with
 * p2_poll() only in the main loop that was 4.6–9.3 ms between polls on Wi-Fi (r7 P6) and frames merged. So the ring is
 * polled here too: on entry and around every exchange (one exchange ≤ ~1.6 ms, fw/tools/esp_ring_host). p2_poll() returns
 * at once when no record runs: streams and the upload are not slowed. */
static void ring_keep(void)
{
	p2_poll();
}

void esp_poll(void)
{
	u32 now = time_ms(), t0us, period;
	int busy;

	ring_keep();
	if (!inited) {
		if (spi_esp_open(clk_now))
			return;
		spi_esp_set_clocks(clk_now, ESP_CLK_DATA);
		proto_init();
		inited = 1;
	}
	if (reboot_pending && !out_frame)
		sys_reset();
	busy = stream.running || bstream_running() || (stream_running() && !stream_on_usb());
	period = !conn ? ESP_IDLE_MS : ESP_QUIET_MS;
	if (conn && now - active_ms >= ESP_HOT_MS && activity())
		period = ESP_SILENT_BUSY_MS;    /* T-050: an open connection, the PC silent for a second, a series/record running */
	if (fails >= 8)
		period = 1000;                  /* nothing answers (ESP off or busy): back off */
	if (!busy && !out_frame)
		temp_poll(now);                         /* ESP temperature/fan (type-5 status, "DST1"), every ESP_TEMP_MS */
	if (!busy && (!out_frame || ev_lazy()) && now - last_ms < period && now - active_ms >= ESP_LINGER_MS)
		return;
	last_ms = now;
	proto_select(0);
	proto_tick();
	if (busy)
		delay_us(ESP_STREAM_SETTLE_US);
	t0us = time_us();
	for (;;) {
		int more;
		u32 want = out_frame ? ESP_ACK_READ : conn && time_ms() - active_ms < ESP_HOT_MS ? ESP_REPLY : ESP_REPLY_IDLE;
		int ok;

		ring_keep();
		ok = exchange(want);
		ring_keep();
		if (!ok) {
			if (++fails >= 8 || time_us() - t0us >= ESP_BUDGET_US)
				break;
			continue;
		}
		fails = 0;
		more = take();
		send_piece();
		now = time_ms();
		if (more || (out_frame && !ev_out) || reply[4])   /* T-050: our own event is not the PC's activity */
			active_ms = now;
		if (time_us() - t0us >= ESP_BUDGET_US || now - active_ms >= ESP_LINGER_MS || !reply[2] || busy)
			break;
	}
	if (stream.running)
		spi_esp_stream_step(&stream, ESP_STREAM_SLICE_US);
	else if (bstream_running())
		bstream_step(ESP_STREAM_SLICE_US);
	else if (stream_running() && !stream_on_usb())
		stream_step(ESP_STREAM_SLICE_US);
	/* one status exchange between stream slices — only for streams without flow control: the ESP takes any type-5 reply as
	 * the credit it last told, so an extra one would let a flow-controlled stream count on a stale, larger credit (frames
	 * lost, as before ESP 0.10.4). Those streams poll type 5 themselves and spi_esp_status reads "DST1" from their replies. */
	if (busy && !(stream.running && stream.fl.on) && !stream_esp_flow_on())
		temp_poll(time_ms());
}
