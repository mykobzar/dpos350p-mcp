/* FPGA service commands 0x0F50…0x0F5E of the C1 check app for the mcpscope family of FPGA designs.
 * Replaces fw/core/fpga_cmds.c (there — admission of scope8/scope9 designs by USERCODE from the PC, scope8 generator, BUS_TEST); the same codes and
 * the same external interface (fpga_cmds.h), a different admission:
 *   - admission (FPGA_ARM) — only for a family design identified on the bus (fpga_id_read: "our" ID 0x0001, signature
 *     "S9" with checksum, map version from the list), with a build number equal to the one sent by the PC and listed in c1_family.h; map
 *     version 0x0000 = signature byte 2; capability table 0x0030…0x003F — format 1 and checksum; the stock design and
 *     any other — refusal, nothing is written to the registers;
 *   - every admitted command first identifies the design again (the ESP module can change the design); a change — refusal;
 *   - writing — only to registers of the family map that this design has (list and meaning of "present in the table" —
 *     c1_writable, M-4 of the C1-B review, № 144); power (0x0003, 0x006C, 0x0B00…), generator, except 0x0900 = 0/1 (F1 step (5):
 *     levels and waveform — no), — are not written; channel input (0x0300…) — by the chan_writable check (chan.c, P-8 B1: CH2
 *     only with 0x0034 bit 5, relays — with the window of safety rule 11), for all write paths;
 *   - without admission only 0x0001 (up to 8 bytes) and 0x0002 (charge flag) are read — fpga_bus.c;
 *   - check capture of one frame (CAPTURE): lines per frame 0x0A02/03, output 0x0A00, csi_capture, output off;
 *   - F2 (task F2, processor side): FAST_FRAME 0x0F5E — one FAST frame per command (modes 1–5):
 *     check of the FAST frame restrictions, arm, wait for "series ready", upload request, csi_capture, header parsing — fast_frame();
 *   - F1: TB_SET/TB_GET (c1_cmds.c → c1_tb_set: ADC clock 80…100 MHz, not above 0x0033, only without output, wait for the clock
 *     start 100 ms, rollback), BUS_TEST = fast write 0x0020…0x0025 with the ADC clock running (c1_fast_write), "0x01 test" and the check
 *     "is it the stock design" for "Loader"/REBOOT (c1_power_probe01, c1_stock_now); GEN_OFF, GEN_CLK1 — E_UNSUPPORTED.
 * Buffer → ESP (BUF_STREAM, BUF_STAT) and BUF_WRITE — unchanged (fw/core/fpga_cmds.c:530-608): they do not touch FPGA memory. */
#include "hw.h"
#include "proto.h"
#include "spi_esp.h"
#include "fpga_bus.h"
#include "fpga_csi.h"
#include "p2rec.h"
#include "fpga_cmds.h"
#include "owner.h"
#include "stream.h"
#include "usb_musb.h"
#include "series.h"
#include "c1_family.h"
#include "c1_cmds.h"
#include "ms5351.h"
#include "analog_rate.h"
#include "c1_sine.h"
#include "rxcal.h"
#include "lanecal.h"
#include "trig_fast.h"
#include "chan.h"
#include "design.h"

#define C_FPGA_ARM     0x0F50
#define C_FPGA_REGW    0x0F51
#define C_FPGA_REGR    0x0F52
#define C_CAPTURE      0x0F53
#define C_BUF_STREAM   0x0F54
#define C_BUF_STAT     0x0F55
#define C_FPGA_STATUS  0x0F56
#define C_BUF_WRITE    0x0F57
#define C_BUS_TEST     0x0F58
#define C_FPGA_REGW16  0x0F59
#define C_FPGA_REGR16  0x0F5A
#define C_GEN_OFF      0x0F5B
#define C_GEN_CLK1     0x0F5C
#define C_GEN_SINE     0x0F5D     /* F1-S return 1 (Ch-010): one waveform — a sine from a constant table, then the output */
#define C_FAST_FRAME   0x0F5E     /* F2: one FAST frame per command (fast_frame) */
#define BS_DEFAULT_FRAME SPI_ESP_MAXDATA

#define FAM_ROW(b) (b),
static const u16 family[] = { C1_FAMILY_ALL(FAM_ROW) 0 };        /* 0 — end of the list (number 0 is not admitted) */
#undef FAM_ROW

static u32 armed, armed_uc, arm_fails, caps_n, gen_on;
static u32 safe_path;                          /* P-10 Z1 review Z-1: fpga_gen_safe in progress — do not recompute the trigger */
/* Relays and channel settings (0x0300…): a single check, relay window of safety rule 11 (200 ms between changes, 60 ms settling), mirror and
 * return to the coarsest range — module chan.c (P-8 B1; before, here — only CH1 from the F1-S return 2 list, № 193). */
static u32 probe01_n, probe01_res, tb_ksps, tb_verdict = 0xff, fast_n;
static u8 last_id[FPGA_ID_LEN], armed_sig[8], dcaps[16], dstate[2], dmap;
static struct csi_result last_cap;
static u32 last_mode, last_frames = 0xffffffffu;

static struct {
	u32 running, addr, len, sent, seq, word, frames, errors, dpf, gap_us, t0_us, t1_us;
} bs;

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* USERCODE as the PC sends it (0x0000XXXX), or as a hexadecimal notation of the JTAG bytes (0xXXXX0000 byte-swapped) —
 * both notations of one build (fw/core/fpga_cmds.c:80-86) → 16 bits; 0 → 0. */
static u32 uc16(u32 uc)
{
	return (uc & 0xffffu) ? (uc & 0xffffu) : ((uc >> 24) | ((uc >> 8) & 0xff00u));
}

int c1_family_listed(u32 b)
{
	for (u32 i = 0; family[i]; i++)
		if (family[i] == b)
			return 1;
	return 0;
}

static u32 sig_build(const u8 *s) { return (u32)s[3] << 8 | s[4]; }

/* Family registers the check app writes on a PC command, given
 * the capability table c of this design and data d (value checks — for 0x0A00 and 0x0900). → 0 allowed; otherwise the refusal text.
 * Ports and ranges (through a port, 0xFFFF) — fpga_bus.c.
 * "The register is present in the capability table" (not defined by the spec — finding № 144) here means (choice F1-B 🟡):
 *   - the common part (0x0020…0x0025), (0x0100…0x0104, 0x0107, 0x0130), without block bits (0x0A00 bit 0, 0x0A02/03,
 *     0x0A30/31) is present in every design with map 0x10 and a format 1 table — admission checks them (admit: 0x0000 = signature
 *     byte 2 = 0x10, 0x0030 = 1); here — the same check once more (c[0] == 1), so that the rule stands at the write (C1-B review M-4);
 *   - a block with a bit in the table — only with that bit: lane correction 0x0200… — 0x0034 bit 1; stream header 0x0A07 — 0x0034
 *     bit 3; check counter (0x0A00 bit 1) — 0x0034 bit 4; generator 0x0900 — 0x0034 bit 0; FAST-specific part
 *     (0x0400…, 0x0600…, 0x0A20…, 0x0A00 bits 3:2 = 1) — 0x0031 = 2. */
const char *c1_writable(u32 a, u32 n, const u8 *d, const u8 c[16])
{
	u32 e = fpga_is_port(a) ? a : a + n - 1, fast = c[1] == 2;

	if (!n || e > 0xffffu)
		return "empty or wrapping range";
	if (c[0] != 1)
		return "capability table format is not 1 (S1 A4.2): common part unknown";
#define IN(lo, hi) (a >= (lo) && e <= (hi))
#define HITS(x) (a <= (x) && e >= (x))
	if (IN(0x0020, 0x0025))
		return 0;                                      /* check registers 0x0020…0x0023, port 0x0024, count reset 0x0025 */
	if (IN(0x0100, 0x0104) || IN(0x0107, 0x0107) || IN(0x0130, 0x0130))
		return 0;                                      /* receive: edge, duty, shift, delay step ports, channels */
	if (IN(0x0200, 0x0220))
		return (c[4] & 2) ? 0 : "0x0200..0x0220: no bus correction in this design (0x0034 bit 1)";
	if (HITS(0x0A07) && !(c[4] & 8))
		return "0x0A07: no frame header in this design (0x0034 bit 3)";
	if (HITS(0x0A00)) {                                /* value of 0x0A00 — by the block bits */
		u8 v = d[0x0A00 - a];
		if (v & 0xF0u)
			return "0x0A00: bits 4..7 are not defined (S1 A8.3)";
		if ((v & 2) && !(c[4] & 0x10))
			return "0x0A00 bit 1: no test counter in this design (0x0034 bit 4)";
		if (((v >> 2) & 3) > 1 || (((v >> 2) & 3) == 1 && !fast))
			return "0x0A00 bits 3:2: source 0 (stream) or 1 (FAST frame, 0x0031 = 2 only)";
	}
	if (IN(0x0A00, 0x0A00) || IN(0x0A02, 0x0A03) || IN(0x0A07, 0x0A07) || IN(0x0A30, 0x0A31))
		return 0;                                     /* output */
	if (IN(0x0A01, 0x0A01))                           /* F1-S return 1 (Ch-010): stream lane 0…7 — a sine frame from each of the 8 lanes */
		return d[0] <= 7 ? 0 : "0x0A01: stream lane 0..7";
	if (IN(0x0A20, 0x0A25) || IN(0x0A2B, 0x0A2B) || IN(0x0400, 0x04FF) || IN(0x0600, 0x06FF))
		return fast ? 0 : "0x0400/0x0600/0x0A20..: FAST part only (0x0031 = 2)";
	if (HITS(0x0003))
		return "0x0003 power off: power procedure only (S1 A5)";
	if (HITS(0x006C))
		return "0x006C button lock: only whoever asks the ESP to load a design (S1 A5)";
	if (a <= 0x0BFF && e >= 0x0B00)
		return "0x0B00..: power block, power procedure only (S1 A5)";
	if (a <= 0x03FF && e >= 0x0300)                    /* channel input: one check for all write paths — chan.c (P-8 B1);
	                                                      CH2 — only with 0x0034 bit 5; 0x0308, 0x0309, generator PWM — no */
		return chan_writable(a, n, d, c);
	if (a == 0x0900 && n == 1) {                       /* F1 step (5): generator output — only bit 0, without waveform and levels */
		if (!(c[4] & 1))
			return "0x0900: no generator in this design (0x0034 bit 0)";
		return d[0] <= 1 ? 0 : "0x0900: only 0 (off) or 1 (on); levels and form are not written by the test app";
	}
	if ((a <= 0x09FF && e >= 0x0900) || (a <= 0x1FFF && e >= 0x1000))
		return "generator: only 0x0900 = 0/1 in the test app (levels, form - SECURITY-RULES 23)";
#undef IN
#undef HITS
	return "not a writable register of the family map for the test app (S1 A3, A2.4)";
}

