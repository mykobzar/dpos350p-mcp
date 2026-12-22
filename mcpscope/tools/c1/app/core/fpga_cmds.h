/* Protocol commands for scope8 (fpga_cmds.c, fw/core/fpga_csi.md). */
#pragma once
#include "hw.h"
#include "proto.h"

int fpga_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not one of 0x0F50..0x0F5C */
void fpga_cmds_reset(void);                     /* new client: disarm only (generator kept, T-058; FPGA_ARM of the same design keeps it) */
int bstream_running(void);                      /* buffer → SPI type-4 stream */
void bstream_step(u32 budget_us);
void bstream_stop(void);
void fpga_status_line(char *buf, u32 size);
int esp_pattern_running(void);                  /* esp_link.c */
int fpga_is_armed(void);                         /* FPGA_ARM done for an allowed scope8 USERCODE */
u32 fpga_armed_usercode(void);                   /* USERCODE given at FPGA_ARM (as sent), 0 = not armed */

/* T-064: the design that runs now (read when the bus is free) and the one armed. fpga_designs.h has the list. */
enum { FDI_NO_ID = 0, FDI_STOCK = 1, FDI_NO_SIG = 2, FDI_KNOWN = 3, FDI_UNKNOWN = 4, FDI_BAD_VER = 5, FDI_BUSY = 6 };
struct fpga_design_info {
	u32 running_uc;              /* 16-bit USERCODE from the signature read now, 0 = none / not read */
	u32 running_state;           /* FDI_*: known = in fpga_designs.h with the right signature version */
	u8 running_sig[8];           /* signature 0x6C read now ('S' '8' ver uc_hi uc_lo caps status x), 0 = none */
	u32 running_phase;           /* reg 0x57 read now (FD_PHASE57 designs), 0x100 = no such register / not read */
	u32 armed_phase;             /* reg 0x57 at the last FPGA_ARM, 0x100 = none */
	u8 armed_sig[8];             /* signature at the last FPGA_ARM (armed only) */
	u32 known_flags;             /* running design (FDI_KNOWN): FD_* | family << 8 | sig_ver << 16 */
	u32 armed_uc;                /* 16-bit USERCODE armed, 0 = not armed */
};
void fpga_design_info(struct fpga_design_info *di);
