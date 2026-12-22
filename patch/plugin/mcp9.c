/* mcp7: + GET/SET_GEN (signal generator). mcp6: faster responses — up to 2 MiB per response, sent for up to ~30 ms per frame, next request in the same frame.
 * mcp9: USB strings — manufacturer "FNIRSI", product "DPOS350P MCP", serial = the SPI NOR's factory unique ID (base32);
 * TX_DPB: EP1 TX double buffer; send budget 100 ms per frame.
 * mcp8: + SNAPSHOT 2 (full state as the firmware's .wav, via wav_pack); settings_seq / capture_seq fresh in every status (also the one answering SET_ACQ autoset); GET_INFO reports where the
 * plugin really is (0x43100000 standalone, 0x43800000 as a launcher app) and a snapshot area that ends below the app region.
 * mcp7: + generator, autoset. mcp5: + NOR_READ (read-only backup of the 2 MB SPI flash). mcp4: + settings_seq / capture_seq in GET_STATUS, TOUCH. mcp3: + GET/SET_TIMEBASE, GET/SET_TRIGGER, SET_ACQ (run/stop/single). mcp2: + GET_CHANNEL / SET_CHANNEL. mcp1: + SNAPSHOT (screen, trace) and READ_SNAPSHOT. Based on mcp0: protocol phase 0 on the instrument (tasks E–F of dpos350p/docs/24_dev_plan.md): PC requests from the
 * receive ring go to proto.c, responses are sent from the main loop; commands PING, GET_INFO, GET_STATUS,
 * GET_LINK_STATS, MEM_READ. Built on rxring.c — tasks D1–D2 of dpos350p/docs/24_dev_plan.md: fifofix.c + receive ring (ring.h) and the new receive function usb_rx()
 * (not connected yet — task D3). Based on fifofix.c, tasks B2–B3 (step 6a.5): fifodiag.c + setting the new endpoint 1 FIFO layout
 * (layout A from fw2.h) whenever the old firmware has just configured the old one. Based on fifodiag.c (A2–A4):
 * For now identical in behaviour to usbcdc.c: init() checks the firmware signatures (sigs.h), poll() enables the
 * USB channel with usb_init(2) when usb_type == 0 and draws the status strip. Next tasks (A3, A4) add showing
 * the endpoint 1 FIFO values. A3 (done): read_ep1_fifo() reads them. A4 (done, instead of squares): once a second
 * a text line with the values goes to the PC over USB (send_fifo_report, read with tools/fifo_read.py).
 * Status strip (back buffer, y=45..47, same place as the dummy): square 0 white, squares 1..16 frame counter bits,
 * 17 = usb_type (grey 0, blue 2 CDC, yellow 4 MSC, magenta other), 18 = link (green connected / red not),
 * 19 = last usb_init() result (grey never called, green 0, red error). */
#include "fw2.h"
#include "sigs.h"
#include "ring.h"
#define MAX_RESP (2u << 20)             /* 2 MiB: a whole screenshot in one response */
#define PROTO_TX_ADDR 0x43400000u       /* free DRAM above the snapshot area (0x43200000..+1.2 MB) */
#ifdef TX_DPB                           /* 24 LATER item 5: EP1 TX double-buffered — the next packet is loaded while one is sent */
#undef EP1_NEW_TX_FIFOSZ
#undef EP1_NEW_RX_FIFOADD
#define EP1_NEW_TX_FIFOSZ  0x16        /* 512 x 2 (bit 4 = DPB) at 64..1087 */
#define EP1_NEW_RX_FIFOADD (1088 >> 3)  /* RX 512 x 1 after it */
#endif
#ifdef TX_DPB
#define PLUGIN_BUILD "mcp9-dpb"
#else
#define PLUGIN_BUILD "mcp9"
#endif
#include "proto.c"                     /* protocol core, same translation unit (single-file plugin build) */

typedef void (*poll_fn)(void);

#define usb_init ((int (*)(u32))FW_USB_INIT)
#define usb_write ((int (*)(u32, const void *, int))FW_USB_WRITE)

#define STRIP_Y   45
#define STRIP_H   3
#define SQ_W      8
#define SQ_STEP   12
#define STRIP_X   8
#define C_WHITE   0xffff
#define C_ONE     0x07e0
#define C_ZERO    0x7800
#define C_GREY    0x8410
#define C_BLUE    0x001f
#define C_YELLOW  0xffe0
#define C_MAGENTA 0xf81f
#define C_RED     0xf800

#define USB_CDC   2

extern u32 __bss_start[], __bss_end[], __load_start[];

static u32 frames;
static u32 usb_reinit;          /* number of usb_init(2) calls */
static int usb_last = 1;        /* 1 = never called (in .data: survives the BSS clear) */

u32 fw_check;                   /* bit i = fw_sigs[i] matched (also read later by GET_INFO) */


/* The only mark on the screen: a small blue bar under the battery icon (window 4: x 938..951, y 565..591, docs 11 §3)
 * says "the plugin is running". Drawn into the back buffer every frame, like the old status strip. */
#define MARK_X 939
#define MARK_W 12
#define MARK_Y 594
#define MARK_H 3
#define C_MARK 0x041f                   /* light blue */

static void draw_status(void)
{
	u32 y, x;

	for (y = MARK_Y; y < MARK_Y + MARK_H; y++) {
		volatile u16 *row = (volatile u16 *)(FW_FB_BACK + y * FB_STRIDE);
		for (x = MARK_X; x < MARK_X + MARK_W; x++)
			row[x] = C_MARK;
	}
}

