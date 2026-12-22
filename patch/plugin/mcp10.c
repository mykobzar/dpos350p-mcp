/* mcp7: + GET/SET_GEN (signal generator). mcp6: faster responses — up to 2 MiB per response, sent for up to ~30 ms per frame, next request in the same frame.
 * mcp10: + files on the disk and REBOOT over USB (files.c), USB code shared with the launcher (usblink.c);
 *        decoder view skeleton (28 UI1): the frame's present goes through compose_present, button DEC, font samples.
 * mcp9: USB strings — manufacturer "FNIRSI", product "DPOS350P MCP", serial = the SPI NOR's factory unique ID (base32);
 * TX_DPB: EP1 TX double buffer; send budget 100 ms per frame.
 * mcp8: + SNAPSHOT 2 (full state as the firmware's .wav, via wav_pack); settings_seq / capture_seq fresh in every status (also the one answering SET_ACQ autoset); GET_INFO reports where the
 * plugin really is (0x43100000 standalone, 0x43800000 as a launcher app) and a snapshot area that ends below the app region.
 * mcp7: + generator, autoset. mcp5: + NOR_READ (read-only backup of the 2 MB SPI flash). mcp4: + settings_seq / capture_seq in GET_STATUS, TOUCH. mcp3: + GET/SET_TIMEBASE, GET/SET_TRIGGER, SET_ACQ (run/stop/single). mcp2: + GET_CHANNEL / SET_CHANNEL. mcp1: + SNAPSHOT (screen, trace) and READ_SNAPSHOT. Based on mcp0: protocol phase 0 on the instrument (tasks E–F of dpos350p/docs/24_dev_plan.md): PC requests from the
 * receive ring go to proto.c, responses are sent from the main loop; commands PING, GET_INFO, GET_STATUS,
 * GET_LINK_STATS, MEM_READ. Built on rxring.c — tasks D1–D2 of dpos350p/docs/24_dev_plan.md: fifofix.c + receive ring (ring.h) and the new receive function usb_rx()
 * (not connected yet — task D3). Based on fifofix.c, tasks B2–B3 (step 6a.5): fifodiag.c + setting the new endpoint 1 FIFO layout
 * (layout A from fw2.h) whenever the old firmware has just configured the old one. Based on fifodiag.c (A2–A4):
 * For now identical in behaviour to usbcdc.c: init() checks the firmware signatures (sigs.h), poll() enables the
 * USB channel with usb_init(2) when usb_type == 0 and draws the status strip. Next tasks (A3, A4) add showing
 * the endpoint 1 FIFO values. A3 (done): read_ep1_fifo() reads them. A4 (done, instead of squares): once a second
 * a text line with the values goes to the PC over USB (send_fifo_report, read with tools/fifo_read.py).
 * Status strip (back buffer, y=45..47, same place as the dummy): square 0 white, squares 1..16 frame counter bits,
 * 17 = usb_type (grey 0, blue 2 CDC, yellow 4 MSC, magenta other), 18 = link (green connected / red not),
 * 19 = last usb_init() result (grey never called, green 0, red error). */
#include "fw2.h"
#ifdef SIGS_SP2
#include "sigs_sp2.h"                 /* stock-patch variants: signatures of the variant image (stage 0 loader_pre.c) */
#else
#include "sigs.h"
#endif
#include "ring.h"
#define MAX_REQ  4096u                  /* file uploads in 4 KiB pieces (GET_INFO tells the PC) */
#define MAX_RESP (2u << 20)             /* 2 MiB: a whole screenshot in one response */
#define PROTO_TX_ADDR 0x43400000u       /* free DRAM above the snapshot area (0x43200000..+1.2 MB) */
#ifdef TX_DPB                           /* 24 LATER item 5: EP1 TX double-buffered — the next packet is loaded while one is sent */
#undef EP1_NEW_TX_FIFOSZ
#undef EP1_NEW_RX_FIFOADD
#define EP1_NEW_TX_FIFOSZ  0x16        /* 512 x 2 (bit 4 = DPB) at 64..1087 */
#define EP1_NEW_RX_FIFOADD (1088 >> 3)  /* RX 512 x 1 after it */
#endif
#ifdef PROBE
#define PLUGIN_BUILD "probe26"                  /* + journal of the old firmware (probe.c) */
#elif defined(APP_LCR) && defined(SIGS_SP2)
#define PLUGIN_BUILD "lcr2-sp2"                /* stock-patch variant: factory firmware + LCR meter, disk read-only */
#elif defined(SIGS_SP2)
#define PLUGIN_BUILD "mcp13-sp2"               /* stock-patch variant: factory firmware + MCP10, disk read-only */
#elif defined(APP_LCR)
#define PLUGIN_BUILD "lcr2-dpb"                /* the LCR meter (lcrview.c); same protocol and commands */
#elif defined(TX_DPB)
#define PLUGIN_BUILD "mcp13-dpb"
#else
#define PLUGIN_BUILD "mcp11"
#endif
#include "proto.c"                     /* protocol core, same translation unit (single-file plugin build) */

typedef void (*poll_fn)(void);


#define STRIP_Y   45
#define STRIP_H   3
#define SQ_W      8
#define SQ_STEP   12
#define STRIP_X   8
#define C_WHITE   0xffff
#define C_ONE     0x07e0
#define C_ZERO    0x7800
#define C_GREY    0x8410
#define C_BLUE    0x001f
#define C_YELLOW  0xffe0
#define C_MAGENTA 0xf81f
#define C_RED     0xf800


extern u32 __bss_start[], __bss_end[], __load_start[];

static u32 frames;

u32 fw_check;                   /* bit i = fw_sigs[i] matched (also read later by GET_INFO) */


/* The only mark on the screen: a small blue bar under the battery icon (window 4: x 938..951, y 565..591, docs 11 §3)
 * says "the plugin is running". Drawn into the back buffer every frame, like the old status strip. */
#define MARK_X 939
#define MARK_W 12
#define MARK_Y 594
#define MARK_H 3
#define C_MARK 0x041f                   /* light blue */

