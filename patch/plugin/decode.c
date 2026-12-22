/* Protocol decoders: UART, I²C, SPI (decode.h). Pure C, no library calls except 64-bit arithmetic. */
#include "decode.h"

static void put(struct dec_out *o, uint32_t start, uint32_t end, uint8_t kind, uint8_t line, uint8_t flags, uint32_t data,
                uint32_t aux)
{
	if (o->n < o->max)
		o->ev[o->n++] = (struct dec_event){ start, end, kind, line, flags, 0, data, aux };
}

int dec_level(const struct dec_line *l, uint32_t s, uint32_t *pos)
{
	while (*pos < l->n && l->t[*pos] <= s)
		(*pos)++;
	return (l->level0 ^ (*pos & 1)) & 1;
}

/* ---- UART ---- */
static const uint32_t bauds[] = { 300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 28800, 31250, 38400, 57600, 74880, 76800,
                                  100000, 115200, 230400, 250000, 256000, 460800, 500000, 921600, 1000000, 1500000, 2000000, 3000000 };

uint32_t dec_uart_bit(const struct dec_line *l, uint64_t fs_msa, uint32_t *baud_out)
{
	uint32_t shortest[64], k = 0, i, j, w, bit;

	if (baud_out)
		*baud_out = 0;
	for (i = 1; i < l->n; i++) {            /* whole pulses only */
		w = l->t[i] - l->t[i - 1];
		if (k < 64) {
			shortest[k++] = w;
		} else {
			uint32_t m = 0;
			for (j = 1; j < 64; j++)
				if (shortest[j] > shortest[m])
					m = j;
			if (w < shortest[m])
				shortest[m] = w;
		}
	}
	if (k < 3)
		return 0;
	for (i = 1; i < k; i++)                 /* sort (k ≤ 64) */
		for (j = i; j > 0 && shortest[j - 1] > shortest[j]; j--) {
			uint32_t t = shortest[j];
			shortest[j] = shortest[j - 1];
			shortest[j - 1] = t;
		}
	{                                       /* one bit = mean of the pulses near the shortest (~5th percentile, so a stray glitch
	                                           does not decide); widths alternate e.g. 8/9 samples at 8.68 samples per bit */
		uint32_t m = shortest[k / 20], cnt = 0;
		uint64_t sum = 0;
		for (i = 0; i < k; i++)
			if (shortest[i] >= m && shortest[i] * 2 < m * 3) {
				sum += shortest[i];
				cnt++;
			}
		bit = (uint32_t)((sum << 8) / cnt);
	}
	if (fs_msa) {
		uint64_t fs_x256 = fs_msa * 256u / 1000u;       /* Sa/s × 256 */
		uint32_t baud = (uint32_t)(fs_x256 / bit), best = 0, d, bd = 0xffffffffu;
		for (i = 0; i < sizeof bauds / sizeof bauds[0]; i++) {
			d = baud > bauds[i] ? baud - bauds[i] : bauds[i] - baud;
			if (d < bd) {
				bd = d;
				best = bauds[i];
			}
		}
		if (bd * 100u <= best * 3u) {       /* within 3 %: take the standard rate exactly */
			bit = (uint32_t)(fs_x256 / best);
			baud = best;
		}
		if (baud_out)
			*baud_out = baud;
	}
	return bit;
}

/* One UART character starting at transition `i` (its start bit): 8 data bits LSB first, optional parity (1 odd, 2 even), one
 * stop bit, sampled in the middle of each bit. Returns the byte; *flags: DF_FRAME (stop bit not idle), DF_CHECK (parity). */
static uint32_t uart_char(const struct dec_line *l, uint32_t i, uint32_t bit, int idle, int parity, uint32_t *flags,
                          uint32_t *stop_s)
{
	uint32_t pos = i, k, b = 0, s, start = l->t[i], nb = parity ? 11u : 10u, ones = 0;

	for (k = 0; k < 8; k++) {
		s = start + (uint32_t)(((uint64_t)bit * (2 * k + 3)) / 512u);
		if ((dec_level(l, s, &pos) ^ (idle ? 0 : 1)) & 1) {
			b |= 1u << k;
			ones++;
		}
	}
	*flags = 0;
	if (parity) {
		s = start + (uint32_t)(((uint64_t)bit * 19u) / 512u);
		ones += (dec_level(l, s, &pos) ^ (idle ? 0 : 1)) & 1;
		if ((ones & 1) != (parity == 1 ? 1u : 0u))
			*flags |= DF_CHECK;
	}
	s = start + (uint32_t)(((uint64_t)bit * (2 * nb - 1)) / 512u);
	if (dec_level(l, s, &pos) != idle)
		*flags |= DF_FRAME;
	*stop_s = s;
	return b;
}

/* Walks the characters of a UART line: uart_next() → 0 at the end, 1 a character, 2 a break (low ≥ brk samples, brk ≠ 0). */
struct uart_it {
	const struct dec_line *l;
	uint32_t i, bit, n_samples, brk;
	int idle, parity;
};

static int uart_next(struct uart_it *u, uint32_t *start, uint32_t *end, uint32_t *b, uint32_t *flags)
{
	const struct dec_line *l = u->l;
	uint32_t s, nb = u->parity ? 11u : 10u;

	while (u->i < l->n) {
		*start = l->t[u->i];
		/* a start bit is an edge from idle to the other level */
		if ((int)((l->level0 ^ ((u->i + 1) & 1)) & 1) == u->idle) {
			u->i++;
			continue;
		}
		if (u->brk && (u->i + 1 >= l->n ? u->n_samples : l->t[u->i + 1]) - *start >= u->brk) {
			*end = u->i + 1 < l->n ? l->t[u->i + 1] : u->n_samples;
			u->i += 2;
			*b = 0;
			*flags = 0;
			return 2;
		}
		*end = *start + (uint32_t)((uint64_t)u->bit * nb / 256u);
		if ((uint64_t)*end >= u->n_samples) {
			*end = u->n_samples;
			*b = 0;
			*flags = DF_CUT;
			u->i = l->n;
			return 1;
		}
		*b = uart_char(l, u->i, u->bit, u->idle, u->parity, flags, &s);
		while (u->i < l->n && l->t[u->i] <= s)  /* next start bit: first edge after the middle of the stop bit */
			u->i++;
		return 1;
	}
	return 0;
}

