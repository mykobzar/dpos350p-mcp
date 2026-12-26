/* L3-A adapter: app folder and launch logic (src/ldr_apps.c) on the L0-B disk model.
 *
 * Build like host/files.c (L1), but with -I mcpscope/loader/host/l3a first: `#include "files.c"` in
 * mcpscope/tools/l0/l0fs.c picks up this file, and it includes host/files.c (the real ldr_files.c and ldr_upd.c — unmodified,
 * files of task L3-B) and then the real src/ldr_apps.c. Here — only a substitute for what the hardware does on the device
 * (ldr_apps_dev.c): the ESP module (reply scenarios), identification and block 0x006C (given outcomes — there is no FPGA design model until
 * S1, R-40), device memory (an array), battery (l1_batt), time (l0_tick), the jump into the app
 * (remembered). Event journal l3_log — the order of the launch state machine's accesses to the ESP module, identification, block. */
#include "../files.c"
#include "../../../../fw/core/bootinfo_abi.h"
#include "ldr_apps.h"

/* ---- device memory 0x43000000…0x43FFFFFF ---- */
#define L3_RAM_BASE 0x43000000u
static u8 l3_ram[0x01000000];
static u8 *ah_ram(u32 addr)
{
	if (addr < L3_RAM_BASE || addr >= L3_RAM_BASE + sizeof l3_ram)
		abort();
	return l3_ram + (addr - L3_RAM_BASE);
}

/* ---- journal ---- */
static char l3_log[4096];
static u32 l3_log_n;
static void lg(const char *s)
{
	while (*s && l3_log_n + 2 < sizeof l3_log)
		l3_log[l3_log_n++] = *s++;
	l3_log[l3_log_n++] = ' ';
	l3_log[l3_log_n] = 0;
}

/* ---- ESP module: scenarios ---- */
enum { E_OK = 0, E_SILENT = 1, E_SEND_SILENT = 2, E_SEND_REFUSE = 3, E_ARM_SILENT = 4, E_LOAD_REFUSE = 5,
       E_LOAD_FAILED = 6, E_LOAD_BUSY = 7, E_LOAD_SILENT = 8, E_KEY_HELD = 9, E_LOAD_HANG = 10,
       E_FAIL_KEY = 11, E_FAIL_KEY_NOSTOCK = 12 };   /* L4-B: FAILED, key pressed; with the stock design returned / without it (loader spec, key after failed boot) */
/* L4-B: the ESP_* channel ESP module (esp_mod.c / esp_stubmod.c) learns the load outcome — key, words 10, 2, 6, pin 6 */
void mod_key_set(uint32_t key, uint32_t stock, uint32_t fstate, uint32_t fresult, uint32_t pin6);
static u32 l3_key_ms = 0xFFFFFFFFu;            /* L4-B: key timeout in the last LOAD (frame 8, word 3) */
static u32 l3_esp = E_OK, l3_esp_state, l3_loaded_build, l3_send_n, l3_send_crc;
static u32 l3_kind = AK_STOCK, l3_lock_set_res = 0, l3_lock_clear_res = 0, l3_running, l3_after_load = 0xFFFFFFFFu;
static u32 l3_lock_on, l3_jumped, l3_jump_entry, l3_notes, l3_sid[4] = { 0x11111111, 0x22222222, 0x33333333, 0x44444444 };

static void rep(u32 r[AR_WORDS], u32 state, u32 result)
{
	u32 i;
	for (i = 0; i < AR_WORDS; i++)
		r[i] = 0;
	r[AR_STATE] = state;
	r[AR_RESULT] = result;
	r[AR_TOTAL] = l3_send_n;
	r[AR_RXNEXT] = l3_send_n;
	r[AR_CRC] = l3_send_crc;
	r[AR_KEY] = state == AE_ST_LOADING || (l3_esp == E_KEY_HELD && state == AE_ST_DONE) ||
	            ((l3_esp == E_FAIL_KEY || l3_esp == E_FAIL_KEY_NOSTOCK) && state == AE_ST_FAILED);
	r[AR_JTAG_UC] = l3_loaded_build;
	r[AR_LOAD_MS] = 3000;
}