/* Task A3: endpoint 1 FIFO size/address values as set up by the firmware (read only, shown by task A4). */
u8 ep1_rx_fifosz, ep1_tx_fifosz;
u16 ep1_rx_fifoadd, ep1_tx_fifoadd;
u16 ep1_tx_csr;
u32 ep1_reads;
u32 ep1_fixes;                          /* task B3: how many times the new FIFO layout was set */

/* Select endpoint 1, read its four FIFO registers, select the previous endpoint again.
 * IRQs are masked meanwhile, so the USB interrupt handler never sees endpoint 1 selected by us. */
static void read_ep1_fifo(void)
{
	u32 cpsr;
	u8 index;

	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	index = REG8(USBC_INDEX);
	REG8(USBC_INDEX) = 1;
	ep1_rx_fifosz = REG8(USBC_RXFIFOSZ);
	ep1_rx_fifoadd = REG16(USBC_RXFIFOADD);
	ep1_tx_fifosz = REG8(USBC_TXFIFOSZ);
	ep1_tx_fifoadd = REG16(USBC_TXFIFOADD);
	ep1_tx_csr = REG16(USBC_TXCSR);
	/* Task B3: the old firmware has just configured endpoint 1 (after SET_CONFIGURATION) → set the new layout.
	 * Any other combination (already new, or unknown) is left alone. */
	if (ep1_rx_fifosz == EP1_OLD_RX_FIFOSZ && ep1_rx_fifoadd == EP1_OLD_RX_FIFOADD &&
	    ep1_tx_fifosz == EP1_OLD_TX_FIFOSZ && ep1_tx_fifoadd == EP1_OLD_TX_FIFOADD) {
		REG8(USBC_TXFIFOSZ) = EP1_NEW_TX_FIFOSZ;
		REG16(USBC_TXFIFOADD) = EP1_NEW_TX_FIFOADD;
		REG8(USBC_RXFIFOSZ) = EP1_NEW_RX_FIFOSZ;
		REG16(USBC_RXFIFOADD) = EP1_NEW_RX_FIFOADD;
		ep1_fixes++;
	}
	REG8(USBC_INDEX) = index;
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
	ep1_reads++;
}

/* Task A4: report the values to the PC as one text line over USB (read with tools/fifo_read.py):
 *   "FIFO rx=06/0048 tx=06/0008 csr=2000 n=00000123 fix=0001\r\n"   (hex; n = register reads, fix = layout changes)
 * Sent only when the endpoint 1 send queue is empty (TXCSR bits 0..1 == 0), so usb_write never waits. */
#define MSG_EVERY 50                    /* frames, ~1 s */
static char msg[] = "FIFO rx=../.... tx=../.... csr=.... n=........ fix=....\r\n";
u32 msg_sent, msg_skipped;

static void put_hex(char *p, u32 v, int digits)
{
	while (digits--) {
		p[digits] = "0123456789abcdef"[v & 15];
		v >>= 4;
	}
}

static void send_fifo_report(void)
{
	if (ep1_tx_csr & 3) {               /* previous packet not taken by the PC yet */
		msg_skipped++;
		return;
	}
	put_hex(msg + 8, ep1_rx_fifosz, 2);
	put_hex(msg + 11, ep1_rx_fifoadd, 4);
	put_hex(msg + 19, ep1_tx_fifosz, 2);
	put_hex(msg + 22, ep1_tx_fifoadd, 4);
	put_hex(msg + 31, ep1_tx_csr, 4);
	put_hex(msg + 38, ep1_reads, 8);
	put_hex(msg + 51, ep1_fixes, 4);
	usb_write(1, msg, sizeof msg - 1);
	msg_sent++;
}

/* Task D2: the new receive function. It takes the same arguments as the old echo function Cdc_OnOut_Echo
 * (0x4006d830: buffer with the packet just read from the USB FIFO, its length) and is meant to be called from the
 * USB interrupt in its place (task D3). It only copies the bytes into the ring — no firmware calls, no USB access,
 * nothing that can wait. The main loop takes the bytes out (task D4). */
struct ring rx;                         /* zeroed by init() together with the rest of BSS */
u32 rx_packets;

void usb_rx(const u8 *buf, u32 len)
{
	ring_put(&rx, buf, len);
	rx_packets++;
}

void (*volatile rx_handler)(const u8 *, u32);   /* set by init(); task D3 connects it in place of the old echo */

/* Task D3: make the USB interrupt call usb_rx() instead of the old echo function. The first two words of the old
 * function (checked by the signature table) become "ldr pc, [pc, #-4]" + the address of usb_rx, i.e. a jump with the
 * same arguments. Done with IRQs masked so the interrupt never runs a half-written jump, then the caches are made
 * consistent the same way stage 0 does after loading the plugin. */
#define dcache_clean_all ((void (*)(void))FW_DCACHE_CLEAN)

static void connect_usb_rx(void)
{
	volatile u32 *f = (volatile u32 *)FW_CDC_ECHO;
	u32 cpsr;

	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	f[0] = 0xe51ff004u;                 /* ldr pc, [pc, #-4] */
	f[1] = (u32)usb_rx;
	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t" /* invalidate instruction cache */
		"mcr p15, 0, r0, c7, c5, 6\n\t" /* invalidate branch predictor */
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
}

/* Task D4: temporary echo from the main loop, following the sending rules (docs 20 §4.4): only from here, only when
 * the endpoint 1 send queue is empty, one packet per check — so usb_write never has to wait. */
static int __attribute__((unused)) tx_queue_empty(void)
{
	u32 cpsr;
	u8 index;
	u16 csr;

	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	index = REG8(USBC_INDEX);
	REG8(USBC_INDEX) = 1;
	csr = REG16(USBC_TXCSR);
	REG8(USBC_INDEX) = index;
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
	return (csr & 3) == 0;
}