void dec_uart_fmt(const struct dec_line *l, uint8_t line_no, uint32_t bit, int invert, int parity, uint32_t n_samples,
                  struct dec_out *o)
{
	struct uart_it u = { l, 0, bit, n_samples, 0, invert ? 0 : 1, parity };
	uint32_t start, end, b, flags;

	if (bit < 2 * 256)
		return;                             /* fewer than 2 samples per bit: cannot decode */
	while (uart_next(&u, &start, &end, &b, &flags))
		put(o, start, end, EV_UART_BYTE, line_no, (uint8_t)flags, b, 0);
}

void dec_uart(const struct dec_line *l, uint8_t line_no, uint32_t bit, int invert, uint32_t n_samples, struct dec_out *o)
{
	dec_uart_fmt(l, line_no, bit, invert, 0, n_samples, o);
}

/* ---- I²C ---- */
void dec_i2c(const struct dec_line *scl, const struct dec_line *sda, uint32_t n_samples, struct dec_out *o)
{
	uint32_t a = 0, b = 0, t, bits = 0, byte = 0, byte_start = 0, first = 1, in_frame = 0;
	int lscl = scl->level0, lsda = sda->level0;

	(void)n_samples;
	while (a < scl->n || b < sda->n) {
		/* next transition in time; on a tie SCL first: at a coarse sample rate a data change right after the SCL fall lands in
		 * the same sample, and must not look like START/STOP (those need SDA to move while SCL stays high) */
		int is_sda = b < sda->n && (a >= scl->n || sda->t[b] < scl->t[a]);
		t = is_sda ? sda->t[b++] : scl->t[a++];
		if (is_sda) {
			lsda ^= 1;
			if (lscl) {                     /* SDA change while SCL high: START / STOP */
				if (!lsda) {
					put(o, t, t, in_frame ? EV_I2C_RESTART : EV_I2C_START, 0, 0, 0, 0);
					in_frame = 1;
					first = 1;
					bits = 0;
					byte = 0;
				} else {
					put(o, t, t, EV_I2C_STOP, 0, 0, 0, 0);
					in_frame = 0;
				}
			}
			continue;
		}
		lscl ^= 1;
		if (!lscl || !in_frame)
			continue;
		/* SCL rising: sample SDA */
		if (bits == 0)
			byte_start = t;
		if (bits < 8) {
			byte = byte << 1 | (uint32_t)lsda;
			bits++;
			continue;
		}
		/* 9th clock: ACK (SDA low) / NACK */
		if (first)
			put(o, byte_start, t, EV_I2C_ADDR, 0, lsda ? DF_NACK : 0, byte >> 1, byte & 1);
		else
			put(o, byte_start, t, EV_I2C_DATA, 0, lsda ? DF_NACK : 0, byte, 0);
		first = 0;
		bits = 0;
		byte = 0;
	}
}

/* ---- SPI ---- */
void dec_spi(const struct dec_line *sck, const struct dec_line *data, int mode, int msb_first, uint32_t n_samples,
             struct dec_out *o)
{
	uint32_t i, pos = 0, bits = 0, byte = 0, start = 0, frame = 0, last = 0, period = 0, idle_level = (mode >> 1) & 1;
	int sample_on_rise = ((mode >> 1) & 1) == (mode & 1);   /* modes 0 and 3 sample on the rising edge */

	(void)n_samples;
	/* typical clock period: the shortest of the first edges (a pause between frames is many periods) */
	for (i = 2; i < sck->n && i < 66; i++) {
		uint32_t p = sck->t[i] - sck->t[i - 2];
		if (!period || p < period)
			period = p;
	}
	for (i = 0; i < sck->n; i++) {
		uint32_t t = sck->t[i];
		int level_after = (sck->level0 ^ ((i + 1) & 1)) & 1;
		if (period && last && t - last > 4 * period) {    /* pause: new frame */
			if (bits)                          /* a short last byte (HX711: 1–3 extra pulses) — aux bits 31..24 = its bits */
				put(o, start, last, EV_SPI_BYTE, 1, 0, byte, frame | bits << 24);
			bits = 0;
			byte = 0;
			frame++;
		}
		last = t;
		if (level_after != (sample_on_rise ? 1 : 0))
			continue;
		if (bits == 0)
			start = t;
		{
			int bit = dec_level(data, t, &pos);
			if (msb_first)
				byte = byte << 1 | (uint32_t)bit;
			else
				byte |= (uint32_t)bit << bits;
		}
		if (++bits == 8) {
			put(o, start, t, EV_SPI_BYTE, 1, 0, byte & 0xff, frame);
			bits = 0;
			byte = 0;
		}
	}
	if (bits)
		put(o, start, last, EV_SPI_BYTE, 1, 0, byte, frame | bits << 24);
	(void)idle_level;
}

/* TM1637 (Titan Micro): like I²C (START / STOP, data valid while CLK high, 9th bit ACK) but LSB first and no address —
 * dec_i2c, then every byte (its "address" byte too) is bit-reversed into EV_TM_BYTE. */
static uint32_t rev8(uint32_t b)
{
	uint32_t r = 0, k;
	for (k = 0; k < 8; k++)
		r |= (b >> k & 1) << (7 - k);
	return r;
}

