/* R4-g. Viterbi selection for the chain (FIC, MSC): DAB_VITERBI = dab_viterbi_neon or dab_viterbi (bit-exact identical).
   Build switch DAB_VIT_NEON: defaults to 1 if the compiler targets NEON (__ARM_NEON — A7, mk_arm.sh), otherwise 0 (PC).
   On the PC -DDAB_VIT_NEON=1 selects the NEON version through neon_host.h (check, test/vitneon.mk). */
#ifndef DAB_VIT_SEL_H
#define DAB_VIT_SEL_H
#ifndef DAB_VIT_NEON
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define DAB_VIT_NEON 1
#else
#define DAB_VIT_NEON 0
#endif
#endif
#if DAB_VIT_NEON
#include "dab_vit_neon.h"
#define DAB_VITERBI dab_viterbi_neon
#else
#define DAB_VITERBI dab_viterbi
#endif
#endif