/* A packet can be loaded: single buffer — the FIFO is empty; double buffer — TxPktRdy is clear (a buffer is free). */
static int tx_slot_free(void)
{
#ifdef TX_DPB
	u32 cpsr;
	u8 index;
	u16 csr;

	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) : : "memory");
	index = REG8(USBC_INDEX);
	REG8(USBC_INDEX) = 1;
	csr = REG16(USBC_TXCSR);
	REG8(USBC_INDEX) = index;
	__asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
	return (csr & 1) == 0;
#else
	return tx_queue_empty();
#endif
}

#define SEND_BUDGET_MS 100              /* send for up to 100 ms per frame (1 ms tick ✅); mcp8 had 30 ms: 2 MiB took 6 frames (24 SPEED) */
#define FW_TICK_MS 0x42e68cd8u          /* u32, +1 per timer interrupt (FUN_40042c64), used by the touch poll as ms */
#define TX_WAIT_SPINS 4000              /* ~1–2 ms of register polls per packet at most */

/* The response being sent: a frame built by proto.c (or a text line), sent packet by packet from the main loop. */
static const uint8_t *out_frame;
static uint32_t out_len, out_off;
static int out_zlp;
u32 out_frames, out_waits, out_busy_drops;

void proto_out(const uint8_t *frame, uint32_t len)
{
	if (out_frame) {                    /* cannot happen: requests are taken only when nothing is being sent */
		out_busy_drops++;
		return;
	}
	out_frame = frame;
	out_len = len;
	out_off = 0;
	out_zlp = len % 512 == 0;           /* a frame of whole packets ends with a zero-length packet */
}

/* Send packets of the current response until it is done or the frame budget is used. Returns 1 if the response is done. */
static int send_response(u32 t0)
{
	u32 n;

	while (out_frame && REG32(FW_TICK_MS) - t0 < SEND_BUDGET_MS) {
		u32 spin = TX_WAIT_SPINS;       /* a reading PC takes a packet in microseconds: wait a little, never long */

		while (!tx_slot_free() && --spin)
			;
		if (!spin) {
			out_waits++;                /* PC is not reading right now: continue next frame */
			return 0;
		}
		if (out_off == out_len) {       /* only the zero-length packet is left */
			usb_write(1, out_frame, 0);
			out_zlp = 0;
		} else {
			n = out_len - out_off < 512 ? out_len - out_off : 512;
			usb_write(1, out_frame + out_off, (int)n);
			out_off += n;
		}
		if (out_off == out_len && !out_zlp) {
			out_frame = 0;
			out_frames++;
		}
	}
	return out_frame == 0;
}

/* settings_seq / capture_seq (21_protocol.md §5.6): once a frame, a CRC over the user settings and over the first samples;
 * a change counts +1. capture_seq is a heuristic (🟡): new data → different samples (ADC noise makes repeats unlikely). */
static uint32_t settings_seq = 1, capture_seq = 1, settings_crc, capture_crc;

static const uint32_t settings_list[][2] = {      /* address, bytes */
	{ FW_CH1_BASE, 9 }, { FW_CH1_POS, 4 }, { FW_CH2_BASE, 9 }, { FW_CH2_POS, 4 },
	{ FW_TRIG_MODE, 3 }, { FW_TRIG_LEVEL, 2 }, { FW_TRIG_HF, 1 }, { FW_TIMEBASE_IDX, 1 },
	{ FW_HIRES, 1 }, { FW_XY, 1 },
};

static void update_seqs(void)
{
	uint32_t i, c = 0xffffffffu, a, k, src;

	for (i = 0; i < sizeof settings_list / sizeof settings_list[0]; i++)
		for (a = settings_list[i][0], k = 0; k < settings_list[i][1]; k++)
			c = crc32_table[(c ^ REG8(a + k)) & 0xff] ^ (c >> 8);
	if (c != settings_crc) {
		settings_crc = c;
		settings_seq++;
	}
	src = REG8(FW_CH1_BASE) ? FW_CH1_SAMPLES : FW_CH2_SAMPLES;
	c = proto_crc32((const uint8_t *)src, 512);
	if (c != capture_crc) {
		capture_crc = c;
		capture_seq++;
	}
}

/* Touch (21_protocol.md §5.2): a queue of steps fed between touch_poll and ui_dispatch, through the same variables the
 * touch driver fills (docs 11 §1.1, 20 §4.4): current/press/release coordinates, finger flag, event 1 press / 2 release,
 * and "event pending" 0x42e68bc4 = 1 as touch_poll sets it. A step waits while there is a real touch in this frame. */
#define C_TOUCH 0x0410
#define TQ 16
static struct { uint8_t ev; uint16_t x, y, frames; } tq[TQ];
static uint32_t tq_head, tq_tail, tq_wait;

static uint32_t touch_queue_len(void) { return tq_head - tq_tail; }

static int touch_push(uint8_t ev, uint16_t x, uint16_t y, uint16_t frames)
{
	if (touch_queue_len() >= TQ)
		return 0;
	tq[tq_head % TQ].ev = ev; tq[tq_head % TQ].x = x; tq[tq_head % TQ].y = y; tq[tq_head % TQ].frames = frames;
	tq_head++;
	return 1;
}

