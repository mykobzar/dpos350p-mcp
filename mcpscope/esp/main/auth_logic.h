// T8 (the T8 specification): start-up state of the module and the password rules. Logic without IDF and without pins.
// No password is compiled in except the published first-setup one. Passwords live only in NVS: "espcfg"/"admin_pass", "espcfg"/"ap_pass".
// Never: a password in a reply, the status JSON or the log (S3 §9.5). NVS access goes through the port layer of cfg_logic.h.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Project decision 2026-12-25 (change note Ч-049 §7): the user chooses the protection. Each of the two passwords may be absent — but
// only as a stored choice: "espcfg"/"admin_none" = "yes" (no login), "espcfg"/"ap_none" = "yes" (open access point). A key that is
// absent or cannot be read is never "no password": it gives NEVER SET UP / LOCKED as before. A valid stored password wins over the
// stored "none" (so a power cut between the two writes of a change leaves the old or the new choice, never something else).
// §1.2. LOCKED is 0 on purpose: a firmware that never called auth_start() accepts no login and raises no access point.
enum auth_state { AUTH_LOCKED = 0, AUTH_NEVER_SET_UP, AUTH_SET_UP };

#define AUTH_USER        "admin"              // §3.1: the admin user name is a constant
#define AUTH_SETUP_PASS  "dpos-first-setup"   // §2.6: published first-setup password of the access point DPOS-SETUP-XXXX
#define AUTH_PASS_MIN    8u                   // access-point password: WPA2 itself takes 8…63 characters; frame 11 op 2 and op 4
#define AUTH_ADMIN_MIN   1u                   // login password on the HTTP paths: 1…63 (or none, by choice)
#define AUTH_PASS_MAX    63u
#define AUTH_PASS_BUF    (AUTH_PASS_MAX + 1u)
#define AUTH_BASIC_RAW   (sizeof(AUTH_USER) + AUTH_PASS_MAX)              // "admin:" + 63 = 69 bytes, no NUL
#define AUTH_BASIC_HDR   (6u + (AUTH_BASIC_RAW + 2u) / 3u * 4u + 1u)      // "Basic " + 92 base64 characters + NUL = 99

// Which rule set judges a password (§3.1).
enum auth_kind {
    AUTH_K_ADMIN,        // HTTP paths and the stored value: 1…63 bytes 0x21…0x7E
    AUTH_K_AP,           // HTTP paths: 8…63 bytes 0x20…0x7E
    AUTH_K_AP_FRAME,     // frame 11 op 2 and the stored value: 8…63 bytes ≥ 0x20 and ≠ 0x7F (the 0.15.0 rule, loader 3.0.0 is judged as before)
    AUTH_K_ADMIN_FRAME,  // frame 11 op 4: 8…63 bytes 0x21…0x7E (FRAMES.md §4, unchanged)
};
// Why a value was refused. The texts of auth_why_text() go into the 400 reply; they never contain the value.
enum auth_why { AUTH_WHY_OK = 0, AUTH_WHY_LEN, AUTH_WHY_AP_LEN, AUTH_WHY_CHAR, AUTH_WHY_NOTHING, AUTH_WHY_SSID, AUTH_WHY_HOME_PASS };
// The access point of a SET UP module (wifi_start): none at all, with the stored password, or open by the stored choice.
enum auth_ap { AUTH_AP_OFF = 0, AUTH_AP_PASS, AUTH_AP_OPEN };

// ---- pure functions: no ports, no state ----
enum auth_why   auth_pass_check(enum auth_kind kind, const char *p, size_t n);          // length and bytes of a password that is given
bool            auth_text_ok(const void *s, size_t n);                                  // valid UTF-8 without control characters
// Home network of the first setup: name 1…32 bytes of text, password empty or 8…64 printable bytes (as POST /api/wifi).
enum auth_why   auth_home_check(const char *ssid, size_t sn, const char *pass, size_t pn);
void            auth_wipe(void *p, size_t n);                                             // zeroes a buffer that held a password; not optimised away
bool            auth_ct_equal(const char *a, size_t an, const char *b, size_t bn);      // time depends on bn only, not on the content
const char     *auth_why_text(enum auth_why w);
// §1.2. admin, none, ssid: the stored strings, NULL when the key is absent. The access-point password takes no part.
enum auth_state auth_state_decide(bool nvs_ok, const char *admin, const char *none, const char *ssid);
const char     *auth_state_name(enum auth_state s);                                     // "locked" / "never_set_up" / "set_up"

// ---- state: computed once at start, changes only at the next start (D1) ----
void            auth_start(bool nvs_ok);       // app_main, after nvs_flash_init and before the network and the web server
enum auth_state auth_state_now(void);
bool            auth_nvs_ok(void);
bool            auth_admin_stored(void);       // a valid admin password is in NVS now (DSC1 flag 7, "admin_set")
bool            auth_admin_none_stored(void);  // the choice "no login" is in NVS now and no valid password with it (DSC1 flag 10, "admin_none")
bool            auth_ap_none_stored(void);     // the choice "open access point" is in NVS now and no valid password with it (flag 11, "ap_none")
bool            auth_choice_stored(void);      // the login is decided in NVS now: a password or "none" (false after a reset by frame 11 op 5)
bool            auth_open(void);               // SET UP and no login is asked, by the choice read at start; in force until the next start
// SET UP only: how the access point comes up. AUTH_AP_PASS — the password is copied to buf (len >= AUTH_PASS_BUF + 1); else buf is zeroed.
enum auth_ap    auth_ap_mode(char *buf, size_t len);
// SET UP only: copies the admin password for the login check; false in every other state (the buffer is zeroed).
// The caller wipes the buffer when it no longer needs it.
bool            auth_admin_get(char *buf, size_t len);

// ---- operations that write NVS. Result — the codes of upd_logic.h; *why (may be NULL) names the rule for UPD_E_BAD_ARG ----
// POST /api/setup, NEVER SET UP only (else UPD_E_STATE). A length of 0 means "no password" for admin and ap; ssid NULL — no home
// network. Writes, in this order: 1. the access-point choice, 2. wifi/pass, 3. the login choice (the commit point), 4. wifi/ssid.
// A failure of write 4 alone still returns UPD_OK with *home_saved = false: the module is set up, without a home network.
struct auth_setup_in { const char *admin; size_t an; const char *ap; size_t apn; const char *ssid; size_t sn; const char *wpass; size_t wn; };
int auth_setup(const struct auth_setup_in *in, enum auth_why *why, bool *home_saved);
// POST /api/passwords, SET UP only. NULL — not changed; length 0 — removed (stored as "none"). The access-point choice is written first.
int auth_change(const char *admin, size_t an, const char *ap, size_t apn, enum auth_why *why);
// Frame 11 op 2 and op 4, every state.
int auth_set_ap_frame(const char *ap, size_t apn);
int auth_set_admin_frame(const char *admin, size_t an);
// Frame 11 op 5: reset to NEVER SET UP. Erases 1. wifi/ssid, wifi/pass, 2. admin_pass (the commit point), 3. ap_pass; stops at
// the first failure. Without storage — formats the NVS partition instead.
int auth_reset(void);
bool auth_changed(void);                       // something was written since the start: takes effect after a restart
void auth_mark_changed(void);                  // for the settings of cfg_logic.c (home network): one flag for both
