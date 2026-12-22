/* P-8 B3 (F3): DESIGN_GET / DESIGN_LIST / DESIGN_SWITCH and the GET_CAPS sections for the running FPGA design. See design.h. */
#include "design.h"
#include "analog_rate.h"

static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static const char *const kind_names[] = { "?", "BASE", "FAST", "STREAM", "MID", "GENERATOR" };
#define KIND_NAME(k) ((k) >= 1 && (k) <= 5 ? kind_names[k] : kind_names[0])

/* ---------- DESIGN_GET (Ch-034 §2) ---------- */
static void put_cal(u8 *o, const struct design_cal *c)
{
	o[0] = c->state;
	o[1] = c->apply;
	put16(o + 2, 0);
	put32(o + 4, c->id);
	put32(o + 8, c->have & 0x7FEu);        /* types 1…10: bits 0 and 11…31 — 0 */
	put32(o + 12, c->done & 0x7FEu);
}

u32 design_get(const struct design_obs *s, const struct design_env *e, u8 *o)
{
	u32 i, r = s->result;
	int fam = r == DR_FAMILY, tab = r == DR_FAMILY || r == DR_BAD_TABLE, bld = tab || r == DR_BAD_MAP;

	memset(o, 0, DESIGN_GET_LEN);
	o[0] = (u8)r;
	o[1] = fam ? s->kind : 0;
	o[2] = bld ? s->map : 0;
	o[3] = (u8)((s->fresh ? 1u : 0u) | (fpga_seen_bit7 ? 2u : 0u));
	fpga_seen_bit7 = 0;
	put32(o + 4, bld ? s->build : 0);
	if (tab)
		for (i = 0; i < 16; i++)
			o[8 + i] = s->table[i];
	if (fam) {
		o[24] = s->st[0];
		o[25] = s->st[1];
	}
	put16(o + 26, 0);                      /* count of loads requested by the app: that path does not exist */
	put_cal(o + 28, &e->cal[0]);
	put_cal(o + 44, &e->cal[1]);
	put32(o + 60, e->rate_ksps);
	return DESIGN_GET_LEN;
}

/* ---------- DESIGN_LIST, source 3: one running FPGA design (Ch-034 §3, §10 item 1) ---------- */
u32 design_list(const struct design_obs *s, const struct design_env *e, u8 *o)
{
	u8 *rec = o + 4;
	u32 fl, n = s->result == DR_FAMILY ? 1u : 0u, i;
	const char *nm;

	o[0] = (u8)n;
	o[1] = (u8)DESIGN_LIST_REC;
	o[2] = 3;                              /* source: only the running FPGA design */
	o[3] = 0;
	if (!n)
		return 4;
	memset(rec, 0, DESIGN_LIST_REC);
	fl = 1u;                               /* bit 0: running now; bit 1 (design_default) — not in the loader block → 0; bit 3 — the disk is not read → 0 */
	if (e->img_loaded && e->img_build == s->build) {
		fl |= 4u;                          /* image length and checksum — from the info block */
		put32(rec + 8, e->img_len);
		put32(rec + 12, e->img_crc);
	}
	if (e->cal[0].state != 0)
		fl |= 0x10u;
	if (e->cal[0].state == 1) {
		fl |= 0x20u;
		put32(rec + 28, e->cal[0].id);
	}
	rec[0] = s->kind;
	rec[1] = (u8)fl;
	put32(rec + 4, s->build);
	nm = KIND_NAME(s->kind);
	for (i = 0; i < 11 && nm[i]; i++)
		rec[16 + i] = (u8)nm[i];
	return 4 + DESIGN_LIST_REC;
}

/* ---------- commands ---------- */
int design_unsupported_need(struct cmd_result *r, u8 kind, const char *text)
{
	r->detail = (u16)(DESIGN_NEED_BASE + (kind >= 1 && kind <= 5 ? kind : 0));
	r->text = text;
	return E_UNSUPPORTED;
}

int design_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	struct design_obs s;
	struct design_env e;

	(void)p;
	if (cmd == C_DESIGN_SWITCH) {          /* F3: the path from the app comes only once its conditions are met; the request is not parsed, the FPGA design and the ESP module are not accessed */
		r->detail = DESIGN_SWITCH_DETAIL;
		r->text = "switching: power off, then choose the design in the loader menu";
		return E_UNSUPPORTED;
	}
	if (cmd != C_DESIGN_GET && cmd != C_DESIGN_LIST)
		return E_UNKNOWN_CMD;
	if (n)
		return E_BAD_LEN;
	c1_design_observe(&s);
	c1_design_env(&e);
	r->out_len = cmd == C_DESIGN_GET ? design_get(&s, &e, r->out) : design_list(&s, &e, r->out);
	return OK;
}

