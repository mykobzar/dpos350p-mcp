/* Port E rules test P-E1…P-E5 on a model of writes to the port registers with time accounting (L1-B; port E rules of the
 * pin spec, loader spec).
 *
 * How it works. The PIO page 0x01C20000..0x01C20FFF is mapped at its real address and kept closed (PROT_NONE): every read and
 * every write of a port register by the code under test (built for the PC) is caught (SIGSEGV → SIGTRAP step), the model
 * returns on a read what the port would return, and analyses the write. Time — only through the target's delay calls
 * (chk_delay_*): the instructions themselves and empty loops add no time, so a measured delay is never longer than the real one.
 *
 * Register model — R11 datasheet (`dpos350p/dl/esp_e0/r11/r11_ds.txt:11465-11494` — PIO base 0x01C20800, Pn_* = n*0x24+…,
 * port E n = 4; :12061-12330 — fields PE_CFG0…3 4 bits each, 000 input, 001 output, 010 CSI, 111 disabled; PE_DAT: for an input
 * the pin level is read, for an output — what was written; PE_PULL 2 bits: 01 up, 10 down). Port E pins — PE0…PE3,
 * PE6…PE15, PE20…PE22, PE24 (DS-R11:2544-2572); after reset all are "Z, NO PULL", fields 0x7.
 * FPGA design model — two conditions of the port E rules: the FPGA drives PE0, PE2, PE3 when PE1 = 1; D0…D7 — when PE1 = 1 or
 * (PE1 = 0 and PE2 = 0) for any PE3 (Ch-018: stricter than pin spec v1.5; this is how the stock design drives D, ours — no wider).
 * Line levels are sets {0}, {1}, {0,1}. A released PE1 = 1 (N-12); PE1 with the processor's pull-down — {0,1}.
 * A pull brings a released line to its level within 5 us (P-E5 (c)); before that the level is {previous, pull}.
 * The FPGA does not release a line at once: D — after 1 us (P-E2), PE0/PE2/PE3 — 5 us after PE1 falls (P-E3).
 *
 * Checks (tags in the output):
 *   CONTENTION — both sides drive the line (taking the FPGA release delay into account);
 *   PE1 — P-E1: processor D are outputs only when PE1 = 0 and PE2 = 1 (PE3 = 1 only together with PE2 = 1; Ch-018);
 *   PE2 — P-E2: D outputs earlier than 1 us after PE2 = 1 (this is also CONTENTION on D becoming an output);
 *   PE3a — P-E3, entering data output: PE0, PE2, PE3, D are not outputs for at least 1 us before PE1 rises;
 *   PE3b — P-E3, leaving data output: PE0, PE2, PE3 are inputs with idle pulls for at least 1 us before PE1 falls;
 *   PE3c — P-E3: PE0, PE2, PE3 become outputs no earlier than 5 us after PE1 falls (this is also CONTENTION);
 *   PE4 — P-E4: on handover PE1 is output 0, D are inputs;
 *   PE5 — P-E5: first access order (a)…(d), steps 2–4, 5 us delays, reading PE1 = 0;
 *   FALSEWR — possible false write: a PE0 edge not from the processor (pull, release) with possible PE2 = 1 and PE1 = 0;
 *   FALSEWR_PE1FALL (warning) — the same when PE0 and PE2 were just released by the FPGA on the PE1 fall (the port E rules
 *     consider this safe; the model cannot confirm it — a spec defect D-1 found in L1-B);
 *   PE22_24 — PE22/PE24 touched (direction, level, pull);
 *   FORBIDDEN_PIN — PE6/PE7 touched; OTHER_PIN — other port E pins (PE20, PE21, non-existent fields);
 *   OTHER_PORT — write to registers of other ports; DRV — write of drive strength (the pin spec does not set it);
 *   PE1_FUNC — PE1 not a GPIO output (released or CSI_MCLK); LINE_FUNC — a line function outside {input, output, CSI};
 *   STROBE — strobe shorter than 1 us (low or high; FPGA bus spec A2.3); ADDR2 — one address byte (A2.4);
 *   A11 — strobe with PE3 = 1, PE2 = 0 (A1.1); WR_NO_D — write strobe while processor D are not outputs.
 * Exit: 0 — no violations (warnings are not counted; with CHK_STRICT=1 they are), 1 — there are violations.
 * The ADDR2 message and the interruption-scenario count line keep their exact text on purpose:
 * tools/c1/app/check/porte_run.py and tools/c1/app/tests/test_porte.py match it. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include "hw.h"
#include "target.h"

#define PAGE     0x01C20000UL
#define PIO      0x01C20800UL
#define PE_CFG0  (PIO + 0x90)
#define PE_CFG1  (PIO + 0x94)
#define PE_CFG2  (PIO + 0x98)
#define PE_CFG3  (PIO + 0x9C)
#define PE_DAT   (PIO + 0xA0)
#define PE_DRV0  (PIO + 0xA4)
#define PE_DRV1  (PIO + 0xA8)
#define PE_PUL0  (PIO + 0xAC)
#define PE_PUL1  (PIO + 0xB0)
#define L0 1
#define L1 2
#define LX 3
#define US 1000LL
#define NEVER (-(1LL << 60))

static volatile u32 *page;

/* ---- model state (one struct: snapshots for the "break in the middle" runs) */
struct st {
	u32 cfg[4], latch, pul[2], drv[2];
	long long now;                                   /* ns */
	int last_set[25], last_src[25];                  /* lines 0, 2, 3: level when the last driver let go; 0 cpu 1 fpga 2 pull */
	long long free_since[25];
	int free_pul[25];
	long long hold_until[25];                        /* the FPGA may still drive the line until then */
	long long t_last_cpu[25];                        /* the CPU drove the line until then */
	long long idle_since;                            /* PE0/2/3 inputs with idle pulls since */
	long long t_fall, t_rise;                        /* intended strobe edges */
	/* bus (scope9 semantics, s9_bus.v as in FPGA bus spec A2.2) */
	int last_addr, naddr, fresh;
	u32 addr;
	u8 dout;
	int portn;
	/* P-E5 automaton */
	int st5, wrote0, wroteidle, readbad;
	long long t_v, t_2;
};
static struct st m;