static void draw_status(void)
{
	u32 y, x;

	for (y = MARK_Y; y < MARK_Y + MARK_H; y++) {
		volatile u16 *row = (volatile u16 *)(FW_FB_BACK + y * FB_STRIDE);
		for (x = MARK_X; x < MARK_X + MARK_W; x++)
			row[x] = C_MARK;
	}
}

#include "usblink.c"                   /* USB channel, shared with the launcher */
#include "files.c"                     /* files on the disk + REBOOT, shared with the launcher */
#ifndef APP_LCR
#include "burst.c"                     /* fast capture, raw lanes for the PC */
#endif
#ifdef PROBE
#include "probe.c"                     /* journal of the old firmware: only in the bench build */
#endif

/* Task A4: report the values to the PC as one text line over USB (read with tools/fifo_read.py):
 *   "FIFO rx=06/0048 tx=06/0008 csr=2000 n=00000123 fix=0001\r\n"   (hex; n = register reads, fix = layout changes)
 * Sent only when the endpoint 1 send queue is empty (TXCSR bits 0..1 == 0), so usb_write never waits. */
#define MSG_EVERY 50                    /* frames, ~1 s */
static char msg[] = "FIFO rx=../.... tx=../.... csr=.... n=........ fix=....\r\n";
u32 msg_sent, msg_skipped;

static void put_hex(char *p, u32 v, int digits)
{
	while (digits--) {
		p[digits] = "0123456789abcdef"[v & 15];
		v >>= 4;
	}
}

static void send_fifo_report(void)
{
	if (ep1_tx_csr & 3) {               /* previous packet not taken by the PC yet */
		msg_skipped++;
		return;
	}
	put_hex(msg + 8, ep1_rx_fifosz, 2);
	put_hex(msg + 11, ep1_rx_fifoadd, 4);
	put_hex(msg + 19, ep1_tx_fifosz, 2);
	put_hex(msg + 22, ep1_tx_fifoadd, 4);
	put_hex(msg + 31, ep1_tx_csr, 4);
	put_hex(msg + 38, ep1_reads, 8);
	put_hex(msg + 51, ep1_fixes, 4);
	usb_write(1, msg, sizeof msg - 1);
	msg_sent++;
}

/* settings_seq / capture_seq (21_protocol.md §5.6): once a frame, a CRC over the user settings and over the first samples;
 * a change counts +1. capture_seq is a heuristic (🟡): new data → different samples (ADC noise makes repeats unlikely). */
static uint32_t settings_seq = 1, capture_seq = 1, settings_crc, capture_crc;

static const uint32_t settings_list[][2] = {      /* address, bytes */
	{ FW_CH1_BASE, 9 }, { FW_CH1_POS, 4 }, { FW_CH2_BASE, 9 }, { FW_CH2_POS, 4 },
	{ FW_TRIG_MODE, 3 }, { FW_TRIG_LEVEL, 2 }, { FW_TRIG_HF, 1 }, { FW_TIMEBASE_IDX, 1 },
	{ FW_HIRES, 1 }, { FW_XY, 1 },
};

static void update_seqs(void)
{
	uint32_t i, c = 0xffffffffu, a, k, src;

	for (i = 0; i < sizeof settings_list / sizeof settings_list[0]; i++)
		for (a = settings_list[i][0], k = 0; k < settings_list[i][1]; k++)
			c = crc32_table[(c ^ REG8(a + k)) & 0xff] ^ (c >> 8);
	if (c != settings_crc) {
		settings_crc = c;
		settings_seq++;
	}
	src = REG8(FW_CH1_BASE) ? FW_CH1_SAMPLES : FW_CH2_SAMPLES;
	c = proto_crc32((const uint8_t *)src, 512);
	if (c != capture_crc) {
		capture_crc = c;
		capture_seq++;
	}
}

/* Touch (21_protocol.md §5.2): a queue of steps fed between touch_poll and ui_dispatch, through the same variables the
 * touch driver fills (docs 11 §1.1, 20 §4.4): current/press/release coordinates, finger flag, event 1 press / 2 release,
 * and "event pending" 0x42e68bc4 = 1 as touch_poll sets it. A step waits while there is a real touch in this frame. */
#define C_TOUCH 0x0410
#define TQ 16
static struct { uint8_t ev; uint16_t x, y, frames; } tq[TQ];
static uint32_t tq_head, tq_tail, tq_wait;

static uint32_t touch_queue_len(void) { return tq_head - tq_tail; }

static int touch_push(uint8_t ev, uint16_t x, uint16_t y, uint16_t frames)
{
	if (touch_queue_len() >= TQ)
		return 0;
	tq[tq_head % TQ].ev = ev; tq[tq_head % TQ].x = x; tq[tq_head % TQ].y = y; tq[tq_head % TQ].frames = frames;
	tq_head++;
	return 1;
}

static void touch_step(void)
{
	uint32_t i;

	if (tq_wait) {
		tq_wait--;
		return;
	}
	if (!touch_queue_len() || REG8(FW_TOUCH_EVENT))
		return;
	i = tq_tail % TQ;
	REG16(FW_TOUCH_CUR_X) = tq[i].x; REG16(FW_TOUCH_CUR_X + 2) = tq[i].y;
	if (tq[i].ev == 1) {
		REG16(FW_TOUCH_PRESS_X) = tq[i].x; REG16(FW_TOUCH_PRESS_X + 2) = tq[i].y;
		REG8(FW_TOUCH_DOWN) = 1;
	} else {
		REG16(FW_TOUCH_REL_X) = tq[i].x; REG16(FW_TOUCH_REL_X + 2) = tq[i].y;
		REG8(FW_TOUCH_DOWN) = 0;
	}
	REG8(FW_TOUCH_EVENT) = tq[i].ev;
	REG8(FW_TOUCH_PENDING) = 1;
	tq_wait = tq[i].frames;
	tq_tail++;
}

static int touch_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t x, y, hold;

	if (n < 8)
		return E_BAD_LEN;
	x = get16(p + 2); y = get16(p + 4); hold = get16(p + 6);
	if (x >= FB_W || y >= FB_H) {
		r->detail = 2;
		r->text = "outside 1022x600";
		return E_BAD_ARG;
	}
	if (p[0] < 1 || p[0] > 3) {
		r->text = "action 1 tap, 2 press, 3 release";
		return E_BAD_ARG;
	}
	if (TQ - touch_queue_len() < (p[0] == 1 ? 2u : 1u)) {
		r->detail = 4;
		r->text = "touch queue full";
		return E_BUSY;
	}
	if (p[0] != 3)
		touch_push(1, (uint16_t)x, (uint16_t)y, (uint16_t)(p[0] == 1 ? (hold ? hold : 2) : 0));
	if (p[0] != 2)
		touch_push(2, (uint16_t)x, (uint16_t)y, 0);
	r->out_len = 0;
	return OK;
}

