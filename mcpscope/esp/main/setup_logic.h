// First setup of the module, the parts that are plain logic (change note Ч-049 §7): the list of networks in reach as bounded JSON,
// the pacing of the search, the "stay awake" window of the first setup, the reason a home network was not joined, and the check that
// a request was addressed to this module (Host, Origin). No IDF calls, no pins, no state of its own.
// Built into the firmware (main.c includes setup_logic.c, like net_logic.c) and on the PC (test/test_setup_logic.c).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// ---- networks in reach (GET /api/setup/scan, NEVER SET UP only) ----
#define SETUP_SCAN_MAX      16     // networks in one reply: the strongest ones, one entry per name
#define SETUP_SCAN_JSON   2048     // the reply buffer: 16 entries of at most 107 bytes and the frame
#define SETUP_SCAN_GAP_S     5     // a new search starts not earlier than this after the end of the previous one
#define SETUP_SCAN_LIMIT_S  15     // a search that has not ended by then is stopped
// One search: 100 ms on a channel (active and passive), 60 ms back on the channel of the setup network between channels, so that
// the phone on the setup network keeps hearing it (IDF wifi.rst "Home Channel", esp_wifi.h esp_wifi_scan_start: 30…150 ms).
// 2.4 GHz and 5 GHz of the C5 together: about 38 channels x 160 ms = 6 s.
#define SETUP_SCAN_CHAN_MS 100
#define SETUP_SCAN_HOME_MS  60

struct setup_net { char ssid[33]; uint8_t len; int8_t rssi; bool lock; };
struct setup_list { struct setup_net net[SETUP_SCAN_MAX]; int n, hidden, odd; };   // hidden: empty names; odd: names that are not text

// Adds one found network. Names are foreign bytes: an empty name counts as hidden; a name that is not plain text (auth_text_ok) is
// counted as odd and not listed. One entry per name - the strongest; when full, the weakest entry gives way to a stronger one.
void setup_list_add(struct setup_list *l, const void *name, size_t len, int rssi, bool lock);
// {"state":"…","age_s":N,"hidden":N,"odd":N,"nets":[{"ssid":"…","rssi":-60,"lock":true},…]} sorted by signal. Every name is escaped
// (", \\). Returns the length, or -1 when it does not fit (never happens with SETUP_SCAN_JSON).
int  setup_list_json(char *buf, size_t n, const struct setup_list *l, const char *state, int age_s);

enum { SETUP_SC_START = 0, SETUP_SC_RUNNING, SETUP_SC_RECENT, SETUP_SC_BUSY };
struct setup_scan { bool running, have; int64_t start_us, end_us; };   // have: a list was collected; end_us: 0 - no search yet
// What a request for the list does now. busy: a protected operation is in progress (FPGA load, module update, install).
int  setup_scan_decide(const struct setup_scan *s, int64_t now_us, bool busy);
bool setup_scan_overdue(const struct setup_scan *s, int64_t now_us);    // running for longer than SETUP_SCAN_LIMIT_S

// ---- staying awake during the first setup (the module is powered from the battery of the instrument) ----
// The module sleeps when RESET reads 0 for 5 s and the "stay" moment has passed (monitor_task, unchanged). On a start that is part
// of a first setup the moment is moved:
#define SETUP_GRACE_S      600     // after the start: time to find the network, join it, read the page and type (was 120 s)
#define SETUP_HOLD_S        60     // after a client was last seen on the access point: covers a phone that drops off for a moment
#define SETUP_AWAKE_MAX_S 1800     // the upper limit, counted from the start: after it a client no longer keeps the module awake
int64_t setup_stay_until(int64_t cur_us, int64_t now_us, int clients, bool window);

// ---- why the home network was not joined (WIFI_EVENT_STA_DISCONNECTED reason, IDF wifi.rst "Wi-Fi Reason Code") ----
// "" - nothing to report; "not_found"; "password" (the codes IDF lists as related to a wrong password); "refused"; "other".
const char *setup_sta_why(int reason);