/* ---------- JSON ---------- */
struct jw { char *b; u32 size, n, over; };
static void js(struct jw *w, const char *s)
{
	while (*s) {
		if (w->n + 1 >= w->size) {
			w->over = 1;
			return;
		}
		w->b[w->n++] = *s++;
	}
	w->b[w->n] = 0;
}
static void ju(struct jw *w, u32 v)
{
	char t[12];
	ksnprintf(t, sizeof t, "%u", v);
	js(w, t);
}
static u32 jend(struct jw *w) { return w->over ? 0 : w->n; }
static void jinit(struct jw *w, char *b, u32 size) { w->b = b; w->size = size; w->n = w->over = 0; if (size) b[0] = 0; }
static void jlist(struct jw *w, const char *key, const char *const *names, u32 mask, u32 nbits)
{
	u32 i, k = 0;
	js(w, ",\"");
	js(w, key);
	js(w, "\":[");
	for (i = 0; i < nbits; i++)
		if (mask >> i & 1) {
			js(w, k++ ? ",\"" : "\"");
			js(w, names[i]);
			js(w, "\"");
		}
	js(w, "]");
}
/* design.caps: decoding of table A4.2 (appended to the fields already given as numbers) */
u32 design_caps_fragment(const u8 c[16], char *buf, u32 size)
{
	static const char *const blk[6] = { "generator", "bus_corr", "delay_taps", "frame_header", "check_counter", "ch2" };
	static const char *const trg[8] = { "edge", "window", "width", "runt", "timeout", "slope", "logic", "sequence" };
	static const char *const ev[3] = { "trigger", "timer", "generator" };
	static const char *const bits[3] = { "8", "6", "4" };
	struct jw w;
	u32 i, k = 0;

	jinit(&w, buf, size);
	js(&w, ",\"blocks\":{");
	for (i = 0; i < 6; i++) {
		js(&w, i ? ",\"" : "\"");
		js(&w, blk[i]);
		js(&w, c[4] >> i & 1 ? "\":true" : "\":false");
	}
	js(&w, "}");
	jlist(&w, "trigger_kind_names", trg, c[9], 8);
	jlist(&w, "event_source_names", ev, c[12], 3);
	js(&w, ",\"sample_bits_list\":[");
	for (i = 0; i < 3; i++)
		if (c[11] >> i & 1) {
			if (k++)
				js(&w, ",");
			js(&w, bits[i]);
		}
	js(&w, "]");
	js(&w, ",\"frame_depth_words\":");
	ju(&w, c[6] | (u32)c[7] << 8);
	js(&w, ",\"gen_len\":");
	ju(&w, c[10] && c[10] < 32 ? 1u << c[10] : 0u);   /* byte 0x003A from the FPGA design: a shift ≥ 32 is undefined */
	return jend(&w);
}

/* sample_rates: TB_SET rates (analog_rate.h: 800000…1000000 kS/s, step 1) within the build limit (0x0033 MHz ·10000); receiver calibration
 * (section 8) — only with a valid FPGA design file: the exact rates in the file and the "any" flag. No valid file — no field (no guessing). */
u32 design_sample_rates_json(const u8 *t, const struct design_env *e, char *buf, u32 size)
{
	struct jw w;
	u32 i, mx = AN_RATE_MAX_KSPS;

	if (t && t[3] && (u32)t[3] * 10000u < mx)
		mx = (u32)t[3] * 10000u;
	jinit(&w, buf, size);
	js(&w, ",\"sample_rates\":{\"unit\":\"ksps\",\"min\":");
	ju(&w, AN_RATE_MIN_KSPS);
	js(&w, ",\"max\":");
	ju(&w, mx);
	js(&w, ",\"step\":");
	ju(&w, AN_RATE_STEP_KSPS);
	if (e->cal[0].state == 1) {
		js(&w, ",\"calibrated\":{\"rx_delay\":{\"any\":");
		js(&w, e->rx_any ? "true" : "false");
		js(&w, ",\"exact\":[");
		for (i = 0; i < e->rx_n && i < DESIGN_RX_MAX; i++) {
			if (i)
				js(&w, ",");
			ju(&w, e->rx_ksps[i]);
		}
		js(&w, "]}}");
	}
	js(&w, "}");
	return jend(&w);
}

/* modes: modes on the running FPGA design; for an unavailable one — the reason and the FPGA design needed. detail — refines E_UNSUPPORTED (Ch-034 §5). */
u32 design_modes_json(const u8 *t, char *buf, u32 size)
{
	struct jw w;

	jinit(&w, buf, size);
	js(&w, ",\"modes\":{\"one_channel\":{\"available\":");
	js(&w, t ? "true}" : "false,\"reason\":\"no family design admitted (FPGA_ARM first)\"}");
	js(&w, ",\"two_channel\":{\"available\":");
	if (t && (t[4] & 0x20))
		js(&w, "true}");
	else if (t)
		js(&w, "false,\"reason\":\"design table 0x0034 bit 5 = 0: the running design has no second channel\","
		       "\"need_design\":\"a design whose table 0x0034 has bit 5 (second channel); its kind is not known to this app\","
		       "\"detail\":512}");
	else
		js(&w, "false,\"reason\":\"no family design admitted (FPGA_ARM first)\"}");
	if (t && t[1] == 2)                         /* P-9 B1a, B1b: SERIES_ARM … SERIES_TABLE (Ch-036) */
		js(&w, ",\"series\":{\"available\":true,\"commands\":[\"SERIES_ARM\",\"SERIES_STAT\",\"SERIES_READ\",\"SERIES_STOP\","
		       "\"SERIES_TABLE\"],\"read_transport\":[\"usb\",\"wifi\"],"
		       "\"memory\":\"capture buffer + the largest free chunk of the memory map\"}}");
	else if (t)
		js(&w, ",\"series\":{\"available\":false,\"reason\":\"series needs the FAST design (0x0031 = 2)\","
		       "\"need_design\":\"FAST\",\"detail\":514}}");
	else
		js(&w, ",\"series\":{\"available\":false,\"reason\":\"no family design admitted (FPGA_ARM first)\"}}");
	return jend(&w);
}

