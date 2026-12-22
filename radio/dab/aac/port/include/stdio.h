/* R4-g. stdio.h for faad2: there are no files and no output. The live fprintf(stderr, ...) calls of faad2 (broken-stream warnings:
   decoder.c:996, ps_dec.c:1505-1519, syntax.c:2602-2672) are only counted in aac_port_nwarn. */
#ifndef AAC_PORT_STDIO_H
#define AAC_PORT_STDIO_H
#include <stddef.h>
typedef struct aac_port_file FILE;
#define stderr ((FILE *)0)
#define stdout ((FILE *)0)
extern unsigned aac_port_nwarn;
static inline int fprintf(FILE *f, const char *fmt, ...) { (void)f; (void)fmt; aac_port_nwarn++; return 0; }
static inline int printf(const char *fmt, ...) { (void)fmt; aac_port_nwarn++; return 0; }
#endif
