/* App folders, descriptions, states, APP_LIST, FPGA design choice and the start state machine — mcpscope loader, stage L3 (new).
 * Built both for the device (included in loader.c after ldr_files.c and ldr_upd.c) and for the PC (host/l3a/files.c over the disk
 * model L0-B). Needed from the including file: u8/u16/u32, REG32, FW_TICK_MS, ff_* and the buffers ffil/fbuf/fdir/finf (ldr_files.c),
 * crc_update/crc32_table, p32, ldr_other_busy (ldr_upd.c) and the ah_* functions (below: device — ldr_apps_dev.c, PC — a substitute).
 * Sources: the disk layout spec (layout, names, APP.INF, ICON.565, states); the loader spec (menu item order,
 * start steps 1–7, APP_LIST, APP_START); the ESP module spec (FPGA design load: basis — loader_c4.c r7j c4_load_fpga_do,
 * patch/plugin/loader_c4.c:418-580, commit 6270317); the FPGA/CPU spec (power-key lock); the calibration spec (calibrations).
 * Each interpretation where the spec is silent is marked "interp. P-N". */
#include "ldr_apps.h"

/* ---- from the including file (device: ldr_apps_dev.c; PC: host/l3a/files.c) ---- */
static u32 ah_batt(void);                                    /* 0…10 by own measurement; LDR_BATT_UNKNOWN — not measured */
static int ah_esp_cmd(u32 op, u32 a, u32 b, u32 c, u32 r[AR_WORDS]);    /* kind 8 command, up to 3 attempts -> 0 / −1 */
static int ah_esp_cmd_wait(u32 op, u32 a, u32 max_ms, u32 r[AR_WORDS]); /* STATUS/ARM until a reply, no longer than max_ms */
static int ah_esp_send(const u8 *img, u32 n, u32 crc, u32 r[AR_WORDS]); /* kind 7 pieces: 0 — the ESP module confirmed everything;
                                                                            −1 the ESP module is silent; −2 the ESP module refused (r) */
static int ah_kind(void);                                    /* AK_*: S9 / surely stock / unknown (FPGA design load step 4) */
static int ah_lock_set(void);                                /* 0x006C = 1 for an identified S9 and the bit re-read: 0; otherwise −1 */
static int ah_lock_clear(void);                              /* 0 cleared, 1 stock FPGA design, −1 not cleared / not identified */
static int ah_check_design(u32 build, u8 id[8], u8 sig[8]);   /* S9, a card from the list, build number = build: 0; −1 */
static void ah_sleep_ms(u32 ms);
static void ah_prog(u32 mode, u32 part);                     /* 3.0.0: progress on the tile: LDR_UI_P_*, 0…1000 of the bar */
static void ah_wait_note(u32 left_s);                        /* L4.1: "Module starts" on the tile, left_s s left */
static void ah_wait_sleep(u32 ms);                           /* L4.1: ESP module wait pause, PC requests over USB are answered by apps_wait_gate */
static void ah_env(struct ldr_bootinfo *bi);                 /* build string, fw_check, SID, screen buffer, USB, charging */
static u8 *ah_ram(u32 addr);                                 /* device memory at an address (PC — memory model) */
static void ah_jump(u32 entry);                              /* step 7; on the device it does not return */
/* 2.5.0: stock-patch folders (ldr_stockpatch.c — logic; device part ldr_stockpatch_dev.c, PC part host/l3a/files.c) */
static int ah_sp_nor_read(u32 nor, u8 *dst, u32 n);          /* stock spi_flash_read, NOR is only read: 0 / −1 */
static int ah_sp_state(void);                                /* A6: watchdog not armed, CSI base as expected: 0 / −1 */
static const u8 *ah_live(u32 addr);                          /* live program code in RAM (A13) */
static void ah_sp_go(void);                                  /* A15–A16 and the restart routine; on the device it does not return */
struct app_info;
static int sp_parse(struct app_info *a, const char *b, u32 n);
static int sp_check(struct app_info *a, int to_ram);
static int sp_launch(struct app_info *a);

/* ---- state ---- */
static struct app_info apps[APPS_MAX];
static u8 app_icon96[APPS_MAX][APP_ICON96_BYTES] __attribute__((aligned(4)));   /* 3.0.0: key icon96 */
static u8 app_about[APP_ABOUT_MAX + 1];                      /* 3.0.0: text of one entry, filled by apps_about */
static u8 app_order[APPS_MAX];                               /* entries by folder name ("by folder name") */
static u32 n_apps, apps_truncated, apps_scans;
static char al_msg[96];                                      /* last start refusal: screen, APP_LIST, GET_STATUS */
static u32 al_code;                                          /* AL_* of the last refusal */
static u32 al_lock_pending, al_lock_t;                        /* the 0x006C lock may be set — start is forbidden until it is cleared */
static u32 al_rep[AR_WORDS];                                 /* last ESP module reply */
static u32 al_loaded;                                        /* L4-B: this start reached LOAD, and the ESP module gave the DONE/FAILED outcome */
static char al_kind_used[APP_KIND_MAX + 1];                   /* L4-B: FPGA design kind of this start (for the key question) */
static void al_key_sync(void);                               /* L4-B: below, next to al_key_after */
static u32 al_esp_starting;                                  /* L4.1: waiting for the ESP module after power-on is in progress (Ch-011) */
_Static_assert(KH_DIR_MAX == APP_FNAME_MAX + 1 && KH_KIND_MAX == APP_KIND_MAX + 1, "ldr_key.c sizes");
static char inf_buf[APP_INF_MAX + 1];

/* ---- strings ---- */
static u32 a_len(const char *s)
{
	u32 n = 0;
	while (s[n])
		n++;
	return n;
}

static char *a_cat(char *d, const char *s, char *end)
{
	while (*s && d + 1 < end)
		*d++ = *s++;
	*d = 0;
	return d;
}

static char *a_catn(char *d, const char *s, u32 n, char *end)
{
	while (n-- && *s && d + 1 < end)
		*d++ = *s++;
	*d = 0;
	return d;
}

static char *a_hex(char *d, u32 v, int digits, char *end)
{
	static const char h[] = "0123456789ABCDEF";
	while (digits-- > 0 && d + 1 < end)
		*d++ = h[(v >> (4 * digits)) & 15];
	*d = 0;
	return d;
}

static char *a_dec(char *d, u32 v, char *end)
{
	char t[12];
	int n = 0;

	do
		t[n++] = (char)('0' + v % 10);
	while ((v /= 10) && n < 11);
	while (n && d + 1 < end)
		*d++ = t[--n];
	*d = 0;
	return d;
}

static int a_eq(const char *a, u32 al, const char *b)       /* a[0..al) = string b */
{
	u32 i;
	for (i = 0; i < al; i++)
		if (!b[i] || a[i] != b[i])
			return 0;
	return !b[al];
}

static void a_copy(char *d, const char *s, u32 n, u32 cap)   /* n characters (not more than cap − 1) + NUL */
{
	u32 i;
	for (i = 0; i < n && i + 1 < cap; i++)
		d[i] = s[i];
	d[i] = 0;
}

static int a_cmp(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return (int)(u8)*a - (int)(u8)*b;
}

/* ---- names ---- */
static int ap_dir_ok(const char *s)                          /* folder name: 1–8 characters A–Z 0–9 _ */
{
	u32 n = a_len(s), i;

	if (n < 1 || n > APP_DIR_MAX)
		return 0;
	for (i = 0; i < n; i++)
		if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
			return 0;
	return 1;
}

/* Path inside the app folder (values of firmware, icon, design.*): characters A–Z a–z 0–9 _ . -, for an FPGA design also "/";
 * a component is 1–48 characters, not ".", not "..", does not end with a dot; no "//", no "/" at the start or at the end; ".iso" nowhere
 * (in any case). Space, ":", "\", "~", bytes >= 0x80 are not among the allowed characters — forbidden by themselves. */
static int ap_rel_ok(const char *s, u32 n, int slash)
{
	u32 i, comp = 0;

	if (n < 1 || n >= APP_PATH_MAX)
		return 0;
	for (i = 0; i < n; i++) {
		char c = s[i];
		if (c == '/') {
			if (!slash || !comp || s[i - 1] == '.')
				return 0;                    /* "//", "/" at the start, a component on "." (and ".", "..") */
			comp = 0;
			continue;
		}
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
		      c == '-'))
			return 0;
		if (++comp > APP_FNAME_MAX)
			return 0;
		if (c == '.' && i + 4 <= n && (s[i + 1] | 0x20) == 'i' && (s[i + 2] | 0x20) == 's' && (s[i + 3] | 0x20) == 'o')
			return 0;
	}
	return comp && s[n - 1] != '.';
}

