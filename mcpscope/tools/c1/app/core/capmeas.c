/* CAPTURE / MEAS_READ (capmeas.h, docs/53 §7). */
#include "hw.h"
#include "proto.h"
#include "fpga_bus.h"
#include "fpga_map.h"
#include "fpga_csi.h"
#include "owner.h"
#include "usb_musb.h"
#include "stream.h"                             /* stream_running (T-021b) */
#include "analog.h"
#include "p1frame.h"
#include "capmeas.h"

static struct {
	u32 pending, frame, err, rate, valid, chmode;   /* valid: frame `frame` came from CAPTURE (rate = kS/s at its arm) */
	const char *why;                        /* text of the last failure (FRAME_ARM / FRAME_READ) */
	u8 sid, tr;
} cap;

static int cap_alive(void) { return cap.pending; }
int capmeas_pending(void) { return cap.pending; }
static u8 st[40 + P1_SEG_INFO];

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }

static int p1(u16 cmd, const u8 *q, u32 n, u8 *out, struct cmd_result *r)
{
	struct cmd_result x = { out, 0, 0, 0 };
	int e = p1_cmd_from_cap(cmd, q, n, &x);       /* R1 nested in CAPTURE: a user FRAME_ARM is refused meanwhile */
	if (r) {
		r->text = x.text;
		r->out_len = x.out_len;
	}
	return e;
}

/* CAPTURE: u8 stream id (0 = 1), u8 transport (1 Wi-Fi UDP, 2 USB; 0 = the channel the command came on), u16 flags (bit0: no CPU measurements),
 * u32 timeout ms (0 = 2000, <= 600000) → 8 bytes: u8 stream id, u8 1, u16 0, u32 frame id. The frame (one R1 segment of
 * 49 152 bytes, docs/56) then comes as stream `id` (kind 1, data, kind 2) as soon as it is captured. */
static int capture(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 q[16], o[24];
	int e;

	if (n != 8)
		return E_BAD_LEN;
	if (cap.pending || p1_busy()) {
		r->text = "a capture or a Р1 frame is in progress (FRAME_STOP first)";
		return E_BUSY;
	}
	stream_unstick_tail();                      /* a USB queue the PC stopped reading would block FRAME_ARM for ever (1d3c297);
	                                               T-021b (SEC-T-029b № 1): not a running stream's (its own rule, 8 s) */
	/* Hold the acquisition and the capture buffer until the frame stream is open: no STREAM_OPEN of the CSI or of this
	 * memory in between (owner.c; R1 inside is nested). Released right before FRAME_READ. */
	e = owner_take_cmd(OW_CAPTURE, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO, CAP_BUF_HI, cap_alive, r);
	if (e)
		return e;
	cap.pending = 1;
	put32(q, 0);
	put16(q + 4, 1);
	put16(q + 6, get16(p + 2) & 1);
	put32(q + 8, get32(p + 4) ? get32(p + 4) : 2000);
	put32(q + 12, 0);
	e = p1(C_FRAME_ARM, q, 16, o, r);
	if (e) {
		cap.pending = 0;
		owner_release(OW_CAPTURE);
		cap.why = r->text;
		return e;                                   /* FRAME_ARM's reason (battery, streams, FPGA, scope9…) */
	}
	cap.err = 0;
	cap.why = 0;
	cap.valid = 1;
	cap.frame = get32(o);
	cap.rate = analog_rate_ksps();
	cap.chmode = analog_chmode();
	cap.sid = p[0] ? p[0] : 1;
	/* default transport: the channel this command came on (USB context ≠ the ESP's default output, proto.h) */
	cap.tr = p[1] ? p[1] : (proto_cur && proto_cur->out != proto_out ? 2 : 1);
	r->out[0] = cap.sid; r->out[1] = 1; r->out[2] = cap.tr; r->out[3] = 0;
	put32(r->out + 4, cap.frame);
	r->out_len = 8;
	return OK;
}

