/* Checks of "Check all" (checks.h). */
#include "checks.h"
#include "bkdisk.h"
#include "bootinfo.h"
#include "fpga_bus.h"
#include "memmap.h"
#include "spi_esp.h"

#define SLICE_US   25000u
#define NOR_WAIT_MS 5000u                       /* longer than NOR_WINDOW_MS */

static struct ck_result res[CK_N];
static u8 *image;
static u32 image_n;                             /* bytes of a good double read, 0 = none */
static struct ck_fw fw;
static char wifi_ver[33];
static int cur = -1;
static u32 phase, pos, aux, t_start;
static struct nor_info flash;

const struct ck_result *ck_result(int id) { return &res[id >= 0 && id < CK_N ? id : 0]; }
const struct ck_fw *ck_firmware(void) { return &fw; }
const char *ck_wifi_version(void) { return wifi_ver; }
const u8 *ck_image(u32 *n) { *n = image_n; return image_n ? image : 0; }

int ck_init(u8 *buf, u32 cap)
{
	if (!buf || ((u32)(unsigned long)buf & 3u) || cap < CK_IMAGE_BYTES || cur >= 0)
		return -1;
	image = buf;
	image_n = 0;
	return 0;
}

/* End of a check: 0 for ck_step(). */
static int end(u8 r) { res[cur].res = r; return 0; }
#define END(r, ...) (ksnprintf(res[cur].why, sizeof res[cur].why, __VA_ARGS__), end(r))

/* ---------------------------------------------------------------- flash */
/* 0 open; 1 try again later; -1 failed, the result is written */
static int flash_open(void)
{
	int r = nor_open();

	if (!r)
		return 0;
	if ((u32)(time_ms() - t_start) < NOR_WAIT_MS)
		return 1;
	END(CKR_FAIL, "%s", r == -2 ? "flash bus is held by the Wi-Fi module" : "flash bus is not free");
	return -1;
}

/* 0 ok, -1 failed (result written) */
static int flash_probe(u32 need)
{
	if (nor_probe(&flash))
		return END(CKR_FAIL, "flash transfer error"), -1;
	if (flash.silent)
		return END(CKR_FAIL, "flash does not answer"), -1;
	if (flash.bytes < need)
		return END(CKR_FAIL, "flash is too small: %u KB", flash.bytes >> 10), -1;
	return 0;
}

#define FW_START  0x58000u                      /* dpos350p/docs/14_boot_chain.md: ISO[0x1000:] lies here */
#define FW_LIMIT  0x1EB000u                     /* calibration and settings begin */
#define READ_STEP 0x8000u

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

/* The nine words of tools/fnirsi_iso.py: word 0 the sum of the bytes, word 1 + b the sum of the offsets of the bytes that have
 * bit 0x80 >> b.  The words stand behind the covered bytes, big-endian.  The length of a build is not known: at every offset the
 * sums so far are compared with what stands there. */
static int fw_search(void)
{
	u32 t0 = time_us(), i, b, w;
	const u8 *p = image + FW_START;

	for (;;) {
		for (i = 0; i < 4096; i++, pos++) {
			if (FW_START + pos + 36 > FW_LIMIT)
				return END(CKR_FAIL, "no valid firmware checksum in the flash");
			if (fw.sum[0] && be32(p + pos) == fw.sum[0]) {
				for (w = 1; w < 9 && be32(p + pos + 4 * w) == fw.sum[w]; w++)
					;
				if (w == 9) {
					fw.found = 1;
					fw.start = FW_START;
					fw.end = FW_START + pos;
					return END(CKR_OK, "checksum at 0x%06x", fw.end);
				}
			}
			b = p[pos];
			fw.sum[0] += b;
			for (w = 1; b; w++, b = (b << 1) & 0xffu)
				if (b & 0x80u)
					fw.sum[w] += pos;
		}
		if ((u32)(time_us() - t0) > SLICE_US)
			return 1;
	}
}

