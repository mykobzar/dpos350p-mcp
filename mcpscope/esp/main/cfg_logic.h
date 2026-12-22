// M0-B: ESP module settings via frame 11 (per the ESP module spec; layout ../FRAMES.md §4). Logic without IDF and without pins.
// Passwords: only in NVS; never in a reply, the log, or the state JSON. The received buffer with a password is wiped after parsing.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum { CFG_OP_STATE = 0, CFG_OP_SET_HOME, CFG_OP_SET_AP_PASS, CFG_OP_FORGET_HOME };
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

// ---- port layer ----
// NVS: ns — namespace, key — key. get: true — found (NUL-terminated string in buf). set/erase: 0 — written.
bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len);
int  cfg_port_set(const char *ns, const char *key, const char *val);
int  cfg_port_erase(const char *ns, const char *key);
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
uint32_t cfg_frame11(uint8_t *p, uint32_t len, uint32_t seq, uint8_t *out);   // p — frame data; the password in p is wiped
int      cfg_state_json(char *buf, size_t n);                                  // without the outer braces