static u32 l3_status_n;                         /* return 1 of L4-S: frames 8 op 0 (the l3_log journal is limited to 4 KB) */
static u32 l3_esp_up_at;                        /* L4.1: the ESP module is silent while l0_tick (ms since power-on) < l3_esp_up_at */
static int ah_esp_cmd(u32 op, u32 a, u32 b, u32 c, u32 r[AR_WORDS])
{
	if (op == AE_OP_STATUS)
		l3_status_n++;
	if (l3_esp == E_SILENT || l0_tick < l3_esp_up_at)
		return -1;
	if (op == AE_OP_STATUS) {
		lg("S");
		if (l3_esp_state == AE_ST_LOADING && l3_esp != E_LOAD_HANG) {
			if (l3_esp == E_LOAD_FAILED || l3_esp == E_FAIL_KEY || l3_esp == E_FAIL_KEY_NOSTOCK) {
				l3_esp_state = AE_ST_FAILED;
				rep(r, AE_ST_FAILED, 5);
				r[AR_STOCK] = l3_esp != E_FAIL_KEY_NOSTOCK;
				l3_kind = r[AR_STOCK] ? AK_STOCK : AK_UNKNOWN;   /* L4-B: after erase — stock or nothing */
				l3_running = 0;
				mod_key_set(r[AR_KEY], r[AR_STOCK], AE_ST_FAILED, 5, 0);
				return 0;
			}
			l3_esp_state = AE_ST_DONE;
			l3_lock_on = 0;                       /* a new FPGA design is loaded: the block is lifted by its load */
			l3_running = l3_after_load != 0xFFFFFFFFu ? l3_after_load : l3_loaded_build;
			l3_kind = AK_S9;
			mod_key_set(l3_esp == E_KEY_HELD, 0, AE_ST_DONE, 0, l3_esp != E_KEY_HELD);   /* L4-B */
		}
		rep(r, l3_esp_state, 0);
		return 0;
	}
	if (op == AE_OP_LOAD) {
		lg("D");
		l3_key_ms = c;
		if (l3_esp == E_LOAD_SILENT)
			return -1;
		if (l3_esp == E_LOAD_REFUSE) {
			rep(r, l3_esp_state, 8);
			return 0;
		}
		if (l3_esp == E_LOAD_BUSY) {
			rep(r, l3_esp_state, AE_E_BUSY);
			return 0;
		}
		if (l3_esp_state != AE_ST_ARMED || a != l3_send_crc) {
			rep(r, l3_esp_state, 8);
			return 0;
		}
		l3_loaded_build = b;
		l3_esp_state = AE_ST_LOADING;
		rep(r, l3_esp_state, 0);
		return 0;
	}
	return -1;
}

static int ah_esp_cmd_wait(u32 op, u32 a, u32 max_ms, u32 r[AR_WORDS])
{
	(void)max_ms;
	if (op == AE_OP_ARM) {
		lg("A");
		if (l3_esp == E_ARM_SILENT || l3_esp == E_SILENT)
			return -1;
		if (l3_esp_state != AE_ST_HAVE || a != l3_send_crc) {
			rep(r, l3_esp_state, 7);
			return 0;
		}
		l3_esp_state = AE_ST_ARMED;
		rep(r, l3_esp_state, 0);
		return 0;
	}
	return ah_esp_cmd(op, a, 0, 0, r);
}

/* "Busy" probe: during an FPGA design load the PC sends a file write — like proto_cmd (ldr_gate → apps_busy_gate →
 * files_cmd with files_gate). Result — l3_probe_st. */
static int apps_busy_gate(uint16_t cmd, struct cmd_result *r);   /* ldr_apps.c, below */
static u32 l3_probe, l3_probe_st = 0xFFFF;
static void l3_probe_write(void)
{
	static u8 o[64];
	static const u8 pl[] = { 0, 0, 0, 0, 1, '/', 'a', 'p', 'p', 's', '/', 'P', '.', 'T', 'X', 'T', 0, 'x' };
	struct cmd_result r = { o, 0, 0, 0 };
	int st = ldr_gate(C_FILE_WRITE, &r);
	if (st == OK && l3_probe == 2)
		st = apps_busy_gate(C_FILE_WRITE, &r);
	if (st == OK)
		st = files_cmd(C_FILE_WRITE, pl, sizeof pl, &r);
	l3_probe_st = (u32)st;
}

