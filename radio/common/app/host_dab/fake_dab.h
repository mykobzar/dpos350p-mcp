/* RADIO, R6, PC only: model of the radio layer and the RADIO FPGA design for DAB mode (fake_dab.c). Types — as core/hw.h (not included:
 * on the PC hw.h conflicts with <string.h> over size_t). */
#pragma once
#include <stdint.h>
#include <stdio.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

extern uint64_t vt_ns;
void vt_advance(uint64_t ns);
int  fk_load(const char *cs16, double rms);
void fk_log(FILE *f);
void fk_viol(const char *fmt, ...);
int  fk_violations(void);
const char *fk_viol_text(int i);
void fk_unmute_token(void);
int  fk_audio_is_off(void);
uint32_t fk_underruns(void), fk_played(void), fk_en_count(void), fk_port_writes(void), fk_ring_max(void), fk_ring_lost(void);
uint32_t fk_frames(void), fk_fs_ach(void), fk_fs_nom(void), fk_wav_n(void);
uint64_t fk_pause_max_ns(void), fk_first_play(void);
void fk_vrange(int *mn, int *mx);
void fk_wav(FILE *f);
void fk_exit_check(const char *path);
void fk_reset_audio_checks(void);

/* dabm.h contract (implemented in fake_dab.c) and what the model calls */
uint32_t rfd_fs_max(void);
int  rfd_tune(uint32_t f_hz, uint32_t fs_nom, uint32_t r2, uint32_t s);
int  rfd_state(uint32_t *fs_ach);
void rfd_poll(void);
void rfd_stop(void);
uint32_t rfd_clk_changes(void);
void dabm_frame(const u8 *frame, u32 len);
void rf_aud_stop_now(void);