static int firmware_step(u32 *done, u32 *total)
{
	static u8 b[4096] ALIGNED(4);
	u32 n = 0, k = 0;
	int r;

	*total = 2 * CK_IMAGE_BYTES + (FW_LIMIT - FW_START);
	if (phase == 3) {
		r = fw_search();
		*done = 2 * CK_IMAGE_BYTES + pos;
		return r;
	}
	if ((r = flash_open()))
		return r > 0;
	if (phase == 0) {
		image_n = 0;
		memset(&fw, 0, sizeof fw);
		if (!(r = flash_probe(FW_LIMIT)))
			phase = 1;
	} else {
		aux = flash.bytes < CK_IMAGE_BYTES ? flash.bytes : CK_IMAGE_BYTES;
		n = aux - pos < READ_STEP ? aux - pos : READ_STEP;
		if (phase == 1) {
			r = nor_read(pos, image + pos, n);
		} else {
			for (k = 0; k < n && !r; k += sizeof b) {
				r = nor_read(pos + k, b, sizeof b);
				if (!r && memcmp(b, image + pos + k, sizeof b))
					r = 1;
			}
		}
		if (r > 0) {
			END(CKR_FAIL, "two reads of the flash differ near 0x%06x", pos + k - (u32)sizeof b);
		} else if (r) {
			END(CKR_FAIL, "flash read error at 0x%06x", pos);
		} else if ((pos += n) == aux) {
			pos = 0;
			if (++phase == 3)
				image_n = aux;
		}
	}
	nor_close();
	*done = (phase == 2 ? aux : phase == 3 ? 2 * aux : 0) + pos;
	return !r;
}

static int cal_step(u32 *done, u32 *total)
{
	/* the blocks a restore would put back */
	static const struct { u32 a, n; const char *name; } blk[5] = {
		{ 0x1EB000u, 0x1000u, "ADC clock phases" }, { 0x1EC000u, 0x4000u, "spectrum analyser" },
		{ 0x1F0000u, 0x2000u, "generator calibration" }, { 0x1F2000u, 0x1000u, "factory test" },
		{ 0x1FB000u, 0x5000u, "gain and offset" } };
	static u8 b[4096] ALIGNED(4);
	u32 i, k, ff, zero;
	int r;

	*total = 5;
	if ((r = flash_open()))
		return r > 0;
	if (phase == 0) {
		r = flash_probe(0x200000u);
		phase = 1;
	} else {
		ff = zero = 1;
		for (k = 0; k < blk[pos].n && !r; k += sizeof b) {
			r = nor_read(blk[pos].a + k, b, sizeof b);
			for (i = 0; i < sizeof b; i++) {
				ff &= b[i] == 0xff;
				zero &= b[i] == 0;
			}
		}
		if (r) {
			END(CKR_FAIL, "flash read error in the calibration");
		} else if (ff || zero) {
			END(CKR_FAIL, "calibration block is empty: %s", blk[pos].name);
			r = 1;
		} else if (++pos == 5) {
			END(CKR_OK, "%s", "");
			r = 1;
		}
	}
	nor_close();
	*done = pos;
	return !r;
}

/* ---------------------------------------------------------------- disk */
static int disk_step(u32 *done, u32 *total)
{
	u32 bad;
	int r = bk_check_step(done, total, &bad);

	if (r > 0)
		return 1;
	if (r < 0)
		return END(CKR_FAIL, "%s", bk_why());
	if (bad)
		return END(CKR_FAIL, "%u sectors cannot be read%s", bad, *done < *total ? ", stopped early" : "");
	return END(CKR_OK, "%u sectors read", *total);
}

/* ---------------------------------------------------------------- memory */
#define MEM_EXT  16u
#define MEM_STEP 0x10000u
static struct mm_extent mem[MEM_EXT];
static u32 mem_n, mem_total, pool_cur;

/* Take [lo, hi) out of the list. */
static void cut(u32 lo, u32 hi)
{
	for (u32 i = 0; i < mem_n; i++) {
		u32 a = mem[i].addr, b = a + mem[i].len;

		if (lo >= b || hi <= a)
			continue;
		mem[i].len = lo > a ? lo - a : 0;
		if (hi < b) {
			if (!mem[i].len) {
				mem[i].addr = hi, mem[i].len = b - hi;
			} else if (mem_n < MEM_EXT) {
				mem[mem_n].addr = hi, mem[mem_n++].len = b - hi;
			}                                   /* no room for the rest: it is not tested */
		}
	}
}