void dec_tm1637(const struct dec_line *clk, const struct dec_line *dio, uint32_t n_samples, struct dec_out *o)
{
	uint32_t i, base = o->n;

	dec_i2c(clk, dio, n_samples, o);
	for (i = base; i < o->n; i++) {
		struct dec_event *e = &o->ev[i];
		if (e->kind == EV_I2C_ADDR) {
			e->data = rev8(e->data << 1 | (e->aux & 1));
			e->aux = 0;
			e->kind = EV_TM_BYTE;
		} else if (e->kind == EV_I2C_DATA) {
			e->data = rev8(e->data);
			e->kind = EV_TM_BYTE;
		} else if (e->kind == EV_I2C_RESTART) {
			e->kind = EV_I2C_START;
		}
	}
}

/* ---- IR remotes ---- */
/* duration d (samples) is about `us` microseconds, ±25 %. The few durations of the protocols are converted to samples once per
 * sample rate (a 64-bit division per edge was too slow for a record full of noise). */
static int about(uint32_t d, uint32_t us, uint64_t fs_msa)
{
	static uint64_t fs_c;
	static uint32_t us_c[16], lo[16], hi[16], n_c;
	uint32_t i;

	if (fs_c != fs_msa) {
		fs_c = fs_msa;
		n_c = 0;
	}
	for (i = 0; i < n_c && us_c[i] != us; i++)
		;
	if (i == n_c) {
		uint64_t want = (uint64_t)us * fs_msa / 1000000000u;   /* samples */
		if (n_c == 16)
			i = n_c = 0;
		us_c[i] = us;
		lo[i] = (uint32_t)(want * 3 / 4);
		hi[i] = (uint32_t)(want * 5 / 4);
		n_c++;
	}
	return d >= lo[i] && d <= hi[i] && hi[i];
}

static void ir_pass(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t idle, struct dec_out *o)
{
	uint32_t i, k, n = l->n;

	/* interval i lasts from t[i-1] to t[i]; it is a "mark" (receiver active) when its level != idle */
#define DUR(j)  (l->t[j] - l->t[(j) - 1])
#define MARK(j) ((((l->level0 ^ ((j) & 1)) & 1) != idle))
	for (i = 1; i + 1 < n; i++) {
		if (!MARK(i))
			continue;
		uint32_t m = DUR(i), sp = DUR(i + 1), start = l->t[i - 1];
		/* NEC / Samsung: 9 ms (Samsung 4.5 ms) mark, 4.5 ms space, 32 bits of 562 µs mark + 562 / 1687 µs space */
		int nec = about(m, 9000, fs_msa), sam = about(m, 4500, fs_msa);
		if ((nec || sam) && about(sp, 4500, fs_msa)) {
			uint32_t bits = 0, cnt = 0, j = i + 2;
			while (cnt < 32 && j + 1 < n && MARK(j) && about(DUR(j), 562, fs_msa)) {
				uint32_t s2 = DUR(j + 1);
				if (about(s2, 1687, fs_msa))
					bits |= 1u << cnt;
				else if (!about(s2, 562, fs_msa))
					break;
				cnt++;
				j += 2;
			}
			if (cnt == 32) {
				uint32_t proto = nec ? IR_NEC : IR_SAMSUNG, flags = 0;
				if ((((bits >> 16) ^ (bits >> 24)) & 0xff) != 0xff)
					flags |= DF_CHECK;             /* command and ~command */
				put(o, start, l->t[j < n ? j : n - 1], EV_IR_FRAME, line_no, (uint8_t)flags, bits, proto | 32u << 8);
				i = j;
				continue;
			}
		}
		if (nec && about(sp, 2250, fs_msa)) {      /* NEC repeat: 9 ms mark, 2.25 ms space, 562 µs mark */
			put(o, start, l->t[i + 1 < n ? i + 1 : n - 1], EV_IR_REPEAT, line_no, 0, 0, IR_NEC);
			i += 2;
			continue;
		}
		/* Sony SIRC: 2.4 ms mark, then bits of 600 µs space + 600 (0) / 1200 (1) µs mark; 12, 15 or 20 bits */
		if (about(m, 2400, fs_msa)) {
			uint32_t bits = 0, cnt = 0, j = i + 1;
			while (cnt < 20 && j + 1 < n && !MARK(j) && about(DUR(j), 600, fs_msa) && MARK(j + 1)) {
				uint32_t mk = DUR(j + 1);
				if (about(mk, 1200, fs_msa))
					bits |= 1u << cnt;
				else if (!about(mk, 600, fs_msa))
					break;
				cnt++;
				j += 2;
			}
			if (cnt == 12 || cnt == 15 || cnt == 20) {
				put(o, start, l->t[j - 1], EV_IR_FRAME, line_no, 0, bits, IR_SONY | cnt << 8);
				i = j - 1;
				continue;
			}
		}
		/* RC5: Manchester, half-bit 889 µs; "1" = space then mark (receiver output), first two bits are 1 */
		if (about(m, 889, fs_msa) || about(m, 1778, fs_msa)) {
			uint32_t half[64], h = 0, j, bits = 0, cnt = 0, ok = 1, hb = 0;
			hb = (uint32_t)(889u * fs_msa / 1000000000u);
			half[h++] = 0;                         /* the idle half before the first mark: S1 = 1 = space, mark */
			for (j = i; j < n && h < 60; j++) {
				uint32_t d = DUR(j), mk = MARK(j), reps;
				if (!mk && d > 3 * hb)
					break;                         /* end of the frame */
				reps = about(d, 1778, fs_msa) ? 2 : about(d, 889, fs_msa) ? 1 : 0;
				if (!reps) {
					ok = 0;
					break;
				}
				while (reps--)
					half[h++] = mk;
			}
			if (ok && h % 2)
				half[h++] = 0;                     /* last space half merges into the idle level */
			for (k = 0; ok && k + 1 < h; k += 2) {
				if (half[k] == half[k + 1]) {
					ok = 0;
					break;
				}
				bits = bits << 1 | (half[k + 1] ? 1u : 0u);
				cnt++;
			}
			if (ok && cnt == 14 && (bits >> 12) == 3) {
				put(o, start, l->t[j - 1 < n ? j - 1 : n - 1], EV_IR_FRAME, line_no, 0, bits, IR_RC5 | 14u << 8);
				i = j - 1;
				continue;
			}
		}
	}
#undef DUR
#undef MARK
}

