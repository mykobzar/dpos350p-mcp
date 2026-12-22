/* Charge flag and power-off on empty battery - loader accesses to the FPGA outside app launch (L4.1, new file).
 * Built both for the device (loader.c, after pe_bus.c, fpga_id.c, ldr_files.c) and for the PC (check/porte/ldrpaths.c - port E test
 * along the loader paths). Decision Ch-011: outside factory mode the loader does NOT call the stock firmware's exchange functions with the
 * FPGA (fpga_read_charge_flag 0x4004a278, fpga_write_cmd 0x4004927c, fpga_write_data 0x40049214, fpga_bus_dir_in 0x400490dc):
 * their fpga_bus_dir_out makes D outputs before PE2 = 1 - an output clash on D (per the bus spec, the "stock firmware after
 * reset" line). Everything uses its own exchange in pe_bus.c (P-E1...P-E5), address in two bytes (per the loader spec), registers and values
 * - the same as the stock firmware's:
 *  - charge flag: register 2, bit 0 (fpga_read_charge_flag, dpos_named.c:33111-33119: fpga_write_cmd(2), fpga_read_byte, & 1);
 *    in S9 - the same address 0x0002 (per the FPGA design spec). The stock FPGA design takes the last of two address bytes: on the device the ID and the charge
 *    flag 0x0002 were read this way by the C1TEST app with the stock FPGA design (ID a5 a5 5a 5a 5a 5a 5a 5a, flag 1);
 *  - power-off in the stock form: register 3, data 1 (fpga_power_off, dpos_named.c:33066-33072), then/before - 0xA5 to 0x0003
 *    (per the FPGA design spec, order from "Exceptions for the loader").
 * The FPGA design kind is fresh (Ch-011): identification right before the flag and right after it in one call; there is no kind cache, so
 * FPGA design loading by the ESP module (from the PC or at the loader's request) leaves nothing stale. FPGA design not identified (loading in progress,
 * garbage, "S8") - the flag is not read, the previous value stays, but no longer than 5 s from the last successful read (LF_STALE_MS), then 0.
 * In factory mode the flag is kept by the stock firmware itself: its power_poll calls fpga_read_charge_flag every frame
 * (ui_render_and_present, dpos_named.c:23876-23879; power_poll :33269-33274) - the loader only reads the byte, it does not access
 * the FPGA. In an app the loader does not run.
 * Needed from the includer: ldr_mode, LDR_MENU, fid_*, pe_session_* and
 *   LF_NOW()        ms since power-on (device - REG32(FW_TICK_MS));
 *   LF_FLAG         stock firmware charge flag byte, lvalue (device - REG8(FW_CHARGE_FLAG), 0x405455e1);
 *   LF_SLEEP_MS(ms) pause (device - pe_delay_us in steps of 1000). */

#define LF_FLAG_MS 500u                 /* flag at most once per 500 ms (= USB_POLL_MS, usblink.c): sessions with the stock FPGA design - no
                                             more than needed (L1 review N-3); lb_poll - once per ~1 s */

#define LF_STALE_MS 5000u               /* L4.1 return 1 (review S-2): the previous value with an unidentified FPGA design lives no longer than 5 s from
                                             the last successful read; then - 0 "not charging": a stuck 1 would not keep the device
                                             powered on with an empty battery (lb_decide, loader.c lb_poll) */
static u32 lf_t, lf_valid, lf_ok_t;     /* lf_ok_t - time of the last successful read */
static int lf_flag;                     /* last value read, 1/0 */
u32 lf_reads, lf_skips;                 /* counters: read with own exchange; skipped - FPGA design not identified or changed */

/* FPGA design kind: S9 or stock (its exact ID); anything else - FID_UNKNOWN. Only reads of 0x0001 (and 0x006C for "our" ID). */
static int lf_kind(void)
{
	struct fid f;

	fid_identify(&f);
	return f.kind == FID_S9 || f.kind == FID_STOCK ? f.kind : FID_UNKNOWN;
}

/* -> 1/0. Menu: own exchange (kind - before and after the read, must match); factory mode and the rest - the stock firmware byte. */
static int ldr_charge_flag(void)
{
	u32 now;
	int k, f;

	if (ldr_mode != LDR_MENU)
		return LF_FLAG & 1;
	now = LF_NOW();
	if (lf_valid && now - lf_t < LF_FLAG_MS)
		return lf_flag;
	lf_t = now;
	lf_valid = 1;
	k = lf_kind();
	if (k != FID_UNKNOWN && (f = fid_charge_flag()) >= 0 && lf_kind() == k) {
		lf_flag = f;
		LF_FLAG = (u8)lf_flag;          /* like fpga_read_charge_flag: the stock firmware byte (screen, info block ah_env) */
		lf_reads++;
		lf_ok_t = now;
	} else {
		lf_skips++;
		if (lf_flag && now - lf_ok_t >= LF_STALE_MS) {
			lf_flag = 0;                /* the previous value's lifetime expired - "not charging" (the safe side) */
			LF_FLAG = 0;
		}
	}
	return lf_flag;
}

/* ---- power-off on empty battery (launcher.c r7j:263-293; per the loader spec and the FPGA design spec "Exception for the loader") ----
 * The "stock" form - data 1 to register 3 (what the stock firmware's fpga_power_off does, without its endless loop), the "new" one -
 * 0xA5 to 0x0003 (per the FPGA design spec, Pit-5); both with own exchange per P-E. By the kind identified right before the write (L4.1, fix S-1):
 *  - stock - ONLY its bytes: one address byte 0x03, then 0x01 (fid_power_off_stock) - what the stock firmware and r7j sent
 *    (proven on the device by r7j); no guesses about other bytes for the stock FPGA design;
 *  - S9 - 0xA5 to 0x0003, after 0.3 s - the stock form with a two-byte address (fid_power_off_stock_a16): S9 does not execute 0x01;
 *  - not identified (garbage, "S8", loading in progress) - the stock form with a two-byte address, after 0.3 s - 0xA5: whatever the FPGA design,
 *    the address is exactly register 3 / 0x0003 (the stock one takes the last byte, a new-exchange FPGA design - both; a single byte in a new-exchange FPGA design
 *    would merge with the previous one); 0x01 and 0xA5 in register 3 do nothing except power-off (per the FPGA design spec, Pit-5).
 * 0.3 s between forms (the stock FPGA design powers down in ~0.15 s). Return = the device did not power down within 1.3 s (branch "power off FAILED",
 * retry at most once per 60 s, loader.c lb_shutdown_if_empty). */
static void ldr_power_off(void)
{
	struct fid f;

	fid_identify(&f);
	if (f.kind == FID_STOCK)
		fid_power_off_stock();
	else if (f.kind == FID_S9) {
		fid_power_off_s9();
		LF_SLEEP_MS(300);
		fid_power_off_stock_a16();
	} else {
		fid_power_off_stock_a16();
		LF_SLEEP_MS(300);
		fid_power_off_s9();
	}
	LF_SLEEP_MS(1000);
}
