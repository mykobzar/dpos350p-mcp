/* mcpscope loader, stage L2: processor -> ESP module link and the PC commands ESP_* (0x0530…0x0539) — link and question interface.
 * Module frames 0.14.2 — mcpscope/esp/FRAMES.md 1.2.
 * The including file provides u8/u32, ldr.h (LDR_MENU, LDR_BATT_*, CH_*), proto.h (OK, E_*, struct cmd_result), proto_crc32.
 *
 * Three sides (as in ldr_apps.c / ah_*): the ldr_esp.c logic is the same for the device and the PC; the "port" es_port_* (SPI0 bus and time) and
 * the "environment" es_env_* (mode, busy, battery, wiping request copies outside this file) — on the device ldr_esp_dev.c,
 * on the PC — host/esp_port.c (model of the reply window and the real ESP module code upd_logic.c, cfg_logic.c, or an ESP module stub).
 * L2-S merge: the question and link interface is one (this file; the temporary ldr_esp_iface.h of task L2-B and both stubs are removed).
 * The link (ldr_esp.c) holds everything about the ESP module: admission, ESP_FW_APPLY, polling, the question record, the refusal memory (S-9),
 * the "apply" and "cancel" frames. The screen part (ldr_espq.c, ldr_ask.c, ldr_q.c) shows the question and, by the outcome,
 * calls the link: confirmation -> ldr_esp_q_confirmed, then (on the next tick) ldr_esp_apply_send; refusal or silence for
 * 60 s -> ldr_esp_q_refused. "Apply" is not sent without ldr_esp_q_confirmed (only it sets EQ_APPLYING). */
#pragma once

/* ---- PC commands ---- */
#define C_ESP_STATE      0x0530
#define C_ESP_NET_SET    0x0531
#define C_ESP_NET_FORGET 0x0532
#define C_ESP_FW_BEGIN   0x0533
#define C_ESP_FW_DATA    0x0534
#define C_ESP_FW_APPLY   0x0535
#define C_ESP_FW_CONFIRM 0x0536
#define C_ESP_FW_STAT    0x0537
#define C_ESP_RESTART    0x0538
#define C_ESP_FW_CANCEL  0x0539
#define C_ESP_KEY_RELEASE 0x053A               /* L4-B: "release the key" — frame 10 op 6 (Ch-008) */
#define C_ESP_FACTORY_RESET      0x053B        /* 3.1.0 (T8, Ch-050): request — the question on the screen; frame 11 op 5 only after it */
#define C_ESP_FACTORY_RESET_STAT 0x053C        /* 3.1.0: state of that request */
#define C_ESP_FIRST      0x0530
#define C_ESP_LAST_USED  0x053C
#define C_ESP_LAST       0x053F                /* 0x053D…0x053F are free — E_UNKNOWN_CMD */
#define CAPS_ESP         (1u << 19)            /* GET_INFO +8, bit 19 */
#define CAPS_KEY_RELEASE (1u << 21)            /* L4-B: bit 21 — ESP_KEY_RELEASE and "key held" after APP_START */
#define CAPS_ESP_SETUP   (1u << 22)            /* 3.1.0: bit 22 — ESP_NET_SET op 4 (admin password), ESP_FACTORY_RESET and its STAT */

/* ---- reply layouts ---- */
#define ESP_STATE_LEN 292u
#define ESP_FW_LEN    168u
#define ES_DSU1_LEN   144u
#define ES_DSC1_LEN    72u
#define ES_DLN1_LEN    28u                     /* bytes 52…79 of a kind 5 reply */
#define ES_DSF1_WORDS  10u                     /* words 2…11 of a kind 8 reply */
#define ESP_KEY_LEN   192u                     /* L4-B: ESP_KEY_RELEASE reply (layout — ldr_esp.c es_cmd_key_release; author's choice) */
#define ESP_RST_LEN    80u                     /* 3.1.0: ESP_FACTORY_RESET / _STAT reply (RST block, ldr_esp.c es_rst_block) */

