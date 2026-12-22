/* Stage-0 loader patched into a 4 KB zero gap of the stock image (0x40093f00).
 * Replaces the main-loop call to ui_dispatch(): after ~60 frames without any touch
 * it loads /DPOSMCP.BIN into free DRAM once, then calls the plugin's poll() every frame.
 * Touching the screen during the first frames skips loading (recovery path). */
#include "fw.h"

#define PLUGIN_PATH   "/DPOSMCP.BIN"
#define PLUGIN_MAGIC  0x50434d44u      /* "DMCP" */
#define PLUGIN_LOAD   0x43100000u      /* free DRAM above stacks (0x43068d28..0x44000000) */
#define PLUGIN_MAX    0x00800000u
#define FIL_BUF       ((void *)0x430f0000u)
#define WAIT_FRAMES   60

struct plugin_hdr {
	u32 magic;
	u32 hdr_version;
	u32 load_addr;
	u32 size;      /* bytes after the header */
	u32 entry;     /* offset of init() within the payload */
	u32 sum;       /* 32-bit sum of payload words */
	u32 fw_tag;    /* informational: stock fw id the plugin was built for */
	u32 flags;
};

typedef void (*poll_fn)(void);
typedef poll_fn (*init_fn)(void);

#define f_open   ((int (*)(void *, const char *, u8))FW_F_OPEN)
#define f_read   ((int (*)(void *, void *, u32, u32 *))FW_F_READ)
#define f_close  ((int (*)(void *))FW_F_CLOSE)
#define dcache_clean_all ((void (*)(void))FW_DCACHE_CLEAN)
#define ui_dispatch      ((void (*)(void))FW_UI_DISPATCH)

/* Kept in .data so the zero initial values are part of the patched image. */
static u32 frames __attribute__((section(".data")));
static u32 done __attribute__((section(".data")));
static poll_fn poll __attribute__((section(".data")));

static void try_load(void)
{
	struct plugin_hdr h;
	u32 br, i, sum = 0;
	u32 *p = (u32 *)PLUGIN_LOAD;

	if (f_open(FIL_BUF, PLUGIN_PATH, FA_READ) != 0)
		return;
	if (f_read(FIL_BUF, &h, sizeof h, &br) != 0 || br != sizeof h)
		goto out;
	if (h.magic != PLUGIN_MAGIC || h.load_addr != PLUGIN_LOAD ||
	    h.size == 0 || h.size > PLUGIN_MAX || (h.size & 3) || h.entry >= h.size)
		goto out;
	if (f_read(FIL_BUF, p, h.size, &br) != 0 || br != h.size)
		goto out;
	for (i = 0; i < h.size / 4; i++)
		sum += p[i];
	if (sum != h.sum)
		goto out;
	f_close(FIL_BUF);

	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n"
		"mcr p15, 0, r0, c7, c5, 0\n"   /* ICIALLU */
		"mcr p15, 0, r0, c7, c5, 6\n"   /* BPIALL  */
		"dsb\n"
		"isb\n" ::: "r0", "memory");
	poll = ((init_fn)(PLUGIN_LOAD + h.entry))();
	return;
out:
	f_close(FIL_BUF);
}

void loader_hook(void)
{
	if (!done) {
		if (*(volatile u8 *)FW_TOUCH_EVENT == 1)
			done = 1;              /* touched during boot: stay stock */
		else if (++frames >= WAIT_FRAMES) {
			done = 1;
			try_load();
		}
	} else if (poll) {
		poll();
	}
	ui_dispatch();
}