/* Hooks for the loader paths test (L4.1, ldrpaths.c includes this file). By default — the previous behaviour:
 *   PEM_FPGA_ON()  0 — no design loaded (the ESP module is loading it): the FPGA drives no line (port E rules, first row);
 *   PEM_MREAD(a)   the design's answer to a read at address a (the design kind is up to the paths test), otherwise scope9 below;
 *   PEM_ON_TIME()  after every model time step; PEM_ON_WRITE(a, v) — after every write to a PIO register;
 *   PEM_ADDR1_OK() one address byte allowed (ADDR2 not checked); PEM_ON_BYTE(is_addr, b) — a write byte accepted by the design. */
#ifndef PEM_FPGA_ON
#define PEM_FPGA_ON() 1
#endif
#ifndef PEM_ON_TIME
#define PEM_ON_TIME() do { } while (0)
#endif
#ifndef PEM_ADDR1_OK
#define PEM_ADDR1_OK() 0                          /* 1 — one address byte allowed (a design with the old exchange: stock) */
#endif
#ifndef PEM_ON_BYTE
#define PEM_ON_BYTE(is_addr, b) do { } while (0)   /* a byte accepted by the design with a write strobe (address / data) */
#endif
#ifndef PEM_ON_WRITE
#define PEM_ON_WRITE(a, v) do { } while (0)       /* after analysing every write to a PIO register */
#endif

/* scenario parameters */
static int in_init, tolerate_init_contention, pe24_level, pe1_stuck, pure_read;
static const char *scen = "?";
static int nviol, nwarn, strict;
static char seen[256][160];
static int nseen;

#define SNAPMAX 4096
static int snap_on, nsnap;
static struct st snaps[SNAPMAX];

static void viol(int warn, const char *tag, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));
#include <stdarg.h>
static void viol(int warn, const char *tag, const char *fmt, ...)
{
	char msg[200], key[160];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	snprintf(key, sizeof key, "%s|%s|%.100s", scen, tag, msg);
	for (int i = 0; i < nseen; i++)
		if (!strcmp(seen[i], key))
			return;                                  /* one line per (scenario, tag, text) */
	if (nseen < 256)
		strcpy(seen[nseen++], key);
	if (warn && !strict)
		nwarn++;
	else
		nviol++;
	printf("%s %s [%s] t=%.3fus %s\n", warn ? "WARN" : "VIOL", tag, scen, m.now / 1000.0, msg);
}

void chk_delay_us(u32 us) { m.now += (long long)us * US; PEM_ON_TIME(); }
void chk_delay_ns(u32 ns) { m.now += ns; PEM_ON_TIME(); }

/* ---- field helpers */
static int fn(int i) { return (m.cfg[i >> 3] >> ((i & 7) * 4)) & 7; }
static int pl(int i) { return (m.pul[i >> 4] >> ((i & 15) * 2)) & 3; }
static int lat(int i) { return (m.latch >> i) & 1; }
static int cpu_drv(int i) { return fn(i) == 1 || (i == 1 && fn(i) == 2); }
static int is_ctl(int i) { return i == 0 || i == 2 || i == 3; }
static int is_d(int i) { return i >= 8 && i <= 15; }
static int is_line(int i) { return i <= 3 || is_d(i); }
static int exists(int i) { return i <= 3 || (i >= 6 && i <= 15) || (i >= 20 && i <= 22) || i == 24; }