/* ---------- command descriptions (format host/dpos2/mcp2/caps.py: params / reply — fields, doc) ---------- */
#define U8(n)  "{\"name\":\"" n "\",\"type\":\"u8\"}"
#define R8(n)  U8("r" n)
static const char desc_get[] =
	",\"params\":[],\"reply\":["
	"{\"name\":\"result\",\"type\":\"u8\",\"enum\":[\"no_id\",\"stock\",\"family\",\"not_S9\",\"bad_sig_sum\",\"bad_map\",\"bad_table\",\"bus\"]},"
	"{\"name\":\"kind\",\"type\":\"u8\",\"enum\":[\"none\",\"BASE\",\"FAST\",\"STREAM\",\"MID\",\"GENERATOR\"]},"
	U8("map") "," U8("flags") ",{\"name\":\"build\",\"type\":\"u32\"},"
	R8("30") "," R8("31") "," R8("32") "," R8("33") "," R8("34") "," R8("35") "," R8("36") "," R8("37") ","
	R8("38") "," R8("39") "," R8("3A") "," R8("3B") "," R8("3C") "," R8("3D") "," R8("3E") "," R8("3F") ","
	U8("st40") "," U8("st41") ",{\"name\":\"loads\",\"type\":\"u16\"},"
	U8("cal_state") "," U8("cal_apply") ",{\"name\":\"_r0\",\"type\":\"u16\"},{\"name\":\"cal_id\",\"type\":\"u32\"},"
	"{\"name\":\"cal_have\",\"type\":\"u32\"},{\"name\":\"cal_done\",\"type\":\"u32\"},"
	U8("dev_state") "," U8("dev_apply") ",{\"name\":\"_r1\",\"type\":\"u16\"},{\"name\":\"dev_id\",\"type\":\"u32\"},"
	"{\"name\":\"dev_have\",\"type\":\"u32\"},{\"name\":\"dev_done\",\"type\":\"u32\"},"
	"{\"name\":\"rate_ksps\",\"type\":\"u32\"}],"
	"\"doc\":\"Which design runs now: flags bit0 = read in this request (else remembered), bit1 = the app saw 0x0040 bit 7 (clock capture lost) since the last call; "
	"rNN = registers 0x0030..0x003F as read; cal_* = file <chip>_<build>.cal, dev_* = <chip>_DEVICE.cal (state 0 none, 1 good, 2 format, 3 sum, 4 chip, 5 build; "
	"have/done = bit per section type); never E_BUSY or E_STATE\"";
static const char desc_list[] =
	",\"params\":[],\"reply\":[" U8("n") "," U8("rec_len") "," U8("source") ",{\"name\":\"_r\",\"type\":\"u8\"}],"
	"\"reply_tail\":\"records\",\"record\":{\"count\":\"n\",\"len\":\"rec_len\",\"fields\":["
	"{\"name\":\"kind\",\"type\":\"u8\",\"at\":0},{\"name\":\"flags\",\"type\":\"u8\",\"at\":1},{\"name\":\"build\",\"type\":\"u32\",\"at\":4},"
	"{\"name\":\"file_len\",\"type\":\"u32\",\"at\":8},{\"name\":\"file_crc\",\"type\":\"u32\",\"at\":12},"
	"{\"name\":\"name\",\"type\":\"str12\",\"at\":16},{\"name\":\"cal_id\",\"type\":\"u32\",\"at\":28}]},"
	"\"doc\":\"Designs known to the app; source 3 = only the running one (the app has no list of other designs). flags: bit0 runs now, bit1 default, "
	"bit2 file_len/file_crc filled (loader block), bit3 file on disk found, bit4 calibration file exists, bit5 it is good\"";
static const char desc_switch[] =
	",\"params\":[{\"name\":\"kind\",\"type\":\"u8\",\"min\":1,\"max\":5},{\"name\":\"consent\",\"type\":\"u8\",\"values\":[165]},"
	"{\"name\":\"_r\",\"type\":\"u16\",\"const\":0},{\"name\":\"build\",\"type\":\"u32\",\"default\":0}],\"reply\":[],"
	"\"doc\":\"Not done in the app: always E_UNSUPPORTED, detail 0x0100; switch by power off and the loader menu\"";

const char *design_cmd_desc(u16 cmd)
{
	return cmd == C_DESIGN_GET ? desc_get : cmd == C_DESIGN_LIST ? desc_list : cmd == C_DESIGN_SWITCH ? desc_switch : 0;
}
