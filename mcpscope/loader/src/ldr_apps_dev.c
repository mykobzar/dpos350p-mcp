/* App launch - the part that exists only on the device (mcpscope loader, stage L3, new file): ah_* functions
 * for ldr_apps.c. Included in loader.c after pe_bus.c, fpga_id.c, ldr_files.c, ldr_upd.c, ldr_apps.c.
 *  - channel to the ESP module over SPI0 for FPGA design loading (per the ESP module spec and the loader spec): frames of kind 7 (image chunk) and 8 (command,
 *    reply "DSF1"). BASIS - what works on the device in the previous loader launcher8 r7j (commit 6270317):
 *    patch/plugin/esplink.c:6-23, 31-112 (el_delay, el_cs_pulse, el_xfer, el_bus_on, el_bus_off; exchange with the ESP module - only
 *    SPI0 controller registers 0x01C68000, the functions of pins PC0...PC3 are not changed: the stock firmware sets them) and
 *    patch/plugin/loader_c4.c:185-280, 448-487 (c4_frame, c4_cmd, c4_cmd_wait, chunk loop). The ESP module firmware is not changed.
 *    Differences: no c4_dbg accounting (r7j MEM_READ diagnostics); el_delay - pe_delay_us (the same 24 MHz counter);
 *  - identification and power-button lockout - functions of fpga_id.c (per the FPGA design spec; untested until C1 - R-40);
 *  - device info for the info block, handing control to the app (per the loader spec; launcher.c r7j:412-421). */

/* ---- SPI0 (patch/plugin/esplink.c:6-23) ---- */
#define EL_TCR 0x01c68008u
#define EL_FCR 0x01c68018u
#define EL_FSR 0x01c6801cu
#define EL_CCR 0x01c68024u
#define EL_MBC 0x01c68030u
#define EL_MTC 0x01c68034u
#define EL_BCC 0x01c68038u
#define EL_TXD 0x01c68200u
#define EL_RXD 0x01c68300u
#define EL_CLK_N 2u
#define EL_MAGIC 0x314c5344u            /* "DSL1" */
#define EL_REPLY_WAIT_US 400u
#define EL_FRAME_WAIT_US 1200u
#define AE_T_PIECE 7u
#define AE_T_CMD   8u
#define AE_PIECE   4064u                /* image bytes in a kind-7 frame (loader_c4.c:18) */
#define AE_REPLY_MAGIC 0x31465344u      /* "DSF1" */
#define AE_STATUS_STEP_MS 10u
#define AE_REPLY_WAIT_MAX_US 2000u

static u32 el_seq, el_ccr;
static u32 ae_frame_buf[(AE_PIECE + 64) / 4] __attribute__((aligned(8)));
static u32 ae_reply[16];

static u32 el_cnt(void)
{
	u32 lo, hi;

	__asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
	(void)hi;
	return lo;
}

static void el_delay(u32 us)
{
	pe_delay_us(us);
}

static void el_cs_pulse(void)
{
	REG32(EL_TCR) = REG32(EL_TCR) & 0xffffff4fu;
	el_delay(2);
	REG32(EL_TCR) = (REG32(EL_TCR) & 0xffffff4fu) | 0x80;
	el_delay(80);
}

/* len - a multiple of 32. out = 0 - empty bytes; in = 0 - received data not needed. */
static int el_xfer(const u32 *out, u32 *in, u32 len)
{
	u32 t = out ? len : 0, r = len, start = el_cnt(), i;

	REG32(EL_MBC) = len;
	REG32(EL_MTC) = t;
	REG32(EL_BCC) = t;
	REG32(EL_TCR) |= 0x80000000u;
	while (t || r) {
		if (t && ((REG32(EL_FSR) >> 16) & 0xff) < 0x20) {
			for (i = 0; i < 8; i++)
				REG32(EL_TXD) = *out++;
			t -= 32;
		}
		if (r && (REG32(EL_FSR) & 0xff) >= 0x20) {
			for (i = 0; i < 8; i++) {
				u32 w = REG32(EL_RXD);
				if (in)
					*in++ = w;
			}
			r -= 32;
		}
		if (el_cnt() - start > 50000u * 24u)
			return -1;
	}
	while (REG32(EL_TCR) & 0x80000000u)
		if (el_cnt() - start > 50000u * 24u)
			return -1;
	return 0;
}

/* Rework 1 L2-S (review N-4): is an exchange in progress (TCR bit 31 XCH) - for the ESP_* channel (ldr_esp_dev.c es_xfer); read only. */
static int el_xch_busy(void)
{
	return (REG32(EL_TCR) & 0x80000000u) != 0;
}