/* Capability table: format 1, kind 1…5, sum of bytes 0…14 = byte 15. → 0 valid. */
int c1_caps_ok(const u8 c[16])
{
	u8 x = 0;

	for (u32 i = 0; i < 15; i++)
		x ^= c[i];
	return c[0] == 1 && c[1] >= 1 && c[1] <= 5 && x == c[15] ? 0 : -1;
}

static int fpga_w16_1r(u16 a, u8 v) { return fpga_w16(a, &v, 1); }

static int last_cap_busy(void) { return csi_ring_running(); }

static void disarm(void)
{
	armed = 0;
	fpga_bus_admit(0);
}

/* Identification and admission. → 0 admitted; otherwise the protocol code and text. uc16w — the number sent by the PC (0 — any from the list). */
static int admit(u32 uc16w, const char **why)
{
	int idr;
	u8 m = 0, c[16], st[2];

	disarm();
	idr = fpga_id_read(last_id);
	if (idr != FID_FAMILY) {
		*why = idr == FID_STOCK ? "stock design: no family design on the bus - nothing is written (S1 A4)" :
		       fpga_why == FWHY_SUM ? "signature 0x006C checksum wrong 3 times: design not recognised (S1 A2.4)" :
		       fpga_why == FWHY_MAP ? "map version not supported (S1 A4, 0x0000)" :
		       fpga_why == FWHY_LETTERS ? "signature is not 'S9' (old exchange or unknown design)" :
		       fpga_why == FWHY_BUS ? "port E bus not usable (rule P-E5 stopped)" : "no ID pattern at 0x0001";
		return E_STATE;
	}
	if (!c1_family_listed(sig_build(fpga_sig))) {
		*why = "build in the signature is not in the family list of this app (c1_family.h)";
		return E_BAD_ARG;
	}
	if (uc16w && uc16w != sig_build(fpga_sig)) {
		*why = "build in the signature differs from the USERCODE sent";
		return E_BAD_ARG;
	}
	fpga_bus_admit(1);                                 /* for the time of reading 0x0000, the table and the state */
	if (fpga_r16(0x0000, &m, 1) || fpga_r16(0x0030, c, 16) || fpga_r16(0x0040, st, 2)) {
		disarm();
		*why = "read of 0x0000/0x0030/0x0040 failed";
		return E_STATE;
	}
	if (m != fpga_sig[2]) {
		disarm();
		*why = "0x0000 differs from signature byte 2 (S1 A4.1)";
		return E_STATE;
	}
	if (c1_caps_ok(c)) {
		disarm();
		*why = "capability table 0x0030..0x003F: format, kind or checksum wrong (S1 A4.2)";
		return E_STATE;
	}
	armed = 1;
	armed_uc = sig_build(fpga_sig);
	memcpy(armed_sig, fpga_sig, 8);
	memcpy(dcaps, c, 16);
	memcpy(dstate, st, 2);
	dmap = m;
	return OK;
}

/* Before every admitted command: the same build still on the bus (the ESP module could have loaded another). */
static int need_armed(struct cmd_result *r)
{
	int idr;

	if (csi_ring_running()) {
		r->text = "the CSI stream holds the bus";
		return E_BUSY;
	}
	if (!armed) {
		r->text = "no family design admitted: FPGA_ARM first (S1 A4)";
		return E_STATE;
	}
	idr = fpga_id_read(last_id);
	if (idr != FID_FAMILY || sig_build(fpga_sig) != armed_uc || memcmp(fpga_sig, armed_sig, 6)) {
		disarm();
		arm_fails++;
		r->text = "the design on the bus changed since FPGA_ARM: disarmed (FPGA_ARM again)";
		return E_STATE;
	}
	fpga_bus_admit(1);
	return OK;
}

/* P-8 B1 return (review, finding 1): the same design still on the bus — identification again after waiting for the relay window (the ESP module could
 * load another within these up to 200 ms). → 1 the same (the bus is admitted again); 0 changed — admission removed. */
int c1_design_same(void)
{
	if (!armed || fpga_id_read(last_id) != FID_FAMILY || sig_build(fpga_sig) != armed_uc || memcmp(fpga_sig, armed_sig, 6)) {
		disarm();
		arm_fails++;
		return 0;
	}
	fpga_bus_admit(1);
	return 1;
}

/* New module client or the client left: admission again (as fw/core). F1.4-E review: before removing admission — stop the delay
 * calibration (its safe exit may still write) and unconditionally turn the generator off and return the CH1 relay (fpga_gen_safe): after
 * disarm() neither the calibration nor the PC can turn them off until a new FPGA_ARM. */
void fpga_cmds_reset(void)
{
	rxcal_abort("stopped: the ESP client changed or left (FPGA_ARM is needed again)");
	lanecal_abort("stopped: the ESP client changed or left (FPGA_ARM is needed again)");   /* F2-T */
	/* P-9 B1b (2026-12-18): a running client series does not wait — it goes on, the generator and
	 * channels are not touched (the end of the series turns the generator off if there is no admission by then — c1_series_stop_wr). Without a series — as before. */
	if (!series_running())
		fpga_gen_safe(0);
	disarm();
}

/* ---- P-9 B1b: the series' own right to stop (independent of the client's admission) ----
 * Arming a series remembers the design (build number and signature at admission). Until the end of the series it may, after identifying the same design on the
 * bus, write EXACTLY 0x0A00 = 0 (output off), 0x0600 = 4 ("stop"), 0x0900 = 0 (generator off) and read
 * 0x0650, 0x0A2C, 0x0041 (series result) — bus admission is turned on only for these accesses. Another design — nothing. */
static u32 ser_hold, ser_uc, ser_gen;
static u8 ser_sig[8];
static int ff_rd(u16 a, u32 n, u32 *v);

void c1_series_hold(int on)
{
	ser_hold = on && armed;
	if (ser_hold) {
		ser_uc = armed_uc;
		ser_gen = dcaps[4] & 1u;                   /* 0x0034 bit 0 — generator present */
		memcpy(ser_sig, armed_sig, 8);
	}
}

int c1_series_same(void)
{
	if (armed)
		return c1_design_same() && armed_uc == ser_uc;
	return ser_hold && fpga_id_read(last_id) == FID_FAMILY && sig_build(fpga_sig) == ser_uc && !memcmp(fpga_sig, ser_sig, 6);
}

int c1_series_stop_wr(u16 a, u32 v)
{
	u8 b = (u8)v;
	int prev, e;

	if (!ser_hold || !((a == 0x0A00 && v == 0) || (a == 0x0600 && v == 4) || (a == 0x0900 && v == 0)))
		return -2;
	if (a == 0x0900 && !ser_gen)
		return -2;                                     /* the design has no generator */
	prev = fpga_bus_admitted();
	fpga_bus_admit(1);
	e = fpga_w16(a, &b, 1) ? -1 : 0;
	fpga_bus_admit(prev);
	if (!e && a == 0x0900)
		gen_on = 0;
	return e;
}

int c1_series_rd(u16 a, u32 n, u32 *v)
{
	int prev, e;

	if (!ser_hold || !(a == 0x0650 || a == 0x0A2C || a == 0x0041) || !n || n > 4)
		return -2;
	prev = fpga_bus_admitted();
	fpga_bus_admit(1);
	e = ff_rd(a, n, v);
	fpga_bus_admit(prev);
	return e;
}

int c1_gen_on(void) { return gen_on != 0; }
int c1_armed(void) { return armed != 0; }
int fpga_is_armed(void) { return armed != 0; }
u32 fpga_armed_usercode(void) { return armed ? armed_uc : 0; }
int c1_design(u8 caps[16], u8 st[2], u32 *build, u8 *map)
{
	if (!armed)
		return 0;
	if (caps)
		memcpy(caps, dcaps, 16);
	if (st)
		memcpy(st, dstate, 2);
	if (build)
		*build = armed_uc;
	if (map)
		*map = dmap;
	return 1;
}

/* P-8 B3 (Ch-034): what the bus answers now, for DESIGN_GET / DESIGN_LIST. Only reading what admit() reads at identification
 * (0x0001, 0x006C, 0x0000, 0x0030…0x003F, 0x0040/41); not a single write to the design, admission of an identified design stays as it was. If the bus is held by
 * a capture, upload or calibration (polling in the main loop) — what was remembered from the last read is returned (fresh = 0). */
static struct design_obs obs_last;

u32 c1_tb_ksps(void) { return tb_ksps; }

