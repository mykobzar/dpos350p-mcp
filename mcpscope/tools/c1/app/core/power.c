/* Power. The power button: with the stock FPGA design the FPGA itself drops the hold line (pin 6) when the button
 * (pin 7) is pressed (docs/36 §14 B) — the CPU does nothing and has nothing to read.
 * power_off(): the firmware's fpga_power_off (0x4004a1b4): command byte 0x03, data byte 0x01 on the FPGA bus (port E:
 * PE0 strobe low→high, PE2 = 1 write, PE3 = 1 command / 0 data, PE8..15 data; fpga_write_cmd 0x4004927c, fpga_write_data
 * 0x40049214, bus direction 0x400490f4; now through fw/core/fpga_bus.c). Checked on the device (docs/36 §14 V: the hold line falls, power goes in ~0.15 s).
 * Stock design and scope8: 0x03 = 0x01; scope9 powers off only with 0x0B02 = 0xA5 (docs/52 §2) — fm_power_off picks. */
#include "hw.h"

#include "fpga_bus.h"

/* F1 (Ch-009 §4; No. 133): with a family FPGA design in the chip a CPU restart hangs the stock firmware, so
 * a failed power-off here ends not with a reset but with the message "power off with the button" (the only way out is the button, Pit-2);
 * reset only if the stock FPGA design is recognised on the bus (as before). Between the forms (0.3 s) — a message that the first form did not
 * power off: for a family FPGA design this is the answer of step (5) "0xA5 powers off" (went dark before the message — 0xA5 powered off). */
static void off_msg(const char *s)
{
	const struct fb_info *fb = fb_info();

	if (!fb)
		return;
	fb_fill(0, 240, fb->width, 120, RGB565(150, 40, 30));
	fb_text(40, 290, s, RGB565(255, 255, 255), RGB565(150, 40, 30));
}

static int off_family;
static void off_between(void)
{
	off_msg(off_family ? "0xA5 -> 0x0003 did NOT power off in 0.3 s; trying the stock form 0x03=0x01"
	                   : "stock form 0x03=0x01 did NOT power off in 0.3 s; trying 0xA5 -> 0x0003");
}

void power_off(void)
{
	u8 id[FPGA_ID_LEN];
	int k;

	irq_off();
	/* S1: bus to idle (out of output — per P-E3), recognition (read only), then power-off: for a family FPGA design —
	 * 0xA5 to 0x0003 with two address bytes, after 0.3 s the stock form; for any other (stock, unrecognised) — the stock form
	 * (address byte 0x03 as one byte, data 0x01), after 0.3 s 0xA5 (fpga_bus.c fpga_bus_power_off) */
	fpga_bus_gpio();
	k = fpga_id_read(id);
	off_family = k == FID_FAMILY;
	fpga_bus_power_off(off_family, off_between);
	for (u32 t0 = time_ms(); time_ms() - t0 < 3000;)     /* the power goes in ~0.15 s */
		wdog_feed();
	if (fpga_id_read(id) == FID_STOCK)
		sys_reset();                                 /* stock FPGA design: stock firmware and menu (as before) */
	off_msg("POWER OFF FAILED - turn the device off with the power button (a restart would hang, #133)");
	for (;;)                                             /* no reset: with a non-stock FPGA design the stock firmware hangs */
		wdog_feed();
}

/* USB controller: if the launcher left it on (PC was connected at start), release D+ and stop it like the firmware's
 * usb_device_exit (0x4006b728): INTUSBE = 0, INTUSB cleared, POWER.SoftConn off (FUN_4006ad84), then PHY clock,
 * bus gate and reset (FUN_4006c3d4). With QC charging the launcher keeps USB off, and then nothing is touched. */
#define USB_POWER   0x01C19040u
#define USB_INTUSB  0x01C1904Cu
#define USB_INTUSBE 0x01C19050u
#define CCU_GATE0   0x01C20060u
#define CCU_USBPHY  0x01C200CCu
#define CCU_RST0    0x01C202C0u
u32 core_usb_was_on;

int usb_quiesce(void)
{
	if (!(REG32(CCU_GATE0) & (1u << 24)) || !(REG32(CCU_RST0) & (1u << 24)))
		return 0;                                    /* clock gated or held in reset: off already */
	REG8(USB_INTUSBE) = 0;
	REG8(USB_INTUSB) = 0xff;
	REG8(USB_POWER) &= (u8)~0x40;                        /* SoftConn off: D+ pull-up released */
	delay_us(1000);
	REG32(CCU_USBPHY) &= ~0x101u;
	REG32(CCU_GATE0) &= ~(1u << 24);
	REG32(CCU_RST0) &= ~(1u << 24);
	return 1;
}
