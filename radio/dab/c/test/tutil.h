/* R4-a. Common code for host tests: reading model references (dump_ref.py → REF), recordings, checks. */
#ifndef TUTIL_H
#define TUTIL_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifndef REF                          /* make S=dir → REF = dir/dabc (as in fm/c/test) */
#define REF "/tmp/radio-scratch/dabc"
#endif
#ifndef REC
#define REC "recordings/dab_7B_190640.cs16"   /* your own DAB recording; override with -DREC=... */
#endif
static int t_fail;
#define CHECK(c, ...) do { if (!(c)) { t_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void *readall(const char *path, long *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) { printf("missing file %s (run test/dump_ref.py)\n", path); exit(2); }
	fseek(f, 0, SEEK_END); *len = ftell(f); fseek(f, 0, SEEK_SET);
	void *p = malloc(*len + 1);
	if (fread(p, 1, *len, f) != (size_t)*len) exit(2);
	fclose(f);
	((char *)p)[*len] = 0;
	return p;
}
static int t_done(const char *name)
{
	printf("%s: %s\n", name, t_fail ? "FAIL" : "OK");
	return t_fail ? 1 : 0;
}
#endif