static int ap_hexval(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* FPGA design file: the last component is <8 hex digits>.FPG. -> 0 and the build number, −1. */
static int ap_design_name(const char *s, u32 n, u32 *build)
{
	const char *b = s + n;
	u32 i, v = 0;

	while (b > s && b[-1] != '/')
		b--;
	if (s + n - b != 12 || b[8] != '.' || (b[9] | 0x20) != 'f' || (b[10] | 0x20) != 'p' || (b[11] | 0x20) != 'g')
		return -1;
	for (i = 0; i < 8; i++) {
		int h = ap_hexval(b[i]);
		if (h < 0)
			return -1;
		v = v << 4 | (u32)h;
	}
	*build = v;
	return 0;
}

/* "/apps/<NAME>/<rel>" into out (APP_PATH_MAX). -> 0, −1 longer than 128 bytes. */
static int ap_path(char *out, const char *dir, const char *rel, u32 rl)
{
	char *d = out, *e = out + APP_PATH_MAX;

	if (6 + a_len(dir) + 1 + rl >= APP_PATH_MAX)
		return -1;
	d = a_cat(d, APPS_ROOT "/", e);
	d = a_cat(d, dir, e);
	d = a_cat(d, "/", e);
	a_catn(d, rel, rl, e);
	return 0;
}

/* ---- APP.INF ---- */
struct inf_line {
	const char *k, *v;
	u32 kl, vl, no;
};

/* The next key=value line starting at *pos; lines with "#" are skipped. -> 1 line, 0 end, −1 error (why).
 * A line ends with LF or the end of the file (interp. P-2); CR is allowed only right before LF; characters — 0x20…0x7E;
 * a line without "=" (including an empty one) and an empty key are an error (interp. P-2). */
static int inf_next(const char *b, u32 n, u32 *pos, struct inf_line *L, const char **why)
{
	while (*pos < n) {
		u32 s = *pos, e = s, ce, i;

		while (e < n && b[e] != '\n')
			e++;
		*pos = e < n ? e + 1 : n;
		L->no++;
		ce = e;
		if (ce > s && b[ce - 1] == '\r' && e < n)
			ce--;
		for (i = s; i < ce; i++)
			if ((u8)b[i] < 0x20 || (u8)b[i] > 0x7E) {
				*why = "APP.INF: character outside 0x20..0x7E";
				return -1;
			}
		if (ce > s && b[s] == '#')
			continue;
		for (i = s; i < ce && b[i] != '='; i++)
			;
		if (i == ce) {
			*why = "APP.INF: line without '='";
			return -1;
		}
		if (i == s) {
			*why = "APP.INF: empty key";
			return -1;
		}
		L->k = b + s;
		L->kl = i - s;
		L->v = b + i + 1;
		L->vl = ce - i - 1;
		return 1;
	}
	return 0;
}

/* How many lines with the key pre+key (key may be 0); the value of the last one — in *v, *vl. */
static u32 inf_find(const char *b, u32 n, const char *pre, const char *key, u32 kl, const char **v, u32 *vl)
{
	struct inf_line L;
	const char *why = 0;
	u32 pos = 0, cnt = 0, pl = a_len(pre);

	L.no = 0;
	while (inf_next(b, n, &pos, &L, &why) > 0) {
		if (L.kl != pl + kl)
			continue;
		{
			u32 i, same = 1;
			for (i = 0; i < pl && same; i++)
				same = L.k[i] == pre[i];
			for (i = 0; i < kl && same; i++)
				same = L.k[pl + i] == key[i];
			if (!same)
				continue;
		}
		cnt++;
		*v = L.v;
		*vl = L.vl;
	}
	return cnt;
}

static char ap_why_buf[APP_REASON_MAX + 1];

static int ap_bad(struct app_info *a, const char *what, const char *key)
{
	char *d = a->reason, *e = a->reason + sizeof a->reason;

	d = a_cat(d, what, e);
	if (key) {
		if (d > a->reason && d[-1] != '.')
			d = a_cat(d, " ", e);
		a_cat(d, key, e);
	}
	a->state = AS_DAMAGED;
	return -1;
}

/* One required key (exactly one line). -> 0 and the value; −1 (reason in a). */
static int ap_one(struct app_info *a, const char *b, u32 n, const char *key, const char **v, u32 *vl)
{
	u32 c = inf_find(b, n, key, 0, 0, v, vl);

	if (!c)
		return ap_bad(a, "APP.INF: missing key", key);
	if (c > 1)
		return ap_bad(a, "APP.INF: key given twice:", key);
	return 0;
}

/* Optional key: 0 absent, 1 present (value), −1 twice. */
static int ap_opt(struct app_info *a, const char *b, u32 n, const char *key, const char **v, u32 *vl)
{
	u32 c = inf_find(b, n, key, 0, 0, v, vl);

	if (c > 1)
		return ap_bad(a, "APP.INF: key given twice:", key);
	return c ? 1 : 0;
}

/* "<decimal length>,<CRC-32 8 hex digits>" (values of sum.<path> and, 2.5.0, base). -> 0, −1 bad value. */
static int ap_lencrc(const char *v, u32 vl, u32 *len, u32 *crc)
{
	u32 i, l = 0, x = 0, digits = 0;

	for (i = 0; i < vl && v[i] >= '0' && v[i] <= '9'; i++) {
		if (l > 429496729u || (l == 429496729u && v[i] > '5'))
			return -1;
		l = l * 10 + (u32)(v[i] - '0');
		digits++;
	}
	if (!digits || i + 9 != vl || v[i] != ',')
		return -1;
	for (i++; i < vl; i++) {
		int h = ap_hexval(v[i]);
		if (h < 0)
			return -1;
		x = x << 4 | (u32)h;
	}
	*len = l;
	*crc = x;
	return 0;
}

/* sum.<path>=<decimal length>,<CRC-32 8 hex digits> (example: "sum.APP.BIN=226408,D4648540"). */
static int ap_sum(struct app_info *a, const char *b, u32 n, const char *path, u32 *len, u32 *crc)
{
	const char *v = 0;
	u32 vl = 0, c = inf_find(b, n, "sum.", path, a_len(path), &v, &vl);

	if (!c)
		return ap_bad(a, "APP.INF: missing key sum.", path);
	if (c > 1)
		return ap_bad(a, "APP.INF: key given twice: sum.", path);
	if (ap_lencrc(v, vl, len, crc))
		return ap_bad(a, "APP.INF: bad value of sum.", path);
	return 0;
}

/* ---- 3.0.0: optional keys of the menu. None of them marks the app as damaged: a key absent, given twice or with a wrong value
 * (for a file key: also no single good sum. line) leaves the field empty. ---- */
static int ap_soft(const char *b, u32 n, const char *key, u32 max, const char **v, u32 *vl)
{
	return inf_find(b, n, key, 0, 0, v, vl) == 1 && *vl >= 1 && *vl <= max;
}

static void ap_soft_file(const char *b, u32 n, const char *key, char name[APP_FNAME_MAX + 1], u32 *len, u32 *crc)
{
	const char *v = 0, *s = 0;
	u32 vl = 0, sl = 0;

	if (ap_soft(b, n, key, APP_FNAME_MAX, &v, &vl) && ap_rel_ok(v, vl, 0) && inf_find(b, n, "sum.", v, vl, &s, &sl) == 1 &&
	    !ap_lencrc(s, sl, len, crc))
		a_copy(name, v, vl, APP_FNAME_MAX + 1);
}

static void ap_look(struct app_info *a, const char *b, u32 n)
{
	const char *v = 0;
	u32 vl = 0;

	if (ap_soft(b, n, "color", 1, &v, &vl) && v[0] >= '1' && v[0] <= (char)('0' + APP_COLOR_MAX))
		a->color = (u8)(v[0] - '0');
	if (ap_soft(b, n, "data", APP_DATA_MAX, &v, &vl))
		a_copy(a->data, v, vl, sizeof a->data);
	ap_soft_file(b, n, "icon96", a->icon96, &a->icon96_len, &a->icon96_crc);
	ap_soft_file(b, n, "about", a->about, &a->about_len, &a->about_crc);
}

/* Parse APP.INF (buffer b, n <= 2048) into a. -> 0 parsed (state is not touched), −1 — damaged (a->reason). */
static int ap_parse(struct app_info *a, const char *b, u32 n)
{
	struct inf_line L;
	const char *why = 0, *v = 0;
	u32 pos = 0, vl = 0, i, j;
	int r;

	L.no = 0;
	while ((r = inf_next(b, n, &pos, &L, &why)) > 0)
		;
	if (r < 0) {
		char *d = ap_why_buf, *e = ap_why_buf + sizeof ap_why_buf;
		d = a_cat(d, why, e);
		d = a_cat(d, ", line ", e);
		a_dec(d, L.no, e);
		return ap_bad(a, ap_why_buf, 0);
	}
	if (ap_one(a, b, n, "format", &v, &vl) || !a_eq(v, vl, "1"))
		return a->state == AS_DAMAGED ? -1 : ap_bad(a, "APP.INF: format is not 1", 0);
	if (ap_one(a, b, n, "name", &v, &vl))
		return -1;
	if (vl < 1 || vl > APP_NAME_MAX)
		return ap_bad(a, "APP.INF: bad value of", "name");
	a_copy(a->name, v, vl, sizeof a->name);
	if (ap_one(a, b, n, "text", &v, &vl))
		return -1;
	if (vl > APP_TEXT_MAX)
		return ap_bad(a, "APP.INF: text longer than 60", 0);
	if (!vl)                                             /* the key is required — an empty value is not accepted */
		return ap_bad(a, "APP.INF: bad value of", "text");
	a_copy(a->text, v, vl, sizeof a->text);
	if (ap_one(a, b, n, "version", &v, &vl))
		return -1;
	if (vl < 1 || vl > APP_VERSION_MAX)
		return ap_bad(a, "APP.INF: bad value of", "version");
	a_copy(a->version, v, vl, sizeof a->version);
	ap_look(a, b, n);                                    /* 3.0.0: both kinds of folder */
	/* 2.5.0: kind — absent or "app": an app folder as before; "stock-patch": a variant of the factory firmware (ldr_stockpatch.c) */
	if ((r = ap_opt(a, b, n, "kind", &v, &vl)) < 0)
		return -1;
	if (r && a_eq(v, vl, SP_KIND)) {
		a->flags |= AF_STOCK_PATCH;
		return sp_parse(a, b, n);
	}
	if (r && !a_eq(v, vl, "app"))
		return ap_bad(a, "APP.INF: unknown kind", 0);
	if (ap_one(a, b, n, "firmware", &v, &vl))
		return -1;
	if (!ap_rel_ok(v, vl, 0))
		return ap_bad(a, "APP.INF: bad value of", "firmware");
	a_copy(a->fw, v, vl, sizeof a->fw);
	if ((r = ap_opt(a, b, n, "icon", &v, &vl)) < 0)
		return -1;
	if (r) {
		if (!ap_rel_ok(v, vl, 0))
			return ap_bad(a, "APP.INF: bad value of", "icon");
		a_copy(a->icon, v, vl, sizeof a->icon);
	}
	if ((r = ap_opt(a, b, n, "cal", &v, &vl)) < 0)
		return -1;
	if (r && a_eq(v, vl, "required"))
		a->flags |= AF_CAL_REQ;
	else if (r && !a_eq(v, vl, "optional"))
		return ap_bad(a, "APP.INF: bad value of", "cal");
	if ((r = ap_opt(a, b, n, "tmp", &v, &vl)) < 0)
		return -1;
	if (r && a_eq(v, vl, "1"))
		a->flags |= AF_TMP;
	else if (r && !a_eq(v, vl, "0"))
		return ap_bad(a, "APP.INF: bad value of", "tmp");
	/* design.<KIND>=<path>: kind 1–15 characters A–Z 0–9 _ (interp. P-4); not more than APP_DESIGNS_MAX lines (interp. P-1) */
	pos = 0;
	L.no = 0;
	while (inf_next(b, n, &pos, &L, &why) > 0) {
		struct app_design *dd;
		if (L.kl < 7 || !(L.k[0] == 'd' && L.k[1] == 'e' && L.k[2] == 's' && L.k[3] == 'i' && L.k[4] == 'g' &&
		                  L.k[5] == 'n' && L.k[6] == '.'))
			continue;
		if (L.kl == 7 || L.kl - 7 > APP_KIND_MAX)
			return ap_bad(a, "APP.INF: bad design kind", 0);
		for (i = 7; i < L.kl; i++)
			if (!((L.k[i] >= 'A' && L.k[i] <= 'Z') || (L.k[i] >= '0' && L.k[i] <= '9') || L.k[i] == '_'))
				return ap_bad(a, "APP.INF: bad design kind", 0);
		for (j = 0; j < a->n_designs; j++)
			if (a_eq(L.k + 7, L.kl - 7, a->d[j].kind))
				return ap_bad(a, "APP.INF: key given twice: design.", a->d[j].kind);
		if (a->n_designs >= APP_DESIGNS_MAX)
			return ap_bad(a, "APP.INF: more than 8 designs", 0);
		dd = &a->d[a->n_designs];
		a_copy(dd->kind, L.k + 7, L.kl - 7, sizeof dd->kind);
		if (!ap_rel_ok(L.v, L.vl, 1) || ap_design_name(L.v, L.vl, &dd->build))
			return ap_bad(a, "APP.INF: bad value of design.", dd->kind);
		a_copy(dd->path, L.v, L.vl, sizeof dd->path);
		dd->st = DS_MISSING;
		a->n_designs++;
	}
	a->dflt = 0xFF;
	if ((r = ap_opt(a, b, n, "design_default", &v, &vl)) < 0)
		return -1;
	if (!r && a->n_designs)
		return ap_bad(a, "APP.INF: missing key", "design_default");
	if (r) {
		for (j = 0; j < a->n_designs && !a_eq(v, vl, a->d[j].kind); j++)
			;
		if (j == a->n_designs)
			return ap_bad(a, "APP.INF: design_default names no design", 0);
		a->dflt = (u8)j;
	}
	/* sum.<path> — required for the firmware, the icon and each FPGA design */
	if (ap_sum(a, b, n, a->fw, &a->fw_len, &a->fw_crc))
		return -1;
	if (a->icon[0] && ap_sum(a, b, n, a->icon, &a->icon_len, &a->icon_crc))
		return -1;
	for (j = 0; j < a->n_designs; j++)
		if (ap_sum(a, b, n, a->d[j].path, &a->d[j].len, &a->d[j].crc))
			return -1;
	return 0;
}

/* ---- app files ---- */
static u32 ap_fsize(void) { return fsize(ffil); }

/* Length and CRC-32 of a file. -> DS_OK, DS_MISSING, DS_IO. */
static int ap_file_crc(const char *path, u32 *len, u32 *crc)
{
	u32 br = 0, c = 0xffffffffu, got = 0;
	int r;

	if (ff_open(ffil, path, FA_READ) != 0)
		return DS_MISSING;
	*len = ap_fsize();
	while ((r = ff_read(ffil, fbuf, sizeof fbuf, &br)) == 0 && br) {
		c = crc_update(c, fbuf, br);
		got += br;
	}
	ff_close(ffil);
	if (r || got != *len)
		return DS_IO;
	*crc = ~c;
	return DS_OK;
}

/* Firmware header v2 (start_app r7j checks, patch/plugin/launcher.c:401-410). -> 0 valid. */
static int ap_hdr_ok(const u32 *h, u32 file_len)
{
	return h[0] == APP_MAGIC && h[1] == APP_HDR_VERSION && h[2] >= APP_LO && h[3] && !(h[3] & 3) &&
	       h[3] <= APP_HI - APP_LO && h[2] <= APP_HI - h[3] && h[4] < h[3] && file_len == APP_HDR_BYTES + h[3];
}

/* Firmware: length and CRC-32 against sum., header, sum of the body words ("whole" state). Reads as a stream through fbuf;
 * ram != 0 — the body is put into memory at the load address (start step 1), and the sum and CRC are computed over what was put. */
static int ap_check_fw(struct app_info *a, int to_ram)
{
	char p[APP_PATH_MAX];
	u32 h[APP_HDR_BYTES / 4], br = 0, len, c = 0xffffffffu, sum = 0, left, k, i;
	u8 *dst = 0;

	if (ap_path(p, a->dir, a->fw, a_len(a->fw)) || ff_open(ffil, p, FA_READ) != 0)
		return ap_bad(a, "firmware file missing", 0);
	len = ap_fsize();
	if (len != a->fw_len) {
		ff_close(ffil);
		return ap_bad(a, "firmware length does not match", 0);
	}
	if (ff_read(ffil, h, sizeof h, &br) != 0 || br != sizeof h || !ap_hdr_ok(h, len)) {
		ff_close(ffil);
		/* the header cannot be read or is invalid: if the CRC does not match either — that is what is reported (menu example) */
		if (ap_file_crc(p, &len, &c) == DS_OK && c != a->fw_crc)
			return ap_bad(a, "firmware checksum does not match", 0);
		return ap_bad(a, "firmware header not valid", 0);
	}
	c = crc_update(c, (const u8 *)h, sizeof h);
	if (to_ram)
		dst = ah_ram(h[2]);
	for (left = h[3]; left; left -= k) {
		u8 *q = dst ? dst + (h[3] - left) : fbuf;
		k = left < sizeof fbuf ? left : sizeof fbuf;
		if (ff_read(ffil, q, k, &br) != 0 || br != k) {
			ff_close(ffil);
			return ap_bad(a, "firmware read error", 0);
		}
		c = crc_update(c, q, k);
		for (i = 0; i < k; i += 4)
			sum += (u32)q[i] | (u32)q[i + 1] << 8 | (u32)q[i + 2] << 16 | (u32)q[i + 3] << 24;
	}
	ff_close(ffil);
	if (~c != a->fw_crc)
		return ap_bad(a, "firmware checksum does not match", 0);
	if (sum != h[5])
		return ap_bad(a, "firmware word sum does not match", 0);
	a->fw_load = h[2];
	a->fw_size = h[3];
	a->fw_entry = h[4];
	a->fw_sum = h[5];
	return 0;
}

static void ap_check_design(struct app_info *a, u32 j)
{
	char p[APP_PATH_MAX];
	u32 len = 0, crc = 0;
	struct app_design *d = &a->d[j];
	int r;

	if (ap_path(p, a->dir, d->path, a_len(d->path))) {
		d->st = DS_MISSING;
		return;
	}
	r = ap_file_crc(p, &len, &crc);
	d->st = (u8)(r != DS_OK ? r : len != d->len ? DS_LEN : crc != d->crc ? DS_CRC : DS_OK);
}

/* The 48 x 48 icon of the loaders up to 2.6.0: there is an icon key, the file is exactly 4 608 bytes and matches sum. — AF_ICON, which
 * APP_LIST reports to the PC (has_icon). 3.0.0 does not draw it and does not keep its pixels. */
static void ap_check_icon(struct app_info *a)
{
	char p[APP_PATH_MAX];
	u32 len = 0, crc = 0;

	if (!a->icon[0] || ap_path(p, a->dir, a->icon, a_len(a->icon)))
		return;
	if (ap_file_crc(p, &len, &crc) == DS_OK && len == APP_ICON_BYTES && len == a->icon_len && crc == a->icon_crc)
		a->flags |= AF_ICON;
}

/* A file of exactly len bytes (1…cap) with this CRC-32 into dst. -> 0; −1 — dst is then not to be used. */
static int ap_read_exact(const struct app_info *a, const char *rel, u32 len, u32 crc, u8 *dst, u32 cap)
{
	char p[APP_PATH_MAX];
	u32 br = 0, c = 0xffffffffu, got = 0, k, i;

	if (!rel[0] || !len || len > cap || ap_path(p, a->dir, rel, a_len(rel)) || ff_open(ffil, p, FA_READ) != 0)
		return -1;
	if (ap_fsize() == len)                                    /* a file of another length is not read at all */
		for (; got < len; got += k) {
			k = len - got < sizeof fbuf ? len - got : sizeof fbuf;
			if (ff_read(ffil, fbuf, k, &br) != 0 || br != k)
				break;
			c = crc_update(c, fbuf, k);
			for (i = 0; i < k; i++)
				dst[got + i] = fbuf[i];
		}
	ff_close(ffil);
	return got == len && ~c == crc ? 0 : -1;
}

/* 3.0.0: the 96 × 96 icon into dst (key icon96), its own flag; the state of the entry does not change. */
static void ap_check_icon96(struct app_info *a, u8 *dst)
{
	a->has_icon96 = a->icon96_len == APP_ICON96_BYTES &&
	                !ap_read_exact(a, a->icon96, a->icon96_len, a->icon96_crc, dst, APP_ICON96_BYTES);
}

/* One folder: its state per the disk layout spec. dir is already written into a; is_dir — the directory entry is a folder. */
static void ap_check(struct app_info *a, int is_dir)
{
	char p[APP_PATH_MAX], dir[APP_FNAME_MAX + 1];
	u32 br = 0, n, j;
	int r;

	a_copy(dir, a->dir, a_len(a->dir), sizeof dir);
	{
		u8 *z = (u8 *)a;
		for (j = 0; j < sizeof *a; j++)
			z[j] = 0;
	}
	a_copy(a->dir, dir, a_len(dir), sizeof a->dir);
	a->dflt = 0xFF;
	if (is_dir)
		a->flags = AF_DIR;
	if (!is_dir || !ap_dir_ok(dir)) {
		a->state = AS_OTHER;
		return;
	}
	ap_path(p, dir, APP_INF_NAME, 7);
	r = ff_open(ffil, p, FA_READ);
	if (r == 4 || r == 5) {                                  /* FR_NO_FILE, FR_NO_PATH: "no description" */
		a->state = AS_NO_INF;
		return;
	}
	if (r != 0) {
		ap_bad(a, "APP.INF cannot be read", 0);
		return;
	}
	n = ap_fsize();
	if (n > APP_INF_MAX) {
		ff_close(ffil);
		ap_bad(a, "APP.INF longer than 2048 bytes", 0);
		return;
	}
	r = ff_read(ffil, inf_buf, n, &br);
	ff_close(ffil);
	if (r || br != n) {
		ap_bad(a, "APP.INF cannot be read", 0);
		return;
	}
	if (ap_parse(a, inf_buf, n))
		return;
	if (a->flags & AF_STOCK_PATCH) {                        /* 2.5.0: files and rows of a stock-patch folder (§5.1) */
		if (sp_check(a, 0))
			return;
		ap_check_icon(a);
		a->state = AS_OK;
		return;
	}
	if (ap_check_fw(a, 0))
		return;
	for (j = 0; j < a->n_designs; j++)
		ap_check_design(a, j);
	ap_check_icon(a);
	a->state = AS_OK;
}

/* Scan of /apps (on every menu show). Entries — by folder name. */
static void apps_scan(void)
{
	u32 i, k;

	n_apps = 0;
	apps_truncated = 0;
	apps_scans++;
	if (ff_opendir(fdir, APPS_ROOT) != 0)
		return;
	while (ff_readdir(fdir, finf) == 0 && finf[FILINFO_FNAME]) {
		const char *nm = (const char *)finf + FILINFO_FNAME;
		struct app_info *a;
		if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2])))
			continue;
		if (n_apps >= APPS_MAX) {
			apps_truncated = 1;
			continue;
		}
		a = &apps[n_apps];
		a_copy(a->dir, nm, a_len(nm), sizeof a->dir);
		ap_check(a, (finf[FILINFO_FATTRIB] & 0x10) != 0);
		ap_check_icon96(a, app_icon96[n_apps]);
		app_order[n_apps] = (u8)n_apps;
		n_apps++;
	}
	ff_closedir(fdir);
	for (i = 1; i < n_apps; i++)                             /* insertion by folder name (bytewise) */
		for (k = i; k && a_cmp(apps[app_order[k - 1]].dir, apps[app_order[k]].dir) > 0; k--) {
			u8 t = app_order[k];
			app_order[k] = app_order[k - 1];
			app_order[k - 1] = t;
		}
}

