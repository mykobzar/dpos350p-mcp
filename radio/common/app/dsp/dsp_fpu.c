/* RADIO: enabling FPU/NEON. The same two writes as rice_simd_init() of the base core (mcpscope/tools/c1/app/core/rice.c:236-248;
 * worked on the device in the R3 stream): CPACR cp10/cp11 full access, then FPEXC.EN. Privileged mode (SVC — the core).
 * Built with -mfpu=neon-vfpv4 (otherwise the assembler rejects vmsr). Calling it again is harmless. */
#include "dsp.h"

void dsp_fpu_enable(void)
{
	u32 r;

	__asm__ volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(r));
	r |= 0xF00000u;
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 2\n\tisb" : : "r"(r) : "memory");
	r = 0x40000000u;
	__asm__ volatile("vmsr fpexc, %0" : : "r"(r) : "memory");
}