/* IR straight from the line, with the carrier (photodiode / IR LED on the probe, the generator keyed by GEN_KEY): when most
 * intervals are shorter than 60 µs, edges closer than 100 µs merge into one mark; the result looks like a TSOP output
 * (idle high, mark low). Returns the carrier in kHz (0: no carrier, *env untouched). */
#define IR_ENV_MAX 1024
static uint32_t ir_env_t[IR_ENV_MAX];

static uint32_t ir_demod(const struct dec_line *l, uint64_t fs_msa, struct dec_line *env)
{
	uint32_t j, n = l->n, short_iv = 0, gap = (uint32_t)(100ull * fs_msa / 1000000000ull), lim = (uint32_t)(60ull * fs_msa / 1000000000ull);
	uint32_t m = 0, start, edges = 0;
	uint64_t span = 0;

	if (n < 20 || gap < 2)
		return 0;
	for (j = 1; j < n; j++)
		short_iv += l->t[j] - l->t[j - 1] < lim;
	if (short_iv * 2 < n)
		return 0;
	start = 0;
	for (j = 1; j <= n; j++) {
		if (j < n && l->t[j] - l->t[j - 1] < gap)
			continue;
		if (j - 1 > start) {                     /* a mark: edges start..j-1; it ends half a carrier period after its last edge */
			uint32_t e = j - 1 - start, half = (l->t[j - 1] - l->t[start]) / e;
			span += l->t[j - 1] - l->t[start];
			edges += e;
			if (m + 2 > IR_ENV_MAX)
				break;
			ir_env_t[m++] = l->t[start];
			ir_env_t[m++] = l->t[j - 1] + half;
		}
		start = j;
	}
	if (!edges || m < 4)
		return 0;
	env->t = ir_env_t;
	env->n = m;
	env->level0 = 1;
	/* carrier: edges are half periods; kHz = fs / (2 · half) */
	return (uint32_t)((fs_msa * edges / span / 2 + 500000) / 1000000);
}

int dec_ir(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t base = o->n, high, low, khz, i;
	struct dec_line env;

	(void)n_samples;
	if (l->n < 4 || !fs_msa)
		return -1;
	khz = ir_demod(l, fs_msa, &env);
	if (khz) {                                   /* carrier: decode the envelope (idle high), mark the frames with the carrier */
		ir_pass(&env, line_no, fs_msa, 1, o);
		if (khz > 255)
			khz = 255;
		for (i = base; i < o->n; i++)
			o->ev[i].aux |= khz << 16;
		return 0;                                /* the raw line idles low between bursts (generator parked low) */
	}
	/* polarity: the one that decodes more (a record that holds a whole frame has its pauses cut by the window, so the longest
	 * interval may be the 9 ms leader); a tie — idle high, as a TSOP */
	ir_pass(l, line_no, fs_msa, 0, o);
	low = o->n - base;
	o->n = base;
	ir_pass(l, line_no, fs_msa, 1, o);
	high = o->n - base;
	if (low > high) {
		o->n = base;
		ir_pass(l, line_no, fs_msa, 0, o);
		return 0;
	}
	return high ? 1 : -1;
}

/* ---- one-wire buses: 1-Wire, WS2812, DHT ---- */
/* nanoseconds → samples */
static uint32_t ns_smp(uint32_t ns, uint64_t fs_msa)
{
	return (uint32_t)((uint64_t)ns * fs_msa / 1000000000000ull);
}

#define IV_DUR(l, j)   ((l)->t[j] - (l)->t[(j) - 1])
#define IV_HIGH(l, j)  ((((l)->level0 ^ ((j) & 1)) & 1) != 0)   /* interval j: from t[j-1] to t[j] */

