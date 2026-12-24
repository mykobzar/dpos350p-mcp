/* State of the screens of "Service": touch and measurements in, sv_state (service_ui.h) out.  No registers here: the flash,
 * the disk and the checks are reached only through nor.h, bkdisk.h and checks.h, so this file runs in tests on the PC.
 * One call of sv_app_step() does at most one short piece of background work; the caller redraws when app.s or app.t changed. */
#ifndef SV_APP_H
#define SV_APP_H
#include "hw.h"
#include "nor.h"
#include "bkdisk.h"
#include "checks.h"
#include "calfile.h"
#include "service_ui.h"
#if SV_LEVEL >= 3
#include "calrestore.h"
#endif

#define SV_APP_VERSION "1.0"
#define SV_CHUNK 65536u                         /* flash bytes read per step */
#define SV_BATT_USB_MIN 20u                     /* percent: below this USB stays off */
#define SV_NOR_WAIT_MS 10000u                   /* the flash bus stays taken longer than this: give up */
#define SV_BATT_FLASH_MIN 40u                   /* percent: below this no Restore and no Recovery */
#define SV_HOLD_MS 800u                         /* a dangerous action: the button must be held this long */
#define SV_HOLD_TICK_MS 100u                    /* one turn of the loop counts at most this much of it: a stall is no holding */
#define SV_TOUCH_IDLE_MS 10000u                 /* the touch test ends after this time without a touch */

struct sv_env {
	int (*stock_design)(void);                  /* 1: the stock FPGA design is identified right now (Exit may restart) */
	const char *loader;                         /* build string of the loader, "" or 0: not known */
	const u32 *sid;                             /* CPU serial number, 4 words, or 0 */
	u8 *image;                                  /* flash image buffer, aligned to 4 */
	u32 image_cap;                              /* >= CK_IMAGE_BYTES; NOR_MAX_BYTES to back up any chip */
	u8 *chunk;                                  /* SV_CHUNK bytes of scratch, aligned to 4 */
};

struct sv_in {
	u32 now_ms;
	u8 down; u16 x, y;                          /* touch, screen coordinates */
	u8 touch_bad;                               /* the last reading of the touch panel failed: `down` is an old value */
	u8 batt_pct; u32 batt_mv;                   /* mv = 0: not measured yet */
	u8 charging;                                /* 0 no, 1 yes, 2 not known */
	u8 batt_empty;                              /* the empty-battery countdown runs */
	u8 usb_ready;                               /* a host has configured the device */
};

/* RESTART: draw, turn USB off, reset the CPU.  RECOVERY: draw, turn USB off, rec_enter(); if it returns, sv_app_recovery_failed().
 * Both come only from a touch, RECOVERY only from a held one. */
enum { SV_ACT_NONE, SV_ACT_RESTART, SV_ACT_RECOVERY };

/* texts that sv_state points to */
struct sv_text {
	char loader[20], chip[48], size[24], wifi[24], fw[24], volts[12];
	char last_full[13], last_cal[13], free_space[16], file[13];
};

typedef struct sv_app {
	struct sv_env env;
	sv_state s;
	struct sv_text t;
	/* touch */
	u8 down, usb_seen; u16 lx, ly; u32 touch_ms, now, dt, held_ms;
	/* device facts */
	struct nor_info nor; u8 nor_state;          /* 0 not read yet, 1 read, 2 the flash bus could not be used */
	u8 nor_waiting;                             /* the flash bus is taken since nor_wait */
	u8 fw_tried, fw_res, wifi_tried, wifi_res, charging, need_scan;
	u32 batt_mv; u8 batt_pct;
	/* background job */
	u8 job, stage, row;                         /* JOB_* of sv_app.c */
	u32 pos, total, bad_bytes, bad_blocks, nor_wait;
	struct bk_part part;
	char note[640];
	char bat_why[40];
	/* restore */
	u8 need_list, cal_broken;                   /* cal_broken: a restore stopped after the first erase */
	int list_rc;                                /* CRE_* of reading the list */
	/* copy to the PC */
	u32 copy_pos, copy_end; u8 copy_pass, copy_started;
} sv_app;

void sv_app_init(sv_app *a, const struct sv_env *env, u32 now_ms);
int  sv_app_step(sv_app *a, const struct sv_in *in);        /* SV_ACT_* */
int  sv_app_usb_wanted(const sv_app *a);
int  sv_app_may_switch_off(const sv_app *a);                /* 0: the calibration is being written, an empty battery must wait */
void sv_app_stop(sv_app *a);                                /* before switching off: an unfinished file is removed */
void sv_app_recovery_failed(sv_app *a, const char *text, int must_switch_off);     /* rec_enter() returned */

/* for the USB commands (sv_cmd.c) */
void sv_cmd_init(sv_app *a);
int  sv_app_nor_read(sv_app *a, u32 addr, u32 n, u8 *dst);  /* 0, or E_RANGE / E_BUSY / E_STATE of proto.h */
int  sv_app_json(const sv_app *a, int report, char *out, u32 cap);    /* length, -1: does not fit */
int  sv_app_result(sv_app *a, int bad);                     /* 0, or E_STATE */
#endif
