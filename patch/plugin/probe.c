/* Bench journal for the study of the old firmware (experiments D1, D2, D7).
 * Built only with -DPROBE (app "MCP probe", /apps/PROBE.BIN); the normal MCP app has none of this.
 * Nothing is patched until the PC sends PROBE_ARM; after that the entry hooks stay until reboot, doing nothing while the mask is 0.
 *
 * Hook: the first word of a firmware function becomes "b cave slot"; the slot (8 bytes in the free cave of the image) jumps to a
 * stub in DRAM, the stub records (id, r0), repeats the replaced instruction and goes on at function + 4. Only two kinds of first
 * instruction are accepted: push (position-independent) and ldr Rd,[pc,#imm] (the stub loads the same constant from its own literal).
 * Every table entry carries the expected first word: another word = that hook is not installed and the PC is told.
 *
 * Journal: records of 8 bytes in the free part of the app region, read by the PC with plain MEM_READ. The time is the ARM generic
 * counter (expected 24 MHz, measured at ARM and reported: 0 = the counter does not run here). A record equal to the previous one
 * only raises its rep, so polling loops do not fill the journal. Journal full = recording stops. */
#define C_PROBE_ARM    0x0F20           /* u32 mask, u32 ms (0 = until full); mask 0 stops. → status */
#define C_PROBE_STATUS 0x0F21           /* → status */
#define C_PROBE_READ60 0x0F22           /* → u8 FPGA register 0x60. Plain read, no command 0xB4 (experiment D7) */


#define C_PROBE_SPITX  0x0F24           /* u32 clk_n, frame bytes, frames, gap_us → u32 ticks, ticks/ms, error */
#define C_PROBE_ADCDLY 0x0F26           /* experiment `36` §10: u32 lane 0..7, steps 1..64, back 0|1 → lane clock delay steps, only 0x96+2n and 0x97+2n */
#define C_PROBE_POWEROFF 0x0F27         /* experiment `36` §14: u32 0x4F464631 ("1FFO") → stock power-off, reg. 0x03 = 1, as the firmware does */
#define C_PROBE_REGW   0x0F28           /* only for our own scope8 design, the PC checks USERCODE first: u8 reg, u8 bytes[]; reg 0x70..0x7F */
#define C_PROBE_STREAM 0x0F29           /* scope8 only: u32 lines, stream bypassing the ring, frame of lines × 6144 bytes into memory → u32 address, ticks, error */
#define C_PROBE_PEIN   0x0F2B           /* experiment `43` (2026-11-08): PE6/PE7 → input only; u8 pull 0 none / 1 up / 2 down; 3 = back to "disabled" → u32 PE_DAT */
#define C_PROBE_CLK0   0x0F2A           /* scope8 only: u32 Hz, 60..150 MHz, FPGA clock CLK0, experiment `36` §34 */
#define FW_SI5351_SET_CLK0 0x4005f1f0u
#define FW_CLK0_HZ 0x40545458u
#define FW_CLK0_STOCK 94973751u
#define C_PROBE_SPIRX  0x0F25           /* u32 clk_n, bytes, rounds, wait_us → u32 ticks, ticks/ms, rounds ok, bad words, first bad word, error */

#define PROBE_MAGIC 0x314a5250u         /* "PRJ1" */
#define PROBE_CAVE  0x40094e10u         /* free in the image: zero bytes, no literal points here; 0x40094ef0 is in use */
#define PROBE_SLOTS 16
#define PROBE_STATUS_WORDS 11

#define FW_FPGA_WRITE_CMD  0x4004927cu
#define FW_FPGA_WRITE_DATA 0x40049214u
#define FW_FPGA_READ_DATA  0x400491b8u

