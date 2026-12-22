/* Fast capture (D4): captures one after another with the firmware's own functions, without its
 * processing and drawing; the raw lanes stay in memory and the PC reads them with MEM_READ and converts them (host/dposlib/lanes.py).
 * Blocks the main loop for the whole series, so USB and the Wi-Fi channel wait. */
#define C_BURST 0x0F23                  /* u32 shots, arm_after, gap_us, store_every → 11 u32, see burst_cmd */

/* D4: captures one after another, without the firmware's processing and drawing; the raw lanes go to the PC. */
#define FW_FPGA_ARM        0x4003fa10u
#define FW_READ_DONE       0x4003f9d0u  /* FPGA 0x0A bit 0 → FW_ACQ_DONE */
#define FW_READ_TRIG_POS   0x40063798u
#define FW_READ_START_CALC 0x4003fb90u
#define FW_SET_FRAME_LEN   0x400405e0u
#define FW_READ_LANE_BUF   0x400406c8u  /* lane n → FW_LANE0 + n * BURST_LANE */
#define FW_ACQ_DONE        0x40544ea0u
#define FW_TRIGGERED       0x405450e1u
#define FW_TRIG_POS        0x405450f8u
#define FW_READ_ADDR       0x405454a4u
#define FW_LANE0           0x42df76d4u
#define BURST_LANE         8500u
#define BURST_LANES        8u
#define BURST_SHOT         (BURST_LANE * BURST_LANES)
#define BURST_MAX    64u
#define BURST_BYTES  (BURST_MAX * BURST_SHOT)
#define BURST_DONE_MS      2000u          /* no "done" for so long: stop the burst */

struct burst_stamp { u32 t_arm, t_done, t_read, t_copied, flags, trig_pos, read_addr, polls; };   /* flags: bit 0 triggered, bit 1 no "done" */
static struct burst_stamp burst_stamps[BURST_MAX];
extern u8 __heap_end[];

/* u32 shots, u32 arm_after, u32 gap_us, u32 store_every: every store_every-th capture is kept (at most BURST_MAX),
 * the others only count, so a series can be far longer than the memory holds. Blocks the main loop for the whole series. */
static int burst_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u32 shots, arm_after, gap_us, every, per_ms, s, l, i, stored = 0, armed = 0, done = 0, timeouts = 0, trig = 0;
	u32 cyc_min = 0xffffffffu, cyc_max = 0, t_first = 0, t_prev = 0, t_next_arm = 0, v[11];
	u32 *dst = (u32 *)((u32)__heap_end - BURST_BYTES);

	if (n < 16) {
		r->detail = 16;
		return E_BAD_LEN;
	}
	shots = get32(p);
	arm_after = get32(p + 4);
	gap_us = get32(p + 8);
	every = get32(p + 12);
	if (!shots || !every || (shots - 1) / every >= BURST_MAX || arm_after > BURST_LANES)
		return E_BAD_ARG;
	per_ms = EL_TICKS_US * 1000;
	for (i = 0; i < BURST_MAX * sizeof(burst_stamps[0]) / 4; i++)
		((u32 *)burst_stamps)[i] = 0;
	for (s = 0; s < shots; s++) {
		struct burst_stamp b;
		u32 t, keep = s % every == 0;

		b.polls = 0;
		if (armed) {
			b.t_arm = t_next_arm;
		} else {
			b.t_arm = el_cnt();
			((void (*)(void))FW_FPGA_ARM)();
		}
		armed = 0;
		if (s) {
			t = b.t_arm - t_prev;
			if (t < cyc_min)
				cyc_min = t;
			if (t > cyc_max)
				cyc_max = t;
		} else {
			t_first = b.t_arm;
		}
		t_prev = b.t_arm;
		t = el_cnt();
		REG8(FW_ACQ_DONE) = 0;
		do {
			((void (*)(void))FW_READ_DONE)();
			b.polls++;
		} while (!REG8(FW_ACQ_DONE) && el_cnt() - t < BURST_DONE_MS * per_ms);
		b.t_done = el_cnt();
		if (!REG8(FW_ACQ_DONE)) {
			timeouts++;
			break;
		}
		((void (*)(void))FW_READ_TRIG_POS)();
		((void (*)(void))FW_READ_START_CALC)();
		((void (*)(void))FW_SET_FRAME_LEN)();
		b.flags = REG8(FW_TRIGGERED) & 1;
		trig += b.flags;
		b.trig_pos = REG32(FW_TRIG_POS);
		b.read_addr = REG32(FW_READ_ADDR);
		for (l = 0; l < BURST_LANES; l++) {
			if (l == arm_after && s + 1 < shots) {   /* the next capture starts while this one is still being read */
				t_next_arm = el_cnt();
				((void (*)(void))FW_FPGA_ARM)();
				armed = 1;
			}
			((void (*)(u32))FW_READ_LANE_BUF)(l);
		}
		b.t_read = el_cnt();
		b.t_copied = b.t_read;
		if (keep) {
			for (i = 0; i < BURST_SHOT / 4; i++)
				dst[stored * (BURST_SHOT / 4) + i] = ((const u32 *)FW_LANE0)[i];
			b.t_copied = el_cnt();
			burst_stamps[stored++] = b;
		}
		done = s + 1;
		for (t = el_cnt(); el_cnt() - t < gap_us * (per_ms / 1000); )
			;
	}
	v[0] = (u32)dst; v[1] = (u32)burst_stamps; v[2] = BURST_LANE; v[3] = stored; v[4] = per_ms;
	v[5] = done; v[6] = timeouts; v[7] = trig; v[8] = cyc_min; v[9] = cyc_max; v[10] = t_prev - t_first;
	for (i = 0; i < 44; i++)
		r->out[i] = (u8)(v[i / 4] >> (i % 4 * 8));
	r->out_len = 44;
	return OK;
}