/* Index of the entry by folder name (exact, case-sensitive), −1. */
static int apps_find(const char *dir, u32 dl)
{
	u32 i;

	for (i = 0; i < n_apps; i++)
		if (a_eq(dir, dl, apps[i].dir))
			return (int)i;
	return -1;
}

/* 3.0.0, for the "i" panel: the text of entry i (index in apps[]), read from the disk now into the one buffer. -> NUL-terminated,
 * characters 0x20…0x7E and LF (the CR of CRLF removed), valid until the next call; 0 — no text (no key, no file, length or CRC-32
 * differs from sum., longer than 4096 bytes, a character not allowed). Uses ffil and fbuf, like apps_scan. */
static const char *apps_about(u32 i)
{
	const struct app_info *a;
	u32 j, o = 0, len;

	if (i >= n_apps)
		return 0;
	a = &apps[i];
	len = a->about_len;
	if (ap_read_exact(a, a->about, len, a->about_crc, app_about, APP_ABOUT_MAX))
		return 0;
	for (j = 0; j < len; j++) {
		u8 ch = app_about[j];
		if (ch == '\r' && j + 1 < len && app_about[j + 1] == '\n')
			continue;
		if (ch != '\n' && (ch < 0x20 || ch > 0x7E))
			return 0;
		app_about[o++] = ch;
	}
	app_about[o] = 0;
	return (const char *)app_about;
}