struct probe_hook { u32 addr, first; };
static const struct probe_hook probe_hooks[PROBE_SLOTS] = {   /* index = id in the journal, tools/probe_run.py has the same list */
	{ FW_FPGA_WRITE_CMD,  0xe92d4030u },   /*  0 byte = FPGA register */
	{ FW_FPGA_WRITE_DATA, 0xe92d4030u },   /*  1 byte = data */
	{ FW_FPGA_READ_DATA,  0xe92d4010u },   /*  2 entry only, the value read is not known yet */
	{ FW_TOUCH_POLL,      0xe92d4030u },   /*  3 start of a main-loop pass */
	{ 0x4003cf58u,        0xe92d4010u },   /*  4 ui_render_and_present */
	{ 0x4003ca88u,        0xe59f0ebcu },   /*  5 window redraw */
	{ 0x4003e708u,        0xe59f09f0u },   /*  6 SysConfigExec */
	{ 0x4002cc6cu,        0xe59f0054u },   /*  7 grid */
	{ 0x400419ccu,        0xe59f0068u },   /*  8 capture */
	{ 0x4003fcc0u,        0xe92d40f0u },   /*  9 wait_acq_done */
	{ 0x40040638u,        0xe92d4030u },   /* 10 fpga_read_lane */
	{ 0x4003b7b8u,        0xe59f0e00u },   /* 11 trace preparation */
	{ 0x4003c970u,        0xe59f00bcu },   /* 12 trace drawing */
	{ 0x4003117cu,        0xe59f05e8u },   /* 13 measurements */
	{ FW_POWER_POLL,      0xe92d4010u },   /* 14 power_poll */
	{ FW_GFX_PRESENT,     0xe92d4000u },   /* 15 gfx_present */
};

struct pj_rec { u32 t; u8 id, val; u16 rep; };

extern u8 __heap_start[];
static u32 probe_stubs[PROBE_SLOTS][11];
static u32 pj_ok, pj_bad;               /* bit = hook installed / refused */
static volatile u32 pj_mask;            /* bit = id being recorded */
static u32 pj_n, pj_cap, pj_drop, pj_t0, pj_limit, pj_per_ms;

static inline u32 cnt_lo(void)
{
	u32 lo, hi;

	__asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
	(void)hi;
	return lo;
}

/* Called from the stubs, possibly from an interrupt too. */
__attribute__((used)) static void probe_rec(u32 id, u32 arg)
{
	struct pj_rec *j = (struct pj_rec *)__heap_start;
	u32 cpsr, now;

	if (!(pj_mask >> id & 1))
		return;
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	now = cnt_lo();
	if (pj_limit && now - pj_t0 >= pj_limit) {
		pj_mask = 0;
	} else if (pj_n && j[pj_n - 1].id == id && j[pj_n - 1].val == (u8)arg && j[pj_n - 1].rep != 0xffff) {
		j[pj_n - 1].rep++;
	} else if (pj_n >= pj_cap) {
		pj_drop++;
		pj_mask = 0;
	} else {
		j[pj_n].t = now;
		j[pj_n].id = (u8)id;
		j[pj_n].val = (u8)arg;
		j[pj_n].rep = 0;
		pj_n++;
	}
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
}

