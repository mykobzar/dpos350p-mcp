/* Stage 0 of the stock-patch variants "factory firmware + old app" (design: the stock-patch design §7.2, revised there). Patched by tools/mkpatch.py into the same cave as loader.c and
 * reached through the same hook (main loop: bl ui_dispatch -> bl 0x40093f00).
 *
 * It never reads the disk. The loader 2.5.0 restart routine has already put the whole app file (header v2 + payload, exactly as
 * the file /apps/NAME.BIN of the launcher r7j era) at APP_FILE as block BLOB0.DAT of the stock-patch folder. After WAIT_FRAMES
 * frames without a touch this code does what the launcher r7j start_app() did (patch/plugin/launcher.c): checks the v2 header,
 * copies the payload to its load address 0x43800000, checks the 32-bit word sum there, cleans the D-cache, invalidates the
 * I-cache and branch predictor, calls init(); from then on it calls the returned poll() once per frame before ui_dispatch().
 * Any check failing, a touch during the first frames, or init() returning 0 -> the factory firmware simply goes on.
 * No peripheral register is accessed here. */
#include "fw.h"

#define APP_FILE      0x43100000u      /* block destination (block zone 0x430F0000..0x437FFFFF of loader 2.5.0) */
#define APP_FILE_MAX  0x000F0000u      /* header + payload stay inside 0x43100000..0x431EFFFF */
#define APP_MAGIC     0x50434d44u      /* "DMCP" */
#define APP_VERSION   2u
#define APP_LOAD      0x43800000u      /* app.ld origin: where the launcher put every app */
#define APP_HI        0x43ff0000u      /* app region end (launcher.c APP_HI) */
#define WAIT_FRAMES   60

struct app_hdr {                       /* header v2 (tools/mkplugin.py app): plugin header + name */
	u32 magic, hdr_version, load_addr, size, entry, sum, fw_tag, flags;
	char name[32];
};

typedef void (*poll_fn)(void);
typedef poll_fn (*init_fn)(void);

#define dcache_clean_all ((void (*)(void))FW_DCACHE_CLEAN)
#define ui_dispatch      ((void (*)(void))FW_UI_DISPATCH)

/* Kept in .data so the zero initial values are part of the patched image (as in loader.c). */
static u32 frames __attribute__((section(".data")));
static u32 done __attribute__((section(".data")));
static poll_fn poll __attribute__((section(".data")));

static void try_start(void)
{
	const struct app_hdr *h = (const struct app_hdr *)APP_FILE;
	const volatile u32 *src = (const volatile u32 *)(APP_FILE + sizeof *h);
	volatile u32 *dst = (volatile u32 *)APP_LOAD;
	u32 size = h->size, entry = h->entry, i, sum = 0;

	if (h->magic != APP_MAGIC || h->hdr_version != APP_VERSION || h->load_addr != APP_LOAD ||
	    size == 0 || (size & 3) || size > APP_FILE_MAX - sizeof *h || APP_LOAD + size > APP_HI || entry >= size)
		return;
	for (i = 0; i < size / 4; i++)
		dst[i] = src[i];
	for (i = 0; i < size / 4; i++)
		sum += dst[i];
	if (sum != h->sum)
		return;
	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n"
		"mcr p15, 0, r0, c7, c5, 0\n"   /* ICIALLU */
		"mcr p15, 0, r0, c7, c5, 6\n"   /* BPIALL  */
		"dsb\n"
		"isb\n" ::: "r0", "memory");
	poll = ((init_fn)(APP_LOAD + entry))();
}

void loader_hook(void)
{
	if (!done) {
		if (*(volatile u8 *)FW_TOUCH_EVENT == 1)
			done = 1;              /* touched during boot: stay factory */
		else if (++frames >= WAIT_FRAMES) {
			done = 1;
			try_start();
		}
	} else if (poll) {
		poll();
	}
	ui_dispatch();
}
