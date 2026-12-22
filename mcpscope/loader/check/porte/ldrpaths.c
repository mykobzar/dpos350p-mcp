/* Port E test along the loader paths (L4.1; port E rules of the pin spec).
 *
 * The model is the same as in the port E rules test (pemodel.c, included here whole: the PIO page at its real address, every
 * write is caught, the two conditions for the FPGA design driving the lines, time counted by the target's delays). On top of it:
 *  - the kind of FPGA design over model time: stock / S9 / no design (the ESP module is loading one — the FPGA drives no line);
 *    the kind may change at any moment, including in the middle of a loader session (the window "right after the ESP module
 *    loaded the design");
 *  - design answers: stock — the register by the last address byte (1 — ID A5 A5 5A 5A 5A 5A 5A 5A, 2 — charge flag bit 0),
 *    S9 — 0x0001, 0x006C (signature "S9", map 0x10), 0x0002 (FPGA bus spec A4);
 *  - the stock firmware exchange functions — rewritten from dpos_named.c (fpga_bus_dir_in/out :31950-31968, fpga_read_byte
 *    :32006-32016, fpga_write_data :32021-32034, fpga_write_cmd :32041-32054, fpga_read_charge_flag :33111-33119) and
 *    working through the same registers (the model sees output contention on D in them just as in any other code).
 *
 * Code under test (real, unedited) — one of two versions:
 *   new (default): src/pe_bus.c, src/fpga_id.c, src/ldr_fpga.c; PE_HANDOVER — as in loader.c (writing the direction byte);
 *   LP_OLD (2.3.2): pe_bus.c, fpga_id.c and cuts from loader.c of commit ea5acd7 (ldr_design_kind, ldr_charge_flag,
 *     stock_power_off_form, ldr_power_off) — run_paths.py puts them into the build folder; PE_HANDOVER — fpga_bus_dir_in.
 * Paths: the menu with the stock design and with S9 (charge flag every 600 ms, power-off on an empty battery), the window after
 * the ESP module loads stock → S9 and S9 → stock with a change in the middle of a session (1 us step), loading in progress
 * (no design), app launch (fid_kind_now, fid_check_design, fid_lock_set, fid_lock_clear), factory mode. Each path starts from
 * the two initial line states in which the stock firmware leaves them: after its read (idle) and after its write (D outputs,
 * PE2 = 1).
 * Checks on top of pemodel.c: the stock firmware direction byte agrees with the lines after every call (STOCKVAR); the charge
 * flag is correct or the previous one, never garbage (FLAG); in factory mode — not a single port write (FACTORY).
 * Does not check (L4.1 review M-1): the order of the P-E5 steps and the 5 us delays — the scenarios start with PE1 = output 0
 * (after the stock firmware); P-E5 from all initial states and interruptions are caught by the common test
 * run_targets.py l1a — the gate (gate.py) runs both.
 * Output: VIOL/WARN lines of the model and "SCEN <name> viol=… warn=…"; exit 0 — no violations. */
#define _GNU_SOURCE
#include <stdint.h>
#include "hw.h"

enum { K_OFF = 0, K_STOCK = 1, K_S9 = 3 };
static int lp_fpga_on(void);
static u8 lp_mread(u32 a);
static void lp_on_time(void);
static void lp_on_write(u32 a, u32 v);
#define PEM_FPGA_ON() lp_fpga_on()
#define PEM_MREAD(a) lp_mread(a)
#define PEM_ON_TIME() lp_on_time()
#define PEM_ON_WRITE(a, v) lp_on_write((a), (v))
static int lp_addr1_ok(void);
static void lp_on_byte(int is_addr, unsigned b);
#define PEM_ADDR1_OK() lp_addr1_ok()
#define PEM_ON_BYTE(is_addr, b) lp_on_byte((is_addr), (b))
#define main pemodel_main
#include "pemodel.c"
#undef main