void c1_design_observe(struct design_obs *o)
{
	u8 id[FPGA_ID_LEN], m = 0, c[16], st[2], prev;
	int idr;

	if (csi_ring_running() || bs.running || rxcal_busy() || lanecal_busy()) {
		*o = obs_last;
		if (armed && o->result != DR_FAMILY) {             /* not read yet, but the design is admitted: what admit() read */
			memset(o, 0, sizeof *o);
			o->result = DR_FAMILY;
			o->kind = dcaps[1];
			o->map = dmap;
			o->build = armed_uc;
			memcpy(o->table, dcaps, 16);
			memcpy(o->st, dstate, 2);
		}
		o->fresh = 0;
		return;
	}
	memset(o, 0, sizeof *o);
	o->fresh = 1;
	prev = (u8)fpga_bus_admitted();
	idr = fpga_id_read(id);
	if (idr == FID_STOCK)
		o->result = DR_STOCK;
	else if (idr != FID_FAMILY)
		o->result = fpga_why == FWHY_BUS ? DR_BUS : fpga_why == FWHY_SUM ? DR_BAD_SUM : fpga_why == FWHY_LETTERS ? DR_NOT_S9 :
		            fpga_why == FWHY_MAP ? DR_BAD_MAP : DR_NO_ID;
	if (idr == FID_OTHER && fpga_why == FWHY_MAP) {
		o->map = fpga_sig[2];
		o->build = sig_build(fpga_sig);
	}
	if (idr == FID_FAMILY) {
		fpga_bus_admit(1);                                 /* reading 0x0000, 0x0030…, 0x0040 — as in admit(); admission is restored below */
		if (fpga_r16(0x0000, &m, 1) || fpga_r16(0x0030, c, 16) || fpga_r16(0x0040, st, 2)) {
			o->result = DR_BUS;
		} else if (m != fpga_sig[2]) {
			o->result = DR_BAD_MAP;
			o->map = m;
			o->build = sig_build(fpga_sig);
		} else {
			o->map = m;
			o->build = sig_build(fpga_sig);
			memcpy(o->table, c, 16);
			memcpy(o->st, st, 2);
			o->kind = c[1];
			o->result = c1_caps_ok(c) ? DR_BAD_TABLE : DR_FAMILY;
		}
		fpga_bus_admit(prev);                              /* family design: admission as it was */
	}                                                      /* non-family design: admission removed by fpga_id_read and stays removed (per review N-1: the second line of defence is fpga_bus_write_ok) */
	obs_last = *o;
}

/* Before a processor reset (wdog.c sys_reset, hooks) and at battery 1/10 (esp_link.c): no generator; the bus — idle
 * (P-E4: on a reset in output mode PE1 is released, the design drives the lines; the stock firmware will take them itself). */
static int reg_write_admitted(u32 a, const u8 *d, u32 k, struct cmd_result *r);

void fpga_gen_safe(int at_exit)
{
	u16 coarse[CHAN_N];
	u32 nc;

	/* review B1a N1: a running series holds the ring (csi_ring_running) — without stopping it the generator below would not be turned off.
	 * Processor reset (sys_reset, REBOOT) or battery 1/10 (esp_link.c batt_guard): the series stops by its own right (P-9 B1b: even without
	 * client admission; the end of the series then turns the generator off). An ESP client change does not lead here while a series is running (fpga_cmds_reset). */
	series_abort(at_exit ? SR_INTERNAL : SR_BATTERY);
	nc = armed ? chan_safe_list(coarse) : 0;    /* P-8 B1: V/div of CH1 and (design with CH2) CH2 — always both (review, finding 2), those already at 0 chan_write_pre does not write */

	if ((gen_on || nc) && armed && !csi_ring_running()) {   /* F1: turn the generator off; channels — to the coarsest (return 2) */
		u8 id[FPGA_ID_LEN];
		if (fpga_id_read(id) == FID_FAMILY && sig_build(fpga_sig) == armed_uc) {
			u8 zero = 0, ob[4];
			struct cmd_result rr = { ob, 0, 0, 0 };
			fpga_bus_admit(1);
			if (gen_on && !fpga_w16_1r(0x0900, 0))
				gen_on = 0;
			safe_path = 1;                     /* exit path — only the generator and relays, without recomputing the trigger (review P-10 Z1, Z-1) */
			for (u32 i = 0; i < nc; i++)       /* the same check and relay window as for the command (reg_write) */
				reg_write_admitted(coarse[i], &zero, 1, &rr);
			safe_path = 0;
		}
	}
	if (at_exit)
		fpga_bus_release();
}

/* ---- buffer → ESP (fw/core/fpga_cmds.c:160-205, unchanged) ---- */
int bstream_running(void) { return bs.running; }
static void bs_stop(void)
{
	if (bs.running) {
		bs.running = 0;
		bs.t1_us = time_us();
	}
}
void bstream_stop(void) { bs_stop(); }

void bstream_step(u32 budget_us)
{
	u32 t0 = time_us(), n, pre[2];

	if (!bs.running)
		return;
	while (time_us() - t0 < budget_us) {
		n = bs.len - bs.sent;
		if (!n) {
			bs_stop();
			break;
		}
		if (n > bs.dpf)
			n = bs.dpf;
		pre[0] = bs.word;
		pre[1] = bs.sent;
		if (spi_esp_frame4(bs.seq, pre, 2, (const u32 *)(bs.addr + bs.sent), n / 4)) {
			spi_esp_cs_pulse(bs.gap_us);
			if (++bs.errors > 16) {
				bs_stop();
				break;
			}
			continue;
		}
		spi_esp_cs_pulse(bs.gap_us);
		bs.word += 2 + n / 4;
		bs.sent += n;
		bs.seq++;
		bs.frames++;
	}
	if (!bs.running)
		return;
	bs.t1_us = time_us();
}

static u32 cap_out(u8 *o)
{
	put32(o, last_cap.addr);
	put32(o + 4, last_cap.len);
	put32(o + 8, last_cap.lines);
	put32(o + 12, last_cap.ticks);
	put32(o + 16, last_cap.err);
	put32(o + 20, last_cap.int_sta);
	put32(o + 24, last_cap.buf_sta);
	put32(o + 28, last_mode);
	return 32;
}

static u32 bs_out(u8 *o)
{
	put32(o, bs.running);
	put32(o + 4, bs.addr);
	put32(o + 8, bs.len);
	put32(o + 12, bs.sent);
	put32(o + 16, bs.frames);
	put32(o + 20, bs.errors);
	put32(o + 24, (bs.running ? time_us() : bs.t1_us) - bs.t0_us);
	put32(o + 28, bs.dpf);
	put32(o + 32, spi_esp_hz());
	return 36;
}

/* Register read: admission — fpga_bus.c (without admission — 0x0001 up to 8 bytes and 0x0002); with admission — after re-identification. */
static int reg_read(u32 a, u32 k, u8 *o, struct cmd_result *r)
{
	int e;

	if (!k)
		return E_BAD_ARG;
	if (armed && (e = need_armed(r)) != OK)
		return e;
	if (!fpga_bus_read_ok(a, k)) {
		r->text = fpga_bus_refusal_text();
		return armed ? E_BAD_ARG : E_STATE;
	}
	if (fpga_r16((u16)a, o, k)) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	r->out_len = k;
	return OK;
}

/* Write after admission (need_armed or identification in fpga_gen_safe): c1_writable check, bus, channel input (chan.c). */
static int reg_write_admitted(u32 a, const u8 *d, u32 k, struct cmd_result *r)
{
	const char *why;
	int e;

	if ((why = c1_writable(a, k, d, dcaps)) != 0) {
		r->text = why;
		return E_BAD_ARG;
	}
	if (!fpga_bus_write_ok(a, k)) {
		r->text = fpga_bus_refusal_text();
		return E_BAD_ARG;
	}
	if (a <= 0x0A31 && a + k - 1 >= 0x0A30) {        /* M-7 of review F1: the pause between frames — only without output */
		u8 a0;
		if (fpga_r16(0x0A00, &a0, 1) || (a0 & 1)) {
			r->text = "0x0A30/31: the frame pause is written only with the output off (0x0A00 bit 0 = 0)";
			return E_STATE;
		}
	}
	if (a <= 0x03FF && a + k - 1 >= 0x0300 && (e = chan_write_pre(a, k, d)) != 0) {
		if (e > 0)
			return OK;                                /* relays already in this position — not touched (safety rule 11: window — chan.c) */
		r->text = "the design on the bus changed while waiting for the relay";
		return E_STATE;                               /* P-8 B1 return: after waiting for the window the design is another — no write */
	}
	if (fpga_w16((u16)a, d, k)) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	if (a <= 0x03FF && a + k - 1 >= 0x0300) {
		chan_write_post(a, k, d);                     /* mirror, relay change time, 60 ms settling */
		if (!safe_path)
			trig_fast_resync();                       /* P-10 Z1: trigger level in µV — to the new V/div and position (Ch-037); not on the fpga_gen_safe path */
	}
	if (a == 0x0900)
		gen_on = d[0] & 1;                     /* fpga_gen_safe turns it off on exit and at battery 1/10 (safety rule 23 "turn off at the end") */
	if ((a <= 0x0102 && a + k - 1 >= 0x0101) || (a <= 0x0107 && a + k - 1 >= 0x0107) || (a <= 0x0416 && a + k - 1 >= 0x0414))
		lanecal_after_order();                 /* F2-T: place order (0x0101/0x0102), channels (0x0107), level and hysteresis — place thresholds again */
	return OK;
}

static int reg_write(u32 a, const u8 *d, u32 k, struct cmd_result *r)
{
	int e;

	if (!k || k > 256)
		return E_BAD_LEN;
	if ((e = need_armed(r)) != OK)
		return e;
	return reg_write_admitted(a, d, k, r);
}

/* For the channel module (chan.c): the same path as FPGA_REGW16 / FPGA_REGR16. */
int c1_reg_write(u32 a, const u8 *d, u32 k, struct cmd_result *r) { return reg_write(a, d, k, r); }
int c1_reg_read(u32 a, u32 k, u8 *o, struct cmd_result *r) { return reg_read(a, k, o, r); }

