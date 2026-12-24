/* "Service" on the device: start, main loop, touch, battery, USB, drawing.  Core files come from mcpscope/tools/c1/app/core
 * (build.py).  The state of the screens is in sv_app.c; this file is the only one that knows the hardware around it.
 * The app writes no FPGA register except the power-off of an empty battery (core/power.c) and reads only the ID and the
 * charge flag; it needs no FPGA design of its own. */
#include "hw.h"
#include "bootinfo.h"
#include "fpga_bus.h"
#include "usb_musb.h"
#include "batt_calc.h"
#include "proto.h"
#include "nor.h"
#include "sv_app.h"
#if SV_LEVEL >= 4
#include "recovery.h"
#endif
#include "fn.h"
#include "fn_fonts.h"

#define W 1022
#define H 600
#define OPS 1200
#define DRAW_GAP_MS 100u                        /* progress is redrawn at most this often */
#define IMAGE_ADDR 0x40100000u                  /* pool 0 of core/mem.c (not used here): 16 MB for the flash image */
#define CHARGE_REG 0x0002u                      /* FPGA register, bit 0: charging */
#define SID_BASE   0x01C23800u                  /* chip serial number, as the loader reads it (ldr_apps_dev.c) */
#define READ_MS    5000u                        /* the last screen before the recovery mode stays this long: what to do on the PC */
#define LOW_HOLD_MS   60000u                    /* empty battery: rules of c1test (c1/app/apps/c1test/main.c) */
#define LOW_MIN_N     30u
#define LOW_GRACE_MS  120000u

static u16 frame[W * H] ALIGNED(64);            /* whole-frame composing buffer of the style kit, outside the screen memory */
static fn_op ops[OPS];
static u8 chunk[SV_CHUNK] ALIGNED(64);
static fn_ctx ui;
static sv_app app;
static sv_state drawn_s;
static struct sv_text drawn_t;

/* ---- drawing ---- */
static void send(void *user, int x, int y, int w, int h, const uint16_t *px)
{
	const struct fb_info *f = fb_info();
	int r;

	(void)user;
	for (r = 0; r < h && y + r < (int)f->height; r++) {
		u8 *d = (u8 *)(f->addr + (u32)(y + r) * f->stride + (u32)x * 2);

		memcpy(d, px + r * w, (u32)w * 2);
		dcache_clean(d, (u32)w * 2);            /* the stock buffer is not cached; another one may be */
	}
	wdog_feed();
}

static void draw(int all)
{
	wdog_feed();
	if (all)
		fn_frame(&ui, sv_screen, &app.s);
	else
		fn_update(&ui, sv_screen, &app.s);
	wdog_feed();
	drawn_s = app.s;
	drawn_t = app.t;
}

static int draw_init(void)
{
	static fn_config g;

	g.w = W; g.h = H; g.cls = FN_CLASS_T; g.theme = FN_DARK;
	g.buf = frame; g.buf_px = W * H;
	g.ops = ops; g.ops_n = OPS;
	g.send = send;
	g.font[0] = &fn_font_text15; g.font[1] = &fn_font_text17; g.font[2] = &fn_font_text20;
	g.font[3] = &fn_font_num37; g.font[4] = &fn_font_num46; g.font[5] = &fn_font_num55;
	return fn_init(&ui, &g);
}

/* ---- USB: the control channel on EP2, as core/usb_link.c but without streams and events ---- */
static struct proto_ctx usb_ctx;
static const u8 *pend_p;
static u32 pend_len, tick_ms;
static int usb_on;
static u8 inbuf[512];

static void link_out(const uint8_t *frame_, uint32_t len)
{
	pend_p = frame_;
	pend_len = len;
	if (usb_ctl_send(pend_p, pend_len))
		pend_p = 0;
}

void proto_out(const uint8_t *frame_, uint32_t len) { link_out(frame_, len); }

static void link_poll(void)
{
	if (!usb_ready())
		return;
	if (pend_p) {
		if (!usb_ctl_send(pend_p, pend_len))
			return;
		pend_p = 0;
	}
	if (usb_ctl_busy())
		return;
	proto_select(&usb_ctx);
	for (int i = 0; i < 4; i++) {                   /* take what came, answer at most one request per round */
		u32 room = proto_room(), n;

		if (room > sizeof inbuf)
			room = sizeof inbuf;
		n = room ? usb_ctl_rx(inbuf, room) : 0;
		if (proto_feed(inbuf, n) || !n)
			break;
	}
	if (time_ms() - tick_ms >= 20) {
		tick_ms = time_ms();
		proto_tick();
	}
	proto_select(0);
}

static void usb_set(int on)
{
	if (on && !usb_on) {
		proto_ctx_init(&usb_ctx, link_out);
		pend_p = 0;
		usb_on = usb_init(USB_INIT_LATE_FADDR) == 0;
	} else if (!on && usb_on) {
		usb_deinit();
		pend_p = 0;
		usb_on = 0;
	}
}

