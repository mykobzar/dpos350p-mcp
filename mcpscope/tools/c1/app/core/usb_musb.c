/* Bare-metal USB 2.0 device driver, Allwinner V3s/R11 MUSB OTG (sunxi register layout). See usb_musb.md.
 *
 * Sources the register values come from (read-only references):
 *  - stock firmware usb_init FUN_4006b6a4 → FUN_4006ac68 (bsp init), FUN_4006b624 (udc enable), FUN_4006b728 (exit),
 *    dpos350p/dpos_named.c:61346..61870, 62639..62840 (ISCR, PHYCTL, VEND0 helpers), disassembly of FUN_4006c2b8;
 *  - Linux drivers/usb/musb/sunxi.c, musb_regs.h, musb_gadget.c; drivers/phy/allwinner/phy-sun4i-usb.c (sun8i_v3s_cfg);
 *  - U-Boot drivers/usb/musb-new/sunxi.c; TinyUSB src/portable/sunxi/dcd_sunxi_musb.c;
 *  - V3s datasheet: CCU 0x60/0x2C0/0xCC, DMA §4.8 (Table 4-1: DRQ 17 = USB OTG EP1).
 * Polled, except one thing (P-9 Ts14): the end of an EP1 data job (inner DMA, U_IDMA_INTS bit 0) raises the USB line 103 and
 * its handler starts the next queued job (usb_isr, "EP1 IN data jobs" below). Everything else — bus events, EP0, EP1 OUT, EP2 —
 * stays polled: the controller's interrupt flags are latched and polled (W1C on sunxi); a handler entry for any of them only
 * parks the line until the next usb_poll (no storm). */
#include "usb_musb.h"

/* ---------------- registers ---------------- */
#define USB_BASE        0x01C19000u
#define U_FIFO(ep)      (USB_BASE + (u32)(ep) * 4u)
#define U_POWER         (USB_BASE + 0x40)   /* u8 */
#define U_DEVCTL        (USB_BASE + 0x41)
#define U_INDEX         (USB_BASE + 0x42)
#define U_VEND0         (USB_BASE + 0x43)   /* bit0 BUS_SEL (1 = DMA), bits 1.. DRQ_SEL */
#define U_INTRTX        (USB_BASE + 0x44)   /* u16, W1C on sunxi */
#define U_INTRRX        (USB_BASE + 0x46)
#define U_INTRTXE       (USB_BASE + 0x48)
#define U_INTRRXE       (USB_BASE + 0x4A)
#define U_INTRUSB       (USB_BASE + 0x4C)   /* u8, W1C */
#define U_INTRUSBE      (USB_BASE + 0x50)
#define U_TXMAXP        (USB_BASE + 0x80)   /* indexed registers 0x80..0x9F */
#define U_CSR0          (USB_BASE + 0x82)
#define U_TXCSR         (USB_BASE + 0x82)
#define U_RXMAXP        (USB_BASE + 0x84)
#define U_RXCSR         (USB_BASE + 0x86)
#define U_COUNT0        (USB_BASE + 0x88)
#define U_RXCOUNT       (USB_BASE + 0x88)
#define U_TXFIFOSZ      (USB_BASE + 0x90)   /* u8: log2(size/8) | 0x10 double buffer */
#define U_TXFIFOADD     (USB_BASE + 0x92)   /* u16: address / 8 */
#define U_RXFIFOSZ      (USB_BASE + 0x94)
#define U_RXFIFOADD     (USB_BASE + 0x96)
#define U_FADDR         (USB_BASE + 0x98)
#define U_ISCR          (USB_BASE + 0x400)
#define U_PHYCTL        (USB_BASE + 0x410)  /* A33 style: write 0 before bit writes */
#define U_OTGCTL        (USB_BASE + 0x420)  /* bit0: PHY0 → MUSB */
#define PMU0_HCI_PHY_CTL 0x01C1A810u        /* bit1 SIDDQ (H3/V3s) */

#define CCU_BUS_GATE0   0x01C20060u         /* bit24 USB OTG, bit6 DMA */
#define CCU_BUS_RST0    0x01C202C0u         /* bit24 USB OTG, bit6 DMA (1 = de-assert) */
#define CCU_USBPHY_CFG  0x01C200CCu         /* bit8 SCLK_GATING_USBPHY0, bit0 USBPHY0_RST (1 = de-assert) */
#define SRAMC_CTRL1     0x01C00004u         /* bits 1:0 = 01 ("USB FIFO 8 KB mode", stock FUN_4006c368 and U-Boot) */

/* Inner DMA of the USB controller (not in the V3s DS; Allwinner BSP linux-3.4 sunxi_usb: SW_UDC_DMA_INNER for sun8iw8 = V3s,
 * sunxi_usb_bsp.h USBC_REG_o_DMA_*, sunxi_udc_dma.c sunxi_dma_set_config): CFG bits 26:16 packet size, bit 4 dir (0 = TX),
 * 3:0 EP, bit 31 start; ADDR = physical SDRAM address; BC = byte count (read: residual); INTS bit n pending (write 1). */
#define U_IDMA_INTE     (USB_BASE + 0x500)
#define IDMA_MAX_BC     0x3FE00u            /* BC is 18 bits (2026-11-08: 0x80000 and 0x100000 move nothing, 0xFFE00 moves 0x3FE00);
                                               largest whole number of 512-byte packets */
#define U_IDMA_INTS     (USB_BASE + 0x504)
#define U_IDMA_CFG(n)   (USB_BASE + 0x540 + 0x10 * (n))
#define U_IDMA_ADDR(n)  (USB_BASE + 0x544 + 0x10 * (n))
#define U_IDMA_BC(n)    (USB_BASE + 0x548 + 0x10 * (n))
#define DMA_BASE        0x01C02000u
#define DMA_IRQ_EN      (DMA_BASE + 0x00)
#define DMA_IRQ_PEND    (DMA_BASE + 0x10)
#define DMA_AUTO_GATE   (DMA_BASE + 0x20)
#define DMA_STA         (DMA_BASE + 0x30)
#define DMA_CH(n)       (DMA_BASE + 0x100 + (n) * 0x40)
#define DMA_EN(n)       (DMA_CH(n) + 0x00)
#define DMA_PAU(n)      (DMA_CH(n) + 0x04)
#define DMA_DESC(n)     (DMA_CH(n) + 0x08)
#define DMA_BCNT(n)     (DMA_CH(n) + 0x18)
#define DMA_LINK_END    0xFFFFF800u
#define DMA_DRQ_SDRAM   1
#define DMA_DRQ_USB_EP1 17
#define DMA_PARA        ((128u << 8) | 1u)  /* DATA_BLK_SIZE 128 B, wait 1 cycle (DS 4.8.4.12). Measured 2026-11-08 (usb_rx, counter):
                                               block 0 (= 32 B) + wait 8 (Linux NORMAL_WAIT) 26 MB/s; block 32…128 37; + dst burst 16: 38.9.
                                               Block must divide the 512-byte packet: 192/224/240 corrupt the stream; wait 0 hangs */
#ifndef USB_PHYS
#define USB_PHYS(p)     ((u32)(p))          /* MMU maps DRAM 1:1 (core/start.S) */
#endif

/* POWER */
#define PW_SUSPENDM     0x01
#define PW_HSMODE       0x10
#define PW_HSENAB       0x20
#define PW_SOFTCONN     0x40
#define PW_ISOUPDATE    0x80
/* INTRUSB */
#define IU_SUSPEND      0x01
#define IU_RESUME       0x02
#define IU_RESET        0x04
#define IU_DISCON       0x20
/* CSR0 (peripheral) */
#define C0_RXPKTRDY     0x0001
#define C0_TXPKTRDY     0x0002
#define C0_SENTSTALL    0x0004
#define C0_DATAEND      0x0008
#define C0_SETUPEND     0x0010
#define C0_SENDSTALL    0x0020
#define C0_SVDRXPKTRDY  0x0040
#define C0_SVDSETUPEND  0x0080
/* TXCSR (peripheral) */
#define TX_TXPKTRDY     0x0001
#define TX_FIFONOTEMPTY 0x0002
#define TX_UNDERRUN     0x0004
#define TX_FLUSHFIFO    0x0008
#define TX_SENDSTALL    0x0010
#define TX_SENTSTALL    0x0020
#define TX_CLRDATATOG   0x0040
#define TX_INCOMPTX     0x0080
#define TX_DMAMODE      0x0400
#define TX_DMAENAB      0x1000
#define TX_MODE         0x2000
#define TX_AUTOSET      0x8000
#define TX_WZC          (TX_INCOMPTX | TX_SENTSTALL | TX_UNDERRUN | TX_FIFONOTEMPTY)   /* written as 1 = unchanged */
/* RXCSR (peripheral) */
#define RX_RXPKTRDY     0x0001
#define RX_OVERRUN      0x0004
#define RX_FLUSHFIFO    0x0010
#define RX_SENDSTALL    0x0020
#define RX_SENTSTALL    0x0040
#define RX_CLRDATATOG   0x0080
#define RX_WZC          (RX_SENTSTALL | RX_OVERRUN)
/* ISCR */
#define ISCR_W1C        (0x7u << 4)          /* change-detect flags: never write back as 1 */
#define ISCR_DPDM_PU    (1u << 16)
#define ISCR_ID_PU      (1u << 17)
#define ISCR_FORCE_ID   (3u << 14)
#define ISCR_FORCE_VBUS (3u << 12)
#define ISCR_VBUS_SRC   (3u << 10)

/* FIFO RAM layout (bytes): EP0 0..63 (fixed), EP1 RX 64..575 (fixed, never moves), EP1 TX from 576. */
#define FIFO_RX_ADDR    64u
#define FIFO_TX_ADDR    576u
#define FIFO_EP2_RX     3072u               /* EP2 = control channel (docs/50): RX 512 at 3072, TX 512 at 3584; EP1 TX stays below */
#define FIFO_EP2_TX     3584u
#define FIFO_EP1_TOP    FIFO_EP2_RX
#define MAX_UNIT        4096u               /* largest FIFO load: 8 x 512 */

#define TXRING_SZ       16384u
#define RXRING_SZ       4096u
#define DMA_BUF_BYTES   16384u
#define DMA_TIMEOUT_US  50000u
#define CTRL_TIMEOUT_US 20000u
#define POLL_BUDGET_MAX 30000u              /* stream feeding per usb_poll(); with the EP0 spin below <= 50 ms per call */
#define ENUM_IDLE_US    3000u               /* while not configured: keep serving EP0 until 3 ms without bus events */
#define ENUM_MAX_US     20000u

/* ---------------- state ---------------- */
enum { EP0_IDLE, EP0_IN };

static struct usb_stats st;
static int inited, cmd_on = 1;
static u32 init_flags_saved;
static u32 opts = USB_OPT_DEFAULT, split_m = 1, poll_budget = 1000, fifo_ram = 4096;
static u32 new_opts, new_split;
static int reconfig_pending;
static u32 mps = 64, unit = 64, m_eff = 1, tx_csr_cfg = TX_MODE;
static int tx_dpb;
static int halted_in, halted_out;

static int ep0_state;
static const u8 *ep0_ptr;
static u32 ep0_left;
static int ep0_zlp;
static int addr_pending;
static u8 addr_new;
static u32 addr_t;
static u32 ep0_buf_w[24];                    /* u32 storage: fifo_wr() reads it word-wise */
#define ep0_buf ((u8 *)ep0_buf_w)

static char serial[32] = "BARE0001";

/* stream */
static int streaming, stop_req;
static u64 total, done_bytes, filled_bytes;
static u32 ctr;
static u64 t_first, t_last;
static int last_full, zlp_pending, flush_req, stat_pending, ep1_dirty, start_pending;
static u64 start_total;
static u32 held_len;                         /* short non-command OUT packet waiting for room in the RX ring */
static u32 held_w[4];
static u32 fprb_pending, fprb_off1, fprb_off2, fprb_restore;

