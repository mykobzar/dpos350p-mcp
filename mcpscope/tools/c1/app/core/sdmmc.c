/* SDC0 driver (device disk, SD-NAND) — F1.4-Z; permission for pins PF0…PF5 — Ch-015.
 * Description and sources — sdmmc.h. All register addresses are constants (the pincheck gate analyses every write).
 * DS = dpos350p/dl/esp_e0/v3s/v3s_ds.txt (Allwinner V3s Datasheet 1.0); SF = dpos350p/dpos_named.c (stock firmware).
 *
 * What the driver does not do (on purpose): DMA (IDMAC), interrupts, 4-bit bus, high speed, multi-sector commands
 * (CMD18/CMD25), card reset by pin (register 0x78), erase. Each operation is one sector CMD17/CMD24.
 * On the PC (-DSDMMC_HOST) the registers are read and written by a model of the controller and the card (tests/caldisk/sdemu.c). */
#include "sdmmc.h"

#ifdef SDMMC_HOST
u32 sdemu_rd(u32 a);
void sdemu_wr(u32 a, u32 v);
#define RD(a)    sdemu_rd(a)
#define WR(a, v) sdemu_wr((a), (v))
#else
#define RD(a)    REG32(a)
#define WR(a, v) (REG32(a) = (v))
#endif

/* ---- addresses (DS) ---- */
#define CCU          0x01C20000u
#define CCU_GATE0    (CCU + 0x060)        /* BUS_CLK_GATING_REG0, bit 8 MMC0_GATING (DS 3631-3660) */
#define CCU_SD0CLK   (CCU + 0x088)        /* SDMMC0_CLK_REG (DS 3799-3835) */
#define CCU_RST0     (CCU + 0x2C0)        /* BUS_SOFT_RST_REG0, bit 8 SD0_RST: 0 — reset, 1 — run (DS 4880-4932) */
#define PF_CFG0      0x01C208B4u          /* PF0…PF6 SELECT, 3 bits per pin (DS 11832); 010 = SDC0 */
#define PF_PULL0     0x01C208D0u          /* PF pulls, 2 bits per pin (DS 11952); 01 = up */
#define SD0          0x01C0F000u          /* SD/MMC0 (DS 12509) */
#define SD_GCTL      (SD0 + 0x00)
#define SD_CKCR      (SD0 + 0x04)
#define SD_TMOR      (SD0 + 0x08)
#define SD_BWDR      (SD0 + 0x0C)
#define SD_BKSR      (SD0 + 0x10)
#define SD_BYCR      (SD0 + 0x14)
#define SD_CMDR      (SD0 + 0x18)
#define SD_CAGR      (SD0 + 0x1C)
#define SD_RESP0     (SD0 + 0x20)
#define SD_RESP1     (SD0 + 0x24)
#define SD_RESP2     (SD0 + 0x28)
#define SD_RESP3     (SD0 + 0x2C)
#define SD_IMKR      (SD0 + 0x30)
#define SD_RISR      (SD0 + 0x38)
#define SD_STAR      (SD0 + 0x3C)
#define SD_FIFO      (SD0 + 0x200)

/* SD_GCTL (DS 12562-12610) */
#define G_SOFT_RST   (1u << 0)
#define G_FIFO_RST   (1u << 1)
#define G_DMA_RST    (1u << 2)
#define G_INT_ENB    (1u << 4)
#define G_DMA_ENB    (1u << 5)
#define G_CD_DBC     (1u << 8)
#define G_FIFO_AHB   (1u << 31)           /* FIFO_AC_MOD: 1 — FIFO accessed by the CPU over AHB */
/* SD_CKCR (DS 12609-12632) */
#define K_CCLK_ENB   (1u << 16)
#define K_CCLK_LOWP  (1u << 17)
/* SD_CMDR (DS 12668-12763) */
#define C_LOAD       (1u << 31)
#define C_PRG_CLK    (1u << 21)
#define C_INIT_SEQ   (1u << 15)
#define C_WAIT_PRE   (1u << 13)
#define C_WRITE      (1u << 10)
#define C_DATA       (1u << 9)
#define C_CRC        (1u << 8)
#define C_LONG       (1u << 7)
#define C_RESP       (1u << 6)
/* SD_RISR (DS 12849-12876), writing 1 clears the bit */
#define I_RESP_ERR   (1u << 1)
#define I_CMD_DONE   (1u << 2)
#define I_DATA_OVER  (1u << 3)
#define I_ERRORS     0xBFC2u              /* 1, 6…13, 15 — response and data errors, timeouts, FIFO, start/end (the same in SF 58360) */
/* SD_STAR (DS 12878-12943) */
#define S_FIFO_EMPTY (1u << 2)
#define S_FIFO_FULL  (1u << 3)
#define S_CARD_BUSY  (1u << 9)
#define S_FSM_BUSY   (1u << 10)