/* Free DRAM: everything minus what memmap.c lists, whatever its kind, and minus fixed areas that stay out even if a row is missing. */
static void mem_ranges(void)
{
	const struct fb_info *f = fb_info();
	const struct bootinfo *bi = bootinfo();
	const struct mm_region *t;
	u32 n, i;

	t = memmap_table(&n);
	if (!n) {
		memmap_init();
		t = memmap_table(&n);
	}
	pool_cur = mem_pool1_cur();
	mem[0].addr = DRAM_LO, mem[0].len = DRAM_HI - DRAM_LO;
	mem_n = 1;
	for (i = 0; i < n; i++)
		cut(t[i].lo & ~4095u, (t[i].hi + 4095u) & ~4095u);
	cut(DRAM_LO, MEM_POOL0_LO);                 /* stock image, kept as the core does */
	cut(0x41F00000u, 0x42100000u);              /* screen, not cached (core/mmu.c) */
	cut(f->addr & ~4095u, (f->addr + f->stride * f->height + 4095u) & ~4095u);
	cut(0x42df7000u, 0x42e09000u);              /* last target of the stock capture DMA (core/memmap.c) */
	cut(MEM_POOL1_LO, (pool_cur + 4095u) & ~4095u);
	cut(BOOTINFO_ADDR, BOOTINFO_END);           /* from the loader */
	cut(0x43800000u, DRAM_HI);                  /* this app, its stacks and heap; crash record at 0x43FF0000 */
	cut((u32)(unsigned long)image & ~4095u, ((u32)(unsigned long)image + CK_IMAGE_BYTES + 4095u) & ~4095u);
	for (i = 0; bi && i < bi->n_used && i < BI_MAX_USED; i++)
		cut(bi->used[i].addr & ~4095u, (bi->used[i].addr + bi->used[i].len + 4095u) & ~4095u);
	for (mem_total = 0, i = 0; i < mem_n; i++)
		mem_total += mem[i].len;
}

/* Every word gets its own address, then the inverse. All is written before anything is read back, so a broken address line
 * shows. The cache is emptied so that the memory itself is tested. */
static int memory_step(u32 *done, u32 *total)
{
	u32 t0 = time_us(), i, k, off, inv;
	volatile u32 *w;

	if (phase == 0) {
		mem_ranges();
		if (!mem_total)
			return END(CKR_FAIL, "no free memory to test");
		phase = 1;
	}
	if (mem_pool1_cur() != pool_cur)            /* somebody took memory: never touch it */
		return END(CKR_FAIL, "memory was taken during the check");
	do {
		for (off = pos, i = 0; off >= mem[i].len; off -= mem[i++].len)
			;
		w = (volatile u32 *)(unsigned long)(mem[i].addr + off);
		k = mem[i].len - off < MEM_STEP ? mem[i].len - off : MEM_STEP;
		inv = phase > 2 ? ~0u : 0;
		if (phase & 1u) {
			for (i = 0; i < k / 4; i++)
				w[i] = (u32)(unsigned long)(w + i) ^ inv;
			dcache_clean_invalidate((void *)(unsigned long)w, k);
		} else {
			for (i = 0; i < k / 4; i++)
				if (w[i] != ((u32)(unsigned long)(w + i) ^ inv))
					return END(CKR_FAIL, "memory error at 0x%08x", (u32)(unsigned long)(w + i));
		}
		pos += k;
		if (pos == mem_total) {
			pos = 0;
			if (++phase == 5)
				return END(CKR_OK, "%u MB tested", mem_total >> 20);
		}
	} while ((u32)(time_us() - t0) < SLICE_US);
	*done = (phase - 1) * (mem_total >> 10) + (pos >> 10);
	*total = 4 * (mem_total >> 10);
	return 1;
}

/* ---------------------------------------------------------------- FPGA */
#define FPGA_READS 16u
static int fpga_step(u32 *done, u32 *total)
{
	static u8 first[FPGA_ID_LEN];
	u8 id[FPGA_ID_LEN];
	u32 i;

	*total = FPGA_READS;
	if (!phase) {
		if (!fpga_bus_ok() && fpga_bus_acquire())
			return END(CKR_FAIL, "FPGA bus is not free");
		phase = 1;
	}
	if (fpga_r16(FPGA_ID_REG, id, FPGA_ID_LEN))
		return END(CKR_FAIL, "FPGA bus refused the read");
	for (i = 1; i < FPGA_ID_LEN && id[i] == id[0]; i++)
		;
	if (i == FPGA_ID_LEN)                       /* idle lines keep one level: eight equal bytes are no answer */
		return END(CKR_FAIL, "FPGA does not answer (%02x)", id[0]);
	if (!pos)
		memcpy(first, id, sizeof first);
	else if (memcmp(first, id, sizeof first))
		return END(CKR_FAIL, "FPGA answers differ");
	*done = ++pos;
	if (pos < FPGA_READS)
		return 1;
	return END(CKR_OK, "id %02x%02x%02x%02x%02x%02x%02x%02x", id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7]);
}