void dec_onewire(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t j, n = l->n, rst = ns_smp(360000, fs_msa), thr = ns_smp(30000, fs_msa), wait = ns_smp(100000, fs_msa);
	uint32_t pmin = ns_smp(50000, fs_msa), pmax = ns_smp(300000, fs_msa), slot = ns_smp(60000, fs_msa);
	uint32_t bits = 0, cnt = 0, bstart = 0, idx = 0, last_end = 0, rom = 0, crc = 0, crc_from = 0, crc_at = 0;

	(void)n_samples;
	if (!fs_msa)
		return;
	for (j = 1; j < n; j++) {
		uint32_t w = IV_DUR(l, j);
		if (IV_HIGH(l, j) || !w)
			continue;
		if (w >= rst) {
			uint32_t presence = 0, end = l->t[j];
			if (cnt)
				put(o, bstart, last_end, EV_OW_BYTE, line_no, (uint8_t)DF_CUT, bits, idx);
			/* presence: the device pulls low 15..60 µs after the release, for 60..240 µs */
			if (j + 2 < n && IV_DUR(l, j + 1) < wait && IV_DUR(l, j + 2) >= pmin && IV_DUR(l, j + 2) <= pmax) {
				presence = 1;
				end = l->t[j + 2];
				j += 2;
			}
			put(o, l->t[j - (presence ? 3 : 1)], end, EV_OW_RESET, line_no, 0, 0, presence);
			bits = cnt = idx = crc_at = 0;
			continue;
		}
		if (!cnt)
			bstart = l->t[j - 1];
		bits |= (w < thr ? 1u : 0u) << cnt;
		last_end = l->t[j - 1] + (w > slot ? w : slot);
		if (++cnt == 8) {
			uint32_t flags = 0, k;
			/* CRC-8 (Maxim): ROM code after Read / Match ROM (bytes 1..7, CRC in 8), scratchpad after Skip ROM + Read
			 * Scratchpad (bytes 2..9, CRC in 10) */
			if (idx == 0) {
				rom = bits;
				crc_at = bits == 0x33 || bits == 0x55 ? 8 : 0;
				crc_from = 1;
			} else if (idx == 1 && rom == 0xcc && bits == 0xbe) {
				crc_at = 10;
				crc_from = 2;
			}
			if (idx == crc_from)
				crc = 0;
			if (crc_at && idx == crc_at && crc != bits)
				flags = DF_CHECK;
			if (crc_at && idx >= crc_from && idx < crc_at)
				for (k = 0; k < 8; k++)
					crc = ((crc ^ bits >> k) & 1) ? (crc >> 1) ^ 0x8c : crc >> 1;
			put(o, bstart, last_end, EV_OW_BYTE, line_no, (uint8_t)flags, bits, idx++);
			bits = cnt = 0;
		}
	}
	if (cnt)
		put(o, bstart, last_end, EV_OW_BYTE, line_no, (uint8_t)DF_CUT, bits, idx);
}

void dec_ws2812(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t j, n = l->n, thr = ns_smp(600, fs_msa), rst = ns_smp(9000, fs_msa), bit = ns_smp(1250, fs_msa);
	uint32_t v = 0, cnt = 0, start = 0, idx = 0, end = 0;

	(void)n_samples;
	if (!fs_msa)
		return;
	for (j = 1; j < n; j++) {
		uint32_t w = IV_DUR(l, j);
		if (!IV_HIGH(l, j)) {
			if (w >= rst) {                    /* reset / latch: the next bits are LED 0 again */
				if (cnt)
					put(o, start, end, EV_LED, line_no, (uint8_t)DF_CUT, v, idx);
				v = cnt = idx = 0;
			}
			continue;
		}
		if (!cnt)
			start = l->t[j - 1];
		v = v << 1 | (w >= thr ? 1u : 0u);
		end = l->t[j - 1] + (w > bit ? w : bit);
		if (++cnt == 24) {
			put(o, start, end, EV_LED, line_no, 0, v, idx++);
			v = cnt = 0;
		}
	}
	if (cnt)
		put(o, start, end, EV_LED, line_no, (uint8_t)DF_CUT, v, idx);
}

void dec_dht(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t j, n = l->n, st = ns_smp(800000, fs_msa), r_lo = ns_smp(40000, fs_msa), r_hi = ns_smp(120000, fs_msa);
	uint32_t rel = ns_smp(250000, fs_msa), b_lo = ns_smp(20000, fs_msa), b_hi = ns_smp(100000, fs_msa);
	uint32_t thr = ns_smp(48000, fs_msa);

	(void)n_samples;
	if (!fs_msa)
		return;
	for (j = 1; j + 3 < n; j++) {
		uint32_t k, b[5] = { 0 }, cnt = 0, p;
		if (IV_HIGH(l, j) || IV_DUR(l, j) < st)
			continue;
		/* host release (high ≤ 250 µs), sensor low 80 µs, sensor high 80 µs */
		if (IV_DUR(l, j + 1) > rel || IV_DUR(l, j + 2) < r_lo || IV_DUR(l, j + 2) > r_hi || IV_DUR(l, j + 3) < r_lo ||
		    IV_DUR(l, j + 3) > r_hi)
			continue;
		for (p = j + 4; cnt < 40 && p + 1 < n; p += 2) {
			uint32_t lo = IV_DUR(l, p), hi = IV_DUR(l, p + 1);
			if (lo < b_lo || lo > b_hi || hi > b_hi)
				break;
			b[cnt >> 3] = b[cnt >> 3] << 1 | (hi > thr ? 1u : 0u);
			cnt++;
		}
		if (cnt < 40)
			continue;
		k = (b[0] + b[1] + b[2] + b[3]) & 0xff;
		put(o, l->t[j - 1], l->t[p - 1], EV_DHT, line_no, (uint8_t)(k == b[4] ? 0 : DF_CHECK),
		    b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3], b[4]);
		j = p - 1;
	}
}

/* ---- UART-based: MIDI, DMX512, Modbus RTU ---- */
static uint32_t midi_len(uint32_t st)
{
	if (st < 0xf0)
		return (st & 0xe0) == 0xc0 ? 1 : 2;  /* program change / channel pressure: 1 data byte */
	return st == 0xf1 || st == 0xf3 ? 1 : st == 0xf2 ? 2 : 0;
}