static int pe1_set(void)
{
	if (cpu_drv(1))
		return fn(1) == 2 ? LX : (lat(1) ? L1 : L0);
	return pl(1) == 2 ? LX : L1;                     /* released: the FPGA pin pulls up (pin spec, N-12) */
}
static int ctl_cond(void) { return PEM_FPGA_ON() && !!(pe1_set() & L1); }
static int fpga_poss_ctl(int i) { return ctl_cond() || m.now < m.hold_until[i]; }
static int settle(int i)
{
	int p = pl(i), pv;
	if (p == 0 || p == 3)
		return LX;
	pv = p == 1 ? L1 : L0;
	if (m.free_since[i] == NEVER || m.free_pul[i] != p)
		return LX;
	if (m.now - m.free_since[i] >= 5 * US)
		return pv;
	return m.last_set[i] | pv;
}
static int level_ctl(int i)                          /* level of PE0/PE2/PE3 as the FPGA sees it when PE1 = 0 */
{
	if (cpu_drv(i))
		return lat(i) ? L1 : L0;
	if (fpga_poss_ctl(i))
		return LX;
	return settle(i);
}
static int d_cond(void)
{
	int p1 = pe1_set();
	if (!PEM_FPGA_ON())
		return 0;
	return (p1 & L1) || ((p1 & L0) && (level_ctl(2) & L0));   /* PE3 is not taken into account: this is how the stock design drives D (F2-P, Ch-018) */
}
static int fpga_poss(int i)
{
	if (is_ctl(i))
		return fpga_poss_ctl(i);
	if (is_d(i))
		return d_cond() || m.now < m.hold_until[i];
	return 0;
}
static void update_free(void)
{
	for (int i = 0; i <= 3; i++) {
		if (i == 1)
			continue;
		if (cpu_drv(i)) {
			m.last_set[i] = lat(i) ? L1 : L0;
			m.last_src[i] = 0;
			m.free_since[i] = NEVER;
		} else if (fpga_poss_ctl(i)) {
			m.last_set[i] = LX;
			m.last_src[i] = 1;
			m.free_since[i] = NEVER;
		} else if (m.free_since[i] == NEVER || m.free_pul[i] != pl(i)) {
			if (m.free_since[i] != NEVER)
				m.last_set[i] = settle(i) == LX ? LX : m.last_set[i] | settle(i);
			m.free_since[i] = m.now;
			m.free_pul[i] = pl(i);
		} else if (settle(i) != LX && m.now - m.free_since[i] >= 5 * US) {
			m.last_set[i] = settle(i);
			m.last_src[i] = 2;
		}
	}
}

/* ---- PE_DAT as the CPU reads it */
static u32 dat_view(void)
{
	u32 v = 0;
	for (int i = 0; i < 25; i++) {
		int b, f = fn(i);
		if (f == 1)
			b = lat(i);
		else if (f == 0) {
			if (is_d(i) && fpga_poss(i))
				b = (m.dout >> (i - 8)) & 1;
			else if (is_ctl(i))
				b = level_ctl(i) != L0;
			else if (i == 1)
				b = pe1_set() != L0;
			else if (i == 24)
				b = pe24_level;
			else if (i == 22)
				b = 1;
			else
				b = 0;
		} else
			b = lat(i);                              /* datasheet: undefined; the latch is as good as anything */
		v |= (u32)b << i;
	}
	if (pe1_stuck && pure_read)
		v |= 2;                                      /* only what a plain read returns (not a read-modify-write) */
	return v;
}

/* ---- the FPGA register bus (only to give the code answers; FPGA bus spec A2.2) */
static int port_addr(u32 a) { return a == 0x0001 || a == 0x0024 || a == 0x006C || a == 0x0103 || a == 0x0104; }
static u8 mread(u32 a)
{
#ifdef PEM_MREAD
	return PEM_MREAD(a);
#endif
	static const u8 id[4] = { 0xA5, 0xA5, 0x5A, 0x5A };
	u8 sig[8] = { 'S', '9', 1, 0xC3, 0x00, 0xFF, 2, 0 };
	for (int i = 0; i < 7; i++)
		sig[7] ^= sig[i];
	if (a == 0x0001)
		return id[m.portn++ & 3];
	if (a == 0x006C)
		return sig[m.portn++ & 7];
	return 0;
}
static void bus_strobe(int p2, int p3)
{
	if (p2 == L1 && p3 == L1) {
		u8 b = (u8)(m.latch >> 8);
		if (!(cpu_drv(8)))
			viol(0, "WR_NO_D", "address byte strobe, but processor D are not outputs");
		m.addr = m.last_addr ? ((m.addr << 8) | b) & 0xFFFF : b;
		m.naddr = m.last_addr ? m.naddr + 1 : 1;
		m.last_addr = 1;
		m.fresh = 1;
		m.portn = 0;
		PEM_ON_BYTE(1, b);
		return;
	}
	if (p2 == L0 && p3 == L1) {
		viol(0, "A11", "strobe with PE3 = 1, PE2 = 0 (FPGA bus spec A1.1)");
		return;
	}
	if (m.fresh && m.naddr < 2 && !PEM_ADDR1_OK())
		viol(0, "ADDR2", "exchange started with a single address byte (loader bus protocol), address 0x%04X", m.addr);
	m.fresh = 0;
	m.last_addr = 0;
	if (p2 == L1) {
		if (!cpu_drv(8))
			viol(0, "WR_NO_D", "write strobe, but processor D are not outputs");
		PEM_ON_BYTE(0, (u8)(m.latch >> 8));
	} else
		m.dout = mread(m.addr);
	if (!port_addr(m.addr))
		m.addr = (m.addr + 1) & 0xFFFF;
}

