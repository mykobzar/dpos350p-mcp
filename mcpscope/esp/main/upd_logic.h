// M0-B: ESP module firmware update — logic without IDF (frames 9, 10; HTTP receive and "apply"). Layout — ../FRAMES.md.
// Built into the firmware (main.c → upd_esp.c → this file) and on the PC with upd_port_* stubbed (test/test_upd.c).
// No pins here: not a single gpio call; access to flash, time and partitions — only through upd_port_*.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Wi-Fi exception (per the ESP module spec §9.3, 2026-11-26): "apply" over HTTP when the processor does not respond.
// Development builds — 1; final — idf.py -D UPD_WIFI_APPLY=0 (main/CMakeLists.txt). Decision on the final builds — R-46.
#ifndef UPD_WIFI_APPLY
#define UPD_WIFI_APPLY 1
#endif

#define UPD_QUIET_US     (60LL * 1000000)   // "processor not responding": no valid frame for this long (spec §9.3: N ≥ 60 s)
#define UPD_RX_IDLE_US   (60LL * 1000000)   // receive with no pieces for this long — abandoned (TIMEOUT)
#define UPD_PROBE_MAX    65536u             // a probe of the frame 9/10 path — not longer than this
#define UPD_HEAD         112u               // the first piece is not shorter: header, description, version, project name
#define UPD_PROJECT      "dposesp"
#define UPD_SECTOR       4096u              // ESP module flash sector: erase — one at a time under its own lock (M0-S, S-3)

enum { UPD_SRC_NONE = 0, UPD_SRC_CPU = 1, UPD_SRC_HTTP = 2 };
enum { UPD_IDLE = 0, UPD_RX, UPD_READY, UPD_APPLYING, UPD_FAILED, UPD_PROBE_RX, UPD_PROBE_OK };
enum { UPD_OK = 0, UPD_E_BUSY_FPGA, UPD_E_BUSY_OTHER, UPD_E_TRIAL, UPD_E_SIZE, UPD_E_SAME, UPD_E_CHIP, UPD_E_IMAGE,
       UPD_E_CRC, UPD_E_VERIFY, UPD_E_WRITE, UPD_E_STATE, UPD_E_MISMATCH, UPD_E_NEED_DEVICE, UPD_E_NOTHING,
       UPD_E_BAD_ARG, UPD_E_TIMEOUT, UPD_E_NO_MEM, UPD_E_CANCELLED, UPD_E_BUSY_UPDATE };
#define UPD_IGNORED (-1)                    // piece dropped without a state change (repeat, gap, foreign, flash busy)

enum { UPD_OP_STATE = 0, UPD_OP_BEGIN, UPD_OP_APPLY, UPD_OP_CONFIRM, UPD_OP_CANCEL, UPD_OP_RESTART,   // 5 — since 0.14.3 (M0.2, No. 85)
       UPD_OP_KEY_RELEASE };   // 6 — M1-A (spec §5.4 item 4): "release the key"; parsed by upd_esp.c, upd_frame10 answers BAD_ARG
#define UPD_FL_PROBE 1u

// reply flags (word 8)
#define UPD_F_TRIAL      (1u << 0)
#define UPD_F_WIFI_APPLY (1u << 1)
#define UPD_F_WIFI_BUILT (1u << 2)
#define UPD_F_CPU_QUIET  (1u << 3)
#define UPD_F_FPGA_BUSY  (1u << 4)
#define UPD_F_PROBE      (1u << 5)
#define UPD_F_RUN_KNOWN  (1u << 6)
#define UPD_F_LINK       (1u << 7)        // the SPI link is listening (link task running)

#define UPD_REPLY_MAGIC 0x31555344u         // "DSU1"
#define UPD_REPLY_LEN   144u

// ---- port layer: in the firmware — upd_esp.c, on the PC — test/ ----
int64_t  upd_port_now_us(void);
uint32_t upd_port_crc32(uint32_t crc, const uint8_t *p, size_t n);   // like esp_rom_crc32_le
bool     upd_port_fpga_busy(void);          // FPGA design load in progress (s_fl_busy)
bool     upd_port_flash_take(void);         // ESP module flash write allowed (no FPGA design load); false — refused
void     upd_port_flash_give(void);
bool     upd_port_pending(void);            // the running firmware is on probation
int      upd_port_trial_left_s(void);
int      upd_port_mark_valid(void);         // confirm the running one; 0 — yes
uint32_t upd_port_part_size(void);          // size of the second partition
uint16_t upd_port_chip_id(void);
bool     upd_port_run_image(uint32_t *len, uint32_t *crc);   // length and CRC-32 of the running image; false — cannot tell
int      upd_port_ota_begin(void);          // 0 — yes; erases only the first sector of the second partition
int      upd_port_ota_erase(uint32_t off);  // erase one sector (UPD_SECTOR) of the second partition at offset off; 0 — yes
int      upd_port_ota_write(const uint8_t *p, size_t n);   // writes into already erased flash (no erase inside)
int      upd_port_ota_end(void);            // 0 — the image is valid
void     upd_port_ota_abort(void);
int      upd_port_set_boot(void);           // select the second partition for boot; 0 — yes
void     upd_port_restart(void);            // restart after the reply (like restart_later 0.13.11)
int64_t  upd_port_link_since_us(void);     // when the SPI link (link task) was started; −1 — not started
void     upd_port_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- logic ----
void upd_init(const char *run_ver);
void upd_cpu_frame(void);                   // a valid processor frame (correct checksum; kinds 4, 6 — correct magic and length)
bool upd_cpu_quiet(void);
bool upd_wifi_apply_allowed(void);
int  upd_begin(int src, uint32_t len, uint32_t crc, uint32_t flags, const char *ver);
int  upd_piece(int src, uint32_t total, uint32_t off, uint32_t crc_total, const uint8_t *d, uint32_t n);
int  upd_apply(int src, uint32_t len, uint32_t crc);
int  upd_confirm(int src);
int  upd_cancel(int src);
// M0.2 (No. 85, spec §9.2): whether the ESP module may be restarted by frame 10 op 5 — UPD_OK, UPD_E_BUSY_UPDATE or UPD_E_BUSY_FPGA.
// The op 5 frame itself is parsed by upd_esp.c (upd_sl_frame) before upd_frame10: no new upd_port_* stubs — the PC models that build this file
// (tools/m0/cmodel, loader/host) do not change; upd_frame10 still answers BAD_ARG to op 5 (as in 0.14.2).
// key_held — the power-button switch is pressed; rx_busy — an HTTP firmware receive request is in progress (s_ota_busy).
int  upd_restart_check(bool key_held, bool rx_busy);
void upd_fail(int src, int code);           // the source aborted the receive (HTTP: connection dropped)
int  upd_state(void);
int  upd_state_peek(void);                // without checking for an abandoned receive (for cfg, without locking)
void upd_refresh_run(void);              // compute the length and CRC-32 of the running firmware, if not yet done
uint32_t upd_rx_next(void);
int  upd_last_err(void);

// frames (frame data without the DSL1 header; out — reply buffer ≥ UPD_REPLY_LEN)
void     upd_frame9(const uint8_t *p, uint32_t len);
uint32_t upd_frame10(const uint8_t *p, uint32_t len, uint32_t seq, uint8_t *out);
uint32_t upd_reply(uint8_t *out, uint32_t seq, uint32_t op, int result);
int      upd_state_json(char *buf, size_t n);   // without the outer curly braces: "\"state\":…"
const char *upd_err_name(int code);
