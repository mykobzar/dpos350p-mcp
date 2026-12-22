/* R4-g. Scalar substitutes for NEON intrinsics (only those used in dab_vit_neon.c) for building and checking on the PC.
   Semantics per the ARM ARM: integer lanes, add/subtract/multiply modulo 2^16, vcgt → all ones/zeros. */
#ifndef NEON_HOST_H
#define NEON_HOST_H
#include <stdint.h>
typedef struct { int16_t v[8]; } int16x8_t;
typedef struct { uint16_t v[8]; } uint16x8_t;
typedef struct { uint8_t v[8]; } uint8x8_t;
typedef struct { int16x8_t val[2]; } int16x8x2_t;
#define NH_LOOP for (int i = 0; i < 8; i++)
static inline int16x8_t vld1q_s16(const int16_t *p) { int16x8_t r; NH_LOOP r.v[i] = p[i]; return r; }
static inline void vst1q_s16(int16_t *p, int16x8_t a) { NH_LOOP p[i] = a.v[i]; }
static inline int16x8_t vdupq_n_s16(int16_t x) { int16x8_t r; NH_LOOP r.v[i] = x; return r; }
static inline int16x8_t vaddq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; NH_LOOP r.v[i] = (int16_t)(uint16_t)((uint16_t)a.v[i] + (uint16_t)b.v[i]); return r; }
static inline int16x8_t vsubq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; NH_LOOP r.v[i] = (int16_t)(uint16_t)((uint16_t)a.v[i] - (uint16_t)b.v[i]); return r; }
static inline int16x8_t vmulq_n_s16(int16x8_t a, int16_t x) { int16x8_t r; NH_LOOP r.v[i] = (int16_t)(uint16_t)((uint32_t)(int32_t)a.v[i] * (uint32_t)(int32_t)x); return r; }
static inline int16x8_t vmulq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; NH_LOOP r.v[i] = (int16_t)(uint16_t)((uint32_t)(int32_t)a.v[i] * (uint32_t)(int32_t)b.v[i]); return r; }
static inline int16x8_t vmlaq_s16(int16x8_t acc, int16x8_t a, int16x8_t b) { return vaddq_s16(acc, vmulq_s16(a, b)); }
static inline int16x8x2_t vld2q_s16(const int16_t *p) { int16x8x2_t r; NH_LOOP { r.val[0].v[i] = p[2 * i]; r.val[1].v[i] = p[2 * i + 1]; } return r; }
static inline int16x8_t vmlaq_n_s16(int16x8_t acc, int16x8_t a, int16_t x) { return vaddq_s16(acc, vmulq_n_s16(a, x)); }
static inline uint16x8_t vcgtq_s16(int16x8_t a, int16x8_t b) { uint16x8_t r; NH_LOOP r.v[i] = a.v[i] > b.v[i] ? 0xFFFF : 0; return r; }
static inline int16x8_t vbslq_s16(uint16x8_t m, int16x8_t a, int16x8_t b) { int16x8_t r; NH_LOOP r.v[i] = (int16_t)(((uint16_t)a.v[i] & m.v[i]) | ((uint16_t)b.v[i] & (uint16_t)~m.v[i])); return r; }
static inline int16x8x2_t vuzpq_s16(int16x8_t a, int16x8_t b)
{
	int16x8x2_t r;
	for (int i = 0; i < 4; i++) {
		r.val[0].v[i] = a.v[2 * i]; r.val[0].v[i + 4] = b.v[2 * i];
		r.val[1].v[i] = a.v[2 * i + 1]; r.val[1].v[i + 4] = b.v[2 * i + 1];
	}
	return r;
}
static inline uint8x8_t vmovn_u16(uint16x8_t a) { uint8x8_t r; NH_LOOP r.v[i] = (uint8_t)a.v[i]; return r; }
static inline uint8x8_t vld1_u8(const uint8_t *p) { uint8x8_t r; NH_LOOP r.v[i] = p[i]; return r; }
static inline void vst1_u8(uint8_t *p, uint8x8_t a) { NH_LOOP p[i] = a.v[i]; }
static inline uint8x8_t vand_u8(uint8x8_t a, uint8x8_t b) { uint8x8_t r; NH_LOOP r.v[i] = a.v[i] & b.v[i]; return r; }
static inline uint8x8_t vpadd_u8(uint8x8_t a, uint8x8_t b)
{
	uint8x8_t r;
	for (int i = 0; i < 4; i++) {
		r.v[i] = (uint8_t)(a.v[2 * i] + a.v[2 * i + 1]);
		r.v[i + 4] = (uint8_t)(b.v[2 * i] + b.v[2 * i + 1]);
	}
	return r;
}
#undef NH_LOOP
#endif
