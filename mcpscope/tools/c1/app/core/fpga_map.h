/* Register map of the loaded FPGA design: one call per setting, the same for scope8 (8-bit registers, docs/46 §5) and scope9
 * (16-bit bus v1, docs/52 §2). Modules call these instead of raw register numbers, so they work with both designs.
 * The design is taken from the signature of the last fpga_id_read (fpga_sig[1] = '9' → scope9, else the scope8 map, which
 * is also the stock-compatible one for the input channel registers). Call fpga_map_detect() after loading a design.
 * Returns: 0 done, FM_UNSUPPORTED = this design has no such register (nothing written). */
#pragma once
#include "hw.h"

#define FM_UNSUPPORTED (-1)
enum { FM_SCOPE8 = 8, FM_SCOPE9 = 9 };
int fpga_map_detect(void);                      /* reads ID + signature now; → FM_SCOPE8 / FM_SCOPE9, 0 = unknown design (fm_* refuse) */
int fpga_map_kind(void);                        /* from the last fpga_id_read, no bus access */

/* ---- stream to CSI (block K) */
int fm_stream(u8 mode8);                        /* scope8 0x7E byte: bit0 on, bit1 counter, 6:4 lane (bit2, bit7 scope8 only); 0 = off */
int fm_stream_lines(u32 lines);                 /* lines per frame (VSYNC), 0 = one frame */
int fm_rice(int on, u32 order, u32 bits);       /* FPGA Rice: order 0..2, bits 4..8; on = 0: raw stream */
int fm_rice_mids(const u8 mid[8]);              /* middle code per lane */
int fm_rice_status(u32 *busy, u32 *ovf, u32 *drop);
/* scope9-S (docs/63): block G and Rice v2 — capability bits 13/14 of 0x0012; FM_UNSUPPORTED elsewhere */
u32 fm_caps(void);                              /* scope9 0x0012/13; 0 on scope8 */
int fm_has_dec(void);                           /* G and Rice v2 both there (the stream source G needs the v2 coder) */
int fm_has_rk2(void);                           /* codec 3 is Rice v2 (0xA6, B 4..16) */
int fm_dec_set(u32 mode, u32 n, u32 sh, u32 ow, int two_ch);   /* mode 0 pick 1 min/max 2 mean 3 sums; N 24 bit; taken at stream on */
int fm_dec_err(void);                           /* 0x0506 bit 0: G cannot do this configuration */
int fm_stream_src_dec(int on, u32 mid16);       /* 0x0A06 / 0x0A18-19 */
int fm_stream_flags(void);                      /* 0x0A10 (scope8 0x53): busy, dropped, coder input error, G overrun */

/* ---- receive (block A): delays and ADC clock */
enum { FM_DLY_DATA, FM_DLY_CLK, FM_DLY_PCLK };
int fm_delay_step(int kind, u32 lane, int steps);   /* steps > 0 later, < 0 earlier, 29 ps each (PCLK: lane ignored) */
int fm_delay_pos(int kind, u32 lane);           /* scope9: current position 0..127; scope8: FM_UNSUPPORTED */
int fm_rx_edge(u8 mask);                        /* bit per lane: 1 = IDDR Q1 */
int fm_clk_duty(u32 duty);                      /* 0 4/4, 1 5/3, 2 3/5 */
int fm_clk_rot(u32 slots);                      /* shift of the ADC clock patterns 0..7 slots of 1.05 ns */

/* ---- input channels (relays, PWM) */
int fm_vdiv(u32 ch, u32 idx);                   /* ch 0/1, relay index 0..11 (20 V .. 5 mV/div) */
int fm_bw(u32 ch, u32 bw);                      /* 0 full, 1 150 MHz, 2 20 MHz */
int fm_ac(u32 ch, int ac);
int fm_chmode(u32 m);                           /* as stock 0x2E */
int fm_hold_b(int v);                           /* pin 41 */
int fm_pwm(u32 n, u32 duty);                    /* n 0 CH1, 1 CH2 only; 12 bits (generator PWM: fm_gen_regw, windows) */

/* ---- bus correction (block B, scope9 only) */
int fm_buscorr(u32 lane, int off_q, u32 gain); /* off in 1/4 code (−512..511), gain 1024 = 1.0 (0..4095) */
int fm_buscorr_en(int on);

/* ---- power and charge (scope9: 0x0B00 / 0x0B02 = 0xA5 / 0x0002 with both command bytes; scope8, stock: 0x6C / 0x03 = 1 / 0x02) */
int fm_btn_disable(int on);                     /* 1: the button does not power off (load over this design with the ESP key) */
int fm_power_off(void);                         /* unknown design: stock form 0x03 = 1, 0.3 s, then scope9 form 0x0B02 = 0xA5 */
int fm_charge_flag(void);                       /* pin 5: 1 = QC charger voltage */

/* ---- R1 ring (block D), its trigger result, measurements (block Zh) — docs/55 §3–4 (scope9 blocks ring_blk/meas_blk),
 * scope8: the fixed ring of scope8.v:164-191 read lane by lane. The scope9 blocks are not in the design yet: FM_S9_RING = 0
 * → FM_UNSUPPORTED; the register code below is written to docs/55 §4 and checked against the RTL of the blocks
 * (96be33c: addresses, flag bits, measurement offsets — host/tests/test_fpga_map_s9.py). It stays off until scope9.v
 * instantiates ring_blk/meas_blk and the output K reads the ring (then set FM_S9_RING 1, check on the device). */