/* R1: card status error bits (SD Physical 2.0, 4.10.1): 31…26, 24…19, 16, 15, 3 */
#define R1_ERRORS    0xFDF98008u
#define R1_STATE(s)  (((s) >> 9) & 15u)
#define ST_TRAN      4u

#define T_CMD_US     100000u              /* command: the controller gives the response timeout itself (64 clocks), this is a margin */
#define T_DATA_US    500000u              /* a data block at 400 kHz ≈ 1.4 ms */
#define T_BUSY_US    1000000u             /* sector programming: SD 2.0 — up to 250 ms for SDSC; margin ×4 */
#define T_ACMD41_US  1000000u             /* leaving "busy" after ACMD41: SD 2.0 — up to 1 s */

static u32 rca, ccs, nsect, up, last_err;

u32 sdmmc_sectors(void) { return up ? nsect : 0; }
u32 sdmmc_last_error(void) { return last_err; }

/* Every wait loop of the driver is bounded in time (≤ 1 s) and calls expired(): the WDOG0 watchdog is fed right there, so that
 * a long wait for the card (busy after a write, ACMD41) is not cut by a reset in the middle of a write (review F1.4-Z item 1). It cannot hang
 * while feeding: each such loop exits at its own limit. */
static int expired(u32 t0, u32 lim)
{
	wdog_feed();
	return (u32)(time_us() - t0) > lim;
}

/* Card clock change: the PRG_CLK "command", the controller sends nothing to the card (DS 12735-12738); the same in SF 58373. */
static int clk_update(void)
{
	u32 t0 = time_us();

	WR(SD_CMDR, C_LOAD | C_PRG_CLK | C_WAIT_PRE);
	while (RD(SD_CMDR) & C_LOAD)
		if (expired(t0, T_CMD_US))
			return SDE_TIMEOUT;
	return SDE_OK;
}

static void err_reset(u32 why)
{
	last_err = why;
	WR(SD_GCTL, RD(SD_GCTL) | G_FIFO_RST | G_DMA_RST);   /* reset the FIFO (the bits clear themselves), like SF "err_reset" */
	WR(SD_RISR, 0xFFFFFFFFu);
}

/* A command without data. → SDE_OK and the response in RESP0…3. */
static int cmd(u32 idx, u32 arg, u32 flags)
{
	u32 t0 = time_us(), st;

	WR(SD_RISR, 0xFFFFFFFFu);
	WR(SD_CAGR, arg);
	WR(SD_CMDR, C_LOAD | flags | (idx & 63u));
	for (;;) {
		st = RD(SD_RISR);
		if (st & I_ERRORS) {
			err_reset(st);
			return SDE_RESP;
		}
		if (st & I_CMD_DONE)
			break;
		if (expired(t0, T_CMD_US)) {
			err_reset(st | 0x80000000u);
			return SDE_TIMEOUT;
		}
	}
	WR(SD_RISR, 0xFFFFFFFFu);
	return SDE_OK;
}

static int cmd_r1(u32 idx, u32 arg)
{
	int r = cmd(idx, arg, C_RESP | C_CRC);
	u32 s;

	if (r)
		return r;
	s = RD(SD_RESP0);
	if (s & R1_ERRORS) {
		last_err = s;
		return SDE_CARD;
	}
	return SDE_OK;
}

static int wait_not_busy(void)
{
	u32 t0 = time_us();

	while (RD(SD_STAR) & (S_CARD_BUSY | S_FSM_BUSY))
		if (expired(t0, T_BUSY_US)) {
			last_err = RD(SD_STAR);
			return SDE_TIMEOUT;
		}
	return SDE_OK;
}