static void touch_step(void)
{
	uint32_t i;

	if (tq_wait) {
		tq_wait--;
		return;
	}
	if (!touch_queue_len() || REG8(FW_TOUCH_EVENT))
		return;
	i = tq_tail % TQ;
	REG16(FW_TOUCH_CUR_X) = tq[i].x; REG16(FW_TOUCH_CUR_X + 2) = tq[i].y;
	if (tq[i].ev == 1) {
		REG16(FW_TOUCH_PRESS_X) = tq[i].x; REG16(FW_TOUCH_PRESS_X + 2) = tq[i].y;
		REG8(FW_TOUCH_DOWN) = 1;
	} else {
		REG16(FW_TOUCH_REL_X) = tq[i].x; REG16(FW_TOUCH_REL_X + 2) = tq[i].y;
		REG8(FW_TOUCH_DOWN) = 0;
	}
	REG8(FW_TOUCH_EVENT) = tq[i].ev;
	REG8(FW_TOUCH_PENDING) = 1;
	tq_wait = tq[i].frames;
	tq_tail++;
}

static int touch_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t x, y, hold;

	if (n < 8)
		return E_BAD_LEN;
	x = get16(p + 2); y = get16(p + 4); hold = get16(p + 6);
	if (x >= FB_W || y >= FB_H) {
		r->detail = 2;
		r->text = "outside 1022x600";
		return E_BAD_ARG;
	}
	if (p[0] < 1 || p[0] > 3) {
		r->text = "action 1 tap, 2 press, 3 release";
		return E_BAD_ARG;
	}
	if (TQ - touch_queue_len() < (p[0] == 1 ? 2u : 1u)) {
		r->detail = 4;
		r->text = "touch queue full";
		return E_BUSY;
	}
	if (p[0] != 3)
		touch_push(1, (uint16_t)x, (uint16_t)y, (uint16_t)(p[0] == 1 ? (hold ? hold : 2) : 0));
	if (p[0] != 2)
		touch_push(2, (uint16_t)x, (uint16_t)y, 0);
	r->out_len = 0;
	return OK;
}

/* Signal generator (docs 13 §1; layout = Gen in host/dposlib/proto.py, 20 bytes). The generator output is always on — the
 * instrument has no output switch (manual: frequency, amplitude, offset, duty, waveform only); "off" = amplitude 0, offset 0.
 * SET writes the parameters like the GEN menu and calls gen_apply() (0x4004d18c), which clamps them (gen_clamp), builds the
 * waveform and loads it into the FPGA; the answer is the values read back after that. */
#define C_GET_GEN 0x0300
#define C_SET_GEN 0x0301
#define gen_apply ((void (*)(void))FW_GEN_APPLY)
#define GEN_WAVE   FW_GEN_WAVE           /* u8 0..14 */
#define GEN_FREQ   (FW_GEN_WAVE + 2)     /* s32 Hz */
#define GEN_AMPL   (FW_GEN_WAVE + 6)     /* s32 mV peak-to-peak */
#define GEN_OFFSET (FW_GEN_WAVE + 0xa)   /* s32 mV */
#define GEN_DUTY   (FW_GEN_WAVE + 0xe)   /* s32 0.1 % */

static void get_gen(uint8_t *o)
{
	int32_t ampl = (int32_t)REG32(GEN_AMPL), offset = (int32_t)REG32(GEN_OFFSET);

	o[0] = REG8(GEN_WAVE); o[1] = ampl != 0 || offset != 0; o[2] = o[3] = 0;
	put32(o + 4, REG32(GEN_FREQ)); put32(o + 8, (uint32_t)ampl); put32(o + 12, (uint32_t)offset); put32(o + 16, REG32(GEN_DUTY));
}

static int set_gen(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t mask;
	int32_t freq, ampl, offset, duty;

	if (n < 2 + 20)
		return E_BAD_LEN;
	mask = get16(p);
	freq = (int32_t)get32(p + 2 + 4); ampl = (int32_t)get32(p + 2 + 8);
	offset = (int32_t)get32(p + 2 + 12); duty = (int32_t)get32(p + 2 + 16);
	if ((mask & 1 && p[2] > 14) || (mask >> 2 & 1 && (freq < 0 || freq > 50000000)) ||
	    (mask >> 3 & 1 && (ampl < 0 || ampl > 5000)) || (mask >> 4 & 1 && (offset < -2500 || offset > 2500)) ||
	    (mask >> 5 & 1 && (duty < 1 || duty > 999))) {
		r->text = "wave 0..14, freq 0..50 MHz, ampl 0..5000 mV, offset -2500..2500 mV, duty 1..999";
		return E_BAD_ARG;
	}
	if (mask & 1) REG8(GEN_WAVE) = p[2];
	if (mask >> 2 & 1) REG32(GEN_FREQ) = (uint32_t)freq;
	if (mask >> 3 & 1) REG32(GEN_AMPL) = (uint32_t)ampl;
	if (mask >> 4 & 1) REG32(GEN_OFFSET) = (uint32_t)offset;
	if (mask >> 5 & 1) REG32(GEN_DUTY) = (uint32_t)duty;
	if (mask & 0x3d) {                  /* bit 1 (enabled) is not a device setting: the PC sends amplitude/offset 0 */
		gen_apply();
		((void (*)(u32, u32))FW_WIN_INVALIDATE)(WIN_BOTTOM_PANEL, 0x14);   /* redraw the GEN label */
	}
	get_gen(r->out);
	r->out_len = 20;
	return OK;
}

/* NOR_READ: copy of the SPI flash for a backup on the PC (CLAUDE.md: the plugin makes the NOR backup). Read only —
 * the firmware's own read function, the same one it uses for calibration and presets; nothing is ever written. */
#define C_NOR_READ 0x0F12
#define spi_flash_read ((int (*)(u32, u32, void *, u32))FW_SPI_FLASH_READ)

