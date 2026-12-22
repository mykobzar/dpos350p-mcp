/* R4-a. Viterbi K=7, 64 states, soft input int8 (>0 — bit 0, 0 — erased), int16 metrics modulo 2^16
   (no normalisation: comparison (int16)(c1-c0) > 0 — maps the same way onto NEON vqsub/vcgt for 8 states).
   Decisions — 64 bits per step (2 × uint32). Tail of 6 zeros → final state 0. */
#ifndef DAB_VIT_H
#define DAB_VIT_H
#include "dab_cfg.h"
/* mother: 4·nsteps soft values; dec: work memory nsteps × 2 uint32; out: (nsteps-6) bits, packed MSB-first */
void dab_viterbi(const int8_t *mother, int nsteps, uint32_t (*dec)[2], uint8_t *out);
/* errors before Viterbi: re-encode the decision and compare with the sign of the soft values (non-erased only) */
int dab_previt_errors(const int8_t *mother, int nsteps, const uint8_t *bits, uint8_t *scratch_bits);
#include "dab_vit_sel.h"   /* R4-g: DAB_VITERBI — scalar or NEON per the DAB_VIT_NEON switch (NEON on A7) */
#endif