/* ---- F1-S return 1 (Ch-010, step (4) — generator sine on CH1): one waveform — a sine from the constant table c1_sine.h (gen_sine.py:
 * 23 periods over 2 048 points, ±3 000 codes from 0x2000 — the core window FM_GEN_DEV_MAX; amplitude and offset PWM are not written — values
 * after load: 3600 and 2600), DAC clock CLK1 = 100 MHz (ms5351_set_clk1, core code T-045) → ≈ 1.123 MHz. From the PC only
 * "on/off" is set (Ch-010: "frequency and level — from the constant table"). Order: output off → CLK1 → last address →
 * the whole waveform → 0x0901 bit 1 (waveform loaded, bit 0 = 0) → 0x0900 = 1 → 0x0901 = 3. The design itself does not output the waveform before it is loaded
 * (B-1 of review F1). Any refusal — the output is turned off. Turning off: 0x0900 = 0 (and fpga_gen_safe on exit and at battery 1/10).
 * F2-O: on = 2 — the K3 waveform c1_sine3 (two tones of 23 and 449 periods, the same sum of amplitudes ±3 000 codes, the same M-8 window; Ch-013 K3);
 * the answer is extended with u32 K1 (the ambiguity-resolving tone; 0 for waveform 1) — 17 bytes. */
static int gen_off(void)
{
	int e = fpga_w16_1r(0x0900, 0);
	if (!e)
		gen_on = 0;
	return e;
}

static int c1_gen_sine(int on, u8 *o, struct cmd_result *r)
{
	static u8 buf[256];
	u8 v[2];
	u32 i, k;
	int e;

	if ((e = need_armed(r)) != OK)
		return e;
	if (!(dcaps[4] & 1) || dcaps[10] != 11) {
		r->text = "no generator with a 2048-point form in this design (0x0034 bit 0, 0x003A = 11)";
		return E_BAD_ARG;
	}
	if (!on) {
		if (gen_off()) {
			r->text = "port E bus not usable";
			return E_STATE;
		}
		o[0] = 0;
		r->out_len = 1;
		return OK;
	}
	/* M-10 of review F1-app (safety rule 10: CLK1 — "only without stream/recording/auto-zero"), as c1_tb_set: no buffer upload,
	 * no capture, no stream, no recording, design output off — otherwise refusal, CLK1 is not touched */
	if (bs.running || last_cap_busy() || stream_running() || p2_recording()) {
		r->text = "a stream, capture or record is running: CLK1 changes only without them (SECURITY-RULES 10)";
		return E_BUSY;
	}
	if (fpga_r16(0x0A00, v, 1) || (v[0] & 1)) {
		r->text = "data output is on (0x0A00 bit 0): CLK1 changes only without output (SECURITY-RULES 10)";
		return E_STATE;
	}
	if (gen_off()) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	if (ms5351_set_clk1(C1_SINE_CLK1_HZ)) {
		r->text = "CLK1 (DAC clock) not set with every ACK: the form is not loaded";
		return E_STATE;
	}
	v[0] = (u8)(C1_SINE_N - 1);
	v[1] = (u8)((C1_SINE_N - 1) >> 8);
	if (fpga_w16(0x0902, v, 2))
		goto bus;
	for (i = 0; i < C1_SINE_N; i += 128) {
		for (k = 0; k < 128; k++) {
			u16 w = on == 2 ? c1_sine3[i + k] : c1_sine[i + k];
			buf[2 * k] = (u8)w;
			buf[2 * k + 1] = (u8)(w >> 8);
		}
		if (fpga_w16((u16)(0x1000 + 2 * i), buf, 256))
			goto bus;
		wdog_feed();
	}
	if (fpga_r16(0x0901, v, 1))
		goto bus;
	if ((v[0] & 3) != 2) {
		r->text = "0x0901 after the form: not 'loaded, output off' - the output is not switched on";
		gen_off();
		return E_STATE;
	}
	gen_on = 1;                                  /* before the write: on a failure fpga_gen_safe turns it off */
	if (fpga_w16_1r(0x0900, 1) || fpga_r16(0x0901, v, 1))
		goto bus;
	if ((v[0] & 3) != 3) {
		r->text = "0x0901 after 0x0900 = 1: output not on";
		gen_off();
		return E_STATE;
	}
	o[0] = v[0];
	put32(o + 1, ms5351_clk1());
	put32(o + 5, on == 2 ? C1_SINE3_K2 : C1_SINE_K);
	put32(o + 9, C1_SINE_DEV);
	put32(o + 13, on == 2 ? C1_SINE3_K1 : 0u);
	r->out_len = 17;
	return OK;
bus:
	gen_off();
	r->text = "port E bus not usable: the generator is switched off";
	return E_STATE;
}

/* ---- F1 step (2): ADC clock ("only the app sets the ADC clock … not above 0x0033; changes it only without data output",
 * safety rule 10; "from writing the ADC clock to the bit 'clock start done' the app waits for the bit, with a 100 ms limit").
 * Bit 1 of 0x0040 is already set before the change (old clock), therefore "start done" = bits 0 and 1 set AND the start count 0x0041 changed
 * ("0x0041 — number of clock starts since load"). Previous clock — the one set by the app, otherwise 95 MHz (MS5351_CLK0_SAFE:
 * the stock firmware sets 95 MHz, the loader does not touch the clock chip 🟡).
 * F1.1-B (№ 220): on the device one clock change gave three starts (0x0041 1 → 4 → 7), and identification right after
 * the first start hit the capture transient and was interrupted ("the result of an interrupted one is not relied on";
 * `last_id` = 07 a5 a5 5a …). Therefore:
 *   1) after writing the clock — wait for stability: bits 0 and 1 set, 0x0041 changed at least once and neither the bits nor 0x0041
 *      changed for TB_STABLE_US (10 ms — "from the start bit to valid data 10 ms, the app waits"); all — within
 *      100 ms of writing the clock;
 *   2) identification — up to TB_ID_TRIES times, each anew from the two address bytes (fpga_id_read; the number — as the three signature
 *      attempts), TB_ID_GAP_US between attempts; "design gone" (rollback, admission removed) — only if none succeeded;
 *   3) start not done / 0x0041 did not change / not steady within 100 ms — rollback (choice F1-B 🟡: the device stays at the clock
 *      the design worked with), after a rollback with admission — the same stability wait (the next command identifies the design
 *      again, need_armed);
 *   4) a refusal carries data (№ 178): the error frame — 2 bytes of detail (= the C1_TB_* result) and a text of up to 64 chars, in the text —
 *      fields "w= n= st= id="; all fields in full — TB_GET (bytes 16…). */
#define TB_LIMIT_US  100000u     /* limit of waiting for the start from writing the clock */
#define TB_STABLE_US 10000u      /* from the start bit to valid data */
#define TB_ID_TRIES  3u          /* as the three signature attempts */
#define TB_ID_GAP_US 10000u

static struct tb_info {
	u32 waited, first, launches, drops, rd_err, tries, back, settled;
	u8 st0[2], st[2];
} tbi = { 0xffffu, 0xffffu, 0, 0, 0, 0, 0, 0, { 0, 0 }, { 0, 0 } };
static char tb_text[72];

static int clk_back(u32 prev_hz)
{
	return ms5351_set_clk0(prev_hz ? prev_hz : MS5351_CLK0_SAFE);
}

/* Wait for stability after writing the clock (t0 — write time). → 1 steady; st — last read 0x0040/0x0041. */
static int tb_settle(u32 t0, const u8 st0[2], u8 st[2], struct tb_info *q)
{
	u32 now, tl = 0, seen = st0[1] & 0x0Fu, up = (st0[0] & 3) == 3, cnt, cur;

	q->launches = q->drops = q->rd_err = 0;
	q->waited = q->first = 0xffffu;
	st[0] = st0[0];
	st[1] = st0[1];
	for (;;) {
		wdog_feed();
		now = time_us();
		if (now - t0 >= TB_LIMIT_US)
			return 0;
		if (fpga_r16(0x0040, st, 2)) {
			q->rd_err++;
			tl = now;                            /* the exchange failed — stability count anew */
		} else {
			cnt = st[1] & 0x0Fu;
			cur = (st[0] & 3) == 3;
			if (cnt != seen) {
				q->launches += (cnt - seen) & 0x0Fu;
				seen = cnt;
				tl = now;
			}
			if (cur != up) {
				if (!cur)
					q->drops++;
				up = cur;
				tl = now;
			}
			if (up && q->launches) {
				if (q->first == 0xffffu)
					q->first = (now - t0 + 999u) / 1000u;
				if (now - tl >= TB_STABLE_US) {
					q->waited = (now - t0 + 999u) / 1000u;
					return 1;
				}
			}
		}
		delay_us(500);
	}
}

static void tb_wait_us(u32 us)
{
	u32 t = time_us();
	while (time_us() - t < us) {
		wdog_feed();
		delay_us(500);
	}
}

static char hexd(u32 v) { return (char)(v < 10 ? '0' + v : 'a' + v - 10); }
static void hexs(char *d, const u8 *s, u32 n)     /* without a digit table: a string in .text is "kind not recognised" at the gate (item 5) */
{
	for (u32 i = 0; i < n; i++) {
		d[2 * i] = hexd(s[i] >> 4);
		d[2 * i + 1] = hexd(s[i] & 15u);
	}
	d[2 * n] = 0;
}

