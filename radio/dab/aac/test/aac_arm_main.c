/* R4-g. Trial A7 image (not for the device): entry points for the emulator (test/aac_emu.py, unicorn), no startup and no vectors.
   The caller puts data into its own memory and calls the functions per AAPCS (r0-r3 → r0). */
#include "aac_dab.h"

static aac_dab_info_t info;

int aac_t_open(const uint8_t *asc, int asc_len, uint32_t *rate_ch);
int aac_t_decode(const uint8_t *au, int len, int16_t *out, uint32_t *err_flags);
void aac_t_stats(aac_arena_stats_t *st);
void aac_t_close(void);
void aac_t_limit(uint32_t arena_bytes);

/* only for the failure check: arena ceiling (0 — whole arena), takes effect from the next open */
void aac_t_limit(uint32_t arena_bytes)
{
	aac_arena_test_limit(arena_bytes);
}

int aac_t_open(const uint8_t *asc, int asc_len, uint32_t *rate_ch)
{
	int r = aac_dab_open(asc, asc_len, &info);
	rate_ch[0] = info.rate;
	rate_ch[1] = info.channels;
	return r;
}

/* → number of samples (all channels) copied to out; err_flags = error | sbr<<8 | ps<<9 */
int aac_t_decode(const uint8_t *au, int len, int16_t *out, uint32_t *err_flags)
{
	const int16_t *p = aac_dab_decode(au, len, &info);
	*err_flags = info.error | (uint32_t)info.sbr << 8 | (uint32_t)info.ps << 9;
	if (!p)
		return 0;
	for (uint32_t i = 0; i < info.samples; i++)
		out[i] = p[i];
	return (int)info.samples;
}

/* st[7] = depth of the decoder's own stack */
void aac_t_stats(aac_arena_stats_t *st)
{
	aac_arena_stats(st);
	((uint32_t *)st)[7] = aac_dab_stack_used();
}

void aac_t_close(void)
{
	aac_dab_close();
}