static int nor_read(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t addr, len;

	if (n < 8)
		return E_BAD_LEN;
	addr = get32(p);
	len = get32(p + 4);
	if (len > MAX_RESP) {
		r->detail = 4;
		r->text = "len > 65536";
		return E_BAD_ARG;
	}
	if (addr >= NOR_SIZE || len > NOR_SIZE - addr) {
		r->text = "SPI NOR 0..0x200000";
		return E_RANGE;
	}
	if (spi_flash_read(0, addr, r->out, len) != 0) {
		r->text = "spi_flash_read failed";
		return E_INTERNAL;
	}
	r->out_len = len;
	return OK;
}

/* Commands that read the instrument (21_protocol.md §5.1). Layouts = Info / Status in host/dposlib/proto.py. */
#define PLUGIN_VERSION 0x01000000u      /* 1.0.0 */
#define CAPS_MEM_READ  1u
#define CAPS_SNAP_SCREEN 4u
#define CAPS_SNAP_TRACE  16u
#define CAPS_CHANNEL     256u
#define CAPS_ACQ         128u
#define CAPS_TIMEBASE    512u
#define CAPS_TRIGGER     1024u
#define CAPS_TOUCH       64u
#define CAPS_NOR_READ    (1u << 15)
#define CAPS_GEN         (1u << 11)
#define CAPS_SNAP_WAVE   8u
#define DRAM_LO 0x40000000u
#define DRAM_HI 0x44000000u

static void put_bytes(uint8_t *p, const char *s, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n; i++)
		p[i] = *s ? (uint8_t)*s++ : 0;
}

static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

/* Snapshots (21_protocol.md §5.2): a copy made in one go between frames, so it is consistent, then read in pieces. */
#define C_SNAPSHOT      0x0400
#define C_READ_SNAPSHOT 0x0401
#define SNAP_SCREEN 1
#define SNAP_WAVE   2
#define SNAP_TRACE  3
#define WAV_MAX     0x00200000u          /* snapshot area up to PROTO_TX_ADDR */
#define wav_pack    ((void (*)(void))FW_WAV_PACK)   /* the firmware's "Save wave" serializer, without the file */
#define SNAP_BASE   0x43200000u
#define MAX_POINTS  47504u

static uint32_t snap_id, snap_len;

static void copy_bytes(uint8_t *dst, const volatile uint8_t *src, uint32_t n)
{
	uint32_t i;

	if (!(((uint32_t)dst | (uint32_t)src | n) & 3)) {
		for (i = 0; i < n / 4; i++)
			((uint32_t *)dst)[i] = ((const volatile uint32_t *)src)[i];
		return;
	}
	for (i = 0; i < n; i++)
		dst[i] = src[i];
}

/* TRACE: 48-byte header (TraceHeader + 2 × TraceChannel in host/dposlib/proto.py), then u16 samples of enabled channels. */
static uint32_t make_trace(uint8_t *s)
{
	static const uint32_t base[2] = { FW_CH1_BASE, FW_CH2_BASE }, pos[2] = { FW_CH1_POS, FW_CH2_POS },
			      samples[2] = { FW_CH1_SAMPLES, FW_CH2_SAMPLES };
	uint32_t n = REG32(FW_POINTS), mask = 0, off = 48, c;

	if (n > MAX_POINTS)
		return 0;
	for (c = 0; c < 2; c++)
		mask |= REG8(base[c]) ? 1u << c : 0;
	put32(s + 0, n); put32(s + 4, mask);
	put32(s + 8, REG32(FW_SRATE_MSA)); put32(s + 12, REG32(FW_SRATE_MSA + 4));
	s[16] = REG8(FW_TIMEBASE_IDX); s[17] = REG8(FW_TRIG_MODE); s[18] = REG8(FW_TRIG_EDGE); s[19] = REG8(FW_TRIG_SOURCE);
	put16(s + 20, REG16(FW_TRIG_LEVEL)); s[22] = REG8(FW_RUN_STATE); s[23] = (uint8_t)REG16(FW_SEGMENTS);
	put32(s + 24, REG32(FW_FRAME_COUNTER));
	for (c = 0; c < 2; c++) {
		uint8_t *t = s + 28 + 10 * c;
		t[0] = REG8(base[c] + CH_OFF_VDIV); t[1] = REG8(base[c] + CH_OFF_PROBE); t[2] = REG8(base[c] + CH_OFF_COUPLING);
		t[3] = REG8(base[c] + CH_OFF_BW); put32(t + 4, REG32(pos[c])); t[8] = REG8(base[c] + CH_OFF_FFT); t[9] = 0;
	}
	for (c = 0; c < 2; c++)
		if (mask >> c & 1) {
			copy_bytes(s + off, (const volatile uint8_t *)samples[c], 2 * n);
			off += 2 * n;
		}
	return off;
}

static int snapshot(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *s = (uint8_t *)SNAP_BASE, *o = r->out;
	uint32_t len;

	if (n < 1)
		return E_BAD_LEN;
	if (p[0] == SNAP_SCREEN) {
		len = FB_H * FB_STRIDE;
		copy_bytes(s, (const volatile uint8_t *)FW_FB_FRONT, len);
	} else if (p[0] == SNAP_WAVE) {
		wav_pack();                 /* RAM → g_ser_buf (shared with SPI-flash operations; none runs inside poll) */
		len = REG32(FW_WAV_SIZE);
		if (len == 0 || len > WAV_MAX) {
			r->text = "wav size out of range";
			return E_STATE;
		}
		copy_bytes(s, (const volatile uint8_t *)FW_SER_BUF, len);
	} else if (p[0] == SNAP_TRACE) {
		len = make_trace(s);
		if (!len) {
			r->text = "points per channel out of range";
			return E_STATE;
		}
	} else {
		r->text = "kind: 1 screen, 2 wave, 3 trace";
		return E_BAD_ARG;
	}
	snap_id++;
	snap_len = len;
	put32(o, snap_id); put32(o + 4, len); put32(o + 8, REG32(FW_FRAME_COUNTER)); o[12] = p[0]; o[13] = o[14] = o[15] = 0;
	r->out_len = 16;
	return OK;
}