static void ah_prog(u32 mode, u32 part);
static int ah_esp_send(const u8 *img, u32 n, u32 crc, u32 r[AR_WORDS])
{
	lg("T");
	if (l3_probe)
		l3_probe_write();
	if (l3_esp == E_SEND_SILENT)
		return -1;
	{
		u32 i;
		for (i = 1; i <= 10; i++)              /* ldr_apps_dev.c: after each burst, from the number the module confirmed */
			ah_prog(LDR_UI_P_LOAD, i * 100u);
	}
	l3_send_n = n;
	l3_send_crc = ~crc_update(0xffffffffu, img, n);
	if (l3_esp == E_SEND_REFUSE) {
		l3_esp_state = AE_ST_FAILED;
		rep(r, AE_ST_FAILED, 10);
		return -2;
	}
	l3_esp_state = l3_send_crc == crc ? AE_ST_HAVE : AE_ST_FAILED;
	rep(r, l3_esp_state, l3_esp_state == AE_ST_HAVE ? 0 : 7);
	return 0;
}

static int ah_kind(void)
{
	lg(l3_kind == AK_S9 ? "K9" : l3_kind == AK_STOCK ? "Kst" : "K?");
	return (int)l3_kind;
}

static int ah_lock_set(void)
{
	lg("L+");
	if (l3_kind != AK_S9)
		return -1;
	l3_lock_on = 1;
	return (int)l3_lock_set_res;
}

static int ah_lock_clear(void)
{
	lg("L-");
	if ((int)l3_lock_clear_res < 0)
		return -1;
	l3_lock_on = 0;
	return l3_kind == AK_STOCK ? 1 : 0;
}

static int ah_check_design(u32 build, u8 id[8], u8 sig[8])
{
	u32 i;
	lg("C");
	for (i = 0; i < 8; i++)
		id[i] = sig[i] = 0;
	if (l3_kind != AK_S9 || l3_running != build)
		return -1;
	for (i = 0; i < 8; i++)
		id[i] = (u8)(i & 2 ? 0x5A : 0xA5);
	sig[0] = 'S'; sig[1] = '9'; sig[2] = 0x10; sig[3] = (u8)(build >> 8); sig[4] = (u8)build;
	for (i = 0; i < 7; i++)
		sig[7] ^= sig[i];
	return 0;
}

static void ah_sleep_ms(u32 ms) { l0_tick += ms; }
static u32 l3_prog[64], l3_prog_n;             /* mode << 16 | part, in the order of the calls */
#ifdef LDR_MENU_HOST
static void menu_prog(u32 mode, u32 part, u32 secs);
#endif
static void ah_prog(u32 mode, u32 part)
{
	if (l3_prog_n < 64)
		l3_prog[l3_prog_n++] = mode << 16 | part;
#ifdef LDR_MENU_HOST
	menu_prog(mode, part, 0);
#endif
}

/* L4.1: waiting for the ESP module — a line on the screen (count, the last "remaining, s") and a pause; in the first pause — a probe of PC commands along the same
 * path as proto_cmd (l3a_cmd below): statuses — into l3_wp_st, detail — into l3_wp_det. */
int l3a_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, uint8_t **out, uint32_t *out_len, const char **text, uint32_t *detail);
static u32 l3_wait_notes, l3_wait_left, l3_wait_first, l3_wait_last, l3_wp_on, l3_wp_n;
static uint16_t l3_wp_cmd[16];
static int l3_wp_st[16];
static u32 l3_wp_det[16];
static char l3_wp_text[16][96];
static u8 l3_wp_secret[108];
static u32 l3_wp_secret_n;
int l3a_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, uint8_t **out, uint32_t *out_len, const char **text, uint32_t *detail);
static void ah_wait_note(u32 left_s)
{
	if (!l3_wait_notes++)
		l3_wait_first = l0_tick;
	l3_wait_last = l0_tick;
	l3_wait_left = left_s;
#ifdef LDR_MENU_HOST
	menu_prog(LDR_UI_P_WAIT, (30u - (left_s > 30u ? 30u : left_s)) * 1000u / 30u, left_s);
#endif
}
static void ah_wait_sleep(u32 ms)
{
	if (l3_wp_on) {
		static const u8 pl[] = { 0, 0, 0, 0, 1, '/', 'a', 'p', 'p', 's', '/', 'P', '.', 'T', 'X', 'T', 0, 'x' };
		u32 i;
		l3_wp_on = 0;
		for (i = 0; i < l3_wp_n; i++) {
			u8 *o;
			u32 ol, det = 0;
			const char *t = 0;
			if (l3_wp_cmd[i] == C_ESP_NET_SET && l3_wp_secret_n)   /* 3.1.0 (C-2): a request with a password, in a buffer of its own */
				l3_wp_st[i] = l3a_cmd(l3_wp_cmd[i], l3_wp_secret, l3_wp_secret_n, &o, &ol, &t, &det);
			else
			l3_wp_st[i] = l3a_cmd(l3_wp_cmd[i], pl, sizeof pl, &o, &ol, &t, &det);
			l3_wp_det[i] = det;
			snprintf(l3_wp_text[i], sizeof l3_wp_text[i], "%s", t ? t : "");
		}
	}
	l0_tick += ms;
}
static u32 ah_batt(void) { u32 v = ldr_batt_level(); lg(v == LDR_BATT_UNKNOWN ? "B?" : v >= AE_BATT_MIN ? "B+" : "B-"); return v; }

