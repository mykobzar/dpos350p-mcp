/* Tasks B2–B3 of dpos350p/docs/24_dev_plan.md (step 6a.5): fifodiag.c + setting the new endpoint 1 FIFO layout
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

extern u32 __bss_start[], __bss_end[];

static u32 frames;
static u32 usb_reinit;          /* number of usb_init(2) calls */
static int usb_last = 1;        /* 1 = never called (in .data: survives the BSS clear) */

u32 fw_check;                   /* bit i = fw_sigs[i] matched (also read later by GET_INFO) */

static void fill(u32 sq, u16 color)
{
	u32 y, i, x = STRIP_X + sq * SQ_STEP;
	for (y = STRIP_Y; y < STRIP_Y + STRIP_H; y++) {
		volatile u16 *row = (volatile u16 *)(FW_FB_BACK + y * FB_STRIDE);
		for (i = x; i < x + SQ_W; i++)
			row[i] = color;
	}
}

static void draw_status(void)
{
	u32 b, t = REG8(FW_USB_TYPE);
	fill(0, C_WHITE);
	for (b = 0; b < 16; b++)
		fill(b + 1, frames >> (15 - b) & 1 ? C_ONE : C_ZERO);
	fill(17, t == 0 ? C_GREY : t == USB_CDC ? C_BLUE : t == 4 ? C_YELLOW : C_MAGENTA);
	fill(18, REG32(FW_USB_CONNECTED) ? C_ONE : C_RED);
	fill(19, usb_last == 1 ? C_GREY : usb_last == 0 ? C_ONE : C_RED);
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

static void poll_usbcdc(void)
{
	frames++;
	if (REG8(FW_USB_TYPE) == 0) {     /* boot or after usb_msc_exit(); "USB connect" itself sets type 4 */
		usb_last = usb_init(USB_CDC);
		usb_reinit++;
	}
	if (REG8(FW_USB_TYPE) == USB_CDC) {
		read_ep1_fifo();
		if (frames % MSG_EVERY == 0 && REG32(FW_USB_CONNECTED))
			send_fifo_report();
	}
	draw_status();
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;
	u32 i, bad = 0;

	for (p = __bss_start; p < __bss_end; p++)   /* stage 0 loads only .text+.data */
		*p = 0;
	for (i = 0; i < FW_SIG_COUNT; i++) {
		if (REG32(fw_sigs[i].addr) == fw_sigs[i].w0 && REG32(fw_sigs[i].addr + 4) == fw_sigs[i].w1)
			fw_check |= 1u << i;
		else
			bad++;
	}
	if (bad)
		return 0;                   /* not the image we were built for: stay stock */
	return poll_usbcdc;
}