/* DMA */
struct dma_desc { u32 cfg, src, dst, len, para, link; };
static struct dma_desc ddesc[2] __attribute__((aligned(64)));
static u32 dbuf_s[2][DMA_BUF_BYTES / 4] __attribute__((aligned(64)));
static u32 *dbuf[2] = { dbuf_s[0], dbuf_s[1] };
static u32 dma_chunk = DMA_BUF_BYTES;          /* DPAR arg 4: bigger chunks in 2 × 255.5 KB taken from the heap on first use */
static u32 *big;                               /* those buffers (was the fixed 0x40100000 inside the capture buffer / R2 record) */
static u32 dlen[2];
static int dready[2], dcur = -1, dnext, dma_on;
static u32 d_last_bcnt, d_last_us, d_kick_us;
/* DMA timing for MEM_READ (2026-11-08): [0] kicks, [1] sum kick→done seen (us), [2] sum done→next kick (us), [3] max kick→done,
 * [4] polls of a running chunk, [5] sum of BCNT seen at polls (bytes left), [6] last chunk len, [7] first-poll BCNT sum */
u32 usb_dma_t[8];
u32 usb_dma_para = DMA_PARA, usb_dma_cfg;
u32 usb_ccu[4];                                /* at usb_init: AHB1_APB1_CFG 0x54, PLL_PERIPH0 0x28, PLL_CPU 0x00, MBUS_CLK 0x15C */      /* DPAR command: para and a cfg override (0 = computed) */
static u32 d_done_us, d_polls;
/* one chunk traced in a tight loop (kick #2000): {ticks24, BCNT, TXCSR} on every change, usb_dma_tr_n entries */
u32 usb_dma_tr[256][3], usb_dma_tr_n;
static int d_seen;

static u32 stage[MAX_UNIT / 4] __attribute__((aligned(64)));

struct ring { u8 *b; u32 sz, head, tail; };
static u8 txring_b[TXRING_SZ] __attribute__((aligned(4)));
static u8 rxring_b[RXRING_SZ] __attribute__((aligned(4)));
static struct ring txr = { txring_b, TXRING_SZ, 0, 0 }, rxr = { rxring_b, RXRING_SZ, 0, 0 };

/* ---------------- small helpers ---------------- */
static void cpy(void *d, const void *s, u32 n)
{
	u8 *dd = d;
	const u8 *ss = s;
	while (n--)
		*dd++ = *ss++;
}

static void zero(void *d, u32 n)
{
	u8 *dd = d;
	while (n--)
		*dd++ = 0;
}

static u32 ring_used(const struct ring *r) { return r->head - r->tail; }
static u32 ring_free(const struct ring *r) { return r->sz - (r->head - r->tail); }

static u32 ring_put(struct ring *r, const void *p, u32 n)
{
	const u8 *s = p;
	u32 f = ring_free(r), i;
	if (n > f)
		n = f;
	for (i = 0; i < n; i++)
		r->b[(r->head + i) & (r->sz - 1)] = s[i];
	r->head += n;
	return n;
}

static u32 ring_get(struct ring *r, void *p, u32 n)
{
	u8 *d = p;
	u32 u = ring_used(r), i;
	if (n > u)
		n = u;
	for (i = 0; i < n; i++)
		d[i] = r->b[(r->tail + i) & (r->sz - 1)];
	r->tail += n;
	return n;
}

static void idx(u32 ep) { REG8(U_INDEX) = (u8)ep; }

static void iscr_update(u32 clr, u32 set)
{
	u32 v = REG32(U_ISCR);
	v &= ~clr;
	v |= set;
	v &= ~ISCR_W1C;
	REG32(U_ISCR) = v;
}

/* ---------------- FIFO access ---------------- */
/* Any alignment: 32-bit words while aligned, then bytes (same order as Linux musb_write_fifo). */
static void fifo_wr(u32 ep, const u8 *p, u32 n)
{
	volatile u32 *f32 = (volatile u32 *)U_FIFO(ep);
	volatile u8 *f8 = (volatile u8 *)U_FIFO(ep);
	if (((u32)p & 3) == 0) {
		const u32 *w = (const u32 *)p;
		for (; n >= 4; n -= 4)
			*f32 = *w++;
		p = (const u8 *)w;
	}
	while (n--)
		*f8 = *p++;
}

static void fifo_rd(u32 ep, u8 *p, u32 n)
{
	volatile u32 *f32 = (volatile u32 *)U_FIFO(ep);
	volatile u8 *f8 = (volatile u8 *)U_FIFO(ep);
	if (((u32)p & 3) == 0) {
		u32 *w = (u32 *)p;
		for (; n >= 4; n -= 4)
			*w++ = *f32;
		p = (u8 *)w;
	}
	while (n--)
		*p++ = *f8;
}

/* Plain word copy, unrolled by 8. The FIFO is one address per endpoint: STM cannot be used (it would increment
 * into the next endpoint's FIFO), so every variant stores to the same address. */
static void fifo_copy_plain(volatile u32 *f, const u32 *s, u32 n)
{
	for (; n >= 8; n -= 8, s += 8) {
		*f = s[0]; *f = s[1]; *f = s[2]; *f = s[3];
		*f = s[4]; *f = s[5]; *f = s[6]; *f = s[7];
	}
	while (n--)
		*f = *s++;
}

/* (b) LDM 8-word burst read from RAM + 8 STR to the FIFO address. */
static void fifo_copy_ldm(volatile u32 *f, const u32 *s, u32 n)
{
	u32 blocks = n >> 3;
	if (blocks)
		__asm__ volatile(
			"1:	ldmia	%[s]!, {r2-r9}\n"
			"	str	r2, [%[f]]\n"
			"	str	r3, [%[f]]\n"
			"	str	r4, [%[f]]\n"
			"	str	r5, [%[f]]\n"
			"	str	r6, [%[f]]\n"
			"	str	r7, [%[f]]\n"
			"	str	r8, [%[f]]\n"
			"	str	r9, [%[f]]\n"
			"	subs	%[b], %[b], #1\n"
			"	bne	1b\n"
			: [s] "+r"(s), [b] "+r"(blocks)
			: [f] "r"(f)
			: "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "cc", "memory");
	for (n &= 7; n; n--)
		*f = *s++;
}

/* Counter generated in registers straight into the FIFO (no RAM traffic). Returns the next counter value. */
static u32 fifo_gen(volatile u32 *f, u32 c, u32 n)
{
	for (; n >= 8; n -= 8, c += 8) {
		*f = c;     *f = c + 1; *f = c + 2; *f = c + 3;
		*f = c + 4; *f = c + 5; *f = c + 6; *f = c + 7;
	}
	while (n--)
		*f = c++;
	return c;
}

static void fifo_words(const u32 *s, u32 nw)
{
	volatile u32 *f = (volatile u32 *)U_FIFO(1);
	if (opts & USB_OPT_LDM)
		fifo_copy_ldm(f, s, nw);
	else
		fifo_copy_plain(f, s, nw);
}

/* ---------------- descriptors ---------------- */
#define VID 0x8888
#define PID 0x2222
static const u8 dev_desc[18] = {
	18, 1, 0x00, 0x02, 0x00, 0x00, 0x00, 64,
	VID & 0xff, VID >> 8, PID & 0xff, PID >> 8, 0x00, 0x01, 1, 2, 3, 1
};
static const u8 qual_desc[10] = { 10, 6, 0x00, 0x02, 0x00, 0x00, 0x00, 64, 1, 0 };
static const char *const strs[3] = { "FNIRSI", "DPOS350P bare", 0 };

static u32 build_cfg(u8 *b, u32 ep_mps, u8 type)
{
	static const u8 tmpl[46] = {
		9, 2, 46, 0, 1, 1, 0, 0x80, 50,           /* config: 1 interface, bus powered, 100 mA */
		9, 4, 0, 0, 4, 0xFF, 0x00, 0x00, 0,        /* interface 0: vendor, 4 endpoints */
		7, 5, 0x81, 2, 0, 0, 0,                    /* bulk IN 0x81: data up (streams) */
		7, 5, 0x01, 2, 0, 0, 0,                    /* bulk OUT 0x01: data down (and the test commands) */
		7, 5, 0x82, 2, 0, 0, 0,                    /* bulk IN 0x82: control responses / events */
		7, 5, 0x02, 2, 0, 0, 0                     /* bulk OUT 0x02: control requests */
	};
	cpy(b, tmpl, 46);
	b[1] = type;
	b[22] = b[29] = b[36] = b[43] = (u8)ep_mps;
	b[23] = b[30] = b[37] = b[44] = (u8)(ep_mps >> 8);
	return 46;
}

static u32 build_str(u8 *b, const char *s)
{
	u32 n = 0;
	while (s[n] && n < 40)
		n++;
	b[0] = (u8)(2 + 2 * n);
	b[1] = 3;
	for (u32 i = 0; i < n; i++) {
		b[2 + 2 * i] = (u8)s[i];
		b[3 + 2 * i] = 0;
	}
	return 2 + 2 * n;
}

/* ---------------- EP1 layout ---------------- */
static u32 log2u(u32 v)
{
	u32 r = 0;
	while ((1u << r) < v)
		r++;
	return r;
}

/* Works out m, FIFO size code and DPB from opts so that EP1 TX fits in fifo_ram. */
static void ep1_layout(u32 *sz_code, int *dpb)
{
	u32 m = (st.hs && (opts & USB_OPT_SPLIT)) ? split_m : 1;
	int d = (opts & USB_OPT_DPB) != 0;
	u32 size;
	if (m < 1)
		m = 1;
	if (m > 8)
		m = 8;
	for (;;) {
		size = 1u << log2u(512 * m);              /* power of two >= m*512 */
		if (FIFO_TX_ADDR + size * (d ? 2 : 1) <= FIFO_EP1_TOP)
			break;
		if (m > 1)
			m--;
		else if (d)
			d = 0;
		else
			break;
	}
	m_eff = m;
	mps = st.hs ? 512 : 64;
	unit = mps * m;
	*sz_code = log2u(size) - 3;
	*dpb = d;
}

static void ep1_config(int fresh)
{
	u32 code;
	int dpb;
	u16 csr;
	ep1_layout(&code, &dpb);
	tx_dpb = dpb;
	tx_csr_cfg = TX_MODE | ((opts & USB_OPT_AUTOSET) ? TX_AUTOSET : 0);
	idx(1);
	REG16(U_TXMAXP) = (u16)(mps | ((m_eff - 1) << 11));
	REG8(U_TXFIFOSZ) = (u8)(code | (dpb ? 0x10 : 0));
	REG16(U_TXFIFOADD) = FIFO_TX_ADDR >> 3;
	csr = REG16(U_TXCSR);
	if (fresh || (csr & TX_FIFONOTEMPTY)) {
		u16 w = (u16)(tx_csr_cfg | (fresh ? TX_CLRDATATOG : 0));
		if (csr & TX_FIFONOTEMPTY)              /* flush only a non-empty FIFO (Linux musb_gadget_enable) */
			w |= TX_FLUSHFIFO;
		REG16(U_TXCSR) = w;
		if (dpb && (csr & TX_FIFONOTEMPTY))
			REG16(U_TXCSR) = w;
	} else {
		REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC);
	}
	if (fresh) {
		REG16(U_RXMAXP) = (u16)mps;
		REG8(U_RXFIFOSZ) = 6;                     /* 512, single */
		REG16(U_RXFIFOADD) = FIFO_RX_ADDR >> 3;
		csr = REG16(U_RXCSR);
		REG16(U_RXCSR) = (u16)(RX_CLRDATATOG | ((csr & RX_RXPKTRDY) ? RX_FLUSHFIFO : 0));
		/* P-9 Ts14: the GIC line 103 is on while data jobs run (usb_isr) — of the EP flags only EP0's may raise it (the stock
		 * firmware had EP1 TX/RX too: 0x3/0x2). Nothing here reads the EP1 bits (ep0_service: bit 0; EP1/EP2 by their CSR). */
		REG16(U_INTRTXE) = 0x1;
		REG16(U_INTRRXE) = 0;
	}
	st.txfifo = REG8(U_TXFIFOSZ) | (u32)REG16(U_TXFIFOADD) << 8;
	idx(0);
	st.opts = opts;
	st.split_m = m_eff;
}

/* ---------------- DMA (option d) ---------------- */
static void dma_hw_on(void)
{
	if (!(REG32(CCU_BUS_GATE0) & (1u << 6)))
		REG32(CCU_BUS_GATE0) |= 1u << 6;
	if (!(REG32(CCU_BUS_RST0) & (1u << 6)))       /* only de-assert; never reset a DMA that others may use */
		REG32(CCU_BUS_RST0) |= 1u << 6;
	REG32(DMA_AUTO_GATE) |= 1u << 2;              /* DS 4.8.4.3 note: set bit 2 on init */
}