static void pins_and_clocks(void)
{
	u32 v;

	/* PF0…PF5 → function 2 (SDC0_D1, D0, CLK, CMD, D3, D2), PF6 is not touched; in one write (no intermediate "input").
	 * Pull-up, like SF (FUN_400675b0 → FUN_400631d4(0x1c208b4, n, 2, 1): SF 58275-58290, 58200-58222). */
	v = RD(PF_CFG0);
	WR(PF_CFG0, (v & ~0x00FFFFFFu) | 0x00222222u);
	v = RD(PF_PULL0);
	WR(PF_PULL0, (v & ~0x00000FFFu) | 0x00000555u);
	/* enable the bus clock, module reset: assert and release (clean controller state) */
	WR(CCU_GATE0, RD(CCU_GATE0) | (1u << 8));
	WR(CCU_RST0, RD(CCU_RST0) & ~(1u << 8));
	delay_us(10);
	WR(CCU_RST0, RD(CCU_RST0) | (1u << 8));
	/* module clock: OSC24M (bits 25:24 = 0), N = /4 (bits 17:16 = 2), M = /15 (bits 3:0 = 14) → 400 kHz; phases 0.
	 * SF sets the same for 400 kHz (FUN_400677e4: 24 MHz / 400 kHz = 60 → N = 2, M = 15; SF 58414-58466). */
	WR(CCU_SD0CLK, 0x80000000u | (2u << 16) | 14u);
	delay_us(1000);
}

int sdmmc_init(void)
{
	u32 t0, ocr = 0, sd2, c3, c2, c1, csz;
	int r;

	up = 0;
	last_err = 0;
	pins_and_clocks();
	WR(SD_GCTL, RD(SD_GCTL) | G_SOFT_RST | G_FIFO_RST | G_DMA_RST);
	t0 = time_us();
	while (RD(SD_GCTL) & (G_SOFT_RST | G_FIFO_RST | G_DMA_RST))
		if (expired(t0, T_CMD_US)) {
			last_err = RD(SD_GCTL);
			return SDE_TIMEOUT;
		}
	/* AHB access to the FIFO, no DMA, no interrupts, no DAT3 debounce (SF FUN_40067958 clears bit 8) */
	WR(SD_GCTL, (RD(SD_GCTL) & ~(G_DMA_ENB | G_INT_ENB | G_CD_DBC)) | G_FIFO_AHB);
	WR(SD_IMKR, 0);
	WR(SD_RISR, 0xFFFFFFFFu);
	WR(SD_TMOR, 0xFFFFFF40u);                         /* reset values (DS 12633-12641) */
	WR(SD_BWDR, 0);                                   /* 1-bit bus */
	WR(SD_BKSR, 512);
	WR(SD_CKCR, RD(SD_CKCR) & ~(0xFFu | K_CCLK_LOWP | K_CCLK_ENB));   /* divider 0, clock always on, still disabled */
	if ((r = clk_update()))
		return r;
	WR(SD_CKCR, RD(SD_CKCR) | K_CCLK_ENB);
	if ((r = clk_update()))
		return r;
	delay_us(2000);
	/* CMD0 with the initial sequence of 74+ clocks; no response */
	if ((r = cmd(0, 0, C_INIT_SEQ)))
		return r;
	delay_us(20000);
	/* CMD8: VHS 2.7–3.6 V, pattern 0x55 (like SF: argument 0x155) — SD 2.0 if it echoed */
	sd2 = cmd(8, 0x155, C_RESP | C_CRC) == SDE_OK && (RD(SD_RESP0) & 0xFFFu) == 0x155u;
	if (!sd2)
		err_reset(0);
	t0 = time_us();
	do {
		if ((r = cmd_r1(55, 0)))
			return r;
		if ((r = cmd(41, sd2 ? 0x40FF8000u : 0x00FF8000u, C_RESP)))   /* R3: no CRC check */
			return r;
		ocr = RD(SD_RESP0);
		if (expired(t0, T_ACMD41_US)) {
			last_err = ocr;
			return SDE_TIMEOUT;
		}
	} while (!(ocr & 0x80000000u));
	ccs = sd2 && (ocr & 0x40000000u);
	if ((r = cmd(2, 0, C_RESP | C_LONG | C_CRC)))     /* CID — not needed, only a state step */
		return r;
	if ((r = cmd(3, 0, C_RESP | C_CRC)))
		return r;
	rca = RD(SD_RESP0) & 0xFFFF0000u;
	if ((r = cmd(9, rca, C_RESP | C_LONG | C_CRC)))   /* CSD → size (like SF FUN_40068134, 58973-59000) */
		return r;
	c3 = RD(SD_RESP3);
	c2 = RD(SD_RESP2);
	c1 = RD(SD_RESP1);
	if ((c3 >> 30) == 1) {                            /* CSD 2.0: C_SIZE [69:48], (C_SIZE + 1) × 512 KiB */
		csz = ((c2 & 0x3Fu) << 16) | (c1 >> 16);
		nsect = (csz + 1u) * 1024u;
	} else {                                          /* CSD 1.0 */
		u32 bl = (c2 >> 16) & 15u;                    /* READ_BL_LEN: 9…11 */
		csz = ((c2 & 0x3FFu) << 2) | (c1 >> 30);
		if (bl < 9 || bl > 11) {
			last_err = c2;
			return SDE_CARD;
		}
		nsect = ((csz + 1u) << (((c1 >> 15) & 7u) + 2u)) << (bl - 9u);
	}
	if ((r = cmd_r1(7, rca)) || (r = wait_not_busy()))    /* select (R1b) */
		return r;
	if ((r = cmd_r1(16, 512)))
		return r;
	up = 1;
	return SDE_OK;
}