void capmeas_poll(void)
{
	u8 q[8] = { 0, 0, 0, 0 }, o[64];
	struct cmd_result x = { o, 0, 0, 0 };
	u32 s;

	if (!cap.pending || p1_busy())
		return;
	p1(C_FRAME_STAT, q, 4, st, 0);
	cap.pending = 0;
	owner_release(OW_CAPTURE);                  /* the stream below takes the memory itself (OW_STREAM_BUF) */
	s = st[4];
	if (get32(st) != cap.frame || s != P1_READY) {     /* timeout / error / stopped: FRAME_STAT says which */
		cap.err = s ? s : 0xff;
		cap.why = s == P1_TIMEOUT ? "no trigger within the timeout" : "Р1 frame failed or was stopped (FRAME_STAT)";
		return;
	}
	q[0] = cap.sid; q[1] = cap.tr;
	put16(q + 2, 0);
	put16(q + 4, 1);
	put16(q + 6, 0);
	if (p1_cmd_from_cap(C_FRAME_READ, q, 8, &x) != OK) {
		cap.err = 0xfe;
		cap.why = x.text ? x.text : "FRAME_READ refused";
	}
	/* TODO (docs/45 §0.5): event "frame ready" once the event queue (events.h, MCP agent) is in git */
}

/* MEAS_READ: [u16 segment (0xFFFF or nothing = the last one)] → 40 bytes + text: u32 frame id, u16 segment, u8 source (1 = CPU
 * over the R1 frame, 2 = FPGA block Zh, 0 = not measured), u8 flags (bit0 measured, bit1 trigger crossing, bit2 CAPTURE frame,
 * bit3 rate/mode = now, bits 5:4 channel 0 CH1 / 1 CH2 / 2 both mixed), u8 min, u8 max, u16 rising crossings, s32 mean q8,
 * u32 rms q8 (AC), u32 period q8 (full-rate samples), u32 frequency mHz (0 = no period), u32 rate kS/s (at the CAPTURE; flags
 * bit2 = frame from CAPTURE, bit3 = rate is the current one), u32 last CAPTURE error, u32 last CAPTURE frame id, text. Codes; volts on
 * the PC with SETTINGS_GET/GET_CAL. */
static int meas(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 q[4];
	u32 seg, done, per, mine, rate, k = 40, i, cm, chf, sf;
	const u8 *s = st + 40;
	u8 *o = r->out;

	/* No bus access here: the numbers are what R1 stored with the segment — the CPU ones (scope8, segment flags bit1) or
	 * the FPGA measurement block Zh (scope9, bit2; p1frame.c measure9). scope9 frames exist only once its ring is readable
	 * (FRAME_ARM refuses until then, docs/56 §1d). */
	if (n != 0 && n != 2)
		return E_BAD_LEN;
	put16(q, 0);
	put16(q + 2, 0);
	p1(C_FRAME_STAT, q, 4, st, 0);
	done = get16(st + 6);
	if (!done) {
		r->text = "no frame yet (CAPTURE or FRAME_ARM first)";
		return E_STATE;
	}
	seg = n == 2 && get16(p) != 0xFFFF ? get16(p) : done - 1;
	if (seg >= done) {
		r->text = "no such segment";
		return E_BAD_ARG;
	}
	put16(q, seg);
	put16(q + 2, 1);
	p1(C_FRAME_STAT, q, 4, st, 0);
	per = get32(s + 28);
	mine = cap.valid && get32(st) == cap.frame;   /* this frame came from CAPTURE (else a direct FRAME_ARM) */
	rate = mine ? cap.rate : analog_rate_ksps();
	/* channel of the numbers: R1 measures the whole frame, which is one channel only in a one-channel mode (scope8 CPU: all
	 * lanes; scope9 block Zh: channel 0 of the frame). Mode at the CAPTURE, else the current one (flags bit3). */
	cm = mine ? cap.chmode : analog_chmode();
	chf = cm == 1 ? 0u : cm == 2 ? 1u : 2u;     /* 0 CH1, 1 CH2, 2 both channels mixed (two-channel mode) */
	put32(o, get32(st));
	put16(o + 4, seg);
	sf = get16(s + 6);                          /* segment flags: bit1 CPU measurements, bit2 FPGA (block Zh) */
	o[6] = (u8)(sf & 4 ? 2 : sf & 2 ? 1 : 0);   /* source: 1 CPU, 2 FPGA, 0 not measured */
	o[7] = (u8)((sf & 6 ? 1 : 0) | (s[2] ? 2 : 0) | mine << 2 | !mine << 3 | chf << 4);
	/* flags: bit0 measured, bit1 crossing, bit2 CAPTURE frame, bit3 rate/mode = now, bits 5:4 channel (0 CH1, 1 CH2, 2 mixed) */
	o[8] = s[16]; o[9] = s[17];
	put16(o + 10, get16(s + 18));
	put32(o + 12, get32(s + 20));
	put32(o + 16, get32(s + 24));
	put32(o + 20, per);
	put32(o + 24, per ? (u32)((u64)rate * 1000u * 256u * 1000u / per) : 0);   /* Hz × 1000 */
	put32(o + 28, rate);
	put32(o + 32, cap.err);
	put32(o + 36, cap.frame);
	for (i = 0; cap.why && cap.why[i] && i < 120; i++)
		o[k++] = (u8)cap.why[i];
	r->out_len = k;
	return OK;
}