#ifndef FM_S9_RING
#define FM_S9_RING 0
#endif
struct fm_ring_cfg { u32 nseg, seg_words, pre_words, post_words, auto_words, autom; };   /* 0 = design default */
struct fm_seg { u32 hit, forced, autof, frac256, frame_addr; u64 trig_sample, frame_word; };
struct fm_meas { u32 vmin, vmax, n, edges, had_edges; u64 sum, sumsq, first_edge, last_edge; };
int fm_ring_geometry(u32 *words, u32 *maxseg, u32 *samples_per_word);   /* scope8: 3070 words, 1 segment, 16 samples */
int fm_ring_arm(const struct fm_ring_cfg *c);   /* scope8: one segment, fixed pre/post (anything else FM_UNSUPPORTED) */
int fm_ring_stop(void);                         /* scope8: FM_UNSUPPORTED (it stops by itself) */
int fm_ring_ready(u32 *nready);                 /* → 1 all segments done, 0 still writing; *nready = segments done */
int fm_ring_seg(u32 k, struct fm_seg *s);       /* trigger and frame of segment k; scope8: k = 0, trig_sample from the oldest */
int fm_ring_out_lane(u32 lane, u32 bytes);      /* scope8: next PE1/CSI read gives this lane, bytes long (≤ 6144) */
int fm_meas_read(u32 ch, struct fm_meas *m);    /* scope8: FM_UNSUPPORTED (no measurement block) */

/* ---- generator output of scope8 (T-044, dpos350p/docs/53a_generator_bare.md): registers 0x73 offset PWM, 0x74 amplitude
 * PWM (12 bit, "hi, lo"), 0x75 last address of the form (N - 1), 0x76 form samples (pairs "hi, lo", 14 bit; any write turns
 * the output on, scope8.v:294-295). The core takes them only inside the windows below; CLK1 (DAC clock) is never written.
 * PWM windows lie inside the duty measured on the stock design (pins 27/32, docs/36 §15, pinsser2_20261107.npz); the
 * amplitude volts per PWM step are not measured on scope8 (🟡): see the doc for the worst case and the measurement needed. */
#define FM_GEN_OFF_MIN   2448u                  /* 0.5976 duty ≈ −0.5 V (stock: 0.554 −1 V, 0.641 0 V) */
#define FM_GEN_OFF_MAX   2856u                  /* 0.6973 duty ≈ +0.5 V (stock: 0.641 0 V, 0.754 +1 V) */
#define FM_GEN_OFF_ZERO  2626u                  /* 0.641 duty = 0 V (stock) */
#define FM_GEN_AMP_MIN   3600u                  /* largest amplitude allowed: scope8 power-on value (scope8.v:211), stock ≈ 1 Vpp */
#define FM_GEN_AMP_MAX   4000u                  /* smallest: stock 0.97 duty = amplitude 0 */
#define FM_GEN_AMP_SAFE  3990u                  /* "off": smallest amplitude inside the measured span */
#define FM_GEN_MID       0x2000u                /* DAC middle = output at the offset only (stock code of zero, docs/13 §1) */
#define FM_GEN_DEV_MAX   3000u                  /* |sample - 0x2000| ≤ 3000: worst case (probe 10X reading) ≤ 3.9 Vpp (SEC-T-044 F3) */
#define FM_GEN_N_MAX     2048u                  /* form RAM (scope8.v:342-352) */
enum { FM_GEN_E_FORMAT = 1, FM_GEN_E_RANGE = 2, FM_GEN_E_ORDER = 3 };
int fm_gen_is_reg(u32 reg);                     /* 0x73..0x76 */
/* Checked write of one generator register (data as for FPGA_REGW). → 0 done; FM_GEN_E_* or FM_UNSUPPORTED: nothing written,
 * *why says what. 0x75 = 0: start a form (the core's copy, FPGA untouched); 0x76: samples into the copy (after 0x75 = 0);
 * 0x75 = N - 1 (N ≥ 2, ≤ samples given): the whole form RAM written (copy + middle 0x2000), then gen_last — see fpga_map.c. */
int fm_gen_regw(u32 reg, const u8 *d, u32 n, const char **why);
int fm_gen_off(void);                           /* flat form 0x2000 (N = 1), smallest amplitude, offset 0 V, 0x6F = 1 */
void fm_gen_forget(void);                       /* FPGA_ARM of another design / disarm: a new form must start with 0x75 = 0 */
int fm_gen_rearm(int bus_free);                 /* FPGA_ARM of the same design (T-058): reload mark 0x6A held → all kept (1);
                                                   lost → form forgotten, output off if written (0) */
int fm_gen_mark_held(void);                     /* scope8: 0x68 reads the reload mark (BUS_TEST keeps it) */
void fm_gen_mark_put(void);
void fm_gen_clean(void);                        /* a freshly loaded design: output off by itself (scope8.v:208, 363) */
void fm_gen_clock_moved(void);                  /* GEN_CLK1 wrote CLK1 (T-059: restarts the wait of a "quiet" design) */
int fm_gen_dirty(void);                         /* 1: a generator register was written since the last fm_gen_off */
struct fm_gen_state { u32 dirty, wa_known, wa, valid_n, last, off_duty, amp_duty, max_dev; };
void fm_gen_get(struct fm_gen_state *s);

/* ---- checks for raw writes from the PC (fpga_cmds.c FPGA_REGW / FPGA_REGW16): 0 = allowed, else the reason */
const char *fm_regw16_refuse(u32 a, u32 k);
/* Still the design that was armed? Reads ID + signature (fills id, updates fpga_kind). want16 = USERCODE low 16 bits of the
 * signature at FPGA_ARM, had_sig = it had a signature. → 0 same, -1 no ID, -2 another design (signature or USERCODE changed) */
int fm_same_design(u8 id[8], u32 want16, int had_sig);
const char *fm_regw8_refuse(u32 reg);          /* scope9: always; scope8 / stock: 0x6C */
