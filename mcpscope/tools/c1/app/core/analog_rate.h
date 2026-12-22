/* Sample-rate policy of TB_SET (2026-11-14 and 2026-11-20, docs/48, docs/53 §1): any rate 800000..1000000
 * kS/s in 1 kS/s steps (CLK0 = rate · 100 Hz = 80..100 MHz; the synthesizer's real frequency is a few Hz off — TB_SET
 * answers it). Above 1000000 the data are not trustworthy (noise 1.66 → 16 codes, SFDR 32 → 11.5 dB at 1200000, docs/36
 * §34): the limit is hard, there is no flag (the old above_1g flag, TB_SET byte 7 bit 0, was removed 2026-11-20; byte 7
 * is reserved and must be 0). Pure value check, no hardware: analog.c adds the busy and FPGA checks;
 * host/tests/test_ms5351.py tests this header on x86.
 * Facts: MXT2088 datasheet 100 MS/s per lane (docs/36 §35, docs/31:91), lane = CLK0 × 10/8, so the ADC datasheet ends at
 * 800000 kS/s; the stock firmware runs 950000. */
#pragma once
#include "proto.h"

#define AN_RATE_MIN_KSPS       800000u
#define AN_RATE_MAX_KSPS      1000000u
#define AN_RATE_STEP_KSPS           1u
#define AN_RATE_DEFAULT_KSPS   950000u   /* after start (the launcher leaves CLK0 at 95 MHz) */
#define AN_RATE_DATASHEET_KSPS 800000u   /* MXT2088 100 MS/s per lane × 8 lanes */

/* TB_SET byte 7 is reserved and must be 0 (the old flag above_1g is gone): OK or E_BAD_ARG; *why set. */
static inline int an_rate_byte7(unsigned b7, const char **why)
{
	if (b7) {
		*why = "TB_SET byte 7 must be 0: the flag above_1g was removed (2026-11-20), rates above 1000000 kS/s are not supported";
		return E_BAD_ARG;
	}
	return OK;
}

/* → OK or E_RANGE (out of range); *why set. */
static inline int an_rate_value(unsigned ksps, const char **why)
{
	if (ksps < AN_RATE_MIN_KSPS || ksps > AN_RATE_MAX_KSPS) {
		*why = "rate 800000..1000000 kS/s, step 1 (CLK0 80..100 MHz); above 1000000 the data are not trustworthy, "
		       "lower rates — decimation (stage 1.6)";
		return E_RANGE;
	}
	return OK;
}

/* Clock change with rollback (review SEC-T-033 R1): set the new CLK0, wait for the FPGA PLL, check the FPGA answers; if it
 * does not, set the previous CLK0 back at once, wait and check again — so the PC keeps control (otherwise every later command
 * fails on the FPGA ID check and only power off/on helps). Callbacks keep it testable on x86 (host/tests/test_ms5351.py).
 * W-3 escalation: set() repeats a write without ACK and falls back to 95 MHz itself (ms5351.c) — -3 / -2 end the switch. */
struct an_clk_ops {
	int (*set)(unsigned hz);            /* ms5351_set_clk0: 0 ok, -1 out of range (nothing written), -3 not set but 95 MHz is,
	                                       -2 not even 95 MHz ACKed (clock not known) */
	int (*fpga_ok)(void);               /* FPGA ID answers (fpga_id_read >= 2) */
	void (*settle)(void);               /* FPGA PLL relock wait */
};
enum { AN_SW_OK = 0, AN_SW_RANGE = 1, AN_SW_ROLLED_BACK = 2, AN_SW_ROLLBACK_FAILED = 3,
       AN_SW_SAFE = 4,                  /* MS5351M did not ACK: 95 MHz set instead, FPGA answers */
       AN_SW_SAFE_SILENT = 5,           /* the same, FPGA does not answer at 95 MHz */
       AN_SW_UNKNOWN = 6 };             /* not even 95 MHz ACKed: clock not known */

static inline int an_clk_after_miss(int r, const struct an_clk_ops *o)   /* r = -3 or -2 from set() */
{
	if (r == -2)
		return AN_SW_UNKNOWN;
	o->settle();
	return o->fpga_ok() ? AN_SW_SAFE : AN_SW_SAFE_SILENT;
}

/* → AN_SW_*; *nack = 1 if MS5351M missed an ACK on the way (the result then is SAFE*, UNKNOWN). */
static inline int an_clk_switch(unsigned new_hz, unsigned old_hz, const struct an_clk_ops *o, int *nack)
{
	int r = o->set(new_hz);

	*nack = r <= -2;
	if (r == -1)
		return AN_SW_RANGE;
	if (r)
		return an_clk_after_miss(r, o);
	o->settle();
	if (o->fpga_ok())
		return AN_SW_OK;
	r = o->set(old_hz);
	*nack = r <= -2;
	if (r == -1)
		return AN_SW_ROLLBACK_FAILED;
	if (r)
		return an_clk_after_miss(r, o);
	o->settle();
	return o->fpga_ok() ? AN_SW_ROLLED_BACK : AN_SW_ROLLBACK_FAILED;
}

/* What TB_SET answers after an_clk_switch (W-3 escalation: a write without every ACK was answered OK, the clock counted as
 * set). → OK / E_*; *commit: 0 rate_ksps stays, 1 the new rate, 2 AN_RATE_DEFAULT_KSPS (95 MHz fallback); *changed = 1:
 * the synthesizer state differs from before (settings_seq++). Tested on x86. */
static inline int an_rate_outcome(int sw, int *commit, int *changed, const char **why)
{
	*commit = *changed = 0;
	switch (sw) {
	case AN_SW_OK:
		*commit = *changed = 1;
		return OK;
	case AN_SW_RANGE:
		*why = "clock out of range";
		return E_RANGE;
	case AN_SW_ROLLED_BACK:             /* rate_ksps unchanged, the old clock written back with every ACK: settings_seq stays */
		*why = "FPGA did not answer at the new clock: rolled back to the previous rate, FPGA answers again";
		return E_STATE;
	case AN_SW_SAFE:
		*commit = 2; *changed = 1;
		*why = "MS5351M did not ACK the new clock (written twice): set to 95 MHz (950000 kS/s) instead, FPGA answers";
		return E_INTERNAL;
	case AN_SW_SAFE_SILENT:
		*commit = 2; *changed = 1;
		*why = "MS5351M did not ACK the new clock (written twice): set to 95 MHz (950000 kS/s), but the FPGA does not "
		       "answer (power off/on brings the stock design back)";
		return E_INTERNAL;
	case AN_SW_UNKNOWN:
		*changed = 1;
		*why = "MS5351M did not ACK, not even the 95 MHz fallback: CLK0 not known (not known, may be outside 80..100 MHz), streams and "
		       "Р2 refused; TB_SET again, or power off/on (the launcher sets 95 MHz)";
		return E_INTERNAL;
	default:
		*why = "FPGA did not answer at the new clock, nor after the rollback to the previous rate (power off/on brings "
		       "the stock design back)";
		return E_INTERNAL;
	}
}
