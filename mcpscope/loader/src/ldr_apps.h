/* App folders, their descriptions and starting an app from a folder — mcpscope loader, stage L3 (task L3-A).
 * Covers: folder layout, name rules, APP.INF, ICON.565, folder states (disk layout spec);
 * the menu, the start (steps 1–7), APP_LIST, APP_START and the info block (loader spec);
 * FPGA design load through the ESP module (ESP module spec); identification and power-key lock (FPGA/CPU spec);
 * the two calibration files (calibration spec).
 * Shared definitions of the logic that is built both for the device (ldr_apps.c + ldr_apps_dev.c inside loader.c) and for the PC
 * (mcpscope/loader/host/l3a/files.c). Where the specs are silent, the choices made are noted at the definitions below. */
#pragma once

/* ---- layout and limits ---- */
#define APPS_ROOT        "/apps"
#define APPS_MAX         32u              /* entries in /apps the loader remembers (not set by the spec — L3-A choice, P-1) */
#define APP_DIR_MAX      8u               /* folder name: 1–8 characters A–Z 0–9 _ */
#define APP_INF_NAME     "APP.INF"
#define APP_INF_MAX      2048u            /* "not more than 2 048 bytes" */
#define APP_NAME_MAX     31u              /* name: 1–31 characters */
#define APP_TEXT_MAX     60u              /* text: up to 60 characters */
#define APP_VERSION_MAX  16u              /* version: up to 16 characters */
#define APP_FNAME_MAX    48u              /* file or folder name: up to 48 characters */
#define APP_PATH_MAX     128u             /* full path: up to 128 bytes */
#define APP_KIND_MAX     15u              /* FPGA design kind in the key design.<KIND> (not set by the spec — L3-A choice, P-4) */
#define APP_DESIGNS_MAX  8u               /* design.* lines in one APP.INF (not set by the spec — L3-A choice, P-1) */
#define APP_ICON_W       48u
#define APP_ICON_H       48u
#define APP_ICON_BYTES   4608u            /* 48 × 48 × 2, RGB565 low byte first, no header */
#define APP_REASON_MAX   47u              /* damage reason — one line on the screen */
/* 3.0.0, menu fields: optional keys of both kinds of folder; a wrong value or file only leaves the field absent */
#define APP_ICON96_BYTES 4608u            /* icon96: 96 × 96, 4 bits a pixel, rows from the top, the left pixel in the high nibble */
#define APP_COLOR_MAX    7u               /* color: 1…7 */
#define APP_DATA_MAX     30u              /* data: 1…30 characters */
#define APP_ABOUT_MAX    4096u            /* about: file of 1…4096 bytes, 0x20…0x7E, LF or CRLF */

/* ---- app firmware: header v2 (tools/mkplugin.py:11-27; patch/plugin/launcher.c:56-64, 121-124, 401-410) ---- */
#define APP_MAGIC        0x50434d44u      /* "DMCP" */
#define APP_HDR_VERSION  2u
#define APP_LO           0x43800000u      /* app area: load_addr >= APP_LO, load_addr + size <= APP_HI */
#define APP_HI           0x43ff0000u
#define APP_HDR_BYTES    64u              /* 8 words + char name[32] */

/* ---- states of an /apps entry ---- */
enum { AS_OK = 0, AS_NO_INF = 1, AS_DAMAGED = 2, AS_OTHER = 3, AS_FACTORY = 4 };
/* state of the FPGA design inside a whole app ("whole, FPGA design unavailable") */
enum { DS_OK = 0, DS_MISSING = 1, DS_LEN = 2, DS_CRC = 3, DS_IO = 4 };
/* entry flags (APP_LIST, flags byte) */
#define AF_ICON      1u                   /* icon present: icon key, file of 4 608 bytes, checksum matches */
#define AF_CAL_REQ   2u                   /* cal=required */
#define AF_TMP       4u                   /* tmp=1 */
#define AF_DIR       8u                   /* the entry is a folder */
#define AF_STOCK_PATCH 16u                /* 2.5.0: kind=stock-patch (stock-patch design §6); also the APP_LIST entry flag 0x10 */

/* ---- 2.5.0: stock-patch folders — a variant of the factory firmware started from RAM, NOR unchanged
 * (the stock-patch design; formats §3.2, §3.3; zones §4.1). Everything specific to a variant is in its files
 * (PATCH.BIN rows, BLOBn.BIN blocks); the loader code below is the same for every variant. ---- */