/* Signal generator (docs 13 §1; layout = Gen in host/dposlib/proto.py, 20 bytes). The generator output is always on — the
 * instrument has no output switch (manual: frequency, amplitude, offset, duty, waveform only); "off" = amplitude 0, offset 0.
 * SET writes the parameters like the GEN menu and calls gen_apply() (0x4004d18c), which clamps them (gen_clamp), builds the
 * waveform and loads it into the FPGA; the answer is the values read back after that. */
#define C_GET_GEN 0x0300
#define C_SET_GEN 0x0301
#define gen_apply ((void (*)(void))FW_GEN_APPLY)
#define GEN_WAVE   FW_GEN_WAVE           /* u8 0..14 */
#define GEN_FREQ   (FW_GEN_WAVE + 2)     /* s32 Hz */
#define GEN_AMPL   (FW_GEN_WAVE + 6)     /* s32 mV peak-to-peak */
#define GEN_OFFSET (FW_GEN_WAVE + 0xa)   /* s32 mV */
#define GEN_DUTY   (FW_GEN_WAVE + 0xe)   /* s32 0.1 % */

static void get_gen(uint8_t *o)
{
	int32_t ampl = (int32_t)REG32(GEN_AMPL), offset = (int32_t)REG32(GEN_OFFSET);

	o[0] = REG8(GEN_WAVE); o[1] = ampl != 0 || offset != 0; o[2] = o[3] = 0;
	put32(o + 4, REG32(GEN_FREQ)); put32(o + 8, (uint32_t)ampl); put32(o + 12, (uint32_t)offset); put32(o + 16, REG32(GEN_DUTY));
}

/* SET_GEN_ARB: one period of our own shape through the generator (24 INSTR 5). Payload: u32 freq (Hz of the whole period),
 * u16 n (2..2000), u16 0, n × s16 level in ‰ of the full swing (−1000 … 1000). Amplitude and offset stay as set by SET_GEN
 * (the swing −1000…1000 = the amplitude); the wave becomes "non-sine" for the output path. The firmware rebuilds its own
 * shape the next time anything calls gen_apply (its GEN menu, SET_GEN). */
#define C_SET_GEN_ARB 0x0302
#define gen_upload ((void (*)(void))FW_GEN_UPLOAD)
static int set_gen_arb(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t f, cnt, i, span = REG32(FW_GEN_SPAN);

	if (n < 8)
		return E_BAD_LEN;
	f = get32(p);
	cnt = get16(p + 4);
	if (cnt < 2 || cnt > 2000 || n < 8 + 2 * cnt) {
		r->text = "n 2..2000 levels";
		return E_BAD_LEN;
	}
	if (!f || (uint64_t)f * cnt > 125000000u) {
		r->text = "freq x n must be 1..125 MHz";
		return E_BAD_ARG;
	}
	if (span == 0 || span > 0x3000)
		span = 8000;
	for (i = 0; i < cnt; i++) {
		/* like the firmware's gen_build_wave: code = 0x2000 + shape · span, shape −1…1 — span is the PEAK (until 2026-10-26
		 * this used span/2: half the swing) */
		int32_t v = (int16_t)get16(p + 8 + 2 * i), code;
		if (v < -1000) v = -1000;
		if (v > 1000) v = 1000;
		code = 0x2000 + v * (int32_t)span / 1000;
		if (code < 0) code = 0;
		if (code > 0x3fff) code = 0x3fff;
		REG16(FW_GEN_BUF + 2 * i) = (uint16_t)code;
	}
	REG16(FW_GEN_N) = (uint16_t)cnt;
	REG32(GEN_FREQ) = f;
	if (REG8(GEN_WAVE) == 0)
		REG8(GEN_WAVE) = 1;             /* square: the output path for sharp edges (FPGA cmd 0x44 = wave != sine) */
	gen_upload();
	get_gen(r->out);
	r->out_len = 20;
	return OK;
}

/* GEN_KEY (24 INSTR 6, experiment): switch the generator output on / off by a list of durations, for IR with a carrier.
 *   u8 method: 0 — FPGA cmd 0x3d (1 = waveform load mode: playback stops; 0 = play), 1 — cmd 0x31 amplitude code (off = code),
 *             2 — dry run (timing only, no bus writes);
 *   u8 flags: bit 0 end with the output on (else off), bit 1 interrupts off during the run, bit 2 run now (in this command;
 *             else inside the next acquisition wait (wait_acq_done, every mode; not in STOP), so the instrument records it), bit 3 (method 0) "off" parks the output on the
 *             low half of the carrier period (playback restarts at address 0; the stopped output holds the last played
 *             sample; "off" moves by up to one carrier period), bit 6 (with bit 3) restart and stop low first, bit 4 STOP after the run (the record with it stays), bit 5
 *             poll the FPGA "done" status during the run (as wait_acq_done does);
 *   u16 count (0 = status only, ≤ 512), u16 off_code (method 1), u32 lead_us (off before the first "on"; the trigger needs the
 *   pre-trigger part of the record filled first), count × u16 µs: on, off, on… (0 inside the list: no toggle — the state goes on)
 *   → u8 pending, u8 0, u16 0, u32 runs, u32 last total µs, u32 last max lateness µs (µs: AVS counter 1 at 500 kHz × 2),
 *     u32 µs from the start when "done" was first seen (bit 5; 0 = never), u32 skips (bit 5: a record that finished during the
 *     lead was armed before — the run waits for the next one) */
#define C_GEN_KEY 0x0303
#define KEY_MAX 512
static u16 key_us[KEY_MAX], key_n, key_off, key_low = 0xffff;
static u32 key_lead;
static u8 key_method, key_flags, key_pending, key_low_half;
static u32 key_runs, key_total, key_late, key_done_us, key_skips;

