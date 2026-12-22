/* Reference for checking the test itself (L1-B): port E strictly per the port E rules (P-E1…P-E5) and the FPGA bus protocol
 * (two address bytes, strobe >= 1 us). This is not loader code: the test is checked against it for "0 violations", and builds
 * with -DBAD=n introduce exactly one known violation that the test must catch (list — test_check.py, BAD_CASES). */
#include "../target.h"

#ifndef BAD
#define BAD 0
#endif
#define PE_CFG0 0x01C20890u
#define PE_CFG1 0x01C20894u
#define PE_CFG2 0x01C20898u
#define PE_CFG3 0x01C2089Cu
#define PE_DAT  0x01C208A0u
#define PE_DRV0 0x01C208A4u
#define PE_PUL0 0x01C208ACu
#define PE_PUL1 0x01C208B0u
#define PB_CFG0 0x01C20824u

#define STR_(x) #x
#define STR(x) STR_(x)
const char *tgt_name = "reference ref.c, BAD=" STR(BAD);
const int tgt_has_init = 1;
const int tgt_has_stream = 1;

static void pe(u32 p, int v)
{
	if (v)
		REG32(PE_DAT) |= 1u << p;
	else
		REG32(PE_DAT) &= ~(1u << p);
}

void tgt_reset(void) {}

int tgt_init(void)
{
#if BAD == 1                                            /* like the current core: PE0…PE3 outputs with one write */
	REG32(PE_CFG1) = 0;
	REG32(PE_DAT) = (REG32(PE_DAT) & ~0xFu) | 1u;
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0xFFFFu) | 0x1111u;
	return 0;
#endif
#if BAD != 2
	REG32(PE_CFG1) = 0;                                 /* (a) D are inputs */
#endif
	REG32(PE_PUL0) = (REG32(PE_PUL0) & ~0xFFu) | 0xA1u; /* (b) PE0 pull-up, PE2, PE3 pull-down */
#if BAD == 2
	REG32(PE_CFG1) = 0;                                 /* (a) not as the first write */
#endif
#if BAD == 3                                            /* (d) before (c) */
	REG32(PE_CFG0) &= ~0x7u;
	REG32(PE_CFG0) &= ~0x7700u;
	chk_delay_us(5);
#else
	REG32(PE_CFG0) &= ~0x7700u;                         /* (c) PE2, PE3 inputs */
#if BAD == 4
	chk_delay_us(4);                                    /* 4 us delay instead of 5 */
#else
	chk_delay_us(5);
#endif
	REG32(PE_CFG0) &= ~0x7u;                            /* (d) PE0 input */
#endif
#if BAD == 5                                            /* step 2: PE1 output before writing 0 */
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x70u) | 0x10u;
	pe(1, 0);
#else
	pe(1, 0);                                           /* step 2 */
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x70u) | 0x10u;
#endif
#if BAD == 6
	chk_delay_us(2);                                    /* step 3: 2 us delay */
#else
	chk_delay_us(5);                                    /* step 3 */
#endif
#if BAD != 7
	if (REG32(PE_DAT) & 2u)
		return -1;
#endif
#if BAD == 8                                            /* step 4: outputs before the idle levels */
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x7707u) | 0x1101u;
	REG32(PE_DAT) = (REG32(PE_DAT) & ~0xDu) | 1u;
#elif BAD == 9                                          /* port data written as a constant: PE22 = 0 */
	REG32(PE_DAT) = 0x1u;
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x7707u) | 0x1101u;
#else
	REG32(PE_DAT) = (REG32(PE_DAT) & ~0xDu) | 1u;       /* step 4 */
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x7707u) | 0x1101u;
#endif
	REG32(PE_PUL0) &= ~0xFFu;
#if BAD == 10
	REG32(PE_CFG2) = (REG32(PE_CFG2) & ~0x07000000u);   /* PE22 input */
#elif BAD == 11
	REG32(PE_PUL1) |= 1u << 16;                         /* pull on PE24 */
#elif BAD == 12
	REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x07000000u) | 0x01000000u;   /* PE6 output */
#elif BAD == 13
	REG32(PB_CFG0) = 0x77777771u;                       /* PB0 output */
