/* R4-g. Trial A7 image for checking the NEON Viterbi in the emulator (vit_emu.py, unicorn): not for the device. */
#include "../dab_tab.h"
#include "../dab_vit.h"
#include "../dab_vit_neon.h"

void vt_init(void);
void vt_run(const int8_t *m, int ns, uint32_t (*dec)[2], uint8_t *out, int neon);
void *memset(void *d, int c, unsigned n);
void *memcpy(void *d, const void *s, unsigned n);

void vt_init(void)
{
	dab_tab_init();
}

void vt_run(const int8_t *m, int ns, uint32_t (*dec)[2], uint8_t *out, int neon)
{
	if (neon)
		dab_viterbi_neon(m, ns, dec, out);
	else
		dab_viterbi(m, ns, dec, out);
}

void *memset(void *d, int c, unsigned n)
{
	unsigned char *p = d;
	while (n--) *p++ = (unsigned char)c;
	return d;
}

void *memcpy(void *d, const void *s, unsigned n)
{
	unsigned char *p = d;
	const unsigned char *q = s;
	while (n--) *p++ = *q++;
	return d;
}