static void key_set(int on)
{
	void (*cmd)(u32) = (void (*)(u32))FW_FPGA_WRITE_CMD, (*dat)(u32) = (void (*)(u32))FW_FPGA_WRITE_DATA;
	if (key_method == 2)                         /* dry run: timing only, no bus writes (diagnostics) */
		return;
	if (key_method == 0) {
		cmd(0x3d);
		dat(on ? 0 : 1);
	} else {
		u32 c = on ? REG32(FW_GEN_AMP_CODE) & 0xffff : key_off;
		cmd(0x31);
		dat(c >> 8);
		dat(c & 0xff);
	}
}

/* wait until the carrier (playing since t_on, µs) is in the low half of its period: playback restarts at address 0 on "on" and
 * the stopped output holds the last played sample */
static void key_wait_low(u32 t_on)
{
	u32 f = REG32(GEN_FREQ), per = f ? 1000000000u / f : 0, lo = key_low_half ? per / 2 : 0, ph;
	if (per)
		do
			ph = (u32)((u64)((REG32(AVS_CNT1) << 1) - t_on) * 1000 % per);
		while (ph < lo + per / 8 || ph > lo + 3 * per / 8);
}

static void key_run(void)
{
	u32 cpsr = 0, t0, t, due, i, late = 0, t_on = 0;

	key_low = 0xffff;
	if (key_flags & 8 && key_method == 0) {     /* flag bit 3: stop in the low half (which half of the period is low) */
		u32 n = REG16(FW_GEN_N);
		key_low = 0;
		key_low_half = n > 1 && REG16(FW_GEN_BUF + 2 * (n / 4)) > REG16(FW_GEN_BUF + 2 * (3 * n / 4));
	}
	if (key_flags & 2)
		__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	REG32(AVS_CTRL) |= 2;
	if (key_low != 0xffff && key_flags & 64) {  /* flag bit 6: the output may be playing (just set up): restart, stop low */
		key_set(1);
		t_on = REG32(AVS_CNT1) << 1;
		key_wait_low(t_on);
	}
	key_set(0);
	t0 = (REG32(AVS_CNT1) << 1);
	due = key_lead;
	key_done_us = 0;
	for (i = 0; i <= key_n; i++) {
		while ((t = (REG32(AVS_CNT1) << 1) - t0) < due)
			if (key_flags & 32 && !key_done_us) {   /* flag bit 5: poll the FPGA status like wait_acq_done does */
				((void (*)(void))FW_FPGA_READ_DONE)();
				if (REG8(FW_ACQ_DONE))
					key_done_us = ((REG32(AVS_CNT1) << 1) - t0) | 1;
				if (key_done_us && i == 0) {    /* finished during the lead: armed before the output went off (a stale
				                                   record) — keep the run for the next acquisition wait */
					if (key_flags & 2)
						__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
					key_skips++;
					return;
				}
			}
		if (t - due > late)
			late = t - due;
		if (i == key_n)
			break;
		if (i > 0 && !key_us[i] && i + 1 < key_n) {   /* a zero-length step continues the state: skip it and the next toggle
		                                                  (long "on" / "off" split into 65 535 µs pieces; no restart) */
			due += key_us[i + 1];
			i++;
			continue;
		}
		if ((i & 1) && key_low != 0xffff)        /* "off" in the low half of the carrier period */
			key_wait_low(t_on);
		key_set(!(i & 1));
		if (!(i & 1))
			t_on = (REG32(AVS_CNT1) << 1);
		due += key_us[i];
	}
	if (key_flags & 1)
		key_set(1);
	key_total = (REG32(AVS_CNT1) << 1) - t0;
	if (key_flags & 2)
		__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
	key_late = late;
	key_runs++;
	key_pending = 0;
	if (key_flags & 16)                          /* flag bit 4: STOP after this record (it stays on the screen) */
		REG8(FW_RUN_STATE) = 1;
}

static int gen_key(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u32 cnt, i;
	if (n < 10)
		return E_BAD_LEN;
	cnt = get16(p + 2);
	if (cnt) {
		if (cnt > KEY_MAX || n < 10 + 2 * cnt || p[0] > 2) {
			r->text = "method 0..2, count <= 512 durations";
			return E_BAD_ARG;
		}
		key_method = p[0];
		key_flags = p[1];
		key_off = get16(p + 4);
		key_lead = get32(p + 6);
		for (i = 0; i < cnt; i++)
			key_us[i] = get16(p + 10 + 2 * i);
		key_n = (u16)cnt;
		if (key_flags & 4)
			key_run();
		else
			key_pending = 1;
	}
	r->out[0] = key_pending;
	r->out[1] = r->out[2] = r->out[3] = 0;
	put32(r->out + 4, key_runs);
	put32(r->out + 8, key_total);
	put32(r->out + 12, key_late);
	put32(r->out + 16, key_done_us);
	put32(r->out + 20, key_skips);
	r->out_len = 24;
	return OK;
}

static int set_gen(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t mask;
	int32_t freq, ampl, offset, duty;

	if (n < 2 + 20)
		return E_BAD_LEN;
	mask = get16(p);
	freq = (int32_t)get32(p + 2 + 4); ampl = (int32_t)get32(p + 2 + 8);
	offset = (int32_t)get32(p + 2 + 12); duty = (int32_t)get32(p + 2 + 16);
	if ((mask & 1 && p[2] > 14) || (mask >> 2 & 1 && (freq < 0 || freq > 50000000)) ||
	    (mask >> 3 & 1 && (ampl < 0 || ampl > 5000)) || (mask >> 4 & 1 && (offset < -2500 || offset > 2500)) ||
	    (mask >> 5 & 1 && (duty < 1 || duty > 999))) {
		r->text = "wave 0..14, freq 0..50 MHz, ampl 0..5000 mV, offset -2500..2500 mV, duty 1..999";
		return E_BAD_ARG;
	}
	if (mask & 1) REG8(GEN_WAVE) = p[2];
	if (mask >> 2 & 1) REG32(GEN_FREQ) = (uint32_t)freq;
	if (mask >> 3 & 1) REG32(GEN_AMPL) = (uint32_t)ampl;
	if (mask >> 4 & 1) REG32(GEN_OFFSET) = (uint32_t)offset;
	if (mask >> 5 & 1) REG32(GEN_DUTY) = (uint32_t)duty;
	if (mask & 0x3d) {                  /* bit 1 (enabled) is not a device setting: the PC sends amplitude/offset 0 */
		gen_apply();
		((void (*)(u32, u32))FW_WIN_INVALIDATE)(WIN_BOTTOM_PANEL, 0x14);   /* redraw the GEN label */
	}
	get_gen(r->out);
	r->out_len = 20;
	return OK;
}