static void el_bus_on(void)
{
	el_ccr = REG32(EL_CCR);
	REG32(EL_CCR) = EL_CLK_N | 0x1000;
	REG32(EL_FCR) |= 0x80008000u;
}

static void el_bus_off(void)
{
	REG32(EL_FCR) |= 0x80008000u;
	REG32(EL_CCR) = el_ccr;
}

/* Frame to the ESP module (loader_c4.c:189-235). reply_wait_us = 0 - no reply (chunk). -> 0 / -1. */
static int ae_frame(u32 type, const u8 *pl, u32 n, u32 reply_wait_us)
{
	u8 *q = (u8 *)&ae_frame_buf[4];
	u32 i, c, total = (n + 20 + 31) & ~31u;

	for (i = 0; i < n; i++)
		q[i] = pl[i];
	c = proto_crc32(q, n);
	q[n] = (u8)c; q[n + 1] = (u8)(c >> 8); q[n + 2] = (u8)(c >> 16); q[n + 3] = (u8)(c >> 24);
	ae_frame_buf[0] = EL_MAGIC;
	ae_frame_buf[1] = ++el_seq;
	ae_frame_buf[2] = type;
	ae_frame_buf[3] = n;
	el_cs_pulse();
	if (reply_wait_us)
		es_sent();                             /* return 1 L4-S (L4 review S-3): frame 8 opens the ESP module reply window (S-7) - */
	if (el_xfer(ae_frame_buf, 0, total))       /* the same accounting as for the ESP_* and Wi-Fi channels (es.open, es.last_tx) */
		return -1;
	el_cs_pulse();
	if (!reply_wait_us) {
		el_delay(EL_FRAME_WAIT_US);
		return 0;
	}
	el_delay(reply_wait_us);
	if (el_xfer(0, 0, 256))
		return -1;
	el_cs_pulse();
	if (el_xfer(0, ae_reply, 64))
		return -1;
	el_cs_pulse();
	es_sent();
	if (ae_reply[0] != AE_REPLY_MAGIC || ae_reply[1] != el_seq || proto_crc32((const u8 *)ae_reply + 4, 44) != ae_reply[12])
		return -1;
	es_reply_good();
	return 0;
}

static void ae_take(u32 r[AR_WORDS])
{
	u32 i;
	for (i = 0; i < AR_WORDS; i++)
		r[i] = ae_reply[2 + i];
}

static int ah_esp_cmd(u32 op, u32 a, u32 b, u32 c, u32 r[AR_WORDS])    /* loader_c4.c:242-256 */
{
	u32 p[4] = { op, a, b, c }, t;
	int x;

	for (t = 0; t < 3; t++) {
		el_bus_on();
		x = ae_frame(AE_T_CMD, (const u8 *)p, sizeof p, EL_REPLY_WAIT_US);
		el_bus_off();
		if (!x) {
			ae_take(r);
			return 0;
		}
		el_delay(2000);
	}
	return -1;
}

static void ah_sleep_ms(u32 ms)
{
	while (ms--)
		el_delay(1000);
}

static int ah_esp_cmd_wait(u32 op, u32 a, u32 max_ms, u32 r[AR_WORDS])   /* loader_c4.c:258-288 */
{
	u32 p[4], t, t0 = REG32(FW_TICK_MS), wait = EL_REPLY_WAIT_US, ms;
	int x;

	p[0] = op; p[1] = a; p[2] = 0; p[3] = 0;
	for (t = 1;; t++) {
		el_bus_on();
		x = ae_frame(AE_T_CMD, (const u8 *)p, sizeof p, wait);
		el_bus_off();
		ms = REG32(FW_TICK_MS) - t0;
		if (!x)
			ae_take(r);
		if (!x || ms >= max_ms || t * AE_STATUS_STEP_MS >= max_ms)
			return x;
		ah_sleep_ms(AE_STATUS_STEP_MS);
		wait = wait * 2 < AE_REPLY_WAIT_MAX_US ? wait * 2 : AE_REPLY_WAIT_MAX_US;
	}
}

