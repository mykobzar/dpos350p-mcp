/* Chip level (chips.h): description files → registers rebuilt from the I²C traffic → values.
 *
 * Description file, one statement per line, '#' starts a comment (patch/chips/README.md):
 *   chip NAME                      starts a chip (several chips per file allowed)
 *   bus i2c | uart | onewire
 *   frame B0 B1 …                  UART: header of a frame
 *   length N | length u8|be16|le16 OFF ADD     UART: frame length, fixed or from a field (+ ADD)
 *   check none|sum8|sum16be|neg8|xorahex FROM TO AT    UART: checksum over bytes [FROM, TO) at AT (neg8: 0x100 − sum, MH-Z19;
 *                                  xorahex: XOR of ASCII-hex pairs, RDM6300)
 *   tail B                         UART: the last byte of the frame
 *   family 0x28                    1-Wire: family code (ROM byte 0); with Skip ROM the chip whose `match` is the function
 *   addr 0x76 0x77                 7-bit addresses
 *   model reg8 | reg16 | cmd | raw register model (see feed_tx)
 *   id REG VAL [VAL …]             recognise: register REG holds one of VAL (reg16: 16-bit values); another value — not this chip
 *   match B0 [B1 …]                recognise: a write starting with these bytes
 *   uses R [R …]                   hint: registers this chip is used with (+1 each when touched)
 *   hook bme280 | hd44780 | ssd1306
 *   field NAME UNIT FMT EXPR       FMT: 0..3 decimals, hex, hms / dmy (three expressions separated by ','), enum
 *   enum NAME EXPR : V LABEL V LABEL …
 * Expressions: numbers (12, 0x1F, 1.5), + - * / % << >> & | ^ ~ ! == != < > <= >= ?:, parentheses, functions:
 *   u8 s8 u16 s16 u16le s16le u24 u32 (byte image at an offset), reg sreg (16-bit register n of reg16), bits(v, lo, n),
 *   u8d(a, default), bcd(v), pow2(n), h(i) (hook output), ahex(off, n) (n ASCII hex digits). Values are fixed point ×1000. */
#include "chips.h"

typedef int64_t fx;                     /* fixed point ×1000 */
#define FX 1000

enum { M_REG8, M_REG16, M_CMD, M_RAW };
enum { B_I2C, B_UART, B_ONEWIRE, B_SPI, B_TM };
enum { K_NONE, K_SUM8, K_SUM16BE, K_NEG8, K_XORAHEX, K_CRC16MB };
enum { H_NONE, H_BME280, H_HD44780, H_SSD1306, H_NMEA, H_MAX7219, H_TM1637, H_HX711 };
enum { F_NUM, F_HEX, F_HMS, F_DMY, F_ENUM };

enum {
	O_NUM, O_ADD, O_SUB, O_MUL, O_DIV, O_MOD, O_SHL, O_SHR, O_AND, O_OR, O_XOR, O_NEG, O_NOT, O_LNOT, O_EQ, O_NE, O_LT, O_GT,
	O_LE, O_GE, O_TERN, O_AHEX,
	O_U8, O_S8, O_U16, O_S16, O_U16LE, O_S16LE, O_U24, O_U32, O_REG, O_SREG, O_BITS, O_U8D, O_BCD, O_POW2, O_H,
};

struct ch_op { uint8_t op; fx v; };

struct ch_field {
	char name[12], unit[8];
	uint8_t fmt, dec, nexpr, n_enum;
	uint16_t code[3], len[3];
	int32_t enum_val[CH_MAX_ENUM];
	char enum_lbl[CH_MAX_ENUM][12];
};

struct ch_chip {
	char name[24];
	uint8_t bus, n_hdr, hdr[8], hdr_any, len_kind, len_off, len_fixed, chk, chk_from, chk_to, chk_at, family, has_tail, tail;
	uint8_t spi_mode;                   /* SPI: the decoder mode the chip is read with */
	int16_t len_add;
	uint8_t model, hook, n_addr, n_id, n_match, n_uses, n_fields;
	uint8_t addr[16], match[4], uses[8];
	uint16_t id_reg, id_val[4];
	struct ch_field f[CH_MAX_FIELDS];
};

struct ch_dev {
	uint16_t addr;                      /* I²C: address; UART: 0x100 | line << 7 | chip; 1-Wire: 0x200 | family; SPI 0x300 | chip;
	                                       TM1637 0x400 | chip */
	uint8_t used, bus;
	int chip;                           /* best chip so far; -1 none */
	uint8_t model;                      /* register model that filled img */
	uint16_t ptr;
	uint8_t img[512], seen[64], touched[32], cmd[4], n_cmd;
	uint32_t updated, n_tx, match_hits[2];
	/* hd44780 behind a PCF8574 */
	uint8_t lcd[128], lcd_prev, lcd_hi, lcd_have_hi, lcd_cursor, lcd_maxcol, lcd_rows4;
	uint32_t lcd_strobes;
	/* ssd1306 */
	uint8_t fb[1024], ss_mode, ss_col, ss_page, ss_c0, ss_c1, ss_p0, ss_p1, ss_mux, ss_arg, ss_argc;
	uint32_t ss_data;
	/* NMEA (GGA / RMC) */
	int32_t lat_e6, lon_e6, alt_dm, speed_kn100, course_x10, hdop_x10;
	uint32_t utc, date, nmea_bits;      /* nmea_bits: 1 GGA seen, 2 RMC seen */
	uint8_t fix, sats, rmc_ok, n_chain;
};

static struct ch_chip chips[CH_MAX_CHIPS];
static uint32_t n_chips, pool_n;
static struct ch_op pool[CH_POOL];
static struct ch_dev devs[CH_MAX_DEV];

static void mcpy(void *d, const void *s, uint32_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; }
static void mset(void *d, int v, uint32_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)v; }

void ch_reset_devices(void)
{
	mset(devs, 0, sizeof devs);
}

void ch_clear(void)
{
	n_chips = pool_n = 0;
	ch_reset_devices();
}

uint32_t ch_count(void) { return n_chips; }
const char *ch_name(uint32_t i) { return i < n_chips ? chips[i].name : ""; }

/* ---- parser ---- */
struct lex { const char *p, *end; int err; };