#define SP_KIND          "stock-patch"
#define SP_BLOBS_MAX     4u
#define SP_PATCH_MAGIC   0x31505344u      /* "DSP1" */
#define SP_BLOB_MAGIC    0x31425344u      /* "DSB1" */
#define SP_FMT_VERSION   1u
#define SP_PATCH_HDR     40u
#define SP_PATCH_MAX     262144u
#define SP_ROWS_MAX      4096u
#define SP_ROW_LEN_MAX   4096u
#define SP_BLOB_HDR      32u
#define SP_BLOB_MAX      0x00600000u
#define SP_EXE_LOAD      0x40000000u      /* BT0 loads the EXE here and jumps to it (bt0.bin 0x6108..0x6110) */
#define SP_EXE_ROW_END   0x400954A4u      /* the tail 0x400954A4..0x400957DF is zeroed by the stock start: rows below it only */
#define SP_EXE_MAX       0x00100000u      /* staging room for the base EXE */
#define SP_NOR_EXE_HDR   0x000A8000u      /* eGON.EXE header in NOR (dpos350p/docs/14_boot_chain.md:27-29) */
#define SP_NOR_EXE       0x000A8020u
#define SP_ZONE_LO       0x430F0000u      /* block zone: the only place a block may be placed */
#define SP_ZONE_HI       0x43800000u
#define SP_STAGE_BASE    0x43800000u      /* staging = the app area, free while the menu is shown */
#define SP_STAGE_PATCH   0x43900000u
#define SP_STAGE_BLOBS   0x43940000u
#define SP_STAGE_END     0x43FF0000u      /* 0x43FF0000: crash record (fw/core/hw.h:127), left alone */
#define SP_RR_CODE       0x43FF8000u      /* restart routine (ldr_stockpatch_dev.c), its move list and stack */
#define SP_RR_CODE_MAX   0x00001000u
#define SP_RR_MOVES      0x43FF9000u
#define SP_RR_STACK      0x43FFC000u
#define SP_TABLE         0x43FFC000u      /* translation table at the same place as BT0 (bt0.bin 0x67E0) */
#define SP_LIVE_CHECK    0x4006A550u      /* A13: stock dcache_clean_all, called by the restart routine (B5) */
#define SP_LIVE_CHECK_N  0xACu            /* 0x4006A550..0x4006A5FB */
#define SP_BATT_MIN      2u               /* 20 % (safety rule: no start below 20 %) */

struct sp_file {
	char path[APP_FNAME_MAX + 1];
	u32 len, crc;                     /* from sum.<path> */
	u32 dst, plen;                    /* block: destination and payload length (after the header check) */
};

/* ---- info block: layout of fw/core/bootinfo_abi.h (BOOTINFO_CONTRACT 1), repeated here because
 * the loader build takes only mcpscope/loader/src (gate.py); the match of offsets with the original is checked by the host build
 * (host/l3a/files.c, _Static_assert). New L3 fields ("new: two calibration files, folder name, FPGA design kind") are in
 * the former reserved area (offset 272), flagged by LBI_F_L3 in flags; the former fields keep their meaning, so
 * BOOTINFO_CONTRACT stays 1 (the layout of the new fields is pending approval). ---- */
#define LBI_ADDR        0x43700000u
#define LBI_DATA        0x43701000u
#define LBI_END         0x43800000u
#define LBI_MAGIC       0x31494244u       /* "DBI1" */
#define LBI_SIZE        512u
#define LBI_CONTRACT    1u
#define LBI_REASON_SCREEN 1u
#define LBI_REASON_PC     2u
#define LBI_F_FPGA_LOADED (1u << 0)
#define LBI_F_FPGA_SIG    (1u << 1)
#define LBI_F_CAL         (1u << 2)       /* FPGA design calibration (<SID>_<build>.cal) was read — field cal, as before */
#define LBI_F_USB_ON      (1u << 3)
#define LBI_F_USB_HOST    (1u << 4)
#define LBI_F_CHARGING    (1u << 5)
#define LBI_F_SID         (1u << 6)
#define LBI_F_L3          (1u << 7)       /* new: L3 fields (offset 272…) are filled */
#define LBI_MAX_USED      8u
/* l3_flags */
#define LBI_L3_CAL_DEV    (1u << 0)       /* device calibration (<SID>_DEVICE.cal) was read — field cal_dev */
#define LBI_L3_CAL_DESIGN (1u << 1)       /* FPGA design calibration was read (same as LBI_F_CAL) */
#define LBI_L3_NO_CAL     (1u << 2)       /* start "without calibration" (start step 5): no calibration file at all */
#define LBI_L3_CAL_REQ    (1u << 3)       /* cal=required in APP.INF */

