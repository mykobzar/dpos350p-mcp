/* FPGA register bus on port E — mcpscope test app, stage C1 (task C1-B).
 * Replacement for the earlier core fpga_bus.h (core copy in mcpscope/tools/c1/app/core): the same names for the other core files,
 * a new exchange and port E rules:
 *   - register map: the address is always two bytes (high, low), auto-increment after a data byte, ports 0x0001, 0x0024, 0x006C,
 *     0x0103, 0x0104 (the address does not advance); slow strobe — low and high level at least 1 us each; F1:
 *     fpga_w16_fast — at least 40 ns (2 SCLK cycles at 800 MS/s), only with the ADC clock running (fpga_cmds.c);
 *     the port is read no earlier than 1 us after the strobe edge;
 *   - port E rules: P-E1 (D outputs only with PE1 = 0 and PE2 = 1; PE3 = 1 only together with PE2 = 1, Ch-018), P-E2 (first PE2 = 1, pause ≥ 1 us, then D as outputs;
 *     back — D inputs, then PE3 = 0, PE2 = 0), P-E3 (entering and leaving streaming with 1 and 5 us pauses), P-E4 (hand-over
 *     only when idle), P-E5 (the first access is fpga_bus_acquire);
 *   - registers PE_CFG2, PE_CFG3, PE_PUL1 (PE16…PE24, including PE22, PE24 — touch) are not written by this file;
 *     PE_DAT, PE_PUL0, PE_CFG0 are written only by read-modify-write: other bits (PE4…PE7, PE16…PE31) stay the same;
 *   - register map access rules: until a family design is identified (fpga_bus_admit), reads only of 0x0001 (up to 8 bytes) and 0x0002
 *     (1 byte), no writes at all; an identified design is not written 0x0003, 0x006C, 0x0B00…0x0BFF (power — only
 *     fpga_bus_power_off), a series does not run through a port or across 0xFFFF → 0x0000. A refusal is counted (fpga_bus_refusals).
 * Port E is written only by the functions of this file. */
#pragma once
#include "hw.h"

/* ---- line modes ---- */
int fpga_bus_acquire(void);                     /* P-E5 from any state; 0 — idle; −1 — PE1 does not read 0: the bus is not used */
int fpga_bus_ok(void);                          /* 1 — P-E5 done and the bus is usable */
void fpga_bus_gpio(void);                       /* register mode, idle; from streaming — per P-E3; from unknown — P-E5 */
void fpga_bus_csi(void);                        /* PE0, PE2, PE3, D — CSI receive function (inputs); PE1 stays 0 */
void fpga_stream(int on);                       /* PE1: 1 — only in CSI mode and only for an identified family design */
int fpga_bus_is_csi(void);
void fpga_bus_release(void);                    /* P-E4: idle (PE1 — output 0, D — inputs); from streaming — per P-E3 */

/* ---- access rules (register map) ---- */
void fpga_bus_admit(int on);                    /* 1 — a family design identified per the register map is running (fpga_cmds.c) */
int fpga_bus_admitted(void);
u32 fpga_bus_refusals(void);                    /* access refusals since start */
const char *fpga_bus_refusal_text(void);        /* the last refusal */
int fpga_bus_read_ok(u32 addr, u32 n);          /* 1 — the read passes the access rules */
int fpga_bus_write_ok(u32 addr, u32 n);         /* 1 — the write passes the access rules */
int fpga_is_port(u32 addr);                     /* 0x0001, 0x0024, 0x006C, 0x0103, 0x0104 */

/* ---- exchange: two-byte address, slow strobe ---- */
int fpga_r16(u16 addr, u8 *d, u32 n);           /* 0 — read; −1 — access or bus refusal (d = 0) */
int fpga_w16(u16 addr, const u8 *d, u32 n);     /* 0 — written; −1 — refused */
void fpga_w16_1(u16 addr, u8 v);
int fpga_w16_fast(u16 addr, const u8 *d, u32 n); /* F1: short strobes (≥ 40 ns); the caller checks the ADC clock */
/* the old core names (one-byte address): address 0x00XX, sent as two bytes 0x00, XX */
void fpga_regw(u8 reg, const u8 *d, u32 n);
void fpga_regw1(u8 reg, u8 v);
void fpga_regw_slow(u8 reg, const u8 *d, u32 n);
void fpga_regr(u8 reg, u8 *d, u32 n);

/* ---- identification (rules as in the loader, mcpscope/loader/src/fpga_id.c) ---- */
#define FPGA_ID_REG 0x0001u
#define FPGA_ID_LEN 8
enum { FID_NONE = 0, FID_STOCK = 1, FID_OTHER = 2, FID_FAMILY = 3 };
enum { FWHY_OK = 0, FWHY_BUS = 1, FWHY_ID = 2, FWHY_SUM = 3, FWHY_LETTERS = 4, FWHY_MAP = 5 };
int fpga_id_read(u8 id[FPGA_ID_LEN]);           /* FID_*: FAMILY — "our" ID, an "S9" signature with checksum, a map version from the list */
extern int fpga_kind;                           /* FPGA_KIND_FAMILY — a family design; 0 — anything else: the fm_* cores refuse */
extern u8 fpga_sig[8];                          /* signature of the last identification (0 — none) */
extern u8 fpga_why;                             /* FWHY_*: why it is not the family */
#define FPGA_KIND_FAMILY 10

/* ---- power (order — as the "exception for the loader") ---- */
void fpga_bus_power_off(int family, void (*between)(void)); /* family: 0xA5 → 0x0003, 0.3 s, between(), stock form; otherwise the reverse */
int fpga_bus_power_probe01(void);               /* F1 step (5): 0x01 → 0x0003 to a family design (identification right here); 0 — written */

/* ---- for the PC test: the static state of the file as after the app is loaded ---- */
void fpga_bus_host_reset(void);
