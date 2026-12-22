/* Boot information from the launcher, C4 (bootinfo.h, dpos350p/docs/57_loader_c4.md §3).
 * The block lies in DRAM at BOOTINFO_ADDR, written by the launcher just before the jump. A copy is taken at start and the
 * magic in DRAM is cleared, so a later start without the C4 launcher (or after a watchdog reset into the menu and an old
 * launcher) does not see a stale block. Calibration bytes stay where the launcher put them (BOOTINFO_DATA..): the area is
 * reported by bootinfo_pool1_hi()/bootinfo_reserved() so that mem_alloc does not hand it out. */
#include "bootinfo.h"
#include "proto.h"

static struct bootinfo bi;
static int bi_state;
static char bi_line[96];

static int range_ok(const struct bi_range *r, u32 lo, u32 hi)
{
	return r->len == 0 || (r->addr >= lo && r->addr < hi && r->len <= hi - r->addr);
}

int bootinfo_init(void)
{
	volatile struct bootinfo *p = (volatile struct bootinfo *)BOOTINFO_ADDR;
	u32 crc;

	bi_state = BI_NONE;
	memset(&bi, 0, sizeof bi);
	if (p->magic != BOOTINFO_MAGIC)
		return bi_state;
	memcpy(&bi, (const void *)BOOTINFO_ADDR, sizeof bi);
	p->magic = 0;                                   /* used once */
	bi_state = BI_BAD;
	if (bi.contract != BOOTINFO_CONTRACT || bi.size != BOOTINFO_SIZE || bi.n_used > BI_MAX_USED)
		return bi_state;
	crc = proto_crc32((const u8 *)&bi + 16, BOOTINFO_SIZE - 16);
	if (crc != bi.crc)
		return bi_state;
	if (!range_ok(&bi.cal, BOOTINFO_DATA, BOOTINFO_END) || !range_ok(&bi.app, 0x43800000u, 0x43ff0000u))
		return bi_state;
	if (bi.cal.len && proto_crc32((const u8 *)bi.cal.addr, bi.cal.len) != bi.cal_crc)
		return bi_state;                            /* overwritten between the launcher and here */
	bi.launcher[15] = 0;
	bi.app_path[47] = 0;
	/* the launcher checked the design against this app's descriptor; a block written for another image is not ours
	 * (also keeps app_desc in the image under --gc-sections) */
	if (&app_desc && bi.fpga_usercode != app_desc.fpga_usercode)
		return bi_state;
	bi_state = BI_OK;
	return bi_state;
}

const struct bootinfo *bootinfo(void) { return bi_state == BI_OK ? &bi : 0; }
int bootinfo_state(void) { return bi_state; }

const u8 *bootinfo_cal(u32 *len)
{
	if (bi_state != BI_OK || !(bi.flags & BI_F_CAL) || !bi.cal.len) {
		if (len)
			*len = 0;
		return 0;
	}
	if (len)
		*len = bi.cal.len;
	return (const u8 *)bi.cal.addr;
}

int bootinfo_reserved(u32 addr, u32 len)
{
	if (bi_state != BI_OK)
		return 0;
	for (u32 i = 0; i < bi.n_used; i++) {
		const struct bi_range *r = &bi.used[i];
		if (r->len && addr < r->addr + r->len && r->addr < addr + len)
			return 1;
	}
	return 0;
}

u32 bootinfo_pool1_hi(void)
{
	return bi_state == BI_OK && bootinfo_reserved(BOOTINFO_ADDR, BOOTINFO_END - BOOTINFO_ADDR) ? BOOTINFO_ADDR
	                                                                                         : MEM_POOL1_HI;
}

const char *bootinfo_text(void)
{
	if (bi_state == BI_NONE)
		return "boot: no info (old launcher)";
	if (bi_state == BI_BAD)
		return "boot: info block invalid, ignored";
	ksnprintf(bi_line, sizeof bi_line, "boot: %s, fpga %04X%s%s, cal %s", bi.launcher, bi.fpga_usercode & 0xffff,
	          bi.flags & BI_F_FPGA_LOADED ? " loaded" : "", bi.flags & BI_F_FPGA_SIG ? " sig" : "",
	          bi.flags & BI_F_CAL ? "yes" : "none");
	return bi_line;
}
