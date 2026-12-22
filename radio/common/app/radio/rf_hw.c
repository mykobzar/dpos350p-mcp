/* RADIO, R4: RADIO design registers through the core bus (core/fpga_bus.c — the only one that writes port E).
 * Registers and the stream share lines: any register access while the stream runs is a pause
 * PE1 = 0 (fpga_bus.c from_csi, P-E3); the end of a series — rf_bus_resume() returns the bus to CSI and PE1 = 1.
 * Obligation of R1: a PE1 = 0 pause in FM no longer than 3 ms — rf_pause_max_us() measures each one (MEAS page, PC test).
 * Short strobes (fpga_w16_fast: ≥ 40 ns) — only with the ADC clock started: 0x0040 bits 0 and 1 (not older than 100 ms). */
#include "radio.h"
#include "fpga_bus.h"

static int want;                         /* the stream is needed (CSI ring started, streaming enabled) */
static u32 t_p0, in_pause, pause_max;
static u32 t_clk, clk_ok_c;

static void pause_begin(void)
{
	if (want && !in_pause && fpga_bus_is_csi()) {
		in_pause = 1;
		t_p0 = time_us();
	}
}

int rf_r(u16 a, u8 *d, u32 n)
{
	pause_begin();
	return fpga_r16(a, d, n);
}

int rf_r8(u16 a)
{
	u8 v;
	return rf_r(a, &v, 1) ? -1 : v;
}

int rf_r16(u16 a)                        /* pair: reading the low byte latches the high one (rad_audio pr_r) — in one exchange */
{
	u8 v[2];
	return rf_r(a, v, 2) ? -1 : (int)(v[0] | v[1] << 8);
}

int rf_w(u16 a, const u8 *d, u32 n)
{
	pause_begin();
	return fpga_w16(a, d, n);
}

int rf_w8(u16 a, u8 v) { return rf_w(a, &v, 1); }

int rf_clk_ok(void)
{
	u32 now = time_ms();
	if (!t_clk || now - t_clk >= 100) {
		u8 st[2];
		clk_ok_c = !rf_r(R_CLKST, st, 2) && (st[0] & 3) == 3;
		t_clk = now | 1;
	}
	return (int)clk_ok_c;
}

int rf_wfast(u16 a, const u8 *d, u32 n)
{
	if (!rf_clk_ok())
		return -1;                       /* without the ADC clock — only slow strobes; the caller does not write at all */
	pause_begin();
	return fpga_w16_fast(a, d, n);
}

void rf_stream_want(int on)
{
	want = on != 0;
	if (!want)
		in_pause = 0;
}

void rf_bus_resume(void)
{
	if (!want)
		return;
	if (!fpga_bus_is_csi()) {
		fpga_bus_csi();
		fpga_stream(1);
	}
	if (in_pause) {
		u32 d = time_us() - t_p0;
		if (d > pause_max)
			pause_max = d;
		in_pause = 0;
	}
}

u32 rf_pause_max_us(void) { return pause_max; }
void rf_pause_reset(void) { pause_max = 0; }
