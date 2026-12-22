/* FPGA register bus on port E — mcpscope check app, stage C1 (task C1-B).
 * Replaces fw/core/fpga_bus.h (copy of the core in mcpscope/tools/c1/app/core): the same names for the other core files,
 * a new exchange and port E rules:
 *   - address always as two bytes (high, low), auto-increment after a data byte, ports 0x0001, 0x0024, 0x006C,
 *     0x0103, 0x0104 (the address does not advance); slow strobe — low and high level at least 1 µs; F1:
 *     fpga_w16_fast — at least 40 ns (2 SCLK clocks at 800 MS/s), only with the ADC clock running (fpga_cmds.c);
 *     a port read — not earlier than 1 µs after the strobe edge;
 *   - port E rules: P-E1 (D outputs — only with PE1 = 0 and PE2 = 1; PE3 = 1 — only together with PE2 = 1, Ch-018), P-E2 (first PE2 = 1, pause ≥ 1 µs, then D — outputs;
 *     back — D inputs, then PE3 = 0, PE2 = 0), P-E3 (entering and leaving output mode with pauses of 1 and 5 µs), P-E4 (transfer
 *     only when idle), P-E5 (first access — fpga_bus_acquire);
 *   - registers PE_CFG2, PE_CFG3, PE_PUL1 (PE16…PE24, including PE22, PE24 — touch) are not written by this file;
 *     PE_DAT, PE_PUL0, PE_CFG0 are written only by read-modify-write: foreign bits (PE4…PE7, PE16…PE31) stay the same;
 *   - admission. Until a family design is identified (fpga_bus_admit), reading — only 0x0001 (up to 8 bytes) and 0x0002
 *     (1 byte), writing — none; for an identified design 0x0003, 0x006C, 0x0B00…0x0BFF are not written (power — only
 *     fpga_bus_power_off), a series does not run through a port nor through 0xFFFF → 0x0000. Refusals are counted (fpga_bus_refusals).
 * Port E is written only by the functions of this file. */
#pragma once
#include "hw.h"

/* ---- line modes ---- */
int fpga_bus_acquire(void);                     /* P-E5 from any state; 0 — idle; −1 — PE1 does not read 0: bus not used */
int fpga_bus_ok(void);                          /* 1 — P-E5 done and the bus is usable */
void fpga_bus_gpio(void);                       /* register mode, idle; from output mode — per P-E3; from unknown — P-E5 */
void fpga_bus_csi(void);                        /* PE0, PE2, PE3, D — CSI receive function (inputs); PE1 stays 0 */
void fpga_stream(int on);                       /* PE1: 1 — only in CSI mode and only for an identified family design */
int fpga_bus_is_csi(void);
void fpga_bus_release(void);                    /* P-E4: idle (PE1 — output 0, D — inputs); from output mode — per P-E3 */

/* ---- admission ---- */
void fpga_bus_admit(int on);                    /* 1 — a family design identified by its ID (fpga_cmds.c) is running */
int fpga_bus_admitted(void);
u32 fpga_bus_refusals(void);                    /* admission refusals since start */
const char *fpga_bus_refusal_text(void);        /* last refusal */
int fpga_bus_read_ok(u32 addr, u32 n);          /* 1 — the read passes admission */
int fpga_bus_write_ok(u32 addr, u32 n);         /* 1 — the write passes admission */
int fpga_is_port(u32 addr);                     /* 0x0001, 0x0024, 0x006C, 0x0103, 0x0104 */

/* ---- exchange: address as two bytes, slow strobe ---- */
int fpga_r16(u16 addr, u8 *d, u32 n);           /* 0 — read; −1 — admission or bus refusal (d = 0) */
int fpga_w16(u16 addr, const u8 *d, u32 n);     /* 0 — written; −1 — refusal */
void fpga_w16_1(u16 addr, u8 v);
int fpga_w16_fast(u16 addr, const u8 *d, u32 n); /* F1: short strobes (≥ 40 ns); the caller checks the ADC clock */
/* old core names (one-byte address): address 0x00XX, sent as two bytes 0x00, XX */
void fpga_regw(u8 reg, const u8 *d, u32 n);
void fpga_regw1(u8 reg, u8 v);
void fpga_regw_slow(u8 reg, const u8 *d, u32 n);
void fpga_regr(u8 reg, u8 *d, u32 n);

/* ---- identification (rules — as in the loader mcpscope/loader/src/fpga_id.c) ---- */
#define FPGA_ID_REG 0x0001u
#define FPGA_ID_LEN 8
enum { FID_NONE = 0, FID_STOCK = 1, FID_OTHER = 2, FID_FAMILY = 3 };
enum { FWHY_OK = 0, FWHY_BUS = 1, FWHY_ID = 2, FWHY_SUM = 3, FWHY_LETTERS = 4, FWHY_MAP = 5 };
int fpga_id_read(u8 id[FPGA_ID_LEN]);           /* FID_*: FAMILY — "our" ID, signature "S9" with checksum, map version from the list */
extern int fpga_kind;                           /* FPGA_KIND_FAMILY — family design; 0 — other: core fm_* refuse */
extern u8 fpga_sig[8];                          /* signature of the last identification (0 — none) */
extern u8 fpga_why;                             /* FWHY_*: why not family */
#define FPGA_KIND_FAMILY 10

/* ---- power (order — as in the "exception for the loader") ---- */
void fpga_bus_power_off(int family, void (*between)(void)); /* family: 0xA5 → 0x0003, 0.3 s, between(), stock form; otherwise the reverse */
int fpga_bus_power_probe01(void);               /* F1 step (5): 0x01 → 0x0003 for a family design (identification right here); 0 — written */

/* ---- for the PC test: static file state as after app load ---- */
void fpga_bus_host_reset(void);
