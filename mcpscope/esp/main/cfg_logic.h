// M0-B: ESP module settings via frame 11 (per the ESP module spec; layout ../FRAMES.md §4). Logic without IDF and without pins.
// Passwords: only in NVS; never in a reply, the log, or the state JSON. The received buffer with a password is wiped after parsing.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// T8: op 4 — set the admin password (layout of op 2), op 5 — reset to NEVER SET UP (FRAMES.md §4, layout 1.6).
enum { CFG_OP_STATE = 0, CFG_OP_SET_HOME, CFG_OP_SET_AP_PASS, CFG_OP_FORGET_HOME, CFG_OP_SET_ADMIN_PASS, CFG_OP_RESET };
#define CFG_REQ_LEN     108u
#define CFG_REPLY_MAGIC 0x31435344u   // "DSC1"
#define CFG_REPLY_LEN   72u

#define CFG_F_HOME      (1u << 0)
#define CFG_F_AP_SET    (1u << 1)
#define CFG_F_AP_ACTIVE (1u << 2)   // M1-B: the access point comes up with the password from the settings (not from the build)
#define CFG_F_STA_UP    (1u << 3)
#define CFG_F_AP_ON     (1u << 4)
#define CFG_F_CHANGED   (1u << 5)
#define CFG_F_BUSY      (1u << 6)   // M1-B: a protected operation is in progress (S7); before M1 — "second network set, 0.13.11"
#define CFG_F_ADMIN_SET (1u << 7)   // T8: a valid admin password is in NVS
#define CFG_F_NEVER_SET (1u << 8)   // T8: state at start — NEVER SET UP
#define CFG_F_LOCKED    (1u << 9)   // T8: state at start — LOCKED
#define CFG_F_ADMIN_NONE (1u << 10) // project decision 2026-12-25: the stored choice "no login" is in NVS (and no valid admin password)
#define CFG_F_AP_NONE    (1u << 11) // the stored choice "open access point" is in NVS (and no valid access-point password)

// ---- port layer ----
// NVS: ns — namespace, key — key. get: true — found (NUL-terminated string in buf). set/erase: 0 — written.
bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len);
// T8 (return 2): the same read with three answers — "no such key" is told apart from "the storage could not be read". A value that
// does not fit buf is an error too. The start-up state and the first setup refuse on an error instead of taking it for "absent".
enum { CFG_RD_ERROR = -1, CFG_RD_ABSENT = 0, CFG_RD_FOUND = 1 };
int  cfg_port_read(const char *ns, const char *key, char *buf, size_t len);
int  cfg_port_set(const char *ns, const char *key, const char *val);
int  cfg_port_erase(const char *ns, const char *key);
int  cfg_port_nvs_format(void);        // T8: erase the whole NVS partition and initialise it again; 0 — done. Only frame 11 op 5 without storage
// T8: one lock for every operation that reads, checks and writes the settings (wifi/*, espcfg/*): frame 11 op 1–5 (SPI link task),
// POST /api/setup, /api/passwords, /api/wifi, /api/forget (HTTP task). The flash lock below is a counter and excludes only the MISO
// window and an FPGA load, not a second writer. Never waits: false — another operation is in progress (UPD_E_BUSY_OTHER, HTTP 409).
bool cfg_port_lock(void);
void cfg_port_unlock(void);
bool cfg_port_fpga_busy(void);
bool cfg_port_flash_take(void);
void cfg_port_flash_give(void);
bool cfg_port_update_busy(void);       // receive in progress, image waiting to be applied, or firmware on probation
// M1-B: mode — network mode (net_logic.h NET_MODE_*: 0 none, 1 home, 2 own access point, 3 temporary) → DSC1 word 7; busy —
// protected operation (S7, incl. the install flag) → flag 6; ap_pass_active → flag 2. slot — a 0.13.11 field, not read by the
// firmware: kept because the PC models that build this file set it (tools/m0/cmodel/cport.c, loader/host).
// New fields go at the end: models that do not know them leave 0 (the caller zeroes the struct).
struct cfg_net { bool sta_up, ap_on; int32_t rssi; uint32_t ip; int slot; int mode; bool busy, ap_pass_active; };
void cfg_port_net(struct cfg_net *n);  // network state is only read
void cfg_port_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- logic ----
int      cfg_set_home(const char *ssid, size_t ssid_len, const char *pass, size_t pass_len);
int      cfg_set_ap_pass(const char *pass, size_t pass_len);
int      cfg_forget_home(void);
int      cfg_guard(void);              // T8: UPD_OK with the flash lock taken (give it back), or the refusal; shared with auth_logic.c
uint32_t cfg_frame11(uint8_t *p, uint32_t len, uint32_t seq, uint8_t *out);   // p — frame data; the password in p is wiped
int      cfg_state_json(char *buf, size_t n);                                  // without the outer braces
