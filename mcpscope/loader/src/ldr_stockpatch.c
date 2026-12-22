/* Stock-patch folders — mcpscope loader 2.5.0 (new file; design the stock-patch design, variant (1) first).
 * A folder /apps/<NAME>/ with kind=stock-patch describes a variant of the factory firmware: rows "address, old bytes, new bytes"
 * (PATCH.BIN) against the program installed in NOR (the base) and optional memory blocks (BLOBn.BIN). The loader reads the clean
 * base from NOR, applies the rows in staging and restarts the program the way BT0 starts it (ldr_stockpatch_dev.c). Nothing is
 * written to NOR or to the disk. The code is general: every address, byte and length of a variant comes from its files;
 * the constants here are facts of the device boot chain (ldr_apps.h SP_*).
 * Included at the end of ldr_apps.c, so it is built for the device (loader.c) and for the PC (host/l3a/files.c).
 * Reference model of the same checks in Python: mcpscope/tools/stockpatch/apply.py (tests compare the two). */

static u32 sp_g32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 sp_g16(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8; }

/* ---- APP.INF (§3.1): called by ap_parse after format, name, text, version and kind=stock-patch ---- */
static int sp_parse(struct app_info *a, const char *b, u32 n)
{
	static const char *const forbidden[] = { "firmware", "design_default", "cal", "tmp" };
	struct inf_line L;
	const char *why = 0, *v = 0;
	u32 pos = 0, vl = 0, i, mask = 0;
	int r;

	for (i = 0; i < sizeof forbidden / sizeof forbidden[0]; i++)
		if (inf_find(b, n, forbidden[i], 0, 0, &v, &vl))
			return ap_bad(a, "APP.INF: key not allowed for stock-patch", 0);
	L.no = 0;
	while (inf_next(b, n, &pos, &L, &why) > 0) {
		if (L.kl >= 7 && a_pre(L.k, "design."))
			return ap_bad(a, "APP.INF: key not allowed for stock-patch", 0);
		if (L.kl >= 5 && a_pre(L.k, "blob.")) {
			if (L.kl != 6 || L.k[5] < '0' || L.k[5] >= (char)('0' + SP_BLOBS_MAX))
				return ap_bad(a, "APP.INF: bad blob key", 0);
			mask |= 1u << (L.k[5] - '0');
		}
	}
	if (mask & (mask + 1))
		return ap_bad(a, "APP.INF: blob.N numbers have a gap", 0);
	if ((r = ap_opt(a, b, n, "icon", &v, &vl)) < 0)
		return -1;
	if (r) {
		if (!ap_rel_ok(v, vl, 0))
			return ap_bad(a, "APP.INF: bad value of", "icon");
		a_copy(a->icon, v, vl, sizeof a->icon);
	}
	if (ap_one(a, b, n, "base", &v, &vl))
		return -1;
	if (ap_lencrc(v, vl, &a->sp_base_len, &a->sp_base_crc) || !a->sp_base_len || a->sp_base_len > SP_EXE_MAX ||
	    (a->sp_base_len & 3))
		return ap_bad(a, "APP.INF: bad value of", "base");
	if (ap_one(a, b, n, "patch", &v, &vl))
		return -1;
	if (!ap_rel_ok(v, vl, 0))
		return ap_bad(a, "APP.INF: bad value of", "patch");
	a_copy(a->sp_patch.path, v, vl, sizeof a->sp_patch.path);
	for (i = 0; mask >> i & 1; i++) {
		char key[8] = { 'b', 'l', 'o', 'b', '.', (char)('0' + i), 0, 0 };
		if (ap_one(a, b, n, key, &v, &vl))
			return -1;
		if (!ap_rel_ok(v, vl, 0))
			return ap_bad(a, "APP.INF: bad value of", key);
		a_copy(a->sp_blob[i].path, v, vl, sizeof a->sp_blob[i].path);
	}
	a->sp_nblobs = (u8)i;
	if (ap_sum(a, b, n, a->sp_patch.path, &a->sp_patch.len, &a->sp_patch.crc))
		return -1;
	for (i = 0; i < a->sp_nblobs; i++)
		if (ap_sum(a, b, n, a->sp_blob[i].path, &a->sp_blob[i].len, &a->sp_blob[i].crc))
			return -1;
	if (a->icon[0] && ap_sum(a, b, n, a->icon, &a->icon_len, &a->icon_crc))
		return -1;
	return 0;
}