static int read_snapshot(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t id, off, len;

	if (n < 12)
		return E_BAD_LEN;
	id = get32(p); off = get32(p + 4); len = get32(p + 8);
	if (!snap_id || id != snap_id) {
		r->text = "stale snapshot";
		return E_STATE;
	}
	if (len > MAX_RESP) {
		r->detail = 8;
		r->text = "len > 65536";
		return E_BAD_ARG;
	}
	if (off > snap_len)
		off = snap_len;
	if (len > snap_len - off)
		len = snap_len - off;
	copy_bytes(r->out, (const volatile uint8_t *)(SNAP_BASE + off), len);
	r->out_len = len;
	return OK;
}

/* Channel settings (21_protocol.md §5.3; layout = Channel in host/dposlib/proto.py, 16 bytes).
 * SET writes the setting bytes like the channel menu does, then SysConfigExec() applies them — it calls vertical_apply →
 * vdiv_calc_values (0x4004a608), which recomputes volts/div with the probe factor for both channels. */
#define C_GET_CHANNEL 0x0100
#define C_SET_CHANNEL 0x0101
#define sysconfig_exec ((void (*)(void))FW_SYSCONFIG_EXEC)
#define win_invalidate ((void (*)(u32, u32))FW_WIN_INVALIDATE)

static const uint32_t ch_base[2] = { FW_CH1_BASE, FW_CH2_BASE }, ch_pos[2] = { FW_CH1_POS, FW_CH2_POS };
static const uint8_t ch_field_off[6] = { 0, CH_OFF_VDIV, CH_OFF_COUPLING, CH_OFF_PROBE, CH_OFF_BW, CH_OFF_FFT };
static const uint8_t ch_field_max[6] = { 1, 12, 1, 2, 2, 1 };   /* enabled, vdiv_idx, coupling, probe, bw, fft */
#define POS_MAX 503

static void get_channel(uint32_t c, uint8_t *o)
{
	static const uint32_t probe_mul[3] = { 1, 10, 100 };
	uint32_t i, vdiv = REG8(ch_base[c] + CH_OFF_VDIV), probe = REG8(ch_base[c] + CH_OFF_PROBE);

	for (i = 0; i < 6; i++)
		o[i] = REG8(ch_base[c] + ch_field_off[i]);
	o[6] = o[7] = 0;
	put32(o + 8, REG32(ch_pos[c]));
	put32(o + 12, vdiv <= 12 && probe <= 2 ? REG32(FW_VDIV_TABLE + 8 * vdiv) * probe_mul[probe] : 0);
}

static int set_channel(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint32_t c, mask, i;
	int32_t pos;

	if (n < 4 + 16)
		return E_BAD_LEN;
	c = p[0];
	mask = get16(p + 2);
	if (c > 1) {
		r->text = "channel 0 (CH1) or 1 (CH2)";
		return E_BAD_ARG;
	}
	for (i = 0; i < 6; i++)                 /* check everything first: nothing is written if one value is wrong */
		if (mask >> i & 1 && p[4 + i] > ch_field_max[i]) {
			r->detail = (uint16_t)(4 + i);
			r->text = "value out of range";
			return E_BAD_ARG;
		}
	pos = (int32_t)get32(p + 4 + 8);
	if (mask >> 6 & 1 && (pos < 0 || pos > POS_MAX)) {
		r->detail = 12;
		r->text = "pos_px 0..503";
		return E_BAD_ARG;
	}
	for (i = 0; i < 6; i++)
		if (mask >> i & 1)
			REG8(ch_base[c] + ch_field_off[i]) = p[4 + i];
	if (mask >> 6 & 1)
		REG32(ch_pos[c]) = (uint32_t)pos;
	if (mask) {
		sysconfig_exec();
		win_invalidate(WIN_BOTTOM_PANEL, 0x14);    /* redraw the channel labels, as the menus do (0x14: none if not open) */
	}
	get_channel(c, r->out);
	r->out_len = 16;
	return OK;
}

/* Timebase, trigger, run/stop (21_protocol.md §5.3; layouts = Timebase / Trigger / Status in host/dposlib/proto.py).
 * Applied like the menus: timebase via set_timebase(idx) (0x4003be50, as the HOR menu 0x400533a0 does), everything
 * else by writing the setting bytes; then SysConfigExec() (horizontal + vertical + trigger apply) and a panel redraw. */
#define C_GET_TIMEBASE 0x0102
#define C_SET_TIMEBASE 0x0103
#define C_GET_TRIGGER  0x0104
#define C_SET_TRIGGER  0x0105
#define C_SET_ACQ      0x0200
#define set_timebase ((void (*)(u32))FW_SET_TIMEBASE)
#define trig_50pct   ((void (*)(void))FW_TRIG_50PCT)
#define autoset      ((void (*)(void))FW_AUTOSET)  /* loads its own argument (0x40544e68) into r0 at 0x4004c7c4 */
#define TB_MIN 12
#define TB_MAX 42

static void apply_settings(void)
{
	sysconfig_exec();
	win_invalidate(WIN_BOTTOM_PANEL, 0x14);
}

static void get_timebase(uint8_t *o)
{
	o[0] = REG8(FW_TIMEBASE_IDX); o[1] = o[2] = o[3] = 0;
	put32(o + 4, REG32(FW_SRATE_MSA)); put32(o + 8, REG32(FW_SRATE_MSA + 4));
	put32(o + 12, REG32(FW_POINTS));
}