int c1_tb_set(u32 ksps, u8 *o, struct cmd_result *r)
{
	u32 hz, prev, t0;
	u8 a0 = 0, st0[2], st[2] = { 0, 0 }, sb[2];
	char idh[2 * FPGA_ID_LEN + 1];
	const char *why = 0;
	int e, rc, idr = FID_NONE, stable, rx_fail = 0;

	if ((e = an_rate_value(ksps, &why)) != OK) {
		r->text = why;
		return e;
	}
	hz = ksps * 100u;
	if ((e = need_armed(r)) != OK)
		return e;
	if (hz > (u32)dcaps[3] * 1000000u) {
		r->text = "above 0x0033 of this design (largest ADC clock with >= 5 % timing margin, S1 A4.2)";
		return E_RANGE;
	}
	if (bs.running || last_cap_busy()) {
		r->text = "a stream or capture is running";
		return E_BUSY;
	}
	if (fpga_r16(0x0A00, &a0, 1) || (a0 & 1) || fpga_r16(0x0040, st0, 2)) {
		r->text = "data output is on (0x0A00 bit 0) or 0x0040 not read: the ADC clock changes only without output (SECURITY-RULES 10)";
		return E_STATE;
	}
	prev = ms5351_clk0();
	rc = ms5351_set_clk0(hz);
	t0 = time_us();
	if (rc == -1) {
		r->text = "MS5351M plan refused this clock (80..100 MHz)";
		return E_RANGE;
	}
	tbi.back = tbi.settled = 0;
	tbi.st0[0] = st0[0];
	tbi.st0[1] = st0[1];
	stable = tb_settle(t0, st0, st, &tbi);
	tbi.st[0] = st[0];
	tbi.st[1] = st[1];
	for (tbi.tries = 0; tbi.tries < TB_ID_TRIES;) {          /* each identification anew from the two address bytes */
		if (tbi.tries)
			tb_wait_us(TB_ID_GAP_US);
		tbi.tries++;
		idr = fpga_id_read(last_id);
		if (idr == FID_FAMILY && sig_build(fpga_sig) == armed_uc)
			break;
	}
	if (idr != FID_FAMILY || sig_build(fpga_sig) != armed_uc) {
		clk_back(prev);
		tbi.back = 1;
		disarm();
		tb_verdict = C1_TB_LOST;
		hexs(idh, last_id, FPGA_ID_LEN);
		ksnprintf(tb_text, sizeof tb_text, "lost, back, disarmed: w=%u n=%u st=%02x%02x id=%s",
		          tbi.waited == 0xffffu ? 100u : tbi.waited, tbi.launches, st[0], st[1], idh);
		r->text = tb_text;
	} else {
		fpga_bus_admit(1);
		if (rc == -2)
			tb_verdict = C1_TB_UNKNOWN;
		else if (rc == -3)
			tb_verdict = C1_TB_SAFE95;
		else if (stable)
			tb_verdict = C1_TB_OK;
		else if (tbi.launches)
			tb_verdict = C1_TB_UNSTEADY;              /* there was a start, but the bits or 0x0041 changed until the end of 100 ms */
		else if ((st[0] & 3) == 3)
			tb_verdict = C1_TB_NOCOUNT;
		else
			tb_verdict = C1_TB_NOSTART;
		if (tb_verdict == C1_TB_NOSTART || tb_verdict == C1_TB_NOCOUNT || tb_verdict == C1_TB_UNSTEADY) {
			struct tb_info qb;
			int sr = fpga_r16(0x0040, sb, 2);
			clk_back(prev);
			tbi.back = 1;
			if (!sr)                                   /* after a rollback — the same wait (1 — not steady, 2 — steady) */
				tbi.settled = 1u + (u32)tb_settle(time_us(), sb, sb, &qb);
			ksnprintf(tb_text, sizeof tb_text, "%s in 100 ms, back: f=%u n=%u d=%u st=%02x%02x>%02x%02x",
			          tb_verdict == C1_TB_NOSTART ? "no launch" : tb_verdict == C1_TB_NOCOUNT ? "0x0041 same" : "not steady",
			          tbi.first == 0xffffu ? 100u : tbi.first, tbi.launches, tbi.drops, st0[0], st0[1], st[0], st[1]);
			r->text = tb_text;
		}
		if (tb_verdict == C1_TB_SAFE95)
			r->text = "MS5351M did not ACK the new clock: 95 MHz set instead (ms5351.c W-3)";
		fpga_r16(0x0040, dstate, 2);
		if ((tb_verdict == C1_TB_OK || tb_verdict == C1_TB_SAFE95) &&
		    rxcal_after_tb((ms5351_clk0() + 50u) / 100u)) {   /* F1.4-E: after every clock change — section 8 from the file */
			rx_fail = 1;                               /* review F1.4-E: receive values were not set — TB_SET answers with an error */
			r->text = "ADC clock set, but receive delays (0x0100/0x0103/0x0130) not set or not read back: E_STATE";
		}
		if ((tb_verdict == C1_TB_OK || tb_verdict == C1_TB_SAFE95) && !rx_fail &&
		    lanecal_after_tb((ms5351_clk0() + 50u) / 100u)) {   /* F2-T: after receive — section 2 (lane zeros and gains) into the design */
			rx_fail = 1;
			r->text = "ADC clock set, but per-place trigger thresholds (0x0460..0x047F, section 2) not set or not read back: E_STATE";
		}
	}
	r->detail = (u16)tb_verdict;
	tb_ksps = ksps;
	put32(o, ksps);
	put32(o + 4, ms5351_clk0());
	o[8] = (u8)tb_verdict;
	o[9] = st0[0];
	o[10] = st0[1];
	o[11] = st[0];
	o[12] = st[1];
	o[13] = (u8)tbi.back;
	o[14] = (u8)tbi.waited;
	o[15] = (u8)(tbi.waited >> 8);
	put32(o + 16, ms5351_nacks());
	put32(o + 20, prev);
	o[24] = (u8)tbi.first;
	o[25] = (u8)(tbi.first >> 8);
	o[26] = (u8)tbi.launches;
	o[27] = (u8)tbi.drops;
	o[28] = (u8)tbi.tries;
	o[29] = (u8)tbi.rd_err;
	memcpy(o + 30, last_id, FPGA_ID_LEN);
	r->out_len = 38;
	return (tb_verdict == C1_TB_OK || tb_verdict == C1_TB_SAFE95) && !rx_fail ? OK : E_STATE;   /* SAFE95: answer with result 4 and a text */
}

/* TB_GET: u32 ksps (last TB_SET), u32 clk0 Hz, u8 result, u8 0x0040, u8 0x0041, u8 clk0_failed, u32 nacks;
 * F1.1-B (№ 178): result of the wait of the last TB_SET — u16 ms to stability (0xFFFF — none), u16 ms to the first start,
 * u8 0x0040 and 0x0041 before and u8 after the wait, u8 starts, u8 bit losses, u8 identification attempts, u8 read errors, u8 rollback,
 * u8 wait after rollback (0 — none, 1 — not steady, 2 — steady), 8 bytes of the last identification (last_id). → 38 bytes. */
int c1_tb_get(u8 *o, struct cmd_result *r)
{
	u8 st[2] = { 0, 0 };

	if (armed && need_armed(r) == OK)
		fpga_r16(0x0040, st, 2);
	put32(o, tb_ksps);
	put32(o + 4, ms5351_clk0());
	o[8] = (u8)tb_verdict;
	o[9] = st[0];
	o[10] = st[1];
	o[11] = (u8)ms5351_clk0_failed();
	put32(o + 12, ms5351_nacks());
	o[16] = (u8)tbi.waited;
	o[17] = (u8)(tbi.waited >> 8);
	o[18] = (u8)tbi.first;
	o[19] = (u8)(tbi.first >> 8);
	o[20] = tbi.st0[0];
	o[21] = tbi.st0[1];
	o[22] = tbi.st[0];
	o[23] = tbi.st[1];
	o[24] = (u8)tbi.launches;
	o[25] = (u8)tbi.drops;
	o[26] = (u8)tbi.tries;
	o[27] = (u8)tbi.rd_err;
	o[28] = (u8)tbi.back;
	o[29] = (u8)tbi.settled;
	memcpy(o + 30, last_id, FPGA_ID_LEN);
	r->out_len = 38;
	return OK;
}

/* ---- F1 step (3): fast write of check registers 0x0020…0x0025. Only with the ADC clock running: 0x0040 bits 0 and 1
 * read slowly right before the series (short strobe — "ADC clock present"). → u8 0x0040, u8 0x0041, u16 0, u32 bytes. */
int c1_fast_write(u32 a, const u8 *d, u32 k, u8 *o, struct cmd_result *r)
{
	u8 st[2];
	const char *why;
	int e;

	if (!k || k > 256)
		return E_BAD_LEN;
	if ((e = need_armed(r)) != OK)
		return e;
	if (!(a >= 0x0020 && (fpga_is_port(a) ? a : a + k - 1) <= 0x0025)) {
		r->text = "fast write: test registers 0x0020..0x0025 only (step 3 of F1)";
		return E_BAD_ARG;
	}
	if ((why = c1_writable(a, k, d, dcaps)) != 0 || !fpga_bus_write_ok(a, k)) {
		r->text = why ? why : fpga_bus_refusal_text();
		return E_BAD_ARG;
	}
	if (fpga_r16(0x0040, st, 2) || (st[0] & 3) != 3) {
		r->text = "fast strobe needs the ADC clock: 0x0040 bits 0 and 1 (clocks locked, launch done) not set (S1 A10)";
		return E_STATE;
	}
	if (fpga_w16_fast((u16)a, d, k)) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	fast_n += k;
	o[0] = st[0];
	o[1] = st[1];
	o[2] = o[3] = 0;
	put32(o + 4, k);
	r->out_len = 8;
	return OK;
}

/* ---- F1 step (5): "0x01 does not power off" — only on a touch of the screen (main.c), not from the PC (safety rule 12; "a power-off command
 * from the PC is not written"). A family design from the list, identified now; 0x01 → 0x0003; after 1 s — identification again.
 * → 1 the device works and the design is in place (0x01 did not power off), 2 the design does not answer, < 0 refusal (text in *why). */
int c1_power_probe01(const char **why)
{
	u8 id[FPGA_ID_LEN];
	u32 t0;

	*why = 0;
	if (csi_ring_running() || bs.running) {
		*why = "busy: stream";
		return -1;
	}
	fpga_bus_gpio();
	if (fpga_id_read(id) != FID_FAMILY || !c1_family_listed(sig_build(fpga_sig))) {
		*why = "0x01 test: only with a family design identified now (to the stock design 0x01 is power off)";
		return -2;
	}
	if (fpga_bus_power_probe01()) {
		*why = "0x01 test: bus or identification failed, nothing written";
		return -3;
	}
	probe01_n++;
	for (t0 = time_ms(); time_ms() - t0 < 1000u;)
		wdog_feed();
	probe01_res = fpga_id_read(id) == FID_FAMILY ? 1 : 2;
	if (armed && probe01_res == 1 && sig_build(fpga_sig) == armed_uc)
		fpga_bus_admit(1);
	return (int)probe01_res;
}