/* Whether the entry is shown in the menu (whole and damaged — yes; 2.6.0: "no description" (AS_NO_INF) — yes as well, as a blocked row
 * "Not fully installed" (menu design §6 row 2); "other" — no). */
static int apps_in_menu(u32 i)
{
	return apps[i].state == AS_OK || apps[i].state == AS_DAMAGED || apps[i].state == AS_NO_INF;
}

/* ---- APP_LIST (the spec has no bytes — open question O3). The layout is the proposal of the L3-V installer (mcpscope/tools/l3/applist.py
 * of branch mcpscope/L3-c, d514871), accepted as is:
 *   u8 n, u8 status (as r7j launcher.c:475: 0 menu, 1 factory mode, 5 menu after a start refusal), n items:
 *   u8 flags (bit 0 — factory mode), lstr name (for "no description", "other", damaged without name — the folder name),
 *   lstr path ("/apps/<NAME>", for factory ""), u8 state (0 whole, 1 whole — FPGA design unavailable, 2 not installed
 *   completely, 3 damaged, 4 not an app), u8 reason (0 none, 1 APP.INF does not parse, 2 no firmware, 3 length,
 *   4 CRC, 5 header/word sum/firmware read, 6 FPGA design unavailable), u8 has_icon, lstr text, lstr version,
 *   u8 n_designs, n_designs × lstr kind, lstr design_default; lstr = u8 length + ASCII.
 * The reason text and the flags "0x006C lock is set", "start accepted" are not part of this layout — the text of the last refusal
 * is given by GET_STATUS. */
static u8 *al_str(u8 *o, const char *s)
{
	u32 n = a_len(s), i;

	if (n > 255)
		n = 255;
	*o++ = (u8)n;
	for (i = 0; i < n; i++)
		*o++ = (u8)s[i];
	return o;
}

static int a_pre(const char *s, const char *pre)
{
	while (*pre)
		if (*s++ != *pre++)
			return 0;
	return 1;
}

static u8 apps_reason_code(const struct app_info *a)
{
	if (a->state != AS_DAMAGED)
		return 0;
	if (a_pre(a->reason, "APP.INF"))
		return 1;
	if (a_pre(a->reason, "firmware file missing"))
		return 2;
	if (a_pre(a->reason, "firmware length"))
		return 3;
	if (a_pre(a->reason, "firmware checksum"))
		return 4;
	return 5;
}