/* NOR_READ: copy of the SPI flash for a backup on the PC (CLAUDE.md: the plugin makes the NOR backup). Read only —
 * the firmware's own read function, the same one it uses for calibration and presets; nothing is ever written. */
#define C_NOR_READ 0x0F12
#define spi_flash_read ((int (*)(u32, u32, void *, u32))FW_SPI_FLASH_READ)

static int nor_read(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t addr, len;

	if (n < 8)
		return E_BAD_LEN;
	addr = get32(p);
	len = get32(p + 4);
	if (len > MAX_RESP) {
		r->detail = 4;
		r->text = "len > 65536";
		return E_BAD_ARG;
	}
	if (addr >= NOR_SIZE || len > NOR_SIZE - addr) {
		r->text = "SPI NOR 0..0x200000";
		return E_RANGE;
	}
	if (spi_flash_read(0, addr, r->out, len) != 0) {
		r->text = "spi_flash_read failed";
		return E_INTERNAL;
	}
	r->out_len = len;
	return OK;
}

/* Commands that read the instrument (21_protocol.md §5.1). Layouts = Info / Status in host/dposlib/proto.py. */
#define PLUGIN_VERSION 0x01000000u      /* 1.0.0 */
#define CAPS_MEM_READ  1u
#define CAPS_SNAP_SCREEN 4u
#define CAPS_SNAP_TRACE  16u
#define CAPS_CHANNEL     256u
#define CAPS_ACQ         128u
#define CAPS_TIMEBASE    512u
#define CAPS_TRIGGER     1024u
#define CAPS_TOUCH       64u
#define CAPS_NOR_READ    (1u << 15)
#define CAPS_GEN         (1u << 11)
#define CAPS_SNAP_WAVE   8u
#define DRAM_LO 0x40000000u
#define DRAM_HI 0x44000000u
#define CCU_LO  0x01C20000u              /* clock control unit (V3s), read-only window of MEM_READ */
#define CCU_HI  0x01C20400u
#define PIO_LO  0x01C20800u              /* GPIO ports (PIO): read-only window, whole words (PE6/PE7 check, 2026-11-08) */
#define PIO_HI  0x01C20C00u

static void put_bytes(uint8_t *p, const char *s, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n; i++)
		p[i] = *s ? (uint8_t)*s++ : 0;
}

static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

/* Snapshots (21_protocol.md §5.2): a copy made in one go between frames, so it is consistent, then read in pieces. */
#define C_SNAPSHOT      0x0400
#define C_READ_SNAPSHOT 0x0401
#define SNAP_SCREEN 1
#define SNAP_WAVE   2
#define SNAP_TRACE  3
#define WAV_MAX     0x00200000u          /* snapshot area up to PROTO_TX_ADDR */
#define wav_pack    ((void (*)(void))FW_WAV_PACK)   /* the firmware's "Save wave" serializer, without the file */
#define SNAP_BASE   0x43200000u
#define MAX_POINTS  47504u

static uint32_t snap_id, snap_len;

static void copy_bytes(uint8_t *dst, const volatile uint8_t *src, uint32_t n)
{
	uint32_t i;

	if (!(((uint32_t)dst | (uint32_t)src | n) & 3)) {
		for (i = 0; i < n / 4; i++)
			((uint32_t *)dst)[i] = ((const volatile uint32_t *)src)[i];
		return;
	}
	for (i = 0; i < n; i++)
		dst[i] = src[i];
}

/* TRACE: 48-byte header (TraceHeader + 2 × TraceChannel in host/dposlib/proto.py), then u16 samples of enabled channels. */
static uint32_t make_trace(uint8_t *s)
{
	static const uint32_t base[2] = { FW_CH1_BASE, FW_CH2_BASE }, pos[2] = { FW_CH1_POS, FW_CH2_POS },
			      samples[2] = { FW_CH1_SAMPLES, FW_CH2_SAMPLES };
	uint32_t n = REG32(FW_POINTS), mask = 0, off = 48, c;

	if (n > MAX_POINTS)
		return 0;
	for (c = 0; c < 2; c++)
		mask |= REG8(base[c]) ? 1u << c : 0;
	put32(s + 0, n); put32(s + 4, mask);
	put32(s + 8, REG32(FW_SRATE_MSA)); put32(s + 12, REG32(FW_SRATE_MSA + 4));
	s[16] = REG8(FW_TIMEBASE_IDX); s[17] = REG8(FW_TRIG_MODE); s[18] = REG8(FW_TRIG_EDGE); s[19] = REG8(FW_TRIG_SOURCE);
	put16(s + 20, REG16(FW_TRIG_LEVEL)); s[22] = REG8(FW_RUN_STATE); s[23] = (uint8_t)REG16(FW_SEGMENTS);
	put32(s + 24, REG32(FW_FRAME_COUNTER));
	for (c = 0; c < 2; c++) {
		uint8_t *t = s + 28 + 10 * c;
		t[0] = REG8(base[c] + CH_OFF_VDIV); t[1] = REG8(base[c] + CH_OFF_PROBE); t[2] = REG8(base[c] + CH_OFF_COUPLING);
		t[3] = REG8(base[c] + CH_OFF_BW); put32(t + 4, REG32(pos[c])); t[8] = REG8(base[c] + CH_OFF_FFT); t[9] = 0;
	}
	for (c = 0; c < 2; c++)
		if (mask >> c & 1) {
			copy_bytes(s + off, (const volatile uint8_t *)samples[c], 2 * n);
			off += 2 * n;
		}
	return off;
}