/* ---- stock firmware memory touched by the code under test ---- */
static volatile int lp_rec, lp_nb;                   /* recording of the power-off bytes (power_off_bytes) */
static volatile u32 lp_tick;                        /* g_tick_ms: ms since power-on */
static volatile u8 lp_flag_byte;                     /* 0x405455e1 — charge flag */
static volatile u8 lp_dirvar;                        /* 0x42e68d18 — D direction in the stock firmware */
#define FW_TICK_MS ((uintptr_t)&lp_tick)
#define FW_CHARGE_FLAG ((uintptr_t)&lp_flag_byte)
#define FW_FPGA_DIR_VAR ((uintptr_t)&lp_dirvar)

/* ---- stock firmware exchange functions (dpos_named.c), through the port registers ---- */
static void st_gpio_set(int p) { REG32(PE_DAT) |= 1u << p; }
static void st_gpio_clr(int p) { REG32(PE_DAT) &= ~(1u << p); }
static void st_dir_in(void) { lp_dirvar = 0; REG32(PE_CFG1) = 0; }
static void st_dir_out(void) { lp_dirvar = 1; REG32(PE_CFG1) = 0x11111111u; }
static void st_write(int cmd, u32 b)
{
	if (!lp_dirvar)
		st_dir_out();
	st_gpio_set(2);
	if (cmd)
		st_gpio_set(3);
	else
		st_gpio_clr(3);
	REG32(PE_DAT) = (REG32(PE_DAT) & 0xffff00ffu) | (b & 0xffu) << 8;
	st_gpio_clr(0);
	st_gpio_set(0);
}
static void st_write_cmd(u32 b) { st_write(1, b); }
static void st_write_data(u32 b) { st_write(0, b); }
static u32 st_read_byte(void)
{
	if (lp_dirvar)
		st_dir_in();
	st_gpio_clr(2);
	st_gpio_clr(3);
	st_gpio_clr(0);
	st_gpio_set(0);
	return (REG32(PE_DAT) & 0xffff) >> 8;
}
static void st_read_charge_flag(void) { st_write_cmd(2); lp_flag_byte = (u8)(st_read_byte() & 1); }
static u32 lp_stock_calls;

/* ---- code under test ---- */
#define PE_DELAY_US(us) chk_delay_us(us)
#define PE_BARRIER() __asm__ volatile("" : : : "memory")
static void pe_delay_us(u32 us) { chk_delay_us(us); }
#include "ldr.h"
static u32 ldr_mode;
#ifdef LP_OLD
static void st_handover(void) { lp_stock_calls++; st_dir_in(); }
#define PE_HANDOVER() st_handover()
static void st_charge_call(void) { lp_stock_calls++; st_read_charge_flag(); }
static void st_cmd_call(u32 b) { lp_stock_calls++; st_write_cmd(b); }
static void st_data_call(u32 b) { lp_stock_calls++; st_write_data(b); }
#define FW_CHARGE_READ ((uintptr_t)&st_charge_call)
#define FW_FPGA_WRITE_CMD_ ((uintptr_t)&st_cmd_call)
#define FW_FPGA_WRITE_DATA_ ((uintptr_t)&st_data_call)
#include "pe_bus.c"
#include "fpga_id.c"
#include "old_cut.c"                                  /* run_paths.py: cuts from loader.c 2.3.2 */
static void lp_reset_code(void) { kind_valid = 0; kind_t = 0; kind_last = 0; pe_d_out = 0; }
static const char *lp_ver = "2.3.2 (ea5acd7)";
#else
#ifdef LP_NO_HANDOVER
#define PE_HANDOVER() do { } while (0)               /* model control: without handover — STOCKVAR */
#else
#define PE_HANDOVER() (REG8(FW_FPGA_DIR_VAR) = 0)    /* = loader.c */
#endif
#include "pe_bus.c"
#include "fpga_id.c"
#define LF_NOW() REG32(FW_TICK_MS)
#define LF_FLAG REG8(FW_CHARGE_FLAG)
#define LF_SLEEP_MS(ms) chk_delay_us((ms) * 1000u)
#include "ldr_fpga.c"
static void lp_reset_code(void) { lf_valid = 0; lf_t = 0; lf_flag = 0; pe_d_out = 0; }
static const char *lp_ver = "new (src/)";
#endif