/* state of the ESP module firmware question — FW block +0 */
enum { EQ_NONE = 0, EQ_WAIT = 1, EQ_DECLINED = 2, EQ_TIMEOUT = 3, EQ_APPLYING = 4, EQ_DONE = 5, EQ_FAIL_MODULE = 6,
       EQ_FAIL_COND = 7, EQ_UNVERIFIED = 8 };
/* FW block +3 flags */
#define EQF_DSU1     1u                        /* DSU1 in the reply is valid */
#define EQF_POLL     2u                        /* the question was raised by the loader poll: the image came over Wi-Fi */
#define EQF_DROPPED  4u                        /* after refusal or silence the ESP module confirmed that the image was dropped */

/* state of the "reset the module" question — RST block +0 (3.1.0; the same numbers as EQ_* where the meaning is the same) */
enum { RQ_NONE = 0, RQ_WAIT = 1, RQ_DECLINED = 2, RQ_TIMEOUT = 3, RQ_SENDING = 4, RQ_DONE = 5, RQ_FAIL_MODULE = 6,
       RQ_FAIL_COND = 7, RQ_UNVERIFIED = 8 };
/* RST block +3 flags */
#define RQF_DSC1     1u                        /* DSC1 in the block is valid */
#define RQF_AFTER    2u                        /* that DSC1 was read after the reset frame (otherwise: at the request) */
#define RQ_NOT_VISIBLE 255u                    /* RQ_FAIL_MODULE reason: the settings are still there, the module gave no result */

/* detail */
enum { ED_NOT_MENU = 1, ED_BUSY = 2, ED_COOLDOWN = 3, ED_BATT_LOW = 4, ED_BATT_UNKNOWN = 5, ED_NO_ANSWER = 16,
       ED_BAD_REQ = 17, ED_NO_IMAGE = 18, ED_WRONG_IMAGE = 19, ED_UNSUPPORTED = 21, ED_NOT_DONE = 23,
       ED_UNVERIFIED = 24, ED_ROLLED_BACK = 25, ED_DECLINED = 26, ED_KEY_UNSUPPORTED = 27, ED_SETUP_UNSUPPORTED = 28,
       ED_LOCKED = 29, ED_MODULE = 0x0100 };
/* 3.1.0: ED_SETUP_UNSUPPORTED (28, E_UNSUPPORTED) — the ESP module does not know frame 11 op 4 / op 5 (older than 0.16.0 answers
 * BAD_ARG, FRAMES 1.6 §4). ED_LOCKED (29, E_STATE) — ESP_FW_CONFIRM: the trial firmware started LOCKED (DSC1 flag 9); it is not
 * confirmed (the ESP module would answer STATE to frame 10 op 3) and returns to the previous firmware by itself within 300 s. */
/* L4-B: ED_KEY_UNSUPPORTED (27, E_UNSUPPORTED) — the ESP module does not know frame 10 op 6 (older than 0.15.0 answers BAD_ARG, FRAMES §2);
 * the number is the L4-B author's choice (an addition to the detail list). */
/* L4-B: outcome of "release the key" (es_key_release) */
enum { KR_OK = 0, KR_UNSUPPORTED = 1, KR_NO_ANSWER = 2, KR_REFUSED = 3 };

/* The question record (what is shown to the operator and what is checked before "apply"). The screen part draws from it. */
struct esp_q {
	u32 state;                                 /* EQ_* */
	u32 channel;                               /* CH_USB / CH_WIFI */
	u32 flags;                                 /* EQF_POLL, EQF_DROPPED (EQF_DSU1 is set by the command reply) */
	u32 reason;                                /* EQ_FAIL_COND — detail; EQ_FAIL_MODULE — last_err, 1 or 255 */
	u32 batt;                                  /* battery at the request (0…10) */
	u32 len, crc, src;                         /* the shown image: DSU1 +24, +28, +72 */
	u8 ver[32];                                /* version of the shown image, DSU1 +76 (as received) */
	u32 run_known, run_len, run_crc;           /* running firmware: flag DSU1 +32 bit 6, +36, +40 */
	u8 run_ver[32];                            /* DSU1 +108 */
};