static void ah_env(struct ldr_bootinfo *bi)
{
	u32 i;
	const char *b = "mcpscope-ldr3";
	for (i = 0; i < 16; i++)
		bi->launcher[i] = *b ? *b++ : 0;
	for (i = 0; i < 4; i++)
		bi->sid[i] = l3_sid[i];
}

static void ah_jump(u32 entry)
{
	lg("J");
	l3_jumped = 1;
	l3_jump_entry = entry;
	ldr_mode = LDR_APP;
}

/* ---- 2.5.0 stock-patch (ldr_stockpatch_dev.c on the device): NOR (2 MB, read only), live program code, state check, restart ---- */
static u8 l3_nor[0x00200000];
static u8 l3_live[0x00095800];                 /* live program code from 0x40000000 */
static u32 l3_nor_fail, l3_sp_state_res, l3_restarted, l3_nor_reads;
static int ah_sp_nor_read(u32 nor, u8 *dst, u32 n)
{
	lg("N");
	l3_nor_reads++;
	if (l3_nor_fail || nor > sizeof l3_nor || n > sizeof l3_nor - nor)
		return -1;
	memcpy(dst, l3_nor + nor, n);
	return 0;
}
static int ah_sp_state(void) { lg("St"); return (int)l3_sp_state_res; }
static const u8 *ah_live(u32 addr)
{
	if (addr < 0x40000000u || addr >= 0x40000000u + sizeof l3_live)
		abort();
	return l3_live + (addr - 0x40000000u);
}
static void ah_sp_go(void)
{
	lg("R");
	l3_restarted = 1;
	ldr_mode = LDR_APP;
}

/* 2.5.0 a read error of the disk root directory (the A5 "*.iso in the root" scan) — injected for tests only */
static u32 l3_root_readdir_fail, l3_dir_is_root;
static int l3_opendir(void *d, const char *p)
{
	l3_dir_is_root = p[0] == '/' && !p[1];
	return ((int (*)(void *, const char *))FW_F_OPENDIR)(d, p);
}
static int l3_readdir(void *d, void *fi)
{
	if (l3_dir_is_root && l3_root_readdir_fail)
		return 1;                                         /* FR_DISK_ERR */
	return ((int (*)(void *, void *))FW_F_READDIR)(d, fi);
}
#undef ff_opendir
#undef ff_readdir
#define ff_opendir l3_opendir
#define ff_readdir l3_readdir

#include "ldr_apps.c"

/* ---- info block layout = fw/core/bootinfo_abi.h ---- */
#define SAME(f) _Static_assert(offsetof(struct ldr_bootinfo, f) == offsetof(struct bootinfo, f), #f)
SAME(magic); SAME(contract); SAME(size); SAME(crc); SAME(launcher); SAME(reason); SAME(tick_ms); SAME(fw_check);
SAME(flags); SAME(app); SAME(app_entry); SAME(app_sum); SAME(app_desc_off); SAME(app_path); SAME(fpga_usercode);
SAME(fpga_jtag_usercode); SAME(fpga_jtag_status); SAME(fpga_image_len); SAME(fpga_image_crc); SAME(fpga_load_ms);
SAME(fpga_id); SAME(fpga_sig); SAME(cal); SAME(cal_crc); SAME(sid); SAME(fb_addr); SAME(fb_w); SAME(fb_h);
SAME(fb_stride); SAME(fb_format); SAME(esp_link); SAME(n_used); SAME(used);
_Static_assert(offsetof(struct ldr_bootinfo, app_dir) == offsetof(struct bootinfo, reserved), "reserved");
_Static_assert(sizeof(struct ldr_bootinfo) == sizeof(struct bootinfo), "size");
_Static_assert(LBI_ADDR == BOOTINFO_ADDR && LBI_DATA == BOOTINFO_DATA && LBI_END == BOOTINFO_END &&
               LBI_MAGIC == BOOTINFO_MAGIC && LBI_CONTRACT == BOOTINFO_CONTRACT, "consts");

