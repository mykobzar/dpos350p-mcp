/* One arbiter for the FPGA acquisition (stream register 0x7E, ring arm, CSI), the bus in CSI mode and the capture memory
 * (docs/58 §8). Every user takes what it needs before it starts; a conflict → E_BUSY with owner_busy_text() saying who
 * holds it and how to free it. An entry ends by owner_release() or by itself when its alive() predicate says 0 (so a
 * module that stops on many paths does not have to release on each of them). Memory ranges are checked against each
 * other and against the R2 record (memmap extents). Single-threaded: all calls from the main loop. */
#pragma once
#include "hw.h"

enum own_who {
	OW_NONE = 0,
	OW_STREAM_CSI,      /* stream source 3: CSI ring in the capture buffer, bus in CSI mode */
	OW_STREAM_BUF,      /* stream source 1 (buffer) / FRAME_READ / ACCUM_READ: reads memory */
	OW_STREAM_REC,      /* stream source 4: reads the R2 record (nested in OW_P2_HOLD) */
	OW_P1,              /* R1 armed/reading: FPGA ring + CSI line reads into its segments */
	OW_P2_REC,          /* R2 recording: CSI ring over the record extents, bus in CSI mode */
	OW_P2_HOLD,         /* R2 record kept in memory */
	OW_P4,              /* R4 accumulation (drives R1 inside) */
	OW_CAPTURE,         /* CAPTURE 0x0F53: one frame into the capture buffer (momentary) */
	OW_BUF_WRITE,       /* BUF_WRITE: PC data into the capture buffer (momentary) */
	OW_BUF_STREAM,      /* BUF_STREAM 0x0F54: memory → ESP */
	OW_AUTOZERO,        /* autozero: stream register + one CSI line per step */
	OW_CHARGE,          /* charge flag read (reg 0x02), momentary */
	OW_REGS,            /* trigger / analog register writes, momentary */
	OW_SERIES,          /* P-9 B1a: series of FAST frames — CSI ring + capture memory; the memory stays held after the end */
	OW_N
};

#define OWN_ACQ   1u        /* exclusive: FPGA acquisition (0x7E, ring, CSI) */
#define OWN_MEM_W 2u        /* writes [lo, hi) */
#define OWN_MEM_R 4u        /* reads [lo, hi) */
#define OWN_REC   8u        /* the range is the R2 record (memmap extents), lo/hi ignored */
#define OWN_REGS  16u       /* short register access: needs the bus not to be in CSI mode */

/* Take (or renew) an entry for who. alive: 0 = until owner_release. → OW_NONE (0) granted, else the conflicting owner. */
int owner_take(int who, u32 what, u32 lo, u32 hi, int (*alive)(void));
/* Check only (momentary users: CAPTURE, BUF_WRITE, charge flag, register writes). → 0 or the conflicting owner. */
int owner_check(int who, u32 what, u32 lo, u32 hi);
void owner_release(int who);
int owner_holder(u32 what);                 /* first live owner holding any of what (OWN_ACQ, …), 0 if none */
const char *owner_busy_text(int who);       /* "… holds the FPGA/memory: how to free it" */
int owner_regs_ok(void);                    /* no owner keeps the bus in CSI mode */
int owner_acq_idle(void);                   /* nobody holds the acquisition (charge flag may poll) */
/* E_BUSY + r->text helper for command handlers: → OK or E_BUSY */
struct cmd_result;
int owner_take_cmd(int who, u32 what, u32 lo, u32 hi, int (*alive)(void), struct cmd_result *r);
int owner_check_cmd(int who, u32 what, u32 lo, u32 hi, struct cmd_result *r);