static void probe_install(void)
{
	u32 cpsr, i;

	if (pj_ok | pj_bad)
		return;
	for (i = 0; i < PROBE_SLOTS * 2; i++)
		if (REG32(PROBE_CAVE + i * 4)) {
			pj_bad = 0xffffffffu;   /* the cave is not free: patch nothing */
			return;
		}
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	for (i = 0; i < PROBE_SLOTS; i++) {
		u32 fn = probe_hooks[i].addr, w = REG32(fn), *s = probe_stubs[i], cave = PROBE_CAVE + i * 8, lit = 0;

		if (w != probe_hooks[i].first) {
			pj_bad |= 1u << i;
			continue;
		}
		if ((w & 0xffff0000u) == 0xe59f0000u && (w & 0xf000u) != 0xf000u) {
			lit = REG32(fn + 8 + (w & 0xfffu));
			w = 0xe59f0000u | (w & 0xf000u);   /* ldr Rd, [pc, #0]: s[8] */
		} else if ((w & 0xffff0000u) != 0xe92d0000u || (w & 0x8000u)) {
			pj_bad |= 1u << i;
			continue;
		}
		s[0] = 0xe92d500fu;             /* push {r0-r3, ip, lr} */
		s[1] = 0xe1a01000u;             /* mov r1, r0 */
		s[2] = 0xe3a00000u | i;         /* mov r0, #id */
		s[3] = 0xe59fc010u;             /* ldr ip, [pc, #16]: s[9] */
		s[4] = 0xe12fff3cu;             /* blx ip */
		s[5] = 0xe8bd500fu;             /* pop {r0-r3, ip, lr} */
		s[6] = w;                       /* the replaced instruction */
		s[7] = 0xe59ff004u;             /* ldr pc, [pc, #4]: s[10] */
		s[8] = lit;
		s[9] = (u32)probe_rec;
		s[10] = fn + 4;
		REG32(cave) = 0xe51ff004u;      /* ldr pc, [pc, #-4] */
		REG32(cave + 4) = (u32)s;
		REG32(fn) = 0xea000000u | (((cave - (fn + 8)) >> 2) & 0xffffffu);   /* b cave */
		pj_ok |= 1u << i;
	}
	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
}

/* Counter ticks per millisecond, over 2 ms of the firmware's timer. */
static u32 probe_measure(void)
{
	u32 t = REG32(FW_TICK_MS), a, guard;

	for (guard = 0; REG32(FW_TICK_MS) == t && guard < 20000000u; guard++)
		;
	a = cnt_lo();
	t = REG32(FW_TICK_MS);
	for (guard = 0; REG32(FW_TICK_MS) - t < 2 && guard < 40000000u; guard++)
		;
	return (cnt_lo() - a) / 2;
}

static void probe_status(struct cmd_result *r)
{
	u32 v[PROBE_STATUS_WORDS], i;

	v[0] = PROBE_MAGIC; v[1] = pj_mask; v[2] = pj_n; v[3] = pj_cap; v[4] = pj_drop;
	v[5] = (u32)__heap_start; v[6] = pj_t0; v[7] = pj_per_ms; v[8] = pj_ok; v[9] = pj_bad; v[10] = pj_limit;
	for (i = 0; i < PROBE_STATUS_WORDS * 4; i++)
		r->out[i] = (u8)(v[i / 4] >> (i % 4 * 8));
	r->out_len = PROBE_STATUS_WORDS * 4;
}

/* Link test with the ESP over SPI0 (dpos350p/docs/32_esp_module.md §3.3). The bus is shared with the NOR: a frame goes with CS = 1,
 * when the NOR is not selected; a short CS = 0 without clocks ends it. Only the main loop touches SPI0 and this is the main loop,
 * so the firmware cannot reach the NOR meanwhile. Same register use as the firmware's driver (FUN_40043164); SPI clock = 200 MHz / (2 (n + 1)),
 * n = 3 is the firmware's 25 MHz. The divider is restored before returning. */
#define SPI0_TCR 0x01c68008u
#define SPI0_FCR 0x01c68018u
#define SPI0_FSR 0x01c6801cu
#define SPI0_CCR 0x01c68024u
#define SPI0_MBC 0x01c68030u
#define SPI0_MTC 0x01c68034u
#define SPI0_BCC 0x01c68038u
#define SPI0_TXD 0x01c68200u
#define SPI0_RXD 0x01c68300u
#define SL_MAGIC 0x314c5344u            /* "DSL1", as in esp/fw/main/spilink.c */
#define SL_SEED  0x1234abcdu
#define SL_MAX   32768u

static void sl_delay_us(u32 us, u32 per_ms)
{
	u32 t = cnt_lo();

	while (cnt_lo() - t < us * (per_ms / 1000))
		;
}