/* ---- interface for tests ---- */
void l3a_reset(void)
{
	l1_reset();
	al_msg[0] = 0;
	al_code = 0;
	al_lock_pending = 0;
	al_lock_t = 0;
	al_pend.on = 0;
	al_std_request = 0;
	apps_dirty = 0;
	l3_esp = E_OK;
	l3_esp_state = 0;
	l3_send_n = l3_send_crc = l3_loaded_build = 0;
	l3_kind = AK_STOCK;
	l3_lock_set_res = 0;
	l3_lock_clear_res = 0;
	l3_running = 0;
	l3_after_load = 0xFFFFFFFFu;
	l3_lock_on = 0;
	l3_jumped = 0;
	l3_jump_entry = 0;
	l3_notes = 0;
	l3_log_n = 0;
	l3_log[0] = 0;
	memset(l3_ram + (LBI_ADDR - L3_RAM_BASE), 0xEE, LBI_END - LBI_ADDR);
	memset(al_rep, 0, sizeof al_rep);          /* L4-B */
	al_loaded = 0;
	l3_key_ms = 0xFFFFFFFFu;
	l3_status_n = 0;
	l3_esp_up_at = 0;                          /* L4.1 */
	l3_wait_notes = l3_wait_left = l3_wait_first = l3_wait_last = l3_wp_on = l3_wp_n = 0;
	al_esp_starting = 0;
	l3_nor_fail = l3_sp_state_res = l3_restarted = l3_nor_reads = l3_root_readdir_fail = 0;   /* 2.5.0 */
}

/* ---- 2.5.0 stock-patch ---- */
void l3a_nor_put(u32 off, const u8 *d, u32 n) { memcpy(l3_nor + off, d, n); }
void l3a_live_put(u32 off, const u8 *d, u32 n) { memcpy(l3_live + off, d, n); }
void l3a_sp_set(u32 nor_fail, u32 state_res) { l3_nor_fail = nor_fail; l3_sp_state_res = state_res; }
void l3a_root_readdir_fail(u32 on) { l3_root_readdir_fail = on; }
u32 l3a_sp_restarted(u32 *nor_reads) { *nor_reads = l3_nor_reads; return l3_restarted; }

/* ---- L4.1: waiting for the ESP module after power-on ---- */
void l3a_esp_up_at(u32 t) { l3_esp_up_at = t; }
u32 l3a_tick(void) { return l0_tick; }
void l3a_set_tick(u32 t) { l0_tick = t; }
u32 l3a_wait_info(u32 *o) { o[0] = l3_wait_notes; o[1] = l3_wait_left; o[2] = l3_wait_first; o[3] = l3_wait_last; o[4] = al_esp_starting; return l3_status_n; }
void l3a_wait_secret(const u8 *p, u32 n) { l3_wp_secret_n = n <= sizeof l3_wp_secret ? n : 0; memcpy(l3_wp_secret, p, l3_wp_secret_n); }
u32 l3a_wait_secret_left(void) { u32 i, k = 0; for (i = 0; i < sizeof l3_wp_secret; i++) k += l3_wp_secret[i] != 0; return k; }
void l3a_wait_probe(const uint16_t *cmds, u32 n) { u32 i; l3_wp_n = n < 16 ? n : 16; for (i = 0; i < l3_wp_n; i++) l3_wp_cmd[i] = cmds[i]; l3_wp_on = 1; }
int l3a_wait_probe_res(u32 i, u32 *det, char *text) { *det = l3_wp_det[i]; memcpy(text, l3_wp_text[i], 96); return l3_wp_st[i]; }