static void dma_ep_mode(int on)
{
	idx(1);
	if (on) {                                     /* VEND0 is set per chunk in dma_kick() */
		REG16(U_TXCSR) = (u16)(TX_MODE | TX_AUTOSET | TX_WZC);
		REG16(U_TXCSR) = (u16)(TX_MODE | TX_AUTOSET | TX_DMAENAB | TX_DMAMODE | TX_WZC);
	} else {
		u16 c = REG16(U_TXCSR) & ~(TX_TXPKTRDY | TX_FLUSHFIFO | TX_CLRDATATOG);
		REG16(U_TXCSR) = (u16)((c & ~TX_DMAENAB) | TX_WZC);   /* DMAENAB off first, then DMAMODE (Linux) */
		REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC);
		REG8(U_VEND0) = 0;
	}
}

static u32 dma_left(void)                       /* bytes the running chunk still has to move */
{
	if (!(opts & USB_OPT_SYSDMA))
		return REG32(U_IDMA_BC(0));
	return REG32(DMA_BCNT(USB_DMA_CH)) & 0x1ffffff;
}

static void dma_kick(int b)
{
	struct dma_desc *d = &ddesc[b];
	u32 ch = USB_DMA_CH;
	if (!(opts & USB_OPT_SYSDMA)) {
		dcache_clean(dbuf[b], dlen[b]);
		REG32(U_IDMA_CFG(0)) = 0;
		REG32(U_IDMA_INTS) = 1;
		REG32(U_IDMA_INTE) |= 1;                  /* pending latches; the GIC line stays off (polled) */
		REG8(U_VEND0) = 0x01;                     /* BUS_SEL (BSP keeps it 1 on sun8iw8 anyway) */
		REG32(U_IDMA_ADDR(0)) = USB_PHYS(dbuf[b]);
		REG32(U_IDMA_BC(0)) = dlen[b];
		REG32(U_IDMA_CFG(0)) = (512u << 16) | (0u << 4) | 1u;
		REG32(U_IDMA_CFG(0)) = (1u << 31) | (512u << 16) | (0u << 4) | 1u;
		goto kicked;
	}
	/* dst burst 16 (3 << 23) by default: the FIFO write is the limit (DMA never waits for the host, trace usb_dma_tr);
	 * USB_OPT_DMA_BURST8 now selects burst 8 for comparison */
	d->cfg = (2u << 25) | ((opts & USB_OPT_DMA_BURST8) ? (2u << 23) : (3u << 23)) | (1u << 21) | ((u32)DMA_DRQ_USB_EP1 << 16) |
	         (2u << 9) | (2u << 7) | (0u << 5) | DMA_DRQ_SDRAM;
	d->src = USB_PHYS(dbuf[b]);
	d->dst = U_FIFO(1);
	d->len = dlen[b];
	if (usb_dma_cfg)
		d->cfg = usb_dma_cfg;
	d->para = usb_dma_para;
	d->link = DMA_LINK_END;
	dcache_clean(dbuf[b], dlen[b]);
	dcache_clean(d, sizeof(*d));
	REG32(DMA_IRQ_PEND) = 0x7u << (4 * ch);
	REG32(DMA_IRQ_EN) |= 4u << (4 * ch);          /* queue-end pending surely latches; the GIC line stays off */
	REG8(U_VEND0) = 0x01;                         /* BUS_SEL = DMA, DRQ_SEL = EP1 TX (TinyUSB USBC_SelectBus), only now */
	REG32(DMA_DESC(ch)) = USB_PHYS(d);
	REG32(DMA_EN(ch)) = 1;
kicked:
	dcur = b;
	d_seen = 0;
	d_last_bcnt = 0xFFFFFFFFu;
	d_last_us = d_kick_us = time_us();
	if (d_done_us)
		usb_dma_t[2] += d_kick_us - d_done_us;
	usb_dma_t[0]++;
	usb_dma_t[6] = dlen[b];
	d_polls = 0;
	if (usb_dma_t[0] == 200) {
		u32 lb = 0xFFFFFFFFu, lc = 0xFFFFFFFFu, t0 = time_ticks();
		idx(1);
		while (usb_dma_tr_n < 256 && (u32)(time_ticks() - t0) < 24u * 3000u) {
			u32 bc = dma_left(), c = REG16(U_TXCSR);
			if (bc != lb || c != lc) {
				u32 *e = usb_dma_tr[usb_dma_tr_n++];
				e[0] = time_ticks() - t0; e[1] = bc; e[2] = c;
				lb = bc; lc = c;
			}
			if (!bc && (!(opts & USB_OPT_SYSDMA) ? !(REG32(U_IDMA_CFG(0)) >> 31) || (REG32(U_IDMA_INTS) & 1)
			                                   : !((REG32(DMA_STA) >> USB_DMA_CH) & 1)))
				break;
		}
	}
	if (!t_first)
		t_first = time_ticks();
}

static void dma_stop_hw(void)
{
	u32 ch = USB_DMA_CH;
	if (!(opts & USB_OPT_SYSDMA)) {
		REG32(U_IDMA_CFG(0)) = 0;
		REG32(U_IDMA_INTS) = 1;
		REG32(U_IDMA_INTE) &= ~1u;
		REG8(U_VEND0) = 0;
		if (dcur >= 0)
			ep1_dirty = 1;
		dcur = -1;
		return;
	}
	REG32(DMA_PAU(ch)) = 1;
	REG32(DMA_EN(ch)) = 0;
	REG32(DMA_PAU(ch)) = 0;
	REG32(DMA_IRQ_PEND) = 0x7u << (4 * ch);
	REG32(DMA_IRQ_EN) &= ~(4u << (4 * ch));
	REG8(U_VEND0) = 0;
	if (dcur >= 0)
		ep1_dirty = 1;                            /* the DMA may have left an unarmed partial packet in the FIFO */
	dcur = -1;
}

/* Fill buffer b with the next whole units of the stream (none if fewer than one unit is left). */
static void dma_fill(int b)
{
	u32 n = dma_chunk - dma_chunk % unit;
	if (total) {
		u64 left = total - filled_bytes;
		if (left < n)
			n = (u32)left - (u32)left % unit;
	}
	if (stop_req)
		n = 0;
	dlen[b] = n;
	if (!n)
		return;
	pattern_fill(dbuf[b], n / 4, &ctr);
	filled_bytes += n;
	dready[b] = 1;
}

static void stream_end(void);

/* Returns 1 while the DMA path owns the stream, 0 when PIO should continue (tail, or DMA finished/aborted). */
static int dma_service(void)
{
	u32 ch = USB_DMA_CH;
	if (dcur >= 0) {
		int idma = !(opts & USB_OPT_SYSDMA);
		u32 pend = idma ? (REG32(U_IDMA_INTS) & 1) << 2 : REG32(DMA_IRQ_PEND) >> (4 * ch);
		int busy = idma ? (int)(REG32(U_IDMA_CFG(0)) >> 31) && !(pend & 4) : (int)((REG32(DMA_STA) >> ch) & 1);
		u32 bcnt = dma_left();
		if (busy || bcnt)
			d_seen = 1;
		/* done: idle and (queue-end pending, or the count ran out after it was seen running / 1 ms after the kick) */
		if (!busy && ((pend & 4) || (!bcnt && (d_seen || time_us() - d_kick_us > 1000)))) {
			d_done_us = time_us();
			usb_dma_t[1] += d_done_us - d_kick_us;
			if (d_done_us - d_kick_us > usb_dma_t[3])
				usb_dma_t[3] = d_done_us - d_kick_us;
			if (idma) {
				REG32(U_IDMA_INTS) = 1;
				REG32(U_IDMA_CFG(0)) = 0;
			} else {
				REG32(DMA_IRQ_PEND) = 0x7u << (4 * ch);
				REG32(DMA_EN(ch)) = 0;
			}
			REG8(U_VEND0) = 0;                    /* CPU owns the FIFOs again between chunks */
			done_bytes += dlen[dcur];
			st.stream_units += dlen[dcur] / unit;
			st.dma_chunks++;
			dready[dcur] = 0;
			dcur = -1;
			last_full = 1;                        /* chunks are whole 512-byte packets */
			t_last = time_ticks();
		} else {
			u32 bc = dma_left(), now = time_us();
			u16 csr;
			usb_dma_t[4]++;
			usb_dma_t[5] += bc & 0x1ffffff;
			if (d_polls++ == 0)
				usb_dma_t[7] += bc & 0x1ffffff;
			idx(1);
			csr = REG16(U_TXCSR);
			if (bc != d_last_bcnt || (csr & TX_TXPKTRDY)) {   /* progress, or the host is not reading: not a DMA fault */
				d_last_bcnt = bc;
				d_last_us = now;
			} else if (now - d_last_us > DMA_TIMEOUT_US) {
				dma_stop_hw();                    /* sets ep1_dirty: ep1_tx_misc() flushes once EP1 is idle */
				dma_ep_mode(0);
				dma_on = 0;
				st.dma_timeouts++;
				st.stream_err = 2;
				stream_end();
				return 1;
			}
			if (!dready[dnext] && dnext != dcur)
				dma_fill(dnext);                  /* CPU fills the other buffer while the DMA runs */
			return 1;
		}
	}
	/* idle: start the next prepared buffer */
	if (stop_req) {
		dready[0] = dready[1] = 0;
		dma_ep_mode(0);
		dma_on = 0;
		return 0;
	}
	if (!dready[dnext])
		dma_fill(dnext);
	if (dready[dnext]) {
		int b = dnext;
		dnext ^= 1;
		dma_kick(b);
		if (!dready[dnext])
			dma_fill(dnext);
		return 1;
	}
	/* nothing more for the DMA: back to PIO for the tail (or the end) */
	dma_ep_mode(0);
	dma_on = 0;
	return 0;
}

/* ---------------- stream ---------------- */
static void stream_end(void)
{
	if (dma_on) {
		dma_stop_hw();
		dma_ep_mode(0);
		dma_on = 0;
	}
	streaming = 0;
	stop_req = 0;
	st.streaming = 0;
	st.stream_bytes = done_bytes;
	st.stream_ticks = t_first ? t_last - t_first : 0;
	if (last_full)
		zlp_pending = 1;
}

void usb_stream_start(u64 total_bytes)
{
	if (!inited)
		return;
	if (streaming)
		stream_end();
	if (zlp_pending || ep1_dirty) {               /* previous transfer's ZLP / FIFO flush first (ep1_tx_misc) */
		start_pending = 1;
		start_total = total_bytes;
		return;
	}
	start_pending = 0;
	total = total_bytes;
	done_bytes = filled_bytes = 0;
	ctr = 0;
	t_first = t_last = 0;
	last_full = 0;
	zlp_pending = 0;
	stop_req = 0;
	st.stream_units = 0;
	st.busy_polls = 0;
	st.stream_err = 0;
	st.stream_total = total;
	st.stream_bytes = 0;
	dready[0] = dready[1] = 0;
	dcur = -1;
	dnext = 0;
	dma_on = 0;
	streaming = 1;
	st.streaming = 1;
	if ((opts & USB_OPT_DMA) && st.hs && st.configured) {
		dma_hw_on();
		dma_ep_mode(1);
		dma_on = 1;
	}
}

void usb_stream_stop(void)
{
	if (!streaming)
		return;
	stream_end();                                 /* also during DMA: channel stopped now, FIFO flushed later */
}

/* Commit a loaded FIFO unit of n bytes. */
static void tx_commit(u32 n)
{
	if ((opts & USB_OPT_AUTOSET) && n == unit) {
		u16 c;
		delay_us(1);
		c = REG16(U_TXCSR);
		if (!(tx_dpb)) {
			/* single buffer: after AutoSet TxPktRdy stays 1 for >= 8.5 us (one HS packet on the wire) */
			if (!(c & TX_TXPKTRDY)) {
				REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC | TX_TXPKTRDY);
				st.autoset_miss++;
			}
		} else if (!(c & (TX_TXPKTRDY | TX_FIFONOTEMPTY))) {
			/* double buffer: the state is ambiguous (the other half may just have gone out), so never arm by hand —
			 * that could send a ZLP mid-stream; only count. A real miss shows up as counter errors on the PC. */
			st.autoset_miss++;
		}
	} else {
		REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC | TX_TXPKTRDY);
	}
	last_full = (n % mps) == 0 && n != 0;
}