static u32 apps_list(u8 *out, u32 mode, u32 start_pending)
{
	u8 *o = out;
	u32 i, j, bad;
	char path[APP_FNAME_MAX + 8];

	(void)start_pending;
	al_key_sync();
	*o++ = (u8)(n_apps + 1);
	*o++ = (u8)(mode != LDR_MENU ? 1 : ldr_key_held() ? 6 : al_msg[0] && al_code ? 5 : 0);   /* L4-B: 6 — key held */
	*o++ = 1;                                                /* factory mode */
	o = al_str(o, "Standard");
	o = al_str(o, "");
	*o++ = 0;
	*o++ = 0;
	*o++ = 0;
	o = al_str(o, "Stock oscilloscope firmware");
	o = al_str(o, "");
	*o++ = 0;
	o = al_str(o, "");
	for (i = 0; i < n_apps; i++) {
		const struct app_info *a = &apps[app_order[i]];
		for (j = bad = 0; a->state == AS_OK && j < a->n_designs; j++)
			bad |= a->d[j].st != DS_OK;
		*o++ = (u8)(a->flags & AF_STOCK_PATCH);           /* 2.5.0: entry flag 0x10 — stock-patch (no design kinds) */
		o = al_str(o, a->name[0] ? a->name : a->dir);
		{
			char *q = path, *e = path + sizeof path;
			q = a_cat(q, APPS_ROOT "/", e);
			a_cat(q, a->dir, e);
		}
		o = al_str(o, path);
		*o++ = (u8)(a->state == AS_OK ? (bad ? 1 : 0) : a->state == AS_NO_INF ? 2 : a->state == AS_DAMAGED ? 3 : 4);
		*o++ = a->state == AS_OK ? (bad ? 6 : 0) : apps_reason_code(a);
		*o++ = (a->flags & AF_ICON) ? 1 : 0;
		o = al_str(o, a->state == AS_OK ? a->text : "");
		o = al_str(o, a->state == AS_OK ? a->version : "");
		*o++ = a->state == AS_OK ? a->n_designs : 0;
		for (j = 0; a->state == AS_OK && j < a->n_designs; j++)
			o = al_str(o, a->d[j].kind);
		o = al_str(o, a->state == AS_OK && a->dflt != 0xFF ? a->d[a->dflt].kind : "");
	}
	return (u32)(o - out);
}

/* L4-B: detail for GET_STATUS (loader.c) — code of the last start refusal (AL_*; 13 — key held), if it is on the screen. */
static u32 apps_status_detail(void)
{
	al_key_sync();
	return al_msg[0] ? al_code : 0;
}

/* ---- start refusal ---- */
static int al_fail(u32 code, const char *a, const char *b)
{
	char *d = al_msg, *e = al_msg + sizeof al_msg;

	d = a_cat(d, a, e);
	if (b)
		a_cat(d, b, e);
	al_code = code;
	return (int)code;
}

/* ---- step 2: FPGA design choice: named — that one; otherwise design_default; no FPGA designs — without an FPGA design ----
 * kind = 0 or "" — not named. -> AL_OK and *di (0xFF — without an FPGA design), otherwise a refusal. An FPGA design named by the PC for an app without
 * FPGA designs — a refusal (interp. P-6). The state "whole, FPGA design unavailable" — a refusal with a reason. */
static int al_select(const struct app_info *a, const char *kind, u32 kl, u32 *di)
{
	u32 j;

	*di = 0xFF;
	if (!kl) {
		if (!a->n_designs)
			return AL_OK;
		j = a->dflt;
	} else {
		for (j = 0; j < a->n_designs && !a_eq(kind, kl, a->d[j].kind); j++)
			;
		if (j == a->n_designs) {
			ldr_note(LN_NO_KIND);
			return al_fail(AL_NO_KIND, a->n_designs ? "no such design kind in APP.INF" : "the app has no designs", 0);
		}
	}
	if (a->d[j].st != DS_OK) {
		ldr_note(a->d[j].st == DS_MISSING ? LN_DESIGN_MISSING : LN_DESIGN_DAMAGED);
		return al_fail(AL_DESIGN_FILE, a->d[j].st == DS_MISSING ? "design file missing: " :
		               a->d[j].st == DS_LEN ? "design length does not match: " :
		               a->d[j].st == DS_CRC ? "design checksum does not match: " : "design file read error: ", a->d[j].path);
	}
	*di = j;
	return AL_OK;
}

/* Check before the start, without writing into memory (for the APP_START reply and a tap): the folder again — APP.INF, the full sum
 * of the firmware, the FPGA designs ("before the start — once more the firmware and the selected FPGA design"); FPGA design choice. -> AL_OK and *idx. */
static int apps_precheck(const char *dir, u32 dl, const char *kind, u32 kl, int *idx)
{
	u32 di;
	int i;

	int r;

	al_msg[0] = 0;
	al_code = 0;
	ldr_note_start(dir, dl);                                 /* 3.0.0: the message on the screen (ldr_text.h) */
	/* L4-B: while the key is held, a retry is a start that loads the FPGA design again; the 0x006C lock is set and cleared again by the
	 * load itself (FPGA design load steps 4, 13), so "the lock is still set" does not stop the retry */
	if (al_lock_pending && !ldr_key_held()) {
		ldr_note(LN_LOCK_PENDING);
		return al_fail(AL_LOCK_PENDING, "power-button lock 0x6C still on: wait until it clears, then start", 0);
	}
	apps_scan();
	i = apps_find(dir, dl);
	if (i < 0) {
		ldr_note(LN_NO_APP);
		return al_fail(AL_NO_APP, "no such app folder in /apps", 0);
	}
	*idx = i;
	ldr_note_name(apps[i].name);
	if (apps[i].state != AS_OK) {
		ldr_note(apps[i].state == AS_DAMAGED ? LN_DAMAGED : apps[i].state == AS_NO_INF ? LN_NO_INF : LN_NOT_APP);
		return al_fail(AL_NOT_WHOLE, apps[i].state == AS_DAMAGED ? "damaged: " : apps[i].state == AS_NO_INF ?
		               "not installed completely (no APP.INF)" : "not an app folder", apps[i].reason);
	}
	r = al_select(&apps[i], kind, kl, &di);
	if (r == AL_OK && di == 0xFF && ldr_key_held()) {
		ldr_note(LN_KEY_HELD);
		return al_fail(AL_KEY_HELD, "power key held by the ESP module: start an app with a design or ESP_KEY_RELEASE", 0);
	}
	return r;
}

/* ---- power-key lock (FPGA design load steps 4, 13) ---- */
/* Clear only when the ESP module is not loading and the key is released (as c4_btn_enable r7j, loader_c4.c:365-389). */
static int al_unlock(void)
{
	int r;

	if (al_rep[AR_STATE] == AE_ST_LOADING || al_rep[AR_KEY])
		return -1;
	r = ah_lock_clear();
	if (r >= 0)
		al_lock_pending = 0;
	return r;
}

/* Menu, once per second, while the lock may be set (as c4_btn_poll r7j, loader_c4.c:722-739). -> 1 — just cleared.
 * L4-S return 1 (L4 review S-3): frame 8 — only with the ESP module reply window closed (S-7; ldr_esp_nor_free), like the L2 poll;
 * while an action with NOR waits, run_menu does not call this function (ldr_menu.c menu_polls); ah_esp_cmd on the device keeps the window accounting
 * (ldr_apps_dev.c ae_frame). */
static int apps_lock_poll(u32 now)
{
	if (!al_lock_pending || now - al_lock_t < 1000 || !ldr_esp_nor_free(now))
		return 0;
	al_lock_t = now;
	if (ah_esp_cmd(AE_OP_STATUS, 0, 0, 0, al_rep))
		return 0;
	ldr_key_dsf(al_rep[AR_KEY], al_rep[AR_STOCK], al_rep[AR_STATE]);   /* L4-B; return 1 (S-2, M-4): the record — from what was read */
	if (al_unlock() < 0)
		return 0;
	ldr_note(LN_UNLOCKED);
	al_fail(AL_OK, "power-button lock 0x6C read back off: power button works", 0);
	return 1;
}

static const char *const al_esp_err[] = {
	"ok", "idcode", "no edit mode", "not erased", "status error", "not done", "usercode differs", "crc mismatch",
	"not armed", "instrument off", "bad image", "busy", "no memory", "edit mode stuck",
};

static int al_esp_fail(const char *what)
{
	char *d = al_msg, *e = al_msg + sizeof al_msg;
	u32 r = al_rep[AR_RESULT];

	d = a_cat(d, what, e);
	d = a_cat(d, ": ", e);
	d = a_cat(d, r < sizeof al_esp_err / sizeof al_esp_err[0] ? al_esp_err[r] : "?", e);
	if (al_rep[AR_STOCK])
		a_cat(d, "; stock design back", e);
	al_code = AL_ESP;
	return AL_ESP;
}

static int al_batt_ok(void)
{
	char *d, *e = al_msg + sizeof al_msg;
	u32 lv = ah_batt();

	if (lv == LDR_BATT_UNKNOWN) {
		ldr_note(LN_BATT_UNKNOWN);
		return al_fail(AL_BATT, "battery not measured: FPGA design not loaded", 0);
	}
	if (lv < AE_BATT_MIN) {
		ldr_note_batt(AE_BATT_MIN * 10u, lv * 10u);
		d = a_cat(al_msg, "battery ", e);
		d = a_dec(d, lv * 10u, e);                       /* L3-E: percent; the threshold is the same — 5/10 = 50 % */
		a_cat(d, "%: FPGA design load needs >= 50%, charge first", e);
		al_code = AL_BATT;
		return AL_BATT;
	}
	return AL_OK;
}

