// T8 (the T8 specification §1, §3): start-up state and password rules of the module. No IDF calls, no pins.
// Every transition is "write NVS, then restart": the state is computed once in auth_start() and is not touched afterwards (D1).
// The order of the NVS writes is what makes every state after a power cut a defined one (§1.4); do not reorder them.
#include <string.h>
#include "auth_logic.h"
#include "cfg_logic.h"                 // port layer: NVS, flash lock, log
#include "upd_logic.h"                 // result codes — shared with frames 10 and 11

#define NS_CFG  "espcfg"
#define K_ADMIN "admin_pass"
#define K_AP    "ap_pass"
#define K_ADMIN_NONE "admin_none"      // "yes": the user chose no login. Any other content, an absent or an unreadable key is not that choice
#define K_AP_NONE    "ap_none"         // "yes": the user chose an open access point
#define V_YES   "yes"

static enum auth_state s_state;        // AUTH_LOCKED until auth_start()
static bool s_nvs_ok;
static bool s_changed;
static bool s_open;                    // SET UP without a login, decided at start

// ---------------- pure rules ----------------
enum auth_why auth_pass_check(enum auth_kind kind, const char *p, size_t n)
{
    const size_t min = kind == AUTH_K_ADMIN ? AUTH_ADMIN_MIN : AUTH_PASS_MIN;
    const enum auth_why len = kind == AUTH_K_ADMIN || kind == AUTH_K_ADMIN_FRAME ? AUTH_WHY_LEN : AUTH_WHY_AP_LEN;
    if (!p || n < min || n > AUTH_PASS_MAX) return len;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        bool ok = kind == AUTH_K_ADMIN || kind == AUTH_K_ADMIN_FRAME ? (c >= 0x21 && c <= 0x7E)
                : kind == AUTH_K_AP    ? (c >= 0x20 && c <= 0x7E)
                :                        (c >= 0x20 && c != 0x7F);
        if (!ok) return AUTH_WHY_CHAR;
    }
    return AUTH_WHY_OK;
}

// Text that can be shown and sent back as it is: well-formed UTF-8 (no overlong forms, no surrogates, at most U+10FFFF) without
// control characters (below 0x20, 0x7F). Network names are foreign bytes: anything else is neither listed nor stored.
bool auth_text_ok(const void *s, size_t n)
{
    const unsigned char *u = s;
    for (size_t i = 0; i < n;) {
        const unsigned char c = u[i];
        size_t k;
        unsigned lo = 0x80, hi = 0xBF;
        if (c < 0x20 || c == 0x7F) return false;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) k = 1;
        else if (c >= 0xE0 && c <= 0xEF) { k = 2; if (c == 0xE0) lo = 0xA0; if (c == 0xED) hi = 0x9F; }
        else if (c >= 0xF0 && c <= 0xF4) { k = 3; if (c == 0xF0) lo = 0x90; if (c == 0xF4) hi = 0x8F; }
        else return false;
        if (i + k >= n) return false;                                // the sequence runs past the end
        if (u[i + 1] < lo || u[i + 1] > hi) return false;
        for (size_t j = 2; j <= k; j++) if (u[i + j] < 0x80 || u[i + j] > 0xBF) return false;
        i += k + 1;
    }
    return true;
}

enum auth_why auth_home_check(const char *ssid, size_t sn, const char *pass, size_t pn)
{
    if (!ssid || sn < 1 || sn > 32 || !auth_text_ok(ssid, sn)) return AUTH_WHY_SSID;
    if (pn && (!pass || pn < 8 || pn > 64)) return AUTH_WHY_HOME_PASS;
    for (size_t i = 0; i < pn; i++)
        if ((unsigned char)pass[i] < 0x20 || (unsigned char)pass[i] == 0x7F) return AUTH_WHY_HOME_PASS;
    return AUTH_WHY_OK;
}

// The loop always runs bn steps and never stops at the first difference; the length of a is folded into the result.
bool auth_ct_equal(const char *a, size_t an, const char *b, size_t bn)
{
    volatile unsigned char d = (unsigned char)(an != bn);
    for (size_t i = 0; i < bn; i++) d |= (unsigned char)((i < an ? a[i] : 0) ^ b[i]);
    return d == 0;
}