/* One PIO stream unit. Index 1 selected, TX slot free. */
static void stream_load_pio(void)
{
	u32 n = unit, nw, tail;
	volatile u32 *f = (volatile u32 *)U_FIFO(1);
	if (total && total - done_bytes < n)
		n = (u32)(total - done_bytes);
	nw = n >> 2;
	tail = n & 3;
	if (!t_first)
		t_first = time_ticks();
	if (opts & USB_OPT_SRC_BUF) {
		pattern_fill(stage, nw + (tail ? 1 : 0), &ctr);
		fifo_words(stage, nw);
		if (tail)
			fifo_wr(1, (const u8 *)&stage[nw], tail);
	} else {
		ctr = fifo_gen(f, ctr, nw);
		if (tail) {
			u32 w = ctr++;
			fifo_wr(1, (const u8 *)&w, tail);
		}
	}
	tx_commit(n);
	done_bytes += n;
	filled_bytes = done_bytes;
	st.stream_units++;
	t_last = time_ticks();
}

static void stream_service(u32 t0)
{
	if (dma_on) {
		if (dma_service())
			return;
		if (stop_req || (total && done_bytes >= total)) {
			stream_end();
			return;
		}
	}
	idx(1);
	for (;;) {
		u16 csr;
		if (stop_req || (total && done_bytes >= total)) {
			stream_end();
			return;
		}
		csr = REG16(U_TXCSR);
		if (csr & TX_TXPKTRDY) {
			st.busy_polls++;
			if (time_us() - t0 >= poll_budget || (REG8(U_INTRUSB) & (IU_RESET | IU_SUSPEND)))
				return;
			continue;
		}
		stream_load_pio();
		if (time_us() - t0 >= poll_budget)
			return;
	}
}

/* ---------------- status reply / FIFO probe ---------------- */
static void queue_stat(void)
{
	static struct usb_stat_reply r;
	r.magic = USB_STAT_MAGIC;
	r.version = 1;
	r.opts = opts;
	r.flags = m_eff | (u32)st.hs << 8 | (u32)st.configured << 9 | (u32)streaming << 10 | st.stream_err << 12;
	r.bytes_lo = (u32)st.stream_bytes;
	r.bytes_hi = (u32)(st.stream_bytes >> 32);
	r.units = st.stream_units;
	r.busy_polls = st.busy_polls;
	r.ticks_lo = (u32)st.stream_ticks;
	r.ticks_hi = (u32)(st.stream_ticks >> 32);
	r.dma_chunks = st.dma_chunks;
	r.dma_timeouts = st.dma_timeouts;
	r.bus_resets = st.bus_resets;
	r.suspends = st.suspends;
	r.setups = st.setups;
	r.ep0_stalls = st.ep0_stalls;
	r.rx_packets = st.rx_packets;
	r.rx_bytes = st.rx_bytes;
	r.cmds = st.cmds;
	r.bad_cmds = st.bad_cmds;
	r.fifo_ram = fifo_ram;
	r.fifo_probe = st.fifo_probe;
	r.txfifo = st.txfifo;
	r.iscr = REG32(U_ISCR);
	r.otgctl_before = st.otgctl_before;
	r.devctl = REG8(U_DEVCTL);
	r.power = REG8(U_POWER);
	r.tx_ring_bytes = st.tx_ring_bytes;
	r.total_lo = (u32)st.stream_total;
	r.total_hi = (u32)(st.stream_total >> 32);
	r.rx_nak_full = st.rx_nak_full;
	r.poll_budget = poll_budget;
	r.autoset_miss = st.autoset_miss;
	r.fifo_probe_raw[0] = st.fifo_probe_raw[0];
	r.fifo_probe_raw[1] = st.fifo_probe_raw[1];
	r.fifo_probe_raw[2] = st.fifo_probe_raw[2];
	if (ring_free(&txr) >= sizeof(r)) {
		ring_put(&txr, &r, sizeof(r));            /* 144 bytes < 512: ends the host's transfer by itself */
		stat_pending = 0;
	}
}

/* Host-assisted probe ('FPRB'): EP1 TX FIFO at off1 gets 0xAA000000|i, EP2 TX FIFO at off2 gets 0xBB000000|i
 * (EP2 is never armed), then EP1 sends its 512 bytes. Reply all-AA: no aliasing; all-BB: off2 overwrote off1. */
static void fprb_run(void)
{
	volatile u32 *f1 = (volatile u32 *)U_FIFO(1), *f2 = (volatile u32 *)U_FIFO(2);
	u32 i;
	idx(2);
	REG8(U_TXFIFOSZ) = 6;
	REG16(U_TXFIFOADD) = (u16)(fprb_off2 >> 3);
	REG16(U_TXCSR) = TX_MODE;
	idx(1);
	REG16(U_TXMAXP) = 512;
	REG8(U_TXFIFOSZ) = 6;
	REG16(U_TXFIFOADD) = (u16)(fprb_off1 >> 3);
	for (i = 0; i < 128; i++)
		*f1 = 0xAA000000u | i;
	idx(2);
	for (i = 0; i < 128; i++)
		*f2 = 0xBB000000u | i;
	idx(1);
	REG16(U_TXCSR) = (u16)(TX_MODE | TX_WZC | TX_TXPKTRDY);
	last_full = 0;                                /* the host reads exactly 512 bytes */
	fprb_restore = 1;
}

/* CPU-only probe (USB_INIT_FIFO_PROBE): does reading an RX FIFO return what was written into a TX FIFO at the same
 * RAM address, and does an address 4 K / 8 K higher alias? Run between core resets, before the PHY is set up. */
static void core_reset(void)
{
	REG32(CCU_BUS_RST0) &= ~(1u << 24);
	delay_us(10);
	REG32(CCU_BUS_RST0) |= 1u << 24;
	delay_us(10);
}

static void probe_ep_fifo(u32 ep, int tx, u32 addr)
{
	idx(ep);
	if (tx) {
		REG8(U_TXFIFOSZ) = 6;
		REG16(U_TXFIFOADD) = (u16)(addr >> 3);
		REG16(U_TXCSR) = TX_MODE;
	} else {
		REG8(U_RXFIFOSZ) = 6;
		REG16(U_RXFIFOADD) = (u16)(addr >> 3);
	}
}

/* returns bit0: lo reads A, bit1: lo reads B, bit2: hi reads B; raw first words in r0, r1 */
static u32 probe_pass(u32 lo, u32 hi, u32 *r0, u32 *r1)
{
	volatile u32 *f;
	u32 i, a = 0, b = 0, hb = 0, v;
	core_reset();
	probe_ep_fifo(1, 1, lo);
	f = (volatile u32 *)U_FIFO(1);
	for (i = 0; i < 128; i++)
		*f = 0xA1000000u | i;
	probe_ep_fifo(2, 1, hi);
	f = (volatile u32 *)U_FIFO(2);
	for (i = 0; i < 128; i++)
		*f = 0xB2000000u | i;
	probe_ep_fifo(3, 0, lo);
	f = (volatile u32 *)U_FIFO(3);
	for (i = 0; i < 128; i++) {
		v = *f;
		if (!i)
			*r0 = v;
		a += v == (0xA1000000u | i);
		b += v == (0xB2000000u | i);
	}
	probe_ep_fifo(4, 0, hi);
	f = (volatile u32 *)U_FIFO(4);
	for (i = 0; i < 128; i++) {
		v = *f;
		if (!i)
			*r1 = v;
		hb += v == (0xB2000000u | i);
	}
	idx(0);
	return (a == 128) | (b == 128) << 1 | (hb == 128) << 2;
}

/* Result codes: 1 read-back of FIFO RAM does not work (method unusable), 2 4 KB (wraps at 4 K), 3 4 KB (nothing above),
 * 4 8 KB (wraps at 8 K), 5 8 KB (nothing above), 6 >= 16 KB. */
static void fifo_probe_cpu(void)
{
	u32 r0, r1, p;
	p = probe_pass(0x200, 0x600, &r0, &r1);
	if (p != 5) {
		st.fifo_probe = 1;
		st.fifo_probe_raw[0] = r0;
		st.fifo_probe_raw[1] = r1;
		core_reset();
		return;
	}
	p = probe_pass(0x200, 0x1200, &st.fifo_probe_raw[0], &st.fifo_probe_raw[1]);
	if (p & 2)
		st.fifo_probe = 2;
	else if (!(p & 4))
		st.fifo_probe = 3;
	else {
		p = probe_pass(0x200, 0x2200, &st.fifo_probe_raw[2], &st.fifo_probe_raw[3]);
		st.fifo_probe = (p & 2) ? 4 : !(p & 4) ? 5 : 6;
	}
	core_reset();
}

/* Debug log for MEM_READ (symbol usb_dbg): {time_us, kind, a, b} × 128, usb_dbg_n = entries written.
 * kind: 1 bus reset, 2 suspend, 3 resume, 4 SETUP (a = bytes 0..3, b = 4..7), 5 STALL, 6 IN data packet (a = len, b = left),
 * 7 SETUP with count != 8 (a = count), 8 disconnect, 9 FADDR written (a = address) */
u32 usb_dbg[128][4], usb_dbg_n;
static void dbg(u32 kind, u32 a, u32 b)
{
	u32 *e = usb_dbg[usb_dbg_n++ & 127];
	e[0] = time_us(); e[1] = kind; e[2] = a; e[3] = b;
}

/* ---------------- EP0 ---------------- */
static void ep0_stall(void)
{
	dbg(5, REG16(U_CSR0), 0);
	REG16(U_CSR0) = C0_SVDRXPKTRDY | C0_SENDSTALL;
	st.ep0_stalls++;
}

static void ep0_tx_next(void)
{
	u32 n = ep0_left > 64 ? 64 : ep0_left;
	dbg(6, n, ep0_left - n);
	fifo_wr(0, ep0_ptr, n);
	ep0_ptr += n;
	ep0_left -= n;
	if (ep0_left == 0 && (n < 64 || !ep0_zlp)) {
		REG16(U_CSR0) = C0_TXPKTRDY | C0_DATAEND;
		ep0_state = EP0_IDLE;
	} else {
		if (ep0_left == 0)
			ep0_zlp = 0;                          /* next round sends the ZLP (n = 0 < 64) */
		REG16(U_CSR0) = C0_TXPKTRDY;
		ep0_state = EP0_IN;
	}
}

static void ep_halt(u32 ep, int on)
{
	idx(1);
	if (ep == 0x81) {
		u16 c = REG16(U_TXCSR) & ~(TX_TXPKTRDY | TX_FLUSHFIFO | TX_SENTSTALL | TX_SENDSTALL);
		REG16(U_TXCSR) = (u16)(on ? (c | TX_SENDSTALL) : (c | TX_CLRDATATOG));
		halted_in = on;
	} else if (ep == 0x82 || ep == 0x02) {          /* control channel: only the data toggle (halt not kept) */
		idx(2);
		if (ep == 0x82)
			REG16(U_TXCSR) = (u16)(TX_MODE | TX_WZC | (on ? TX_SENDSTALL : TX_CLRDATATOG));
		else
			REG16(U_RXCSR) = (u16)(RX_WZC | (on ? RX_SENDSTALL : RX_CLRDATATOG));
	} else if (ep == 0x01) {
		u16 c = REG16(U_RXCSR) & ~(RX_RXPKTRDY | RX_FLUSHFIFO | RX_SENTSTALL | RX_SENDSTALL);
		REG16(U_RXCSR) = (u16)(on ? (c | RX_SENDSTALL) : (c | RX_CLRDATATOG));
		halted_out = on;
	}
	idx(0);
}

static void bus_reset_state(void);
static void ep2_config(void);
static void job_reset(void);

