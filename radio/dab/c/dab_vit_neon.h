/* R4-g. K=7 Viterbi on NEON (Cortex-A7): same input/output as dab_viterbi (dab_vit.h), bit-exact result.
   On the PC (non-ARM) it is built through neon_host.h — scalar substitutes for the same intrinsics (for checking). */
#ifndef DAB_VIT_NEON_H
#define DAB_VIT_NEON_H
#include "dab_cfg.h"
/* needs dab_tab_init() (the dab_conv_out table); if the table lacks the "butterfly" symmetry, it falls back to dab_viterbi */
void dab_viterbi_neon(const int8_t *mother, int nsteps, uint32_t (*dec)[2], uint8_t *out);
#endif
