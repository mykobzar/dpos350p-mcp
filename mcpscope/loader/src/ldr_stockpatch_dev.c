/* Stock-patch start — the part that exists only on the device (mcpscope loader 2.5.0, new file; design
 * the stock-patch design §5.2 A6, A8, A9, A13–A16 and §5.3 part B). Included in loader.c after ldr_apps_dev.c.
 *
 * Peripheral registers this file touches (the pin gate's manual file lists them, mcpscope/ref/l60/l60_manual.txt):
 *   read only:  0x01C20CB8 watchdog 0 mode (A6);
 *   written by the restart routine only (part B, interrupts masked, after the loader has stopped):
 *     GIC  0x01C81000 GICD_CTLR, 0x01C82000 GICC_CTLR, 0x01C81180/280/380 + 4·i (i = 0…4) ICENABLER / ICPENDR / ICACTIVER;
 *     timer 0x01C20C00 IRQ enable (bit 0 cleared), 0x01C20C10 timer 0 control (bit 0 cleared), 0x01C20C04 IRQ status (W1C);
 *     CSI1 0x01CB4000 + 0x08 capture, + 0x70 interrupt enable, + 0x74 interrupt status, + 0x00 bit 0 (CSI_EN) cleared.
 *   No PIO (0x01C20800…0x01C20BFF), no clock unit (0x01C20000…), no SPI0 register is written here; NOR is read only through
 *   the stock spi_flash_read (the same routine the stock program uses for its settings).
 * CSI base: the stock csi_init stores 0x01CB4000 at 0x42E68C50 (dpos_named.c:56989, FUN_400658bc 56512-56520) — not 0x01CB0000
 * as the design record assumed; A6 checks the pointer, the routine uses the same value. */

#define SP_WDOG_MODE 0x01C20CB8u            /* WDOG0 mode, bit 0 = enable (fw2.h FW_REBOOT arms it) */
#define SP_CSI_PTR   0x42E68C50u            /* stock: CSI register base per controller (FUN_400658bc) */
#define SP_CSI_BASE  0x01CB4000u

static int ah_sp_nor_read(u32 nor, u8 *dst, u32 n)
{
	while (n) {
		u32 k = n < 0x10000u ? n : 0x10000u;
		if (((int (*)(u32, u32, void *, u32))FW_SPI_FLASH_READ)(0, nor, dst, k) != 0)
			return -1;
		nor += k;
		dst += k;
		n -= k;
	}
	return 0;
}

static int ah_sp_state(void)
{
	return (REG32(SP_WDOG_MODE) & 1u) || REG32(SP_CSI_PTR) != SP_CSI_BASE ? -1 : 0;
}

static const u8 *ah_live(u32 addr) { return (const u8 *)addr; }

/* ---- restart routine (part B, §5.3). Position-independent ARM code, constants by movw/movt, no literal pool, no data outside
 * itself; copied to SP_RR_CODE and entered there. It reads only its move list (SP_RR_MOVES: count, then source, destination,
 * length) and writes only: the registers listed above, the translation table SP_TABLE..+16 KB, the move destinations, and
 * 32 bytes of its own stack below SP_RR_STACK (inside the two calls of the stock dcache_clean_all). ---- */
