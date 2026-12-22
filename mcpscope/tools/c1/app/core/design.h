/* P-8 B3 (F3): FPGA design recognition for the PC — DESIGN_GET 0x0040, DESIGN_LIST 0x0041, DESIGN_SWITCH 0x0042 (layout per Ch-034 §2–§6, decisions §10)
 * and the GET_CAPS sections for the running FPGA design (design.caps, sample_rates, modes, command descriptions).
 * The module does not touch pins or FPGA registers: pure processing of two structures — what was read from the bus (struct design_obs: read
 * only by fpga_cmds.c, c1_design_observe, only by reading what was already read at recognition) and what the app knows about
 * the FPGA design load and calibration (struct design_env: design_env.c on the device, model — c1model.c). So on the PC it is built as is. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_DESIGN_GET     0x0040
#define C_DESIGN_LIST    0x0041
#define C_DESIGN_SWITCH  0x0042
#define DESIGN_GET_LEN   64u
#define DESIGN_LIST_REC  32u
#define DESIGN_NEED_BASE 0x0200u        /* Ch-034 §5: E_UNSUPPORTED detail "FPGA design needed": 0x0200 + kind (0x0031); 0x0200 — kind unknown */
#define DESIGN_SWITCH_DETAIL 0x0100u    /* Ch-034 §5: switching from the app is not implemented */
#define DESIGN_RX_MAX    16u

/* recognition result, DESIGN_GET byte 0 (Ch-034 §2) */
enum { DR_NO_ID = 0, DR_STOCK = 1, DR_FAMILY = 2, DR_NOT_S9 = 3, DR_BAD_SUM = 4, DR_BAD_MAP = 5, DR_BAD_TABLE = 6, DR_BUS = 7 };

struct design_obs {                     /* what the bus gave (or what was remembered at the last recognition) */
	u8 result;                          /* DR_* */
	u8 kind;                            /* 0x0031 as read */
	u8 map;                             /* 0x0000 (or signature byte 2 with DR_BAD_MAP) */
	u8 fresh;                           /* 1 — read in this request */
	u32 build;                          /* 16 bits: signature bytes 3, 4 */
	u8 table[16];                       /* 0x0030…0x003F */
	u8 st[2];                           /* 0x0040, 0x0041 */
};

struct design_cal {                     /* calibration file state (Ch-034 §2, 16-byte record) */
	u8 state;                           /* enum cal_state: 0 none, 1 valid, 2 format, 3 checksum, 4 chip, 5 build */
	u8 apply;                           /* 0 not applied, 1 applied, 2 skipped, 3 error, 4 partially */
	u32 id;                             /* CRC-32 of the file; 0 — none or invalid */
	u32 have;                           /* bit t — the file has a section of type t valid for the current rate */
	u32 done;                           /* bit t — the app applied the section */
};

struct design_env {                     /* what the app knows about the FPGA design load and calibration */
	u8 img_loaded;                      /* 1 — the loader loaded an FPGA design in this run (info block: image length and CRC) */
	u32 img_build;                      /* 16 bits: build number of the loaded image */
	u32 img_len, img_crc;
	struct design_cal cal[2];           /* [0] FPGA design file <chip>_<build>.cal; [1] <chip>_DEVICE.cal */
	u32 rate_ksps;                      /* rate of the last TB_SET, 0 — not set */
	u32 rx_n;                           /* section-8 entries (data delays) with an exact rate in the FPGA design file */
	u32 rx_ksps[DESIGN_RX_MAX];
	u8 rx_any;                          /* the file has a section 8 with rate "any" (0) */
};

/* platform bindings */
void c1_design_observe(struct design_obs *o);   /* fpga_cmds.c: bus read if free; otherwise the remembered values (fresh = 0) */
void c1_design_env(struct design_env *e);       /* design_env.c (device) / c1model.c */

/* pure part */
extern u8 fpga_seen_bit7;                       /* fpga_bus.c: a read of 0x0040 returned bit 7 ("clock lock lost"), since the previous DESIGN_GET */
u32 design_get(const struct design_obs *o, const struct design_env *e, u8 *out);     /* → DESIGN_GET_LEN */
u32 design_list(const struct design_obs *o, const struct design_env *e, u8 *out);    /* → 4 or 4 + 32 */
int design_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);                   /* 0x0040…0x0042; E_UNKNOWN_CMD — not ours */
int design_unsupported_need(struct cmd_result *r, u8 kind, const char *text);        /* E_UNSUPPORTED, detail "FPGA design needed" (Ch-034 §5) */

/* GET_CAPS: JSON pieces, each — ',"name":…' (except design_caps_fragment — appended inside design.caps); → length without NUL, 0 — did not fit */
u32 design_caps_fragment(const u8 table[16], char *buf, u32 size);
u32 design_sample_rates_json(const u8 *table, const struct design_env *e, char *buf, u32 size);   /* table 0 — FPGA design not admitted */
u32 design_modes_json(const u8 *table, char *buf, u32 size);
const char *design_cmd_desc(u16 cmd);           /* ',"params":[…],"reply":[…],"doc":"…"' for a command in commands; 0 — no description */