const char *auth_why_text(enum auth_why w)
{
    switch (w) {
    case AUTH_WHY_OK:        return "ok";
    case AUTH_WHY_LEN:       return "the login password must be 1 to 63 characters, or empty for no password";
    case AUTH_WHY_AP_LEN:    return "the Wi-Fi password of the module must be 8 to 63 characters (Wi-Fi itself needs at least 8), or empty for an open network";
    case AUTH_WHY_CHAR:      return "password has a character that is not allowed";
    case AUTH_WHY_NOTHING:   return "nothing to change";
    case AUTH_WHY_SSID:      return "the name of the home network must be 1 to 32 bytes of plain text";
    case AUTH_WHY_HOME_PASS: return "the password of the home network must be 8 to 64 characters, or empty for an open network";
    }
    return "refused";
}

static bool is_yes(const char *v) { return v && !strcmp(v, V_YES); }

enum auth_state auth_state_decide(bool nvs_ok, const char *admin, const char *none, const char *ssid)
{
    if (!nvs_ok) return AUTH_LOCKED;                                                    // no storage
    if (admin && auth_pass_check(AUTH_K_ADMIN, admin, strlen(admin)) == AUTH_WHY_OK) return AUTH_SET_UP;
    if (is_yes(none)) return AUTH_SET_UP;                                               // the stored choice "no login"
    if (!ssid || !ssid[0]) return AUTH_NEVER_SET_UP;
    return AUTH_LOCKED;                                                                 // home network without a login choice
}

const char *auth_state_name(enum auth_state s)
{
    return s == AUTH_SET_UP ? "set_up" : s == AUTH_NEVER_SET_UP ? "never_set_up" : "locked";
}

// ---------------- state ----------------
// Through a volatile pointer: a plain memset of a buffer that is not read again is removed by the compiler.
void auth_wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

// The stored password if it passes the rules of its kind; false and a zeroed buffer otherwise.
static bool stored(const char *key, enum auth_kind kind, char buf[AUTH_PASS_BUF + 1])
{
    if (s_nvs_ok && cfg_port_get(NS_CFG, key, buf, AUTH_PASS_BUF + 1) &&
        auth_pass_check(kind, buf, strlen(buf)) == AUTH_WHY_OK) return true;
    auth_wipe(buf, AUTH_PASS_BUF + 1);
    return false;
}

// The stored choice "none" under this key; false when the key is absent, unreadable or holds anything else.
static bool none_stored(const char *key)
{
    char v[8];
    return s_nvs_ok && cfg_port_read(NS_CFG, key, v, sizeof(v)) == CFG_RD_FOUND && is_yes(v);
}

void auth_start(bool nvs_ok)
{
    char admin[AUTH_PASS_BUF + 1], ssid[36], none[8];
    s_nvs_ok = nvs_ok;
    s_changed = false;
    s_open = false;
    // A key that cannot be read is not an absent key: taking the error for "absent" could turn a set-up module into NEVER SET UP with
    // the public access point. Any answer but "found" or "no such key" for either deciding key — LOCKED.
    const int ra = nvs_ok ? cfg_port_read(NS_CFG, K_ADMIN, admin, sizeof(admin)) : CFG_RD_ERROR;
    const int rs = nvs_ok ? cfg_port_read("wifi", "ssid", ssid, sizeof(ssid)) : CFG_RD_ERROR;
    // The choice "no login": a value that does not fit the buffer is not "yes" and is reported as an error by the port - LOCKED too.
    const int rn = nvs_ok ? cfg_port_read(NS_CFG, K_ADMIN_NONE, none, sizeof(none)) : CFG_RD_ERROR;
    const bool readable = ra != CFG_RD_ERROR && rs != CFG_RD_ERROR && rn != CFG_RD_ERROR;
    s_state = !readable ? AUTH_LOCKED
            : auth_state_decide(nvs_ok, ra == CFG_RD_FOUND ? admin : NULL, rn == CFG_RD_FOUND ? none : NULL, rs == CFG_RD_FOUND ? ssid : NULL);
    // No login is asked only when the module is SET UP by the stored choice alone: a valid password wins over it.
    s_open = s_state == AUTH_SET_UP && !(ra == CFG_RD_FOUND && auth_pass_check(AUTH_K_ADMIN, admin, strlen(admin)) == AUTH_WHY_OK);
    auth_wipe(admin, sizeof(admin));
    cfg_port_log("setup state: %s%s%s", auth_state_name(s_state), s_open ? ", no login by the stored choice" : "",
                 nvs_ok && !readable ? " (a settings key cannot be read)" : "");
}

enum auth_state auth_state_now(void) { return s_state; }
bool auth_nvs_ok(void) { return s_nvs_ok; }
bool auth_changed(void) { return s_changed; }
void auth_mark_changed(void) { s_changed = true; }