static void sl_cs_pulse(u32 per_ms)
{
	REG32(SPI0_TCR) = REG32(SPI0_TCR) & 0xffffff4fu;   /* CS = 0, no clocks: the NOR stays idle */
	sl_delay_us(5, per_ms);
	REG32(SPI0_TCR) = (REG32(SPI0_TCR) & 0xffffff4fu) | 0x80;
	sl_delay_us(1, per_ms);
}

/* len is a multiple of 32. out = 0: dummy bytes are clocked out, as the firmware does when it only reads. in = 0: received bytes dropped. */
static int sl_xfer(const u32 *out, u32 *in, u32 len, u32 per_ms)
{
	u32 t = out ? len : 0, r = len, start = cnt_lo(), i;

	REG32(SPI0_MBC) = len;
	REG32(SPI0_MTC) = t;
	REG32(SPI0_BCC) = t;
	REG32(SPI0_TCR) |= 0x80000000u;
	while (t || r) {
		if (t && ((REG32(SPI0_FSR) >> 16) & 0xff) < 0x20) {
			for (i = 0; i < 8; i++)
				REG32(SPI0_TXD) = *out++;
			t -= 32;
		}
		if (r && (REG32(SPI0_FSR) & 0xff) >= 0x20) {
			for (i = 0; i < 8; i++) {
				u32 w = REG32(SPI0_RXD);

				if (in)
					*in++ = w;
			}
			r -= 32;
		}
		if (cnt_lo() - start > 100 * per_ms)
			return -1;
	}
	while (REG32(SPI0_TCR) & 0x80000000u)
		if (cnt_lo() - start > 100 * per_ms)
			return -2;
	return 0;
}

static u32 sl_prbs(u32 x)
{
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x;
}

static void sl_reply(struct cmd_result *r, const u32 *v, u32 words)
{
	u32 i;

	for (i = 0; i < words * 4; i++)
		r->out[i] = (u8)(v[i / 4] >> (i % 4 * 8));
	r->out_len = words * 4;
}

static int probe_spi(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u32 *buf = (u32 *)((u32)__heap_end - BURST_BYTES);
	u32 clk_n, len, count, us, per_ms, ccr, i, c, total = 0, ok = 0, bad = 0, first = 0xffffffffu, v[6];
	int err = 0;

	if (n < 16) {
		r->detail = 16;
		return E_BAD_LEN;
	}
	clk_n = get32(p);
	len = get32(p + 4);
	count = get32(p + 8);
	us = get32(p + 12);
	if (clk_n < 1 || clk_n > 99 || !len || len > SL_MAX || (len & 31) || !count || count > 100000u)
		return E_BAD_ARG;
	per_ms = probe_measure();
	if (!per_ms)
		return E_STATE;
	ccr = REG32(SPI0_CCR);
	REG32(SPI0_CCR) = clk_n | 0x1000;
	REG32(SPI0_FCR) |= 0x80008000u;
	if (cmd == C_PROBE_SPITX) {
		u32 x = SL_SEED;

		buf[0] = SL_MAGIC;
		buf[2] = 0;
		buf[3] = len - 20;
		for (i = 4; i < len / 4 - 1; i++)
			buf[i] = x = sl_prbs(x);
		buf[len / 4 - 1] = proto_crc32((const uint8_t *)(buf + 4), len - 20);
		sl_cs_pulse(per_ms);
		for (c = 0; c < count && !err; c++) {
			u32 t;

			buf[1] = c;
			t = cnt_lo();
			err = sl_xfer(buf, 0, len, per_ms);
			total += cnt_lo() - t;
			sl_cs_pulse(per_ms);
			sl_delay_us(us, per_ms);
		}
		ok = c;
	} else {
		u32 *req = buf + SL_MAX / 4;

		for (c = 0; c < count && !err; c++) {
			u32 t, x = SL_SEED;

			req[0] = SL_MAGIC;                  /* type 1: the ESP opens its MISO window, at most 20 ms */
			req[1] = c;
			req[2] = 1;
			req[3] = 0;
			req[4] = 0;                         /* CRC of nothing */
			for (i = 5; i < 8; i++)
				req[i] = 0;
			sl_cs_pulse(per_ms);
			err = sl_xfer(req, 0, 32, per_ms);
			sl_cs_pulse(per_ms);
			sl_delay_us(us, per_ms);
			if (err)
				break;
			err = sl_xfer(0, 0, 256, per_ms);   /* the transaction queued before the request starts with old data */
			sl_cs_pulse(per_ms);
			sl_delay_us(80, per_ms);
			if (err)
				break;
			t = cnt_lo();
			err = sl_xfer(0, buf, len, per_ms);
			total += cnt_lo() - t;
			sl_cs_pulse(per_ms);                /* closes the window */
			sl_delay_us(1000, per_ms);
			if (err)
				break;
			{
				u32 b = 0;

				for (i = 0; i < len / 4; i++) {
					x = sl_prbs(x);
					if (buf[i] != x) {
						if (first == 0xffffffffu)
							first = i;
						b++;
					}
				}
				bad += b;
				ok += !b;
			}
		}
	}
	while (REG32(SPI0_TCR) & 0x80000000u)
		;
	REG32(SPI0_FCR) |= 0x80008000u;
	REG32(SPI0_CCR) = ccr;
	v[0] = total; v[1] = per_ms;
	if (cmd == C_PROBE_SPITX) {
		v[2] = (u32)err;
		sl_reply(r, v, 3);
	} else {
		v[2] = ok; v[3] = bad; v[4] = first; v[5] = (u32)err;
		sl_reply(r, v, 6);
	}
	return OK;
}

