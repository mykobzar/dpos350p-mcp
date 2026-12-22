/* Receive delay calibration — what is taken from the device (rxcal.h). On the PC a model replaces this file (scen/model/c1model.c).
 *   - FPGA design calibration file: the loader puts CAL/<SID>_<build>.cal into memory and names it in the info block (per the loader spec,
 *     mcpscope/loader/src/ldr_apps.c step 5: bi->cal; bootinfo.c checked the CRC-32 of the copy);
 *   - chip SID: the one by which the loader named and found the file (info block, BI_F_SID);
 *   - charge: protection step × 10 % (batt_level_guard — the lower of two estimates, docs/64);
 *   - disk write (Ch-013; F1.4-Z 2026-12-03; pins — Ch-015): caldisk.c (FatFs R0.16 + SDC0
 *     driver). Here — only binding of the single name: "CAL/<SID of this chip>_<build number>.cal" in the folder
 *     of this app (from the loader info block, and it must be CALW_APP_DIR). The name that came from rxcal.c
 *     is compared with the one rebuilt here; a mismatch — refusal, the disk is not touched. Only rxcal_store_run calls it (command
 *     RXCAL, after the charge check ≥ 40 %). */
#include "hw.h"
#include "rxcal.h"
#include "bootinfo.h"
#include "caldisk.h"
#include "fpga_cmds.h"

#define CALW_APP_DIR "C1TEST"         /* folder of this app (build.py APP_DIR) */
#define BI_APP_DIR_OFF 272u           /* char app_dir[16] of the L3 loader info block (mcpscope/loader/src/ldr_apps.h:109) */

const u8 *rxcal_boot_file(u32 *len) { return bootinfo_cal(len); }

int rxcal_boot_sid(u32 sid[4])
{
	const struct bootinfo *bi = bootinfo();
	if (!bi || !(bi->flags & BI_F_SID))
		return -1;
	for (u32 i = 0; i < 4; i++)
		sid[i] = bi->sid[i];
	return 0;
}

/* App folder from the info block: exactly CALW_APP_DIR (16 bytes, with the zero within) — otherwise 0. */
static const char *app_dir(void)
{
	static const char want[] = CALW_APP_DIR;
	const struct bootinfo *bi = bootinfo();
	const char *d;
	u32 i;

	if (!bi)
		return 0;
	d = (const char *)bi + BI_APP_DIR_OFF;
	for (i = 0; i < sizeof want; i++)
		if (d[i] != want[i])
			return 0;
	return d;
}

/* Name from rxcal.c = the one rebuilt here from the SID and build number (as build_now() in rxcal.c) — then bind. */
static int bind(const char *name)
{
	u32 sid[4], i, a, b;
	char want[64];
	const char *dir = app_dir();

	caldisk_unbind();
	if (!dir || rxcal_boot_sid(sid))
		return -1;
	b = rxcal_boot_build();                          /* 32-bit build number, as build_now() in rxcal.c */
	a = fpga_armed_usercode();
	if (!a || !b || (b & 0xFFFFu) != a)
		return -1;
	rxcal_name(want, sizeof want, sid, b);
	for (i = 0; want[i] && want[i] == name[i]; i++)
		;
	if (want[i] != name[i])
		return -1;
	return caldisk_bind(dir, name) == CD_OK ? 0 : -1;
}

static int d_write_new(const char *name, const u8 *p, u32 n) { return bind(name) || caldisk_write_new(p, n) ? -1 : 0; }
static int d_read_new(const char *name, u8 *p, u32 cap, u32 *n) { return bind(name) || caldisk_read_new(p, cap, n) ? -1 : 0; }
static int d_replace(const char *name) { return bind(name) || caldisk_replace() ? -1 : 0; }
static int d_remove_new(const char *name) { return bind(name) || caldisk_remove_new() ? -1 : 0; }
static const struct rxcal_store dev_store = { d_write_new, d_read_new, d_replace, d_remove_new };

/* There is an info block with the SID and this app's folder — there is a write executor; none — 0 (RXW_NO_STORE, nothing is written). */
const struct rxcal_store *rxcal_store_get(void)
{
	u32 sid[4];
	return app_dir() && !rxcal_boot_sid(sid) ? &dev_store : 0;
}

u32 rxcal_batt_pct(void) { return batt_level_guard() * 10u; }

u32 rxcal_boot_build(void)                                  /* ldr_apps.c: file name — a_hex(d->build, 8), bi->fpga_usercode = d->build */
{
	const struct bootinfo *bi = bootinfo();
	return bi ? bi->fpga_usercode : 0;
}