/* target.h: pemodel.c refers to these in its scenarios (not called here) */
const char *tgt_name = "loader paths";
const int tgt_has_init = 1, tgt_has_stream = 0;
void tgt_reset(void) {}
int tgt_init(void) { return 0; }
void tgt_read(u16 a, u8 *d, u32 n) { (void)a; (void)d; (void)n; }
void tgt_write(u16 a, const u8 *d, u32 n) { (void)a; (void)d; (void)n; }
void tgt_handover(void) {}
void tgt_stream(int on) { (void)on; }

/* ---- design kind over time ---- */
static struct { long long t_off, t_on; int before, after; } tl;
static int lp_charger = 1;
static long long lp_base_ms = 9000;                  /* loader menu — ~9 s after power-on */
static volatile u32 lp_writes;
static int lp_kind(void) { return m.now < tl.t_off ? tl.before : m.now < tl.t_on ? K_OFF : tl.after; }
static int lp_fpga_on(void) { return lp_kind() != K_OFF; }
/* ADDR2 (FPGA bus spec A2.4) — a rule of the new exchange; the stock design has a one-byte address (its power-off form, A5) */
static int lp_addr1_ok(void) { return lp_kind() == K_STOCK; }
static unsigned lp_bytes[32];                        /* write bytes accepted by the design while lp_rec: address — 0x100 | b */
static void lp_on_byte(int is_addr, unsigned b) { if (lp_rec && lp_nb < 32) lp_bytes[lp_nb++] = (is_addr ? 0x100u : 0) | (b & 0xffu); }
static void lp_on_time(void) { lp_tick = (u32)(lp_base_ms + m.now / 1000000LL); }
static volatile int lp_in_flag;                       /* read by the trap handler — volatile */
static volatile u32 lp_meet, lp_meet_s9_flag;                /* writes after which both sides drive D (without the model's de-duplication) */
static void lp_on_write(u32 a, u32 v)
{
	(void)a; (void)v;
	lp_writes++;
	for (int i = 8; i <= 15; i++)
		if (cpu_drv(i) && fpga_poss(i)) {
			lp_meet++;
			if (lp_in_flag && lp_kind() == K_S9)
				lp_meet_s9_flag++;
			break;
		}
}
static u8 lp_mread(u32 a)
{
	static const u8 stock_id[8] = { 0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A };
	static const u8 id[4] = { 0xA5, 0xA5, 0x5A, 0x5A };
	u8 sig[8] = { 'S', '9', 0x10, 0xC4, 0x01, 0xFF, 0x02, 0 };
	int k = lp_kind();

	while (lp_rec && lp_nb && (lp_bytes[lp_nb - 1] & 0x100))
		lp_nb--;                                     /* read strobe: the address bytes before it are a read, not a write */
	for (int i = 0; i < 7; i++)
		sig[7] ^= sig[i];
	if (k == K_STOCK) {
		u32 r = a & 0xFF;                            /* stock design: the register is the last address byte */
		if (r == 1)
			return stock_id[m.portn++ & 7];
		return r == 2 ? (u8)(lp_charger & 1) : 0;
	}
	if (k == K_S9) {
		if (a == 0x0001)
			return id[m.portn++ & 3];
		if (a == 0x006C)
			return sig[m.portn++ & 7];
		return a == 0x0002 ? (u8)(lp_charger & 1) : 0;
	}
	return 0;
}

/* ---- checks on top of the model ---- */
static int lp_factory;
static void lp_after_call(const char *what)
{
	int cpu_d_out = m.cfg[1] == 0x11111111u, cpu_d_in = m.cfg[1] == 0;
	if (!lp_factory && !((lp_dirvar == 1 && cpu_d_out) || (lp_dirvar == 0 && cpu_d_in)))
		viol(0, "STOCKVAR", "after %s: stock firmware direction byte %u, PE_CFG1 0x%08X", what, lp_dirvar, m.cfg[1]);
}
static void lp_flag(int expect_ok)
{
	int f;
	lp_in_flag = 1;
	f = ldr_charge_flag();
	lp_in_flag = 0;
	lp_after_call("charge flag");
	if (expect_ok && f != lp_charger)
		viol(0, "FLAG", "charge flag %d, but the design gives %d", f, lp_charger);
}