bool auth_admin_stored(void)
{
    char b[AUTH_PASS_BUF + 1];
    bool ok = stored(K_ADMIN, AUTH_K_ADMIN, b);
    auth_wipe(b, sizeof(b));
    return ok;
}

bool auth_admin_none_stored(void) { return !auth_admin_stored() && none_stored(K_ADMIN_NONE); }
bool auth_choice_stored(void) { return auth_admin_stored() || none_stored(K_ADMIN_NONE); }
bool auth_open(void) { return s_open; }

static bool ap_stored(void)
{
    char b[AUTH_PASS_BUF + 1];
    bool ok = stored(K_AP, AUTH_K_AP_FRAME, b);
    auth_wipe(b, sizeof(b));
    return ok;
}
bool auth_ap_none_stored(void) { return !ap_stored() && none_stored(K_AP_NONE); }

enum auth_ap auth_ap_mode(char *buf, size_t len)
{
    char b[AUTH_PASS_BUF + 1];
    memset(buf, 0, len);
    if (s_state != AUTH_SET_UP || len < AUTH_PASS_BUF + 1) return AUTH_AP_OFF;
    const bool pass = stored(K_AP, AUTH_K_AP_FRAME, b);
    if (pass) memcpy(buf, b, strlen(b));
    auth_wipe(b, sizeof(b));
    return pass ? AUTH_AP_PASS : none_stored(K_AP_NONE) ? AUTH_AP_OPEN : AUTH_AP_OFF;
}

bool auth_admin_get(char *buf, size_t len)
{
    char b[AUTH_PASS_BUF + 1];
    bool ok = s_state == AUTH_SET_UP && len >= AUTH_PASS_BUF && stored(K_ADMIN, AUTH_K_ADMIN, b);
    memset(buf, 0, len);
    if (ok) memcpy(buf, b, strlen(b));
    auth_wipe(b, sizeof(b));
    return ok;
}

// ---------------- operations ----------------
static int refuse(enum auth_why w, enum auth_why *why)
{
    if (why) *why = w;
    return w == AUTH_WHY_OK ? UPD_OK : UPD_E_BAD_ARG;
}

// One NVS string write of a value given by pointer and length (a password: at most 64 bytes); the local copy is wiped.
static int put_in(const char *ns, const char *key, const char *p, size_t n)
{
    char b[AUTH_PASS_BUF + 2];
    if (n >= sizeof(b)) return UPD_E_BAD_ARG;
    if (n) memcpy(b, p, n);
    b[n] = 0;
    int e = cfg_port_set(ns, key, b) ? UPD_E_WRITE : UPD_OK;
    auth_wipe(b, sizeof(b));
    return e;
}
static int put(const char *key, const char *p, size_t n) { return put_in(NS_CFG, key, p, n); }

// Erase of a key that may be absent: nothing is written when it is. A key that cannot be read is erased as well.
static int drop_in(const char *ns, const char *key)
{
    char t[AUTH_PASS_BUF + 2];
    const int r = cfg_port_read(ns, key, t, sizeof(t));
    auth_wipe(t, sizeof(t));
    if (r == CFG_RD_ABSENT) return UPD_OK;
    return cfg_port_erase(ns, key) ? UPD_E_WRITE : UPD_OK;
}

// One choice — a password (n > 0) or "none" (n == 0) — as two steps: the new value first, then the erase of the other key. A valid
// password wins over "none" (auth_state_decide, auth_ap_mode), so after a power cut between the steps the choice in force is the
// old one (password -> none) or the new one (none -> password), and after both it is the new one.
static int choose(const char *k_pass, const char *k_none, const char *p, size_t n)
{
    int e = n ? put(k_pass, p, n) : put(k_none, V_YES, sizeof(V_YES) - 1);
    if (!e) e = drop_in(NS_CFG, n ? k_none : k_pass);
    return e;
}

