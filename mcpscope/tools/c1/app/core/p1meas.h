/* R1 measurements, fast and bit-exact with the former scalar code (p1meas.c, docs/56 §4b). */
#pragma once
#include "hw.h"

struct p1m_stats { u32 vmin, vmax, sum; u64 sq; };
struct p1m_edges { u32 edges, first, last; };

/* lanes × n samples at b + l·stride (b and stride 16-byte aligned) */
void p1m_stats(const u8 *b, u32 lanes, u32 stride, u32 n, struct p1m_stats *o);
/* rising crossings of hi after being below lo, time order sample 8·m + l = lane order[l] index m (8 lanes) */
void p1m_edges(const u8 *b, u32 stride, const u8 order[8], u32 n, u32 hi, u32 lo, struct p1m_edges *o);
