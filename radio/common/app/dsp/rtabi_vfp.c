/* RADIO, R4: RTABI helpers (ARM IHI 0043, §4.1.2) "int64 ↔ double/float" on VFP — for fm/ and dsp/ (softfp).
 * Why: without them the linker takes them from libgcc of the nofp multilib (soft-float, Thumb-2): __aeabi_l2d pulls in __adddf3,
 * __muldf3, comparisons — ≈ 3 KB of software floating point, slow (fm_pll_run calls it for every block) and not decoded by
 * the pin gate (pincheck sees Thumb-2 as "kind not recognised"). Here — the same functions via VFP (32-bit vcvt + multiplication
 * by 2³²); rounding rules — as RTABI requires: l2d/ul2d/l2f — to nearest (one rounding), d2lz/d2ulz — towards zero.
 * Device only (ARM); built with the dsp/ flags (softfp: double in r0:r1 — the same convention as libgcc).
 * Inside — only 32-bit conversions (otherwise the compiler would call these same functions). */
#if defined(__arm__)
typedef unsigned int u32;
typedef unsigned long long u64;
typedef long long s64;

double __aeabi_l2d(s64 x);
double __aeabi_ul2d(u64 x);
float __aeabi_l2f(s64 x);
float __aeabi_ul2f(u64 x);
s64 __aeabi_d2lz(double d);
u64 __aeabi_d2ulz(double d);

#define TWO32 4294967296.0

double __aeabi_ul2d(u64 x)               /* hi·2³² and lo — exact, the sum is rounded once */
{
	return (double)(u32)(x >> 32) * TWO32 + (double)(u32)x;
}

double __aeabi_l2d(s64 x)
{
	return (double)(int)(x >> 32) * TWO32 + (double)(u32)x;
}

float __aeabi_l2f(s64 x)
{
	u64 u = x < 0 ? 0 - (u64)x : (u64)x;
	double sc = 1.0, d;
	if (u >> 53) {                       /* ≥ 2⁵³: shift with a "sticky" bit — then a single rounding to 24 bits is correct */
		u32 s = 0;
		while (u >> (53 + s))
			s++;
		u64 sticky = (u & ((1ull << s) - 1)) != 0;
		u = (u >> s) | sticky;
		while (s--)
			sc *= 2.0;
	}
	d = __aeabi_ul2d(u) * sc;            /* u < 2⁵³ — exact; multiplication by 2^s — exact */
	return x < 0 ? -(float)d : (float)d;
}

/* R6: the DAB path calls ul2f — the same as l2f, unsigned (shift with a "sticky" bit, one rounding) */
float __aeabi_ul2f(u64 u)
{
	double sc = 1.0;
	if (u >> 53) {
		u32 s = 0;
		while (u >> (53 + s))
			s++;
		u64 sticky = (u & ((1ull << s) - 1)) != 0;
		u = (u >> s) | sticky;
		while (s--)
			sc *= 2.0;
	}
	return (float)(__aeabi_ul2d(u) * sc);
}

u64 __aeabi_d2ulz(double d)
{
	u32 hi;
	double rem;

	if (!(d > 0.0))
		return 0;                        /* ≤ 0 and NaN */
	if (d < TWO32)
		return (u32)d;                   /* vcvt.u32.f64 — towards zero */
	if (d >= TWO32 * TWO32)
		return ~0ull;
	hi = (u32)(d * (1.0 / TWO32));       /* multiplication by 2⁻³² is exact, truncation is correct */
	rem = d - (double)hi * TWO32;        /* exact: both values are multiples of ulp(d) */
	return (u64)hi << 32 | (u32)rem;
}

s64 __aeabi_d2lz(double d)
{
	return d < 0.0 ? -(s64)__aeabi_d2ulz(-d) : (s64)__aeabi_d2ulz(d);
}
#endif