void l3a_esp(u32 mode) { l3_esp = mode; }
void l3a_design(u32 kind, u32 running, int lock_set_res, int lock_clear_res, u32 after_load)
{
	l3_kind = kind;
	l3_running = running;
	l3_lock_set_res = (u32)lock_set_res;
	l3_lock_clear_res = (u32)lock_clear_res;
	l3_after_load = after_load;
}
const char *l3a_log(void) { return l3_log; }
const char *l3a_msg(void) { al_key_sync(); return al_msg; }   /* L4-B: like loader.c (screen, GET_STATUS) */
u32 l3a_code(void) { return al_code; }
u32 l3a_lock_pending(void) { return al_lock_pending; }
u32 l3a_lock_on(void) { return l3_lock_on; }
u32 l3a_jumped(u32 *entry) { *entry = l3_jump_entry; return l3_jumped; }
u32 l3a_scans(void) { return apps_scans; }
u32 l3a_other_busy(void) { return ldr_other_busy; }
u32 l3a_std_request(void) { return al_std_request; }
u32 l3a_dirty(void) { return apps_dirty; }
int l3a_menu_need(u32 built, u32 now, int busy) { return apps_menu_need(built, now, busy); }
/* mode 1 — probe only through files_cmd (files_gate of L3-B), 2 — also apps_busy_gate (proto_cmd); → probe status */
void l3a_probe(u32 mode) { l3_probe = mode; l3_probe_st = 0xFFFF; }
u32 l3a_probe_st(void) { return l3_probe_st; }
void l3a_ram(u32 addr, u32 n, u8 *out) { memcpy(out, ah_ram(addr), n); }

/* A command like the loader's proto_cmd (loader.c): ldr_gate → apps_busy_gate → LOADER_UPDATE[_STAT] / APP_LIST /
 * APP_START → files_cmd → apps_note_cmd. The other "device memory only" ones (GET_INFO etc.) — OK without data. */
int l3a_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, uint8_t **out, uint32_t *out_len, const char **text,
            uint32_t *detail)
{
	static u8 o[MAX_RESP];
	struct cmd_result r = { o, 0, 0, 0 };
	int st;

	l1_crc();
	*out = o;
	if ((st = apps_wait_gate(cmd, &r)) != OK) {          /* L4.1: like loader.c proto_cmd — first */
		ldr_esp_refused_early(cmd, p, n);                /* 3.1.0 (C-2): as loader.c */
		*out_len = r.out_len;
		*text = r.text;
		*detail = r.detail;
		return st;
	}
	if (cmd >= C_ESP_FIRST && cmd <= C_ESP_LAST_USED) {   /* L2: like loader.c proto_cmd — before ldr_gate, own admission per the loader spec */
		ep_sync();
		st = proto_esp_cmd(cmd, p, n, &r, l0_tick);
		*out_len = r.out_len;
		*text = r.text;
		*detail = r.detail;
		return st;
	}
	st = ldr_gate(cmd, &r);
	if (st == OK)
		st = apps_busy_gate(cmd, &r);
	if (st == OK) {
		switch (cmd) {
		case C_LOADER_UPDATE:
		case C_LOADER_UPDATE_STAT:
			st = upd_cmd(cmd, CH_USB, &r, l0_tick);
			break;
		case C_APP_LIST_CMD:
		case C_APP_START_CMD:
			st = apps_cmd(cmd, p, n, &r);
			break;
		case C_APP_DELETE:                 /* L2-B: like loader.c proto_cmd */
		case C_APP_DELETE_STAT:
			st = delq_cmd(cmd, p, n, CH_USB, &r, l0_tick);
			break;
		case C_GET_INFO_: case C_GET_STATUS_: case C_BATTERY_: case C_MEM_READ_:
			break;
		default:
			st = files_cmd(cmd, p, n, &r);
			apps_note_cmd(cmd, st, l0_tick);
		}
	}
	*out_len = r.out_len;
	*text = r.text;
	*detail = r.detail;
	return st;
}

int l3a_run_pending(void) { l1_crc(); return apps_run_pending(); }
int l3a_launch(const char *dir, const char *kind, u32 reason)
{
	l1_crc();
	return apps_launch(dir, a_len(dir), kind, a_len(kind), reason);
}
int l3a_lock_poll(u32 now) { return apps_lock_poll(now); }

