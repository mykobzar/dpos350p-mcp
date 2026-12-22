/* NOR-read replacement for stock-patch folders of builds that read their own data from SPI NOR (tools/stockpatch.py
 * --nor-map). Our code, Thumb, position-independent.
 *
 * Same signature and return convention as the stock spi_flash_read 0x40043620:
 *     int read(int bus, u32 nor_addr, u8 *dst, u32 len)    -> 0 = done, nonzero = refused
 * If [nor_addr, nor_addr + len) lies inside the one mapped NOR range [MAP_LO, MAP_LO + MAP_LEN), the bytes are copied from
 * the RAM copy of that range (BLOCK = RAM address of NOR MAP_LO) to dst and 0 is returned. Otherwise nothing is written and 1 is
 * returned (the caller's own failure path).
 * It never touches the real NOR, SPI0 or any other device register: the only store is the byte store to dst.
 *
 * Registers: uses r0-r3 and ip only (AAPCS caller-saved), no stack. The three literal words at the end are filled in by
 * tools/stockpatch.py (MAP_LO, MAP_LEN, BLOCK); the code before them is fixed and checked by the tests.
 *
 * Build (reference; the generator holds the assembled bytes as a constant, the tests reassemble this file and compare):
 *   arm-none-eabi-as -mcpu=cortex-a7 -mthumb norread.S -o norread.o && arm-none-eabi-objcopy -O binary norread.o norread.bin
 */
	.syntax unified
	.thumb
	.text
	.global norread
	.type norread, %function
norread:
	ldr	r0, .Lmap_lo
	subs	r1, r1, r0		@ r1 = offset into the map (wraps when nor_addr < MAP_LO)
	adds	r0, r1, r3		@ r0 = end offset
	bcs	.Lrefuse		@ offset + len overflowed: refused
	ldr.w	ip, .Lmap_len
	cmp	r0, ip
	bhi	.Lrefuse		@ end beyond the map (also every wrapped offset): refused
	ldr	r0, .Lblock
	adds	r1, r1, r0		@ r1 = source in the RAM copy
.Lcopy:
	subs	r3, r3, #1
	bcc	.Ldone			@ len bytes copied, from the last one down
	ldrb	r0, [r1, r3]
	strb	r0, [r2, r3]
	b	.Lcopy
.Ldone:
	movs	r0, #0
	bx	lr
.Lrefuse:
	movs	r0, #1
	bx	lr
	.balign	4
.Lmap_lo:	.word	0		@ NOR address of the mapped range
.Lmap_len:	.word	0		@ its length in bytes
.Lblock:	.word	0		@ RAM address of its copy (the block)
	.size norread, . - norread
