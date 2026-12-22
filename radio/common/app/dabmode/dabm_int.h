/* RADIO, R6: DAB+ mode — internal declarations of the module (shared by dabm.c, dabm_aud.c, dabm_jpg.c, dabm_ui.c). */
#pragma once
#include "dabm.h"
#include "dab_pipe.h"

extern dab_pipe_t dabm_P;                /* dab/pipe path: a single instance (≈ 1.8 MB .bss) */
extern struct dabm_status dabm_S;

/* audio (dabm_aud.c): from the path into the same queue as FM (rf_aud_push). expect — a service is selected and audio is expected */
void dabm_aud_reset(void);
void dabm_aud_pump(u32 now_ms, int expect);
u32  dabm_aud_rebuf(void);

#include "dabm_jpg.h"

/* text: fixed-point -> string */
void dabm_fx(char *b, u32 n, s32 v, int dec);     /* v / 10^dec with dec digits: "-31.4" */