/* ---- files (§3.2, §3.3, §5.1) ---- */
/* Where block i is staged (blocks one after another from SP_STAGE_BLOBS, each rounded up to 4 bytes). */
static u32 sp_blob_stage(const struct app_info *a, u32 i)
{
	u32 at = SP_STAGE_BLOBS, k;

	for (k = 0; k < i; k++)
		at += (a->sp_blob[k].plen + 3u) & ~3u;
	return at;
}

/* One block file: length and CRC-32 against sum., header (magic, version, own CRC, length, zone, alignment), payload CRC.
 * to_ram — the payload goes to its staging place (start A10), otherwise it is only summed. -> 0, −1 (reason in a). */
static int sp_check_blob(struct app_info *a, u32 i, int to_ram)
{
	struct sp_file *f = &a->sp_blob[i];
	char p[APP_PATH_MAX];
	u8 h[SP_BLOB_HDR];
	u32 br = 0, len, c = 0xffffffffu, pc = 0xffffffffu, left, k;
	u8 *dst = 0;

	if (ap_path(p, a->dir, f->path, a_len(f->path)) || ff_open(ffil, p, FA_READ) != 0)
		return ap_bad(a, "block file missing", 0);
	len = ap_fsize();
	if (len != f->len || len < SP_BLOB_HDR || ff_read(ffil, h, SP_BLOB_HDR, &br) != 0 || br != SP_BLOB_HDR) {
		ff_close(ffil);
		return ap_bad(a, "block length does not match", 0);
	}
	c = crc_update(c, h, SP_BLOB_HDR);
	f->dst = sp_g32(h + 8);
	f->plen = sp_g32(h + 12);
	if (sp_g32(h) != SP_BLOB_MAGIC || sp_g32(h + 4) != SP_FMT_VERSION || sp_g32(h + 28) != ~crc_update(0xffffffffu, h, 28) ||
	    sp_g32(h + 20) || sp_g32(h + 24) || f->plen < 1 || f->plen > SP_BLOB_MAX || len != SP_BLOB_HDR + f->plen) {
		ff_close(ffil);
		return ap_bad(a, "block header not valid", 0);
	}
	if ((f->dst & 3) || f->dst < SP_ZONE_LO || f->dst > SP_ZONE_HI - f->plen) {
		ff_close(ffil);
		return ap_bad(a, "block outside the block zone", 0);
	}
	if (sp_blob_stage(a, i) + ((f->plen + 3u) & ~3u) > SP_STAGE_END) {
		ff_close(ffil);
		return ap_bad(a, "blocks too large for staging", 0);
	}
	if (to_ram)
		dst = ah_ram(sp_blob_stage(a, i));
	for (left = f->plen; left; left -= k) {
		u8 *q = dst ? dst + (f->plen - left) : fbuf;
		k = left < sizeof fbuf ? left : sizeof fbuf;
		if (ff_read(ffil, q, k, &br) != 0 || br != k) {
			ff_close(ffil);
			return ap_bad(a, "block read error", 0);
		}
		c = crc_update(c, q, k);
		pc = crc_update(pc, q, k);
	}
	ff_close(ffil);
	if (~c != f->crc)
		return ap_bad(a, "block checksum does not match", 0);
	if (~pc != sp_g32(h + 16))
		return ap_bad(a, "block payload CRC differs", 0);
	return 0;
}