/* "Loader" button and REBOOT (Ch-009; № 133): restarting the processor is safe only when the chip holds the stock design —
 * identified now (read 0x0001). Otherwise the stock firmware hangs in SMEC_Init, the way out — only with the button. → 1 stock. */
int c1_stock_now(void)
{
	u8 id[FPGA_ID_LEN];

	if (csi_ring_running())
		return 0;
	fpga_bus_gpio();
	return fpga_id_read(id) == FID_STOCK;
}

/* ---- F2: one FAST frame per command. Event settings (0x0400…), "pre", "post", segment length,
 * "auto" wait (0x0604…0x060F) are set by the PC beforehand (FPGA_REGW16, c1_writable); the command itself sets only what makes
 * a single frame: no re-arm (0x0601 = 0, mode 3), upload on request (0x0A2B = 0), segment 0, the whole frame (0x0A22…25 = 0).
 * Input (16 bytes): u8 kind (bit 0 — "auto", 0x0600 bit 1; bit 1 — manual start 0x0438 after arming, mode 5), u8 0[3],
 *   u32 frame wait, ms (1…8000), u32 offset in the capture buffer (multiple of 64), u32 manual start delay, µs (≤ 1 000 000).
 * Order: output off (0x0A00 = 0) → "stop" (0x0600 = 4: the block registers are written while the design is not armed) →
 *   check of the restrictions at 8 bits (pre + post + 1 + 32 ≤ segment length ≤ depth, length ≥ 4, N ≤ 1 and ≤ the largest, pre + wait
 *   ≥ 1 with "auto") → 0x0601, 0x0A2B, 0x0A21…25, 0x0620, lines 0x0A02/03 = ⌈(L + 1) / 384⌉ → arm → [manual start] →
 *   wait 0x0610 bit 1 → table row 0x0640…0x064F → 0x0A00 = 5 (output, source "frame"), request 0x0A20 = 1 →
 *   csi_capture (PE1 = 1 — upload) → 0x0A00 = 0 → upload counters 0x0A26…0x0A2D.
 * No frame within the wait — "stop" and result 1 (not a refusal: the PC sees the state). Output (144 bytes):
 *   0 capture result (32, as CAPTURE); 32 result: 0 frame, 1 no frame within the wait, 2 capture error; 36 mismatches (bits below,
 *   0 — all matched); 40 header from the frame (16); 56 row 0x0640 before upload (16); 72 pre; 76 post; 80 L; 84 lines;
 *   88 0x0610 before upload; 92 0x0610 after; 96 0x0A26; 100 words output 0x0A27/28; 104 padding words 0x0A29/2A;
 *   108 frames uploaded 0x0A2C/2D; 112 µs from arming to "ready"; 116 frame data address; 120 frame number; 124 flags;
 *   128, 132 timestamp (40 bits); 136 event place in samples (word × 16 + sample number); 140 fraction (1/256).
 * F2-I (Ch-016, V-2): kind bit 2 — "request before ready": input bytes 2–3 — request limit 0x0A2E/2F (1…6 000 units of 65 536
 *   SCLK clocks; the frame wait not less than the limit at 800 MS/s: 1.311 ms × limit + 10 ms), bit 1 is not allowed with it (manual start
 *   is written with PE1 = 0, while the request already waits with PE1 = 1). Order: the same settings, 0x0A2E/2F = limit → arm → right away 0x0A00 = 5,
 *   request, csi_capture (the frame is captured by an event or "auto" 0x060C while the request waits) → 0x0A00 = 0 → row 0x0640 after upload.
 *   Result 3 — no frame, request dropped by the limit (0x0A26 bit 2): there was no frame on the bus; then "stop". Without bit 2 the limit is
 *   1 000 (after the design load), the request is written when the segment is ready, as before.
 * Mismatch bits: 0 marker 46 23; 1 byte 2 ≠ 0x13 (version 1, FAST frame); 2 byte 15 checksum; 3 header ≠ row 0x0640;
 *   4 event word ≠ "pre"; 5 shift s ≠ 0 (8 bits); 6 padding not zero; 7 words output ≠ L; 8 0x0A26 bit 1 (there was
 *   an upload) not set; 9 0x0610 bit 1 cleared after upload (series ready before arming). */
#define FF_OUT 144u
static int ff_rd(u16 a, u32 n, u32 *v)
{
	u8 b[4] = { 0, 0, 0, 0 };

	if (fpga_r16(a, b, n))
		return -1;
	*v = get32(b);
	return 0;
}
static int ff_w(u16 a, u32 v, u32 n)
{
	u8 b[4];

	put32(b, v);
	return fpga_w16(a, b, n);
}
static int fast_frame(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out, row[16], *h;
	u32 mode, tmo, off, fdel, room = CAP_BUF_HI - CAP_BUF_LO, bits, nseg, seg, pre, post, aw = 0, dep, nmax, L, lines, st = 0;
	u32 t0, waited, res = 0, chk = 0, v, e, lim = 1000, early;

	if (n != 16)
		return E_BAD_LEN;
	mode = p[0];
	tmo = get32(p + 4);
	off = get32(p + 8);
	fdel = get32(p + 12);
	early = (mode >> 2) & 1;
	if (early)
		lim = p[2] | (u32)p[3] << 8;
	if ((mode & ~7u) || p[1] || (!early && (p[2] || p[3])) || !tmo || tmo > 8000 || (off & 63) || off >= room ||
	    fdel > 1000000u || (fdel && !(mode & 2)) || (early && ((mode & 2) || !lim || lim > 6000 || tmo < lim * 1311u / 1000u + 10u))) {
		r->text = "mode bit 0 auto, bit 1 manual start, bit 2 request before the frame (bytes 2-3: limit 1..6000, "
		          "not with bit 1, wait >= 1.311 ms x limit + 10 ms); wait 1..8000 ms; offset 64-aligned in the capture buffer; "
		          "start delay <= 1000000 us, only with bit 1";
		return E_BAD_ARG;
	}
	if (!armed || dcaps[1] != 2) {
		r->text = armed ? "FAST_FRAME needs a FAST design (0x0031 = 2)" : "no family design admitted: FPGA_ARM first (S1 A4)";
		return armed ? E_BAD_ARG : E_STATE;
	}
	if (bs.running && bs.addr < CAP_BUF_HI && bs.addr + bs.len > CAP_BUF_LO + off) {
		r->text = "buffer stream running over this buffer";
		return E_BUSY;
	}
	if (stream_mem_busy(CAP_BUF_LO + off, room - off)) {
		r->text = "a stream (or its USB data still in flight) reads this part of the capture buffer";
		return E_BUSY;
	}
	e = (u32)owner_check_cmd(OW_CAPTURE, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO + off, CAP_BUF_HI, r);
	if (e)
		return (int)e;
	if ((e = (u32)need_armed(r)) != OK)
		return (int)e;
	wdog_feed();
	if (ff_w(0x0A00, 0, 1) || ff_w(0x0600, 4, 1) || ff_rd(0x0652, 1, &bits) || ff_rd(0x0602, 2, &nseg) ||
	    ff_rd(0x0604, 2, &seg) || ff_rd(0x0606, 2, &pre) || ff_rd(0x0608, 2, &post) || ff_rd(0x060C, 4, &aw) ||
	    ff_rd(0x0618, 2, &dep) || ff_rd(0x061A, 1, &nmax)) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	L = pre + post + 1;
	lines = (L + 1 + 383) / 384;
	if (bits != 8) {
		r->text = "frame bits 6/4: packing not settled (S1-O9); the test app takes 8-bit frames only";
		return E_UNSUPPORTED;
	}
	if (L + 32 > seg || seg < 4 || seg > dep || nseg > 1 || nseg > nmax || ((mode & 1) && pre + aw < 1)) {
		r->text = "S1 B3: pre + post + 1 + 32 <= segment length <= depth, length >= 4, N <= 1 for one frame, "
		          "pre + auto wait >= 1";
		return E_BAD_ARG;
	}
	if (lines > (room - off) / CSI_LINE) {
		r->text = "frame does not fit the capture buffer from this offset";
		return E_BAD_ARG;
	}
	if (ff_w(0x0601, 0, 1) || ff_w(0x0A2B, 0, 1) || ff_w(0x0A21, 0, 1) || ff_w(0x0A22, 0, 4) || ff_w(0x0620, 0, 1) ||
	    ff_w(0x0A02, lines, 2) || ff_w(0x0A2E, lim, 2) || ff_w(0x0600, 1 | (mode & 1) << 1, 1)) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	t0 = time_us();
	if (mode & 2) {
		for (v = fdel; v; v -= v > 1000 ? 1000 : v) {
			wdog_feed();
			delay_us(v > 1000 ? 1000 : v);
		}
		if (ff_w(0x0438, 1, 1)) {
			r->text = "port E bus not usable";
			return E_STATE;
		}
	}
	for (; !early;) {
		if (ff_rd(0x0610, 1, &st)) {
			ff_w(0x0600, 4, 1);
			r->text = "port E bus not usable";
			return E_STATE;
		}
		waited = time_us() - t0;
		if ((st & 2) || waited >= tmo * 1000u)
			break;
		wdog_feed();
		delay_us(50);
	}
	memset(o, 0, FF_OUT);
	memset(row, 0, sizeof row);
	if (early) {                                /* F2-I, V-2: the request waits for a frame not yet captured */
		u32 a26 = 0;

		if (ff_w(0x0A00, 5, 1) || ff_w(0x0A20, 1, 1)) {
			fpga_w16_1(0x0A00, 0);
			ff_w(0x0600, 4, 1);
			r->text = "port E bus not usable";
			return E_STATE;
		}
		wdog_feed();
		csi_capture((void *)(CAP_BUF_LO + off), lines, tmo, &last_cap);
		fpga_w16_1(0x0A00, 0);                  /* output off (safety rule 26) */
		waited = time_us() - t0;
		ff_rd(0x0610, 1, &st);
		if (!last_cap.err) {
			fpga_r16(0x0640, row, 16);          /* segment written and uploaded: the row — the one that went out */
			res = 0;
		} else {
			ff_rd(0x0A26, 1, &a26);
			res = (a26 & 4) ? 3 : 2;            /* 3 — request dropped by the limit, there was no frame on the bus */
			ff_w(0x0600, 4, 1);
		}
	} else if (!(st & 2)) {
		ff_w(0x0600, 4, 1);                     /* no frame: stop, output was not turned on */
		res = 1;
		memset(&last_cap, 0, sizeof last_cap);
	} else {
		if (fpga_r16(0x0640, row, 16) || ff_w(0x0A00, 5, 1) || ff_w(0x0A20, 1, 1)) {
			fpga_w16_1(0x0A00, 0);
			r->text = "port E bus not usable";
			return E_STATE;
		}
		wdog_feed();
		csi_capture((void *)(CAP_BUF_LO + off), lines, tmo, &last_cap);
		fpga_w16_1(0x0A00, 0);                  /* output off (safety rule 26) */
		res = last_cap.err ? 2 : 0;
	}
	last_mode = 0x05;
	caps_n++;
	r->out_len = cap_out(o);
	put32(o + 32, res);
	memcpy(o + 56, row, 16);
	put32(o + 72, pre);
	put32(o + 76, post);
	put32(o + 80, L);
	put32(o + 84, lines);
	put32(o + 88, st);
	put32(o + 112, waited);
	put32(o + 116, CAP_BUF_LO + off + 16);
	if (res == 0 || res == 2) {
		u32 a26 = 0, given = 0, pads = 0, upl = 0, st2 = 0, x = 0, ev;

		ff_rd(0x0610, 1, &st2);
		ff_rd(0x0A26, 1, &a26);
		ff_rd(0x0A27, 2, &given);
		ff_rd(0x0A29, 2, &pads);
		ff_rd(0x0A2C, 2, &upl);
		h = (u8 *)(CAP_BUF_LO + off);
		memcpy(o + 40, h, 16);
		for (u32 i = 0; i < 15; i++)
			x ^= h[i];
		ev = h[12] | (u32)h[13] << 8;
		chk |= (h[0] != 0x46 || h[1] != 0x23) ? 1u : 0;
		chk |= h[2] != 0x13 ? 2u : 0;
		chk |= x != h[15] ? 4u : 0;
		chk |= memcmp(h, row, 16) ? 8u : 0;
		chk |= ev != pre ? 0x10u : 0;
		chk |= (h[11] >> 4) ? 0x20u : 0;
		for (u32 i = 16 * (1 + L); i < lines * CSI_LINE; i++)
			if (h[i]) {
				chk |= 0x40u;
				break;
			}
		chk |= given != L ? 0x80u : 0;
		chk |= !(a26 & 2) ? 0x100u : 0;
		chk |= !(st2 & 2) ? 0x200u : 0;
		if (res)
			chk = 0;                            /* capture failed — nothing to compare */
		put32(o + 92, st2);
		put32(o + 96, a26);
		put32(o + 100, given);
		put32(o + 104, pads);
		put32(o + 108, upl);
		put32(o + 120, h[4] | (u32)h[5] << 8);
		put32(o + 124, h[3]);
		put32(o + 128, get32(h + 6));
		put32(o + 132, h[10]);
		put32(o + 136, ev * 16u + (h[11] & 15u));
		put32(o + 140, h[14]);
	}
	put32(o + 36, chk);
	r->out_len = FF_OUT;
	wdog_feed();
	return OK;
}