void dec_midi(const struct dec_event *in, uint32_t n_in, uint8_t line_no, struct dec_out *o)
{
	uint32_t i, st = 0, cnt = 0, d = 0, start = 0, running = 0, sysex = 0;

	for (i = 0; i < n_in; i++) {
		const struct dec_event *e = &in[i];
		uint32_t b = e->data;
		if (e->kind != EV_UART_BYTE || e->flags)
			continue;
		if (b >= 0xf8) {                       /* real-time: may come anywhere */
			put(o, e->start, e->end, EV_MIDI, line_no, 0, b, 0);
			continue;
		}
		if (b >= 0x80) {
			if (sysex) {                       /* F7 (or any status) ends a SysEx */
				put(o, start, e->end, EV_MIDI, line_no, 0, 0xf0, cnt);
				sysex = 0;
				if (b == 0xf7) {
					st = 0;
					continue;
				}
			}
			st = b;
			cnt = d = running = 0;
			start = e->start;
			if (b == 0xf0) {
				sysex = 1;
				continue;
			}
			if (!midi_len(st)) {
				put(o, e->start, e->end, EV_MIDI, line_no, 0, st, 0);
				st = 0;
			}
			continue;
		}
		if (sysex) {
			cnt++;
			continue;
		}
		if (!st)
			continue;                          /* data without a status byte (start of the record) */
		if (!cnt && running)
			start = e->start;
		d |= b << (8 * ++cnt);
		if (cnt == midi_len(st)) {
			put(o, start, e->end, EV_MIDI, line_no, 0, st | d, cnt | running << 8);
			cnt = d = 0;
			running = 1;                       /* running status: the next data bytes reuse the status */
			if (st >= 0xf0)
				st = 0;
		}
	}
}

void dec_dmx(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	struct uart_it u = { l, 0, (uint32_t)(4000ull * fs_msa * 256u / 1000000000000ull), n_samples,
	                     ns_smp(88000, fs_msa), 1, 0 };
	uint32_t start, end, b, flags, slot = 0xffff;
	int r;

	if (u.bit < 2 * 256)
		return;
	while ((r = uart_next(&u, &start, &end, &b, &flags))) {
		if (r == 2) {
			put(o, start, end, EV_DMX_BREAK, line_no, 0, 0, 0);
			slot = 0;
			continue;
		}
		put(o, start, end, EV_DMX_SLOT, line_no, (uint8_t)flags, b, slot);
		if (slot < 0xffff)
			slot++;
	}
}

static uint32_t crc16_modbus(const uint8_t *p, uint32_t n)
{
	uint32_t c = 0xffff, k;

	while (n--) {
		c ^= *p++;
		for (k = 0; k < 8; k++)
			c = c & 1 ? c >> 1 ^ 0xa001 : c >> 1;
	}
	return c;
}

/* one pass over the line with the given parity; emit = 0 only counts the frames with a good CRC */
static uint32_t modbus_pass(const struct dec_line *l, uint8_t line_no, uint32_t bit, int parity, uint32_t n_samples,
                            struct dec_out *o, int emit)
{
	struct uart_it u = { l, 0, bit, n_samples, 0, 1, parity };
	uint8_t buf[256];
	uint32_t start, end, b, flags, len = 0, f_start = 0, f_end = 0, bad = 0, good = 0, gap = bit * (parity ? 22u : 20u) / 256u;
	int more = 1;

	while (more) {
		more = uart_next(&u, &start, &end, &b, &flags);
		if (len && (!more || start > f_end + gap || len == sizeof buf || (flags & DF_CUT))) {
			uint32_t ok = len >= 4 && crc16_modbus(buf, len - 2) == (uint32_t)(buf[len - 2] | buf[len - 1] << 8);
			/* the end of the record within the silence after the last char: the frame may go on — cut, not a bad CRC */
			uint32_t cut = !ok && (!more || (flags & DF_CUT)) && (uint64_t)f_end + gap >= n_samples;
			good += ok;
			if (emit && len >= 2)
				put(o, f_start, f_end, EV_MB_FRAME, line_no,
				    (uint8_t)(cut ? DF_CUT : (ok ? 0 : DF_CHECK) | (bad ? DF_FRAME : 0)),
				    buf[0] | buf[1] << 8 | len << 16,
				    (len > 2 ? buf[2] : 0) | (len > 3 ? buf[3] : 0) << 8 | (len > 4 ? buf[4] : 0) << 16 |
				    (uint32_t)(len > 5 ? buf[5] : 0) << 24);
			len = bad = 0;
		}
		if (!more || (flags & DF_CUT))
			continue;
		if (!len)
			f_start = start;
		buf[len++] = (uint8_t)b;
		bad |= flags;
		f_end = end;
	}
	return good;
}

int dec_modbus(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o, uint32_t *baud)
{
	uint32_t bit = dec_uart_bit(l, fs_msa, baud), even, none;

	if (bit < 2 * 256)
		return -1;
	even = modbus_pass(l, line_no, bit, 2, n_samples, o, 0);
	none = modbus_pass(l, line_no, bit, 0, n_samples, o, 0);
	modbus_pass(l, line_no, bit, even >= none ? 2 : 0, n_samples, o, 1);
	return even >= none ? 2 : 0;
}

/* ---- CAN ---- */
static const uint32_t can_rates[] = { 10000, 20000, 50000, 83333, 100000, 125000, 250000, 500000, 800000, 1000000 };

struct can_st {
	struct dec_out *o;
	uint8_t line_no;
	uint32_t bit;                               /* samples × 256 */
	int st;                                     /* 0 idle, 1 in a frame (stuffed part), 2 after the CRC */
	uint32_t idle_run, same, last, pos, start, ext, rtr, dlc, id, crc, crc_rx, nbits_data, flags, ack, byte_i;
	uint8_t data[8];
};

static void can_end(struct can_st *c, uint32_t t, uint32_t flags)
{
	uint32_t k, n = c->dlc > 8 ? 8 : c->dlc;

	put(c->o, c->start, t, EV_CAN_FRAME, c->line_no, (uint8_t)flags, c->id, c->dlc | c->ext << 4 | c->rtr << 5);
	for (k = 0; k < n && !c->rtr && !(flags & DF_FRAME); k += 4) {
		uint32_t m = n - k > 4 ? 4 : n - k, v = 0, j;
		for (j = 0; j < 4; j++)
			v = v << 8 | (j < m ? c->data[k + j] : 0);
		put(c->o, c->start, t, EV_CAN_DATA, c->line_no, 0, v, m | (k / 4) << 8);
	}
	c->st = 0;
	c->idle_run = 0;
}

