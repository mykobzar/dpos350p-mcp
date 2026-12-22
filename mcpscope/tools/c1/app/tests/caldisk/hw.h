/* hw.h for building on the PC (x86-64) the SDC0 driver and the calibration write (F1.4-Z): sdmmc.c, caldisk.c, rxcal_calc.c and
 * FatFs are built as is, registers go through the model of the controller and the card (sdemu.c, -DSDMMC_HOST). */
#pragma once
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
#define REG32(a) (*(volatile u32 *)(uintptr_t)(a))
#define ALIGNED(n) __attribute__((aligned(n)))
#define WEAK __attribute__((weak))
u32 time_us(void);
u32 time_ms(void);
void delay_us(u32 us);
void wdog_feed(void);
u32 batt_level_guard(void);