static int snapshot(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *s = (uint8_t *)SNAP_BASE, *o = r->out;
	uint32_t len;

	if (n < 1)
		return E_BAD_LEN;
	if (p[0] == SNAP_SCREEN) {
		len = FB_H * FB_STRIDE;
		copy_bytes(s, (const volatile uint8_t *)FW_FB_FRONT, len);
	} else if (p[0] == SNAP_WAVE) {
		wav_pack();                 /* RAM → g_ser_buf (shared with SPI-flash operations; none runs inside poll) */
		len = REG32(FW_WAV_SIZE);
		if (len == 0 || len > WAV_MAX) {
			r->text = "wav size out of range";
			return E_STATE;
		}
		copy_bytes(s, (const volatile uint8_t *)FW_SER_BUF, len);
	} else if (p[0] == SNAP_TRACE) {
		len = make_trace(s);
		if (!len) {
			r->text = "points per channel out of range";
			return E_STATE;
		}
	} else {
		r->text = "kind: 1 screen, 2 wave, 3 trace";
		return E_BAD_ARG;
	}
	snap_id++;
	snap_len = len;
	put32(o, snap_id); put32(o + 4, len); put32(o + 8, REG32(FW_FRAME_COUNTER)); o[12] = p[0]; o[13] = o[14] = o[15] = 0;
	r->out_len = 16;
	return OK;
}

static int read_snapshot(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t id, off, len;

	if (n < 12)
		return E_BAD_LEN;
	id = get32(p); off = get32(p + 4); len = get32(p + 8);
	if (!snap_id || id != snap_id) {
		r->text = "stale snapshot";
		return E_STATE;
	}
	if (len > MAX_RESP) {
		r->detail = 8;
		r->text = "len > 65536";
		return E_BAD_ARG;
	}
	if (off > snap_len)
		off = snap_len;
	if (len > snap_len - off)
		len = snap_len - off;
	copy_bytes(r->out, (const volatile uint8_t *)(SNAP_BASE + off), len);
	r->out_len = len;
	return OK;
}

/* Channel settings (21_protocol.md §5.3; layout = Channel in host/dposlib/proto.py, 16 bytes).
 * SET writes the setting bytes like the channel menu does, then SysConfigExec() applies them — it calls vertical_apply →
 * vdiv_calc_values (0x4004a608), which recomputes volts/div with the probe factor for both channels. */
#define C_GET_CHANNEL 0x0100
#define C_SET_CHANNEL 0x0101
#define sysconfig_exec ((void (*)(void))FW_SYSCONFIG_EXEC)
#define win_invalidate ((void (*)(u32, u32))FW_WIN_INVALIDATE)

static const uint32_t ch_base[2] = { FW_CH1_BASE, FW_CH2_BASE }, ch_pos[2] = { FW_CH1_POS, FW_CH2_POS };
static const uint8_t ch_field_off[6] = { 0, CH_OFF_VDIV, CH_OFF_COUPLING, CH_OFF_PROBE, CH_OFF_BW, CH_OFF_FFT };
static const uint8_t ch_field_max[6] = { 1, 12, 1, 2, 2, 1 };   /* enabled, vdiv_idx, coupling, probe, bw, fft */
#define POS_MAX 503

static void get_channel(uint32_t c, uint8_t *o)
{
	static const uint32_t probe_mul[3] = { 1, 10, 100 };
	uint32_t i, vdiv = REG8(ch_base[c] + CH_OFF_VDIV), probe = REG8(ch_base[c] + CH_OFF_PROBE);

	for (i = 0; i < 6; i++)
		o[i] = REG8(ch_base[c] + ch_field_off[i]);
	o[6] = o[7] = 0;
	put32(o + 8, REG32(ch_pos[c]));
	put32(o + 12, vdiv <= 12 && probe <= 2 ? REG32(FW_VDIV_TABLE + 8 * vdiv) * probe_mul[probe] : 0);
}

static int set_channel(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t c, mask, i;
	int32_t pos;

	if (n < 4 + 16)
		return E_BAD_LEN;
	c = p[0];
	mask = get16(p + 2);
	if (c > 1) {
		r->text = "channel 0 (CH1) or 1 (CH2)";
		return E_BAD_ARG;
	}
	for (i = 0; i < 6; i++)                 /* check everything first: nothing is written if one value is wrong */
		if (mask >> i & 1 && p[4 + i] > ch_field_max[i]) {
			r->detail = (uint16_t)(4 + i);
			r->text = "value out of range";
			return E_BAD_ARG;
		}
	pos = (int32_t)get32(p + 4 + 8);
	if (mask >> 6 & 1 && (pos < 0 || pos > POS_MAX)) {
		r->detail = 12;
		r->text = "pos_px 0..503";
		return E_BAD_ARG;
	}
	for (i = 0; i < 6; i++)
		if (mask >> i & 1)
			REG8(ch_base[c] + ch_field_off[i]) = p[4 + i];
	if (mask >> 6 & 1)
		REG32(ch_pos[c]) = (uint32_t)pos;
	if (mask) {
		sysconfig_exec();
		win_invalidate(WIN_BOTTOM_PANEL, 0x14);    /* redraw the channel labels, as the menus do (0x14: none if not open) */
	}
	get_channel(c, r->out);
	r->out_len = 16;
	return OK;
}

/* Timebase, trigger, run/stop (21_protocol.md §5.3; layouts = Timebase / Trigger / Status in host/dposlib/proto.py).
 * Applied like the menus: timebase via set_timebase(idx) (0x4003be50, as the HOR menu 0x400533a0 does), everything
 * else by writing the setting bytes; then SysConfigExec() (horizontal + vertical + trigger apply) and a panel redraw. */
#define C_GET_TIMEBASE 0x0102
#define C_SET_TIMEBASE 0x0103
#define C_GET_TRIGGER  0x0104
#define C_SET_TRIGGER  0x0105
#define C_SET_ACQ      0x0200
#define set_timebase ((void (*)(u32))FW_SET_TIMEBASE)
#define trig_50pct   ((void (*)(void))FW_TRIG_50PCT)
#define autoset      ((void (*)(void))FW_AUTOSET)  /* loads its own argument (0x40544e68) into r0 at 0x4004c7c4 */
#define TB_MIN 12
#define TB_MAX 42

static void apply_settings(void)
{
	sysconfig_exec();
	win_invalidate(WIN_BOTTOM_PANEL, 0x14);
}