/* ---------------------------------------------------------------- Wi-Fi module */
/* Frame 10 "state" (mcpscope/esp/FRAMES.md 2: changes nothing, answers DSU1 with the version of the running firmware); a module
 * with older firmware knows only frame 5 (core/spi_esp.h: DSS1).  Settings and passwords are in frame 11, which is not used.
 * After a frame without a good reply the module may drive MISO for NOR_WINDOW_MS: nor_open() is told so. */
#define DSU1        0x31555344u
#define WIFI_GAP_US 80u
#define WIFI_TRIES  30u                         /* one try each 100 ms */

static int text_ok(const u32 *w)                /* version: char[32], printable, zero-terminated */
{
	const char *p = (const char *)w;
	u32 i;

	for (i = 0; i < 32 && p[i]; i++)
		if (p[i] < 0x20 || p[i] > 0x7e)
			return 0;
	return i > 0 && i < 32;
}

/* 2 good, 1 an answer with errors, 0 nothing */
static int ask_state(u32 seq)
{
	static const u32 zero[4];
	static u32 r[64];

	if (spi_esp_frame(10, seq, zero, sizeof zero, WIFI_GAP_US))
		return 0;
	delay_us(400);
	if (spi_esp_xfer(0, 0, 256))
		return 0;
	spi_esp_cs_pulse(WIFI_GAP_US);
	if (spi_esp_xfer(0, r, sizeof r))
		return 0;
	spi_esp_cs_pulse(WIFI_GAP_US);              /* the end of this read closes the reply window */
	if (r[0] != DSU1)
		return 0;
	if (r[1] != seq || spi_esp_crc32(&r[1], 136) != r[35])
		return 1;
	wifi_ver[0] = 0;
	if (text_ok(&r[27]))
		memcpy(wifi_ver, &r[27], 32);
	return 2;
}

static int wifi_step(u32 *done, u32 *total)
{
	static struct spi_esp_flow fl;
	static u32 t_try, seen;
	int r;

	*total = WIFI_TRIES, *done = pos;
	if (!phase) {
		memset(&fl, 0, sizeof fl);
		wifi_ver[0] = 0;
		seen = 0;
		aux = time_us();                        /* start of the frame numbers: not those of an earlier run */
		phase = 1;
	} else if ((u32)(time_ms() - t_try) < 100u) {
		return 1;
	}
	t_try = time_ms();
	if (spi_esp_open(SPI_ESP_25M))
		return END(CKR_FAIL, "the bus of the Wi-Fi module is not free");
	nor_bus_hold(NOR_WINDOW_MS);
	if (pos & 1u) {
		fl.seq = aux + pos;
		r = spi_esp_status(&fl, WIFI_GAP_US) ? 2 : 0;
	} else {
		r = ask_state(aux + pos);
	}
	spi_esp_close();
	pos++;
	if (r == 2) {
		nor_bus_hold(NOR_CLOSING_MS);
		return wifi_ver[0] ? END(CKR_OK, "version %s", wifi_ver) : END(CKR_OK, "older firmware, version not told");
	}
	seen |= (u32)r;
	if (pos < WIFI_TRIES)
		return 1;
	return seen ? END(CKR_FAIL, "Wi-Fi module answers with errors") : END(CKR_ABSENT, "no answer");
}

/* ---------------------------------------------------------------- */
int ck_start(int id)
{
	if (cur >= 0 || id < 0 || id >= CK_N || !image)
		return -1;
	cur = id;
	phase = pos = aux = 0;
	t_start = time_ms();
	res[id].res = CKR_RUN;
	res[id].why[0] = 0;
	return 0;
}

int ck_step(u32 *done, u32 *total)
{
	static int (*const step[CK_N])(u32 *, u32 *) = {
		firmware_step, cal_step, disk_step, memory_step, fpga_step, wifi_step };
	int r;

	*done = 0, *total = 1;
	if (cur < 0)
		return 0;
	r = step[cur](done, total);
	if (!r)
		cur = -1;
	return r;
}

void ck_abort(void)
{
	if (cur < 0)
		return;
	if (cur == CK_DISK)
		bk_abort();
	res[cur].res = CKR_NONE;
	res[cur].why[0] = 0;
	cur = -1;
}