static char scen_name[200];
static int sv0, sw0;
static void scen_begin(const char *name, int st, int before, int after, long long t_off, long long t_on)
{
	snprintf(scen_name, sizeof scen_name, "%s / %s", name, sname[st]);
	scen = scen_name;
	init_state(st);
	if (st == S_WR_HI) {
		m.cfg[1] = 0x11111111u;                      /* stock firmware after a write: D outputs, PE2 = 1, byte = 1 */
		lp_dirvar = 1;
	} else
		lp_dirvar = 0;
	tolerate_init_contention = 0;
	in_init = 0;
	m.st5 = -1;
	tl.before = before;
	tl.after = after;
	tl.t_off = t_off;
	tl.t_on = t_on;
	lp_on_time();
	lp_reset_code();
	ldr_mode = LDR_MENU;
	lp_factory = 0;
	lp_writes = 0;
	sv0 = nviol;
	sw0 = nwarn;
}
static void scen_end(void)
{
	printf("SCEN %s viol=%d warn=%d\n", scen, nviol - sv0, nwarn - sw0);
}
static void wait_ms(u32 ms) { chk_delay_us(ms * 1000u); }
#define FAR (1LL << 50)

static void launch_calls(void)                       /* what an app launch calls (ldr_apps_dev.c ah_kind, ah_lock_*, …) */
{
	struct fid f;
	(void)fid_kind_now();
	lp_after_call("fid_kind_now");
	(void)fid_check_design(&f, 0);
	lp_after_call("fid_check_design");
	(void)fid_lock_set(0);
	lp_after_call("fid_lock_set");
	(void)fid_lock_clear();
	lp_after_call("fid_lock_clear");
}

/* Power-off on an empty battery: the bytes on the bus (L4.1 return 1, review S-1). Stock design — exactly the bytes of the stock
 * firmware's fpga_power_off: fpga_write_cmd(3), fpga_write_data(1) (dpos_named.c:33066-33072, :32021-32054) — one address byte
 * 0x03, data 0x01; S9 — 0x00 0x03 / 0xA5, then 0x00 0x03 / 0x01; not identified — the other way round (ldr_fpga.c ldr_power_off). */
static void power_off_bytes(int kind)
{
	static const unsigned want_stock[] = { 0x103, 0x01 };
	static const unsigned want_s9[] = { 0x100, 0x103, 0xA5, 0x100, 0x103, 0x01 };
	static const unsigned want_unk[] = { 0x100, 0x103, 0x01, 0x100, 0x103, 0xA5 };
	const unsigned *w = kind == K_STOCK ? want_stock : kind == K_S9 ? want_s9 : want_unk;
	int n = kind == K_STOCK ? 2 : 6, ok;
	lp_nb = 0;
	lp_rec = 1;
	ldr_power_off();
	lp_rec = 0;
	lp_after_call("ldr_power_off");
	ok = lp_nb == n;
	for (int i = 0; ok && i < n; i++)
		ok = lp_bytes[i] == w[i];
	if (!ok) {
		char b[160] = "", *q = b;
		for (int i = 0; i < lp_nb && q < b + sizeof b - 8; i++)
			q += sprintf(q, " %s%02X", lp_bytes[i] & 0x100 ? "A" : "", lp_bytes[i] & 0xff);
		viol(0, "OFFBYTES", "power-off (kind %d): bytes on the bus%s — wrong", kind, b);
	}
	printf("OFFBYTES kind %d:", kind);
	for (int i = 0; i < lp_nb; i++)
		printf(" %s%02X", lp_bytes[i] & 0x100 ? "A" : "", lp_bytes[i] & 0xff);
	printf(" [%s]\n", scen);
}

static void steady(const char *name, int kind, int st)
{
	scen_begin(name, st, kind, kind, FAR, FAR);
	for (int i = 0; i < 6; i++) {
		lp_flag(1);
		wait_ms(600);
	}
	launch_calls();
	power_off_bytes(kind);
	lp_flag(1);
	scen_end();
}

/* Window: the first flag is read with the previous design (kind cache in 2.3.2), then the ESP module loads another one: no design
 * for 30 ms, then the new one; the second flag 600 ms after the first, the change "no design → new" — d us before the start of
 * the second call (d < 0 — inside the call). The flag is checked here only for "not garbage": the previous value and the
 * correct one are both allowed (both = lp_charger). */