static void ep0_setup(const u8 *s)
{
	u8 rt = s[0], rq = s[1];
	u16 wv = s[2] | s[3] << 8, wi = s[4] | s[5] << 8, wl = s[6] | s[7] << 8;
	const u8 *data = 0;
	u32 len = 0;
	int ok = 0;

	st.setups++;
	st.hs = (REG8(U_POWER) & PW_HSMODE) != 0;     /* speed is settled once the host talks to EP0 */
	if ((rt & 0x60) == 0) {
		u8 rcpt = rt & 0x1f;
		switch (rq) {
		case 0:                                   /* GET_STATUS */
			ep0_buf[0] = ep0_buf[1] = 0;
			if (rcpt == 2)
				ep0_buf[0] = (u8)(((wi & 0xff) == 0x81 && halted_in) || ((wi & 0xff) == 0x01 && halted_out));
			data = ep0_buf;
			len = 2;
			ok = rcpt != 2 || (wi & 0x7f) <= 2;   /* EP 0, 1 and 2 (both directions) exist; others stall */
			break;
		case 1:                                   /* CLEAR_FEATURE */
		case 3:                                   /* SET_FEATURE */
			if (rcpt == 2 && wv == 0 && (wi & 0x7f) <= 2) {
				ep_halt(wi & 0xff, rq == 3);      /* EP0: nothing to do */
				ok = 1;
			} else if (rcpt == 0 && wv == 1) {
				ok = 1;                           /* remote wakeup: accepted, never used */
			}
			break;                                /* TEST_MODE: not supported (no TESTMODE register on sunxi) */
		case 5:                                   /* SET_ADDRESS */
			addr_new = wv & 0x7f;
			if (init_flags_saved & USB_INIT_LATE_FADDR) {
				addr_pending = 1;                 /* Linux/TinyUSB way: FADDR after the status stage */
				addr_t = time_us();
			} else {
				/* stock FUN_4006d2a0 (dpos_named.c:64140-64147): delay_ms(1), FADDR, then CSR0 = 0x48.
				 * The core keeps answering address 0 until the status stage is over. */
				delay_us(1000);
				idx(0);
				REG8(U_FADDR) = addr_new;
				dbg(9, addr_new, 0);
			}
			ok = 1;
			break;
		case 6: {                                 /* GET_DESCRIPTOR */
			u8 type = wv >> 8, di = wv & 0xff;
			if (type == 1) {
				data = dev_desc;
				len = 18;
			} else if ((type == 6 || type == 7) && (init_flags_saved & USB_INIT_FS_ONLY)) {
				len = 0;                          /* full-speed-only device: no qualifier / other-speed (STALL) */
			} else if (type == 2 || type == 7) {
				u32 m = st.hs ? 512 : 64;
				if (type == 7)
					m = st.hs ? 64 : 512;
				len = build_cfg(ep0_buf, m, type);
				data = ep0_buf;
			} else if (type == 6) {
				data = qual_desc;
				len = 10;
			} else if (type == 3) {
				if (di == 0) {
					ep0_buf[0] = 4; ep0_buf[1] = 3; ep0_buf[2] = 0x09; ep0_buf[3] = 0x04;
					len = 4;
				} else if (di <= 3) {
					len = build_str(ep0_buf, di == 3 ? serial : strs[di - 1]);
				}
				data = ep0_buf;
			}
			ok = len != 0;
			break;
		}
		case 8:                                   /* GET_CONFIGURATION */
			ep0_buf[0] = (u8)st.configured;
			data = ep0_buf;
			len = 1;
			ok = 1;
			break;
		case 9:                                   /* SET_CONFIGURATION */
			if (wv == 0) {
				if (streaming)
					stream_end();
				st.configured = 0;
				ok = 1;
			} else if (wv == 1) {
				if (streaming)
					stream_end();
				halted_in = halted_out = 0;
				ep1_config(1);
				ep2_config();
				st.configured = 1;
				ok = 1;
			}
			break;
		case 10:                                  /* GET_INTERFACE */
			ep0_buf[0] = 0;
			data = ep0_buf;
			len = 1;
			ok = st.configured;
			break;
		case 11:                                  /* SET_INTERFACE: only alt 0; resets the data toggles */
			if (wv == 0 && wi == 0 && st.configured) {
				ep_halt(0x81, 0);
				ep_halt(0x01, 0);
				ok = 1;
			}
			break;
		}
	}
	idx(0);                                       /* SET_CONFIGURATION / halts may have selected EP1 */
	if (!ok || ((rt & 0x80) == 0 && wl != 0) || ((rt & 0x80) && !data)) {
		ep0_stall();                              /* class/vendor requests, OUT data stages: none supported */
		ep0_state = EP0_IDLE;
		addr_pending = 0;
		return;
	}
	if ((rt & 0x80) && wl) {
		u32 t0;
		if (len > wl)
			len = wl;
		ep0_ptr = data;
		ep0_left = len;
		ep0_zlp = len < wl && (len % 64) == 0;
		REG16(U_CSR0) = C0_SVDRXPKTRDY;
		t0 = time_us();                           /* Linux waits for RxPktRdy to drop before loading; bounded */
		while ((REG16(U_CSR0) & C0_RXPKTRDY) && time_us() - t0 < 50)
			;
		ep0_tx_next();
	} else {
		REG16(U_CSR0) = C0_SVDRXPKTRDY | C0_DATAEND;
		ep0_state = EP0_IDLE;
	}
}

static void ep0_service(u16 itx)
{
	u16 csr;
	idx(0);
	if (addr_pending && ((itx & 1) || time_us() - addr_t > 3000)) {   /* EP0 event after SET_ADDRESS was answered =
	                                                                      status stage done; 3 ms fallback */
		REG8(U_FADDR) = addr_new;
		addr_pending = 0;
	}
	csr = REG16(U_CSR0);
	if (csr & C0_SENTSTALL) {
		REG16(U_CSR0) = 0;                        /* clears SentStall (and SendStall) */
		ep0_state = EP0_IDLE;
		csr = REG16(U_CSR0);
	}
	if (csr & C0_SETUPEND) {
		REG16(U_CSR0) = C0_SVDSETUPEND;
		ep0_state = EP0_IDLE;
		csr = REG16(U_CSR0);
	}
	if (csr & C0_RXPKTRDY) {
		u8 s[8];
		u32 cnt = REG16(U_COUNT0) & 0x7f;
		if (addr_pending) {                       /* the next SETUP arrived: the status stage must be over */
			REG8(U_FADDR) = addr_new;
			addr_pending = 0;
		}
		if (cnt != 8) {
			dbg(7, cnt, csr);
			fifo_rd(0, s, cnt > 8 ? 8 : cnt);
			ep0_stall();
			ep0_state = EP0_IDLE;
			return;
		}
		fifo_rd(0, s, 8);
		dbg(4, s[0] | s[1] << 8 | s[2] << 16 | (u32)s[3] << 24, s[4] | s[5] << 8 | s[6] << 16 | (u32)s[7] << 24);
		REG16(U_INTRTX) = 1;                      /* drop this SETUP's own EP0 flag: the next one must be the status stage */
		ep0_state = EP0_IDLE;
		ep0_setup(s);
		return;
	}
	if (ep0_state == EP0_IN && !(csr & C0_TXPKTRDY))
		ep0_tx_next();
}

/* ---------------- EP1 IN data jobs: protocol-v2 stream blocks through the inner DMA (docs/50, 2026-11-08) ----------------
 * usb_data_send() queues a memory region (whole 512-byte packets) or a ZLP (len 0); usb_poll() runs one inner-DMA job at a time
 * straight from that memory. Not mixed with the test pattern stream (STRT) or usb_tx(). */
#define JOBS USB_DATA_JOBS
/* hp: a 32-byte header written to p right before the job starts (usb_data_send_hp): the bytes there belong to the job before,
 * which has been read in full by then (one job at a time) */
static struct { const void *p; u32 len, hp; u32 h[8]; } job[JOBS];
/* P-9 Ts14: the handler (usb_isr) ends a job and starts the next one, so the main-loop side changes the queue, the counters and
 * acct only under irq_lock (a few dozen instructions; the short-job wait below runs outside it). The handler never touches
 * U_INDEX, TXCSR or the FIFO: a ZLP and the switch of EP1 to/from DMA (job_dma) stay with the main loop. */
static volatile u32 job_head, job_tail, job_on, job_dma;
static volatile u32 job_queued, job_done;        /* monotonic job counters (tickets), not reset by job_reset */
static volatile u32 job_t_prog;                  /* time_ms of the last progress (a job done, or a send to an empty queue) */
#define IRQ_USB 103u                             /* GIC id of the USB OTG controller (hw.h; stock firmware FUN_4006b6a4) */
static u32 irq_have;                             /* the line exists (GICD_TYPER) and usb_isr is registered */
static u32 irq_armed;                            /* line enabled and CPU IRQs asked for (main loop only) */
static volatile u32 irq_parked;                  /* the handler turned the line off: a cause it does not serve was pending */
static volatile u32 irq_n, irq_jobs, irq_parks;  /* handler entries, jobs it started, parks (diagnostics) */
/* DMA idle while jobs wait (r1: 768-line CSI at 38.5 MB/s): from a job's end (or its queueing into an idle queue) to the
 * start of the next one — time the queue was not serviced (the CPU busy elsewhere) */
/* (the sums and times of both counters: struct usb_job_acct, usb_musb.h; T-022 — one place, reset at STREAM_OPEN) */
static struct usb_job_acct acct;
u32 usb_data_idle_us(void)
{
	u32 s = irq_lock();
	u32 v = (u32)(acct.idle / 24u);
	irq_unlock(s);
	return v;
}
/* T-005 (r3): the part the counter above cannot see — a job ends while the CPU is elsewhere, the next one starts at the next
 * service. Estimated per job from its last look (time, bytes left) and its own rate so far; idle = noticed − end (only when
 * another job was waiting). T-005b: a job never looked at (or one with nothing moved yet) ends by the rate of the last job
 * measured, never faster than 47.2 MB/s (usb_job_end_est, usb_musb.h); a short job whose end the start wait saw ends there.
 * Before, such a job counted its whole length as idle (review SEC-T-005 № 1). T-005c: the look this loop makes right after
 * starting a big job (BC may already be down by the FIFO prefetch) gives no rate of its own (review SEC-T-005b № 1).
 * P-9 Ts14: a job the handler ends is noticed within the interrupt latency, so [37] stays near 0 then. */
u32 usb_data_late_us(void)
{
	u32 s = irq_lock();
	u32 v = (u32)(acct.late / 24u);
	irq_unlock(s);
	return v;
}
/* T-016 (r3: [37] ~16.28 s in every stream of a session): the sums ran from boot */
void usb_data_est_reset(void)
{
	u32 s = irq_lock();
	usb_acct_reset(&acct);
	irq_unlock(s);
}
u32 usb_data_irq_jobs(void) { return irq_jobs; }
u32 usb_data_irq_n(void) { return irq_n; }
u32 usb_data_irq_parks(void) { return irq_parks; }
/* T-022: the A/B switches (usb_musb.h USB_TUNE_*); 0 = r3 */
static u32 tune;
u32 usb_tune_get(void) { return tune; }
void usb_tune_set(u32 mask, u32 value) { tune = (tune & ~(mask & USB_TUNE_MASK)) | (value & mask & USB_TUNE_MASK); }

u32 usb_data_space(void) { return JOBS - (job_head - job_tail); }
int usb_data_idle(void)
{
	u32 s = irq_lock();
	int v = job_head == job_tail && !job_on;
	irq_unlock(s);
	return v;
}
u32 usb_data_queued(void) { return job_queued; }
u32 usb_data_done(void) { return job_done; }

/* clean = 0: the caller guarantees no dirty cache line over [p, p+len) (memory a device wrote, then only read by the CPU) */
static int data_send(const void *p, u32 len, int clean, const void *hdr)
{
	u32 s;
	if (!st.configured || streaming || !usb_data_space() || (len & 511) || len > IDMA_MAX_BC)
		return 0;
	if (hdr && (len < 32 || !usb_hp_addr_ok((u32)p)))   /* the header: 32-aligned, inside the capture buffer only */
		return 0;
	if (len && clean)
		dcache_clean(p, len);
	s = irq_lock();
	if (job_head == job_tail && !job_on) {
		job_t_prog = time_ms();
		usb_acct_queued_idle(&acct, time_ticks());
	}
	job[job_head % JOBS].p = p;
	job[job_head % JOBS].len = len;
	job[job_head % JOBS].hp = hdr != 0;
	if (hdr)
		memcpy(job[job_head % JOBS].h, hdr, 32);
	job_head++;                                  /* last: the handler sees the job only complete */
	job_queued++;
	irq_unlock(s);
	return 1;
}

