/* Writing the calibration file to the device disk — the executor of Ch-013 §9 as of F1.4-Z (2026-12-03):
 * FatFs (ChaN R0.16 + the author's patches 1, 2; mcpscope/tools/c1/app/ff/SOURCE.md) over our own SDC0 driver (sdmmc.c).
 * The limiter is this layer before every FatFs call: one file /apps/<folder>/CAL/<SID>_<build>.cal and its .new,
 * four actions (write .new; read .new; replace the file with a copy of .new — like the installer, then delete .new;
 * delete our own .new). Any other path, open mode or action — refused without touching the disk. */
#ifndef CALDISK_H
#define CALDISK_H
#include "hw.h"

enum { CD_OK = 0, CD_PATH = -1, CD_REFUSED = -2, CD_DISK = -3, CD_FS = -4, CD_IO = -5, CD_CHECK = -6, CD_SIZE = -7 };

/* Limiter actions and operations */
enum { CDA_NONE = 0, CDA_WRITE_NEW = 1, CDA_READ_NEW = 2, CDA_REPLACE = 3, CDA_REMOVE_NEW = 4 };
enum { CDO_OPEN_READ = 1, CDO_OPEN_CREATE = 2, CDO_UNLINK = 3 };

/* Bind the single file: app folder (1–8 characters A–Z 0–9 _) and name "CAL/<32 HEX>_<8 HEX>.cal".
 * → CD_OK or CD_PATH (and everything else is refused until a successful bind). */
int caldisk_bind(const char *app_dir, const char *rel);
void caldisk_unbind(void);

int caldisk_write_new(const u8 *p, u32 n);
int caldisk_read_new(u8 *p, u32 cap, u32 *n);
int caldisk_replace(void);                      /* copy .new over the file, read back (two attempts), then delete .new */
int caldisk_remove_new(void);                   /* no .new — CD_OK too */

/* Limiter (visible for checks on the PC): whether operation op on path path is allowed in action act. → 1 yes, 0 no. */
int cdg_permit(u32 act, u32 op, const char *path);
u32 caldisk_refusals(void);                     /* how many times the limiter refused since start */
const char *caldisk_why(void);                  /* text of the last error (≤ 60 characters) */

#endif