static void window(const char *name, int from, int to, int st, long long d_us)
{
	long long t_call;
	scen_begin(name, st, from, to, FAR, FAR);
	lp_flag(1);
	t_call = m.now + 600000 * US;
	tl.t_on = t_call - d_us * US;
	tl.t_off = tl.t_on - 30000 * US;
	wait_ms(600);
	lp_flag(1);
	wait_ms(600);
	lp_flag(1);
	launch_calls();
	scen_end();
}

static void loading(int st)
{
	scen_begin("loading in progress: no design", st, K_STOCK, K_S9, 0, FAR);
	lp_flag(0);
	wait_ms(600);
	lp_flag(0);
	power_off_bytes(K_OFF);
	(void)fid_kind_now();
	lp_after_call("fid_kind_now");
	scen_end();
}

/* S-2: the design disappeared (not identified) after a successful read of 1 — the previous value for at most 5 s, then 0 ("not charging"). */
static void stale(int st)
{
	long long t_ok;
	scen_begin("flag: design not identified for more than 5 s", st, K_STOCK, K_OFF, FAR, FAR);
	lp_flag(1);
	t_ok = m.now;
	tl.t_off = m.now + 1;
	for (int i = 1; i <= 12; i++) {
		int f, want;
		wait_ms(600);
		f = ldr_charge_flag();
		lp_after_call("charge flag");
		want = (m.now - t_ok) / 1000000LL < 5000 ? 1 : 0;
		if (f != want)
			viol(0, "STALE", "after %lld ms without identification flag %d, expected %d", (m.now - t_ok) / 1000000LL, f, want);
		if (lp_flag_byte != (u8)f)
			viol(0, "STALE", "stock firmware flag byte %u, flag %d", lp_flag_byte, f);
	}
	scen_end();
}

static void factory(int st)
{
	scen_begin("factory mode (the stock firmware keeps the flag)", st, K_STOCK, K_STOCK, FAR, FAR);
	ldr_mode = LDR_FACTORY;
	lp_factory = 1;
	lp_flag_byte = (u8)lp_charger;
	for (int i = 0; i < 4; i++) {
		(void)ldr_charge_flag();
		wait_ms(600);
	}
	if (lp_writes)
		printf("FACTORY_WRITES %u [%s]\n", lp_writes, scen);
	scen_end();
}

int main(void)
{
	struct sigaction sa = { 0 };
	int sts[2] = { S_IDLE, S_WR_HI };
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
	printf("target: loader paths, version %s\n", lp_ver);
	for (int i = 0; i < 2; i++) {
		int st = sts[i];
		steady("menu, stock design", K_STOCK, st);
		steady("menu, S9", K_S9, st);
		for (long long d = 2000; d >= -400; d -= (d > 50 || d < -50) ? 50 : 1) {
			char nb[96];
			snprintf(nb, sizeof nb, "stock window → S9, switch %lld us before the call", d);
			window(nb, K_STOCK, K_S9, st, d);
			snprintf(nb, sizeof nb, "window S9 → stock, change %lld us before the call", d);
			window(nb, K_S9, K_STOCK, st, d);
			snprintf(nb, sizeof nb, "window stock → no design, change %lld us before the call", d);
			scen_begin(nb, st, K_STOCK, K_OFF, FAR, FAR);
			lp_flag(1);
			tl.t_off = m.now + 600000 * US - d * US;
			tl.t_on = FAR;
			wait_ms(600);
			lp_flag(1);                          /* M-3: change in the middle of a read — the previous value (identification before and after) */
			scen_end();
		}
		loading(st);
#ifndef LP_OLD
		stale(st);                                    /* 2.3.2 has no time limit (the flag was read by a stock firmware function) */
#endif
		factory(st);
	}
	printf("stock firmware FPGA function calls: %u\n", lp_stock_calls);
	printf("output contention on D (writes): %u; of them in charge flag calls with S9 in the FPGA: %u\n", lp_meet, lp_meet_s9_flag);
	printf("TOTAL: violations %d, warnings %d\n", nviol, nwarn);
	return nviol ? 1 : 0;
}
