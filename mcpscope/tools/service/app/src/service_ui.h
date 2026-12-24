/* Screens of the app "Service", drawn with the FNIRSI style kit, class T, 1022 x 600.
 * One function draws every screen from the state; it never changes the state. */
#ifndef SERVICE_UI_H
#define SERVICE_UI_H
#include "fn.h"

/* Version of the app: 1 = Device info, Check all, Backup, Calibration: Save; 2 adds Screen test; 3 adds Calibration: Restore;
 * 4 adds Recovery.  Keys and buttons are not offered below their level; their screens stay here. */
#ifndef SV_LEVEL
#define SV_LEVEL 4
#endif

enum { PG_INFO, PG_CHECK, PG_TEST, PG_BACKUP, PG_CAL, PG_RECOVERY, PG_EXIT, PG_N };
enum { RS_NONE, RS_RUN, RS_OK, RS_FAIL, RS_ABSENT };            /* result of one check */
enum { BK_HOME, BK_SAVE, BK_SAVED, BK_NOSPACE, BK_WAIT, BK_COPY, BK_OK, BK_WARN, BK_LOWBATT,
       BK_SAME, BK_SAVED_BAD, BK_FAILED, BK_LOST };   /* whole flash: to the disk, to the PC */
enum { CL_HOME, CL_SAVED, CL_SAME, CL_LIST, CL_ASK, CL_HOLD, CL_WRITE, CL_DONE, CL_FAIL, CL_NOCHIP, CL_LOWBATT, CL_SAVE, CL_ERROR,
       CL_NOTDONE };                                            /* calibration; NOTDONE: nothing was replaced, s->err tells why */
enum { WR_WRITE, WR_CHECK, WR_SAVE };                           /* CL_WRITE: what is done now */
enum { TS_INTRO, TS_COLOUR, TS_TOUCH, TS_DONE };                /* screen and touch test */
enum { RC_WARN, RC_HOLD, RC_ENTER, RC_LOWBATT, RC_FAILED, RC_UNPLUG };     /* recovery; UNPLUG: only switching off helps */
enum { EX_OFF, EX_RESTART, EX_UNPLUG, EX_CAL };                 /* Exit: switch off, restarting to the loader, unplug and switch off,
                                                                 * the calibration is half written */
enum { SVE_NONE, SVE_DISK, SVE_FILE, SVE_FULL, SVE_CHIP, SVE_SPACE, SVE_SMALL, SVE_UNSTABLE,
       SVE_BACKUP, SVE_SERIAL };                                /* why a save or a restore failed */
enum { CHIP_VERIFIED, CHIP_BAD_WRITE, CHIP_UNKNOWN, CHIP_CHECKING };    /* what is known about writing this chip with xfel */
#define SV_ROWS 7
#define SV_FILES 6
#define SV_COLS 17
#define SV_LINES 10

typedef struct { const char *label, *value; uint8_t rs; } sv_row;
typedef struct {
    uint8_t page, step, usb, batt;                              /* batt: percent */
    sv_row info[SV_ROWS], check[SV_ROWS];
    uint8_t checks_done;                                        /* 0..SV_ROWS */
    uint8_t chip_class;
    uint16_t copied_kb, total_kb; uint8_t pass;                 /* backup: 1 = first read, 2 = second */
    uint8_t touched[SV_LINES][SV_COLS];
    uint16_t colour;                                            /* RGB565 of the test colour */
    uint8_t hold;                                               /* 0..100 of the 800 ms press */
    const char *last_full, *last_cal, *free_space;              /* file names, or "None" */
    struct { const char *name, *note; uint8_t usable, other_fw; } file[SV_FILES]; uint8_t nfiles, sel;   /* calibration files, newest first */
    uint8_t can_restore;                                        /* the list of backups was read: the button Restore acts */
    uint8_t phase;                                              /* WR_* */
    uint8_t changed;                                            /* CL_FAIL: the calibration in the flash is half replaced */
    uint8_t stuck;                                              /* after RC_UNPLUG: no key but Exit */
    const char *why;                                            /* RC_FAILED: what to do */
    uint8_t press;                                              /* SVB_* of the button held down now, lit */
    uint8_t err;                                                /* SVE_* for BK_FAILED, CL_ERROR, CL_NOTDONE, CL_NOCHIP */
    uint8_t empty;                                              /* the battery is empty: the device is about to switch off */
} sv_state;

/* Buttons of the screen as it is now: the drawing and the touch use the same list.  Without a label the page draws the place. */
enum { SVB_NONE, SVB_KEY0, SVB_START = SVB_KEY0 + PG_N, SVB_SAVE_DEV, SVB_COPY_PC, SVB_CAL_SAVE, SVB_CAL_RESTORE,
       SVB_TEST_SCREEN, SVB_TEST_TOUCH, SVB_REPEAT, SVB_DONE,
       SVB_FILE0, SVB_NEXT = SVB_FILE0 + SV_FILES, SVB_CANCEL, SVB_HOLD_RESTORE, SVB_RESTART, SVB_AGAIN, SVB_HOLD_RECOVERY };
#define SV_BTN_MAX 16
struct sv_btn { uint8_t id, off; int16_t x, y, w, h; const char *label; };
int  sv_buttons(const sv_state *s, struct sv_btn *b /* SV_BTN_MAX */);          /* returns the number of buttons */
void sv_screen(fn_ctx *c, void *state);
#endif