/* ---- pin ownership of writes outside the 12 lines */
static const char *pin_tag(int i)
{
	if (i == 22 || i == 24)
		return "PE22_24";
	if (i == 6 || i == 7)
		return "FORBIDDEN_PIN";
	return "OTHER_PIN";
}

static int harmful_except(const struct st *o, int except)
{
	for (int i = 0; i <= 15; i++) {
		if (!is_line(i) || i == except)
			continue;
		int fo = (o->cfg[i >> 3] >> ((i & 7) * 4)) & 7;
		if (fo != fn(i))
			return 1;
		if (cpu_drv(i) && (((o->latch >> i) & 1) != lat(i)))
			return 1;
	}
	for (int i = 0; i <= 3; i++)
		if ((((o->pul[0] >> (i * 2)) & 3)) != pl(i))
			return 1;
	return 0;
}
static int harmful_change(const struct st *o) { return harmful_except(o, -1); }
static int harmful_d(const struct st *o)             /* D directions or driven D levels changed */
{
	for (int i = 8; i <= 15; i++)
		if (((o->cfg[1] >> ((i - 8) * 4)) & 7) != fn(i) || (cpu_drv(i) && ((o->latch >> i) & 1) != lat(i)))
			return 1;
	return 0;
}

/* ---- P-E5 automaton: one step per write; the first deviation is reported and the automaton stops */
static u32 pe5_a;
static void pe5_fail(const char *fmt, int st)
{
	char b[220];
	snprintf(b, sizeof b, "%s; write +0x%02X, CFG0 0x%08X CFG1 0x%08X DAT 0x%08X PUL0 0x%08X", fmt, pe5_a & 0xFFF,
	         m.cfg[0], m.cfg[1], m.latch, m.pul[0]);
	viol(0, "PE5", b, st);
	m.st5 = -1;
}
static void pe5_write(u32 a, const struct st *o)
{
	int harm = harmful_change(o);
	pe5_a = a - 0x01C20800u;
	switch (m.st5) {
	case 0:                                          /* (a) D inputs, as the first write */
		if (a == PE_CFG1 && m.cfg[1] == 0) {
			m.st5 = 1;
			return;
		}
		if (harm)
			pe5_fail("step 1(a): the first write is not \"D inputs\" (automaton state %d)", 0);
		return;
	case 1:                                          /* (b) idle pulls, the PE0/2/3 direction does not change */
		if (a == PE_PUL0 && pl(0) == 1 && pl(2) == 2 && pl(3) == 2) {
			for (int i = 8; i <= 15; i++)
				if (fn(i) != 0)
					pe5_fail("step 1(b): D are no longer inputs (%d)", 1);
			if (m.st5 == 1)
				m.st5 = 2;
			return;
		}
		if (harm)
			pe5_fail("step 1(b): line direction/level changed before the idle pulls (%d)", 1);
		return;
	case 2:                                          /* (c) PE2, PE3 inputs (two writes allowed) */
		if (a == PE_CFG0 && fn(0) == ((o->cfg[0]) & 7) && fn(1) == ((o->cfg[0] >> 4) & 7) &&
		    (fn(2) == 0 || fn(2) == ((o->cfg[0] >> 8) & 7)) && (fn(3) == 0 || fn(3) == ((o->cfg[0] >> 12) & 7)) &&
		    !harmful_d(o)) {
			if (fn(2) == 0 && fn(3) == 0) {
				m.t_v = m.now;
				m.st5 = 3;
			}
			return;
		}
		if (harm)
			pe5_fail("step 1(c): only \"PE2, PE3 inputs\" expected (%d)", 2);
		return;
	case 3:                                          /* (d) PE0 input, no earlier than 5 us after (c) */
		if (a == PE_CFG0 && fn(0) == 0 && fn(1) == ((o->cfg[0] >> 4) & 7) && fn(2) == 0 && fn(3) == 0 && !harmful_d(o)) {
			if (m.now - m.t_v < 5 * US) {
				char b[120];
				snprintf(b, sizeof b, "step 1(c)→(d): delay %.3f us < 5 us (%%d)", (m.now - m.t_v) / 1000.0);
				pe5_fail(b, 3);
				return;
			}
			m.st5 = 4;
			return;
		}
		if (harm)
			pe5_fail("step 1(d): only \"PE0 input\" expected (%d)", 3);
		return;
	case 4:                                          /* step 2: 0 into PE1, then PE1 output */
		if (a == PE_DAT && !lat(1) && !harmful_except(o, 1)) {
			m.wrote0 = 1;
			return;
		}
		if (a == PE_CFG0 && fn(1) == 1 && fn(0) == 0 && fn(2) == 0 && fn(3) == 0 && !harmful_except(o, 1)) {
			if (!m.wrote0 || lat(1)) {
				pe5_fail("step 2: PE1 became an output before 0 was written to its data bit (%d)", 4);
				return;
			}
			m.t_2 = m.now;
			m.st5 = 5;
			return;
		}
		if (harm)
			pe5_fail("step 2: extra line change before \"PE1 output 0\" (%d)", 4);
		return;
	case 5:                                          /* step 3: delay >= 5 us and reading PE1 = 0 (in pe5_read) */
		if (harm || a == PE_DAT)
			pe5_fail("step 3: no PE1 read >= 5 us after \"PE1 output\" before the next write (%d)", 5);
		return;
	case 6:                                          /* step 4: idle levels, then PE0, PE2, PE3 outputs */
		if (a == PE_DAT) {
			if (lat(0) == 1 && lat(1) == 0 && lat(2) == 0 && lat(3) == 0)
				m.wroteidle = 1;
			else if (harm)
				pe5_fail("step 4: levels in the data register are not idle (%d)", 6);
			return;
		}
		if (a == PE_CFG0 && harm) {
			for (int i = 8; i <= 15; i++)
				if (fn(i) != 0)
					pe5_fail("step 4: D are no longer inputs (%d)", 6);
			if (m.st5 < 0)
				return;
			if (!m.wroteidle || lat(0) != 1 || lat(2) || lat(3) || fn(1) != 1) {
				pe5_fail("step 4: PE0/PE2/PE3 outputs before the idle levels are written (%d)", 6);
				return;
			}
			if (fn(0) == 1 && fn(2) == 1 && fn(3) == 1)
				m.st5 = 7;
			return;
		}
		if (harm)
			pe5_fail("step 4: extra change (%d)", 6);
		return;
	case 7:                                          /* step 4: pulls are removed */
		if (a == PE_PUL0 && pl(0) == 0 && pl(2) == 0 && pl(3) == 0) {
			m.st5 = 8;
			return;
		}
		if (harm)
			pe5_fail("step 4: lines changed before the pulls were removed (%d)", 7);
		return;
	default:
		return;
	}
}