/* FPGA design load through the ESP module — load steps 1–11 (basis c4_load_fpga_do r7j, loader_c4.c:418-580). -> AL_OK. */
static int al_load_design(const u8 *img, u32 n, u32 crc, u32 build, struct ldr_bootinfo *bi)
{
	u32 tries, t0;
	int k, r, locked = 0;

	if (al_batt_ok())                                    /* load step 1 */
		return (int)al_code;
	/* L4.1 (Ch-011): the ESP module brings up the SPI link 20–25.5 s after power-on — wait
	 * for a valid reply up to 30 s from power-on (FW_TICK_MS), but not less than the former 3 s from the request; on the screen — "ESP is starting…",
	 * to the PC over USB — "busy, ESP module is starting" (apps_wait_gate). The limit on the number of attempts is for the case the counter stands still. */
	for (tries = 0, t0 = REG32(FW_TICK_MS); ah_esp_cmd(AE_OP_STATUS, 0, 0, 0, al_rep); tries++) {
		u32 now = REG32(FW_TICK_MS), since = now - t0;
		u32 left = now < AE_BOOT_WAIT_MS ? AE_BOOT_WAIT_MS - now : 0;        /* up to 30 s from power-on */

		if (since < AE_ANSWER_WAIT_MS && AE_ANSWER_WAIT_MS - since > left)
			left = AE_ANSWER_WAIT_MS - since;                                  /* and not less than 3 s from the request */
		if (!left || tries >= (AE_BOOT_WAIT_MS + AE_ANSWER_WAIT_MS) / AE_BUSY_STEP_MS) {
			al_esp_starting = 0;
			ldr_note(LN_ESP_ABSENT);
			return al_fail(AL_ESP, "ESP does not answer", 0);
		}
		al_esp_starting = 1;
		ah_wait_note((left + 999u) / 1000u);
		ah_wait_sleep(AE_BUSY_STEP_MS);
	}
	al_esp_starting = 0;
	ah_prog(LDR_UI_P_LOAD, 0);                           /* 3.0.0: the module has answered; then the percent (ah_esp_send) */
	r = ah_esp_send(img, n, crc, al_rep);                /* step 2; step 3 — the ESP module */
	if (r == -1) {
		ldr_note(LN_ESP_SILENT);
		return al_fail(AL_ESP, "ESP silent in design transfer", 0);
	}
	if (r) {
		ldr_note(LN_ESP_REFUSED);
		return al_esp_fail("design transfer to the ESP failed");
	}
	if (al_rep[AR_STATE] != AE_ST_HAVE || al_rep[AR_CRC] != crc) {
		ldr_note(LN_ESP_REFUSED);
		return al_esp_fail("ESP image check");
	}
	if (al_batt_ok())                                    /* once more before ARM — as r7j 1.0.5 (loader_c4.c:490-503) */
		return (int)al_code;
	if (ah_esp_cmd_wait(AE_OP_ARM, crc, AE_STATUS_WAIT_MS, al_rep)) {
		ldr_note(LN_ESP_SILENT);
		return al_fail(AL_ESP, "ESP: no answer to ARM - try again", 0);
	}
	if (al_rep[AR_STATE] != AE_ST_ARMED) {
		ldr_note(LN_ESP_REFUSED);
		return al_esp_fail("ESP arm");
	}
	/* step 4: a family FPGA design (identified S9) — lock and re-read bit; surely stock — nothing; otherwise — no load */
	k = ah_kind();
	if (k == AK_UNKNOWN) {
		ldr_note(LN_FPGA_UNKNOWN);
		return al_fail(AL_LOCK, "FPGA design not known (no S9 signature, not stock): no load", 0);
	}
	if (k == AK_S9) {
		locked = 1;
		if (ah_lock_set()) {
			if (al_unlock() < 0) {
				al_lock_pending = 1;
				ldr_note(LN_LOCK_SET_NB);
				return al_fail(AL_LOCK, "lock 0x6C not read back; button won't power off till lock clears", 0);
			}
			ldr_note(LN_LOCK_SET);
			return al_fail(AL_LOCK, "lock 0x6C not read back: no load", 0);
		}
	}
	/* step 5: LOAD; "busy" — retry every 250 ms up to 15 s (loader_c4.c:534-558) */
	for (tries = 0, t0 = REG32(FW_TICK_MS);; tries++) {
		r = ah_esp_cmd(AE_OP_LOAD, crc, build, AE_KEY_MS, al_rep);
		if (!r && (al_rep[AR_STATE] == AE_ST_LOADING || al_rep[AR_STATE] == AE_ST_DONE))
			break;
		if (!r && al_rep[AR_RESULT] != AE_E_BUSY) {          /* the ESP module answered with a refusal: the key was not pressed */
			if (locked && al_unlock() < 0) {
				al_lock_pending = 1;
				ldr_note(LN_ESP_REFUSED_NB);
				return al_fail(AL_ESP, "ESP refused LOAD; button won't power off till lock clears", 0);
			}
			ldr_note(LN_ESP_REFUSED);
			return al_esp_fail("ESP LOAD");
		}
		if (REG32(FW_TICK_MS) - t0 > AE_BUSY_WAIT_MS || tries >= AE_BUSY_WAIT_MS / AE_BUSY_STEP_MS) {
			if (r) {                                         /* LOAD may have been accepted: the lock stays */
				al_lock_pending = (u32)locked;
				ldr_note(locked ? LN_LOAD_SILENT_NB : LN_LOAD_SILENT);
				return al_fail(AL_ESP, locked ? "no LOAD answer: button won't power off till ESP answers"
				                              : "ESP: no answer to LOAD", 0);
			}
			if (locked && al_unlock() < 0) {
				al_lock_pending = 1;
				ldr_note(LN_ESP_BUSY_NB);
				return al_fail(AL_ESP, "ESP busy; button won't power off till lock clears", 0);
			}
			ldr_note(LN_ESP_BUSY);
			return al_fail(AL_ESP, "ESP busy (JTAG, flash write or restart) - try again", 0);
		}
		if (!tries)
			ah_prog(LDR_UI_P_BUSY, 1000);
		ah_sleep_ms(AE_BUSY_STEP_MS);
	}
	ah_prog(LDR_UI_P_LOADING, 1000);
	for (tries = 0, t0 = REG32(FW_TICK_MS);; tries++) {   /* steps 6–11 — the ESP module; wait for the end */
		ah_sleep_ms(50);
		if (!ah_esp_cmd(AE_OP_STATUS, 0, 0, 0, al_rep) && al_rep[AR_STATE] != AE_ST_LOADING)
			break;
		if (REG32(FW_TICK_MS) - t0 > AE_LOAD_WAIT_MS || tries >= AE_LOAD_WAIT_MS / 50) {
			al_lock_pending = (u32)locked;
			ldr_note(locked ? LN_LOAD_TIME_NB : LN_LOAD_TIME);
			return al_fail(AL_ESP, locked ? "load unfinished: button won't power off till ESP answers"
			                              : "ESP: load did not finish", 0);
		}
	}
	al_loaded = 1;                                       /* L4-B: there is a load outcome (DONE/FAILED) — words 10, 11 are fresh */
	if (al_rep[AR_STATE] != AE_ST_DONE) {
		if (locked && al_unlock() < 0) {
			al_lock_pending = 1;
			ldr_note(LN_FPGA_FAILED_NB);
			return al_fail(AL_ESP, "FPGA load failed; button won't power off till lock clears", 0);
		}
		ldr_note_fpga(al_rep[AR_STOCK]);
		return al_esp_fail("FPGA load");
	}
	bi->flags |= LBI_F_FPGA_LOADED;
	bi->fpga_jtag_usercode = al_rep[AR_JTAG_UC];
	bi->fpga_jtag_status = al_rep[AR_JTAG_ST];
	bi->fpga_load_ms = al_rep[AR_LOAD_MS];
	bi->fpga_image_len = n;
	bi->fpga_image_crc = crc;
	bi->esp_link = 1;
	return AL_OK;
}

/* ---- step 5: calibrations from CAL/: "<SID 32 hex>_DEVICE.cal" and "<SID>_<build 8 hex>.cal" ---- */
/* One file into memory from address at (<= LBI_END). -> 1 read, 0 no file, −1 cannot be read or does not fit. */
static int al_read_cal(const struct app_info *a, const u32 sid[4], const char *tail, u32 at, struct lbi_range *rg, u32 *crc)
{
	char rel[64], p[APP_PATH_MAX], *d = rel, *e = rel + sizeof rel;
	u32 i, n, br = 0;
	u8 *dst = ah_ram(at);

	d = a_cat(d, "CAL/", e);
	for (i = 0; i < 4; i++)
		d = a_hex(d, sid[i], 8, e);
	d = a_cat(d, "_", e);
	d = a_cat(d, tail, e);
	a_cat(d, ".cal", e);
	if (ap_path(p, a->dir, rel, a_len(rel)) || ff_open(ffil, p, FA_READ) != 0)
		return 0;
	n = ap_fsize();
	if (n == 0 || n > LBI_END - at || ff_read(ffil, dst, n, &br) != 0 || br != n) {
		ff_close(ffil);
		return -1;
	}
	ff_close(ffil);
	rg->addr = at;
	rg->len = n;
	*crc = ~crc_update(0xffffffffu, dst, n);
	return 1;
}

