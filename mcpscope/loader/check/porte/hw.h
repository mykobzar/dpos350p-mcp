/* hw.h for code under test on x86-64 (L1-B, mcpscope/loader/check/porte).
 * The PIO page 0x01C20000..0x01C20FFF is mapped at its real address and kept PROT_NONE: every load and store of a port
 * register traps (pemodel.c), so the model sees each access exactly as the compiled code makes it. Code with its own
 * absolute-address macros works unchanged; code using REG32 gets this one. */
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
#ifndef REG32
#define REG32(a) (*(volatile u32 *)(uintptr_t)(a))
#endif
#ifndef REG8
#define REG8(a) (*(volatile u8 *)(uintptr_t)(a))
#endif
void chk_delay_us(u32 us);                      /* model time: the only clock the model knows (spins count 0) */
void chk_delay_ns(u32 ns);