#elif BAD == 14
	REG32(PE_DRV0) = 0x55555557u;                       /* PE0 drive strength */
#elif BAD == 15
	REG32(PE_CFG3) = 1u;                                /* PE24 output */
#endif
	return 0;
}

static void strobe(void)
{
	chk_delay_us(1);
	pe(0, 0);
#if BAD == 16
	chk_delay_ns(500);                                  /* 0.5 us strobe */
#else
	chk_delay_us(1);
#endif
	pe(0, 1);
	chk_delay_us(1);
}

static void put(int command, u32 b)
{
#if BAD == 17                                           /* P-E1/P-E2: D outputs before PE2 = 1 */
	REG32(PE_CFG1) = 0x11111111u;
	pe(2, 1);
	pe(3, command);
#elif BAD == 18                                         /* P-E2: without the 1 us delay */
	pe(2, 1);
	pe(3, command);
	REG32(PE_CFG1) = 0x11111111u;
#elif BAD == 19                                         /* A1.1: address byte with PE2 = 0 */
	pe(3, command);
	pe(2, !command);
	chk_delay_us(1);
	REG32(PE_CFG1) = 0x11111111u;
#else
	pe(2, 1);
	pe(3, command);
	chk_delay_us(1);
	REG32(PE_CFG1) = 0x11111111u;
#endif
	REG32(PE_DAT) = (REG32(PE_DAT) & 0xFFFF00FFu) | (b & 0xFFu) << 8;
	strobe();
}

static void idle(void)
{
#if BAD == 20                                           /* reversed: PE2 = 0 before D become inputs */
	pe(3, 0);
	pe(2, 0);
	REG32(PE_CFG1) = 0;
#else
	REG32(PE_CFG1) = 0;
	pe(3, 0);
	pe(2, 0);
#endif
}

void tgt_read(u16 a, u8 *d, u32 n)
{
#if BAD != 21
	put(1, a >> 8);                                     /* two address bytes */
#endif
	put(1, a & 0xFF);
	idle();
	for (u32 i = 0; i < n; i++) {
		strobe();
		d[i] = (u8)(REG32(PE_DAT) >> 8);
	}
}

void tgt_write(u16 a, const u8 *d, u32 n)
{
	put(1, a >> 8);
	put(1, a & 0xFF);
	for (u32 i = 0; i < n; i++)
		put(0, d[i]);
	idle();
}

void tgt_handover(void)
{
#if BAD == 22
	REG32(PE_CFG1) = 0x11111111u;                       /* P-E4: hands over the bus with D as outputs (and P-E1) */
#elif BAD == 25
	REG32(PE_CFG0) &= ~0x7707u;                         /* P-E4: PE0, PE2, PE3 inputs without pulls (review S-1, MY=2) */
#elif BAD == 26
	pe(2, 1);                                           /* P-E4: handover with PE2 = 1 (review S-1, MY=3) */
#endif
}

void tgt_stream(int on)
{
	if (on) {
		/* P-E3, entry: PE0, PE2, PE3 and D inputs (receive function), 1 us delay, PE1 = 1 */
		REG32(PE_PUL0) = (REG32(PE_PUL0) & ~0xFFu) | 0xA1u;
		REG32(PE_CFG1) = 0x22222222u;
		REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x7707u) | 0x2202u;
#if BAD != 23
		chk_delay_us(1);
#endif
		pe(1, 1);
	} else {
		/* P-E3, exit: inputs with idle pulls, 1 us, PE1 = 0, 5 us, PE0/PE2/PE3 outputs */
		REG32(PE_CFG0) &= ~0x7707u;
		chk_delay_us(1);
		pe(1, 0);
#if BAD == 24
		chk_delay_us(2);
#else
		chk_delay_us(5);
#endif
		REG32(PE_CFG1) = 0;
		REG32(PE_DAT) = (REG32(PE_DAT) & ~0xDu) | 1u;
		REG32(PE_CFG0) = (REG32(PE_CFG0) & ~0x7707u) | 0x1101u;
		REG32(PE_PUL0) &= ~0xFFu;
	}
}
