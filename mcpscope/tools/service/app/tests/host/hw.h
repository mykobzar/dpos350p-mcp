/* hw.h for the PC (x86-64): what the modules of the app "Service" and the core files under test use. */
#pragma once
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
#define REG32(a) (*host_reg(a))                 /* only core/memmap.c gets here: reads 0 */
#define ALIGNED(n) __attribute__((aligned(n)))
#define WEAK __attribute__((weak))
volatile u32 *host_reg(u32 a);
u32 time_us(void);
u32 time_ms(void);
void delay_us(u32 us);
void wdog_feed(void);
u32 batt_level_guard(void);
int ksnprintf(char *buf, u32 size, const char *fmt, ...);
void dcache_clean_invalidate(void *p, u32 len);
struct fb_info { u32 addr, width, height, stride, format; };
const struct fb_info *fb_info(void);
#define DRAM_LO      0x40000000u
#define DRAM_HI      0x44000000u
#define MEM_POOL0_LO 0x40100000u
#define MEM_POOL0_HI 0x41F00000u
#define MEM_POOL1_LO 0x42F00000u
#define MEM_POOL1_HI 0x43800000u
#define CRASH_ADDR   0x43FF0000u
void *mem_alloc(u32 size, u32 align);
