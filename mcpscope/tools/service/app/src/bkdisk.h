/* /BACKUP/ on the internal disk; the only code of the app that writes to the disk.
 * FatFs from tools/c1/app/ff over sv_sd.c.  It holds the disk functions of FatFs, so core/caldisk.c must not be linked.
 *
 * Paths: /BACKUP and /BACKUP/{FLASH,CAL}nnn.{BIN,TXT,TMP} with nnn = 001..999, checked by bkg_permit() before every call that
 * takes a path.  Writing goes only into a new nnn.TMP; .BIN and .TXT are never opened for writing, renamed or deleted.
 * nnn is one more than the highest number in use, so the newest file has the highest number.
 *
 * Final name: after the .TMP was closed, read back and compared, its three extension letters are changed in the directory sector.
 * f_rename() is not used on purpose: it writes the new entry and then deletes the old one, and if they lie in different sectors a
 * power cut between them leaves two names for one chain; deleting the left-over .TMP would then destroy the finished backup.
 *
 * Before the first write of a save (deleting a left-over, making the folder or the file) the whole file system is checked by reading:
 * boot sector, both copies of the FAT, every folder, every chain.  Any damage ends the save with BKE_FS and nothing written.  The disk
 * check uses the same code.
 *
 * bk_scan, bk_same_step, bk_save_*, bk_check_step: one job at a time, bk_abort() ends it.  A step works for about 25 ms; the
 * first one of a job also starts the card (typically 25 ms more, by the SD specification up to 1 s; the watchdog is fed). */
#ifndef SV_BKDISK_H
#define SV_BKDISK_H
#include "hw.h"

enum { BKK_FLASH, BKK_CAL };
enum { BKE_OK = 0, BKE_DISK = -1, BKE_FS = -2, BKE_SPACE = -3, BKE_IO = -4, BKE_VERIFY = -5, BKE_FULL = -6 /* 999 used */ };
struct bk_part { const u8 *p; u32 n; };
#define BK_PARTS 4u                             /* at most; the data must stay unchanged until the job ends */

int  bk_scan(char last_flash[13], char last_cal[13], u32 *free_kb);                    /* "" = none */
int  bk_same(int kind, const struct bk_part *part, u32 parts);                         /* 1: equal to the newest file of this kind */
int  bk_same_step(int kind, const struct bk_part *part, u32 parts, u32 *done, u32 *total);  /* 2 more, 1 equal, 0 not equal or an error */
int  bk_save_begin(int kind, const struct bk_part *part, u32 parts, const char *note); /* note: text of FLASHnnn.TXT, or 0 */
int  bk_save_step(u32 *done, u32 *total, int *verifying);                              /* 1 more, 0 finished, <0 BKE_* */
const char *bk_name(void);                                                             /* "FLASH003.BIN" */
u32  bk_file_num(const char *name, int kind);                                          /* nnn of {FLASH,CAL}nnn.BIN in any case, or 0 */
int  bk_check_step(u32 *done, u32 *total, u32 *bad);                                   /* disk check, reading only; 1/0/<0 */

int  bk_busy(void);
void bk_abort(void);                            /* a save that was not finished leaves no file */
const char *bk_why(void);                       /* short text of the last error or remark, "" = nothing */

/* The guard, visible for the tests. to: only for BKO_FINAL. */
enum { BKO_LIST, BKO_MKDIR, BKO_READ, BKO_CREATE, BKO_DELETE, BKO_FINAL };
int  bkg_permit(u32 op, const char *path, const char *to);
#endif