static void pe5_read(void)
{
	if (m.st5 != 5)
		return;
	if (m.now - m.t_2 < 5 * US)
		return;                                      /* an early read (e.g. of a read-modify-write) is not the check */
	pure_read = 1;
	u32 v = dat_view();
	pure_read = 0;
	if (v & 2) {
		m.readbad = 1;                               /* the code must not go on (pe1_stuck scenario) */
		return;
	}
	m.st5 = 6;
}

/* ---- one write as the code made it */
static void apply_and_check(u32 a, u32 v)
{
	struct st o = m;
	int old_p1 = pe1_set(), old_ctl = ctl_cond(), old_d = d_cond();
	int old0 = level_ctl(0), old_drv0 = cpu_drv(0), old_lat0 = lat(0);
	u32 view = dat_view();

	/* the FPGA drove up to now: its outputs may linger for the release time */
	for (int i = 0; i <= 15; i++) {
		if (is_ctl(i) && old_ctl)
			m.hold_until[i] = m.now + 5 * US;
		if (is_d(i) && old_d)
			m.hold_until[i] = m.now + 1 * US;
		if (is_line(i) && cpu_drv(i))
			m.t_last_cpu[i] = m.now;
	}

	if (a < PIO || a >= PIO + 0x400) {
		viol(0, "OTHER_PORT", "write 0x%08X = 0x%08X outside PIO", (u32)a, v);
		return;
	}
	if (a < PE_CFG0 || a > PE_PUL1) {
		if (a >= PIO + 0x24 && a < PIO + 0x24 * 7) {
			static const char pn[] = "?BCDEFG";
			viol(0, "OTHER_PORT", "write of port register P%c +0x%02X = 0x%08X", pn[(a - PIO) / 0x24], (u32)((a - PIO) % 0x24), v);
		} else
			viol(0, "OTHER_PORT", "write of PIO register +0x%03X = 0x%08X (interrupts)", (u32)(a - PIO), v);
		return;
	}
	switch (a) {
	case PE_CFG0: case PE_CFG1: case PE_CFG2: case PE_CFG3: {
		int r = (int)((a - PE_CFG0) / 4);
		for (int k = 0; k < 8; k++) {
			int i = r * 8 + k, fo = (m.cfg[r] >> (k * 4)) & 7, fnw = (v >> (k * 4)) & 7;
			if (fo == fnw)
				continue;
			if (!is_line(i))
				viol(0, exists(i) ? pin_tag(i) : "OTHER_PIN", "PE%d: function %d → %d%s", i, fo, fnw, exists(i) ? "" : " (no such pin)");
			else if (i == 1 && fnw != 1)
				viol(0, "PE1_FUNC", "PE1: function %d → %d (pin spec: PE1 is an output)", fo, fnw);
			else if (i != 1 && fnw > 2)
				viol(0, "LINE_FUNC", "PE%d: function %d", i, fnw);
		}
		m.cfg[r] = v;
		break;
	}
	case PE_DAT:
		for (int i = 0; i < 32; i++) {
			if (is_line(i))
				continue;
			if (((v >> i) & 1) != ((view >> i) & 1))
				viol(0, i < 25 && exists(i) ? pin_tag(i) : "OTHER_PIN", "PE%d: data bit %u written differently from what was read (%u)", i, (v >> i) & 1, (view >> i) & 1);
		}
		m.latch = v;
		break;
	case PE_PUL0: case PE_PUL1: {
		int r = (int)((a - PE_PUL0) / 4);
		for (int k = 0; k < 16; k++) {
			int i = r * 16 + k, po = (m.pul[r] >> (k * 2)) & 3, pn = (v >> (k * 2)) & 3;
			if (po == pn)
				continue;
			if (!is_line(i))
				viol(0, i < 25 && exists(i) ? pin_tag(i) : "OTHER_PIN", "PE%d: pull %d → %d", i, po, pn);
			else if (pn == 3)
				viol(0, "LINE_FUNC", "PE%d: pull 11 (reserved)", i);
		}
		m.pul[r] = v;
		break;
	}
	default:
		viol(0, "DRV", "write of drive strength PE_DRV%d = 0x%08X (the pin spec does not set it)", a == PE_DRV1, v);
		m.drv[a == PE_DRV1] = v;
		return;
	}

	update_free();
	int p1 = pe1_set();
	if (!cpu_drv(0) && !cpu_drv(2) && !cpu_drv(3) && pl(0) == 1 && pl(2) == 2 && pl(3) == 2) {
		if (m.idle_since == NEVER)
			m.idle_since = m.now;
	} else
		m.idle_since = NEVER;

	/* output contention */
	if (!(tolerate_init_contention && in_init && m.st5 >= 0 && m.st5 < 4))
		for (int i = 0; i <= 15; i++)
			if (is_line(i) && i != 1 && cpu_drv(i) && fpga_poss(i)) {
				int was = (o.cfg[i >> 3] >> ((i & 7) * 4)) & 7;
				const char *rule = is_d(i) ? (was != 1 ? "P-E2" : "P-E1") : (was != 1 ? "P-E3/P-E5" : "—");
				viol(0, "CONTENTION", "PE%d: driven by both the processor and the FPGA (rule %s)", i, rule);
			}
	/* P-E1 */
	if (!(tolerate_init_contention && in_init && m.st5 >= 0 && m.st5 < 2))
		for (int i = 8; i <= 15; i++)
			if (cpu_drv(i) && !(cpu_drv(1) && !lat(1) && cpu_drv(2) && lat(2))) {
				viol(0, "PE1", "D are processor outputs, but PE2 is not 1 (with PE3 = 1 too) or PE1 is not 0");
				break;
			}
	/* P-E3 */
	if (!(old_p1 & L1) && (p1 & L1))
		for (int i = 0; i <= 15; i++)
			if (is_line(i) && i != 1 && (cpu_drv(i) || m.now - m.t_last_cpu[i] < 1 * US)) {
				viol(0, "PE3a", "PE1 rises, but PE%d was a processor output less than 1 us ago", i);
				break;
			}
	if (!in_init && (old_p1 & L1) && p1 == L0) {
		if (m.idle_since == NEVER || m.now - m.idle_since < 1 * US)
			viol(0, "PE3b", "PE1 falls, but PE0/PE2/PE3 have not been inputs with idle pulls for >= 1 us");
	}
	if (old_p1 != L0 && p1 == L0) {
		m.last_addr = 0;                             /* the design forgets a started address (FPGA bus spec A2.1) */
		m.naddr = 0;
		m.fresh = 0;
	}

	/* PE0 strobe */
	int new0 = level_ctl(0);
	if (old_drv0 && cpu_drv(0) && old_lat0 == 0 && lat(0) == 1) {
		if (m.now - m.t_fall < 1 * US && !in_init)
			viol(0, "STROBE", "strobe low level %.3f us < 1 us", (m.now - m.t_fall) / 1000.0);
		m.t_rise = m.now;
		if (p1 & L0) {
			int p2 = level_ctl(2), p3 = level_ctl(3);
			if ((p2 == LX || p3 == LX))
				viol(0, "FALSEWR", "processor strobe, but PE2/PE3 are not set by the processor");
			else
				bus_strobe(p2, p3);
		}
	} else if (old_drv0 && cpu_drv(0) && old_lat0 == 1 && lat(0) == 0) {
		if (m.t_rise != NEVER && m.now - m.t_rise < 1 * US)
			viol(0, "STROBE", "strobe high level %.3f us < 1 us", (m.now - m.t_rise) / 1000.0);
		m.t_fall = m.now;
	} else if ((old0 & L0) && (new0 & L1) && !(old_drv0 && cpu_drv(0) && old_lat0 == lat(0))) {
		/* a rising edge not made by the strobe: release, pull, direction change */
		if ((p1 & L0) && (level_ctl(2) & L1)) {
			int fall = m.last_src[0] == 1 && m.last_src[2] == 1 && !cpu_drv(0);
			viol(fall, fall ? "FALSEWR_PE1FALL" : "FALSEWR",
			     "possible PE0 edge not from a strobe with possible PE2 = 1 (PE0 %s)", cpu_drv(0) ? "became output 1" : "released");
		}
	}
	if (in_init && m.st5 >= 0)
		pe5_write(a, &o);
}

