/* Step-1 stub: smallest plugin that links with plugin.ld. init() returns NULL, so stage 0 stays stock
 * (loader_hook only calls poll when it is non-NULL). -DBLOAT_BSS=n adds an n-byte BSS array to check the layout ASSERTs. */
#include "fw2.h"

typedef void (*poll_fn)(void);

#ifdef BLOAT_BSS
volatile u8 bloat[BLOAT_BSS];
#endif

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
#ifdef BLOAT_BSS
	bloat[BLOAT_BSS - 1] = 1;
#endif
	return 0;
}
