/* hw.h of the x86 harness for core/usb_musb.c (P-9 C14, harness.c): registers through the model (regxform.py turns every
 * REGn access of the driver into hw_rdn / hw_wrn), time is the harness clock, the GIC and CPSR.I are flags. */
#pragma once
#include <string.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64; typedef signed int s32;
u8 hw_rd8(u32 a); u16 hw_rd16(u32 a); u32 hw_rd32(u32 a);
void hw_wr8(u32 a, u32 v); void hw_wr16(u32 a, u32 v); void hw_wr32(u32 a, u32 v);
u64 time_ticks(void);
u32 time_us(void);
u32 time_ms(void);
void delay_us(u32 us);
void dcache_clean(const void *p, u32 len);
void dcache_invalidate(void *p, u32 len);
void *mem_alloc(u32 size, u32 align);
typedef void (*irq_fn)(void);
void irq_register(u32 id, irq_fn fn);
void irq_enable(u32 id);
void irq_disable(u32 id);
#define IRQ_USER_CSI 1u
#define IRQ_USER_USB 2u
void irq_cpu_use(u32 user, int on);
int  irq_cpu_is_open(void);
u32  irq_lock(void);
void irq_unlock(u32 c);
#define IRQ_LOCK_WAS_MASKED 0x80u
int  irq_line_level(u32 id);
#define DRAM_LO      0x40000000u
#define DRAM_HI      0x44000000u
#define MEM_POOL0_LO 0x40100000u
#define MEM_POOL0_HI 0x41F00000u
#define USB_PHYS(p)  ((u32)(unsigned long)(p))
static inline void pattern_fill(u32 *w, u32 n, u32 *next)
{
	u32 c = *next;
	for (u32 i = 0; i < n; i++)
		w[i] = c++;
	*next = c;
}