static int setup_locked(const struct auth_setup_in *in, enum auth_why *why, bool *home_saved)
{
    enum auth_why w;
    if (why) *why = AUTH_WHY_OK;
    if (home_saved) *home_saved = false;
    if (s_state != AUTH_NEVER_SET_UP) return UPD_E_STATE;
    // The state is the one of the start. Since then the processor may have set the passwords by frame 11 (op 2, op 4); the module is
    // then set up in the storage and only waits for its restart. The first setup has no login: with a login choice stored —
    // or a storage that cannot say — it is refused, or anyone on the setup network could replace that choice.
    {
        char cur[AUTH_PASS_BUF + 1], none[8];
        const int rc = cfg_port_read(NS_CFG, K_ADMIN, cur, sizeof(cur));
        const int rn = cfg_port_read(NS_CFG, K_ADMIN_NONE, none, sizeof(none));
        const bool taken = rc == CFG_RD_ERROR || rn == CFG_RD_ERROR || (rn == CFG_RD_FOUND && is_yes(none)) ||
                           (rc == CFG_RD_FOUND && auth_pass_check(AUTH_K_ADMIN, cur, strlen(cur)) == AUTH_WHY_OK);
        auth_wipe(cur, sizeof(cur));
        if (taken) return UPD_E_STATE;
    }
    if (in->an && (w = auth_pass_check(AUTH_K_ADMIN, in->admin, in->an)) != AUTH_WHY_OK) return refuse(w, why);
    if (in->apn && (w = auth_pass_check(AUTH_K_AP, in->ap, in->apn)) != AUTH_WHY_OK) return refuse(w, why);
    if (in->ssid && (w = auth_home_check(in->ssid, in->sn, in->wpass, in->wn)) != AUTH_WHY_OK) return refuse(w, why);
    int e = cfg_guard();
    if (e) return e;
    // Order (change note Ч-049 §7): everything before the commit point is ignored by a module that is still NEVER SET UP; the name of
    // the home network goes last, because a name without a login choice would be LOCKED. A cut after the commit point and before the
    // name leaves a complete module without a home network - the same as "Skip".
    e = choose(K_AP, K_AP_NONE, in->ap, in->apn);                             // write 1: the access point - a password or "open"
    if (!e) e = in->ssid ? put_in("wifi", "pass", in->wpass, in->wn)          // write 2: the home password; alone it means nothing
                         : drop_in("wifi", "pass");
    if (!e && !in->an) e = drop_in(NS_CFG, K_ADMIN);                          // an invalid leftover must not sit next to "none"
    if (!e) e = in->an ? put(K_ADMIN, in->admin, in->an)                      // write 3: the commit point of the first setup
                       : put(K_ADMIN_NONE, V_YES, sizeof(V_YES) - 1);
    bool home = false;
    if (!e && in->ssid) home = put_in("wifi", "ssid", in->ssid, in->sn) == UPD_OK;   // write 4: the home network comes into force
    cfg_port_flash_give();
    if (!e) s_changed = true;
    if (home_saved) *home_saved = home;
    cfg_port_log("first setup: %s%s", e ? "not saved" : "saved (in force after a restart)",
                 e || !in->ssid ? "" : home ? ", with a home network" : ", the home network was not saved");
    return e;
}

// The HTTP paths take the settings lock around the whole operation — reading the stored passwords, the checks and the writes: a
// frame 11 from the processor (op 2, 4, 5) cannot run in between and change what was checked or reorder the writes of §1.3.
int auth_setup(const struct auth_setup_in *in, enum auth_why *why, bool *home_saved)
{
    if (why) *why = AUTH_WHY_OK;
    if (home_saved) *home_saved = false;
    if (!cfg_port_lock()) return UPD_E_BUSY_OTHER;
    const int e = setup_locked(in, why, home_saved);
    cfg_port_unlock();
    return e;
}

static int change_locked(const char *admin, size_t an, const char *ap, size_t apn, enum auth_why *why)
{
    enum auth_why w = AUTH_WHY_OK;
    if (why) *why = AUTH_WHY_OK;
    if (s_state != AUTH_SET_UP) return UPD_E_STATE;
    if (!admin && !ap) return refuse(AUTH_WHY_NOTHING, why);
    // After a reset by frame 11 op 5 the module stays SET UP until its restart, but the storage is already that of NEVER SET UP. A
    // choice written now would bring it up SET UP with no home network and maybe no access point.
    if (!auth_choice_stored()) return UPD_E_STATE;
    if (admin && an) w = auth_pass_check(AUTH_K_ADMIN, admin, an);
    if (!w && ap && apn) w = auth_pass_check(AUTH_K_AP, ap, apn);
    if (w) return refuse(w, why);
    int e = cfg_guard();
    if (e) return e;
    if (ap) e = choose(K_AP, K_AP_NONE, ap, apn);
    if (!e && admin) e = choose(K_ADMIN, K_ADMIN_NONE, admin, an);
    cfg_port_flash_give();
    if (!e) s_changed = true;
    cfg_port_log("passwords: %s%s%s %s", admin ? (an ? "login set" : "login removed") : "", admin && ap ? ", " : "",
                 ap ? (apn ? "access point set" : "access point open") : "", e ? "not saved" : "saved (in force after a restart)");
    return e;
}

