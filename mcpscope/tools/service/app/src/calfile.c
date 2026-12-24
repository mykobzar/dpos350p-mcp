/* Header of the calibration file (calfile.h). Pure functions, no hardware. SHA-256: FIPS 180-4. */
#include "calfile.h"

static const u32 K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };

static u32 ror(u32 x, u32 n) { return x >> n | x << (32 - n); }

static void block(u32 h[8], const u8 *p)
{
	u32 w[64], v[8], i, a, b;

	for (i = 0; i < 16; i++, p += 4)
		w[i] = (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
	for (; i < 64; i++)
		w[i] = w[i - 16] + w[i - 7] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) +
		       (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
	for (i = 0; i < 8; i++)
		v[i] = h[i];
	for (i = 0; i < 64; i++) {
		a = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
		b = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
		v[7] = v[6], v[6] = v[5], v[5] = v[4], v[4] = v[3] + a;
		v[3] = v[2], v[2] = v[1], v[1] = v[0], v[0] = a + b;
	}
	for (i = 0; i < 8; i++)
		h[i] += v[i];
}

void sv_sha256(const u8 *p, u32 n, u8 out[32])
{
	u32 h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	u32 total = n, i;
	u8 t[128];

	for (; n >= 64; n -= 64, p += 64)
		block(h, p);
	memset(t, 0, sizeof t);
	memcpy(t, p, n);
	t[n] = 0x80;
	i = n < 56 ? 64 : 128;
	t[i - 5] = (u8)(total >> 29);
	t[i - 4] = (u8)(total >> 21), t[i - 3] = (u8)(total >> 13), t[i - 2] = (u8)(total >> 5), t[i - 1] = (u8)(total << 3);
	block(h, t);
	if (i == 128)
		block(h, t + 64);
	for (i = 0; i < 32; i++)
		out[i] = (u8)(h[i / 4] >> (24 - 8 * (i & 3u)));
}

static void put32(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24); }

void cal_header_build(u8 out[CAL_HDR_BYTES], const struct cal_meta *m, const u8 *data)
{
	static const char magic[8] = { 'D', 'P', 'O', 'S', 'C', 'A', 'L', '1' };
	u32 i, k, c = ~0u;

	memset(out, 0, CAL_HDR_BYTES);
	memcpy(out, magic, 8);
	put32(out + 8, 1);
	put32(out + 12, CAL_HDR_BYTES);
	for (i = 0; i < 4; i++)
		put32(out + 16 + 4 * i, m->sid[i]);
	memcpy(out + 32, m->jedec, 3);
	put32(out + 36, CAL_ADDR);
	put32(out + 40, CAL_BYTES);
	for (i = 0; i < 9; i++)
		put32(out + 44 + 4 * i, m->fw_sum[i]);
	sv_sha256(data, CAL_BYTES, out + 80);
	for (i = 0; i < 508; i++)
		for (c ^= out[i], k = 0; k < 8; k++)
			c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
	put32(out + 508, ~c);
}