/* one bit of the bus at time t */
static void can_bit(struct can_st *c, uint32_t v, uint32_t t)
{
	if (c->st == 0) {
		if (v) {
			c->idle_run++;
			return;
		}
		if (c->idle_run < 7) {                 /* not idle long enough (inside an unknown frame) */
			c->idle_run = 0;
			return;
		}
		c->st = 1;                             /* SOF */
		c->start = t;
		c->pos = 0;
		c->same = 1;
		c->last = 0;
		c->id = c->ext = c->rtr = c->dlc = c->crc_rx = c->ack = 0;
		c->crc = 0;
		goto crc;
	}
	if (c->st == 1) {
		if (c->same == 5) {                    /* a stuff bit: must differ */
			if (v == c->last) {
				can_end(c, t, DF_FRAME);
				return;
			}
			c->same = 1;
			c->last = v;
			return;
		}
		c->same = v == c->last ? c->same + 1 : 1;
		c->last = v;
		c->pos++;
		{
			uint32_t p = c->pos;               /* field position after SOF (SOF = 0) */
			uint32_t id_end = 11, hdr;
			if (p <= id_end) {
				c->id = c->id << 1 | v;
				goto crc;
			}
			if (p == 12) {                     /* RTR (standard) or SRR (extended) */
				c->rtr = v;
				goto crc;
			}
			if (p == 13) {
				c->ext = v;
				goto crc;
			}
			if (c->ext) {
				if (p <= 31) {                 /* 18 bits of the extended ID */
					c->id = c->id << 1 | v;
					goto crc;
				}
				if (p == 32) {
					c->rtr = v;
					goto crc;
				}
				hdr = 34;                      /* r1, r0 at 33, 34 */
			} else {
				hdr = 14;                      /* r0 */
			}
			if (p <= hdr)
				goto crc;
			if (p <= hdr + 4) {
				c->dlc = c->dlc << 1 | v;
				if (p == hdr + 4)
					c->nbits_data = c->rtr ? 0 : 8 * (c->dlc > 8 ? 8 : c->dlc);
				goto crc;
			}
			if (p <= hdr + 4 + c->nbits_data) {
				uint32_t k = p - hdr - 5;
				c->data[k / 8] = (uint8_t)(c->data[k / 8] << 1 | v);
				goto crc;
			}
			if (p <= hdr + 4 + c->nbits_data + 15) {
				c->crc_rx = c->crc_rx << 1 | v;
				if (p == hdr + 4 + c->nbits_data + 15) {
					c->st = 2;
					c->pos = 0;
					c->flags = c->crc_rx == c->crc ? 0 : DF_CHECK;
				}
				return;
			}
		}
		return;
	}
	/* after the CRC: a stuff bit may still follow its last 5 equal bits; then CRC delimiter, ACK slot, ACK delimiter */
	if (c->pos == 0 && c->same == 5) {
		c->same = 0;
		return;
	}
	c->pos++;
	if (c->pos == 1 && !v)
		c->flags |= DF_FRAME;
	if (c->pos == 2)
		c->ack = !v;
	if (c->pos == 3) {
		if (!v)
			c->flags |= DF_FRAME;
		can_end(c, t + c->bit / 256u, c->flags | (c->ack ? 0 : DF_NACK));
		c->idle_run = 0;
	}
	return;
crc:
	{
		uint32_t nxt = v ^ (c->crc >> 14 & 1);
		c->crc = (c->crc << 1 & 0x7fff) ^ (nxt ? 0x4599 : 0);
	}
}

void dec_can(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o, uint32_t *rate)
{
	struct can_st c;
	uint32_t j, k, bit = dec_uart_bit(l, 0, 0);

	if (rate)
		*rate = 0;
	if (bit < 2 * 256 || !fs_msa)
		return;
	{                                           /* snap to a standard CAN rate within 5 % */
		uint64_t fs_x256 = fs_msa * 256u / 1000u;
		uint32_t r = (uint32_t)(fs_x256 / bit), best = 0, d, bd = 0xffffffffu;
		for (j = 0; j < sizeof can_rates / sizeof can_rates[0]; j++) {
			d = r > can_rates[j] ? r - can_rates[j] : can_rates[j] - r;
			if (d < bd) {
				bd = d;
				best = can_rates[j];
			}
		}
		if (bd * 100u <= best * 5u) {
			bit = (uint32_t)(fs_x256 / best);
			r = best;
		}
		if (rate)
			*rate = r;
	}
	c = (struct can_st){ 0 };
	c.o = o;
	c.line_no = line_no;
	c.bit = bit;
	c.idle_run = l->level0 && l->n && l->t[0] >= 7 * bit / 256u ? 7 : 0;   /* recessive before the first edge */
	/* each interval between edges holds round(width / bit) bits of its level (the edges resynchronise the bit clock) */
	for (j = 0; j <= l->n; j++) {
		uint32_t from = j ? l->t[j - 1] : 0, to = j < l->n ? l->t[j] : n_samples, v = (l->level0 ^ (j & 1)) & 1;
		uint32_t nb = (uint32_t)((((uint64_t)(to - from) << 8) + bit / 2) / bit);
		if (!j)
			continue;                          /* before the first edge: only its length mattered (idle_run) */
		if (j == l->n && nb > 11)
			nb = 11;                           /* the idle tail: enough for ACK and EOF */
		if (nb > 64)
			nb = 64;                           /* a long idle */
		for (k = 0; k < nb; k++)
			can_bit(&c, v, from + (uint32_t)((uint64_t)bit * k / 256u));
	}
}

