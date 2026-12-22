/* FPGA design identification over the new exchange, charge flag, power-off, power-button lockout.
 * Per the loader spec (launch step 4) and the FPGA design spec (S1: A2.3, A2.4, A4, A4.1, A5). All exchanges go through pe_bus.c
 * (address in two bytes, slow strobe, P-E5 at the start of every session). The loader accesses only the A2.3 registers:
 * read 0x0001, 0x006C, 0x0002; write 0x006C, 0x0003.
 * R-40: this code is installed without a test until stage C1 - the model of the FPGA design's service part is made there.
 * L4.1: both the charge flag and the stock-form power-off use this same exchange for any FPGA design (Ch-011; ldr_fpga.c).
 * Basis - loader_c4.c r7j (c4_sig_usercode, c4_fpga_kind, c4_btn_enable; patch/plugin/loader_c4.c:163-182, 335-389)
 * and launcher.c r7j (lb_charge_flag, patch/plugin/launcher.c:316-348); differences - letters "S9", map version,
 * two address bytes, power-off with value 0xA5. */

#define FID_REG_ID    0x0001u          /* port, A5 A5 5A 5A in a loop (S1 A4) */
#define FID_REG_CHG   0x0002u          /* bit 0 - charge flag (S1 A4; in the stock FPGA design and scope8 - reg. 0x02) */
#define FID_REG_OFF   0x0003u          /* 0xA5 - power off (S1 A5, Pit-5) */
#define FID_REG_SIG   0x006Cu          /* 8-byte signature; writing bit 0 - power-button lockout (Pit-4) */
#define FID_OFF_VALUE 0xA5u
#define FID_SIG_TRIES 3u               /* three mismatched sums in a row - "FPGA design not identified" (S1 A2.4) */
#define FID_STOCK_READS 3u             /* "stock FPGA design" - its exact reply three times in a row (loader_c4.c:300-325) */

enum { FID_UNKNOWN = 0, FID_STOCK = 1, FID_S8 = 2, FID_S9 = 3 };
enum { FID_WHY_OK = 0, FID_WHY_BUS = 1, FID_WHY_ID = 2, FID_WHY_SUM = 3, FID_WHY_LETTERS = 4, FID_WHY_MAP = 5,
       FID_WHY_BUILD = 6 };

/* Shared map versions the loader accepts (S1 A4: "currently one - 0x10"). */
static const u8 fid_maps[] = { 0x10 };

struct fid {
	int kind;                          /* FID_* */
	int why;                           /* FID_WHY_* - why not S9 (for the refusal text) */
	u8 id[8], sig[8];
	u32 build;                         /* build number from the signature, bytes 3, 4 big-endian (A4.1) */
	u32 map;                           /* signature byte 2 = map version 0x0000 (A4.1) */
};

static int fid_is_ours_id(const u8 id[8])
{
	u32 i;

	for (i = 0; i < 8; i++)
		if (id[i] != (i & 2 ? 0x5Au : 0xA5u))
			return 0;
	return 1;
}

static int fid_is_stock_id(const u8 id[8])
{
	static const u8 stock[8] = { 0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A };
	u32 i;

	for (i = 0; i < 8; i++)
		if (id[i] != stock[i])
			return 0;
	return 1;
}

static u32 fid_xor(const u8 s[8])
{
	u32 i, x = 0;

	for (i = 0; i < 8; i++)
		x ^= s[i];
	return x;
}

/* One attempt: ID, and only for "our" ID - the signature (0x6C is not sent to the stock FPGA design, loader_c4.c:163-166).
 * A mismatched signature sum - the signature is re-read from the address bytes, up to three times (S1 A2.4). */
static void fid_identify(struct fid *f)
{
	u32 t, i;

	for (i = 0; i < 8; i++)
		f->id[i] = f->sig[i] = 0;
	f->kind = FID_UNKNOWN;
	f->build = f->map = 0;
	if (pe_session_regr(FID_REG_ID, f->id, 8)) {
		f->why = FID_WHY_BUS;
		return;
	}
	if (fid_is_stock_id(f->id)) {
		f->kind = FID_STOCK;
		f->why = FID_WHY_LETTERS;
		return;
	}
	if (!fid_is_ours_id(f->id)) {
		f->why = FID_WHY_ID;
		return;
	}
	for (t = 0; t < FID_SIG_TRIES; t++) {
		if (pe_session_regr(FID_REG_SIG, f->sig, 8)) {
			f->why = FID_WHY_BUS;
			return;
		}
		if (!fid_xor(f->sig))
			break;
	}
	if (t == FID_SIG_TRIES) {
		f->why = FID_WHY_SUM;
		return;
	}
	f->build = (u32)f->sig[3] << 8 | f->sig[4];
	f->map = f->sig[2];
	if (f->sig[0] == 'S' && f->sig[1] == '8') {
		f->kind = FID_S8;              /* old exchange: the new loader does not accept such an FPGA design (per the loader spec) */
		f->why = FID_WHY_LETTERS;
		return;
	}
	if (f->sig[0] != 'S' || f->sig[1] != '9') {
		f->why = FID_WHY_LETTERS;
		return;
	}
	for (i = 0; i < sizeof fid_maps; i++)
		if (f->map == fid_maps[i])
			break;
	if (i == sizeof fid_maps) {
		f->why = FID_WHY_MAP;          /* "FPGA design not supported" (S1 A4, 0x0000) */
		return;
	}
	f->kind = FID_S9;
	f->why = FID_WHY_OK;
}