int auth_change(const char *admin, size_t an, const char *ap, size_t apn, enum auth_why *why)
{
    if (why) *why = AUTH_WHY_OK;
    if (!cfg_port_lock()) return UPD_E_BUSY_OTHER;
    const int e = change_locked(admin, an, ap, apn, why);
    cfg_port_unlock();
    return e;
}

// Frame 11 op 2, 4, 5: cfg_frame11() holds the settings lock around the call. The frames carry a password only (8…63, FRAMES.md
// §4): "no password" cannot be chosen from the processor.
int auth_set_ap_frame(const char *ap, size_t apn)
{
    if (auth_pass_check(AUTH_K_AP_FRAME, ap, apn) != AUTH_WHY_OK) return UPD_E_BAD_ARG;
    int e = cfg_guard();
    if (e) return e;
    e = choose(K_AP, K_AP_NONE, ap, apn);
    cfg_port_flash_give();
    if (!e) s_changed = true;
    cfg_port_log("settings: own access point password %s", e ? "not saved" : "saved (takes effect after a restart)");
    return e;
}

int auth_set_admin_frame(const char *admin, size_t an)
{
    if (auth_pass_check(AUTH_K_ADMIN_FRAME, admin, an) != AUTH_WHY_OK) return UPD_E_BAD_ARG;
    // §1.3: the admin password is the commit point of the setup. Without an access-point choice (a password or "open") the module
    // would come up SET UP with no access point at all, so outside SET UP op 2 has to come first.
    // In SET UP the admin password may be changed without one — unless it was reset (op 5) and the module only waits for its restart.
    // An open access point by choice counts only together with a stored login choice: "ap_none" alone is what a first setup leaves
    // when it is cut after its first write, and an admin password on top of it would bring the module up with an open access point
    // that nobody finished choosing.
    const bool have_ap = ap_stored() || (none_stored(K_AP_NONE) && auth_choice_stored());
    if (!have_ap && !(s_state == AUTH_SET_UP && auth_choice_stored())) return UPD_E_STATE;
    int e = cfg_guard();
    if (e) return e;
    e = choose(K_ADMIN, K_ADMIN_NONE, admin, an);
    cfg_port_flash_give();
    if (!e) s_changed = true;
    cfg_port_log("settings: admin password %s", e ? "not saved" : "saved (takes effect after a restart)");
    return e;
}

int auth_reset(void)
{
    char t[AUTH_PASS_BUF + 1];
    int e = cfg_guard();
    if (e) return e;
    if (!s_nvs_ok) {
        e = cfg_port_nvs_format() ? UPD_E_WRITE : UPD_OK;
        if (!e) s_changed = true;
    } else {
        // Anything to erase? In a clean NEVER SET UP nothing is, and the operation changes nothing.
        bool any = cfg_port_get("wifi", "ssid", t, sizeof(t)) | cfg_port_get("wifi", "pass", t, sizeof(t)) |
                   cfg_port_get(NS_CFG, K_ADMIN, t, sizeof(t)) | cfg_port_get(NS_CFG, K_AP, t, sizeof(t)) |
                   cfg_port_get(NS_CFG, K_ADMIN_NONE, t, sizeof(t)) | cfg_port_get(NS_CFG, K_AP_NONE, t, sizeof(t));
        auth_wipe(t, sizeof(t));
        if (cfg_port_erase("wifi", "ssid")) e = UPD_E_WRITE;                 // 1. home network: the name decides, it goes first
        if (!e && cfg_port_erase("wifi", "pass")) e = UPD_E_WRITE;
        if (!e) e = drop_in(NS_CFG, K_ADMIN_NONE);                           // 2. the login choice, both keys: after the second one
        if (!e && cfg_port_erase(NS_CFG, K_ADMIN)) e = UPD_E_WRITE;          //    (the commit point) the module is NEVER SET UP
        if (!e && cfg_port_erase(NS_CFG, K_AP)) e = UPD_E_WRITE;             // 3. a leftover is ignored in NEVER SET UP
        if (!e) e = drop_in(NS_CFG, K_AP_NONE);
        if (!e && (any || s_state != AUTH_NEVER_SET_UP)) s_changed = true;
    }
    cfg_port_flash_give();
    cfg_port_log("settings: reset to never set up %s", e ? "failed" : "done (takes effect after a restart)");
    return e;
}