/* ---- 433 MHz OOK ---- */
void dec_ook(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t j, n = l->n, tmin = ns_smp(80000, fs_msa);

	(void)n_samples;
	if (!fs_msa)
		return;
	for (j = 2; j < n; j++) {
		uint32_t hi, lo, p, cnt = 0, code = 0, T;
		if (IV_HIGH(l, j) || !IV_HIGH(l, j - 1))
			continue;
		hi = IV_DUR(l, j - 1);
		lo = IV_DUR(l, j);
		if (hi < tmin || lo < 8 * hi || lo > 80 * hi)
			continue;                          /* sync: T high, 8..80 T low */
		T = hi;
		for (p = j + 1; p + 1 < n; p += 2) {
			uint32_t a = IV_DUR(l, p), b = IV_DUR(l, p + 1), mx = a > b ? a : b, mn = a > b ? b : a;
			if (!IV_HIGH(l, p) || mn * 2 < T || mx > 5 * T || mx * 2 < mn * 3)
				break;                         /* not a bit: the next sync, the end, or noise */
			code = code << 1 | (a > b ? 1u : 0u);
			cnt++;
		}
		if (cnt >= 8) {                        /* ran out of edges: the record ended inside the code */
			put(o, l->t[j], l->t[p - 1], EV_OOK, line_no, (uint8_t)(p + 1 >= n ? DF_CUT : 0), code,
			    cnt | (uint32_t)((uint64_t)T * 1000000000u / fs_msa) << 8);
			j = p - 1;
		}
	}
}

/* ---- PS/2 and SWD (clock + data) ---- */
void dec_ps2(const struct dec_line *clk, const struct dec_line *data, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t i, pos = 0, cnt = 0, v = 0, start = 0, last = 0, tmo = ns_smp(300000, fs_msa);

	(void)n_samples;
	for (i = 0; i < clk->n; i++) {
		uint32_t t = clk->t[i], b;
		if ((clk->level0 ^ ((i + 1) & 1)) & 1)
			continue;                          /* only falling edges (level after the edge = 0) */
		if (cnt && tmo && t - last > tmo)
			cnt = 0;                           /* a pause: start over */
		last = t;
		b = (uint32_t)dec_level(data, t, &pos);
		if (!cnt) {
			if (b)
				continue;                      /* waiting for the start bit (0) */
			start = t;
			v = 0;
		} else if (cnt <= 9) {
			v |= b << (cnt - 1);               /* 8 data bits, then the parity bit as bit 8 */
		}
		if (++cnt == 11) {
			uint32_t ones = 0, k, flags = 0;
			for (k = 0; k < 9; k++)
				ones += v >> k & 1;
			if (!(ones & 1))
				flags |= DF_CHECK;             /* odd parity over data + parity bit */
			if (!b)
				flags |= DF_FRAME;             /* stop bit must be 1 */
			put(o, start, t, EV_PS2, 0, (uint8_t)flags, v & 0xff, 0);
			cnt = 0;
		}
	}
}

void dec_swd(const struct dec_line *clk, const struct dec_line *dio, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o)
{
	uint32_t i, pos = 0, ones = 0, ones_start = 0, st = 0, cnt = 0, hist = 0, req = 0, ack = 0, val = 0, rstart = 0;
	uint32_t times[8];

	(void)fs_msa;
	(void)n_samples;
	for (i = 0; i < clk->n; i++) {
		uint32_t t = clk->t[i], b;
		if (!((clk->level0 ^ ((i + 1) & 1)) & 1))
			continue;                          /* only rising edges */
		b = (uint32_t)dec_level(dio, t, &pos);
		/* line reset: ≥ 50 ones, reported at the first 0 after them */
		if (b) {
			if (!ones)
				ones_start = t;
			ones++;
		} else {
			if (ones >= 50) {
				put(o, ones_start, t, EV_SWD_RESET, 0, 0, ones, 0);
				st = 0;
				hist = 0;
			}
			ones = 0;
		}
		switch (st) {
		case 0:                                /* idle: the last 8 bits form a request (start 1, …, parity, stop 0, park 1) */
			hist = (hist >> 1 | b << 7) & 0xff;
			times[cnt++ & 7] = t;
			if ((hist & 0x81) == 0x81 && !(hist & 0x40) &&
			    (((hist >> 1) ^ (hist >> 2) ^ (hist >> 3) ^ (hist >> 4) ^ (hist >> 5)) & 1) == 0) {
				req = hist;
				rstart = times[(cnt - 8) & 7];
				ack = 0;
				st = 1;
				cnt = 0;
				hist = 0;
			}
			break;
		case 1:                                /* turnaround, then 3 ACK bits */
			if (cnt++ == 0)
				break;
			ack |= b << (cnt - 2);
			if (cnt == 4) {
				cnt = 0;
				val = 0;
				st = ack == 1 ? (req >> 2 & 1 ? 2 : 3) : 5;   /* RnW: read data now / write: turnaround first */
				if (st == 5) {
					put(o, rstart, t, EV_SWD, 0, DF_NACK, 0, req | ack << 8);
					ack = 0;
				}
			}
			break;
		case 3:                                /* write: turnaround */
			st = 2;
			break;
		case 2:                                /* 32 data bits + parity */
			if (cnt < 32) {
				val |= b << cnt;
			} else {
				uint32_t k, par = b;
				for (k = 0; k < 32; k++)
					par ^= val >> k & 1;
				put(o, rstart, t, EV_SWD, 0, (uint8_t)(par ? DF_CHECK : 0), val, req | ack << 8);
				ack = 0;
				st = req >> 2 & 1 ? 4 : 0;     /* after a read: one turnaround */
				cnt = 0;
				hist = 0;
				break;
			}
			cnt++;
			break;
		case 4:
		case 5:                                /* turnaround after a read / after WAIT or FAULT */
			st = 0;
			cnt = 0;
			hist = 0;
			break;
		}
	}
}
#undef IV_DUR
#undef IV_HIGH