/* The record of the "reset the module" question (3.1.0). No password is ever in it: DSC1 carries none. */
struct esp_rq {
	u32 state;                                 /* RQ_* */
	u32 reason;                                /* RQ_FAIL_COND — detail; RQ_FAIL_MODULE — result of the ESP module or RQ_NOT_VISIBLE */
	u32 flags;                                 /* RQF_* */
	u8 dsc[ES_DSC1_LEN];                       /* DSC1: at the request, then after the reset frame */
};

/* ---- the link provides (called by the screen part and loader.c) ---- */
static int proto_esp_cmd(uint16_t cmd, const u8 *p, u32 n, struct cmd_result *r, u32 now);  /* 0x0530…0x053F */
/* 3.1.0 (return 1 of A5, C-2): a request refused BEFORE proto_esp_cmd (loader.c proto_cmd: apps_wait_gate while the loader waits
 * for the ESP module after power-on) — for ESP_NET_SET the same wipes as at every exit of the command (lin, frame buffer, in_buf,
 * RX ring, stock USB buffer). Every refusal placed in front of proto_esp_cmd has to call it. */
static void ldr_esp_refused_early(uint16_t cmd, const u8 *p, u32 n);
static void ldr_esp_poll(u32 now);             /* menu tick: poll the ESP module once per 1 s */
enum { ES_SEEN_WAIT = 0, ES_SEEN_OK = 1, ES_SEEN_ABSENT = 2 };
static u32 ldr_esp_seen(u32 now);              /* 2.6.0: the module as the menu header shows it (from the poll above, no frames of its own) */
static int ldr_esp_nor_free(u32 now);          /* S-7: 1 — the ESP module reply window is closed, NOR and stock functions are allowed */
static void es_sent(void);                     /* L4-S return 1 (S-3): a frame with a reply went out — the window may be open */
static void es_reply_good(void);               /* L4-S return 1 (S-3): a valid reply was read — the window is closed */
static const struct esp_q *ldr_esp_q(void);   /* what to show in the question */
/* The operator confirmed the shown question (holding "update" for 2 s): EQ_WAIT -> EQ_APPLYING. No frames to the ESP module. */
static void ldr_esp_q_confirmed(void);
/* After ldr_esp_q_confirmed (only in state EQ_APPLYING, otherwise sends nothing): conditions again (Cond-1, battery >= 40 %, Cond-5), the ESP module "state" is checked against
 * what was shown (READY, len, crc, version, source), then frame 10 op 2 (class B) and the outcome by state. -> EQ_DONE,
 * EQ_FAIL_MODULE, EQ_FAIL_COND, EQ_UNVERIFIED (the same — in ldr_esp_q()->state). Returns with the reply window closed. */
static u32 ldr_esp_apply_send(u32 now);
/* Operator refusal (EQ_DECLINED) or silence for 60 s (EQ_TIMEOUT): frame 10 op 4 (the image is dropped), memory
 * of the refusal (len, crc, version — until the loader restarts), flag EQF_DROPPED when the ESP module confirms. */
static void ldr_esp_q_refused(u32 state, u32 now);
/* L4-B: "release the key" by the operator's decision on the screen ("POWER OFF", ldr_key.c) — frame 10 op 6, then the "state"
 * frame 8 (word 11 — key held). -> KR_*. Returns with the reply window closed (S-7). */
static u32 ldr_esp_key_release_send(u32 now);
/* 3.1.0, the "reset the module" question (ESP_FACTORY_RESET). The screen part (ldr_espq.c) shows it and calls, by the outcome:
 * confirmation -> ldr_esp_rst_confirmed (RQ_WAIT -> RQ_SENDING, no frames), then on the next tick ldr_esp_rst_send: conditions
 * again, then frame 11 op 5 — the only place where it goes to the ESP module, and only in RQ_SENDING; refusal or silence for
 * 60 s -> ldr_esp_rst_refused (no frames: nothing was sent). Both return with the reply window closed. */
