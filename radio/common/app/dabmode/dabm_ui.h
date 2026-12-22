/* RADIO, R6: DAB+ mode screens (mockups dab_main.png, dab_list.png, dab_meas.png).
 * The module draws ONLY the page contents (rows 2…13). The top bar, message row (r14), bottom buttons, DIAG and
 * the ui_sched scheduler are as for FM (radio/rf_ui.c); for them this module provides words (dabm_ui_status, dabm_ui_msg, dabm_ui_b1/b2). */
#pragma once
#include "ui.h"

enum { DABM_P_MAIN = 0, DABM_P_LIST = 1, DABM_P_MEAS = 2 };   /* the same numbers as P_MAIN/P_LIST/P_MEAS in rf_ui.c */

void dabm_ui_build(struct ui_sched *s, int page);   /* after status_init(), before the message row and the buttons */
void dabm_ui_set(int page, u32 now_ms);             /* every 200 ms (rf_ui_tick); fields cost 0 pixels if unchanged */
/* page touch outside the buttons: -> 1 — a service is selected (the caller builds MAIN), 0 — no */
int  dabm_ui_touch(int page, int x, int y);
/* buttons 1, 2 (slots 0 and 1): labels and actions. MAIN: "< SERV" "SERV >"; LIST: "SCAN"/"STOP" "PAGE"; MEAS — as FM */
const char *dabm_ui_b1(int page);
const char *dabm_ui_b2(int page);
int  dabm_ui_button(int page, int b);               /* b = 0 / 1; -> 1 — handled (MEAS is not handled: RESET/EXIT — FM) */
/* top bar: app "DAB+", status word, FIG 0/10 clock */
void dabm_ui_status(const char **app, const char **state, u16 *state_col, char *clock6, u16 *clock_col);
/* mode message row (scan progress, clock on MEAS, error): -> 1 — present (in b, colour *col) */
int  dabm_ui_msg(int page, char *b, u32 n, u16 *col);
