/* Channel to the ESP module for ESP_* commands - the part that exists only on the device (mcpscope loader, stage L2, task L2-A,
 * new file). Included in loader.c after ldr_apps_dev.c (el_*, ae_frame_buf), usblink.c (in_buf, rx), proto.c (lin).
 *  - port es_port_* - the same SPI0 functions as for frames 7/8 (ldr_apps_dev.c: el_bus_on, el_bus_off, el_cs_pulse, el_xfer -
 *    a copy of patch/plugin/esplink.c r7j, works on the device): only SPI0 controller registers 0x01C68000; the functions of pins
 *    PC0...PC3 and port C are not touched (the stock firmware sets them; per the pin spec: CS, CLK, MOSI - output, MISO - input);
 *  - environment es_env_*: mode, Usl-5, on-screen question, battery (ldr_batt_level), wiping copies of the ESP_NET_SET request outside
 *    ldr_esp.c (per the loader spec: the whole USB receive in_buf; the part of the ring rx.buf where the request lay - the whole free part of the ring,
 *    with interrupts disabled);
 *  - MEM_READ does not return exchange buffers (per the loader spec), including the stock firmware receive buffer g_usb_rx_buf (rework 1). */

static void es_port_on(void) { el_bus_on(); }
static void es_port_off(void) { el_bus_off(); }

/* Rework 1 L2-S (review N-4): the exchange did not finish within 50 ms (el_xfer -> -1, the XCH bit may still be set). Then the CS = 0 pulse is not
 * issued (with clocks running the NOR would receive the frame bytes as a command); wait for XCH = 0 up to another 50 ms; if not reached - the controller
 * is considered faulty, and the channel no longer writes to the bus until the loader reboots (ESP_* commands - "no reply", detail 16).
 * es_port_off always restores the SPI0 clock (CCR) - the stock firmware reads the NOR with its own clock. Frames 7/8 (ldr_apps_dev.c, L3) -
 * unchanged. */
static u32 es_bus_stuck;

static int es_xfer(const u32 *out, u32 *in, u32 len)
{
	u32 t0;
	int r;

	if (es_bus_stuck)
		return -1;
	r = el_xfer(out, in, len);
	if (r) {
		t0 = el_cnt();
		while (el_xch_busy() && el_cnt() - t0 <= 50000u * 24u)
			;
		if (el_xch_busy())
			es_bus_stuck = 1;
	}
	return r;
}

static int es_port_tx(const u32 *buf, u32 bytes)
{
	if (es_bus_stuck)
		return -1;
	el_cs_pulse();
	if (es_xfer(buf, 0, bytes))
		return -1;                             /* without the closing CS pulse (N-4) */
	el_cs_pulse();
	return 0;
}

static int es_port_rx(u32 *buf, u32 bytes)
{
	if (es_xfer(0, 0, 256))                    /* dummy: the ESP module queue switches to sending the fresh reply */
		return -1;
	el_cs_pulse();
	if (es_xfer(0, buf, bytes))
		return -1;
	el_cs_pulse();
	return 0;
}

static void es_port_delay_us(u32 us) { el_delay(us); }
static u32 es_port_ms(void) { return REG32(FW_TICK_MS); }
static u32 es_port_seq(void) { return ++el_seq; }
static u32 *es_port_fbuf(void) { return ae_frame_buf; }
typedef char es_fbuf_size_ok[sizeof ae_frame_buf >= ES_FBUF_BYTES ? 1 : -1];

static u32 es_env_mode(void) { return ldr_mode; }
static int es_env_busy(void) { return ldr_other_busy || al_pend.on || al_std_request; }
static int es_env_question(void) { return upd_busy() || ldr_q_busy(); }
static u32 es_env_batt(void) { return ldr_batt_level(); }

#ifndef ES_IRQ_SAVE                            /* on the PC (host/esp_dev_host.c) - its own */
#define ES_IRQ_SAVE(c) __asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(c) : : "memory")
#define ES_IRQ_RESTORE(c) __asm__ volatile("msr cpsr_c, %0" : : "r"(c) : "memory")
#endif

/* Copies of the ESP_NET_SET request outside ldr_esp.c (per the loader spec): the whole in_buf; the free part of the ring (already returned by ring_get, including
 * this request); the receive buffer of the stock OUT handler g_usb_rx_buf (rework 1, review N-2: it holds the last packet -
 * the 128-byte ESP_NET_SET request in one packet, password - bytes 60...123). Interrupts disabled: the OUT handler does not write to g_usb_rx_buf
 * or to the ring while we wipe; it has already copied the received packet into the ring (usb_rx), its bytes outside the free part are not touched. */
static void es_env_wipe_secret(void)
{
	u32 cpsr, i, head, n;

	for (i = 0; i < sizeof in_buf; i++)
		((volatile u8 *)in_buf)[i] = 0;
	ES_IRQ_SAVE(cpsr);
	head = rx.head;
	n = RING_SIZE - (head - rx.tail);          /* free part: already returned by ring_get, including this request */
	for (i = 0; i < n; i++)
		((volatile u8 *)rx.buf)[(head + i) & RING_MASK] = 0;
	for (i = 0; i < FW_USB_RX_BUF_LEN; i++)
		((volatile u8 *)FW_USB_RX_BUF)[i] = 0;
	ES_IRQ_RESTORE(cpsr);
}

/* Request rejected by the protocol before the command (E_BAD_CRC, length > MAX_REQ; proto.c): for ESP_NET_SET - the same wipes (per the loader spec);
 * lin is wiped by drop() itself. The tail of a request with length > MAX_REQ that arrived after the header is discarded by the parser byte by byte (drop) -
 * in in_buf and the ring it remains until overwritten by the following bytes (residual, named for L2-A). */
static void es_reject_hook(u16 cmd)
{
	if (cmd == C_ESP_NET_SET)
		es_env_wipe_secret();
}

static int es_overlap(u32 a, u32 n, const void *base, u32 size)
{
	u32 b = (u32)base;

	return n && a < b + size && b < a + n;
}

/* -> 1 - MEM_READ may return [addr, addr + len): does not touch exchange buffers. */
static int es_memread_ok(u32 addr, u32 len)
{
	return !es_overlap(addr, len, lin, sizeof lin) && !es_overlap(addr, len, in_buf, sizeof in_buf) &&
	       !es_overlap(addr, len, &rx, sizeof rx) && !es_overlap(addr, len, ae_frame_buf, sizeof ae_frame_buf) &&
	       !es_overlap(addr, len, es_reply, sizeof es_reply) &&
	       !es_overlap(addr, len, (const void *)FW_USB_RX_BUF, FW_USB_RX_BUF_LEN);   /* rework 1, review N-2 */
}
