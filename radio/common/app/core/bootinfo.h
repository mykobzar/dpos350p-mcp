/* Boot information from the launcher (C4, dpos350p/docs/57_loader_c4.md §3): what the launcher loaded and left for the app.
 * bootinfo_init() at start (before mem_alloc hands anything out); without a valid block the app runs as before (old launcher,
 * no FPGA/calibration step). */
#pragma once
#include "hw.h"
#include "bootinfo_abi.h"

/* The app's own descriptor (57 §2), put into the image with APP_DESCRIPTOR(...) in one source of the app. */
#define APP_DESCRIPTOR(usercode, flags_, caps_)                                                                 \
	__attribute__((used, aligned(4))) const struct app_desc app_desc = {                                     \
		APPDESC_MAGIC, BOOTINFO_CONTRACT, sizeof(struct app_desc), (usercode), (flags_), (caps_), 0,         \
		APPDESC_CHECK_BASE - (APPDESC_MAGIC + BOOTINFO_CONTRACT + sizeof(struct app_desc) + (usercode) +     \
		                      (flags_) + (caps_)) }
extern const struct app_desc app_desc __attribute__((weak));   /* 0 if the app has none */

enum bootinfo_state {
	BI_NONE = 0,                                /* no block (old launcher) or it was left by an earlier run */
	BI_OK = 1,
	BI_BAD = 2,                                 /* magic present, but CRC/size/contract wrong: ignored */
};

int bootinfo_init(void);                        /* check the block, keep a copy; → enum bootinfo_state */
const struct bootinfo *bootinfo(void);          /* the copy, or 0 unless BI_OK */
int bootinfo_state(void);
const u8 *bootinfo_cal(u32 *len);               /* calibration file bytes in the boot area, 0 if none */
int bootinfo_reserved(u32 addr, u32 len);       /* 1 = [addr, addr+len) overlaps a range the launcher declared used */
u32 bootinfo_pool1_hi(void);                    /* top of pool 1 for mem_alloc: BOOTINFO_ADDR while the area is used */
const char *bootinfo_text(void);                /* one line for the status line / GET_STATUS */