static int set_timebase_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	if (n < 4)
		return E_BAD_LEN;
	if (get16(p) & 1) {
		if (p[2] < TB_MIN || p[2] > TB_MAX) {
			r->detail = 2;
			r->text = "timebase index 12..42";
			return E_BAD_ARG;
		}
		set_timebase(p[2]);
		apply_settings();
	}
	get_timebase(r->out);
	r->out_len = 16;
	return OK;
}

static void get_trigger(uint8_t *o)
{
	o[0] = REG8(FW_TRIG_MODE); o[1] = REG8(FW_TRIG_EDGE); o[2] = REG8(FW_TRIG_SOURCE); o[3] = REG8(FW_TRIG_HF);
	put16(o + 4, REG16(FW_TRIG_LEVEL)); o[6] = o[7] = 0;
}

static int set_trigger_cmd(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	static const uint32_t addr[4] = { FW_TRIG_MODE, FW_TRIG_EDGE, FW_TRIG_SOURCE, FW_TRIG_HF };
	static const uint8_t max[4] = { 2, 1, 1, 3 };
	uint32_t mask, i;
	int32_t level;

	if (n < 2 + 8)
		return E_BAD_LEN;
	mask = get16(p);
	for (i = 0; i < 4; i++)
		if (mask >> i & 1 && p[2 + i] > max[i]) {
			r->detail = (uint16_t)(2 + i);
			r->text = "value out of range";
			return E_BAD_ARG;
		}
	level = (int16_t)get16(p + 6);
	if (mask >> 4 & 1 && !(p[8] & 1) && (level < 0 || level > POS_MAX)) {
		r->detail = 6;
		r->text = "level_px 0..503";
		return E_BAD_ARG;
	}
	for (i = 0; i < 4; i++)
		if (mask >> i & 1)
			REG8(addr[i]) = p[2 + i];
	if (mask >> 4 & 1) {
		if (p[8] & 1)
			trig_50pct();               /* level from the signal, like the "50%" button */
		else
			REG16(FW_TRIG_LEVEL) = (uint16_t)level;
	}
	if (mask)
		apply_settings();
	get_trigger(r->out);
	r->out_len = 8;
	return OK;
}