struct lbi_range { u32 addr, len; };

struct ldr_bootinfo {
	u32 magic;                        /*   0 */
	u32 contract;                     /*   4 */
	u32 size;                         /*   8 */
	u32 crc;                          /*  12 CRC-32 of bytes 16…size-1 */
	char launcher[16];                /*  16 loader build string */
	u32 reason;                       /*  32 */
	u32 tick_ms;                      /*  36 */
	u32 fw_check;                     /*  40 */
	u32 flags;                        /*  44 */
	struct lbi_range app;             /*  48 */
	u32 app_entry;                    /*  56 */
	u32 app_sum;                      /*  60 */
	u32 app_desc_off;                 /*  64 0xFFFFFFFF — the loader does not look for a DAX1 descriptor (the FPGA design comes from APP.INF) */
	char app_path[48];                /*  68 "/apps/<NAME>/<firmware>" (cut to 47 characters) */
	u32 fpga_usercode;                /* 116 build number of the selected FPGA design, 0 — no FPGA design */
	u32 fpga_jtag_usercode;           /* 120 */
	u32 fpga_jtag_status;             /* 124 */
	u32 fpga_image_len;               /* 128 */
	u32 fpga_image_crc;               /* 132 */
	u32 fpga_load_ms;                 /* 136 */
	u8 fpga_id[8];                    /* 140 */
	u8 fpga_sig[8];                   /* 148 */
	struct lbi_range cal;             /* 156 FPGA design calibration */
	u32 cal_crc;                      /* 164 */
	u32 sid[4];                       /* 168 */
	u32 fb_addr;                      /* 184 */
	u16 fb_w, fb_h;                   /* 188 */
	u32 fb_stride;                    /* 192 */
	u32 fb_format;                    /* 196 */
	u32 esp_link;                     /* 200 */
	u32 n_used;                       /* 204 */
	struct lbi_range used[LBI_MAX_USED]; /* 208 */
	/* ---- new in L3 (in the former reserved area, zeros from the former loader) ---- */
	char app_dir[16];                 /* 272 app folder name */
	char design_kind[16];             /* 288 FPGA design kind (key design.<KIND>), "" — no FPGA design */
	struct lbi_range cal_dev;         /* 304 device calibration */
	u32 cal_dev_crc;                  /* 312 */
	u32 l3_flags;                     /* 316 LBI_L3_* */
	u32 reserved[(LBI_SIZE - 320) / 4]; /* 320 zeros */
};
_Static_assert(sizeof(struct ldr_bootinfo) == LBI_SIZE, "bootinfo size");

/* ---- one app (an /apps entry) ---- */
struct app_design {
	char kind[APP_KIND_MAX + 1];
	char path[APP_PATH_MAX];          /* path inside the folder (value of design.<KIND>) */
	u32 len, crc;                     /* from sum.<path> */
	u32 build;                        /* build number from the file name <8 hex>.FPG */
	u8 st;                            /* DS_* — at the last check */
};

struct app_info {
	char dir[APP_FNAME_MAX + 1];      /* entry name in /apps (for "other" — as is, cut) */
	u8 state;                         /* AS_* */
	u8 flags;                         /* AF_* */
	u8 n_designs, dflt;               /* dflt — index of design_default; 0xFF — no FPGA designs */
	char reason[APP_REASON_MAX + 1];  /* damage reason (AS_DAMAGED) */
	char name[APP_NAME_MAX + 1], text[APP_TEXT_MAX + 1], version[APP_VERSION_MAX + 1];
	char fw[APP_FNAME_MAX + 1], icon[APP_FNAME_MAX + 1];
	u32 fw_len, fw_crc, icon_len, icon_crc;
	/* 3.0.0: what the menu shows; set whatever the state, as far as APP.INF was parsed */
	u8 color;                         /* 1…APP_COLOR_MAX; 0 — none */
	u8 has_icon96;                    /* app_icon96[index] holds the checked picture */
	char data[APP_DATA_MAX + 1];      /* "" — none */
	char icon96[APP_FNAME_MAX + 1], about[APP_FNAME_MAX + 1];   /* "" — none */
	u32 icon96_len, icon96_crc, about_len, about_crc;            /* from sum.<path> */
	u32 fw_load, fw_size, fw_entry, fw_sum; /* firmware header (after the check) */
	struct app_design d[APP_DESIGNS_MAX];
	/* 2.5.0, AF_STOCK_PATCH only */
	u32 sp_base_len, sp_base_crc;     /* base=<length>,<CRC-32> of the clean base EXE */
	u8 sp_nblobs;
	struct sp_file sp_patch, sp_blob[SP_BLOBS_MAX];
};

