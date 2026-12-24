/* Calibration: Restore.  Puts a saved /BACKUP/CALnnn.BIN of this device back into the flash.
 *
 * Use:  cr_init();
 *       cr_list_begin(), cr_list_step() until it is not 1, cr_files()          the screen "Select a backup"
 *       cr_start(name) after the 800 ms press, cr_step() until it is not 1     the restore
 * cr_start() must be called only from the touch screen, never by a USB command.
 *
 * Order of a restore: read the file and check it again; read the current calibration twice; save it to a new CALnnn.BIN, read back
 * by bkdisk.c (not if a file with equal data exists); only then erase, write and compare the sectors that differ, one by one; at
 * the end read the whole area and compare.  A failed sector is tried once more.
 *
 * After a power loss at any place the same call finishes the work: nothing depends on what was done before, the sectors that are
 * already right are left alone.  The state found then is half old and half new; it is saved too, and marked as automatic.
 *
 * Hardware: the flash through nor.h and nor_wr.h, reading files through FatFs with the guard and the disk functions of bkdisk.c,
 * writing files only through bk_save_*().  No bk_*, ck_* or nor_* call of anybody else while cr_busy().
 * A step takes at most 50 ms, except the start of the card. */
#ifndef SV_CALRESTORE_H
#define SV_CALRESTORE_H
#include "hw.h"
#include "nor.h"
#include "calfile.h"

#define CR_FILES      6u
#define CR_BATT_MIN   40u                       /* percent */
#define CR_FILE_BYTES (CAL_HDR_BYTES + CAL_BYTES)
#define CR_WORK_BYTES (2u * CR_FILE_BYTES)

/* Header of the file (calfile.h), one addition inside its zeros: u32 at 112 is 1 in a copy made by a restore. */
#define CR_MARK_AT    112u
#define CR_MARK_AUTO  1u

struct cr_env {
	const u32 *sid;                             /* CPU serial number, 4 words */
	const struct nor_info *nor;                 /* of nor_probe() */
	const u32 *fw_sum;                          /* nine words of struct ck_fw, or 0: not known */
	u8 *work;                                   /* CR_WORK_BYTES, aligned to 4; nobody else may touch it while cr_busy() */
	u32 work_cap;
};

enum { CRF_OK, CRF_DAMAGED, CRF_OTHER_DEVICE, CRF_OTHER_CHIP, CRF_EMPTY };     /* only CRF_OK can be selected */
struct cr_file {
	char name[13];                              /* "CAL003.BIN" */
	u8 state;                                   /* CRF_* */
	u8 same;                                    /* the flash holds this calibration now */
	u8 other_fw;                                /* saved under another firmware, or not known: warn before the confirmation */
	u8 automatic;                               /* the copy made before a restore */
};

enum {
	CRE_OK = 0,
	CRE_BUSY = -1,                              /* a job is running, or no cr_init() */
	CRE_CHIP = -2,                              /* Restore is not available on this chip */
	CRE_READ = -3,                              /* the flash cannot be read reliably; nothing was changed */
	CRE_DISK = -4,                              /* the internal disk or its folder cannot be read; nothing was changed */
	CRE_FILE = -5,                              /* the file is not usable: cr_file_state(); nothing was changed */
	CRE_BATT = -6,                              /* below CR_BATT_MIN or not measured; nothing was changed */
	CRE_SAVE = -7,                              /* the current calibration was not saved: cr_save_error(); nothing was changed */
	CRE_WRITE = -8                              /* writing failed; cr_changed() tells whether the flash was touched */
};
enum { CRP_NONE, CRP_CHECK, CRP_SAVE, CRP_WRITE };

int  cr_init(const struct cr_env *e);           /* 0, CRE_CHIP, or CRE_BUSY (also for unusable arguments) */

/* The newest six files.  Older automatic copies come last in the choice, so they do not push out the user's own files. */
int  cr_list_begin(void);
int  cr_list_step(u32 *done, u32 *total);       /* 1 more, 0 finished, <0 CRE_* */
u32  cr_files(const struct cr_file **f);        /* newest first */

int  cr_start(const char *name);                /* "CAL003.BIN"; 0 or CRE_* */
int  cr_step(u32 batt_pct, u32 *done_kb, u32 *total_kb);       /* 1 more, 0 restored, <0 CRE_*; KB of the sectors to write */
int  cr_abort(void);                            /* 0; CRE_BUSY: writing has begun and must be finished */

int  cr_busy(void);
int  cr_phase(void);                            /* CRP_*: which words the screen shows; no keys act during CRP_WRITE */
int  cr_changed(void);                          /* sectors of the flash erased by the last restore; 0 = the flash is as it was */
int  cr_file_state(void);                       /* CRF_* of the file given to cr_start() */
int  cr_save_error(void);                       /* BKE_* */
const char *cr_copy_name(void);                 /* the file that holds the calibration as it was before; "" = not needed */
const char *cr_why(void);                       /* short text for the PC report, "" = nothing */
#endif
