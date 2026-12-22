/* RADIO: DSP (folder dsp/). All .c files of the dsp folder are built with -O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp (mk.sh), like
 * rice.c/decim.c of the base core (mcpscope/tools/c1/app/mk.sh:19-22): softfp = the same calling convention as soft (float
 * arguments in integer registers), so they can be called from any app code.
 *
 * FPU RULE (keep it!):
 *  1. dsp_fpu_enable() — once at the start of app_main, before the first call of any dsp/ function (otherwise "undefined instruction"
 *     → crash_handler → reset).
 *  2. Only dsp/ code touches the VFP/NEON registers. Everything else (core/, radio/) is built with -mfloat-abi=soft without -mfpu:
 *     the compiler emits no VFP/NEON instruction there.
 *  3. (R4) There is one interrupt: the CSI line GIC 116, while the frame ring runs (core/fpga_csi.c ring_go → csi_irq_attach,
 *     T-065 of the base; the timer is still serviced in core_idle). The handler (exc_irq → irq_dispatch → csi_irq) is built soft:
 *     it saves r0–r3, r12, lr and does not touch VFP/NEON — checked in the R4 listing (VFP/NEON instructions only in the objects of dsp/ and
 *     fm/). Therefore it may preempt a DSP function, and the FPU state need not be saved — this is the branch of rule 4.
 *  4. Any asynchronous handler must either not touch VFP/NEON (built soft), or save FPEXC/FPSCR/d0-d31.
 *     Check with the listing at every build; change the rule only through review.
 *  5. RTABI int64 ↔ double helpers (dsp/rtabi_vfp.c) — on VFP; libgcc software floating point is not part of the image. */
#pragma once
#include "hw.h"

void dsp_fpu_enable(void);                  /* CPACR cp10/cp11 + FPEXC.EN (as rice_simd_init, core/rice.c:236-248) */
int dsp_selftest(u32 *checksum);            /* NEON complex MAC on constant data: 1 — NEON = scalar and = expected */

#define DSP_SELFTEST_EXPECT 0xBA4CECD0u     /* check/dsp_ref.py — the same computation on the PC, exact arithmetic */