// ---- was the request addressed to this module? ----
// Host: absent (NULL) - accepted (HTTP/1.0 tools); otherwise "dpos-esp" or "dpos-esp-<number>", alone or with ".local"; "dpos-esp" with
// ".lan", ".home", ".internal", ".localdomain", ".home.arpa" (what home routers append); or one of the module's own IPv4 addresses
// (ip[]: lwIP order, first octet in the low byte; zero entries are skipped), with an optional port. Any other name is refused: a web
// page that points its own name at the module (DNS rebinding) arrives with that name.
// own (may be NULL): the module's own unique name, "dpos-esp-xxxx" with the two bytes of its access-point name; accepted alone and
// with ".local".
bool setup_host_ok(const char *host, const uint32_t *ip, int nip, const char *own);
// Origin: absent (NULL) - accepted (PC programs send none); otherwise "http://" + a host accepted by setup_host_ok. "null" and
// every other site are refused: a page of another site cannot change anything on the module.
bool setup_origin_ok(const char *origin, const uint32_t *ip, int nip, const char *own);
// Port 5350 on a module without a login: the first line is "DPOSAUTH" or "DPOSAUTH " + up to 63 bytes 0x21…0x7E. A request line
// of a browser ("METHOD /path HTTP/1.1") has two spaces and never passes.
bool setup_open_line_ok(const char *line, size_t n);

// ---- login without a user name (Ч-049 §7, return 2) ----
// The password of an "Authorization: Basic …" header: base64 of "<any user name, also none>:<password>". Returns the length of the
// password copied to out (NUL-terminated), or -1: not a Basic header, not base64, no colon, a password longer than out holds.
// PC programs keep sending "admin:<password>"; the name is not looked at.
#define SETUP_BASIC_HDR 192        // the longest header taken: "Basic " + base64 of 64 name bytes + ":" + 63 password bytes, and a margin
int  setup_basic_pass(const char *hdr, char *out, size_t n);

// Sessions of the module's own login page: a random token in a cookie, kept in memory only. At most SETUP_SESS_N; a new one pushes
// the oldest out. A restart, a change or a removal of the password closes all.
#define SETUP_SESS_N      4
#define SETUP_TOKEN_LEN  16        // bytes; 32 hexadecimal characters in the cookie
#define SETUP_COOKIE     "dpos_s"
struct setup_sess { uint8_t tok[SETUP_TOKEN_LEN]; uint32_t seq; bool used; };
void setup_sess_new(struct setup_sess *t, const uint8_t tok[SETUP_TOKEN_LEN], char hex[2 * SETUP_TOKEN_LEN + 1]);   // stores, gives the cookie value
bool setup_sess_ok(const struct setup_sess *t, const char *hex, size_t len);       // same time for every content
bool setup_sess_drop(struct setup_sess *t, const char *hex, size_t len);           // "log out": true - there was such a session
void setup_sess_clear(struct setup_sess *t);
// Closes every session but the one with this cookie value (NULL or no such session - closes all): a change of the password made
// from a session leaves that session open until the restart, so that the person can press "Restart".
void setup_sess_keep(struct setup_sess *t, const char *hex, size_t len);
// The value of the k-th cookie called `name` (k from 0) in a "Cookie:" header ("a=1; dpos_s=…; b=2; dpos_s=…"). Returns its length
// (copied to out); 0 with an empty out for a value that does not fit; -1 when there is no k-th one. A browser may send several
// cookies of one name (set under different paths or host names): the caller looks at all of them.
#define SETUP_COOKIE_TRIES 4       // cookies of our name looked at in one header; the rest is not read
#define SETUP_COOKIE_HDR 600       // the "Cookie:" header taken; a longer one carries no session
int  setup_cookie_get(const char *hdr, const char *name, int k, char *out, size_t n);
// The first cookie called `name` whose value is an open session: copied to out (at least 2 * SETUP_TOKEN_LEN + 1). false - none.
bool setup_cookie_sess(const struct setup_sess *t, const char *hdr, char *out);
// Guessing: after a wrong password on the login page no attempt is judged for SETUP_LOGIN_PAUSE_MS (answer "wait"); nothing sleeps.
#define SETUP_LOGIN_PAUSE_MS 1000
bool setup_login_may(int64_t last_fail_us, int64_t now_us);
