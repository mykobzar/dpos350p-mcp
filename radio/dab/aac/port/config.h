/* R4-g. faad2 2.11.4 configuration for DAB+ on bare Cortex-A7 (instead of the config.h produced by cmake/autotools).
   faad2/libfaad/common.h includes "../config.h" when HAVE_CONFIG_H is set: it resolves to port/include/../config.h (-Iport/include).
   The other common.h switches (ALLOW_SMALL_FRAMELENGTH, SBR_DEC, PS_DEC, ERROR_RESILIENCE, LTP_DEC, LD_DEC) are already enabled
   unconditionally in common.h itself — left untouched; common.h itself disables MAIN_DEC and SSR_DEC under FIXED_POINT. */
#ifndef AAC_PORT_CONFIG_H
#define AAC_PORT_CONFIG_H
#define PACKAGE_VERSION "2.11.4"
#define HAVE_STDINT_H 1
#define HAVE_STRING_H 1
#ifndef FIXED_POINT
#define FIXED_POINT 1          /* R4-g decision: fixed point (README §2) */
#endif
#endif