static void get_timebase(uint8_t *o)
{
	o[0] = REG8(FW_TIMEBASE_IDX); o[1] = o[2] = o[3] = 0;
	put32(o + 4, REG32(FW_SRATE_MSA)); put32(o + 8, REG32(FW_SRATE_MSA + 4));
	put32(o + 12, REG32(FW_POINTS));
}

static int set_timebase_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	if (n < 4)
		return E_BAD_LEN;
	if (get16(p) & 1) {
		if (p[2] < TB_MIN || p[2] > TB_MAX) {
			r->detail = 2;
			r->text = "timebase index 12..42";
			return E_BAD_ARG;
		}
		set_timebase(p[2]);
		apply_settings();
	}
	get_timebase(r->out);
	r->out_len = 16;
	return OK;
}

static void get_trigger(uint8_t *o)
{
	o[0] = REG8(FW_TRIG_MODE); o[1] = REG8(FW_TRIG_EDGE); o[2] = REG8(FW_TRIG_SOURCE); o[3] = REG8(FW_TRIG_HF);
	put16(o + 4, REG16(FW_TRIG_LEVEL)); o[6] = o[7] = 0;
}

static int set_trigger_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	static const uint32_t addr[4] = { FW_TRIG_MODE, FW_TRIG_EDGE, FW_TRIG_SOURCE, FW_TRIG_HF };
	static const uint8_t max[4] = { 2, 1, 1, 3 };
	uint32_t mask, i;
	int32_t level;

	if (n < 2 + 8)
		return E_BAD_LEN;
	mask = get16(p);
	for (i = 0; i < 4; i++)
		if (mask >> i & 1 && p[2 + i] > max[i]) {
			r->detail = (uint16_t)(2 + i);
			r->text = "value out of range";
			return E_BAD_ARG;
		}
	level = (int16_t)get16(p + 6);
	if (mask >> 4 & 1 && !(p[8] & 1) && (level < 0 || level > POS_MAX)) {
		r->detail = 6;
		r->text = "level_px 0..503";
		return E_BAD_ARG;
	}
	for (i = 0; i < 4; i++)
		if (mask >> i & 1)
			REG8(addr[i]) = p[2 + i];
	if (mask >> 4 & 1) {
		if (p[8] & 1)
			trig_50pct();               /* level from the signal, like the "50%" button */
		else
			REG16(FW_TRIG_LEVEL) = (uint16_t)level;
	}
	if (mask)
		apply_settings();
	get_trigger(r->out);
	r->out_len = 8;
	return OK;
}

/* 1 run, 2 stop, 3 single (trigger mode single + run), 4 autoset. */
static int set_acq(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	if (n < 1)
		return E_BAD_LEN;
	switch (p[0]) {
	case 1: REG8(FW_RUN_STATE) = 0; break;
	case 2: REG8(FW_RUN_STATE) = 1; break;
	case 3: REG8(FW_TRIG_MODE) = 1; REG8(FW_RUN_STATE) = 0; apply_settings(); break;
	case 4: autoset(); apply_settings(); break;   /* = the Auto button (0x400522f0 → b 0x4004c7c4); runs its own frames, seconds */
	default: r->text = "1 run, 2 stop, 3 single"; return E_BAD_ARG;
	}
	win_invalidate(WIN_BOTTOM_PANEL, 0x14);
	return proto_cmd(C_GET_STATUS, p, 0, r);
}

static int view_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r);   /* decview.c / lcrview.c */

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *o = r->out;
	uint32_t i, addr, len;

	switch (cmd) {
	case C_GET_CHANNEL:
		if (n < 1 || p[0] > 1)
			return E_BAD_ARG;
		get_channel(p[0], r->out);
		r->out_len = 16;
		return OK;
	case C_SET_CHANNEL:
		return set_channel(p, n, r);
	case C_GET_TIMEBASE:
		get_timebase(r->out);
		r->out_len = 16;
		return OK;
	case C_SET_TIMEBASE:
		return set_timebase_cmd(p, n, r);
	case C_GET_TRIGGER:
		get_trigger(r->out);
		r->out_len = 8;
		return OK;
	case C_SET_TRIGGER:
		return set_trigger_cmd(p, n, r);
	case C_SET_ACQ:
		return set_acq(p, n, r);
	case C_TOUCH:
		return touch_cmd(p, n, r);
	case C_NOR_READ:
		return nor_read(p, n, r);
	case C_GET_GEN:
		get_gen(r->out);
		r->out_len = 20;
		return OK;
	case C_GEN_KEY:
		return gen_key(p, n, r);
	case C_SET_GEN_ARB:
		return set_gen_arb(p, n, r);
	case C_SET_GEN:
		return set_gen(p, n, r);
	case C_SNAPSHOT:
		return snapshot(p, n, r);
	case C_READ_SNAPSHOT:
		return read_snapshot(p, n, r);
	case C_GET_INFO:
		o[0] = PROTO_MAJOR; o[1] = PROTO_MINOR; put16(o + 2, MAX_REQ); put32(o + 4, MAX_RESP);
		put32(o + 8, CAPS_MEM_READ | CAPS_SNAP_SCREEN | CAPS_SNAP_TRACE | CAPS_CHANNEL | CAPS_ACQ | CAPS_TIMEBASE | CAPS_TRIGGER | CAPS_TOUCH | CAPS_NOR_READ | CAPS_GEN | CAPS_SNAP_WAVE | CAPS_FILES); put32(o + 12, PLUGIN_VERSION); put_bytes(o + 16, PLUGIN_BUILD, 16);
		put32(o + 32, 0x20250619u); put32(o + 36, fw_check);
		put16(o + 40, FB_W); put16(o + 42, FB_H); put16(o + 44, FB_STRIDE); o[46] = 1; o[47] = 2;
		put32(o + 48, (u32)__load_start); put32(o + 52, (u32)__bss_end - (u32)__load_start);
		put32(o + 56, SNAP_BASE); put32(o + 60, 0x43800000u - SNAP_BASE);   /* up to the launcher's app region */
		r->out_len = 64;
		return OK;
	case C_GET_STATUS:
		update_seqs();              /* the request may have changed settings in this frame (SET_ACQ autoset) */
		put32(o + 0, REG32(FW_FRAME_COUNTER)); put32(o + 4, settings_seq); put32(o + 8, capture_seq);
		o[12] = REG8(FW_RUN_STATE); o[13] = REG8(FW_TRIG_MODE); o[14] = 255; o[15] = 0;
		o[16] = REG8(FW_BATTERY); o[17] = REG8(FW_USB_TYPE); o[18] = (uint8_t)touch_queue_len(); o[19] = REG8(FW_VIEWING_FILE);
		put32(o + 20, (REG8(FW_CH1_BASE) ? 1u : 0) | (REG8(FW_CH2_BASE) ? 2u : 0));
		put32(o + 24, REG32(FW_POINTS));
		put64(o + 28, (uint64_t)REG32(FW_SRATE_MSA) | (uint64_t)REG32(FW_SRATE_MSA + 4) << 32);
		o[36] = REG8(FW_TIMEBASE_IDX); o[37] = o[38] = o[39] = 0;
		r->out_len = 40;
		return OK;
	case C_MEM_READ:
		if (n < 8) {
			r->detail = 8;
			return E_BAD_LEN;
		}
		addr = get32(p);
		len = get32(p + 4);
		if (len > MAX_RESP) {
			r->detail = 4;
			r->text = "len > 65536";
			return E_BAD_ARG;
		}
		if (((addr >= CCU_LO && addr < CCU_HI && len <= CCU_HI - addr) || (addr >= PIO_LO && addr < PIO_HI && len <= PIO_HI - addr)) && !(addr & 3) && !(len & 3)) {
			/* clock registers (CCU), read only, whole words — for the CPU / bus clocks (24 NEXT) */
			for (i = 0; i < len; i += 4) {
				uint32_t w = REG32(addr + i);
				o[i] = (uint8_t)w; o[i + 1] = (uint8_t)(w >> 8); o[i + 2] = (uint8_t)(w >> 16); o[i + 3] = (uint8_t)(w >> 24);
			}
			r->out_len = len;
			return OK;
		}
		if (addr < DRAM_LO || addr >= DRAM_HI || len > DRAM_HI - addr) {
			r->text = "DRAM 0x40000000..0x44000000, or CCU 0x01C20000..0x01C20400 / PIO 0x01C20800..0x01C20C00 in words";
			return E_RANGE;
		}
		for (i = 0; i < len; i++)
			o[i] = ((const volatile uint8_t *)addr)[i];
		r->out_len = len;
		return OK;
	}