/* Rows of PATCH.BIN (in memory at SP_STAGE_PATCH, n bytes): every rule of §3.2. -> 0, −1 (reason in a). */
static int sp_check_rows(struct app_info *a, const u8 *d, u32 n)
{
	u32 rows = sp_g32(d + 12), i, j, pos = SP_PATCH_HDR, prev_end = 0;

	if (sp_g32(d) != SP_PATCH_MAGIC || sp_g32(d + 4) != SP_FMT_VERSION)
		return ap_bad(a, "PATCH.BIN: bad magic or version", 0);
	if (sp_g32(d + 8) != n)
		return ap_bad(a, "PATCH.BIN: length field differs", 0);
	if (sp_g32(d + n - 4) != ~crc_update(0xffffffffu, d, n - 4))
		return ap_bad(a, "PATCH.BIN: own CRC differs", 0);
	if (rows < 1 || rows > SP_ROWS_MAX || sp_g32(d + 16) != SP_EXE_LOAD || sp_g32(d + 36))
		return ap_bad(a, "PATCH.BIN: bad header field", 0);
	if (sp_g32(d + 20) != a->sp_base_len || sp_g32(d + 24) != a->sp_base_crc)
		return ap_bad(a, "PATCH.BIN: base differs from APP.INF", 0);
	if (sp_g32(d + 32) != a->sp_nblobs)
		return ap_bad(a, "PATCH.BIN: block count differs", 0);
	for (i = 0; i < rows; i++) {
		u32 addr, ln, fl, end;
		if (pos + 8 > n - 4)
			return ap_bad(a, "PATCH.BIN: rows run past the end", 0);
		addr = sp_g32(d + pos);
		ln = sp_g16(d + pos + 4);
		fl = sp_g16(d + pos + 6);
		if (ln < 1 || ln > SP_ROW_LEN_MAX || (fl & ~1u))
			return ap_bad(a, "PATCH.BIN: bad row", 0);
		end = pos + 8 + 2 * ln;
		if (end > n - 4)
			return ap_bad(a, "PATCH.BIN: rows run past the end", 0);
		if (addr < prev_end || addr > 0xFFFFFFFFu - ln)
			return ap_bad(a, "PATCH.BIN: rows not sorted or overlap", 0);
		if (fl & 1) {
			for (j = 0; j < a->sp_nblobs; j++)
				if (a->sp_blob[j].dst <= addr && addr + ln <= a->sp_blob[j].dst + a->sp_blob[j].plen)
					break;
			if (j == a->sp_nblobs)
				return ap_bad(a, "PATCH.BIN: block row outside its block", 0);
		} else if (addr < SP_EXE_LOAD || addr + ln > SP_EXE_ROW_END || addr + ln > SP_EXE_LOAD + a->sp_base_len)
			return ap_bad(a, "PATCH.BIN: row outside the program", 0);
		prev_end = addr + ln;
		pos = (end + 3u) & ~3u;
	}
	if (pos != n - 4)
		return ap_bad(a, "PATCH.BIN: bytes after the rows", 0);
	return 0;
}

/* The whole folder except APP.INF (§5.1; start A10 with to_ram): blocks first (rows refer to them), then PATCH.BIN read into
 * SP_STAGE_PATCH (the app area: free while the menu is shown) and its rows. -> 0, −1 (reason in a). */
static int sp_check(struct app_info *a, int to_ram)
{
	char p[APP_PATH_MAX];
	u32 i, j, n, br = 0;
	u8 *d = ah_ram(SP_STAGE_PATCH);
	int r;

	for (i = 0; i < a->sp_nblobs; i++)
		if (sp_check_blob(a, i, to_ram))
			return -1;
	for (i = 0; i < a->sp_nblobs; i++)
		for (j = i + 1; j < a->sp_nblobs; j++)
			if (a->sp_blob[i].dst < a->sp_blob[j].dst + a->sp_blob[j].plen &&
			    a->sp_blob[j].dst < a->sp_blob[i].dst + a->sp_blob[i].plen)
				return ap_bad(a, "blocks overlap", 0);
	if (ap_path(p, a->dir, a->sp_patch.path, a_len(a->sp_patch.path)) || ff_open(ffil, p, FA_READ) != 0)
		return ap_bad(a, "patch file missing", 0);
	n = ap_fsize();
	if (n != a->sp_patch.len || n < SP_PATCH_HDR + 4 || n > SP_PATCH_MAX || (n & 3)) {
		ff_close(ffil);
		return ap_bad(a, "patch length does not match", 0);
	}
	r = ff_read(ffil, d, n, &br);
	ff_close(ffil);
	if (r || br != n)
		return ap_bad(a, "patch read error", 0);
	if (~crc_update(0xffffffffu, d, n) != a->sp_patch.crc)
		return ap_bad(a, "patch checksum does not match", 0);
	return sp_check_rows(a, d, n);
}

