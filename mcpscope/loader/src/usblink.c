/* USB channel of the mcpscope loader (stage L1). BASIS: patch/plugin/usblink.c of loader launcher8 r7j (commit 6270317,
 * sha256 prefix 4269b7056ecfe690), copied and changed:
 *  - the channel to the ESP module (#include "esplink.c", el_service, out_spi) removed: communication with the PC over Wi-Fi in the loader - stage L4
 *    (per the loader spec); in L1 the loader does not access the SPI0 bus, except for reading the NOR chip ID (set_usb_strings, as r7j);
 *  - charge flag - ldr_charge_flag (ldr_fpga.c, L4.1): in the menu - own exchange for S9 and the stock FPGA design; in factory mode -
 *    the byte kept by the stock firmware's power_poll; the stock firmware function fpga_read_charge_flag is not called;
 *  - #ifdef PROBE branches removed (the PROBE build is a different app);
 *  - L4-A: the reply buffer is shared with the Wi-Fi channel (ldr_wproto.c) - a request is taken only when the Wi-Fi reply has also gone
 *    (wl_tx_busy); a reply that the PC does not take for 5 s, or a reply when USB turns off, is dropped (USB_STALL_MS, usb_drop_out) -
 *    otherwise it would hold the shared buffer, the Wi-Fi channel and REBOOT (files_tick waits for !out_frame) forever.
 * The rest is unchanged (r7j text below). */
/* USB channel to the PC, shared by the plugins and the launcher (included after proto.c; single-file builds).
 * Endpoint 1 FIFO layout fix (fw2.h, TX_DPB: double-buffered TX), receive ring filled from the USB interrupt in place of the
 * old echo, responses sent packet by packet from the main loop within a time budget, USB strings (24 SPEED2).
 * The including file defines MAX_RESP / PROTO_TX_ADDR / MAX_REQ before proto.c and TX_DPB if wanted. */
#define USB_CDC   2
#define usb_init ((int (*)(u32))FW_USB_INIT)
#define usb_write ((int (*)(u32, const void *, int))FW_USB_WRITE)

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
#define USB_STALL_MS 5000u              /* L4-A: the reply does not advance for 5 s - drop it (like WL_STALL_MS of the Wi-Fi channel) */
static u32 out_t;                       /* L4-A: when the reply last advanced */
u32 out_stall_drops;

void proto_out(const uint8_t *frame, uint32_t len)
{
	if (out_frame) {                    /* cannot happen: requests are taken only when nothing is being sent */
		out_busy_drops++;
		return;
	}
	out_frame = frame;
	out_len = len;
	out_off = 0;
	out_t = REG32(FW_TICK_MS);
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
			if (REG32(FW_TICK_MS) - out_t > USB_STALL_MS) {
				out_frame = 0;          /* L4-A: the PC does not read for 5 s - the shared reply buffer is free */
				out_stall_drops++;
			}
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
		out_t = REG32(FW_TICK_MS);
		if (out_off == out_len && !out_zlp) {
			out_frame = 0;
			out_frames++;
		}
	}
	return out_frame == 0;
}

/* Bytes from the receive ring go to the protocol, but only while no response is waiting to be sent. Everything received is
 * taken in this frame (not 512 bytes per frame: a 4 KB request took 8 frames, and at a slow timebase a frame lasts as long as
 * the record — 0.5 s at 50 ms/div — so FILE_WRITE / SET_GEN_ARB missed the PC's timeout). */
static uint8_t in_buf[512];

