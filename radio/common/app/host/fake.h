/* RADIO, R4: app check on the PC — model of the RADIO FPGA design (fake.c) and core substitute (host.c). PC only. */
#pragma once
#include <stdint.h>
#include <stdio.h>

extern uint64_t vt_ns;                        /* virtual time, ns */
void vt_advance(uint64_t ns);                 /* advance time (the FPGA model catches up) */

/* FPGA model */
enum { FK_RADIO = 0, FK_STOCK = 1 };
void fake_init(int kind, FILE *log);
void fake_run_to(uint64_t t);                 /* events up to t */
int  fake_read(uint16_t a, uint8_t *d, uint32_t n);
int  fake_write(uint16_t a, const uint8_t *d, uint32_t n, int fast);
void fake_pe1(int on);                        /* pin PE1 (frame output) */
void fake_csi(int on);                        /* bus in CSI mode */
void fake_clk0(uint32_t hz);
void fake_clk1(uint32_t hz);
void fake_ring(int on);                       /* processor CSI ring started */
void fake_unmute_token(void);                 /* UNMUTE button touch (scenario harness) */
void fake_exit_check(const char *path);       /* check of the exit state (after radio stop) */
void fake_report(FILE *f);
int  fake_violations(void);
void fake_viol(const char *fmt, ...);
uint64_t fake_writes(void);

void fake_set_skew(const double ps[8]);
void fake_set_invert(int on);
void fake_set_strong(int on);
void fake_set_start_refuse(uint32_t n);
void fake_set_offsets(int on);
void fake_set_quiet(int on);
void fake_set_caps35(uint8_t c);
void fake_set_snap_lose(uint32_t every);
void fake_set_build(int n);                   /* model build number 0xF6NN: < 3 — CH1/CH2 snapshot interleaved per sample (as 0xF602) */
void fake_set_glitch_force(int on);            /* V5b: lane 6 glitches at any receive settings */
uint32_t fake_rx_glitches(void);              /* glitched receive samples delivered in snapshots */
int fake_last_audio_peak(void);                /* largest |sample| of the last 48 audio samples */
void fake_set_ref_ppm(double ppm);              /* V6: drift of the device reference (clock crystal), ppm */
void fake_set_hum(double mv);                 /* interference on the CH2 input: 50 Hz of amplitude mv + 100 Hz edges, mV */
uint32_t fake_snaps_lost(void);
uint32_t fake_auto_reenable(void);
int32_t fake_dac(void);
double fake_clk0_min_gap_ms(void);
uint32_t fake_clk0_max2s(void);
uint32_t fake_pwm2(void);
uint32_t fake_pwm2_writes(void);
double fake_ch2_dc(void);
void fake_set_zero_jitter(double a);
uint32_t fake_starts_refused(void);
uint32_t fake_clk0_changes(void);
int fake_lanes_home(void);
double fake_image_dbc(double f);

/* processor CSI ring (host.c) */
int  host_ring_push(const uint8_t *frame, uint32_t len);   /* 0 — accepted, −1 — no room / ring stopped */

/* Pluto recordings */
int rec_load(const char *dir);
