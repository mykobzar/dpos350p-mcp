/* What a checked program offers the port E test (one adapter file per target, targets/<name>.c). L1-B.
 * The adapter #includes the target's own source and maps its functions onto these; nothing in the target is edited. */
#pragma once
#include "hw.h"

extern const char *tgt_name;
extern const int tgt_has_init;                  /* 0: the target has no first access of its own (P-E5 is then reported missing) */
extern const int tgt_has_stream;                /* 1: tgt_stream() enters / leaves the data output mode (PE1 = 1) */
void tgt_reset(void);                           /* program start: the target's own static state as after loading */
int tgt_init(void);                             /* first access to port E (P-E5); < 0 = the target refused (e.g. PE1 read back 1) */
void tgt_read(u16 addr, u8 *d, u32 n);          /* register read, n bytes */
void tgt_write(u16 addr, const u8 *d, u32 n);   /* register write, n bytes */
void tgt_handover(void);                        /* leave the bus to the next program (P-E4); may do nothing */
void tgt_stream(int on);                        /* only when tgt_has_stream */