/* ---- P-9 B1a: series (series.c) — the same admission and the same write rule as FAST_FRAME and FPGA_REGW16 ---- */
int c1_series_admit(u8 caps[16], struct cmd_result *r)
{
	if (!armed) {
		r->text = "no family design admitted: FPGA_ARM first (S1 A4)";
		return E_STATE;
	}
	if (dcaps[1] != 2) {
		r->detail = 0x0202;                     /* Ch-034: 0x0200 + kind of the required design (2 — FAST) */
		r->text = "series needs the FAST design (0x0031 = 2): FAST is loaded by power off and the loader menu";
		return E_UNSUPPORTED;
	}
	{
		int e = need_armed(r);
		if (e != OK)
			return e;
	}
	memcpy(caps, dcaps, 16);
	return OK;
}

int c1_wr(u16 a, u32 v, u32 n)
{
	u8 b[4];

	put32(b, v);
	if (!armed || !n || n > 4 || c1_writable(a, n, b, dcaps))
		return -2;
	return fpga_w16(a, b, n) ? -1 : 0;
}

int c1_rd(u16 a, u32 n, u32 *v)
{
	if (!n || n > 4)
		return -2;
	return ff_rd(a, n, v);
}

int fpga_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 e;

	if (series_running()) {                     /* P-9 B1a: the bus belongs to the CSI for the whole series */
		if (cmd == C_FPGA_REGW16 && n == 3 && (p[0] | (u32)p[1] << 8) == 0x0438)
			return series_manual_start(p[2], r);   /* mode 5: start on a PC command */
		if (cmd == C_FPGA_ARM) {
			r->text = "series running: SERIES_STOP first";
			return E_BUSY;
		}
	}
	if (csi_ring_running() && cmd != C_FPGA_STATUS && cmd != C_FPGA_ARM) {
		r->text = "the CSI stream holds the bus";
		return E_BUSY;
	}
	switch (cmd) {
	case C_FPGA_ARM: {          /* u32 usercode (0 = remove) → u32 armed, u32 FID_*, id[8], sig[8], caps[16], state[2], map, why */
		const char *why = 0;
		int st = OK;
		u32 uc;

		if (n != 4)
			return E_BAD_LEN;
		uc = get32(p);
		if (uc)
			st = admit(uc16(uc), &why);
		else {
			disarm();
			fpga_id_read(last_id);
		}
		if (st != OK)
			arm_fails++;
		put32(o, armed);
		put32(o + 4, (u32)(fpga_kind == FPGA_KIND_FAMILY ? FID_FAMILY : fpga_why == FWHY_LETTERS && !fpga_sig[0] ? FID_STOCK :
		                   fpga_sig[0] ? FID_OTHER : FID_NONE));
		memcpy(o + 8, last_id, 8);
		memcpy(o + 16, fpga_sig, 8);
		memcpy(o + 24, armed ? dcaps : (const u8 *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
		o[40] = armed ? dstate[0] : 0;
		o[41] = armed ? dstate[1] : 0;
		o[42] = armed ? dmap : 0;
		o[43] = fpga_why;
		r->out_len = 44;
		r->text = why;
		if (st == OK && armed) {
			chan_after_arm(dcaps);              /* P-8 B1: mirror of the channel relays — by reading 0x0300…0x0306 */
			trig_fast_reset();                  /* P-10 Z1: a newly admitted design has no written TRIG_SET */
			rxcal_after_arm();                  /* F1.4-E: section 8 of the clock set by the app (rule 3) */
			lanecal_after_arm();                /* F2-T: section 2 of the clock (lane zeros and gains) — the design's correction registers */
		}
		return st;
	}
	case C_FPGA_REGR:                           /* u8 reg, u8 n → n bytes; address 0x00XX as two bytes */
		if (n != 2)
			return E_BAD_LEN;
		return reg_read(p[0], p[1], o, r);
	case C_FPGA_REGR16:                         /* u16 addr, u8 n → n bytes */
		if (n != 3)
			return E_BAD_LEN;
		return reg_read(p[0] | (u32)p[1] << 8, p[2], o, r);
	case C_FPGA_REGW:                           /* u8 reg, data[1..256] */
		if (n < 2 || n > 257)
			return E_BAD_LEN;
		return reg_write(p[0], p + 1, n - 1, r);
	case C_FPGA_REGW16:                         /* u16 addr, data[1..256] */
		if (n < 3 || n > 258)
			return E_BAD_LEN;
		return reg_write(p[0] | (u32)p[1] << 8, p + 2, n - 2, r);
	case C_CAPTURE: {           /* u8 mode (0x0A00: bit 0 — we turn it on ourselves, bit 1 counter, bits 3:2 source), u8 0[3],
		                           u32 lines, u32 timeout_ms, u32 offset → result (32 bytes) + u32 frames 0x0A32/33 after */
		u32 mode, lines, tmo, off, room = CAP_BUF_HI - CAP_BUF_LO;
		u8 lb[2], fc[2], mb;

		if (n != 16)
			return E_BAD_LEN;
		mode = (p[0] & 0x0Eu) | 1u;
		lines = get32(p + 4);
		tmo = get32(p + 8);
		off = get32(p + 12);
		if ((p[0] & 0xF0u) || p[1] || p[2] || p[3] || (off & 63) || off >= room || !lines || lines > CSI_MAX_LINES ||
		    lines > (room - off) / CSI_LINE || tmo > 8000) {
			r->text = "mode bits 1..3 only; lines 1..8191 (6144 B each) in the capture buffer, offset 64-aligned, "
			          "timeout <= 8000 ms";
			return E_BAD_ARG;
		}
		if (((mode >> 2) & 3) == 1 && dcaps[1] != 2) {
			r->text = "source 'FAST frame' needs a FAST design (0x0031 = 2)";
			return E_BAD_ARG;
		}
		if (armed) {                            /* bit 1 (counter) — only with table bit 4 (M-4); without admission — need_armed below */
			u8 mv = (u8)mode;
			const char *w = c1_writable(0x0A00, 1, &mv, dcaps);
			if (w) {
				r->text = w;
				return E_BAD_ARG;
			}
		}
		if (bs.running && bs.addr < CAP_BUF_HI && bs.addr + bs.len > CAP_BUF_LO + off) {
			r->text = "buffer stream running over this buffer";
			return E_BUSY;
		}
		if (stream_mem_busy(CAP_BUF_LO + off, lines * CSI_LINE)) {
			r->text = "a stream (or its USB data still in flight) reads this part of the capture buffer";
			return E_BUSY;
		}
		e = (u32)owner_check_cmd(OW_CAPTURE, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO + off, CAP_BUF_LO + off + lines * CSI_LINE, r);
		if (e)
			return (int)e;
		if ((e = (u32)need_armed(r)) != OK)
			return (int)e;
		lb[0] = (u8)lines;
		lb[1] = (u8)(lines >> 8);
		mb = (u8)mode;
		wdog_feed();
		if (fpga_w16(0x0A02, lb, 2) || fpga_w16(0x0A00, &mb, 1)) {
			r->text = "port E bus not usable";
			return E_STATE;
		}
		csi_capture((void *)(CAP_BUF_LO + off), lines, tmo, &last_cap);
		fpga_w16_1(0x0A00, 0);                  /* output off ("safe state", safety rule 26) */
		last_frames = fpga_r16(0x0A32, fc, 2) ? 0xffffffffu : fc[0] | (u32)fc[1] << 8;
		last_mode = mode;
		caps_n++;
		wdog_feed();
		r->out_len = cap_out(o);
		put32(o + 32, last_frames);
		r->out_len += 4;
		return OK;
	}
	case C_BUF_STREAM: {                        /* u32 addr, u32 len, u32 frame_bytes (0 = 8172), u32 gap_us (0 = 80) */
		u32 a, len, fb, gap;

		if (batt_guard_state() == 2) {
			r->text = "battery 1/10: streams stopped until it is charged";
			return E_STATE;
		}
		if (n != 16)
			return E_BAD_LEN;
		a = get32(p);
		len = get32(p + 4);
		fb = get32(p + 8);
		gap = get32(p + 12);
		if (!fb)
			fb = BS_DEFAULT_FRAME;
		if ((a & 3) || (len & 3) || !len || a < DRAM_LO || a >= DRAM_HI || len > DRAM_HI - a ||
		    fb < 12 || fb > SPI_ESP_MAXDATA || (fb & 3)) {
			r->text = "DRAM 0x40000000..0x44000000, addr/len multiple of 4, frame 12..8172";
			return E_BAD_ARG;
		}
		if (esp_pattern_running()) {
			r->text = "pattern stream running (STREAM_STOP first)";
			return E_BUSY;
		}
		if (!usb_data_idle()) {
			r->text = "USB data of the last stream still in flight";
			return E_BUSY;
		}
		e = (u32)owner_take_cmd(OW_BUF_STREAM, OWN_MEM_R, a, a + len, bstream_running, r);
		if (e)
			return (int)e;
		memset(&bs, 0, sizeof(bs));
		bs.addr = a;
		bs.len = len;
		bs.dpf = fb - 8;
		bs.gap_us = gap ? gap : 80;
		bs.t0_us = bs.t1_us = time_us();
		bs.running = 1;
		put32(o, spi_esp_hz());
		put32(o + 4, bs.dpf);
		put32(o + 8, (len + bs.dpf - 1) / bs.dpf);
		r->out_len = 12;
		return OK;
	}
	case C_BUF_STAT:
		if (n >= 4 && get32(p))
			bs_stop();
		r->out_len = bs_out(o);
		return OK;
	case C_BUF_WRITE: {                         /* u32 offset, data → u32 offset, u32 written */
		u32 off, len, room = CAP_BUF_HI - CAP_BUF_LO;

		if (n < 5)
			return E_BAD_LEN;
		off = get32(p);
		len = n - 4;
		if (off >= room || len > room - off) {
			r->text = "capture buffer only";
			return E_RANGE;
		}
		if ((bs.running && bs.addr < CAP_BUF_HI && bs.addr + bs.len > CAP_BUF_LO + off) || stream_running() ||
		    p2_recording() || p2_has_record()) {
			r->text = "a stream is reading memory";
			return E_BUSY;
		}
		e = (u32)owner_check_cmd(OW_BUF_WRITE, OWN_MEM_W, CAP_BUF_LO + off, CAP_BUF_LO + off + len, r);
		if (e)
			return (int)e;
		memcpy((void *)(CAP_BUF_LO + off), p + 4, len);
		put32(o, off);
		put32(o + 4, len);
		r->out_len = 8;
		return OK;
	}
	case C_BUS_TEST:                            /* F1 step (3): u16 addr (0x0020…0x0025), data[1..256] → by fast write */
		if (n < 3 || n > 258)
			return E_BAD_LEN;
		return c1_fast_write(p[0] | (u32)p[1] << 8, p + 2, n - 2, o, r);
	case C_GEN_OFF:                             /* F1-S return 1: turn the generator output off */
		return c1_gen_sine(0, o, r);
	case C_FAST_FRAME:
		return fast_frame(p, n, r);
	case C_GEN_SINE:                            /* F1-S return 1 (Ch-010): u8 1 — sine from the table and output; 0 — turn off */
		if (n != 1 || p[0] > 2)                 /* F2-O: 2 — the K3 waveform */
			return E_BAD_LEN;
		return c1_gen_sine(p[0], o, r);
	case C_GEN_CLK1:
		r->text = "generator: CLK1 is set only with the sine form (GEN_SINE)";
		return E_UNSUPPORTED;
	case C_FPGA_STATUS: {   /* → armed, build, arm_fails, captures, buf lo, buf hi, max lines, id[8], cap[32] (68), design info
		                       (36: 104), caps[16], state[2], map, why, u32 bus refusals, u8 admitted, u8 bus ok, u8 gen_on,
		                       u8 result of "0x01 test" (132); F1: u32 "0x01 test" touches, u32 clk0 Hz, u32 ksps TB_SET, u8 result
		                       TB_SET, u8 clk0_failed, u8 0[2], u32 fast-write bytes (152) */
		struct fpga_design_info di;

		put32(o, armed);
		put32(o + 4, armed_uc);
		put32(o + 8, arm_fails);
		put32(o + 12, caps_n);
		put32(o + 16, CAP_BUF_LO);
		put32(o + 20, CAP_BUF_HI);
		put32(o + 24, (CAP_BUF_HI - CAP_BUF_LO) / CSI_LINE);
		memcpy(o + 28, last_id, FPGA_ID_LEN);
		cap_out(o + 36);
		fpga_design_info(&di);
		put32(o + 68, di.running_uc);
		put32(o + 72, di.running_state);
		memcpy(o + 76, di.running_sig, 8);
		put32(o + 84, di.running_phase);
		put32(o + 88, di.armed_phase);
		memcpy(o + 92, di.armed_sig, 8);
		put32(o + 100, di.known_flags);
		memcpy(o + 104, armed ? dcaps : (const u8 *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
		o[120] = armed ? dstate[0] : 0;
		o[121] = armed ? dstate[1] : 0;
		o[122] = armed ? dmap : 0;
		o[123] = fpga_why;
		put32(o + 124, fpga_bus_refusals());
		o[128] = (u8)fpga_bus_admitted();
		o[129] = (u8)fpga_bus_ok();
		o[130] = (u8)gen_on;
		o[131] = (u8)probe01_res;
		put32(o + 132, probe01_n);             /* F1 step (5): "0x01 test" touches since start; result of the last one (131) */
		put32(o + 136, ms5351_clk0());         /* ADC clock set by the app, Hz (0 — not set or not known) */
		put32(o + 140, tb_ksps);
		o[144] = (u8)tb_verdict;               /* result of the last TB_SET (C1_TB_*), 0xFF — none */
		o[145] = (u8)ms5351_clk0_failed();
		o[146] = o[147] = 0;
		put32(o + 148, fast_n);                /* bytes written by fast write (BUS_TEST) since start */
		r->out_len = 152;
		return OK;
	}
	}
	return E_UNKNOWN_CMD;
}

/* Which design runs now (FPGA_STATUS from 68, screen): ID and signature are read when the bus is free. Writes no registers. */
void fpga_design_info(struct fpga_design_info *di)
{
	u8 id[FPGA_ID_LEN];
	int r;

	memset(di, 0, sizeof *di);
	di->armed_uc = armed ? armed_uc : 0;
	di->armed_phase = di->running_phase = 0x100u;
	if (armed)
		memcpy(di->armed_sig, armed_sig, 8);
	if (csi_ring_running() || !owner_regs_ok() || !owner_acq_idle()) {
		di->running_state = FDI_BUSY;
		return;
	}
	r = fpga_id_read(id);
	if (r == FID_FAMILY) {
		memcpy(di->running_sig, fpga_sig, 8);
		di->running_uc = sig_build(fpga_sig);
		di->running_state = c1_family_listed(di->running_uc) ? FDI_KNOWN : FDI_UNKNOWN;
		if (armed && di->running_uc == armed_uc)
			fpga_bus_admit(1);                  /* fpga_id_read removes admission only when the design changes */
	} else
		di->running_state = r == FID_STOCK ? FDI_STOCK : r == FID_OTHER ? (fpga_why == FWHY_MAP ? FDI_BAD_VER : FDI_NO_SIG)
		                                                                 : FDI_NO_ID;
	if (r != FID_FAMILY && armed)
		disarm();
}

void fpga_status_line(char *buf, u32 size)
{
	static const char *const ws[] = { "family", "no bus", "no ID", "sig sum", "stock/letters", "map" };

	ksnprintf(buf, size, "fpga: %s %04x  id %02x%02x%02x%02x  %s  cap %u err %u  refused %u", armed ? "ADMITTED" : "not admitted",
		  armed_uc, last_id[0], last_id[1], last_id[2], last_id[3], fpga_why < 6 ? ws[fpga_why] : "?", caps_n, last_cap.err,
		  fpga_bus_refusals());
}