int usb_data_send(const void *p, u32 len) { return data_send(p, len, 1, 0); }
int usb_data_send_nc(const void *p, u32 len) { return data_send(p, len, 0, 0); }
int usb_data_send_hp(void *p, u32 len, const void *hdr32) { return hdr32 ? data_send(p, len, 0, hdr32) : 0; }

/* Bytes the running job has still to move into the FIFO; 0 = no job running (or it has just ended, not yet serviced). */
u32 usb_data_left(void)
{
	u32 s = irq_lock(), v = 0;
	if (job_on && !(REG32(U_IDMA_INTS) & 1) && (REG32(U_IDMA_CFG(0)) >> 31))
		v = REG32(U_IDMA_BC(0)) & 0x3FFFFu;
	irq_unlock(s);
	return v;
}

static int job_moving(void) { return !(REG32(U_IDMA_INTS) & 1) && (REG32(U_IDMA_CFG(0)) >> 31); }

/* the running job is done (its DMA end seen): book it. Under irq_lock or in the handler (isr = 1: the end is now, within the
 * interrupt latency — a look with nothing left, so [37] adds nothing and the rate is the job's own, start to end). */
static void job_end(int isr)
{
	u64 now = time_ticks();
	u32 len = job[job_tail % JOBS].len;
	if (isr)
		usb_acct_look(&acct, now, 0);
	REG32(U_IDMA_INTS) = 1;
	REG32(U_IDMA_CFG(0)) = 0;
	st.data_tx_bytes += len;
	job_on = 0;
	job_tail++;
	job_done++;
	usb_acct_end(&acct, now, len, job_head != job_tail);   /* [37] estimate, the next job waits from now */
	job_t_prog = time_ms();
}

/* start the job at the tail (not a ZLP; EP1 already in DMA mode). Under irq_lock or in the handler. */
static void job_start(void)
{
	u32 k = job_tail % JOBS;
	if (job[k].hp) {                             /* header in place: the job before (which carried these bytes) is done */
		memcpy((void *)job[k].p, job[k].h, 32);
		dcache_clean(job[k].p, 32);              /* the whole line goes back: its other half is unchanged frame data */
	}
	REG32(U_IDMA_CFG(0)) = 0;
	REG32(U_IDMA_INTS) = 1;
	REG32(U_IDMA_INTE) |= 1;                     /* the end raises the USB line (usb_isr) when it is armed */
	REG8(U_VEND0) = 0x01;
	REG32(U_IDMA_ADDR(0)) = USB_PHYS(job[k].p);
	REG32(U_IDMA_BC(0)) = job[k].len;
	REG32(U_IDMA_CFG(0)) = (mps << 16) | 1u;
	REG32(U_IDMA_CFG(0)) = (1u << 31) | (mps << 16) | 1u;
	job_on = 1;
	usb_acct_start(&acct, time_ticks());
}

/* One pass of the main-loop side, under irq_lock. live: the handler will start the next job by itself (line armed, CPU IRQs
 * open). Returns 1 when a short job was just started and should be waited for (outside the lock: job_service). */
static int job_step(int live)
{
	for (;;) {
		if (job_on) {
			if (job_moving()) {
				if (!(tune & USB_TUNE_NO_LOOK))   /* still moving: remember when and how much was left (late estimate) */
					usb_acct_look(&acct, time_ticks(), REG32(U_IDMA_BC(0)) & 0x3FFFFu);
				return 0;
			}
			job_end(0);
		}
		if (job_head == job_tail)
			return 0;
		if (!job[job_tail % JOBS].len) {          /* ZLP: by the CPU once everything before it has left */
			idx(1);
			if (REG16(U_TXCSR) & (TX_TXPKTRDY | TX_FIFONOTEMPTY))
				return 0;
			if (job_dma) {
				dma_ep_mode(0);
				job_dma = 0;
			}
			idx(1);
			REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC | TX_TXPKTRDY);
			job_tail++;
			job_done++;
			job_t_prog = time_ms();
			continue;
		}
		if (!job_dma) {
			dma_ep_mode(1);
			job_dma = 1;
		}
		job_start();
		/* T-005: a short job (a kind-3 block, a mark, a head) is done in ~10 µs; leaving now would start the next job only
		 * at the next service — one pass of the app loop later (r2e: 768-line CSI 44.47 MB/s). Wait for it (job_service).
		 * P-9 Ts14: not when the handler is live — its end starts the next one anyway. */
		if (job[job_tail % JOBS].len <= USB_SHORT_JOB && !(tune & USB_TUNE_NO_SHORT) && !live)
			return 1;
	}
}

static void job_service(void)
{
	for (;;) {
		u32 s = irq_lock(), tk;
		int spin = job_step(irq_armed && !irq_parked && !(s & IRQ_LOCK_WAS_MASKED));
		u64 t0 = acct.t_start;
		tk = job_done;
		irq_unlock(s);
		if (!spin)
			return;
		/* the short job's wait: outside the lock (the CSI ring's handler is not held up); the handler may end it meanwhile */
		while (job_done == tk && job_on && job_moving() && time_ticks() - t0 < 24u * USB_SHORT_SPIN_US)
			;
		s = irq_lock();
		if (job_done == tk && job_on)             /* a look: done by now (left 0), or still moving after the wait */
			usb_acct_look(&acct, time_ticks(), job_moving() ? REG32(U_IDMA_BC(0)) & 0x3FFFFu : 0);
		irq_unlock(s);
	}
}

/* P-9 Ts14: the USB interrupt. Serves only the inner-DMA end of a running data job: books it and starts the next job unless that
 * is a ZLP (TXCSR: main loop) or the bus is going (reset / suspend / disconnect latched: usb_events handles them, the queue is
 * then dropped by bus_reset_state / the stream's gone check). Any other cause (EP0, bus event) is not cleared here (the main
 * loop polls those flags): the line is parked (off) until usb_poll has taken them — one entry per cause, never a storm. */
static void usb_isr(void)
{
	irq_n++;
	if ((REG32(U_IDMA_INTS) & 1) && inited && st.configured && !st.suspended && !streaming && !halted_in && job_on &&
	    job_dma) {
		job_end(1);
		if (job_head != job_tail && job[job_tail % JOBS].len &&
		    !(REG8(U_INTRUSB) & (IU_RESET | IU_SUSPEND | IU_DISCON))) {
			job_start();
			irq_jobs++;
		}
		return;
	}
	irq_disable(IRQ_USB);
	irq_parked = 1;
	irq_parks++;
}

/* Main loop (usb_poll; usb_data_service with unpark = 0): the line on while jobs wait and the handler may serve them, off
 * otherwise. Never inside irq_lock (irq_cpu_use opens CPU IRQs). unpark: the bus flags were just taken (usb_events). */
static void usb_irq_update(int unpark)
{
	int want;
	if (!irq_have)
		return;
	want = inited && st.configured && !st.suspended && !streaming && !halted_in && !usb_data_idle();
	if (want) {
		if (irq_parked && !unpark)
			return;
		irq_parked = 0;
		if (!irq_armed || !irq_cpu_is_open()) {  /* (csi_irq_detach closes CPU IRQs for everyone) */
			irq_armed = 1;
			irq_cpu_use(IRQ_USER_USB, 1);
		}
		irq_enable(IRQ_USB);
	} else if (irq_armed || irq_parked) {
		irq_disable(IRQ_USB);
		irq_parked = 0;
		irq_armed = 0;
		irq_cpu_use(IRQ_USER_USB, 0);
	}
}

/* For producers that fill the queue in a loop (stream.c usb_step): keep the DMA going between blocks. */
void usb_data_service(void)
{
	if (inited && st.configured && !st.suspended && !streaming && !halted_in)
		job_service();
	usb_irq_update(0);
}

static void job_reset(void);

/* ms without progress while jobs wait (the PC stopped reading EP1); 0 when idle */
u32 usb_data_stall_ms(void)
{
	return usb_data_idle() ? 0 : time_ms() - job_t_prog;
}

void usb_data_drop(void)
{
	job_reset();
}

/* The PC stopped reading EP1: jobs wait and nothing moves for USB_DATA_STALL_MS → drop them (their memory is free again).
 * For every user of memory that zero-copy jobs may still read: STREAM_OPEN, FRAME_ARM/CAPTURE, DEEP_START. 1 = dropped. */
static u32 data_drops;
u32 usb_data_drops(void) { return data_drops; }
int usb_data_unstick(void)
{
	if (usb_data_idle() || usb_data_stall_ms() < USB_DATA_STALL_MS)
		return 0;
	job_reset();
	data_drops++;
	return 1;
}

static void job_reset(void)
{
	u32 s = irq_lock();
	if (job_on) {
		REG32(U_IDMA_CFG(0)) = 0;
		REG32(U_IDMA_INTS) = 1;
		ep1_dirty = 1;
	}
	if (job_dma)
		dma_ep_mode(0);
	job_head = job_tail = job_on = job_dma = 0;
	job_done = job_queued;                       /* dropped jobs count as done: their memory is free again */
	irq_unlock(s);
}

/* ---------------- EP2: control channel (docs/50 "Channels": control and data on separate endpoints) ----------------
 * OUT 0x02: request bytes into ctl_rxr (the protocol parser takes them with usb_ctl_rx); a packet stays in the FIFO (NAK) while
 * the ring is full. IN 0x82: one frame at a time (usb_ctl_send), 512-byte packets, ZLP after a full last packet. */
#define CTLRING_SZ 8192u
static u8 ctl_rx_b[CTLRING_SZ] __attribute__((aligned(4)));
static struct ring ctl_rxr = { ctl_rx_b, CTLRING_SZ, 0, 0 };
static u32 ctl_stage[512 / 4];
static const u8 *ctl_tx_p;
static u32 ctl_tx_left, ctl_tx_zlp, ctl_tx_on;

static void ep2_config(void)
{
	u16 c;
	idx(2);
	REG16(U_TXMAXP) = (u16)mps;
	REG8(U_TXFIFOSZ) = 6;                         /* 512, single */
	REG16(U_TXFIFOADD) = FIFO_EP2_TX >> 3;
	c = REG16(U_TXCSR);
	REG16(U_TXCSR) = (u16)(TX_MODE | TX_CLRDATATOG | ((c & TX_FIFONOTEMPTY) ? TX_FLUSHFIFO : 0));
	REG16(U_RXMAXP) = (u16)mps;
	REG8(U_RXFIFOSZ) = 6;
	REG16(U_RXFIFOADD) = FIFO_EP2_RX >> 3;
	c = REG16(U_RXCSR);
	REG16(U_RXCSR) = (u16)(RX_CLRDATATOG | ((c & RX_RXPKTRDY) ? RX_FLUSHFIFO : 0));
	idx(0);
	ctl_rxr.head = ctl_rxr.tail = 0;
	ctl_tx_left = ctl_tx_zlp = ctl_tx_on = 0;
}

static void ep2_service(void)
{
	u16 csr;
	u32 cnt;
	idx(2);
	csr = REG16(U_RXCSR);
	if (csr & RX_RXPKTRDY) {
		cnt = REG16(U_RXCOUNT) & 0x1fff;
		if (cnt > 512)
			cnt = 512;
		if (ring_free(&ctl_rxr) >= cnt) {
			fifo_rd(2, (u8 *)ctl_stage, cnt);
			ring_put(&ctl_rxr, ctl_stage, cnt);
			idx(2);
			REG16(U_RXCSR) = (u16)(((csr & ~(RX_RXPKTRDY | RX_FLUSHFIFO | RX_CLRDATATOG)) | RX_WZC));
			st.ctl_rx_bytes += cnt;
		}
	}
	idx(2);
	csr = REG16(U_TXCSR);
	if (ctl_tx_on && !(csr & TX_TXPKTRDY)) {
		u32 n = ctl_tx_left > mps ? mps : ctl_tx_left;
		if (n || ctl_tx_zlp) {
			if (n)
				fifo_wr(2, ctl_tx_p, n);
			idx(2);
			REG16(U_TXCSR) = (u16)(TX_MODE | TX_WZC | TX_TXPKTRDY);
			ctl_tx_p += n;
			ctl_tx_left -= n;
			st.ctl_tx_bytes += n;
			if (!n)
				ctl_tx_zlp = 0;               /* the ZLP went out */
			else if (!ctl_tx_left)
				ctl_tx_zlp = n == mps;        /* a full last packet needs a ZLP to end the transfer */
		}
		if (!ctl_tx_left && !ctl_tx_zlp)
			ctl_tx_on = 0;
	}
	idx(0);
}