/* Identification for app launch (per the loader spec, launch step 4): S9, map version from the list, build number = want (0 - any).
 * -> 0 identified, -1 not (f->why). */
static int fid_check_design(struct fid *f, u32 want_build)
{
	fid_identify(f);
	if (f->kind != FID_S9)
		return -1;
	if (want_build && f->build != (want_build & 0xffffu)) {
		f->why = FID_WHY_BUILD;
		return -1;
	}
	return 0;
}

/* Charge flag: 0x0002 bit 0 with own exchange (S1 A4). -> 1/0, -1 - there was no exchange. L4.1 (Ch-011): the same exchange is used also for
 * the stock FPGA design (its register 2, command 2 - fpga_read_charge_flag, dpos_named.c:33111-33119; address 0x00, 0x02 - the stock one takes
 * the last byte, confirmed by a read on the device); decided and called by ldr_fpga.c ldr_charge_flag. The stock firmware function is no longer
 * called. Former name - fid_charge_flag_s9. */
static int fid_charge_flag(void)
{
	u8 v;

	if (pe_session_regr(FID_REG_CHG, &v, 1))
		return -1;
	return v & 1;
}

/* Power-off by an FPGA design with the new exchange: 0xA5 to 0x0003 as a separate exchange (S1 A5, Pit-5; A2.4). -> -1 - there was no exchange. */
static int fid_power_off_s9(void)
{
	u8 v = FID_OFF_VALUE;

	return pe_session_regw(FID_REG_OFF, &v, 1);
}

/* Power-off in the stock form - data 1 to register 3 (the stock firmware's fpga_power_off, dpos_named.c:33066-33072: fpga_write_cmd(3),
 * fpga_write_data(1)). L4.1 (fix S-1): to an FPGA design IDENTIFIED as stock - exactly its bytes: one
 * address byte 0x03, then 0x01 (pe_session_regw_stock), lines per P-E. -> -1 - there was no exchange. */
static int fid_power_off_stock(void)
{
	u8 v = 0x01u;

	return pe_session_regw_stock(FID_REG_OFF, &v, 1);
}

/* The same value to an FPGA design NOT identified as stock (S9 - in the second form; unidentified - in the first): address in two bytes 0x00, 0x03
 * (per the loader spec, launch step 4). For S9 and any new-exchange FPGA design this is exactly 0x0003 regardless of the previous byte (a single byte would merge with
 * the previous one) and 0x01 is not executed there (Pit-5); the stock FPGA design, if identification did not recognize it, takes the last
 * of the two bytes (reading this way was proven on the device) - that is, it gets register 3. -> -1 - there was no exchange. */
static int fid_power_off_stock_a16(void)
{
	u8 v = 0x01u;

	return pe_session_regw(FID_REG_OFF, &v, 1);
}

/* ---- Power-button lockout (S1 A5, Pit-4; per the loader spec and the ESP module spec, FPGA design loading steps) ----
 * Set only by whoever asks the ESP module to load the FPGA design (ldr_apps.c al_load_design, since stage L3), and only
 * for an FPGA design identified right before the write; after loading it is cleared, checked by re-reading bit 2 of signature byte 6. */

/* Which FPGA design is in the chip - for the lockout decision before loading (per the ESP module spec; one rule, like c4_fpga_kind r7j,
 * patch/plugin/loader_c4.c:300-325): S9 - "our" ID and a valid "S9" signature with a map version from the list; stock - only its
 * exact reply A5 A5 5A 5A 5A 5A 5A 5A three times in a row (with a 1 ms pause); everything else (garbage, "our" ID without a valid
 * signature, signature "S8" - the old exchange, which the new loader does not accept) - FID_UNKNOWN: no loading. */
static int fid_kind_now(void)
{
	struct fid f;
	u32 t, n_stock = 0;

	for (t = 0; t < 2 * FID_STOCK_READS + 2; t++) {
		if (t)
			PE_DELAY_US(1000);
		fid_identify(&f);
		if (f.kind == FID_S9)
			return FID_S9;
		if (f.kind != FID_STOCK) {
			n_stock = 0;
			continue;
		}
		if (++n_stock >= FID_STOCK_READS)
			return FID_STOCK;
	}
	return FID_UNKNOWN;
}
static int fid_lock_set(u32 want_build)
{
	struct fid f;
	u8 v = 1;

	if (fid_check_design(&f, want_build))
		return -1;
	if (pe_session_regw(FID_REG_SIG, &v, 1))
		return -1;
	fid_identify(&f);
	return f.kind == FID_S9 && (f.sig[6] & 4) ? 0 : -1;
}

/* -> 0 lockout cleared (re-read bit 2 = 0); 1 - the stock FPGA design is running (0x6C is not sent to it, nothing to write);
 * -1 - not cleared or FPGA design not identified (the lockout is considered active). */
static int fid_lock_clear(void)
{
	struct fid f;
	u32 t, n_stock = 0;
	u8 v = 0;

	for (t = 0; t < 2 * FID_STOCK_READS + 2; t++) {
		fid_identify(&f);
		if (f.kind == FID_STOCK) {
			if (++n_stock >= FID_STOCK_READS)
				return 1;
			continue;
		}
		n_stock = 0;
		if (f.kind != FID_S9)
			return -1;
		if (!(f.sig[6] & 4))
			return 0;
		if (pe_session_regw(FID_REG_SIG, &v, 1))
			return -1;
	}
	return -1;
}