/* ---- start: steps 1–7. Returns only on a refusal (on the device step 7 does not return). ---- */
static int apps_launch_do(const char *dir, u32 dl, const char *kind, u32 kl, u32 reason);

/* The whole start under the flag "app start / FPGA design load in progress" (Cond-5; "busy": files_gate of L3-B and
 * apps_busy_gate). The flag is cleared on a refusal; on success control goes to the app. */
/* L4-B: after a start refusal — "key held"? The ESP module gave a load outcome (DONE/FAILED) with word 11 = 1 —
 * the error goes to the one who started: the ldr_key.c record (tap — a question on the screen; PC — refusal AL_KEY_HELD in GET_STATUS and APP_LIST);
 * an outcome with word 11 = 0 — no record. There was no load (refusal before it: battery, file, ESP module silent) — the former record
 * stays: the key is still held, there was no decision; the one who started is new. The loader itself neither retries nor powers off. */
/* L4-B: the "key held" record was removed (ESP_KEY_RELEASE, "POWER OFF", the ESP module said "released") — the start refusal text is no longer
 * "KEY HELD". Called by those who read al_msg / al_code: apps_list, apps_status_detail, loader.c (screen, GET_STATUS). */
static void al_key_sync(void)
{
	char *d = al_msg, *e = al_msg + sizeof al_msg;

	if (al_code != AL_KEY_HELD || ldr_key_held())
		return;
	ldr_note(LN_KEY_RELEASED);
	a_cat(d, "FPGA design load failed; the module key is released now", e);
	al_code = AL_ESP;
}

static void al_key_after(int r, const char *dir, u32 dl, const char *kind, u32 kl, u32 reason)
{
	char why[96];
	u32 i, stock;

	if (r == AL_OK || r == AL_KEY_HELD)
		return;                                          /* AL_KEY_HELD — check refusal (start without an FPGA design): the record is the same */
	if (al_loaded && !al_rep[AR_KEY]) {
		ldr_key_seen(0);
		return;
	}
	if (!al_loaded && !ldr_key_held())
		return;
	stock = al_loaded ? al_rep[AR_STOCK] : kh.stock;
	for (i = 0; i + 1 < sizeof why && al_msg[i]; i++)
		why[i] = al_msg[i];
	why[i] = 0;
	ldr_key_held_set(reason == LBI_REASON_SCREEN ? KO_MENU : KO_PC, dir, dl, kind, kl, al_kind_used, why, stock,
	                 REG32(FW_TICK_MS));
	{
		char *d = al_msg, *e = al_msg + sizeof al_msg;
		d = a_cat(d, "KEY HELD: ", e);
		a_cat(d, why, e);
	}
	al_code = AL_KEY_HELD;
}

static int apps_launch(const char *dir, u32 dl, const char *kind, u32 kl, u32 reason)
{
	int r;

	ldr_other_busy = 1;
	al_loaded = 0;
	al_kind_used[0] = 0;
	r = apps_launch_do(dir, dl, kind, kl, reason);
	ldr_other_busy = 0;
	al_key_after(r, dir, dl, kind, kl, reason);
	return al_code == AL_KEY_HELD ? AL_KEY_HELD : r;
}

static int apps_launch_do(const char *dir, u32 dl, const char *kind, u32 kl, u32 reason)
{
	struct ldr_bootinfo *bi = (struct ldr_bootinfo *)ah_ram(LBI_ADDR);
	struct app_info *a;
	struct app_design *d = 0;
	char tail[12];
	u32 di, i, crc, n, br = 0, at;
	int idx, r, rc, cd;
	u8 *img;

	/* step 1 (and "before the start — once more"): the folder again, then the firmware into memory and the check there */
	if ((r = apps_precheck(dir, dl, kind, kl, &idx)) != AL_OK)
		return r;
	a = &apps[idx];
	if (a->flags & AF_STOCK_PATCH)                           /* 2.5.0: stock-patch design §5.2 (A1, A2 — apps_precheck above) */
		return sp_launch(a);
	al_select(a, kind, kl, &di);
	if (ap_check_fw(a, 1)) {
		ldr_note(LN_DAMAGED);
		return al_fail(AL_FW, a->reason, 0);
	}
	for (i = 0; i < LBI_SIZE / 4; i++)
		((volatile u32 *)bi)[i] = 0;
	/* steps 2–4 */
	if (di != 0xFF) {
		d = &a->d[di];
		a_copy(al_kind_used, d->kind, a_len(d->kind), sizeof al_kind_used);
		ldr_note_design(d->kind);
		if (d->len < 1024 || d->len > AE_IMG_MAX) {
			ldr_note(LN_DESIGN_DAMAGED);
			return al_fail(AL_DESIGN_FILE, "design file size not 1 KB..1 MB: ", d->path);
		}
		img = ah_ram(AE_IMG_ADDR);
		{
			char p[APP_PATH_MAX];
			if (ap_path(p, a->dir, d->path, a_len(d->path)) || ff_open(ffil, p, FA_READ) != 0) {
				ldr_note(LN_DESIGN_MISSING);
				return al_fail(AL_DESIGN_FILE, "design file missing: ", d->path);
			}
			n = ap_fsize();
			r = n == d->len && ff_read(ffil, img, n, &br) == 0 && br == n;
			ff_close(ffil);
		}
		crc = r ? ~crc_update(0xffffffffu, img, n) : 0;
		if (!r || crc != d->crc) {
			ldr_note(LN_DESIGN_DAMAGED);
			return al_fail(AL_DESIGN_FILE, "design file does not match sum.: ", d->path);
		}
		bi->fpga_usercode = d->build;
		/* step 3: this FPGA design is already on the bus (identification by a new exchange, build number) — no load needed */
		/* L4-B: while the key is held, load — always (the FPGA design on the bus does not hold pin 6 or there is none: "retry" = load) */
		if (ldr_key_held() || ah_check_design(d->build, bi->fpga_id, bi->fpga_sig) != 0) {
			if ((r = al_load_design(img, n, crc, d->build, bi)) != AL_OK)
				return r;
			/* load steps 12–13: identify and check the build number; clear the lock by the re-read bit */
			rc = ah_check_design(d->build, bi->fpga_id, bi->fpga_sig);
			cd = al_unlock();
			if (cd < 0)
				al_lock_pending = 1;
			if (rc) {
				ldr_note(cd < 0 ? LN_IDENT_NB : LN_IDENT);
				return al_fail(AL_IDENT, "design not recognised after the load (S9, map, build)", 0);
			}
			if (cd < 0) {
				ldr_note(LN_LOCK_NOT_CLEARED);
				return al_fail(AL_LOCK, "lock 0x6C not cleared after the load; button won't power off till it clears", 0);
			}
		}
		bi->flags |= LBI_F_FPGA_SIG;
		ah_prog(LDR_UI_P_GO, 1000);
	}
	/* step 5 */
	ah_env(bi);
	at = LBI_DATA;
	r = al_read_cal(a, bi->sid, "DEVICE", at, &bi->cal_dev, &bi->cal_dev_crc);
	if (r < 0) {
		ldr_note(LN_CAL_READ);
		return al_fail(AL_CAL, "cannot read the device calibration file", 0);
	}
	if (r > 0) {
		bi->l3_flags |= LBI_L3_CAL_DEV;
		at += (bi->cal_dev.len + 3u) & ~3u;
	}
	rc = 0;
	if (d) {
		char *q = tail;
		a_hex(q, d->build, 8, tail + sizeof tail);
		rc = at < LBI_END ? al_read_cal(a, bi->sid, tail, at, &bi->cal, &bi->cal_crc) : -1;
		if (rc < 0) {
			ldr_note(LN_CAL_READ);
			return al_fail(AL_CAL, "cannot read the design calibration file", 0);
		}
		if (rc > 0) {
			bi->flags |= LBI_F_CAL;
			bi->l3_flags |= LBI_L3_CAL_DESIGN;
		}
	}
	/* cal=required: all applicable files are needed — the device one and (if there is an FPGA design) the FPGA design one (interp. P-7) */
	if ((a->flags & AF_CAL_REQ) && (r <= 0 || (d && rc <= 0))) {
		ldr_note(LN_CAL_NEEDED);
		return al_fail(AL_CAL, d ? "cal=required: CAL/<SID>_DEVICE.cal and CAL/<SID>_<build>.cal needed"
		                         : "cal=required: CAL/<SID>_DEVICE.cal needed", 0);
	}
	if (r <= 0 && rc <= 0)
		bi->l3_flags |= LBI_L3_NO_CAL;                        /* "without calibration" (start step 5) */
	if (a->flags & AF_CAL_REQ)
		bi->l3_flags |= LBI_L3_CAL_REQ;
	/* step 6: info block */
	bi->contract = LBI_CONTRACT;
	bi->size = LBI_SIZE;
	bi->reason = reason;
	bi->app.addr = a->fw_load;
	bi->app.len = a->fw_size;
	bi->app_entry = a->fw_entry;
	bi->app_sum = a->fw_sum;
	bi->app_desc_off = 0xFFFFFFFFu;
	{
		char *q = bi->app_path, *e = bi->app_path + sizeof bi->app_path;
		q = a_cat(q, APPS_ROOT "/", e);
		q = a_cat(q, a->dir, e);
		q = a_cat(q, "/", e);
		a_cat(q, a->fw, e);
	}
	a_copy(bi->app_dir, a->dir, a_len(a->dir), sizeof bi->app_dir);
	if (d)
		a_copy(bi->design_kind, d->kind, a_len(d->kind), sizeof bi->design_kind);
	bi->flags |= LBI_F_SID | LBI_F_L3;
	bi->n_used = 1;
	bi->used[0].addr = LBI_ADDR;
	bi->used[0].len = LBI_END - LBI_ADDR;
	bi->tick_ms = REG32(FW_TICK_MS);
	bi->crc = ~crc_update(0xffffffffu, (const u8 *)bi + 16, LBI_SIZE - 16);
	bi->magic = LBI_MAGIC;
	/* step 7 */
	ah_jump(a->fw_load + a->fw_entry);
	ldr_note(LN_APP_ENDED);
	return al_fail(AL_FW, "the app returned to the loader", 0);
}