/* Image chunks in order from what the ESP module has; after a loss - from its rx_next (loader_c4.c:448-487). */
static int ah_esp_send(const u8 *img, u32 n, u32 crc, u32 r[AR_WORDS])
{
	u32 tries, off;

	for (tries = 0, off = 0; off < n && tries < 4;) {
		u32 k, p0 = off;
		el_bus_on();
		for (k = 0; k < 16 && off < n; k++) {
			u32 len = n - off < AE_PIECE ? n - off : AE_PIECE, i;
			u32 *h = (u32 *)fbuf;
			h[0] = n; h[1] = off; h[2] = crc;
			for (i = 0; i < len; i++)
				fbuf[12 + i] = img[off + i];
			if (ae_frame(AE_T_PIECE, fbuf, 12 + len, 0))
				break;
			off += len;
		}
		el_bus_off();
		if (ah_esp_cmd_wait(AE_OP_STATUS, 0, AE_STATUS_WAIT_MS, r))
			return -1;
		if (r[AR_TOTAL] != n || r[AR_RXNEXT] > n) {
			if (p0 || ++tries >= 4)
				return -2;
			off = 0;
			continue;
		}
		off = r[AR_RXNEXT];
		ah_prog(LDR_UI_P_LOAD, off / (n / 1000u + 1u));   /* n >= 1024 (apps_launch_do); drawn when the percent changed */
		if (off <= p0)
			tries++;
	}
	return off < n ? -2 : 0;
}

/* ---- identification and lockout (fpga_id.c; per the FPGA design spec) ---- */
static u32 ah_batt(void) { return ldr_batt_level(); }
static int ah_kind(void) { return fid_kind_now(); }
static int ah_lock_set(void) { return fid_lock_set(0); }
static int ah_lock_clear(void) { return fid_lock_clear(); }

static int ah_check_design(u32 build, u8 id[8], u8 sig[8])
{
	struct fid f;
	u32 i;
	int r = fid_check_design(&f, build);

	for (i = 0; i < 8; i++) {
		id[i] = f.id[i];
		sig[i] = f.sig[i];
	}
	return r;
}

/* ---- screen, info, handover ---- */
/* 3.0.0: progress on the tile of the app that is starting (ldr_mdraw.c menu_prog): nothing is exchanged, and nothing is drawn while the
 * number is the same. Called between exchanges only: after a STATUS answer, never inside a burst of frames. */
static void menu_prog(u32 mode, u32 part, u32 secs);

static void ah_prog(u32 mode, u32 part) { menu_prog(mode, part, 0); }

/* L4.1: waiting for the ESP module after power-on — the seconds left on the tile and USB servicing (PC requests get the reply
 * apps_wait_gate "busy, ESP module starting"; the Wi-Fi channel goes through the ESP module - it is not there yet). Pause step - 10 ms. */
static void ah_wait_note(u32 left_s)
{
	u32 all = AE_BOOT_WAIT_MS / 1000u;

	if (left_s > all)
		left_s = all;
	menu_prog(LDR_UI_P_WAIT, (all - left_s) * 1000u / all, left_s);
}

static void ah_wait_sleep(u32 ms)
{
	while (ms) {
		u32 k = ms < 10u ? ms : 10u;

		usb_service();
		ah_sleep_ms(k);
		ms -= k;
	}
}

#define SID_BASE_ 0x01C23800u             /* fw/core/bootinfo_abi.h:93-95 (U-Boot sunxi: SUNXI_SID_BASE, 4 words) */
extern u32 fw_check;                      /* loader.c */

static void ah_env(struct ldr_bootinfo *bi)
{
	u32 i;
	const char *b = PLUGIN_BUILD;

	for (i = 0; i < 16; i++)
		bi->launcher[i] = *b ? *b++ : 0;
	bi->fw_check = fw_check;
	for (i = 0; i < 4; i++)
		bi->sid[i] = REG32(SID_BASE_ + 4 * i);
	if (REG8(FW_USB_TYPE) == USB_CDC)
		bi->flags |= LBI_F_USB_ON;
	if (REG32(FW_USB_CONNECTED))
		bi->flags |= LBI_F_USB_HOST;
	if (REG8(FW_CHARGE_FLAG) & 1)
		bi->flags |= LBI_F_CHARGING;
	bi->fb_addr = FW_FB_FRONT;
	bi->fb_w = FB_W;
	bi->fb_h = FB_H;
	bi->fb_stride = FB_STRIDE;
	bi->fb_format = 1;
}

static u8 *ah_ram(u32 addr) { return (u8 *)addr; }

/* Step 7 (launcher.c r7j:412-421): data cache - to memory, instruction cache and branch predictor - flush, jump to the entry point.
 * A preempting app does not return (per the loader spec). If it returned - restart by the watchdog timer (interpretation P-8): what it
 * managed to do with the device is unknown, continuing to run inside the stock firmware is not allowed. */
static void ah_jump(u32 entry)
{
	ldr_mode = LDR_APP;
	((void (*)(void))FW_DCACHE_CLEAN)();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	((void (*)(void))entry)();
	fw_reboot();
	for (;;)
		;
}