u32 usb_ctl_rx(void *buf, u32 max) { return ring_get(&ctl_rxr, buf, max); }
int usb_ctl_busy(void) { return ctl_tx_on; }
int usb_ctl_send(const void *p, u32 len)
{
	if (ctl_tx_on || !st.configured)
		return 0;
	ctl_tx_p = p;
	ctl_tx_left = len;
	ctl_tx_zlp = len == 0;
	ctl_tx_on = 1;
	return 1;
}

/* ---------------- EP1 OUT ---------------- */
static void handle_cmd(const u32 *w, u32 cnt)
{
	st.cmds++;
	switch (w[0]) {
	case USB_CMD_STRT:
		usb_stream_start(cnt >= 12 ? ((u64)w[2] << 32 | w[1]) : cnt >= 8 ? w[1] : 0);
		break;
	case USB_CMD_STOP:
		usb_stream_stop();
		break;
	case USB_CMD_STAT:
		stat_pending = 1;
		break;
	case USB_CMD_MODE:
		if (cnt >= 16) {
			poll_budget = w[3] > POLL_BUDGET_MAX ? POLL_BUDGET_MAX : w[3];
			if (w[3] > POLL_BUDGET_MAX)
				st.bad_cmds++;
		}
		if (usb_set_opts(cnt >= 8 ? w[1] : opts, cnt >= 12 ? w[2] : split_m) < 0)
			st.bad_cmds++;
		break;
	case USB_CMD_FPRB:
		if (cnt >= 12 && !streaming && st.hs && (w[1] & 7) == 0 && (w[2] & 7) == 0 &&
		    w[1] >= FIFO_TX_ADDR && w[2] >= FIFO_TX_ADDR && w[1] + 512 <= 2 * fifo_ram && w[2] + 512 <= 2 * fifo_ram) {
			fprb_off1 = w[1];
			fprb_off2 = w[2];
			fprb_pending = 1;
		} else {
			st.bad_cmds++;
		}
		break;
	case USB_CMD_RSET:
		usb_clear_stats();
		break;
	case USB_CMD_DPAR:
		usb_dma_para = cnt >= 8 ? w[1] : DMA_PARA;
		usb_dma_cfg = cnt >= 12 ? w[2] : 0;
		if (cnt >= 16 && !streaming) {        /* chunk size: 0 = static 16 KB buffers; else 2 buffers in the capture buffer.
		                                         (DMA_AUTO_GATE bits 0/1 were tried here: no effect, 2026-11-08; commands are <= 16 B) */
			u32 c = w[3] & ~511u;
			if (c > IDMA_MAX_BC)                  /* the inner DMA byte count is 18 bits (measured): one limit for both DMAs */
				c = IDMA_MAX_BC;
			if (c > DMA_BUF_BYTES && !big) /* once, from the heap: 0x40100000 is the R2 record now (docs/58 §3) */
				big = mem_alloc(2 * IDMA_MAX_BC, 64);
			if (c > DMA_BUF_BYTES && big) {
				dbuf[0] = big;
				dbuf[1] = big + c / 4;
				dma_chunk = c;
			} else {
				dbuf[0] = dbuf_s[0];
				dbuf[1] = dbuf_s[1];
				dma_chunk = DMA_BUF_BYTES;
			}
		}
		memset(usb_dma_t, 0, sizeof(usb_dma_t));
		usb_dma_tr_n = 0;
		break;
	default:
		st.cmds--;
		st.bad_cmds++;
	}
}

static int is_cmd(u32 op)
{
	return op == USB_CMD_STRT || op == USB_CMD_STOP || op == USB_CMD_STAT || op == USB_CMD_MODE ||
	       op == USB_CMD_FPRB || op == USB_CMD_RSET || op == USB_CMD_DPAR;
}

static void ep1_rx_service(void)
{
	u16 csr;
	u32 cnt;
	if (held_len) {                               /* a short packet waits for ring space: NAK everything meanwhile */
		if (ring_free(&rxr) < held_len)
			return;
		ring_put(&rxr, held_w, held_len);
		held_len = 0;
	}
	idx(1);
	csr = REG16(U_RXCSR);
	if (!(csr & RX_RXPKTRDY))
		return;
	cnt = REG16(U_RXCOUNT) & 0x1fff;
	if (cnt > 512)
		cnt = 512;
	if (cnt <= 16) {
		u32 w[4] = { 0, 0, 0, 0 };
		fifo_rd(1, (u8 *)w, cnt);
		if (cmd_on && cnt >= 4 && is_cmd(w[0])) {
			REG16(U_RXCSR) = (u16)(((csr & ~(RX_RXPKTRDY | RX_FLUSHFIFO | RX_CLRDATATOG)) | RX_WZC));
			handle_cmd(w, cnt);
			st.rx_packets++;
			return;
		}
		if (ring_free(&rxr) >= cnt) {
			ring_put(&rxr, w, cnt);
		} else {                                  /* read already (it might have been a command): keep it, not lost */
			cpy(held_w, w, sizeof(held_w));
			held_len = cnt;
			st.rx_nak_full++;
		}
	} else {
		if (ring_free(&rxr) < cnt) {              /* leave it in the FIFO: the host gets NAKs until usb_rx() drains */
			st.rx_nak_full++;
			return;
		}
		fifo_rd(1, (u8 *)stage, cnt);             /* stage is free here: PIO stream loads never span polls */
		ring_put(&rxr, stage, cnt);
	}
	idx(1);
	REG16(U_RXCSR) = (u16)(((csr & ~(RX_RXPKTRDY | RX_FLUSHFIFO | RX_CLRDATATOG)) | RX_WZC));
	st.rx_packets++;
	st.rx_bytes += cnt;
}

/* ---------------- EP1 IN (non-stream traffic) ---------------- */
static void ep1_tx_misc(void)
{
	u16 csr;
	idx(1);
	csr = REG16(U_TXCSR);
	if (ep1_dirty) {
		/* After a DMA stop: drop everything in EP1 TX — armed packets the host will not read any more and the unarmed tail
		 * the DMA left mid-packet. FlushFIFO acts only on an armed packet (MUSB), so the tail is armed first and flushed at
		 * once (no IN tokens come: the stream is over). Without this the next PIO packet was written after the tail and
		 * went out longer than 512 bytes — babble, -EOVERFLOW on the PC (2026-11-08, block 128 / burst 16). */
		int i;
		for (i = 0; i < 3 && (REG16(U_TXCSR) & (TX_FIFONOTEMPTY | TX_TXPKTRDY)); i++) {
			if (!(REG16(U_TXCSR) & TX_TXPKTRDY))
				REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC | TX_TXPKTRDY);
			REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_FLUSHFIFO);
			delay_us(1);
		}
		ep1_dirty = 0;
		zlp_pending = 0;                          /* the DMA stream had no defined end anyway */
		last_full = 0;
		return;
	}
	if (csr & TX_TXPKTRDY)
		return;
	if (fprb_restore || reconfig_pending || fprb_pending) {
		if (csr & TX_FIFONOTEMPTY)
			return;                               /* wait until EP1 TX is completely empty */
		if (fprb_restore) {
			fprb_restore = 0;
			ep1_config(0);
			return;
		}
		if (reconfig_pending) {
			reconfig_pending = 0;
			opts = new_opts;
			split_m = new_split;
			ep1_config(0);
			return;
		}
		fprb_pending = 0;
		fprb_run();
		return;
	}
	if (zlp_pending) {                            /* ends the previous transfer before anything else goes out */
		REG16(U_TXCSR) = (u16)(tx_csr_cfg | TX_WZC | TX_TXPKTRDY);
		zlp_pending = 0;
		last_full = 0;
		return;
	}
	if (start_pending) {                          /* STRT that arrived while the previous ZLP / flush was pending */
		usb_stream_start(start_total);
		return;
	}
	if (stat_pending)
		queue_stat();
	if (flush_req && !ring_used(&txr)) {
		flush_req = 0;
		if (last_full)
			zlp_pending = 1;
		return;
	}
	if (ring_used(&txr)) {
		u32 n = ring_used(&txr);
		if (n > unit)
			n = unit;
		ring_get(&txr, stage, n);
		fifo_words(stage, n >> 2);
		if (n & 3)
			fifo_wr(1, (const u8 *)stage + (n & ~3u), n & 3);
		idx(1);
		tx_commit(n);
		st.tx_ring_bytes += n;
	}
}

/* ---------------- bus events ---------------- */
static void bus_reset_state(void)
{
	idx(0);
	REG8(U_FADDR) = 0;
	addr_pending = 0;
	ep0_state = EP0_IDLE;
	if (streaming) {
		st.stream_err = 1;
		stream_end();
	}
	zlp_pending = 0;
	last_full = 0;
	flush_req = 0;
	stat_pending = 0;
	fprb_pending = fprb_restore = 0;
	start_pending = 0;
	held_len = 0;
	st.configured = 0;
	st.suspended = 0;
	halted_in = halted_out = 0;
	txr.head = txr.tail = 0;
	rxr.head = rxr.tail = 0;
	ctl_rxr.head = ctl_rxr.tail = 0;
	ctl_tx_left = ctl_tx_zlp = ctl_tx_on = 0;
	job_reset();
	st.hs = (REG8(U_POWER) & PW_HSMODE) != 0;
	mps = st.hs ? 512 : 64;
}

/* While a DMA chunk runs VEND0 = 1 may give the FIFO bus to the DMA (❓, older sunxi logic): pause it and hand the
 * FIFOs back to the CPU around EP0 / EP1 RX work. */
static int dma_hold(void)
{
	u16 c0, rx;
	if (dcur < 0 || !(opts & USB_OPT_SYSDMA))      /* inner DMA: FIFO bus select is fixed to 1, CPU/inner DMA share it (BSP usbc.c) */
		return 0;
	idx(0);
	c0 = REG16(U_CSR0);
	idx(1);
	rx = REG16(U_RXCSR);
	if (!(c0 & (C0_RXPKTRDY | C0_SETUPEND | C0_SENTSTALL)) && !(rx & RX_RXPKTRDY) && ep0_state == EP0_IDLE)
		return 0;
	REG32(DMA_PAU(USB_DMA_CH)) = 1;
	delay_us(1);
	REG8(U_VEND0) = 0;
	return 1;
}

static void dma_release(int held)
{
	if (!held || dcur < 0)
		return;
	REG8(U_VEND0) = 0x01;
	REG32(DMA_PAU(USB_DMA_CH)) = 0;
}

/* Bus events + EP0. Returns nonzero if anything happened on the bus. */
static int usb_events(void)
{
	u8 iu;
	u16 itx, irx;
	int held;
	iu = REG8(U_INTRUSB);
	if (iu)
		REG8(U_INTRUSB) = iu;
	itx = REG16(U_INTRTX);
	if (itx)
		REG16(U_INTRTX) = itx;
	irx = REG16(U_INTRRX);
	if (irx)
		REG16(U_INTRRX) = irx;
	if (iu & IU_RESET) {
		dbg(1, REG8(U_POWER), 0);
		st.bus_resets++;
		bus_reset_state();
	}
	if (iu & IU_DISCON) {
		dbg(8, 0, 0);
		if (streaming)
			stream_end();
		st.configured = 0;
	}
	if (iu & IU_SUSPEND) {
		dbg(2, 0, 0);
		st.suspended = 1;
		st.suspends++;
		if (streaming) {                          /* cable out (VBUS is forced, so it looks like suspend) */
			st.stream_err = 1;
			stream_end();
		}
	}
	if (iu & IU_RESUME) {
		dbg(3, 0, 0);
		st.suspended = 0;
		st.resumes++;
	}
	held = dma_hold();
	ep0_service(itx);
	if (st.configured) {
		ep1_rx_service();
		ep2_service();
	}
	dma_release(held);
	return iu || itx || irx || ep0_state != EP0_IDLE || addr_pending;
}