/* ---- commands APP_LIST, APP_START and "busy" for the time of the start (obligations) ---- */
static struct {
	u32 on, dl, kl;
	char dir[APP_FNAME_MAX + 1], kind[APP_KIND_MAX + 1];
} al_pend;                                                   /* APP_START accepted, the start — after the reply is sent */
static u32 al_std_request;                                   /* APP_START "" — factory mode after the reply is sent */
static u32 apps_dirty, apps_dirty_t;                         /* the disk changed — re-read the menu (interp. P-5) */

/* NUL string inside p[0..n): length or −1. */
static int a_take(const u8 *p, u32 n)
{
	u32 i;
	for (i = 0; i < n; i++)
		if (!p[i])
			return (int)i;
	return -1;
}

/* While a start is accepted and not executed (app start in progress), write commands and a second APP_START — "busy";
 * LOADER_UPDATE refuses by itself (Cond-5, ldr_other_busy). Called after ldr_gate. */
static int apps_busy_gate(uint16_t cmd, struct cmd_result *r)
{
	if ((al_pend.on || al_std_request) && (files_is_write(cmd) || cmd == C_APP_START_CMD || cmd == C_APP_DELETE)) {
		r->detail = cmd == C_APP_DELETE ? 2 : 0;    /* L2: start accepted — APP_DELETE "busy", detail 2 */
		r->text = "busy: app start in progress";
		return E_BUSY;
	}
	return OK;
}

/* L4.1 (Ch-011): while the loader waits for the ESP module after power-on, PC requests over USB (there is no Wi-Fi link without the ESP module) — the reply
 * "busy, ESP module is starting"; only reads that touch neither the disk, nor the app list, nor the ESP module stay without this reply
 * (the start holds pointers into apps[]): GET_INFO, GET_STATUS (the wait text is there too), BATTERY, MEM_READ; APP_LIST — from
 * the list already read, without re-reading /apps (apps_cmd). Called first in proto_cmd (loader.c). -> OK or E_BUSY. */
static int apps_wait_gate(uint16_t cmd, struct cmd_result *r)
{
	if (!al_esp_starting)
		return OK;
	switch (cmd) {
	case C_GET_INFO_: case C_GET_STATUS_: case C_BATTERY_: case C_MEM_READ_: case C_APP_LIST_CMD:
		return OK;
	}
	r->detail = AL_BUSY;
	r->text = "busy: ESP module is starting (FPGA design load waits up to 30 s after power-on)";
	return E_BUSY;
}

/* The menu (loader.c) keeps which scan it was built from (built = apps_scans at that time). -> 2 — re-read /apps (the disk changed
 * and has been quiet for 1 s, no question on the screen); 1 — rebuild the menu: /apps was already re-read by a command (APP_LIST, APP_START) or
 * by a start, the apps[] entries changed; 0 — nothing (L3-S review return 1, item 1). */
static int apps_menu_need(u32 built, u32 now, int busy)
{
	if (apps_dirty && now - apps_dirty_t >= 1000u && !busy)
		return 2;
	return built != apps_scans ? 1 : 0;
}

/* After files_cmd: a write went through — re-read the menu when the disk has been quiet for 1 s. */
static void apps_note_cmd(uint16_t cmd, int st, u32 now)
{
	if (st == OK && files_is_write(cmd)) {
		apps_dirty = 1;
		apps_dirty_t = now;
	}
}

/* APP_START: "<folder>\0[<FPGA design kind>\0]"; folder "" (first byte 0, as APP_START 0 of the r7j and L1 loaders) — factory
 * mode. Reply OK — the checks of steps 1–2 passed, the start begins after the reply is sent; a refusal — the reason as text and as a code
 * AL_* in detail. */
static int apps_cmd(uint16_t cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	int dl, kl = 0, idx, st;

	if (cmd == C_APP_LIST_CMD) {
		if (!al_esp_starting)                            /* L4.1: while waiting for the ESP module the start holds apps[] — do not re-read */
			apps_scan();                                     /* apps_dirty is not reset: the menu rebuilds itself by
		                                                    apps_menu_need (L3-S review return 1, item 1) */
		r->out_len = apps_list(r->out, ldr_mode, al_pend.on);
		return OK;
	}
	if (cmd != C_APP_START_CMD)
		return E_UNKNOWN_CMD;
	if (n < 1)
		return E_BAD_LEN;
	dl = a_take(p, n);
	if (dl < 0)
		return E_BAD_ARG;
	if ((u32)dl + 1 < n) {
		kl = a_take(p + dl + 1, n - (u32)dl - 1);
		if (kl < 0 || (u32)dl + 1 + (u32)kl + 1 != n) {
			r->text = "APP_START: folder\\0[kind\\0], nothing after";   /* strict form: nothing may follow the kind */
			return E_BAD_ARG;
		}
	}
	if (dl > (int)APP_FNAME_MAX || kl > (int)APP_KIND_MAX) {
		r->text = "no such app folder or design kind";
		return E_BAD_ARG;
	}
	if (!dl) {
		if (kl || n != 1) {
			r->text = "Standard has no designs";
			return E_BAD_ARG;
		}
		if (ldr_key_held()) {                           /* L4-B: "Standard" does not load an FPGA design — not a decision */
			ldr_note_start("Standard", 8);
			ldr_note(LN_KEY_HELD);
			al_fail(AL_KEY_HELD, "power key held by the ESP module: Standard refused (retry a design or ESP_KEY_RELEASE)", 0);
			r->detail = AL_KEY_HELD;
			r->text = al_msg;
			return E_STATE;
		}
		if (al_lock_pending) {                          /* Standard is refused while the 0x6C lock may be set */
			ldr_note_start("Standard", 8);
			ldr_note(LN_LOCK_PENDING);
			al_fail(AL_LOCK_PENDING, "power-button lock 0x6C still on: Standard refused until it clears", 0);
			r->detail = AL_LOCK_PENDING;
			r->text = al_msg;
			return E_STATE;
		}
		al_std_request = 1;
		ldr_other_busy = 1;                              /* Cond-5: until the switch to factory mode LOADER_UPDATE and
		                                                    writes — "busy" (L3-S review return 1, item 2) */
		r->out_len = 0;
		return OK;
	}
	st = apps_precheck((const char *)p, (u32)dl, (const char *)p + dl + 1, (u32)kl, &idx);
	if (st != AL_OK) {
		r->detail = (uint16_t)st;
		r->text = al_msg;
		return st == AL_NO_APP || st == AL_NO_KIND ? E_BAD_ARG : E_STATE;
	}
	a_copy(al_pend.dir, (const char *)p, (u32)dl, sizeof al_pend.dir);
	a_copy(al_pend.kind, (const char *)p + dl + 1, (u32)kl, sizeof al_pend.kind);
	al_pend.dl = (u32)dl;
	al_pend.kl = (u32)kl;
	al_pend.on = 1;
	ldr_other_busy = 1;                                      /* Cond-5 for LOADER_UPDATE */
	r->out_len = 0;
	return OK;
}

/* A start accepted by the APP_START command — once the reply has gone out. Returns only on a refusal (AL_*). */
static int apps_run_pending(void)
{
	char dir[APP_FNAME_MAX + 1], kind[APP_KIND_MAX + 1];
	u32 dl = al_pend.dl, kl = al_pend.kl;
	int r;

	if (!al_pend.on)
		return AL_OK;
	a_copy(dir, al_pend.dir, dl, sizeof dir);
	a_copy(kind, al_pend.kind, kl, sizeof kind);
	r = apps_launch(dir, dl, kind, kl, LBI_REASON_PC);
	al_pend.on = 0;
	ldr_other_busy = 0;
	apps_scan();
	return r;
}

#include "ldr_stockpatch.c"                     /* 2.5.0: stock-patch folders (logic, built for the device and the PC) */