#ifndef APP_LCR
	if (cmd == C_BURST)
		return burst_cmd(p, n, r);
#endif
#ifdef PROBE
	{
		int e = probe_cmd(cmd, p, n, r);
		if (e != E_UNKNOWN_CMD)
			return e;
	}
#endif
	{
		int e = view_cmd(cmd, p, n, r);      /* the view: decoder (decview.c) or LCR meter (lcrview.c) */
		if (e != E_UNKNOWN_CMD)
			return e;
	}
	return files_cmd(cmd, p, n, r);  /* files, REBOOT (files.c) */
}

#ifdef APP_LCR
#include "lcrview.c"                   /* LCR meter view (29): the same frame composition, own layout */
#else
#include "decview.c"                   /* decoder view (28): layout instead of the scope area */
#endif

/* The capture wait (wait_acq_done) polls the FPGA until the trigger comes; in Normal / Single without a trigger it never
 * returns, the main loop stops and so does USB (found 2026-10-26). Only a touch ends it (touch_check_abort sets the touch
 * flags). The bl touch_check_abort in that loop goes through our function: the firmware's check first, then, when a USB
 * request waits in the receive ring or a response is still going out, the same flags as a touch — under the same condition
 * (aborting allowed, not latched yet). The capture is dropped exactly as on a touch; the main loop serves USB and waits again. */
static void wait_poll(void)
{
	((void (*)(void))FW_TOUCH_CHECK_ABORT)();
	if (key_pending) {                 /* the acquisition is armed: keying now lands in the record; no abort this time (that would
	                                      throw the record away), the FPGA has finished it by now */
		key_run();
		return;
	}
	if ((rx.head != rx.tail || out_frame || el_pending()) && REG8(FW_TOUCH_FLAGS + 0x16) && !REG8(FW_TOUCH_FLAGS + 0x14)) {
		REG8(FW_TOUCH_FLAGS + 0x14) = 1;
		REG8(FW_TOUCH_FLAGS + 0x15) = 1;
		REG8(FW_TOUCH_FLAGS + 0x17) = 1;
	}
}

static void install_wait_hook(void)
{
	u32 cpsr;

	if (REG32(FW_WAIT_ABORT_CALL) != WAIT_CALL_OLD || REG32(FW_CAVE_STUB2) || REG32(FW_CAVE_STUB2 + 4))
		return;
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	REG32(FW_CAVE_STUB2) = 0xe51ff004u;         /* ldr pc, [pc, #-4] */
	REG32(FW_CAVE_STUB2 + 4) = (u32)wait_poll;
	REG32(FW_WAIT_ABORT_CALL) = WAIT_CALL_NEW;  /* bl FW_CAVE_STUB2 */
	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
}

static void poll_usbcdc(void)
{
	frames++;
	usb_service();
	files_tick();                      /* REBOOT after its response has gone out */
	update_seqs();
	touch_step();
	view_touch();
	if (REG8(FW_USB_TYPE) == USB_CDC) {
		if (frames % MSG_EVERY == 0 && REG32(FW_USB_CONNECTED) && rx_packets == 0)
			send_fifo_report();     /* reports only until the PC starts sending, so they never mix with the echo */
	}
	draw_status();
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;
	u32 i, bad = 0;

	for (p = __bss_start; p < __bss_end; p++)   /* stage 0 loads only .text+.data */
		*p = 0;
	bad = fw_sigs_check(&fw_check);  /* 32-bit mask of the first entries; the start decision is `bad` */
	(void)i;
	if (bad)
		return 0;                   /* not the image we were built for: stay stock */
	set_usb_strings();
	usb_attach();
	install_present_hook();
	install_wait_hook();
	view_init();                     /* decoder: chip descriptions from /decoders/chips (read only) */
	return poll_usbcdc;
}