int capmeas_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	if (cmd == C_CAPTURE_V2)
		return capture(p, n, r);
	if (cmd == C_MEAS_READ)
		return meas(p, n, r);
	return E_UNKNOWN_CMD;
}

const char capmeas_d_capture[] =
	"\"doc\":\"one triggered frame (P1 segment, 8 lanes x 6144 B) sent as stream sid as soon as it is captured; "
	"FRAME_STAT shows a timeout\",\"params\":[{\"name\":\"sid\",\"type\":\"u8\",\"default\":1},"
	"{\"name\":\"transport\",\"type\":\"u8\",\"enum\":[\"same_as_command\",\"wifi\",\"usb\"],\"default\":0},"
	"{\"name\":\"flags\",\"type\":\"u16\",\"default\":0,\"doc\":\"bit0: no CPU measurements\"},"
	"{\"name\":\"timeout_ms\",\"type\":\"u32\",\"default\":0,\"doc\":\"0 = 2000\"}],"
	"\"reply\":[{\"name\":\"sid\",\"type\":\"u8\"},{\"name\":\"state\",\"type\":\"u8\"},{\"name\":\"transport\",\"type\":\"u8\"},{\"name\":\"_pad\",\"type\":\"u8\"},"
	"{\"name\":\"frame_id\",\"type\":\"u32\"}]";
const char capmeas_d_meas[] =
	"\"doc\":\"measurements of a P1 segment (CPU on scope8): codes; volts on the PC\","
	"\"params\":[{\"name\":\"segment\",\"type\":\"u16\",\"default\":65535,\"optional\":true,\"doc\":\"65535 = last\"}],"
	"\"reply\":[{\"name\":\"frame_id\",\"type\":\"u32\"},{\"name\":\"segment\",\"type\":\"u16\"},{\"name\":\"source\",\"type\":\"u8\",\"enum\":[\"none\",\"cpu\",\"fpga\"]},"
	"{\"name\":\"flags\",\"type\":\"u8\",\"doc\":\"bit0 measured, bit1 crossing, bit2 CAPTURE frame, bit3 rate/mode now, bits5:4 channel 0 CH1 1 CH2 2 mixed\"},{\"name\":\"min\",\"type\":\"u8\"},{\"name\":\"max\",\"type\":\"u8\"},"
	"{\"name\":\"edges\",\"type\":\"u16\"},{\"name\":\"mean_q8\",\"type\":\"i32\"},{\"name\":\"rms_q8\",\"type\":\"u32\"},"
	"{\"name\":\"period_q8\",\"type\":\"u32\",\"unit\":\"samples/256\"},{\"name\":\"freq_mHz\",\"type\":\"u32\"},"
	"{\"name\":\"rate_ksps\",\"type\":\"u32\"},{\"name\":\"capture_err\",\"type\":\"u32\"},"
	"{\"name\":\"capture_frame\",\"type\":\"u32\"}],\"reply_tail\":\"text\"";