/* ---- L4-B (loader spec, key after failed boot) ---- */
u32 l3a_key_ms(void) { return l3_key_ms; }
u32 l3a_status_detail(void) { return ldr_key_held() ? AL_KEY_HELD : apps_status_detail(); }   /* like loader.c GET_STATUS */
u32 l3a_list_status(void) { static u8 o[MAX_RESP]; apps_list(o, ldr_mode, al_pend.on); return o[1]; }
/* Like loader.c run_menu: the operator chose "retry" — launch of the same FPGA design (touch). → AL_* or 0xFFFF — there was no retry. */
int l3a_key_retry(void)
{
	char kd[KH_DIR_MAX], kk[KH_KIND_MAX];
	u32 kdl, kkl;

	l1_crc();
	if (!ldr_key_take_retry(kd, &kdl, kk, &kkl))
		return 0xFFFF;
	return apps_launch(kd, kdl, kk, kkl, LBI_REASON_SCREEN);
}

/* Parse APP.INF from a buffer (without files): → 0 / −1, reason and fields. */
int l3a_parse(const char *b, u32 n, char *reason, u32 *nd)
{
	static struct app_info a;
	memset(&a, 0, sizeof a);
	a.dflt = 0xFF;
	int r = ap_parse(&a, b, n);
	memcpy(reason, a.reason, sizeof a.reason);
	*nd = a.n_designs;
	return r;
}

/* Entry info after the scan: → 0 / −1 none. out: state, flags, n_designs, dflt, ds[8] */
int l3a_get(const char *dir, char *reason, char *name, u32 *out)
{
	u32 j;
	int i;

	l1_crc();
	apps_scan();
	i = apps_find(dir, a_len(dir));
	if (i < 0)
		return -1;
	memcpy(reason, apps[i].reason, sizeof apps[i].reason);
	memcpy(name, apps[i].name, sizeof apps[i].name);
	out[0] = apps[i].state; out[1] = apps[i].flags; out[2] = apps[i].n_designs; out[3] = apps[i].dflt;
	for (j = 0; j < APP_DESIGNS_MAX; j++)
		out[4 + j] = apps[i].d[j].st;
	return 0;
}

/* Menu: folders in display order (per the loader spec, menu), separated by "\n"; the icon of the first whole one — into icon (4,608 bytes). */
u32 l3a_menu(char *out, u32 cap)
{
	u32 i, used = 0;

	l1_crc();
	apps_scan();
	out[0] = 0;
	for (i = 0; i < n_apps; i++)
		if (apps_in_menu(app_order[i])) {
			const char *d = apps[app_order[i]].dir;
			u32 l = a_len(d);
			if (used + l + 2 >= cap)
				break;
			memcpy(out + used, d, l);
			used += l;
			out[used++] = '\n';
			out[used] = 0;
		}
	return n_apps;
}

int l3a_icon(const char *dir, u8 *out)
{
	int i;
	apps_scan();
	i = apps_find(dir, a_len(dir));
	if (i < 0 || !(apps[i].flags & AF_ICON))
		return -1;
	{
		char p[APP_PATH_MAX];
		u32 br = 0;
		if (ap_path(p, apps[i].dir, apps[i].icon, a_len(apps[i].icon)) || ff_open(ffil, p, FA_READ) != 0)
			return -1;
		ff_read(ffil, out, APP_ICON_BYTES, &br);
		ff_close(ffil);
		return br == APP_ICON_BYTES ? 0 : -1;
	}
}

/* The menu fields of one folder: n = {color, has_icon96, state, index}; data, the picture and the text (apps_about).
 * -> length of the text, -1 no text, -2 no such folder. */
int l3a_look(const char *dir, u32 n[4], char *data, u8 *icon, char *about)
{
	const char *t;
	int i;

	l1_crc();
	apps_scan();
	i = apps_find(dir, a_len(dir));
	if (i < 0)
		return -2;
	n[0] = apps[i].color; n[1] = apps[i].has_icon96; n[2] = apps[i].state; n[3] = (u32)i;
	memcpy(data, apps[i].data, sizeof apps[i].data);
	if (apps[i].has_icon96)
		memcpy(icon, app_icon96[i], APP_ICON96_BYTES);
	t = apps_about((u32)i);
	if (!t)
		return -1;
	strcpy(about, t);
	return (int)strlen(t);
}

int l3a_about_at(u32 i)                     /* 1 - apps_about(i) gives a text, without a new scan */
{
	return apps_about(i) != 0;
}

#ifdef LDR_MENU_HOST                       /* return 1 of L4-S: menu tick on the real gates of src/ldr_menu.c (host/menumodel.py) */
#include "menu_host.c"
#endif
