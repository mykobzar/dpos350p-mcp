/* FPGA register bus on port E - the ONLY place of the mcpscope loader that writes to port E registers
 * (per the pin safety spec, rules P-E1...P-E5; FPGA design spec S1: A1.1, A2.1, A2.3, A2.4).
 * Stable point for the port E rule test (task L1-B): pe_acquire = P-E5, pe_regr / pe_regw = exchange,
 * pe_release = P-E4. Included in the loader translation unit (#include "pe_bus.c"); for the PC - the same, with substitution:
 *   REG32(a)        register access (on the PC - a model, mcpscope/loader/check/porte of task L1-B);
 *   PE_DELAY_US(us) pause of at least us microseconds (on the PC - the model's time count);
 *   PE_BARRIER()    completion of the register write before the next instruction (on ARM - dsb);
 *   PE_HANDOVER()   after each session (and after a P-E5 failure): bring the stock firmware's memory of the bus in line with the
 *                   lines (on the device - its fpga_bus_dir_in 0x400490dc: variable 0x42e68d18 = 0, PE_CFG1 = 0;
 *                   L1-A, review finding N-1). By default - nothing.
 * Types u8/u32 and REG32 are defined by the including file. */
#pragma once

#define PE_CFG0 0x01C20890u      /* PE0...PE7, 4 bits each: 0 input, 1 output (fw/core/fpga_bus.c:11) */
#define PE_CFG1 0x01C20894u      /* PE8…PE15 = D0…D7 */
#define PE_DAT  0x01C208A0u      /* port E data */
#define PE_PUL0 0x01C208ACu      /* pulls PE0...PE15, 2 bits each: 01 up, 10 down */
/* PE_CFG2 (0x01C20898), PE_CFG3 (0x01C2089C), PE_PUL1 (0x01C208B0) - PE16...PE24, including PE22 and PE24 (touch):
 * NOT written by this file (per the pin spec). */

#define PE_PUL_IDLE 0xA1u        /* PE0 up (01), PE1 none (00), PE2 down (10), PE3 down (10): fw/core/fpga_bus.c:45 */

int pe_acquire(void);                               /* P-E5 from any state; 0 - bus idle, -1 - PE1 does not read 0 */
void pe_regr(u32 addr, u8 *d, u32 n);               /* after pe_acquire: two address bytes, n reads; ends in idle */
void pe_regw(u32 addr, const u8 *d, u32 n);         /* after pe_acquire: two address bytes, n writes; ends in idle */
void pe_release(void);                              /* P-E4: the bus stays idle (PE1 - output 0, D - inputs) */
int pe_session_regr(u32 addr, u8 *d, u32 n);        /* pe_acquire + pe_regr + pe_release; -1 - no exchange (d = 0) */
int pe_session_regw(u32 addr, const u8 *d, u32 n);  /* pe_acquire + pe_regw + pe_release; -1 - no exchange */
int pe_session_regw_stock(u32 cmd, const u8 *d, u32 n); /* L4.1: to the stock FPGA design in its form - one address byte; -1 - no exchange */
