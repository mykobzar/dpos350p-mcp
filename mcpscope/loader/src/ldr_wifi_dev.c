/* Wi-Fi channel - the part that exists only on the device (mcpscope loader, stage L4, task L4-A, new file). Included in
 * loader.c after ldr_wifi.c and after ldr_esp_dev.c (es_port_*: SPI0 registers 0x01C68000 via el_* of ldr_apps_dev.c - the same
 * functions as for frames 7/8 and the ESP_* commands; pins PC0...PC3 and port C are not touched, the stock firmware sets them).
 * There is not a single new access to the pin registers (PIO 0x01C20800) here. */

extern u32 __load_start[], __load_end[];                     /* loader.ld: end of the loadable part (.text + .data) */

static int wl_env_dispatch(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	return proto_cmd(cmd, p, n, r);            /* loader.c: the same dispatcher as for USB (channel - ldr_cur_ch) */
}

static int wl_env_usb_busy(void) { return out_frame != 0; }   /* usblink.c: the USB reply is still being sent */

/* MEM_READ over Wi-Fi (per the loader spec, Ch-008; L4-A author's choice): one area - the loadable part of the loader image in memory
 * [__load_start, __load_end): code, constants, .data. Exchange buffers (lin, wl_lin, in_buf, rx, ae_frame_buf, es_reply,
 * wl_reply, wl_buf) - in .bss, outside it; the reply buffer - 0x43400000, outside it. */
static void wl_env_area(u32 *lo, u32 *hi)
{
	*lo = (u32)__load_start;
	*hi = (u32)__load_end;
}

/* MEM_READ over USB (per the loader spec: "does not return exchange buffers"; L4 review S-1, return 1 L4-S): full list of the loader's exchange buffers
 * from loader.syms (.bss) - everything that holds bytes of PC requests and replies of both channels, ESP module frames and files that went
 * through them. The table is in .rodata: addresses and lengths as the device sees them; the test tests/test_rev_l4r1.py reads it from the image, checks it against
 * loader.syms (each .bss symbol is either in the table or in the test's "not an exchange buffer" list) and executes ldr_memread_usb_ok
 * of the image (ARM emulation). Non-exchange buffers (state, screen texts, menu from APP.INF and icons, counters) are returned, as in r7j.
 * Residual (named, as in L2): copies on the stock firmware stack and in the USB endpoint buffer - until overwritten. */
struct mr_area { const void *base; u32 size; };
static const struct mr_area mr_deny[] = {
	{ lin, sizeof lin }, { &last, sizeof last },             /* parsing and reply cache of the USB channel (proto.c) */
	{ wl_lin, sizeof wl_lin }, { &wl_last, sizeof wl_last }, /* the same for the Wi-Fi channel (ldr_wproto.c) - S-1 */
	{ wl_reply, sizeof wl_reply }, { wl_buf, sizeof wl_buf }, /* frames of kinds 2, 3 (ldr_wifi.c) */
	{ in_buf, sizeof in_buf }, { &rx, sizeof rx },           /* USB receive (usblink.c) */
	{ (const void *)FW_USB_RX_BUF, FW_USB_RX_BUF_LEN },      /* receive buffer of the stock OUT handler (L2-S, N-2) */
	{ (const void *)PROTO_TX_ADDR, 16u + MAX_RESP + 4u },    /* shared reply buffer of both channels */
	{ ae_frame_buf, sizeof ae_frame_buf }, { ae_reply, sizeof ae_reply },   /* frames 5, 7-11 to the ESP module and the DSF1 reply */
	{ es_reply, sizeof es_reply }, { es_dsu, sizeof es_dsu },              /* ESP module replies (ldr_esp.c) */
	{ fbuf, sizeof fbuf }, { ffil, sizeof ffil }, { ffil2, sizeof ffil2 }, /* file data (FatFs sector window in FIL) */
	{ fdir, sizeof fdir }, { finf, sizeof finf }, { rpath, sizeof rpath }, /* directory, file info, request path */
	{ inf_buf, sizeof inf_buf },                             /* APP.INF while enumerating (ldr_apps.c) */
	{ dq_inf_buf, sizeof dq_inf_buf }, { dq_out, sizeof dq_out },          /* APP.INF while deleting, deletion reply */
	{ es_cfg_old, sizeof es_cfg_old },                       /* DSC1 before ESP_NET_SET / FORGET (ldr_esp.c) */
	{ &rq, sizeof rq },                                      /* 3.1.0: the reset question record — DSC1 with the home network name */
};

static int wl_overlap(u32 a, u32 n, const void *base, u32 size)
{
	u32 b = (u32)base;

	return n && a < b + size && b < a + n;
}

/* -> 1 - MEM_READ over USB may return [addr, addr + len). noinline, used: the test executes this function of the image (ARM emulation). */
__attribute__((noinline, used)) static int ldr_memread_usb_ok(u32 addr, u32 len)
{
	u32 i;

	if (!es_memread_ok(addr, len))             /* L2-A (checked on the PC, tests/test_esp_dev.py) */
		return 0;
	for (i = 0; i < sizeof mr_deny / sizeof mr_deny[0]; i++)
		if (wl_overlap(addr, len, mr_deny[i].base, mr_deny[i].size))
			return 0;
	return 1;
}