/* 1 run, 2 stop, 3 single (trigger mode single + run), 4 autoset. */
static int set_acq(const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	if (n < 1)
		return E_BAD_LEN;
	switch (p[0]) {
	case 1: REG8(FW_RUN_STATE) = 0; break;
	case 2: REG8(FW_RUN_STATE) = 1; break;
	case 3: REG8(FW_TRIG_MODE) = 1; REG8(FW_RUN_STATE) = 0; apply_settings(); break;
	case 4: autoset(); apply_settings(); break;   /* = the Auto button (0x400522f0 → b 0x4004c7c4); runs its own frames, seconds */
	default: r->text = "1 run, 2 stop, 3 single"; return E_BAD_ARG;
	}
	win_invalidate(WIN_BOTTOM_PANEL, 0x14);
	return proto_cmd(C_GET_STATUS, p, 0, r);
}

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *o = r->out;
	uint32_t i, addr, len;

	switch (cmd) {
	case C_GET_CHANNEL:
		if (n < 1 || p[0] > 1)
			return E_BAD_ARG;
		get_channel(p[0], r->out);
		r->out_len = 16;
		return OK;
	case C_SET_CHANNEL:
		return set_channel(p, n, r);
	case C_GET_TIMEBASE:
		get_timebase(r->out);
		r->out_len = 16;
		return OK;
	case C_SET_TIMEBASE:
		return set_timebase_cmd(p, n, r);
	case C_GET_TRIGGER:
		get_trigger(r->out);
		r->out_len = 8;
		return OK;
	case C_SET_TRIGGER:
		return set_trigger_cmd(p, n, r);
	case C_SET_ACQ:
		return set_acq(p, n, r);
	case C_TOUCH:
		return touch_cmd(p, n, r);
	case C_NOR_READ:
		return nor_read(p, n, r);
	case C_GET_GEN:
		get_gen(r->out);
		r->out_len = 20;
		return OK;
	case C_SET_GEN:
		return set_gen(p, n, r);
	case C_SNAPSHOT:
		return snapshot(p, n, r);
	case C_READ_SNAPSHOT:
		return read_snapshot(p, n, r);
	case C_GET_INFO:
		o[0] = PROTO_MAJOR; o[1] = PROTO_MINOR; put16(o + 2, MAX_REQ); put32(o + 4, MAX_RESP);
		put32(o + 8, CAPS_MEM_READ | CAPS_SNAP_SCREEN | CAPS_SNAP_TRACE | CAPS_CHANNEL | CAPS_ACQ | CAPS_TIMEBASE | CAPS_TRIGGER | CAPS_TOUCH | CAPS_NOR_READ | CAPS_GEN | CAPS_SNAP_WAVE); put32(o + 12, PLUGIN_VERSION); put_bytes(o + 16, PLUGIN_BUILD, 16);
		put32(o + 32, 0x20250619u); put32(o + 36, fw_check);
		put16(o + 40, FB_W); put16(o + 42, FB_H); put16(o + 44, FB_STRIDE); o[46] = 1; o[47] = 2;
		put32(o + 48, (u32)__load_start); put32(o + 52, (u32)__bss_end - (u32)__load_start);
		put32(o + 56, SNAP_BASE); put32(o + 60, 0x43800000u - SNAP_BASE);   /* up to the launcher's app region */
		r->out_len = 64;
		return OK;
	case C_GET_STATUS:
		update_seqs();              /* the request may have changed settings in this frame (SET_ACQ autoset) */
		put32(o + 0, REG32(FW_FRAME_COUNTER)); put32(o + 4, settings_seq); put32(o + 8, capture_seq);
		o[12] = REG8(FW_RUN_STATE); o[13] = REG8(FW_TRIG_MODE); o[14] = 255; o[15] = 0;
		o[16] = REG8(FW_BATTERY); o[17] = REG8(FW_USB_TYPE); o[18] = (uint8_t)touch_queue_len(); o[19] = REG8(FW_VIEWING_FILE);
		put32(o + 20, (REG8(FW_CH1_BASE) ? 1u : 0) | (REG8(FW_CH2_BASE) ? 2u : 0));
		put32(o + 24, REG32(FW_POINTS));
		put64(o + 28, (uint64_t)REG32(FW_SRATE_MSA) | (uint64_t)REG32(FW_SRATE_MSA + 4) << 32);
		o[36] = REG8(FW_TIMEBASE_IDX); o[37] = o[38] = o[39] = 0;
		r->out_len = 40;
		return OK;
	case C_MEM_READ:
		if (n < 8) {
			r->detail = 8;
			return E_BAD_LEN;
		}
		addr = get32(p);
		len = get32(p + 4);
		if (len > MAX_RESP) {
			r->detail = 4;
			r->text = "len > 65536";
			return E_BAD_ARG;
		}
		if (addr < DRAM_LO || addr >= DRAM_HI || len > DRAM_HI - addr) {
			r->text = "DRAM 0x40000000..0x44000000 only";
			return E_RANGE;
		}
		for (i = 0; i < len; i++)
			o[i] = ((const volatile uint8_t *)addr)[i];
		r->out_len = len;
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* Bytes from the receive ring go to the protocol, but only while no response is waiting to be sent. */
static uint8_t in_buf[512];

static void take_requests(void)
{
	u32 n;

	if (out_frame)
		return;
	n = ring_get(&rx, in_buf, proto_room() < sizeof in_buf ? proto_room() : sizeof in_buf);
	proto_feed(in_buf, n);              /* also with n == 0: continues with bytes already received */
}

/* Requests and responses within one frame budget: after a response is sent, the next request is taken right away. */
static void serve(void)
{
	u32 t0 = REG32(FW_TICK_MS);

	for (;;) {
		take_requests();
		if (!out_frame || !send_response(t0))
			return;
	}
}

static void poll_usbcdc(void)
{
	frames++;
	if (REG8(FW_USB_TYPE) == 0) {     /* boot or after usb_msc_exit(); "USB connect" itself sets type 4 */
		usb_last = usb_init(USB_CDC);
		usb_reinit++;
		pstats.usb_reinit++;
	}
	if (REG8(FW_USB_TYPE) == USB_CDC) {
		read_ep1_fifo();
		serve();
		proto_tick();
	}
	update_seqs();
	touch_step();
	if (REG8(FW_USB_TYPE) == USB_CDC) {
		if (frames % MSG_EVERY == 0 && REG32(FW_USB_CONNECTED) && rx_packets == 0)
			send_fifo_report();     /* reports only until the PC starts sending, so they never mix with the echo */
	}
	draw_status();
}

/* USB strings (24 LATER item 7), set in RAM before usb_init(2) reads the descriptors. */
#define spi_cs_low  ((void (*)(u32))FW_SPI_CS_LOW)
#define spi_xfer    ((int (*)(u32, const u8 *, u32, u8 *, u32))FW_SPI_XFER)
#define spi_cs_high ((void (*)(u32))FW_SPI_CS_HIGH)

static char usb_serial[14] = "0000000000000";  /* 64 bits in Crockford base32: the firmware sends ≤ 32 bytes per string (15 chars) */

static void put_usb_string(u32 addr, const char *s)
{
	volatile u8 *d = (volatile u8 *)addr;
	u32 n = 0;

	for (; s[n]; n++) {
		d[2 + 2 * n] = (u8)s[n];
		d[3 + 2 * n] = 0;
	}
	d[0] = (u8)(2 + 2 * n);
	d[1] = 3;
}

static void set_usb_strings(void)
{
	static const u8 cmd[5] = { NOR_CMD_UNIQUE_ID, 0, 0, 0, 0 };
	static const char b32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
	u8 id[8];
	u32 i, ok;
	u64 v = 0;

	spi_cs_low(0);
	ok = spi_xfer(0, cmd, sizeof cmd, id, sizeof id) >= 0;
	spi_cs_high(0);
	for (i = 0; ok && i < 8; i++)
		v = v << 8 | id[i];
	for (i = 0; ok && i < 13; i++)       /* 13 × 5 = 65 bits, most significant first */
		usb_serial[i] = b32[(v >> (60 - 5 * i)) & 31];
	put_usb_string(FW_USB_STR_1, "FNIRSI");
	put_usb_string(FW_USB_STR_4, "DPOS350P MCP");
	put_usb_string(FW_USB_STR_5, usb_serial);   /* 28 bytes */
	REG8(FW_USB_CDC_DEV_DESC + 14) = 1;
	REG8(FW_USB_CDC_DEV_DESC + 15) = 4;
	REG8(FW_USB_CDC_DEV_DESC + 16) = 5;
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;
	u32 i, bad = 0;

	for (p = __bss_start; p < __bss_end; p++)   /* stage 0 loads only .text+.data */
		*p = 0;
	bad = fw_sigs_check(&fw_check);  /* 32-bit mask of the first entries; the start decision is `bad` */
	(void)i;
	if (bad)
		return 0;                   /* not the image we were built for: stay stock */
	set_usb_strings();
	rx_handler = usb_rx;
	proto_init();
	connect_usb_rx();
	return poll_usbcdc;
}