void sdmmc_end(void)
{
	if (up)
		cmd(7, 0, 0);                                 /* deselect: no response (SF does this after every operation) */
	up = 0;
}

static int status_tran(void)
{
	int r = cmd_r1(13, rca);

	if (r)
		return r;
	if (R1_STATE(RD(SD_RESP0)) != ST_TRAN) {
		last_err = RD(SD_RESP0);
		return SDE_CARD;
	}
	return SDE_OK;
}

/* One sector: CMD17 (read) or CMD24 (write), data through the FIFO by words. */
static int xfer(u32 lba, u32 *w, int wr)
{
	u32 t0, st, i = 0;
	int r;

	WR(SD_RISR, 0xFFFFFFFFu);
	WR(SD_BKSR, 512);
	WR(SD_BYCR, 512);
	WR(SD_CAGR, ccs ? lba : lba << 9);
	WR(SD_CMDR, C_LOAD | C_WAIT_PRE | C_DATA | C_RESP | C_CRC | (wr ? C_WRITE | 24u : 17u));
	t0 = time_us();
	while (i < 128) {
		st = RD(SD_RISR);
		if (st & I_ERRORS) {
			err_reset(st);
			return SDE_DATA;
		}
		if (expired(t0, T_DATA_US)) {
			err_reset(st | 0x80000000u);
			return SDE_TIMEOUT;
		}
		if (wr) {
			if (!(RD(SD_STAR) & S_FIFO_FULL))
				WR(SD_FIFO, w[i++]);
		} else if (!(RD(SD_STAR) & S_FIFO_EMPTY)) {
			w[i++] = RD(SD_FIFO);
		}
	}
	for (;;) {
		st = RD(SD_RISR);
		if (st & I_ERRORS) {
			err_reset(st);
			return SDE_DATA;
		}
		if ((st & (I_CMD_DONE | I_DATA_OVER)) == (I_CMD_DONE | I_DATA_OVER))
			break;
		if (expired(t0, T_DATA_US)) {
			err_reset(st | 0x80000000u);
			return SDE_TIMEOUT;
		}
	}
	WR(SD_RISR, 0xFFFFFFFFu);
	if (RD(SD_RESP0) & R1_ERRORS) {
		last_err = RD(SD_RESP0);
		return SDE_CARD;
	}
	if (wr && ((r = wait_not_busy()) || (r = status_tran())))
		return r;
	return SDE_OK;
}

static int io(u32 lba, u8 *buf, u32 n, int wr)
{
	int r;

	if (!up)
		return SDE_NOINIT;
	if (n == 0 || lba >= nsect || n > nsect - lba || ((u32)(unsigned long)buf & 3u))
		return SDE_RANGE;
	if (!ccs && (lba >= (1u << 23) || n > (1u << 23) - lba))  /* SDSC: address in bytes (lba << 9) — only up to 4 GB (review item 2) */
		return SDE_RANGE;
	for (u32 k = 0; k < n; k++)
		if ((r = xfer(lba + k, (u32 *)(void *)(buf + 512u * k), wr)))
			return r;
	return SDE_OK;
}

int sdmmc_read(u32 lba, u8 *buf, u32 n) { return io(lba, buf, n, 0); }
int sdmmc_write(u32 lba, const u8 *buf, u32 n) { return io(lba, (u8 *)(unsigned long)buf, n, 1); }