/* ---- start (§5.2) ---- */
/* A5: a file *.iso in the disk root would be installed by the factory program at its start. -> 1 found, 0 none (the whole root
 * was read), −1 cannot read (fail-closed: the caller refuses). */
static int sp_root_iso(void)
{
	int found = 0, r;

	if (ff_opendir(fdir, "/") != 0)
		return -1;
	while ((r = ff_readdir(fdir, finf)) == 0 && finf[FILINFO_FNAME]) {
		const char *nm = (const char *)finf + FILINFO_FNAME;
		u32 l = a_len(nm);
		if (l >= 4 && nm[l - 4] == '.' && (nm[l - 3] | 0x20) == 'i' && (nm[l - 2] | 0x20) == 's' && (nm[l - 1] | 0x20) == 'o')
			found = 1;
	}
	ff_closedir(fdir);
	if (found)
		return 1;
	return r ? -1 : 0;                                   /* a read error before the end is a refusal, not "none" */
}

/* Address of a row's bytes in staging: EXE rows — in the staged base; block rows — in the staged block. */
static u8 *sp_row_at(const struct app_info *a, u32 addr, u32 ln, u32 fl)
{
	u32 j;

	if (!(fl & 1))
		return ah_ram(SP_STAGE_BASE + (addr - SP_EXE_LOAD));
	for (j = 0; j < a->sp_nblobs; j++)
		if (a->sp_blob[j].dst <= addr && addr + ln <= a->sp_blob[j].dst + a->sp_blob[j].plen)
			return ah_ram(sp_blob_stage(a, j) + (addr - a->sp_blob[j].dst));
	return 0;
}

/* A11 (pass 1, no writes) and A12 (pass 2). Rows were checked by sp_check_rows. -> AL_OK or a refusal. */
static int sp_apply(const struct app_info *a)
{
	const u8 *d = ah_ram(SP_STAGE_PATCH);
	u32 rows = sp_g32(d + 12), pass, i, k, pos;
	char *m, *e = al_msg + sizeof al_msg;

	for (pass = 0; pass < 2; pass++)
		for (i = 0, pos = SP_PATCH_HDR; i < rows; i++) {
			u32 addr = sp_g32(d + pos), ln = sp_g16(d + pos + 4), fl = sp_g16(d + pos + 6);
			u8 *q = sp_row_at(a, addr, ln, fl);
			const u8 *old = d + pos + 8, *neu = old + ln;
			if (!q)
				return al_fail(AL_SP_ROW, "row outside its block", 0);
			for (k = 0; k < ln; k++) {
				if (!pass && q[k] != old[k]) {
					m = a_cat(al_msg, "row ", e);
					m = a_dec(m, i, e);
					m = a_cat(m, " at 0x", e);
					m = a_hex(m, addr, 8, e);
					a_cat(m, ": old bytes differ", e);
					al_code = AL_SP_ROW;
					return AL_SP_ROW;
				}
				if (pass)
					q[k] = neu[k];
			}
			pos = (pos + 8 + 2 * ln + 3u) & ~3u;
		}
	if (~crc_update(0xffffffffu, ah_ram(SP_STAGE_BASE), a->sp_base_len) != sp_g32(d + 28))
		return al_fail(AL_SP_RESULT, "result sum differs", 0);
	return AL_OK;
}