void usb_poll(void)
{
	u32 t0, last, now;
	int act;
	if (!inited)
		return;
	t0 = last = time_us();
	act = usb_events();
	/* Enumeration: the app loop may stall for tens of ms (esp_poll), so while a host is talking to an unconfigured
	 * device keep serving EP0 here until 3 ms pass without bus events (20 ms at most). No host: returns at once. */
	while (act && !st.configured) {
		if (usb_events())
			last = time_us();
		now = time_us();
		if (now - last >= ENUM_IDLE_US || now - t0 >= ENUM_MAX_US)
			break;
	}
	if (st.configured && !st.suspended) {
		if (streaming && !halted_in)
			stream_service(time_us());
		else if (!halted_in && (job_on || job_dma || job_head != job_tail))
			job_service();
		else if (!streaming && !halted_in)
			ep1_tx_misc();
	}
	idx(0);
	usb_irq_update(1);                            /* P-9 Ts14: the bus flags are taken: the line may come back */
}

/* ---------------- init / deinit ---------------- */
static void phy_write_linux(u32 addr, u32 data, u32 len)
{
	u32 i;
	REG32(U_PHYCTL) = 0;                          /* A33 and newer: clear before use */
	for (i = 0; i < len; i++) {
		u32 t = REG32(U_PHYCTL);
		u8 b;
		t &= ~(0xffu << 8);
		t |= (addr + i) << 8;
		REG32(U_PHYCTL) = t;
		b = REG8(U_PHYCTL);
		b = (data & 1) ? (b | 0x80) : (b & ~0x80);
		b &= ~1;
		REG8(U_PHYCTL) = b;
		REG8(U_PHYCTL) = REG8(U_PHYCTL) | 1;      /* pulse usbc_bit (bit 0 for PHY0) */
		REG8(U_PHYCTL) = REG8(U_PHYCTL) & ~1;
		data >>= 1;
	}
}

/* Exact replica of the stock FUN_4006c2b8 (its address argument is unused: the bits go to PHY address 0). */
static void phy_write_stock(u32 data, u32 len)
{
	while (len--) {
		u32 w;
		w = REG32(U_PHYCTL); REG8(U_PHYCTL) = (u8)w;
		w = REG32(U_PHYCTL); REG8(U_PHYCTL) = (u8)w;
		w = REG32(U_PHYCTL); REG8(U_PHYCTL) = (u8)(w & 0xfe);
		w = REG32(U_PHYCTL); REG8(U_PHYCTL) = (data & 1) ? (u8)(w | 0x80) : (u8)(w & 0x7f);
		data >>= 1;
		w = REG32(U_PHYCTL); REG8(U_PHYCTL) = (u8)(w | 1);
		w = REG32(U_PHYCTL); REG8(U_PHYCTL) = (u8)(w & 0xfe);
	}
}

static void clocks_off(void)
{
	/* as stock usb_phy_close_clock_Device FUN_4006c3d4 */
	REG32(CCU_USBPHY_CFG) &= ~0x101u;
	REG32(CCU_BUS_GATE0) &= ~(1u << 24);
	REG32(CCU_BUS_RST0) &= ~(1u << 24);
}

int usb_init(u32 flags)
{
	u32 t0;
	usb_ccu[0] = REG32(0x01C20054u); usb_ccu[1] = REG32(0x01C20028u); usb_ccu[2] = REG32(0x01C20000u); usb_ccu[3] = REG32(0x01C2015Cu);
	if (inited)
		usb_deinit();
	init_flags_saved = flags;

	/* 1. clocks and resets: start from a clean reset even if something left the controller running */
	REG32(CCU_BUS_RST0) &= ~(1u << 24);
	REG32(CCU_USBPHY_CFG) &= ~1u;                 /* PHY0 reset asserted */
	delay_us(10);
	REG32(CCU_USBPHY_CFG) |= 0x101u;              /* stock: PHY0 sclk on + reset de-asserted */
	REG32(CCU_BUS_GATE0) |= 1u << 24;
	REG32(CCU_BUS_RST0) |= 1u << 24;
	delay_us(10);
	/* sanity: the register file must answer (clock really on) */
	t0 = time_us();
	for (;;) {
		REG8(U_INDEX) = 2;
		if (REG8(U_INDEX) == 2)
			break;
		if (time_us() - t0 > CTRL_TIMEOUT_US) {
			clocks_off();
			return -1;
		}
	}
	REG8(U_INDEX) = 0;

	/* 2. SRAM C → USB FIFO (stock FUN_4006c368, U-Boot USBC_ConfigFIFO_Base) */
	REG32(SRAMC_CTRL1) = (REG32(SRAMC_CTRL1) & ~3u) | 1u;

	/* 3. optional CPU-only FIFO RAM probe (ends with a core reset) */
	if (flags & USB_INIT_FIFO_PROBE)
		fifo_probe_cpu();

	/* 4. PHY + ISCR + VEND0: stock FUN_4006ac68 order */
	if (flags & USB_INIT_PHY_LINUX) {
		phy_write_linux(0x0c, 0x01, 1);           /* PHY_RES45_CAL_EN */
		phy_write_linux(0x20, 0x14, 5);           /* PHY_TX_AMPLITUDE_TUNE */
		phy_write_linux(0x2a, 3, 2);              /* PHY_DISCON_TH_SEL, disc_thresh = 3 for V3s */
	} else if (!(flags & USB_INIT_PHY_NONE)) {
		REG32(U_PHYCTL) = 2;
		phy_write_stock(1, 1);
		phy_write_stock(0x14, 5);
		phy_write_stock(3, 2);
	}
	REG32(SRAMC_CTRL1) = (REG32(SRAMC_CTRL1) & ~3u) | 1u;
	iscr_update(0, ISCR_DPDM_PU | ISCR_VBUS_SRC);   /* stock: |= 0x10c00 */
	iscr_update(0, ISCR_ID_PU);                      /* |= 0x20000 */
	iscr_update(ISCR_FORCE_ID, ISCR_FORCE_ID);       /* force ID high = device (0xc000) */
	iscr_update(ISCR_FORCE_VBUS, ISCR_FORCE_VBUS);   /* force VBUS valid (0x3000) */
	REG8(U_VEND0) = 0;                               /* PIO */
	REG32(U_PHYCTL) = 0;
	st.otgctl_before = REG32(U_OTGCTL);
	if (!(flags & USB_INIT_NO_ROUTE))
		REG32(U_OTGCTL) = st.otgctl_before | 1u;     /* PHY0 → MUSB (Linux sun4i_usb_phy0_reroute) */
	if (flags & USB_INIT_PMU_SIDDQ)
		REG32(PMU0_HCI_PHY_CTL) &= ~(1u << 1);       /* Linux hci_phy_ctl_clear for V3s; needs the EHCI bus clock? */
	st.iscr = REG32(U_ISCR);

	/* 5. controller: stock sunxi_udc_disable + sunxi_udc_enable */
	REG8(U_INTRUSBE) = 0;
	REG16(U_INTRTXE) = 0;
	REG16(U_INTRRXE) = 0;
	REG16(U_INTRTX) = 0xffff;
	REG16(U_INTRRX) = 0xffff;
	REG8(U_INTRUSB) = 0xff;
	REG8(U_POWER) = REG8(U_POWER) & ~(PW_SOFTCONN | PW_ISOUPDATE);
	if (flags & USB_INIT_FS_ONLY)
		REG8(U_POWER) = REG8(U_POWER) & ~PW_HSENAB;
	else
		REG8(U_POWER) = REG8(U_POWER) | PW_HSENAB;
	REG8(U_INTRUSBE) = IU_SUSPEND | IU_RESUME | IU_RESET;   /* 0x07 as stock FUN_4006b624 (bit numbers 0,1,2) */
	REG16(U_INTRTXE) = 1;
	idx(0);
	REG8(U_FADDR) = 0;

	bus_reset_state();
	st.streaming = 0;
	irq_have = irq_line_level(IRQ_USB);              /* P-9 Ts14: line off until data jobs run (usb_irq_update) */
	if (irq_have)
		irq_register(IRQ_USB, usb_isr);
	inited = 1;
	REG8(U_POWER) = REG8(U_POWER) | PW_SOFTCONN;     /* D+ pull-up: the host sees us from here on */
	st.power = REG8(U_POWER);
	st.devctl = REG8(U_DEVCTL);
	return 0;
}

void usb_deinit(void)
{
	if (!inited)
		return;
	if (irq_have) {                                  /* P-9 Ts14: first the line off — no handler while the controller goes */
		irq_disable(IRQ_USB);
		irq_armed = irq_parked = 0;
		irq_cpu_use(IRQ_USER_USB, 0);
	}
	if (streaming)
		stream_end();
	job_reset();                                     /* data jobs dropped: the memory they read is free (stream.c, fpga_cmds.c) */
	if (dcur >= 0)
		dma_stop_hw();
	REG8(U_VEND0) = 0;
	/* stock sunxi_udc_disable: interrupts off and cleared, soft disconnect (D+ released) */
	REG8(U_INTRUSBE) = 0;
	REG16(U_INTRTXE) = 0;
	REG16(U_INTRRXE) = 0;
	REG16(U_INTRTX) = 0xffff;
	REG16(U_INTRRX) = 0xffff;
	REG8(U_INTRUSB) = 0xff;
	REG8(U_POWER) = REG8(U_POWER) & ~PW_SOFTCONN;
	delay_us(1000);                                  /* as core/power.c usb_quiesce: let the line settle */
	clocks_off();                                    /* PHY sclk off + PHY reset, OTG gate off + reset (stock exit) */
	inited = 0;
	st.configured = 0;
	st.suspended = 0;
}

/* ---------------- small API ---------------- */
int usb_ready(void) { return inited && st.configured && !st.suspended; }

int usb_set_opts(u32 o, u32 m)
{
	if (streaming)
		return -1;
	if (m < 1 || m > 8)
		return -1;
	if (!inited || !st.configured) {
		opts = o;
		split_m = m;
		st.opts = o;
		return 0;
	}
	new_opts = o;
	new_split = m;
	reconfig_pending = 1;
	return 0;
}

void usb_set_poll_budget(u32 us) { poll_budget = us > POLL_BUDGET_MAX ? POLL_BUDGET_MAX : us; }
void usb_set_fifo_ram(u32 bytes)
{
	if (bytes == 4096 || bytes == 8192)          /* 8192 only after a probe said so (usb_musb.md §6) */
		fifo_ram = bytes;
}
void usb_cmd_enable(int on) { cmd_on = on; }

void usb_set_serial(const char *s)
{
	u32 i = 0;
	for (; s[i] && i < sizeof(serial) - 1; i++)
		serial[i] = s[i];
	serial[i] = 0;
}

void usb_get_stats(struct usb_stats *s)
{
	st.opts = opts;
	st.split_m = m_eff;
	st.fifo_ram = fifo_ram;
	st.streaming = streaming;
	if (streaming) {
		st.stream_bytes = done_bytes;
		st.stream_ticks = t_first ? t_last - t_first : 0;
	}
	if (inited) {
		st.iscr = REG32(U_ISCR);
		st.power = REG8(U_POWER);
		st.devctl = REG8(U_DEVCTL);
	}
	u32 k = irq_lock();                           /* data_tx_bytes: the handler adds to it */
	cpy(s, &st, sizeof(st));
	irq_unlock(k);
}

void usb_clear_stats(void)
{
	u32 hs = st.hs, cf = st.configured, su = st.suspended, sr = st.streaming, pr = st.fifo_probe, ob = st.otgctl_before;
	u32 raw[4] = { st.fifo_probe_raw[0], st.fifo_probe_raw[1], st.fifo_probe_raw[2], st.fifo_probe_raw[3] };
	u32 k = irq_lock();                           /* P-9 Ts14: the handler adds to data_tx_bytes and reads configured */
	zero(&st, sizeof(st));
	st.hs = hs;
	st.configured = cf;
	st.suspended = su;
	st.streaming = sr;
	st.fifo_probe = pr;
	st.otgctl_before = ob;
	cpy(st.fifo_probe_raw, raw, sizeof(raw));
	irq_unlock(k);
}

u32 usb_tx_space(void) { return ring_free(&txr); }
u32 usb_tx(const void *buf, u32 len) { return ring_put(&txr, buf, len); }
void usb_tx_flush(void) { flush_req = 1; }
u32 usb_rx(void *buf, u32 max) { return ring_get(&rxr, buf, max); }
