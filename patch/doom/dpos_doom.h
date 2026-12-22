/* Shared between the DOOM platform files (dg_dpos.c, syscalls.c). */
#pragma once

#define DG_LOG_SIZE 4096

extern char dg_log[DG_LOG_SIZE];
extern unsigned dg_log_len;

/* exit(code): 0 → reboot into the launcher menu; otherwise the last log lines on screen until Exit. Never returns. */
void dg_exit_screen(int code) __attribute__((noreturn));