static int is_sp(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static int is_al(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_dg(char c) { return c >= '0' && c <= '9'; }

static void skip(struct lex *x)
{
	while (x->p < x->end && is_sp(*x->p))
		x->p++;
}

/* a word up to a space; returns its length, copies at most n-1 chars */
static uint32_t word(struct lex *x, char *out, uint32_t n)
{
	uint32_t k = 0;

	skip(x);
	while (x->p < x->end && !is_sp(*x->p) && *x->p != '\n' && *x->p != '#') {
		if (k + 1 < n)
			out[k++] = *x->p;
		x->p++;
	}
	if (n)
		out[k] = 0;
	return k;
}

static int number(struct lex *x, fx *v)
{
	fx r = 0;
	int neg = 0;

	skip(x);
	if (x->p < x->end && *x->p == '-') {
		neg = 1;
		x->p++;
	}
	if (x->p + 1 < x->end && x->p[0] == '0' && (x->p[1] == 'x' || x->p[1] == 'X')) {
		x->p += 2;
		if (x->p >= x->end)
			return 0;
		while (x->p < x->end) {
			char c = *x->p;
			int d = is_dg(c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
			if (d < 0)
				break;
			r = r * 16 + d;
			x->p++;
		}
		r *= FX;
	} else {
		fx frac = 0, scale = FX;
		if (x->p >= x->end || !is_dg(*x->p))
			return 0;
		while (x->p < x->end && is_dg(*x->p))
			r = r * 10 + (*x->p++ - '0');
		r *= FX;
		if (x->p < x->end && *x->p == '.') {
			x->p++;
			while (x->p < x->end && is_dg(*x->p)) {
				if (scale > 1) {
					scale /= 10;
					frac += (*x->p - '0') * scale;
				}
				x->p++;
			}
		}
		r += frac;
	}
	*v = neg ? -r : r;
	return 1;
}

static void emit(struct lex *x, uint8_t op, fx v)
{
	if (pool_n >= CH_POOL) {
		x->err = 1;
		return;
	}
	pool[pool_n].op = op;
	pool[pool_n].v = v;
	pool_n++;
}

static int peek(struct lex *x, const char *s)
{
	const char *p;

	skip(x);
	for (p = x->p; *s; s++, p++)
		if (p >= x->end || *p != *s)
			return 0;
	return 1;
}

static int take(struct lex *x, const char *s)
{
	uint32_t n = 0;

	if (!peek(x, s))
		return 0;
	while (s[n])
		n++;
	x->p += n;
	return 1;
}

static void p_cond(struct lex *x);

static const struct { const char *name; uint8_t op, args; } funcs[] = {
	{ "u8", O_U8, 1 }, { "s8", O_S8, 1 }, { "u16le", O_U16LE, 1 }, { "s16le", O_S16LE, 1 }, { "u16", O_U16, 1 },
	{ "s16", O_S16, 1 }, { "u24", O_U24, 1 }, { "u32", O_U32, 1 }, { "reg", O_REG, 1 }, { "sreg", O_SREG, 1 },
	{ "bits", O_BITS, 3 }, { "ahex", O_AHEX, 2 }, { "u8d", O_U8D, 2 }, { "bcd", O_BCD, 1 }, { "pow2", O_POW2, 1 }, { "h", O_H, 1 },
};

static void p_primary(struct lex *x)
{
	fx v;

	skip(x);
	if (x->err || x->p >= x->end) {
		x->err = 1;
		return;
	}
	if (take(x, "(")) {
		p_cond(x);
		if (!take(x, ")"))
			x->err = 1;
		return;
	}
	if (is_al(*x->p)) {
		char nm[12];
		uint32_t k = 0, i, a;
		while (x->p < x->end && (is_al(*x->p) || is_dg(*x->p))) {
			if (k + 1 < sizeof nm)
				nm[k++] = *x->p;
			x->p++;
		}
		nm[k] = 0;
		for (i = 0; i < sizeof funcs / sizeof funcs[0]; i++) {
			const char *a1 = funcs[i].name, *b1 = nm;
			while (*a1 && *a1 == *b1) {
				a1++;
				b1++;
			}
			if (*a1 || *b1)
				continue;
			if (!take(x, "(")) {
				x->err = 1;
				return;
			}
			for (a = 0; a < funcs[i].args; a++) {
				if (a && !take(x, ","))
					x->err = 1;
				p_cond(x);
			}
			if (!take(x, ")"))
				x->err = 1;
			emit(x, funcs[i].op, 0);
			return;
		}
		x->err = 1;
		return;
	}
	if (!number(x, &v)) {
		x->err = 1;
		return;
	}
	emit(x, O_NUM, v);
}

static void p_unary(struct lex *x)
{
	if (take(x, "-")) {
		p_unary(x);
		emit(x, O_NEG, 0);
	} else if (take(x, "~")) {
		p_unary(x);
		emit(x, O_NOT, 0);
	} else if (peek(x, "!") && !peek(x, "!=")) {
		x->p++;
		p_unary(x);
		emit(x, O_LNOT, 0);
	} else {
		p_primary(x);
	}
}

/* binary levels, lowest first */
static const struct { const char *s; uint8_t op; uint8_t level; } bins[] = {
	{ "|", O_OR, 0 }, { "^", O_XOR, 1 }, { "&", O_AND, 2 }, { "==", O_EQ, 3 }, { "!=", O_NE, 3 }, { "<=", O_LE, 4 },
	{ ">=", O_GE, 4 }, { "<<", O_SHL, 5 }, { ">>", O_SHR, 5 }, { "<", O_LT, 4 }, { ">", O_GT, 4 }, { "+", O_ADD, 6 },
	{ "-", O_SUB, 6 }, { "*", O_MUL, 7 }, { "/", O_DIV, 7 }, { "%", O_MOD, 7 },
};

static void p_bin(struct lex *x, int level)
{
	uint32_t i;

	if (level > 7) {
		p_unary(x);
		return;
	}
	p_bin(x, level + 1);
	for (;;) {
		int hit = -1;
		for (i = 0; i < sizeof bins / sizeof bins[0]; i++)
			if (bins[i].level == level && peek(x, bins[i].s)) {
				/* "|" must not be the start of "||", "<" not of "<<" — the table order puts longer ones first */
				hit = (int)i;
				break;
			}
		if (hit < 0 || x->err)
			return;
		take(x, bins[hit].s);
		p_bin(x, level + 1);
		emit(x, bins[hit].op, 0);
	}
}

static void p_cond(struct lex *x)
{
	p_bin(x, 0);
	if (take(x, "?")) {
		p_cond(x);
		if (!take(x, ":"))
			x->err = 1;
		p_cond(x);
		emit(x, O_TERN, 0);
	}
}

/* one expression up to ',', ':' (enum), end of line or comment; → code offset and length */
static int expr(struct lex *x, uint16_t *code, uint16_t *len)
{
	uint32_t start = pool_n;

	p_cond(x);
	skip(x);
	if (x->err || pool_n == start)
		return 0;
	*code = (uint16_t)start;
	*len = (uint16_t)(pool_n - start);
	return 1;
}

static int scmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

int ch_load(const char *text, uint32_t len, uint32_t *err_line)
{
	struct lex x = { text, text + len, 0 };
	struct ch_chip *c = 0;
	uint32_t line = 0, added = 0, pool0 = pool_n, n0 = n_chips;

	while (x.p < x.end) {
		char kw[12];
		fx v;
		line++;
		x.err = 0;
		word(&x, kw, sizeof kw);
		if (!kw[0]) {
			/* empty line or comment */
		} else if (scmp(kw, "chip")) {
			if (n_chips >= CH_MAX_CHIPS)
				goto fail;
			c = &chips[n_chips++];
			mset(c, 0, sizeof *c);
			skip(&x);
			{                              /* the name: rest of the line */
				uint32_t k = 0;
				while (x.p < x.end && *x.p != '\n' && *x.p != '#') {
					if (k + 1 < sizeof c->name)
						c->name[k++] = *x.p;
					x.p++;
				}
				while (k && is_sp(c->name[k - 1]))
					k--;
				c->name[k] = 0;
			}
			added++;
		} else if (!c) {
			goto fail;
		} else if (scmp(kw, "bus")) {
			char b[8];
			word(&x, b, sizeof b);
			if (scmp(b, "i2c")) c->bus = B_I2C;
			else if (scmp(b, "uart")) { c->bus = B_UART; c->model = M_CMD; }
			else if (scmp(b, "onewire")) { c->bus = B_ONEWIRE; c->model = M_CMD; }
			else if (scmp(b, "spi")) { c->bus = B_SPI; c->model = M_CMD; }
			else if (scmp(b, "tm1637")) { c->bus = B_TM; c->model = M_CMD; }
			else goto fail;
		} else if (scmp(kw, "mode")) {
			if (!number(&x, &v))
				goto fail;
			c->spi_mode = (uint8_t)(v / FX);
		} else if (scmp(kw, "frame")) {
			for (;;) {                         /* bytes, or "any" for a byte that varies (an address) */
				skip(&x);
				if (c->n_hdr < 8 && take(&x, "any")) {
					c->hdr_any |= (uint8_t)(1u << c->n_hdr);
					c->n_hdr++;
				} else if (c->n_hdr < 8 && number(&x, &v)) {
					c->hdr[c->n_hdr++] = (uint8_t)(v / FX);
				} else {
					break;
				}
			}
		} else if (scmp(kw, "length")) {
			char k[6];
			skip(&x);
			if (x.p < x.end && is_dg(*x.p)) {
				if (!number(&x, &v))
					goto fail;
				c->len_kind = 0;
				c->len_fixed = (uint8_t)(v / FX);
			} else {
				word(&x, k, sizeof k);
				c->len_kind = scmp(k, "u8") ? 1 : scmp(k, "be16") ? 2 : scmp(k, "le16") ? 3 : 0;
				if (!c->len_kind || !number(&x, &v))
					goto fail;
				c->len_off = (uint8_t)(v / FX);
				if (!number(&x, &v))
					goto fail;
				c->len_add = (int16_t)(v / FX);
			}
		} else if (scmp(kw, "check")) {
			char k[8];
			word(&x, k, sizeof k);
			c->chk = scmp(k, "sum8") ? K_SUM8 : scmp(k, "sum16be") ? K_SUM16BE : scmp(k, "neg8") ? K_NEG8
			       : scmp(k, "xorahex") ? K_XORAHEX : scmp(k, "crc16mb") ? K_CRC16MB : K_NONE;
			if (c->chk != K_NONE) {
				if (!number(&x, &v)) goto fail;
				c->chk_from = (uint8_t)(v / FX);
				if (!number(&x, &v)) goto fail;
				c->chk_to = (uint8_t)(v / FX);
				if (!number(&x, &v)) goto fail;
				c->chk_at = (uint8_t)(v / FX);
			} else if (!scmp(k, "none")) {
				goto fail;
			}
		} else if (scmp(kw, "tail")) {
			if (!number(&x, &v))
				goto fail;
			c->has_tail = 1;
			c->tail = (uint8_t)(v / FX);
		} else if (scmp(kw, "family")) {
			if (!number(&x, &v))
				goto fail;
			c->family = (uint8_t)(v / FX);
		} else if (scmp(kw, "addr")) {
			while (c->n_addr < 16 && number(&x, &v))
				c->addr[c->n_addr++] = (uint8_t)(v / FX);
		} else if (scmp(kw, "model")) {
			char m[8];
			word(&x, m, sizeof m);
			if (scmp(m, "reg8")) c->model = M_REG8;
			else if (scmp(m, "reg16")) c->model = M_REG16;
			else if (scmp(m, "cmd")) c->model = M_CMD;
			else if (scmp(m, "raw")) c->model = M_RAW;
			else goto fail;
		} else if (scmp(kw, "id")) {
			if (!number(&x, &v))
				goto fail;
			c->id_reg = (uint16_t)(v / FX);
			while (c->n_id < 4 && number(&x, &v))
				c->id_val[c->n_id++] = (uint16_t)(v / FX);
		} else if (scmp(kw, "match")) {
			while (c->n_match < 4 && number(&x, &v))
				c->match[c->n_match++] = (uint8_t)(v / FX);
		} else if (scmp(kw, "uses")) {
			while (c->n_uses < 8 && number(&x, &v))
				c->uses[c->n_uses++] = (uint8_t)(v / FX);
		} else if (scmp(kw, "hook")) {
			char h[10];
			word(&x, h, sizeof h);
			if (scmp(h, "bme280")) c->hook = H_BME280;
			else if (scmp(h, "hd44780")) c->hook = H_HD44780;
			else if (scmp(h, "ssd1306")) c->hook = H_SSD1306;
			else if (scmp(h, "nmea")) c->hook = H_NMEA;
			else if (scmp(h, "max7219")) c->hook = H_MAX7219;
			else if (scmp(h, "tm1637")) c->hook = H_TM1637;
			else if (scmp(h, "hx711")) c->hook = H_HX711;
			else goto fail;
		} else if (scmp(kw, "field") || scmp(kw, "enum")) {
			struct ch_field *f;
			char fmt[6];
			uint32_t e;
			if (c->n_fields >= CH_MAX_FIELDS)
				goto fail;
			f = &c->f[c->n_fields];
			mset(f, 0, sizeof *f);
			word(&x, f->name, sizeof f->name);
			if (scmp(kw, "enum")) {
				f->fmt = F_ENUM;
				if (!expr(&x, &f->code[0], &f->len[0]) || !take(&x, ":"))
					goto fail;
				f->nexpr = 1;
				while (f->n_enum < CH_MAX_ENUM && number(&x, &v)) {
					f->enum_val[f->n_enum] = (int32_t)(v / FX);
					word(&x, f->enum_lbl[f->n_enum], sizeof f->enum_lbl[0]);
					f->n_enum++;
				}
			} else {
				word(&x, f->unit, sizeof f->unit);
				if (scmp(f->unit, "-"))
					f->unit[0] = 0;
				word(&x, fmt, sizeof fmt);
				if (scmp(fmt, "hex")) f->fmt = F_HEX;
				else if (scmp(fmt, "hms")) f->fmt = F_HMS;
				else if (scmp(fmt, "dmy")) f->fmt = F_DMY;
				else if (fmt[0] >= '0' && fmt[0] <= '3' && !fmt[1]) { f->fmt = F_NUM; f->dec = (uint8_t)(fmt[0] - '0'); }
				else goto fail;
				for (e = 0; e < (f->fmt == F_HMS || f->fmt == F_DMY ? 3u : 1u); e++) {
					if (e && !take(&x, ","))
						goto fail;
					if (!expr(&x, &f->code[e], &f->len[e]))
						goto fail;
				}
				f->nexpr = (uint8_t)e;
			}
			c->n_fields++;
		} else {
			goto fail;
		}
		skip(&x);
		if (x.p < x.end && *x.p == '#')
			while (x.p < x.end && *x.p != '\n')
				x.p++;
		if (x.p < x.end && *x.p != '\n')
			goto fail;                         /* something left on the line */
		if (x.p < x.end)
			x.p++;
	}
	return (int)added;
fail:
	if (err_line)
		*err_line = line;
	n_chips = n0;                              /* the whole file is rejected */
	pool_n = pool0;
	return -1;
}

/* ---- devices and the register models ---- */
static int seen(const struct ch_dev *d, uint32_t a) { return a < 512 && d->seen[a >> 3] >> (a & 7) & 1; }

static void store(struct ch_dev *d, uint32_t a, uint8_t v)
{
	if (a >= 512)
		return;
	d->img[a] = v;
	d->seen[a >> 3] |= (uint8_t)(1u << (a & 7));
}

static void touch(struct ch_dev *d, uint32_t r) { d->touched[(r & 255) >> 3] |= (uint8_t)(1u << (r & 7)); }
static int touched(const struct ch_dev *d, uint32_t r) { return d->touched[(r & 255) >> 3] >> (r & 7) & 1; }

static int has_addr(const struct ch_chip *c, uint32_t a)
{
	uint32_t i;
	for (i = 0; i < c->n_addr; i++)
		if (c->addr[i] == a)
			return 1;
	return 0;
}

/* how well chip c explains device d: -1 not this chip, 0.. score (≥ 10: confirmed) */
static int score(const struct ch_dev *d, uint32_t ci)
{
	const struct ch_chip *c = &chips[ci];
	int s = c->hook == H_HD44780 || c->hook == H_SSD1306 ? 0 : 1;   /* a display only when its traffic is seen */
	uint32_t i;

	if (c->bus != B_I2C || d->bus != B_I2C || !has_addr(c, d->addr))
		return -1;
	if (c->n_id) {
		uint32_t a = c->model == M_REG16 ? c->id_reg * 2u : c->id_reg;
		if (seen(d, a) && (c->model != M_REG16 || seen(d, a + 1))) {
			uint32_t v = c->model == M_REG16 ? (uint32_t)(d->img[a] << 8 | d->img[a + 1]) : d->img[a], ok = 0;
			for (i = 0; i < c->n_id; i++)
				ok |= c->id_val[i] == v;
			if (!ok)
				return -1;
			s += 10;
		}
	}
	if (c->n_match && (d->match_hits[ci >> 5] >> (ci & 31) & 1))
		s += 10;
	for (i = 0; i < c->n_uses; i++)
		s += touched(d, c->uses[i]);
	if (c->hook == H_HD44780 && d->lcd_strobes >= 8)
		s += 10;
	if (c->hook == H_SSD1306 && d->ss_data >= 16)
		s += 10;
	return s;
}

static int best_chip(const struct ch_dev *d, int *sure)
{
	uint32_t i;
	int best = -1, bs = -1;

	for (i = 0; i < n_chips; i++) {
		int s = score(d, i);
		if (s > bs) {
			bs = s;
			best = (int)i;
		}
	}
	if (sure)
		*sure = bs >= 10;
	return best;
}

/* HD44780 behind a PCF8574 (the usual backpack: P0 RS, P1 RW, P2 E, P3 backlight, P4..P7 D4..D7), 4-bit mode */
static void lcd_byte(struct ch_dev *d, uint8_t b)
{
	uint8_t prev = d->lcd_prev;

	d->lcd_prev = b;
	if (!((prev & 4) && (prev & ~4) == b))
		return;                                /* data is taken on the falling edge of E: "X | E" then "X" */
	d->lcd_strobes++;
	{
		/* the init sends single nibbles 3, 3, 3, 2 — an even number, so the pairs that follow stay aligned */
		uint8_t nib = prev >> 4, rs = prev & 1, v;
		if (!d->lcd_have_hi) {
			d->lcd_hi = nib;
			d->lcd_have_hi = 1;
			return;
		}
		d->lcd_have_hi = 0;
		v = (uint8_t)(d->lcd_hi << 4 | nib);
		if (rs) {
			/* DDRAM: row 0 at 0x00, row 1 at 0x40, rows 2 / 3 of a 20×4 at 0x14 / 0x54 */
			uint8_t a = d->lcd_cursor & 0x3f, col = a < 0x28 ? a % 0x14 : 0x14;
			d->lcd[d->lcd_cursor & 0x7f] = v;
			if (col + 1 > d->lcd_maxcol)
				d->lcd_maxcol = (uint8_t)(col + 1);
			if (a >= 0x14 && a < 0x28)
				d->lcd_rows4 = 1;
			d->lcd_cursor = (uint8_t)((d->lcd_cursor + 1) & 0x7f);
		} else if (v == 0x01) {
			mset(d->lcd, ' ', sizeof d->lcd);
			d->lcd_cursor = 0;
		} else if ((v & 0xfe) == 0x02) {
			d->lcd_cursor = 0;
		} else if (v & 0x80) {
			d->lcd_cursor = v & 0x7f;
		}
	}
}

/* SSD1306 over I²C: control byte 0x00 commands, 0x40 data, Co bit 0x80 — one command then another control byte */
static void ss_cmd(struct ch_dev *d, uint8_t b)
{
	if (d->ss_argc) {                          /* parameters of the previous command */
		uint8_t k = (uint8_t)(d->ss_arg & 0xff), i = (uint8_t)(d->ss_argc--);
		(void)i;
		if (k == 0x20)
			d->ss_mode = b & 3;
		else if (k == 0x21) {
			if (d->ss_argc) d->ss_c0 = d->ss_col = b & 127; else d->ss_c1 = b & 127;
		} else if (k == 0x22) {
			if (d->ss_argc) d->ss_p0 = d->ss_page = b & 7; else d->ss_p1 = b & 7;
		} else if (k == 0xa8)
			d->ss_mux = b & 63;
		return;
	}
	d->ss_arg = b;
	if (b == 0x20 || b == 0x81 || b == 0x8d || b == 0xa8 || b == 0xd3 || b == 0xd5 || b == 0xd9 || b == 0xda || b == 0xdb)
		d->ss_argc = 1;
	else if (b == 0x21 || b == 0x22 || b == 0xa3)
		d->ss_argc = 2;
	else if (b == 0x26 || b == 0x27)
		d->ss_argc = 6;
	else if (b == 0x29 || b == 0x2a)
		d->ss_argc = 5;
	else if (b >= 0xb0 && b <= 0xb7)
		d->ss_page = b & 7;
	else if (b <= 0x0f)
		d->ss_col = (uint8_t)((d->ss_col & 0xf0) | b);
	else if (b <= 0x1f)
		d->ss_col = (uint8_t)((d->ss_col & 0x0f) | (b & 0x0f) << 4);
}

static void ss_data(struct ch_dev *d, uint8_t b)
{
	d->fb[(d->ss_page & 7) * 128 + (d->ss_col & 127)] = b;
	d->ss_data++;
	if (d->ss_mode == 2) {                     /* page mode */
		d->ss_col = (uint8_t)((d->ss_col + 1) & 127);
	} else if (d->ss_mode == 0) {              /* horizontal */
		if (d->ss_col >= d->ss_c1) {
			d->ss_col = d->ss_c0;
			d->ss_page = d->ss_page >= d->ss_p1 ? d->ss_p0 : (uint8_t)(d->ss_page + 1);
		} else {
			d->ss_col++;
		}
	} else {                                   /* vertical */
		if (d->ss_page >= d->ss_p1) {
			d->ss_page = d->ss_p0;
			d->ss_col = d->ss_col >= d->ss_c1 ? d->ss_c0 : (uint8_t)(d->ss_col + 1);
		} else {
			d->ss_page++;
		}
	}
}

static void ss_write(struct ch_dev *d, const uint8_t *b, uint32_t n)
{
	uint32_t i = 0;

	while (i < n) {
		uint8_t ctl = b[i++];
		if (ctl & 0x40) {                      /* data */
			if (ctl & 0x80) {
				if (i < n) ss_data(d, b[i++]);
				continue;
			}
			while (i < n)
				ss_data(d, b[i++]);
		} else if (ctl & 0x80) {               /* one command, then another control byte */
			if (i < n)
				ss_cmd(d, b[i++]);
		} else {
			if (ctl & 0x3f)
				return;                        /* not a control byte: not an SSD1306 stream */
			while (i < n)
				ss_cmd(d, b[i++]);
		}
	}
}

static struct ch_dev *dev_for(uint32_t addr)
{
	uint32_t i, old = 0;

	for (i = 0; i < CH_MAX_DEV; i++)
		if (devs[i].used && devs[i].addr == addr)
			return &devs[i];
	/* (a new device; the bus follows from the key) */
	for (i = 0; i < CH_MAX_DEV; i++) {
		if (!devs[i].used)
			break;
		if (devs[i].updated < devs[old].updated)
			old = i;
	}
	if (i == CH_MAX_DEV)
		i = old;                               /* full: reuse the oldest */
	mset(&devs[i], 0, sizeof devs[i]);
	devs[i].used = 1;
	devs[i].addr = (uint16_t)addr;
	devs[i].bus = addr >= 0x400 ? B_TM : addr >= 0x300 ? B_SPI : addr >= 0x200 ? B_ONEWIRE : addr >= 0x100 ? B_UART : B_I2C;
	devs[i].chip = -1;
	devs[i].ss_c1 = 127;
	devs[i].ss_p1 = 7;
	devs[i].ss_mux = 63;
	mset(devs[i].lcd, ' ', sizeof devs[i].lcd);
	return &devs[i];
}

/* one I²C transaction: rw = 1 read */
static void feed_tx(uint32_t addr, int rw, const uint8_t *b, uint32_t n, uint32_t now)
{
	struct ch_dev *d = dev_for(addr);
	uint32_t i, model;
	int c;

	d->n_tx++;
	d->updated = now;
	if (!rw) {
		for (i = 0; i < n_chips; i++)          /* typical commands of the candidates */
			if (chips[i].n_match && n >= chips[i].n_match && has_addr(&chips[i], addr)) {
				uint32_t k, ok = 1;
				for (k = 0; k < chips[i].n_match; k++)
					ok &= b[k] == chips[i].match[k];
				if (ok)
					d->match_hits[i >> 5] |= 1u << (i & 31);
			}
		if (n)
			touch(d, b[0]);
		for (i = 0; i < n; i++)
			lcd_byte(d, b[i]);
		if (n)
			ss_write(d, b, n);
	}
	c = best_chip(d, 0);
	d->chip = c;
	model = c >= 0 ? chips[c].model : M_REG8;
	if (model != d->model) {                   /* another register model: start the image over */
		mset(d->img, 0, sizeof d->img);
		mset(d->seen, 0, sizeof d->seen);
		d->model = (uint8_t)model;
	}
	switch (model) {
	case M_REG8:                               /* write [reg, data…] (auto-increment); read continues at the pointer */
		if (!rw) {
			if (!n)
				return;
			d->ptr = b[0];
			for (i = 1; i < n; i++) {
				touch(d, d->ptr);
				store(d, d->ptr, b[i]);
				d->ptr = (uint16_t)((d->ptr + 1) & 0xff);
			}
		} else {
			for (i = 0; i < n; i++) {
				touch(d, d->ptr);
				store(d, d->ptr, b[i]);
				d->ptr = (uint16_t)((d->ptr + 1) & 0xff);
			}
		}
		break;
	case M_REG16:                              /* write [reg] or [reg, hi, lo]; read [hi, lo] of the pointer register */
		if (!rw) {
			if (!n)
				return;
			d->ptr = b[0];
			if (n >= 3) {
				store(d, d->ptr * 2u, b[1]);
				store(d, d->ptr * 2u + 1, b[2]);
			}
		} else if (n >= 2) {
			touch(d, d->ptr);
			store(d, d->ptr * 2u, b[0]);
			store(d, d->ptr * 2u + 1, b[1]);
		}
		break;
	case M_CMD:                                /* write = command; read = the answer, at offset 0 */
		if (!rw) {
			d->n_cmd = (uint8_t)(n > 4 ? 4 : n);
			mcpy(d->cmd, b, d->n_cmd);
		} else {
			for (i = 0; i < n && i < 64; i++)
				store(d, i, b[i]);
		}
		break;
	case M_RAW:                                /* output port: last written byte at 0, input: last read byte at 1 */
		if (!rw && n)
			store(d, 0, b[n - 1]);
		else if (rw && n)
			store(d, 1, b[n - 1]);
		break;
	}
}

void ch_feed_i2c(const struct dec_event *ev, uint32_t n, uint32_t now_ms)
{
	uint8_t buf[256];
	uint32_t i, len = 0, addr = 0, rw = 0, open = 0;

	for (i = 0; i <= n; i++) {
		const struct dec_event *e = i < n ? &ev[i] : 0;
		if (!e || e->kind == EV_I2C_START || e->kind == EV_I2C_RESTART || e->kind == EV_I2C_STOP || e->kind == EV_I2C_ADDR) {
			if (open)
				feed_tx(addr, (int)rw, buf, len, now_ms);
			open = 0;
			if (e && e->kind == EV_I2C_ADDR && !(e->flags & DF_NACK)) {
				open = 1;                      /* a device answered its address */
				addr = e->data;
				rw = e->aux;
				len = 0;
			}
			continue;
		}
		if (open && e->kind == EV_I2C_DATA && len < sizeof buf)
			buf[len++] = (uint8_t)e->data;
	}
}

uint32_t ch_count_bus(uint32_t bus)
{
	uint32_t i, k = 0;
	for (i = 0; i < n_chips; i++)
		k += chips[i].bus == bus;
	return k;
}

/* a recognised frame / transaction of a non-I²C chip: its bytes become the image (offset 0) */
static void put_frame(uint32_t key, uint32_t ci, const uint8_t *b, uint32_t n, uint32_t now)
{
	struct ch_dev *d = dev_for(key);
	uint32_t i;

	d->chip = (int)ci;
	d->model = M_CMD;
	d->n_tx++;
	d->updated = now;
	for (i = 0; i < n && i < 64; i++)
		store(d, i, b[i]);
}

/* ---- NMEA (GPS): "$xxGGA,…*hh" and "$xxRMC,…*hh" lines with a valid XOR checksum ---- */
/* decimal "123.4567" → value × 10^dec (rounded down); *ok = digits seen */
static int64_t nm_num(const uint8_t *p, uint32_t n, uint32_t dec, int *ok)
{
	int64_t v = 0;
	uint32_t i = 0, frac = 0, neg = 0, dot = 0, any = 0;

	if (n && p[0] == '-') {
		neg = 1;
		i = 1;
	}
	for (; i < n; i++) {
		if (p[i] == '.') {
			dot = 1;
			continue;
		}
		if (p[i] < '0' || p[i] > '9')
			break;
		any = 1;
		if (dot) {
			if (frac >= dec)
				continue;
			frac++;
		}
		v = v * 10 + (p[i] - '0');
	}
	while (frac++ < dec)
		v *= 10;
	*ok = (int)any;
	return neg ? -v : v;
}

/* NMEA angle ddmm.mmmm / dddmm.mmmm → micro-degrees */
static int32_t nm_angle(const uint8_t *p, uint32_t n, int *ok)
{
	int64_t v = nm_num(p, n, 6, ok);          /* ddmm.mmmmmm × 1e6 */
	int64_t deg = v / 100000000, min_e6 = v % 100000000;
	return (int32_t)(deg * 1000000 + min_e6 / 60);
}

static void nmea_line(struct ch_dev *d, const uint8_t *s, uint32_t n)
{
	const uint8_t *f[16];
	uint32_t fl[16], nf = 0, i, start = 0;
	int ok;

	for (i = 0; i <= n && nf < 16; i++)
		if (i == n || s[i] == ',') {
			f[nf] = s + start;
			fl[nf++] = i - start;
			start = i + 1;
		}
	if (nf < 1 || fl[0] < 5)
		return;
	if (s[2] == 'G' && s[3] == 'G' && s[4] == 'A' && nf >= 10) {          /* xxGGA,time,lat,N,lon,E,fix,sats,hdop,alt,M */
		d->utc = (uint32_t)nm_num(f[1], fl[1], 0, &ok);
		d->lat_e6 = nm_angle(f[2], fl[2], &ok) * (fl[3] && f[3][0] == 'S' ? -1 : 1);
		d->lon_e6 = nm_angle(f[4], fl[4], &ok) * (fl[5] && f[5][0] == 'W' ? -1 : 1);
		d->fix = (uint8_t)nm_num(f[6], fl[6], 0, &ok);
		d->sats = (uint8_t)nm_num(f[7], fl[7], 0, &ok);
		d->hdop_x10 = (int32_t)nm_num(f[8], fl[8], 1, &ok);
		d->alt_dm = (int32_t)nm_num(f[9], fl[9], 1, &ok);
		d->nmea_bits |= 1;
	} else if (s[2] == 'R' && s[3] == 'M' && s[4] == 'C' && nf >= 10) {   /* xxRMC,time,A/V,lat,N,lon,E,kn,course,date */
		d->utc = (uint32_t)nm_num(f[1], fl[1], 0, &ok);
		d->rmc_ok = fl[2] && f[2][0] == 'A';
		d->lat_e6 = nm_angle(f[3], fl[3], &ok) * (fl[4] && f[4][0] == 'S' ? -1 : 1);
		d->lon_e6 = nm_angle(f[5], fl[5], &ok) * (fl[6] && f[6][0] == 'W' ? -1 : 1);
		d->speed_kn100 = (int32_t)nm_num(f[7], fl[7], 2, &ok);
		d->course_x10 = (int32_t)nm_num(f[8], fl[8], 1, &ok);
		d->date = (uint32_t)nm_num(f[9], fl[9], 0, &ok);
		d->nmea_bits |= 2;
	}
}

static void nmea_feed(uint32_t key, uint32_t ci, const uint8_t *b, uint32_t m, uint32_t now)
{
	uint32_t i, j;

	for (i = 0; i < m; i++) {
		uint32_t x = 0, star = 0;
		if (b[i] != '$')
			continue;
		for (j = i + 1; j < m && j - i < 90 && b[j] != '*' && b[j] != '$' && b[j] != '\n'; j++)
			x ^= b[j];
		if (j + 2 >= m || b[j] != '*')
			continue;
		star = j;
		{
			uint32_t hv = 0, k, bad = 0;
			for (k = 1; k <= 2; k++) {
				uint32_t ch = b[star + k], d4 = 0;
				if (ch >= '0' && ch <= '9')
					d4 = ch - '0';
				else if (ch >= 'A' && ch <= 'F')
					d4 = ch - 'A' + 10;
				else
					bad = 1;
				hv = hv << 4 | d4;
			}
			if (bad || hv != x)
				continue;                      /* checksum: not this sentence */
		}
		{
			struct ch_dev *d = dev_for(key);
			d->chip = (int)ci;
			d->model = M_CMD;
			d->n_tx++;
			d->updated = now;
			nmea_line(d, b + i + 1, star - i - 1);
		}
		i = star;
	}
}

/* ---- SPI devices (MAX7219, HX711): the bytes of each frame (dec_spi aux = frame | short-byte bits << 24) ---- */
static void spi_frame(uint32_t ci, const uint8_t *b, uint32_t nfull, uint32_t extra_bits, uint32_t now)
{
	const struct ch_chip *c = &chips[ci];
	struct ch_dev *d;
	uint32_t k, nd;

	if (c->hook == H_MAX7219) {               /* 16-bit words: register (low nibble of the first byte), data; a chain of n */
		if (nfull < 2 || (nfull & 1) || extra_bits)
			return;
		nd = nfull / 2 > 4 ? 4 : nfull / 2;
		d = dev_for(0x300 | ci);
		for (k = 0; k < nd; k++) {             /* the first word shifted in ends up in the last device of the chain */
			uint32_t dev_i = nd - 1 - k, reg = b[2 * k] & 15;
			store(d, dev_i * 16 + reg, b[2 * k + 1]);
		}
		if (nd > d->n_chain)
			d->n_chain = (uint8_t)nd;
	} else if (c->hook == H_HX711) {          /* 24 bits two's complement, then 1–3 pulses: gain 128 A / 32 B / 64 A */
		if (nfull != 3 || !extra_bits || extra_bits > 3)
			return;
		d = dev_for(0x300 | ci);
		store(d, 0, b[0]);
		store(d, 1, b[1]);
		store(d, 2, b[2]);
		store(d, 3, (uint8_t)extra_bits);
	} else {
		return;
	}
	d->chip = (int)ci;
	d->model = M_CMD;
	d->n_tx++;
	d->updated = now;
}

void ch_feed_spi(const struct dec_event *ev, uint32_t n, uint32_t mode, uint32_t now_ms)
{
	uint8_t b[64];
	uint32_t i, ci, nb = 0, extra = 0, frame = 0xffffffffu;

	for (i = 0; i <= n; i++) {
		const struct dec_event *e = i < n ? &ev[i] : 0;
		uint32_t fr = e ? (e->aux & 0xffffff) : 0xfffffffeu;
		if (e && e->kind != EV_SPI_BYTE)
			continue;
		if (fr != frame) {
			if (frame != 0xffffffffu && nb)
				for (ci = 0; ci < n_chips; ci++)
					if (chips[ci].bus == B_SPI && chips[ci].spi_mode == mode)
						spi_frame(ci, b, nb, extra, now_ms);
			frame = fr;
			nb = extra = 0;
		}
		if (!e)
			break;
		if (e->aux >> 24)
			extra = e->aux >> 24;              /* the short last byte */
		else if (nb < sizeof b && !extra)
			b[nb++] = (uint8_t)e->data;
	}
}

/* ---- TM1637: START, command, [data], STOP ---- */
void ch_feed_tm(const struct dec_event *ev, uint32_t n, uint32_t now_ms)
{
	uint8_t b[16];
	uint32_t i, ci, nb = 0;

	for (ci = 0; ci < n_chips && !(chips[ci].bus == B_TM && chips[ci].hook == H_TM1637); ci++)
		;
	if (ci == n_chips)
		return;
	for (i = 0; i <= n; i++) {
		const struct dec_event *e = i < n ? &ev[i] : 0;
		if (!e || e->kind == EV_I2C_START || e->kind == EV_I2C_STOP) {
			if (nb) {
				struct ch_dev *d = dev_for(0x400 | ci);
				uint32_t k;
				d->chip = (int)ci;
				d->model = M_CMD;
				d->n_tx++;
				d->updated = now_ms;
				if ((b[0] & 0xc0) == 0xc0) {   /* address command: digits from that address (auto increment) */
					for (k = 1; k < nb && (b[0] & 7) + k - 1 < 6; k++)
						store(d, (b[0] & 7) + k - 1, b[k]);
				} else if ((b[0] & 0xc0) == 0x80) {   /* display control: on (bit 3), brightness 0..7 */
					store(d, 8, (uint8_t)(b[0] >> 3 & 1));
					store(d, 9, (uint8_t)(b[0] & 7));
				}
			}
			nb = 0;
			continue;
		}
		if (e->kind == EV_TM_BYTE && nb < sizeof b)
			b[nb++] = (uint8_t)e->data;
	}
}

/* UART: frames of the described chips in the byte stream of one line (header, length, checksum) */
void ch_feed_uart(const struct dec_event *ev, uint32_t n, uint32_t line_no, uint32_t now_ms)
{
	static uint8_t buf[4096];
	uint32_t i, m = 0, ci;

	for (i = 0; i < n && m < sizeof buf; i++)
		if (ev[i].kind == EV_UART_BYTE && ev[i].line == line_no && !ev[i].flags)
			buf[m++] = (uint8_t)ev[i].data;
	for (ci = 0; ci < n_chips; ci++) {
		const struct ch_chip *c = &chips[ci];
		if (c->bus == B_UART && c->hook == H_NMEA) {
			nmea_feed(0x100 | (line_no & 1) << 7 | (ci & 0x7f), ci, buf, m, now_ms);
			continue;
		}
		if (c->bus != B_UART || !c->n_hdr)
			continue;
		for (i = 0; i + c->n_hdr <= m;) {
			uint32_t k, len, ok = 1, sum = 0;
			for (k = 0; k < c->n_hdr && ok; k++)
				ok = (c->hdr_any >> k & 1) || buf[i + k] == c->hdr[k];
			if (!ok) {
				i++;
				continue;
			}
			if (!c->len_kind) {
				len = c->len_fixed;
			} else {
				uint32_t o = i + c->len_off;
				if (o + (c->len_kind == 1 ? 1u : 2u) > m)
					break;
				len = c->len_kind == 1 ? buf[o] : c->len_kind == 2 ? (uint32_t)(buf[o] << 8 | buf[o + 1])
				                                                   : (uint32_t)(buf[o] | buf[o + 1] << 8);
				len = (uint32_t)((int32_t)len + c->len_add);
			}
			if (len < c->n_hdr || len > 64 || i + len > m)
				break;                         /* too long for the image, or cut by the end of the record */
			if (c->has_tail && buf[i + len - 1] != c->tail)
				ok = 0;
			if (ok && c->chk == K_XORAHEX && c->chk_to <= len && c->chk_at + 2u <= len) {
				uint32_t x = 0, bad = 0;
				for (k = c->chk_from; k <= c->chk_at; k += 2) {      /* pairs from FROM; the one at AT is the XOR */
					uint32_t j, v2 = 0;
					for (j = 0; j < 2; j++) {
						uint32_t ch = buf[i + k + j], d4 = 0;
						if (ch >= '0' && ch <= '9')
							d4 = ch - '0';
						else if (ch >= 'A' && ch <= 'F')
							d4 = ch - 'A' + 10;
						else
							bad = 1;
						v2 = v2 << 4 | d4;
					}
					if (k == c->chk_at)
						ok = !bad && v2 == x;
					else
						x ^= v2;
				}
			} else if (ok && c->chk == K_CRC16MB && c->chk_to <= len && c->chk_at + 2u <= len) {
				uint32_t crc = 0xffff, b;
				for (k = c->chk_from; k < c->chk_to; k++) {
					crc ^= buf[i + k];
					for (b = 0; b < 8; b++)
						crc = crc & 1 ? crc >> 1 ^ 0xa001 : crc >> 1;
				}
				ok = crc == (uint32_t)(buf[i + c->chk_at] | buf[i + c->chk_at + 1] << 8);
			} else if (ok && c->chk != K_NONE && c->chk_to <= len && c->chk_at + (c->chk == K_SUM16BE ? 2u : 1u) <= len) {
				for (k = c->chk_from; k < c->chk_to; k++)
					sum += buf[i + k];
				if (c->chk == K_SUM8) ok = (sum & 0xff) == buf[i + c->chk_at];
				else if (c->chk == K_NEG8) ok = ((0x100 - (sum & 0xff)) & 0xff) == buf[i + c->chk_at];
				else ok = (sum & 0xffff) == (uint32_t)(buf[i + c->chk_at] << 8 | buf[i + c->chk_at + 1]);
			}
			if (ok) {
				put_frame(0x100 | (line_no & 1) << 7 | (ci & 0x7f), ci, buf + i, len, now_ms);
				i += len;
			} else {
				i++;
			}
		}
	}
}

/* 1-Wire: reset, ROM command (Skip 0xCC / Match 0x55 + ROM / Read ROM 0x33), function and its data */
static void ow_tx(const uint8_t *b, uint32_t n, uint32_t now)
{
	uint32_t ci, fam = 0, fn_at, have_rom = 0;

	if (!n)
		return;
	if (b[0] == 0x33) {                        /* Read ROM: family code + serial + CRC */
		fam = n > 1 ? b[1] : 0;
		have_rom = 1;
		fn_at = 9;
	} else if (b[0] == 0x55) {
		fam = n > 1 ? b[1] : 0;
		have_rom = 1;
		fn_at = 9;
	} else if (b[0] == 0xcc) {
		fn_at = 1;
	} else {
		return;
	}
	for (ci = 0; ci < n_chips; ci++) {
		const struct ch_chip *c = &chips[ci];
		uint32_t ok;
		if (c->bus != B_ONEWIRE)
			continue;
		ok = have_rom ? c->family == fam : (n > fn_at && c->n_match && b[fn_at] == c->match[0]);
		if (!ok)
			continue;
		if (n > fn_at + 1 && c->n_match && b[fn_at] == c->match[0])
			put_frame(0x200 | c->family, ci, b + fn_at + 1, n - fn_at - 1, now);   /* the function's data */
		else if (have_rom) {
			struct ch_dev *d = dev_for(0x200 | c->family);   /* only the ROM seen: the device is there */
			d->chip = (int)ci;
			d->model = M_CMD;
			d->n_tx++;
			d->updated = now;
		}
		return;
	}
}

void ch_feed_onewire(const struct dec_event *ev, uint32_t n, uint32_t now_ms)
{
	uint8_t buf[64];
	uint32_t i, len = 0, open = 0;

	for (i = 0; i <= n; i++) {
		const struct dec_event *e = i < n ? &ev[i] : 0;
		if (!e || e->kind == EV_OW_RESET) {
			if (open)
				ow_tx(buf, len, now_ms);
			open = e != 0;
			len = 0;
			continue;
		}
		if (open && e->kind == EV_OW_BYTE) {
			if ((e->flags & (DF_CUT | DF_CHECK)) || len >= sizeof buf)
				open = 0;                      /* a cut byte or a bad CRC: not this transaction */
			else
				buf[len++] = (uint8_t)e->data;
		}
	}
}

/* ---- hooks: values that need code ---- */
static int32_t bme_s16(const struct ch_dev *d, uint32_t a) { return (int16_t)(d->img[a] | d->img[a + 1] << 8); }
static uint32_t bme_u16(const struct ch_dev *d, uint32_t a) { return (uint32_t)(d->img[a] | d->img[a + 1] << 8); }

static int seen_range(const struct ch_dev *d, uint32_t a, uint32_t n)
{
	while (n--)
		if (!seen(d, a++))
			return 0;
	return 1;
}

/* Bosch BME280 / BMP280 compensation (datasheet BST-BME280-DS002 §4.2.3, integer version) → h(0) T, h(1) P hPa, h(2) RH % */
static fx hook_bme280(const struct ch_dev *d, uint32_t idx, int *missing)
{
	int32_t adc_T, var1, var2, t_fine, T;

	if (!seen_range(d, 0x88, 24) || !seen_range(d, 0xfa, 3)) {
		*missing = 2;                          /* 2: calibration not captured */
		return 0;
	}
	adc_T = (int32_t)(d->img[0xfa] << 12 | d->img[0xfb] << 4 | d->img[0xfc] >> 4);
	var1 = ((((adc_T >> 3) - ((int32_t)bme_u16(d, 0x88) << 1))) * bme_s16(d, 0x8a)) >> 11;
	var2 = (((((adc_T >> 4) - (int32_t)bme_u16(d, 0x88)) * ((adc_T >> 4) - (int32_t)bme_u16(d, 0x88))) >> 12) *
	        bme_s16(d, 0x8c)) >> 14;
	t_fine = var1 + var2;
	T = (t_fine * 5 + 128) >> 8;               /* 0.01 °C */
	if (idx == 0)
		return (fx)T * 10;
	if (idx == 1) {
		int64_t v1, v2, p;
		int32_t adc_P;
		if (!seen_range(d, 0xf7, 3)) {
			*missing = 1;
			return 0;
		}
		adc_P = (int32_t)(d->img[0xf7] << 12 | d->img[0xf8] << 4 | d->img[0xf9] >> 4);
		/* dig_P1 0x8E (unsigned), P2..P9 at 0x90, 0x92, … 0x9E */
		v1 = (int64_t)t_fine - 128000;
		v2 = v1 * v1 * bme_s16(d, 0x98);
		v2 = v2 + ((v1 * bme_s16(d, 0x96)) << 17);
		v2 = v2 + ((int64_t)bme_s16(d, 0x94) << 35);
		v1 = ((v1 * v1 * bme_s16(d, 0x92)) >> 8) + ((v1 * bme_s16(d, 0x90)) << 12);
		v1 = (((((int64_t)1) << 47) + v1)) * (int64_t)bme_u16(d, 0x8e) >> 33;
		if (!v1) {
			*missing = 1;
			return 0;
		}
		p = 1048576 - adc_P;
		p = (((p << 31) - v2) * 3125) / v1;
		v1 = ((int64_t)bme_s16(d, 0x9e) * (p >> 13) * (p >> 13)) >> 25;
		v2 = ((int64_t)bme_s16(d, 0x9c) * p) >> 19;
		p = ((p + v1 + v2) >> 8) + ((int64_t)bme_s16(d, 0x9a) << 4);   /* Pa × 256 */
		return p * FX / 25600;                 /* hPa */
	}
	{
		int32_t adc_H, h1, h2, h3, h4, h5, h6, v;
		if (!seen(d, 0xa1) || !seen_range(d, 0xe1, 7)) {
			*missing = 2;
			return 0;
		}
		if (!seen_range(d, 0xfd, 2)) {
			*missing = 1;
			return 0;
		}
		adc_H = d->img[0xfd] << 8 | d->img[0xfe];
		h1 = d->img[0xa1];
		h2 = bme_s16(d, 0xe1);
		h3 = d->img[0xe3];
		h4 = (int8_t)d->img[0xe4] * 16 | (d->img[0xe5] & 0x0f);
		h5 = (int8_t)d->img[0xe6] * 16 | d->img[0xe5] >> 4;
		h6 = (int8_t)d->img[0xe7];
		v = t_fine - 76800;
		v = (((((adc_H << 14) - (h4 << 20) - (h5 * v)) + 16384) >> 15) *
		     (((((((v * h6) >> 10) * (((v * h3) >> 11) + 32768)) >> 10) + 2097152) * h2 + 8192) >> 14));
		v = v - (((((v >> 15) * (v >> 15)) >> 7) * h1) >> 4);
		v = v < 0 ? 0 : v > 419430400 ? 419430400 : v;
		return (fx)(v >> 12) * FX / 1024;      /* %RH */
	}
}

/* ---- evaluation ---- */
static int byte_at(const struct ch_dev *d, int64_t a, int *missing)
{
	if (a >= 0 && seen(d, (uint32_t)a))
		return d->img[a];
	*missing |= 1;
	return 0;
}

static fx eval(const struct ch_dev *d, const struct ch_chip *c, uint32_t code, uint32_t len, int *missing)
{
	fx st[16];
	uint32_t sp = 0, i;

#define POP()   (sp ? st[--sp] : 0)
#define PUSH(v) do { if (sp < 16) st[sp++] = (v); } while (0)
#define BYTE(a) byte_at(d, (a), missing)
	for (i = 0; i < len; i++) {
		const struct ch_op *o = &pool[code + i];
		fx b, a, r = 0;
		int64_t ai;
		switch (o->op) {
		case O_NUM: PUSH(o->v); continue;
		case O_NEG: a = POP(); PUSH(-a); continue;
		case O_NOT: a = POP(); PUSH((fx)(~(a / FX)) * FX); continue;
		case O_LNOT: a = POP(); PUSH(a ? 0 : FX); continue;
		case O_TERN: b = POP(); a = POP(); r = POP(); PUSH(r ? a : b); continue;
		case O_U8: case O_S8: case O_U16: case O_S16: case O_U16LE: case O_S16LE: case O_U24: case O_U32:
		case O_REG: case O_SREG: case O_BCD: case O_POW2: case O_H:
			ai = POP() / FX;
			switch (o->op) {
			case O_U8: r = BYTE(ai); break;
			case O_S8: r = (int8_t)BYTE(ai); break;
			case O_U16: r = BYTE(ai) << 8 | BYTE(ai + 1); break;
			case O_S16: r = (int16_t)(BYTE(ai) << 8 | BYTE(ai + 1)); break;
			case O_U16LE: r = BYTE(ai) | BYTE(ai + 1) << 8; break;
			case O_S16LE: r = (int16_t)(BYTE(ai) | BYTE(ai + 1) << 8); break;
			case O_U24: r = (fx)BYTE(ai) << 16 | BYTE(ai + 1) << 8 | BYTE(ai + 2); break;
			case O_U32: r = (fx)BYTE(ai) << 24 | (fx)BYTE(ai + 1) << 16 | BYTE(ai + 2) << 8 | BYTE(ai + 3); break;
			case O_REG: r = BYTE(ai * 2) << 8 | BYTE(ai * 2 + 1); break;
			case O_SREG: r = (int16_t)(BYTE(ai * 2) << 8 | BYTE(ai * 2 + 1)); break;
			case O_BCD: r = (ai >> 4 & 15) * 10 + (ai & 15); break;
			case O_POW2: r = ai >= 0 && ai < 40 ? (fx)1 << ai : 0; break;
			case O_H: {
				int m = 0;
				fx v = c->hook == H_BME280 ? hook_bme280(d, (uint32_t)ai, &m) : 0;
				if (m)
					*missing |= m;
				PUSH(v);
				continue;
			}
			}
			PUSH(r * FX);
			continue;
		case O_BITS: {
			int64_t n = POP() / FX, lo = POP() / FX, v = POP() / FX;
			PUSH(n > 0 && n < 40 ? ((v >> lo) & (((int64_t)1 << n) - 1)) * FX : 0);
			continue;
		}
		case O_AHEX: {                         /* n ASCII hex digits at an offset (RDM6300) */
			int64_t nd = POP() / FX, a0 = POP() / FX, k;
			fx v = 0;
			for (k = 0; k < nd && k < 15; k++) {
				int ch = byte_at(d, a0 + k, missing);
				v = v * 16 + (ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
				                                    : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : 0);
			}
			PUSH(v * FX);
			continue;
		}
		case O_U8D: {
			fx def = POP();
			ai = POP() / FX;
			PUSH(seen(d, (uint32_t)ai) ? (fx)d->img[ai] * FX : def);
			continue;
		}
		}
		b = POP();
		a = POP();
		switch (o->op) {
		case O_ADD: r = a + b; break;
		case O_SUB: r = a - b; break;
		case O_MUL: r = a * b / FX; break;
		case O_DIV: r = b ? a * FX / b : 0; break;
		case O_MOD: r = b / FX ? (a / FX % (b / FX)) * FX : 0; break;
		case O_SHL: r = (a / FX << (b / FX)) * FX; break;
		case O_SHR: r = (a / FX >> (b / FX)) * FX; break;
		case O_AND: r = (a / FX & b / FX) * FX; break;
		case O_OR: r = (a / FX | b / FX) * FX; break;
		case O_XOR: r = (a / FX ^ b / FX) * FX; break;
		case O_EQ: r = a == b ? FX : 0; break;
		case O_NE: r = a != b ? FX : 0; break;
		case O_LT: r = a < b ? FX : 0; break;
		case O_GT: r = a > b ? FX : 0; break;
		case O_LE: r = a <= b ? FX : 0; break;
		case O_GE: r = a >= b ? FX : 0; break;
		}
		PUSH(r);
	}
#undef POP
#undef PUSH
#undef BYTE
	return sp ? st[sp - 1] : 0;
}

/* ---- text ---- */
static char *s_put(char *p, char *end, const char *s) { while (*s && p < end) *p++ = *s++; return p; }

static char *s_dec(char *p, char *end, uint64_t v, uint32_t min_digits)
{
	char t[24];
	uint32_t k = 0;

	do
		t[k++] = (char)('0' + v % 10);
	while ((v /= 10) || k < min_digits);
	while (k && p < end)
		*p++ = t[--k];
	return p;
}

static char *s_fx(char *p, char *end, fx v, uint32_t dec)
{
	static const uint32_t div[4] = { 1000, 100, 10, 1 };
	uint64_t a;

	if (v < 0 && p < end) {
		*p++ = '-';
		v = -v;
	}
	a = ((uint64_t)v + div[dec] / 2) / div[dec];   /* rounded to `dec` digits */
	if (!dec)
		return s_dec(p, end, a, 1);
	p = s_dec(p, end, a / (FX / div[dec]), 1);
	if (p < end)
		*p++ = '.';
	return s_dec(p, end, a % (FX / div[dec]), dec);
}

static void field_text(const struct ch_dev *d, const struct ch_chip *c, const struct ch_field *f, char *out, uint32_t n)
{
	char *p = out, *end = out + n - 1;
	int missing = 0;
	fx v[3];
	uint32_t e;

	for (e = 0; e < f->nexpr; e++)
		v[e] = eval(d, c, f->code[e], f->len[e], &missing);
	p = s_put(p, end, f->name);
	p = s_put(p, end, " ");
	if (missing) {
		p = s_put(p, end, missing & 2 ? "(calibration not captured)" : "-");
		*p = 0;
		return;
	}
	switch (f->fmt) {
	case F_NUM:
		p = s_fx(p, end, v[0], f->dec);
		break;
	case F_HEX: {
		uint64_t x = (uint64_t)(v[0] / FX);
		uint32_t digits = x > 0xffffffffffull ? 12 : x > 0xffffffffu ? 10 : x > 0xffffff ? 8 : x > 0xffff ? 6 : x > 0xff ? 4 : 2;
		p = s_put(p, end, "0x");
		while (digits-- && p < end)
			*p++ = "0123456789ABCDEF"[x >> (4 * digits) & 15];
		break;
	}
	case F_HMS:
	case F_DMY:
		for (e = 0; e < 3; e++) {
			if (e && p < end)
				*p++ = f->fmt == F_HMS ? ':' : '.';
			if (f->fmt == F_DMY && e == 2)
				p = s_put(p, end, "20");
			p = s_dec(p, end, (uint64_t)(v[e] / FX), 2);
		}
		break;
	case F_ENUM: {
		int64_t x = v[0] / FX;
		for (e = 0; e < f->n_enum && f->enum_val[e] != x; e++)
			;
		p = e < f->n_enum ? s_put(p, end, f->enum_lbl[e]) : s_dec(p, end, (uint64_t)x, 1);
		break;
	}
	}
	if (f->unit[0]) {
		p = s_put(p, end, " ");
		p = s_put(p, end, f->unit);
	}
	*p = 0;
}

/* 7-segment pattern (gfedcba) → character, for TM1637 */
static char seg7(uint8_t v)
{
	static const uint8_t pat[] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f, 0x77, 0x7c, 0x39, 0x5e, 0x79, 0x71,
	                               0x40, 0x00, 0x76, 0x38, 0x73, 0x3e, 0x5c, 0x54, 0x63, 0x08 };
	static const char ch[] = "0123456789AbCdEF- HLPUonoa_";
	uint32_t i;
	v &= 0x7f;
	for (i = 0; i < sizeof pat; i++)
		if (pat[i] == v)
			return ch[i];
	return '?';
}

static char *s_e6(char *p, char *end, int32_t v)
{
	uint32_t a = (uint32_t)(v < 0 ? -v : v);
	p = s_dec(p, end, a / 1000000, 1);
	if (p < end)
		*p++ = '.';
	return s_dec(p, end, a % 1000000, 6);
}

static void hook_card(const struct ch_dev *d, const struct ch_chip *c, struct ch_card *o)
{
	char *p, *end;
	uint32_t j;

#define ITEM() (p = o->item[o->n_items], end = p + sizeof o->item[0] - 1)
#define DONE() (*p = 0, o->n_items++)
	o->kind = CK_FIELDS;
	if (c->hook == H_NMEA) {
		static const char *const fixn[] = { "none", "GPS", "DGPS", "PPS", "RTK", "float RTK", "estimated" };
		if (d->nmea_bits & 1) {
			ITEM();
			p = s_put(p, end, "fix ");
			p = s_put(p, end, d->fix < 7 ? fixn[d->fix] : "?");
			DONE();
			ITEM();
			p = s_put(p, end, "sats ");
			p = s_dec(p, end, d->sats, 1);
			DONE();
		} else if (d->nmea_bits & 2) {
			ITEM();
			p = s_put(p, end, d->rmc_ok ? "status valid" : "status no fix");
			DONE();
		}
		ITEM();
		p = s_put(p, end, "lat ");
		p = s_e6(p, end, d->lat_e6);
		p = s_put(p, end, d->lat_e6 < 0 ? " S" : " N");
		DONE();
		ITEM();
		p = s_put(p, end, "lon ");
		p = s_e6(p, end, d->lon_e6);
		p = s_put(p, end, d->lon_e6 < 0 ? " W" : " E");
		DONE();
		ITEM();
		p = s_put(p, end, "time ");
		p = s_dec(p, end, d->utc / 10000, 2);
		p = s_put(p, end, ":");
		p = s_dec(p, end, d->utc / 100 % 100, 2);
		p = s_put(p, end, ":");
		p = s_dec(p, end, d->utc % 100, 2);
		p = s_put(p, end, " UTC");
		DONE();
		if (d->nmea_bits & 1) {
			ITEM();
			p = s_put(p, end, "alt ");
			p = s_fx(p, end, (fx)d->alt_dm * 100, 1);
			p = s_put(p, end, " m");
			DONE();
			ITEM();
			p = s_put(p, end, "hdop ");
			p = s_fx(p, end, (fx)d->hdop_x10 * 100, 1);
			DONE();
		}
		if (d->nmea_bits & 2) {
			ITEM();
			p = s_put(p, end, "date ");
			p = s_dec(p, end, d->date / 10000, 2);
			p = s_put(p, end, ".");
			p = s_dec(p, end, d->date / 100 % 100, 2);
			p = s_put(p, end, ".20");
			p = s_dec(p, end, d->date % 100, 2);
			DONE();
			ITEM();
			p = s_put(p, end, "speed ");
			p = s_fx(p, end, (fx)d->speed_kn100 * 1852 / 100, 1);     /* knots × 1.852 = km/h */
			p = s_put(p, end, " km/h");
			DONE();
			ITEM();
			p = s_put(p, end, "course ");
			p = s_fx(p, end, (fx)d->course_x10 * 100, 1);
			DONE();
		}
	} else if (c->hook == H_MAX7219) {
		uint32_t k, nd = d->n_chain ? d->n_chain : 1, decode = seen(d, 9) ? d->img[9] : 0, as_text = decode != 0;
		if (!decode) {                         /* no decode: 7-segment digits sent raw (LedControl) or an LED matrix — text
		                                          when every digit reads as a known 7-segment character */
			as_text = 1;
			for (k = 0; k < nd; k++)
				for (j = 1; j <= 8; j++) {
					uint8_t v = d->img[k * 16 + j];
					if (seen(d, k * 16 + j) && seg7((uint8_t)((v & 0x40 ? 1 : 0) | (v & 0x20 ? 2 : 0) | (v & 0x10 ? 4 : 0) |
					    (v & 8 ? 8 : 0) | (v & 4 ? 16 : 0) | (v & 2 ? 32 : 0) | (v & 1 ? 64 : 0))) == '?')
						as_text = 0;
				}
		}
		if (as_text) {                         /* digits, digit 8 on the left; code B where decode is on */
			static const char codeb[] = "0123456789-EHLP ";
			o->kind = CK_TEXT;
			p = o->item[0];
			end = p + sizeof o->item[0] - 1;
			for (k = 0; k < nd; k++)
				for (j = 8; j >= 1; j--) {
					uint8_t v = d->img[k * 16 + j];
					if (!seen(d, k * 16 + j))
						v = (decode >> (j - 1) & 1) ? 15 : 0;
					if (p < end)
						*p++ = (decode >> (j - 1) & 1) ? codeb[v & 15] : seg7((uint8_t)(
						       (v & 0x40 ? 1 : 0) | (v & 0x20 ? 2 : 0) | (v & 0x10 ? 4 : 0) | (v & 8 ? 8 : 0) |
						       (v & 4 ? 16 : 0) | (v & 2 ? 32 : 0) | (v & 1 ? 64 : 0)));       /* no decode: DP a b c d e f g */
					if ((v & 0x80) && p < end)
						*p++ = '.';
				}
			*p = 0;
			o->rows = 1;
			for (o->cols = 0; o->item[0][o->cols]; o->cols++)
				;
			o->n_items = 1;
		} else {                               /* LED matrix 8×8 per device: row r = digit register r, bit 7 = left */
			uint8_t *fb = ((struct ch_dev *)d)->fb;
			for (j = 0; j < 128; j++)
				fb[j] = 0;
			for (k = 0; k < nd && k < 16; k++) {
				uint32_t r, col;
				for (r = 1; r <= 8; r++)
					for (col = 0; col < 8; col++)
						if (d->img[k * 16 + r] >> (7 - col) & 1)
							fb[k * 8 + col] |= (uint8_t)(1u << (r - 1));
			}
			o->kind = CK_BITMAP;
			o->bitmap = fb;
			o->height = 8;
		}
	} else if (c->hook == H_TM1637) {
		uint32_t nd = seen(d, 4) || seen(d, 5) ? 6 : 4;
		o->kind = CK_TEXT;
		p = o->item[0];
		end = p + sizeof o->item[0] - 1;
		for (j = 0; j < nd; j++) {
			if (p < end)
				*p++ = seen(d, j) ? seg7(d->img[j]) : ' ';
			if (j == 1 && (d->img[1] & 0x80) && p < end)
				*p++ = ':';                    /* the colon of clock modules is the DP of digit 2 */
		}
		if (seen(d, 8) && !d->img[8])
			p = s_put(p, end, "  (off)");
		else if (seen(d, 9)) {
			p = s_put(p, end, "  br ");
			p = s_dec(p, end, d->img[9], 1);
		}
		*p = 0;
		o->rows = 1;
		for (o->cols = 0; o->item[0][o->cols]; o->cols++)
			;
		o->n_items = 1;
	} else if (c->hook == H_HX711) {
		int32_t raw = (int32_t)((uint32_t)d->img[0] << 24 | (uint32_t)d->img[1] << 16 | (uint32_t)d->img[2] << 8) >> 8;
		ITEM();
		p = s_put(p, end, "raw ");
		if (raw < 0 && p < end)
			*p++ = '-';
		p = s_dec(p, end, (uint64_t)(raw < 0 ? -raw : raw), 1);
		DONE();
		ITEM();
		p = s_put(p, end, d->img[3] == 1 ? "gain 128 A" : d->img[3] == 2 ? "gain 32 B" : "gain 64 A");
		DONE();
		ITEM();
		p = s_put(p, end, "of full ");
		p = s_fx(p, end, (fx)raw * 100000 / 8388608, 3);
		p = s_put(p, end, " %");
		DONE();
	}
#undef ITEM
#undef DONE
}

uint32_t ch_cards(struct ch_card *out, uint32_t max, uint32_t now_ms)
{
	uint32_t i, k = 0, j;

	for (i = 0; i < CH_MAX_DEV && k < max; i++) {
		struct ch_dev *d = &devs[i];
		struct ch_card *o = &out[k];
		int sure = 0, c;
		char *p, *end;
		if (!d->used)
			continue;
		k++;
		mset(o, 0, sizeof *o);
		if (d->bus == B_I2C) {
			c = best_chip(d, &sure);
		} else {
			c = d->chip;                       /* found by its frame and checksum / ROM: sure */
			sure = 1;
		}
		o->addr = (uint8_t)d->addr;
		p = o->where;
		end = o->where + sizeof o->where - 1;
		if (d->bus == B_I2C) {
			p = s_put(p, end, "0x");
			*p++ = "0123456789ABCDEF"[d->addr >> 4 & 15];
			*p++ = "0123456789ABCDEF"[d->addr & 15];
		} else {
			p = s_put(p, end, d->bus == B_UART ? (d->addr >> 7 & 1 ? "UART CH2" : "UART CH1") : d->bus == B_SPI ? "SPI"
			                 : d->bus == B_TM ? "TM1637" : "1-Wire");
		}
		*p = 0;
		o->chip = c;
		o->sure = (uint8_t)sure;
		o->age_ms = now_ms - d->updated;
		o->n_tx = d->n_tx;
		p = o->title;
		end = o->title + sizeof o->title - 1;
		p = s_put(p, end, c >= 0 ? chips[c].name : "unknown");
		*p = 0;
		if (c < 0 || chips[c].model != d->model) {
			o->kind = CK_FIELDS;               /* not recognised (or the image is from another model): raw bytes seen */
			continue;
		}
		if (chips[c].hook == H_HD44780) {
			uint32_t cols = d->lcd_maxcol > 16 ? 20 : 16, rows = d->lcd_rows4 ? 4 : 2, r;
			static const uint8_t base[4] = { 0x00, 0x40, 0x14, 0x54 };
			o->kind = CK_TEXT;
			o->rows = (uint8_t)rows;
			o->cols = (uint8_t)cols;
			for (r = 0; r < rows; r++) {
				for (j = 0; j < cols; j++) {
					uint8_t ch = d->lcd[(base[r] + j) & 0x7f];
					o->item[r][j] = ch >= 32 && ch < 127 ? (char)ch : '.';
				}
				o->item[r][cols] = 0;
			}
			o->n_items = (uint8_t)rows;
			continue;
		}
		if (chips[c].hook == H_SSD1306) {
			o->kind = CK_BITMAP;
			o->bitmap = d->fb;
			o->height = (uint8_t)(d->ss_mux >= 32 ? 64 : 32);
			continue;
		}
		if (chips[c].hook >= H_NMEA) {
			hook_card(d, &chips[c], o);
			continue;
		}
		o->kind = CK_FIELDS;
		for (j = 0; j < chips[c].n_fields && o->n_items < CH_MAX_ITEMS; j++)
			field_text(d, &chips[c], &chips[c].f[j], o->item[o->n_items++], sizeof o->item[0]);
	}
	return k;
}

uint32_t ch_values_text(char *buf, uint32_t max, uint32_t now_ms)
{
	static struct ch_card cards[CH_MAX_DEV];
	uint32_t n = ch_cards(cards, CH_MAX_DEV, now_ms), i, j;
	char *p = buf, *end = buf + (max ? max - 1 : 0);

	for (i = 0; i < n; i++) {
		struct ch_card *c = &cards[i];
		p = s_put(p, end, c->where);
		p = s_put(p, end, "\t");
		p = s_put(p, end, c->title);
		p = s_put(p, end, c->sure ? "\t1\t" : "\t0\t");
		p = s_dec(p, end, c->age_ms, 1);
		p = s_put(p, end, "\t");
		p = s_dec(p, end, c->n_tx, 1);
		for (j = 0; j < c->n_items; j++) {
			p = s_put(p, end, c->kind == CK_TEXT ? "\trow=" : "\t");
			p = s_put(p, end, c->item[j]);
		}
		if (c->kind == CK_BITMAP && c->bitmap) {
			p = s_put(p, end, "\tbitmap=");
			for (j = 0; j < 128u * c->height / 8 && p + 2 <= end; j++) {
				*p++ = "0123456789abcdef"[c->bitmap[j] >> 4];
				*p++ = "0123456789abcdef"[c->bitmap[j] & 15];
			}
		}
		p = s_put(p, end, "\n");
	}
	if (max)
		*p = 0;
	return (uint32_t)(p - buf);
}