/* ---- the hardware behind sv_env ---- */
static int stock_design(void)
{
	u8 id[FPGA_ID_LEN];

	fpga_bus_gpio();
	return fpga_id_read(id) == FID_STOCK;
}

/* charge flag, every 2 s: 0 no, 1 yes, 2 not known */
static u8 charge_poll(u32 now)
{
	static u32 t;
	static u8 state = 2;
	u8 v;

	if (state != 2 && now - t < 2000u)
		return state;
	t = now;
	state = fpga_r16(CHARGE_REG, &v, 1) ? 2 : (v & 1);
	return state;
}

/* ---- empty battery: rules of c1test ---- */
static int batt_empty(u32 now, u32 t0)
{
	static u32 seq, n, since;

	if (batt_seq() != seq) {
		seq = batt_seq();
		if (batt_mv() && batt_level_guard() == 0) {
			if (!n)
				since = now;
			n++;
		} else {
			n = 0;
		}
	}
	if (n && now - since >= LOW_HOLD_MS && now - t0 >= LOW_GRACE_MS && n >= LOW_MIN_N && sv_app_may_switch_off(&app)) {
		app.s.empty = 1;
		draw(0);
		sv_app_stop(&app);
		usb_set(0);
		delay_us(3000000);
		wdog_feed();
		power_off();
	}
	return n != 0;
}

#if SV_LEVEL >= 4
/* ---- recovery mode: only from SV_ACT_RECOVERY, the held button ---- */
static int link_busy(void) { return app.job != 0; }             /* the Wi-Fi check is a job of sv_app.c */
static int disk_busy(void) { return bk_busy() || cr_busy(); }

static void recovery(void)
{
	static const struct rec_env e = { stock_design, link_busy, disk_busy, sys_reset };
	u32 t;
	int r;

	draw(0);
	usb_set(0);
	for (t = 0; t < READ_MS; t += 100) {
		delay_us(100000);
		wdog_feed();
	}
	r = rec_enter(&e);                              /* returns only if it failed */
	sv_app_recovery_failed(&app, rec_text(r), rec_must_switch_off(r));
}
#endif

void app_main(void)
{
	static u32 sid[4];
	const struct bootinfo *bi = bootinfo();
	struct sv_env env = { stock_design, bi ? bi->launcher : 0, sid, (u8 *)IMAGE_ADDR, NOR_MAX_BYTES, chunk };
	struct touch_pt t = { 0, 0, 0, 0 };
	u32 t0 = time_ms(), t_draw = 0, t_alive = 0, touch_err = touch_errors();
	u8 touch_bad = 0;

	for (int i = 0; i < 4; i++)
		sid[i] = REG32(SID_BASE + 4 * i);
	nor_bus_hold(NOR_WINDOW_MS);                    /* the loader talked to the Wi-Fi module just before */
	sv_app_init(&app, &env, t0);
	sv_cmd_init(&app);
	if (draw_init()) {
		con_printf(0, "Screen start failed. Switch the device off.");
		for (;;)
			wdog_feed();
	}
	draw(1);
	bc(0x200);
	for (;;) {
		struct sv_in in;
		u32 now;
		int act, changed;

		wdog_feed();
		batt_poll();
		if (usb_on) {
			usb_poll();
			link_poll();
		}
		if (touch_poll(&t)) {
			touch_bad = touch_errors() != touch_err;
			touch_err = touch_errors();
		}
		now = time_ms();
		in.now_ms = now;
		in.down = t.down;
		in.x = t.x;
		in.y = t.y;
		in.touch_bad = touch_bad;
		in.batt_mv = batt_mv();
		in.batt_pct = (u8)batt_pct();
		in.charging = charge_poll(now);
		in.batt_empty = (u8)batt_empty(now, t0);
		in.usb_ready = usb_on && usb_ready();
		batt_set_flags((in.charging == 1 ? BE_F_CHARGING : 0) | (in.usb_ready ? BE_F_PC : 0));
		act = sv_app_step(&app, &in);
		changed = memcmp(&drawn_s, &app.s, sizeof drawn_s) || memcmp(&drawn_t, &app.t, sizeof drawn_t);
		/* a new screen or a lit button at once, moving progress at most every DRAW_GAP_MS */
		if (changed && (drawn_s.page != app.s.page || drawn_s.step != app.s.step || drawn_s.press != app.s.press ||
				drawn_s.colour != app.s.colour || now - t_draw >= DRAW_GAP_MS)) {
			t_draw = now;
			draw(0);
		}
		if (act == SV_ACT_RESTART) {
			draw(0);
			usb_set(0);
			delay_us(500000);
			sys_reset();
		}
#if SV_LEVEL >= 4
		if (act == SV_ACT_RECOVERY)
			recovery();
#endif
		usb_set(sv_app_usb_wanted(&app));
		if (now - t_alive >= 1000) {
			t_alive = now;
			bc(0x10000u | ((now / 1000) & 0xffffu));
		}
		if (!usb_on && app.job == 0)
			core_idle();
	}
}