static const struct esp_rq *ldr_esp_rst_q(void);
static void ldr_esp_rst_confirmed(void);
static u32 ldr_esp_rst_send(u32 now);
static void ldr_esp_rst_refused(u32 state, u32 now);
/* L4-S return 1 (S-2): the loader entered the menu (power-on, REBOOT, watchdog) — with the first poll exchange read the
 * "state" frame 8 (word 11 — key held); after that, while the "key held" record stands, every second poll is that frame (M-4). */
static void ldr_esp_menu_enter(void);
/* ---- the screen part provides (ldr_q.c, ldr_espq.c, ldr_key.c; in the L2-A link tests — the model host/esp_host.c) ---- */
static int ldr_key_held(void);                 /* L4-B: 1 — key held after a load failure, no decision yet (ldr_key.c) */
static int ldr_key_asking(void);               /* L4-B: 1 — the "retry / power off" question is on the screen */
static void ldr_key_seen(u32 held);            /* L4-B: the ESP module answered "key held" = held after "release the key" */
static void ldr_key_dsf(u32 held, u32 stock, u32 state);   /* L4-S return 1 (S-2, M-4): DSF1 was read — words 11, 10, 2 */
static void ldr_key_released_unverified(void); /* L4-S return 1 (M-3): op 6 = OK, DSF1 after it was not read */
static int ldr_q_busy(void);                   /* 1 — an L2 question is on the screen (or waits for the screen) or its action is running */
/* Post the ESP module firmware question from ldr_esp_q() (state is already EQ_WAIT). 0 — posted; != 0 — not possible (screen busy). The
 * question itself (free screen 0.5 s, first second, 2 s hold, 60 s) is run by the screen part, and by the outcome it calls
 * ldr_esp_q_confirmed + ldr_esp_apply_send or ldr_esp_q_refused. REBOOT removes the question without a call. */
static int ldr_q_esp_post(u32 channel, u32 now);
static void ldr_q_esp_view(u32 now, u8 *secs_left, u8 *phase);   /* FW block +1, +5 in EQ_WAIT */
/* 3.1.0: the same two for the "reset the module" question (state is already RQ_WAIT). */
static int ldr_q_rst_post(u32 now);
static void ldr_q_rst_view(u32 now, u8 *secs_left, u8 *phase);   /* RST block +1, +5 in RQ_WAIT */

/* ---- port (device — ldr_esp_dev.c; PC — host/esp_host.c) ---- */
static void es_port_on(void);                  /* SPI0 clock and FIFO reset (el_bus_on) */
static void es_port_off(void);                 /* reset the TX and RX FIFOs, clock back (el_bus_off) */
static int es_port_tx(const u32 *buf, u32 bytes);   /* CS boundary, transmit (multiple of 32), CS boundary; 0 / −1 */
static int es_port_rx(u32 *buf, u32 bytes);    /* idle 256 bytes, CS boundary, read bytes (multiple of 32), CS boundary */
static void es_port_delay_us(u32 us);
static u32 es_port_ms(void);                   /* milliseconds (FW_TICK_MS) */
static u32 es_port_seq(void);                  /* ++el_seq — shared with frames 7/8 */
static u32 *es_port_fbuf(void);                /* frame buffer >= 4096 bytes (ae_frame_buf) */
#define ES_FBUF_BYTES 4128u

/* ---- environment ---- */
static u32 es_env_mode(void);                  /* ldr_mode */
static int es_env_busy(void);                  /* Cond-5: app start, FPGA design load (ldr_other_busy, accepted start) */
static int es_env_question(void);              /* a question of any kind on the screen (loader update, ESP module, deletion) */
static u32 es_env_batt(void);                  /* ldr_batt_level(): 0…10, LDR_BATT_UNKNOWN */
static void es_env_wipe_secret(void);          /* ESP_NET_SET: wipe request copies outside ldr_esp.c (in_buf, RX ring) */