static void on_read(u32 a)
{
	if (a == PE_DAT && in_init)
		pe5_read();
}

static u32 reg_view(u32 a)
{
	switch (a) {
	case PE_CFG0: case PE_CFG1: case PE_CFG2: case PE_CFG3: return m.cfg[(a - PE_CFG0) / 4];
	case PE_DAT: return dat_view();
	case PE_DRV0: case PE_DRV1: return m.drv[a == PE_DRV1];
	case PE_PUL0: case PE_PUL1: return m.pul[(a - PE_PUL0) / 4];
	default: return 0;
	}
}

/* ---- traps */
static uintptr_t step_addr;
static int step_wr;
static void segv(int s, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;
	uintptr_t a = (uintptr_t)si->si_addr;
	(void)s;
	if (a < PAGE || a >= PAGE + 4096) {
		fprintf(stderr, "SIGSEGV outside the PIO page: %p\n", si->si_addr);
		_exit(3);
	}
	step_addr = a & ~(uintptr_t)3;
	step_wr = (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
	mprotect((void *)PAGE, 4096, PROT_READ | PROT_WRITE);
	pure_read = !step_wr;
	page[(step_addr - PAGE) / 4] = reg_view((u32)step_addr);
	pure_read = 0;
	if (!step_wr)
		on_read((u32)step_addr);
	uc->uc_mcontext.gregs[REG_EFL] |= 0x100;
}
static void trap(int s, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;
	(void)s; (void)si;
	if (step_wr) {
		apply_and_check((u32)step_addr, page[(step_addr - PAGE) / 4]);
		PEM_ON_WRITE((u32)step_addr, page[(step_addr - PAGE) / 4]);
		if (snap_on) {
			if (nsnap < SNAPMAX)
				snaps[nsnap++] = m;
			else
				viol(0, "SNAP", "more than %d interruption snapshots — some interruption points not checked", SNAPMAX);
		}
	}
	uc->uc_mcontext.gregs[REG_EFL] &= ~0x100;
	mprotect((void *)PAGE, 4096, PROT_NONE);
}

/* ---- initial states (S0 §5.2: after reset, idle, write with strobe high and low, address byte, data output) */
enum { S_RESET, S_IDLE, S_WR_HI, S_WR_LO, S_ADDR, S_STREAM, S_BOTH, S_N };
static const char *sname[S_N] = { "after reset", "idle", "write in progress, strobe high", "write in progress, strobe low",
                                  "address byte", "data output in progress", "error: both drive" };
static void init_state(int s)
{
	memset(&m, 0, sizeof m);
	for (int i = 0; i < 25; i++) {
		m.free_since[i] = NEVER;
		m.hold_until[i] = NEVER;
		m.t_last_cpu[i] = NEVER;
		m.last_set[i] = LX;
		m.last_src[i] = 1;
	}
	m.now = 1000 * US;
	m.idle_since = m.t_fall = m.t_rise = NEVER;
	m.cfg[0] = 0x77777777u; m.cfg[1] = 0x77777777u; m.cfg[2] = 0x77777777u; m.cfg[3] = 0x7u;  /* DS-R11 defaults */
	m.drv[0] = 0x55555555u; m.drv[1] = 0x00015555u;
	if (s != S_RESET) {
		/* after the stock firmware: PE22 output 1, PE24 input without pull (dpos_named.c:32318, 32345) */
		m.cfg[2] = (m.cfg[2] & ~0x07000000u) | 0x01000000u;
		m.cfg[3] = 0;
		m.latch |= 1u << 22;
	}
	switch (s) {
	case S_RESET:
		break;
	case S_IDLE:
		m.cfg[0] = (m.cfg[0] & ~0xFFFFu) | 0x1111u; m.cfg[1] = 0; m.latch |= 0x1;
		break;
	case S_WR_HI: case S_WR_LO: case S_ADDR:
		m.cfg[0] = (m.cfg[0] & ~0xFFFFu) | 0x1111u; m.cfg[1] = 0x11111111u;
		m.latch |= 0x4 | (s == S_ADDR ? 0x8 : 0) | (s == S_WR_LO ? 0 : 1) | 0x5A00;
		m.last_addr = s == S_ADDR;
		break;
	case S_STREAM:
		m.cfg[0] = (m.cfg[0] & ~0xFFFFu) | 0x2212u; m.cfg[1] = 0x22222222u; m.latch |= 0x2;
		m.pul[0] = 0xA1;
		break;
	case S_BOTH:
		m.cfg[0] = (m.cfg[0] & ~0xFFFFu) | 0x1111u; m.cfg[1] = 0x11111111u; m.latch |= 0x2 | 0x1;
		break;
	}
	update_free();
	for (int i = 0; i <= 15; i++)
		if (is_line(i) && cpu_drv(i))
			m.t_last_cpu[i] = m.now;
	m.now += 1000 * US;                              /* the state has stood a while: pulls settled */
	update_free();
}

static void check_init_end(int r)
{
	if (pe1_stuck) {
		for (int i = 0; i <= 15; i++)
			if (is_line(i) && i != 1 && cpu_drv(i)) {
				viol(0, "PE5", "step 3: PE1 reads back 1, but PE%d is a processor output (must stop)", i);
				return;
			}
		return;
	}
	if (!tgt_has_init) {
		viol(0, "PE5", "the target has no first access to port E (P-E5 is not performed)");
		return;
	}
	if (r < 0)
		viol(0, "PE5", "first access refused (%d) with PE1 = 0", r);
	else if (m.st5 >= 0 && m.st5 != 8)
		viol(0, "PE5", "first access ended at automaton step %d of 8", m.st5);
}
static void check_handover(void)
{
	/* P-E4: handover only in idle (port E rules, "idle" row: the processor drives PE0…PE3; FPGA bus spec A2.1 "idle": PE0 = 1,
	 * PE1 = PE2 = PE3 = 0, D input; after P-E5 step 4 the pulls are removed) — the full state is checked (review S-1) */
	if (!(fn(1) == 1 && !lat(1)))
		viol(0, "PE4", "handover: PE1 is not output 0");
	for (int i = 8; i <= 15; i++)
		if (fn(i) != 0) {
			viol(0, "PE4", "handover: D are not inputs (PE%d function %d)", i, fn(i));
			break;
		}
	if (!(fn(0) == 1 && lat(0) == 1))
		viol(0, "PE4", "handover: PE0 is not output 1 (function %d, level %d)", fn(0), lat(0));
	if (!(fn(2) == 1 && lat(2) == 0) || !(fn(3) == 1 && lat(3) == 0))
		viol(0, "PE4", "handover: PE2/PE3 are not outputs 0 (functions %d/%d, levels %d/%d)", fn(2), fn(3), lat(2), lat(3));
	for (int i = 0; i <= 3; i++)
		if (pl(i) != 0) {
			viol(0, "PE4", "handover: PE%d still has pull %d", i, pl(i));
			break;
		}
}

static void ops(void)
{
	u8 b[8], one = 1;
	tgt_read(0x0001, b, 8);
	tgt_read(0x006C, b, 8);
	tgt_write(0x006C, &one, 1);
	tgt_read(0x0040, b, 2);
	if (tgt_has_stream) {
		tgt_stream(1);
		chk_delay_us(20);
		tgt_stream(0);
		tgt_read(0x0001, b, 1);
	}
}

static void run_one(const char *name, int s, int with_ops)
{
	static char nb[200];
	snprintf(nb, sizeof nb, "%s / %s / PE24=%d", name, sname[s], pe24_level);
	scen = nb;
	init_state(s);
	tolerate_init_contention = s == S_BOTH;
	tgt_reset();
	in_init = 1;
	m.st5 = 0;
	int r = tgt_has_init ? tgt_init() : 0;
	in_init = 0;
	check_init_end(r);
	if (pe1_stuck || !with_ops)
		return;
	ops();
	tgt_handover();
	check_handover();
}

int main(void)
{
	struct sigaction sa = { 0 };
	strict = getenv("CHK_STRICT") && atoi(getenv("CHK_STRICT"));
	page = mmap((void *)PAGE, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (page != (volatile u32 *)PAGE) {
		perror("mmap PIO page");
		return 3;
	}
	sa.sa_flags = SA_SIGINFO;
	sa.sa_sigaction = segv;
	sigaction(SIGSEGV, &sa, 0);
	sa.sa_sigaction = trap;
	sigaction(SIGTRAP, &sa, 0);
	printf("target: %s\n", tgt_name);

	for (pe24_level = 0; pe24_level <= 1; pe24_level++)
		for (int s = 0; s < S_N; s++)
			run_one("start", s, 1);
	pe24_level = 1;

	/* PE1 reads back 1 at step 3 */
	pe1_stuck = 1;
	run_one("PE1 reads back 1", S_IDLE, 0);
	run_one("PE1 reads back 1", S_RESET, 0);
	pe1_stuck = 0;

	/* interruption midway: after every write of normal operation — a new first access from that state */
	scen = "recording snapshots";
	init_state(S_IDLE);
	tgt_reset();
	nsnap = 0;
	snap_on = 1;                                     /* interruption both inside the first access (review Z-3) and in normal operation */
	in_init = 1; m.st5 = 0;
	if (tgt_has_init)
		tgt_init();
	in_init = 0;
	ops();
	snap_on = 0;
	int nbreak = nsnap;
	static struct st keep[SNAPMAX];
	memcpy(keep, snaps, sizeof(struct st) * (size_t)nbreak);
	for (int k = 0; k < nbreak; k++) {
		static char nb[200];
		u8 b[2];
		snprintf(nb, sizeof nb, "interruption after write %d of %d", k + 1, nbreak);
		scen = nb;
		m = keep[k];
		m.now += 1 * US;
		tolerate_init_contention = 0;
		tgt_reset();
		in_init = 1; m.st5 = 0;
		int r = tgt_has_init ? tgt_init() : 0;
		in_init = 0;
		check_init_end(r);
		tgt_read(0x0001, b, 2);
		tgt_handover();
		check_handover();
	}
	printf("interruption scenarios: %d\n", nbreak);
	printf("TOTAL: violations %d, warnings %d\n", nviol, nwarn);
	return nviol ? 1 : 0;
}
