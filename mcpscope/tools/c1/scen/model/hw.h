/* hw.h for building the C1 test app files on the PC (x86-64) against the bus model (c1model.c).
 * Pattern — fw/tools/fpga_bus_host/hw.h: port E is a memory page that the model traps write by write. Here the
 * PIO page sits at its real address 0x01C20000 (as in the L1-B tool, loader/check/porte), so REG32 is the plain one. */
#pragma once
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
#define REG32(a) (*(volatile u32 *)(uintptr_t)(a))
#define REG8(a) (*(volatile u8 *)(uintptr_t)(a))
#define CORE_VERSION "core 0.1"
#define DRAM_LO      0x40000000u
#define DRAM_HI      0x44000000u
#define MEM_POOL0_LO 0x40100000u                /* = capture buffer (fw/core/hw.h:123-124) */
#define MEM_POOL0_HI 0x41F00000u
#define MEM_POOL1_HI 0x43800000u
#define MODEL_MEM2_LO 0x42100000u                /* P-9 B1b: second chunk of series memory, a separate memory in the model */
#define MODEL_MEM2_HI 0x42F00000u
#define RXCAL_FAIL_WIN 0x43780000u              /* F2-Zh: model MEM_READ window for the raw RXCAL failure frame (on the device — an address in BSS) */
#define RXCAL_ADDR(p) (RXCAL_FAIL_WIN + (0 * (uintptr_t)(p)))
#define RGB565(r, g, b) ((u16)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
struct fb_info { u32 addr, width, height, stride, format; };
const struct fb_info *fb_info(void);
void delay_us(u32 us);
void model_delay_ns(u32 ns);              /* fast strobe of fpga_bus.c (FB_DELAY_NS) */
u64 time_ticks(void);
void dcache_invalidate(void *p, u32 len);      /* P-9 B1a: series.c (nothing on the PC) */
u32 time_us(void);
u32 time_ms(void);
void wdog_feed(void);
int batt_guard_state(void);
int ksnprintf(char *buf, u32 size, const char *fmt, ...);
void fpga_gen_safe(int at_exit);                /* fpga_cmds.c (like app/core/hw.h:117) */
