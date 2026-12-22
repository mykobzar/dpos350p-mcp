/* R4-g. Input preparation for the emulator: a chunk of a Pluto cs16 recording → "DDC output", as fm_host --R 1 (×16, shift (−j)^n),
   or model synthetic data (scratchpad/fmc/NAME.cs16) as is. prep IN.cs16 OUT.bin START_SAMPLE COUNT DDC(0/1) */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
int main(int argc, char **argv)
{
	if (argc < 6) return 2;
	FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
	if (!f || !o) return 2;
	long st = atol(argv[3]), n = atol(argv[4]);
	int ddc = atoi(argv[5]);
	fseek(f, st * 4, SEEK_SET);
	int16_t *raw = malloc((size_t)n * 4);
	n = (long)fread(raw, 4, (size_t)n, f);
	for (long j = 0; ddc && j < n; j++) {
		long i = st + j;                          /* shift phase — from the start of the recording, as fm_host */
		int32_t xr = raw[2 * j] * 16, xi = raw[2 * j + 1] * 16, yr, yi;
		switch (i & 3) {
		case 0: yr = xr; yi = xi; break;
		case 1: yr = xi; yi = -xr; break;
		case 2: yr = -xr; yi = -xi; break;
		default: yr = -xi; yi = xr; break;
		}
		raw[2 * j] = (int16_t)(yr > 32767 ? 32767 : yr < -32768 ? -32768 : yr);
		raw[2 * j + 1] = (int16_t)(yi > 32767 ? 32767 : yi < -32768 ? -32768 : yi);
	}
	fwrite(raw, 4, (size_t)n, o);
	fclose(o);
	printf("%s: %ld samples from %ld%s\n", argv[2], n, st, ddc ? " (DDC ×16, (−j)^n)" : "");
	return 0;
}
