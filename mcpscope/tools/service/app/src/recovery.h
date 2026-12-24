/* Recovery mode: the way from the app into the USB recovery mode of the CPU ("FEL").
 *
 * The flash chip is put to sleep (deep power-down, 0xB9) and the CPU is reset by the watchdog; its boot ROM then finds no
 * flash and waits for the PC over USB.  The flash wakes by 0xAB (app/fel/, pc/service_recovery.py) or by a power cycle.
 * Nothing is written to the flash.  This file can send the two commands 0xB9 and 0xAB and no other; reading goes through nor.h.
 *
 * Only after a held press of the person on the screen, never from a PC command. */
#ifndef SV_RECOVERY_H
#define SV_RECOVERY_H
#include "hw.h"

struct rec_env {
	int  (*stock_design)(void);                 /* 1: the stock FPGA design is identified right now */
	int  (*link_busy)(void);                    /* 1: an exchange with the Wi-Fi module is open or its check runs */
	int  (*disk_busy)(void);                    /* 1: a disk job is not finished (bk_busy) */
	void (*reset)(void);                        /* sys_reset(): watchdog, whole system; does not return */
};

enum {
	REC_OK = 0,
	REC_E_DISK = -1,                            /* a disk job is not finished */
	REC_E_USB = -2,                             /* the USB controller still runs: call usb_deinit() first */
	REC_E_DESIGN = -3,                          /* another FPGA design, or none identified: the stock firmware would hang later */
	REC_E_LINK = -4,                            /* the Wi-Fi module is in use, or its reply window did not close in time */
	REC_E_CHIP = -5,                            /* the flash gives no stable code before the sleep: nothing was sent */
	REC_E_AWAKE = -6,                           /* the flash still answers after 0xB9: no reset, it was sent 0xAB */
	REC_E_BUS = -7,                             /* transfer error; no reset; 0xAB was sent if 0xB9 had been */
	REC_E_RESET = -8                            /* the reset did not happen; the flash was sent 0xAB */
};

#define REC_WINDOW_MS 4000u                     /* longest wait for the reply window (3025 ms, nor.h) */

int rec_check(const struct rec_env *e);         /* conditions only, touches nothing: REC_OK or the first that fails */
int rec_enter(const struct rec_env *e);         /* checks again, then enters.  Does not return on success, else REC_E_*;
                                                 * takes at most about 5 s, feeds the watchdog; draw the last screen before */
const char *rec_text(int code);                 /* for the screen, under "Recovery mode did not start": what to do */
int rec_must_switch_off(int code);              /* 1: the flash may still sleep; no restart, only switching off with USB unplugged */
#endif