/* Start of a stock-patch folder: A3–A16 (A1, A2 — apps_precheck; A7 — the caller waits for the NOR-free condition as for
 * "Standard": run_menu MA_GO / MA_PEND, menu_tap_now). Every refusal returns with nothing changed outside staging and the screen.
 * Needs no ESP module: the FPGA design is identified over the FPGA bus (ah_kind), the key record is only set by a module that answers. */
static int sp_launch(struct app_info *a)
{
	u8 hdr[32];
	u32 lv, i, crc, *mv;
	const u8 *live, *st;
	int r;

	if (ah_kind() != AK_STOCK)                                                           /* A3 */
		return al_fail(AL_SP_FPGA, "factory FPGA design needed: switch the device off and on", 0);
	lv = ah_batt();                                                                      /* A4 */
	if (lv == LDR_BATT_UNKNOWN)
		return al_fail(AL_BATT, "battery not measured yet", 0);
	if (lv < SP_BATT_MIN)
		return al_fail(AL_BATT, "battery below 20 %", 0);
	r = sp_root_iso();                                                                   /* A5 */
	if (r)
		return al_fail(AL_SP_ISO, r > 0 ? "an .iso in the disk root would be installed by the factory program"
		                                : "disk root cannot be read", 0);
	if (ah_sp_state())                                                                   /* A6 */
		return al_fail(AL_SP_STATE, "unexpected device state", 0);
	ah_note("Reading the installed program from NOR...");
	if (ah_sp_nor_read(SP_NOR_EXE_HDR, hdr, sizeof hdr) || hdr[4] != 'e' || hdr[5] != 'G' || hdr[6] != 'O' ||   /* A8 */
	    hdr[7] != 'N' || hdr[8] != '.' || hdr[9] != 'E' || hdr[10] != 'X' || hdr[11] != 'E' ||
	    sp_g32(hdr + 16) - 0x20u != a->sp_base_len)
		return al_fail(AL_SP_NOR, "NOR program header differs", 0);
	if (ah_sp_nor_read(SP_NOR_EXE, ah_ram(SP_STAGE_BASE), a->sp_base_len))              /* A9 */
		return al_fail(AL_SP_NOR, "NOR read failed", 0);
	crc = ~crc_update(0xffffffffu, ah_ram(SP_STAGE_BASE), a->sp_base_len);
	if (crc != a->sp_base_crc)
		return al_fail(AL_SP_BASE, "installed program is not the base this variant was built for", 0);
	if (sp_check(a, 1))                                                                  /* A10 */
		return al_fail(AL_FW, a->reason, 0);
	if (sp_g32(ah_ram(SP_STAGE_PATCH) + 24) != crc)
		return al_fail(AL_SP_BASE, "installed program is not the base this variant was built for", 0);
	if ((r = sp_apply(a)) != AL_OK)                                                      /* A11, A12 */
		return r;
	live = ah_live(SP_LIVE_CHECK);                                                       /* A13 */
	st = ah_ram(SP_STAGE_BASE + (SP_LIVE_CHECK - SP_EXE_LOAD));
	for (i = 0; i < SP_LIVE_CHECK_N; i++)
		if (live[i] != st[i])
			return al_fail(AL_SP_STATE, "unexpected device state", 0);
	mv = (u32 *)ah_ram(SP_RR_MOVES);                                                     /* move list for part B */
	mv[0] = 1u + a->sp_nblobs;
	mv[1] = SP_STAGE_BASE;
	mv[2] = SP_EXE_LOAD;
	mv[3] = a->sp_base_len;
	for (i = 0; i < a->sp_nblobs; i++) {
		mv[4 + 3 * i] = sp_blob_stage(a, i);
		mv[5 + 3 * i] = a->sp_blob[i].dst;
		mv[6 + 3 * i] = a->sp_blob[i].plen;
	}
	{                                                                                    /* A14 */
		char line[80], *d = line, *e = line + sizeof line;
		d = a_cat(d, "Starting ", e);
		d = a_cat(d, a->name, e);
		a_cat(d, "... power off to return", e);
		ah_note(line);
	}
	ah_sp_go();                                                                          /* A15, A16, part B */
	return al_fail(AL_FW, "the restart returned to the loader", 0);
}
