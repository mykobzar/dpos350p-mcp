/* mcpscope loader, stage L1: shared definitions of the logic built both for the device and for the PC.
 * Per the loader spec (commands, image descriptor). The layout of the new commands and the image descriptor - S8-O3 (written in L1, L1-A).
 * The including file defines u8/u32/u64, REG32/REG8, FW_TICK_MS, ff_* (FW_F_*), FIL_*, FA_* - as for files.c r7j. */
#pragma once

/* ---- loader image descriptor (per the loader spec) ---- */
#define LDR_DESC_MAGIC      0x31444C44u        /* "DLD1" */
#define LDR_DESC_CHECK_BASE 0xD1D1D1D1u        /* check = BASE - sum of words 0...8 (like DAX1, fw/core/bootinfo_abi.h:10) */
#define LDR_DESC_WORDS      10u                /* 40 bytes */
#define LDR_DESC_SCAN       4096u              /* the descriptor lies within the first 4096 bytes of the body (loader.ld places it right
                                                    after plugin_init); searched on 4-byte boundaries */
struct ldr_desc {
	u32 magic;                                 /* LDR_DESC_MAGIC */
	u32 size;                                  /* 40 */
	u32 version;                               /* 0xMMmmpppp: high byte - major, then minor, low 16 bits - patch */
	u32 build[4];                              /* build string, ASCII, zero-padded (16 bytes, no mandatory NUL) */
	u32 flags;                                 /* 0 */
	u32 reserved;                              /* 0 */
	u32 check;                                 /* LDR_DESC_CHECK_BASE - sum of words 0...8 */
};

/* ---- loader file (per the disk spec: Zap-4) ---- */
#define LDR_FILE "/DPOSMCP.BIN"                /* what the initial stage reads (patch/loader/loader.c:7) */
#define LDR_NEW  "/DPOSMCP.BIN.new"            /* temporary file (per the loader spec, update step 3) */
#define IMG_MAGIC   0x50434d44u                /* "DMCP" (loader.c:8) */
#define IMG_LOAD    0x43100000u                /* loader.c:9 */
#define IMG_MAX     0x00800000u                /* loader.c:10 */

/* What was checked in the image file (step 4) and what was shown to the operator. */
struct img_info {
	u32 len, crc;                              /* file length and CRC-32 of the whole file (like FILE_CRC) */
	u32 size, sum, entry;                      /* header fields */
	u32 has_desc, version;                     /* descriptor: present / version */
	char build[17];                            /* build string + NUL */
};
enum { IMG_OK = 0, IMG_NO_FILE = 1, IMG_BAD = 2, IMG_IO = 3 };

/* ---- loader mode (per the loader spec, Usl-1; M-2) ---- */
enum { LDR_MENU = 0, LDR_FACTORY = 1, LDR_APP = 2 };

/* ---- update state machine (per the loader spec) ---- */
enum { UPD_NONE = 0, UPD_WAIT = 1, UPD_DECLINED = 2, UPD_TIMEOUT = 3, UPD_REPLACING = 4, UPD_DONE = 5,
       UPD_FAIL_COPY = 6, UPD_FAIL_COND = 7 };
enum { UPH_FREE = 0, UPH_SHOWN = 1 };          /* inside UPD_WAIT: waiting for a free screen / question on screen */
/* LOADER_UPDATE refusal reasons (detail field of the reply) and UPD_FAIL_COND */
enum { UR_OK = 0, UR_NOT_MENU = 1, UR_BUSY = 2, UR_COOLDOWN = 3, UR_BATT_LOW = 4, UR_BATT_UNKNOWN = 5,
       UR_NO_FILE = 6, UR_BAD_FILE = 7, UR_IO = 8, UR_NO_SPACE = 9 };
/* UPD_FAIL_COPY outcome flags: whether the loader file and the temporary file are intact */
#define UF_FILE_OLD   1u                       /* /DPOSMCP.BIN matched the old one (length and CRC-32) */
#define UF_FILE_NEW   2u                       /* /DPOSMCP.BIN matched the new one (the one shown) */
#define UF_TMP_OK     4u                       /* the temporary file is intact (matched the one shown) */
#define UF_TMP_LEFT   8u                       /* (on success) failed to delete the temporary file */
#define UF_OLD_KNOWN 16u                       /* length and CRC of the old file were read at request time */

#define UPD_ANSWER_MS   60000u                 /* "How long it waits: 60 seconds" */
#define UPD_COOLDOWN_MS 60000u                 /* "a new question - not earlier than in 60 s" */
#define UPD_FREE_MS       500u                 /* "wait until it is lifted, and another 0.5 s" */
#define UPD_IGNORE_MS    1000u                 /* "touches are not accepted during the first second" */
#define UPD_HOLD_MS      2000u                 /* "holding the button for 2 seconds in a row" */
#define LDR_BATT_MIN        4u                 /* per the loader spec, Usl-3; S6 */
#define LDR_BATT_UNKNOWN 0xFFu

/* question buttons (screen 1022 x 600; "at different edges of the screen") */
#define UB_Y      470
#define UB_H      110
#define UB_W      300
#define UB_OK_X    20
#define UB_NO_X   (1022 - 20 - UB_W)

enum { CH_USB = 0, CH_WIFI = 1 };              /* request channel (in L1 there is only USB) */

/* new commands (per the loader spec) */
#define C_LOADER_UPDATE      0x0520
#define C_LOADER_UPDATE_STAT 0x0521
#define UPD_STAT_LEN 72u