/* ---- start outcome: refusal reason as text (screen, APP_LIST, GET_STATUS) and as a code (reply detail) ---- */
enum { AL_OK = 0, AL_NO_APP = 1, AL_NOT_WHOLE = 2, AL_FW = 3, AL_NO_KIND = 4, AL_DESIGN_FILE = 5, AL_BATT = 6,
       AL_ESP = 7, AL_LOCK = 8, AL_IDENT = 9, AL_CAL = 10, AL_BUSY = 11, AL_LOCK_PENDING = 12, AL_KEY_HELD = 13,
       /* 2.5.0: stock-patch start refusals (stock-patch design §6) */
       AL_SP_FPGA = 14, AL_SP_ISO = 15, AL_SP_STATE = 16, AL_SP_NOR = 17, AL_SP_BASE = 18, AL_SP_ROW = 19, AL_SP_RESULT = 20 };
/* L4-B: AL_KEY_HELD (13) — "key held": the FPGA design load failed (or the FPGA design does not hold pin 6), the ESP module holds the power
 * key switch, the one who started decides (start refusal detail — the number was chosen by the L4-B author, an addition to the detail list). */

/* ---- exchange with the ESP module during the FPGA design load (frames of kinds 7 and 8, patch/plugin/loader_c4.c:13-52) ---- */
#define AE_OP_STATUS  0u
#define AE_OP_ARM     1u
#define AE_OP_LOAD    2u
#define AE_ST_HAVE    2u
#define AE_ST_ARMED   3u
#define AE_ST_LOADING 4u
#define AE_ST_DONE    5u
#define AE_ST_FAILED  6u
#define AE_E_BUSY     11u
#define AE_IMG_ADDR   0x43200000u         /* place for the FPGA design image (as C4_IMG_ADDR r7j; loader.ld __snap_base) */
#define AE_IMG_MAX    0x00100000u         /* = FL_MAX of the ESP module (loader_c4.c:17) */
#define AE_BUSY_WAIT_MS   15000u
#define AE_BUSY_STEP_MS   250u
#define AE_ANSWER_WAIT_MS 3000u
#define AE_BOOT_WAIT_MS   30000u            /* L4.1 (Ch-011): wait for the ESP module up to 30 s from device power-on (counter FW_TICK_MS);
                                             the ESP module brings up the SPI link 20–25.5 s after power-on (esp/main/main.c ≈2330,
                                             measured on the device: "ESP does not answer" earlier); later — the former 3 s from the request */
#define AE_KEY_MS         0u               /* L4-B: key timeout of frame 8 — 0 (ESP module 0.15.0 does not read the field, FRAMES §7: "the requester
                                             should send 0"; Ch-007). ESP module 0.14.3 takes its own 60 s on 0 (fpgaspi.c:183) */
#define AE_LOAD_WAIT_MS   20000u
#define AE_STATUS_WAIT_MS 3000u
#define AE_BATT_MIN       5u              /* minimum battery level for the FPGA design load (safety rules, start step 3) */
/* ESP module reply (r[0..9] = words 2…11 of the reply frame "DSF1", as c4_reply[2..11] r7j; dpos350p/esp/fw/main/fpgaspi.c:227-229): [0] state, [1] rx_next, [2] length,
 * [3] crc, [4] result, [5] USERCODE over JTAG, [6] JTAG state, [7] load time, [8] stock FPGA design restored,
 * [9] key held */
enum { AR_STATE = 0, AR_RXNEXT = 1, AR_TOTAL = 2, AR_CRC = 3, AR_RESULT = 4, AR_JTAG_UC = 5, AR_JTAG_ST = 6, AR_LOAD_MS = 7,
       AR_STOCK = 8, AR_KEY = 9, AR_WORDS = 10 };

/* ---- FPGA design kinds in the chip for the lock decision ---- */
enum { AK_UNKNOWN = 0, AK_STOCK = 1, AK_S9 = 3 };

/* ---- commands ---- */
#define C_APP_LIST_CMD  0x0510
#define C_APP_START_CMD 0x0511
#define APP_LIST_VERSION 1u