static void take_requests(void)
{
	u32 n;

	if (out_frame || wl_tx_busy())          /* L4-A: the shared reply buffer is busy with a Wi-Fi reply */
		return;
	do {
		n = ring_get(&rx, in_buf, proto_room() < sizeof in_buf ? proto_room() : sizeof in_buf);
		if (proto_feed(in_buf, n))      /* also with n == 0: continues with bytes already received */
			return;                     /* a response is queued: the rest waits until it is sent */
	} while (n);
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


/* Once per main-loop frame (or menu frame): bring up the CDC channel, keep the FIFO layout, serve requests. */
static u32 usb_reinits;

/* Charger or computer (dpos350p/docs/39). USB device mode puts a pull-up on D+; a QC charger takes that as a 9 V request, and the
 * board's own request for 12 V then fights it: the voltage jumps between 5 and 9 V and the scope barely charges while on. The old
 * firmware turns USB on only for "USB connect". So: the firmware's charge flag set (the charger has given QC voltage) → USB stays off;
 * otherwise USB goes on for USB_PROBE_MS and stays only if a host resets the bus, as a computer always does and a charger never does.
 * While USB is off the flag is read every USB_POLL_MS: when it drops (charger pulled out) the probe repeats every USB_RETRY_MS for
 * USB_WINDOW_MS, so a computer plugged in next is found. When the host goes away (no bus activity, USB_CONNECTED = 0 for
 * USB_LOST_MS) USB goes off and the same window starts. A probe stops at once if the flag comes on. The check also runs at start and
 * after "USB connect"; USB_MODE forces USB on or off (both stay until the next check). Nothing here asks the charger for any voltage.
 */
#define USB_PROBE_MS    1500u
#define USB_POLL_MS     500u
#define USB_RETRY_MS    4000u
#define USB_WINDOW_MS   30000u
#define USB_LOST_MS     3000u
#define USB_SETTLE_MS   2000u            /* flag must stay 0 this long before a probe: a new charger may still be agreeing on 12 V */
enum { USB_CHECK, USB_PROBING, USB_KEEP, USB_OFF, USB_FORCED_OFF };
static u32 usb_state, usb_since, usb_last_type, __attribute__((unused)) usb_poll_at, usb_flag, usb_window_end, usb_next_try, usb_zero_since, usb_lost_since, usb_forced_on;

/* r7j: the stock firmware's fpga_read_charge_flag (usblink.c:283 r7j). Here - ldr_charge_flag (ldr_fpga.c, L4.1). */
static u32 usb_charge_flag(void)
{
	return ldr_charge_flag() == 1;
}

static void usb_drop_out(void)          /* L4-A: USB is turning off - the unsent reply will not go out, free the buffer */
{
	if (out_frame) {
		out_frame = 0;
		out_stall_drops++;
	}
}

static void usb_mode(u32 on)            /* USB_MODE: 1 on now, 0 off now and stay off */
{
	if (on) {
		usb_state = USB_KEEP;
		usb_lost_since = 0;
		usb_forced_on = 1;
		if (REG8(FW_USB_TYPE) == 0)
			usb_init(USB_CDC);
	} else {
		usb_forced_on = 0;
		usb_state = USB_FORCED_OFF;
		usb_drop_out();
		if (REG8(FW_USB_TYPE) == USB_CDC)
			((void (*)(void))FW_USB_EXIT)();
	}
}

__attribute__((unused)) static void usb_off_window(u32 now)     /* USB off; look for a computer for a while */
{
	usb_drop_out();
	if (REG8(FW_USB_TYPE) == USB_CDC)
		((void (*)(void))FW_USB_EXIT)();
	usb_state = USB_OFF;
	usb_window_end = now + USB_WINDOW_MS;
	usb_next_try = now + USB_RETRY_MS;
	usb_zero_since = now;
}

static void usb_service(void)
{
	u32 now = REG32(FW_TICK_MS), type = REG8(FW_USB_TYPE);

	if (usb_last_type == 4 && type == 0)    /* back from "USB connect": a computer was there, check again */
		usb_state = USB_CHECK;
	usb_last_type = type;
	if (type == 0 && usb_state == USB_CHECK) {
		usb_forced_on = 0;
		usb_flag = usb_charge_flag();
		if (usb_flag) {
			usb_state = USB_OFF;
			usb_window_end = now;       /* no window: wait for the flag to drop */
		} else {
			REG32(FW_USB_CONNECTED) = 0;     /* stale 1 from an earlier session must not pass a charger off as a host */
			usb_init(USB_CDC);
			usb_reinits++;
			pstats.usb_reinit++;
			usb_state = USB_PROBING;
			usb_since = now;
		}
	}
	if ((usb_state == USB_OFF || usb_state == USB_PROBING) && (s32)(now - usb_poll_at) >= 0) {
		u32 f = usb_charge_flag();
		usb_poll_at = now + USB_POLL_MS;
		if (f && usb_state == USB_PROBING) {        /* a charger after all: let go of D+ now */
			((void (*)(void))FW_USB_EXIT)();
			usb_state = USB_OFF;
		}
		if (usb_state == USB_OFF) {
			if (f)
				usb_window_end = now;               /* charger in: no probing */
			else if (usb_flag)
				usb_off_window(now);                /* charger pulled out: look for a computer */
			if (f)
				usb_zero_since = now;
		}
		usb_flag = f;
	}
	if (usb_state == USB_OFF && (s32)(usb_window_end - now) > 0 && (s32)(now - usb_next_try) >= 0
	    && now - usb_zero_since >= USB_SETTLE_MS && REG8(FW_USB_TYPE) == 0) {
		usb_next_try = now + USB_RETRY_MS;
		usb_state = USB_CHECK;                      /* probes on the next frame, after one more flag read */
	}
	if (usb_state == USB_PROBING && REG8(FW_USB_TYPE) == USB_CDC) {
		if (REG32(FW_USB_CONNECTED)) {
			usb_state = USB_KEEP;
			usb_lost_since = 0;
		} else if (now - usb_since > USB_PROBE_MS) {
			((void (*)(void))FW_USB_EXIT)();
			usb_state = USB_OFF;
		}
	}
	if (usb_state == USB_KEEP && !usb_forced_on && REG8(FW_USB_TYPE) == USB_CDC) {   /* host gone (cable out, or a charger now): let go of D+ */
		if (REG32(FW_USB_CONNECTED))
			usb_lost_since = 0;
		else if (!usb_lost_since)
			usb_lost_since = now | 1;
		else if ((s32)(now - usb_lost_since) > (s32)USB_LOST_MS) {   /* r7j: without (s32) "now | 1" in the same ms gave -1 -> a huge number */
			usb_off_window(now);
			usb_flag = 0;
		}
	}
	if (REG8(FW_USB_TYPE) == USB_CDC) {
		read_ep1_fifo();
		serve();
		proto_tick();
	}
}

/* Make the USB interrupt deliver to this program (plugin, launcher or app) and start a fresh protocol state. */
static void usb_attach(void)
{
	rx_handler = usb_rx;
	proto_init();
	connect_usb_rx();
}