extern const u32 sp_rr_start[], sp_rr_end[];
__asm__(
	".pushsection .text.sp_rr,\"ax\",%progbits\n"
	".arm\n"
	".balign 4\n"
	".global sp_rr_start\n"
	"sp_rr_start:\n"
	/* B1: all exceptions masked, SVC mode, own stack */
	"	cpsid if\n"                         /* "cpsid aif" is one instruction; split so that no byte window of the image reads */
	"	cpsid a\n"                          /* as a peripheral address (pin gate: words 0x01Cxxxxx are refused) */
	"	cps #0x13\n"
	"	movw r0, #0xC000\n"
	"	movt r0, #0x43FF\n"
	"	mov sp, r0\n"
	/* B2: GIC off; every interrupt disabled, its pending and active bits cleared (5 words each: interrupts 0…159; unrolled,
	 * so that every register address is a constant offset from one base — what the pin gate's listing check resolves) */
	"	movw r0, #0x1000\n"
	"	movt r0, #0x01C8\n"
	"	mov r1, #0\n"
	"	str r1, [r0]\n"
	"	movw r2, #0x2000\n"
	"	movt r2, #0x01C8\n"
	"	str r1, [r2]\n"
	"	mvn r1, #0\n"
	"	str r1, [r0, #0x180]\n"
	"	str r1, [r0, #0x280]\n"
	"	str r1, [r0, #0x380]\n"
	"	str r1, [r0, #0x184]\n"
	"	str r1, [r0, #0x284]\n"
	"	str r1, [r0, #0x384]\n"
	"	str r1, [r0, #0x188]\n"
	"	str r1, [r0, #0x288]\n"
	"	str r1, [r0, #0x388]\n"
	"	str r1, [r0, #0x18C]\n"
	"	str r1, [r0, #0x28C]\n"
	"	str r1, [r0, #0x38C]\n"
	"	str r1, [r0, #0x190]\n"
	"	str r1, [r0, #0x290]\n"
	"	str r1, [r0, #0x390]\n"
	/* B3: timer 0 interrupt off, timer 0 stopped, its pending flag cleared */
	"	movw r0, #0x0C00\n"
	"	movt r0, #0x01C2\n"
	"	ldr r1, [r0]\n"
	"	bic r1, r1, #1\n"
	"	str r1, [r0]\n"
	"	ldr r1, [r0, #0x10]\n"
	"	bic r1, r1, #1\n"
	"	str r1, [r0, #0x10]\n"
	"	mov r1, #1\n"
	"	str r1, [r0, #4]\n"
	/* B4: CSI capture off, its interrupts off, flags cleared, the controller disabled */
	"	movw r0, #0x4000\n"
	"	movt r0, #0x01CB\n"
	"	mov r1, #0\n"
	"	str r1, [r0, #0x08]\n"
	"	str r1, [r0, #0x70]\n"
	"	mov r1, #0xFF\n"
	"	str r1, [r0, #0x74]\n"
	"	ldr r1, [r0]\n"                     /* CSI_EN (bit 0 of +0x00) off — no frame in flight keeps writing */
	"	bic r1, r1, #1\n"
	"	str r1, [r0]\n"
	"	dsb\n"
	"	mov r1, #0\n"                       /* no register keeps a peripheral address into the stock call */
	"	mov r2, #0\n"
	"	mov r3, #0\n"
	/* B5: stock dcache_clean_all 0x4006A550 (clean and invalidate the whole D-cache; checked unchanged at A13) */
	"	movw r0, #0xA550\n"
	"	movt r0, #0x4006\n"
	"	blx r0\n"
	/* B6: no memory write since B5: I-cache off, D-cache off, MMU off (stock order 0x400668A0, 0x40066868, 0x40066830) */
	"	mrc p15, 0, r0, c1, c0, 0\n"
	"	bic r0, r0, #0x1000\n"
	"	mcr p15, 0, r0, c1, c0, 0\n"
	"	bic r0, r0, #0x4\n"
	"	mcr p15, 0, r0, c1, c0, 0\n"
	"	bic r0, r0, #0x1\n"
	"	mcr p15, 0, r0, c1, c0, 0\n"
	"	isb\n"
	/* B7: the BT0 table (bt0.bin 0x6184..0x619C, four regions at 0x620C..0x629C): entry = flags << 2 | MB << 20 | 0xC12,
	 * flags 3 for MB 0x000 and 0x400..0x43F, otherwise 0 */
	"	movw r0, #0xC000\n"
	"	movt r0, #0x43FF\n"
	"	mov r1, #0\n"
	"	movw r4, #0x0C12\n"
	"2:	orr r2, r4, r1, lsl #20\n"
	"	cmp r1, #0\n"
	"	orreq r2, r2, #0xC\n"
	"	sub r3, r1, #0x400\n"
	"	cmp r3, #0x40\n"
	"	orrlo r2, r2, #0xC\n"
	"	str r2, [r0, r1, lsl #2]\n"
	"	add r1, r1, #1\n"
	"	cmp r1, #0x1000\n"
	"	blo 2b\n"
	/* the move list: count, then (source, destination, length) — words, then the byte tail */
	"	movw r0, #0x9000\n"
	"	movt r0, #0x43FF\n"
	"	ldr r5, [r0], #4\n"
	"3:	cmp r5, #0\n"
	"	beq 6f\n"
	"	ldm r0!, {r1, r2, r3}\n"
	"	bic r6, r3, #3\n"
	"4:	cmp r6, #0\n"
	"	beq 5f\n"
	"	ldr r7, [r1], #4\n"
	"	str r7, [r2], #4\n"
	"	sub r6, r6, #4\n"
	"	b 4b\n"
	"5:	ands r6, r3, #3\n"
	"	beq 7f\n"
	"8:	ldrb r7, [r1], #1\n"
	"	strb r7, [r2], #1\n"
	"	subs r6, r6, #1\n"
	"	bne 8b\n"
	"7:	sub r5, r5, #1\n"
	"	b 3b\n"
	/* with the caches still off, clean and invalidate the whole D-cache once more (the same stock dcache_clean_all;
	 * A13 checked that the image just copied holds the same bytes there), so no line allocated after B5 can shadow the new
	 * image when the cache is switched on in B9. All lines are clean here, so nothing stale is written back. */
	"6:	movw r0, #0xA550\n"
	"	movt r0, #0x4006\n"
	"	blx r0\n"
	/* B8: TTBR0, TLB invalidate (BT0 0x6334..0x6340), DACR = 3, I-cache and branch predictor invalidate */
	"	movw r0, #0xC000\n"
	"	movt r0, #0x43FF\n"
	"	mcr p15, 0, r0, c2, c0, 0\n"
	"	mov r0, #0\n"
	"	dsb\n"
	"	mcr p15, 0, r0, c8, c6, 0\n"
	"	mcr p15, 0, r0, c8, c5, 0\n"
	"	mov r0, #3\n"
	"	mcr p15, 0, r0, c3, c0, 0\n"
	"	mov r0, #0\n"
	"	mcr p15, 0, r0, c7, c5, 0\n"
	"	mcr p15, 0, r0, c7, c5, 6\n"
	"	dsb\n"
	"	isb\n"
	/* B9: MMU on, I-cache on, D-cache on (BT0 order 0x62B4..0x62BC) */
	"	mrc p15, 0, r0, c1, c0, 0\n"
	"	orr r0, r0, #0x1\n"
	"	mcr p15, 0, r0, c1, c0, 0\n"
	"	orr r0, r0, #0x1000\n"
	"	mcr p15, 0, r0, c1, c0, 0\n"
	"	orr r0, r0, #0x4\n"
	"	mcr p15, 0, r0, c1, c0, 0\n"
	"	isb\n"
	/* B10: exactly as BT0 0x6108..0x6110: r0 = 0x40000000, blx r0, the return address is the "b ." after it */
	"	mov r0, #0x40000000\n"
	"	blx r0\n"
	"9:	b 9b\n"
	".balign 4\n"
	".global sp_rr_end\n"
	"sp_rr_end:\n"
	".popsection\n");

/* A15–A16: USB off the way the loader switches it off for USB_MODE 0 (usblink.c usb_mode), interrupts masked, the routine
 * copied to SP_RR_CODE, D-cache to memory, I-cache and branch predictor invalidated, jump. Does not return. */
static void ah_sp_go(void)
{
	const u32 *s = sp_rr_start;
	u32 i, n = (u32)((const u8 *)sp_rr_end - (const u8 *)sp_rr_start);

	usb_drop_out();
	if (REG8(FW_USB_TYPE) == USB_CDC)
		((void (*)(void))FW_USB_EXIT)();
	ldr_mode = LDR_APP;
	__asm__ volatile("cpsid if" : : : "memory");
	for (i = 0; i < n / 4; i++)                          /* n <= SP_RR_CODE_MAX: linker ASSERT in loader.ld */
		((volatile u32 *)SP_RR_CODE)[i] = s[i];
	((void (*)(void))FW_DCACHE_CLEAN)();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	((void (*)(void))SP_RR_CODE)();
	for (;;)
		;
}
