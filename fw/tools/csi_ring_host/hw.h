/* hw.h of the PC harness for fw/core/fpga_csi.c (T-021): registers are a table (host_reg), time is the harness clock. */
#pragma once
#include <string.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64; typedef signed int s32;
u32 *host_reg(u32 addr);
#define REG32(a) (*host_reg(a))
u32 time_us(void);
u32 time_ms(void);
u64 time_ticks(void);
void delay_us(u32 us);
void dcache_clean(const void *p, u32 len);
void dcache_invalidate(void *p, u32 len);
void dcache_clean_invalidate_all(void);
#define DRAM_LO      0x40000000u
#define DRAM_HI      0x44000000u
#define MEM_POOL0_LO 0x40100000u
#define MEM_POOL0_HI 0x41F00000u