static int probe_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	switch (cmd) {
	case C_PROBE_ARM: {
		u32 mask, ms;

		if (n < 8) {
			r->detail = 8;
			return E_BAD_LEN;
		}
		mask = get32(p);
		ms = get32(p + 4);
		pj_mask = 0;
		if (mask) {
			probe_install();
			pj_per_ms = probe_measure();
			pj_cap = ((u32)(__heap_end - __heap_start) - BURST_BYTES) / sizeof(struct pj_rec);
			pj_n = pj_drop = 0;
			pj_limit = ms * pj_per_ms;
			pj_t0 = cnt_lo();
			RING_BARRIER();
			pj_mask = mask & pj_ok;
		}
		probe_status(r);
		return OK;
	}
	case C_PROBE_STATUS:
		probe_status(r);
		return OK;
	case C_PROBE_SPITX:
	case C_PROBE_SPIRX:
		return probe_spi(cmd, p, n, r);
	case C_PROBE_ADCDLY: {
		u32 lane, steps, back, i;

		if (n < 12) {
			r->detail = 12;
			return E_BAD_LEN;
		}
		lane = get32(p);
		steps = get32(p + 4);
		back = get32(p + 8);
		if (lane > 7 || !steps || steps > 64 || back > 1)
			return E_BAD_ARG;
		((void (*)(u32))FW_FPGA_WRITE_CMD)(0x96 + lane * 2);    /* as adc_delay_step (0x40063c34) */
		((void (*)(u32))FW_FPGA_WRITE_DATA)(back);
		((void (*)(u32))FW_FPGA_WRITE_CMD)(0x97 + lane * 2);
		for (i = 0; i < steps; i++) {
			((void (*)(u32))FW_FPGA_WRITE_DATA)(1);
			((void (*)(u32))FW_FPGA_WRITE_DATA)(0);
		}
		r->out[0] = (u8)lane;
		r->out[1] = (u8)steps;
		r->out_len = 2;
		return OK;
	}
	case C_PROBE_STREAM: {
		/* as fpga_read_lane (0x40040638), but with its own frame size: H × 6144 into the free part of the app area */
		u32 lines, v[3], t, per, h, vs, bl, err = 0, ms = 0;
		u8 *dst;

		if (n < 4)
			return E_BAD_LEN;
		lines = get32(p);
		dst = (u8 *)(((u32)__heap_start + 4095u) & ~4095u);
		if (!lines || lines > ((u32)__heap_end - (u32)dst) / 6144u)
			return E_BAD_ARG;
		per = EL_TICKS_US * 1000;
		h = REG32(0x01CB4080); vs = REG32(0x01CB4084); bl = REG32(0x01CB4088);
		REG32(0x01CB4080) = 6144u << 16;
		REG32(0x01CB4084) = lines << 16;
		REG32(0x01CB4088) = 6144u;
		((void (*)(u32))0x40049094u)(1);
		((void (*)(u32))0x40066030u)((u32)dst);
		((void (*)(u32))0x40042c40u)(0);
		REG8(0x40545576) = 0;
		t = el_cnt();
		((void (*)(void))0x400660acu)();
		((void (*)(void))0x4003f9f8u)();
		while (!REG8(0x40545576)) {
			if (el_cnt() - t > 3000u * per) {
				err = 1;
				break;
			}
		}
		ms = el_cnt() - t;
		((void (*)(void))0x4003fa04u)();
		((void (*)(u32))0x40042c1cu)(0);
		((void (*)(u32))0x40049094u)(0);
		REG8(0x40545576) = 0;
		REG32(0x01CB4080) = h; REG32(0x01CB4084) = vs; REG32(0x01CB4088) = bl;
		dcache_clean_all();
		v[0] = (u32)dst; v[1] = ms; v[2] = err;
		for (t = 0; t < 12; t++)
			r->out[t] = ((u8 *)v)[t];
		r->out_len = 12;
		return OK;
	}
	case C_PROBE_REGW: {
		u32 i;

		if (n < 2 || p[0] < 0x6D || p[0] > 0x7F)
			return E_BAD_ARG;
		((void (*)(u32))FW_FPGA_WRITE_CMD)(p[0]);
		for (i = 1; i < n; i++)
			((void (*)(u32))FW_FPGA_WRITE_DATA)(p[i]);
		return OK;
	}
	case C_PROBE_POWEROFF:
		if (n < 4 || get32(p) != 0x4F464631u)
			return E_BAD_ARG;
		((void (*)(u32))FW_FPGA_WRITE_CMD)(0x03);
		((void (*)(u32))FW_FPGA_WRITE_DATA)(1);
		for (;;)
			;
	case C_PROBE_CLK0:
		if (n < 4 || get32(p) < 60000000u || get32(p) > 150000000u)
			return E_BAD_ARG;
		((void (*)(u32))FW_SI5351_SET_CLK0)(get32(p));
		*(volatile u32 *)FW_CLK0_HZ = FW_CLK0_STOCK;   /* otherwise the stock loop puts its own clock back at once: it compares this variable with its own value */
		return OK;
	case C_PROBE_PEIN: {
		/* only PE6/PE7 (CSI_D2/D3): input mode (0) or disabled (7), weak pull; nothing is driven */
		u32 pull = n ? p[0] : 0, cfg, pul;
		if (pull > 3)
			return E_BAD_ARG;
		cfg = REG32(0x01C20890u) & ~0xFF000000u;
		REG32(0x01C20890u) = cfg | (pull == 3 ? 0x77000000u : 0u);
		pul = REG32(0x01C208ACu) & ~0x0000F000u;
		REG32(0x01C208ACu) = pul | (pull < 3 ? (pull << 12) | (pull << 14) : 0u);
		put32(r->out, REG32(0x01C208A0u));
		r->out_len = 4;
		return OK;
	}
	case C_PROBE_READ60:
		((void (*)(u32))FW_FPGA_WRITE_CMD)(0x60);
		r->out[0] = (u8)((u32 (*)(void))FW_FPGA_READ_DATA)();
		r->out_len = 1;
		return OK;
	}
	return E_UNKNOWN_CMD;
}
