// T8 (the T8 specification §7.1): models M1, M2, M3, M6 on the PC — the real main/auth_logic.c and main/cfg_logic.c
// with a model of NVS. M3: the NVS model cuts the power at every write (before it took effect and after it), the module "starts"
// again, and the state must be one of §1.4. Run: test/run_tests.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <setjmp.h>
#include "auth_logic.h"
#include "cfg_logic.h"
#include "upd_logic.h"

static int fails, checks, scen;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define SC(name) do { scen++; printf("%s\n", name); } while (0)

_Static_assert(AUTH_BASIC_RAW == 69 && AUTH_BASIC_HDR == 99, "buffers for the longest password (spec §3.1)");
_Static_assert(sizeof(AUTH_SETUP_PASS) - 1 == 16, "published password: 16 characters (spec §2.6)");

// ---------------- port layer ----------------
#define NV_MAX 16
struct nv { char ns[16], key[16], val[80]; bool used; };
static struct nv NV[NV_MAX];
static bool nv_dead;                    // NVS could not be initialised
static bool nv_fail;                    // every write reports an error
static int  nv_fail_at = -1;            // this write (0-based) reports an error, no power cut
static int  NV_OPS;                     // writes, erases and formats since ops_reset()
static int  cut_at = -1;                // power cut at this operation …
static bool cut_applied;                // … after it took effect (true) or before (false)
static jmp_buf CUT;
static int  flash_held;
static bool busy_upd, busy_fpga, take_refused;
static char LOG[1 << 16];
static size_t LOGN;

static int nv_find(const char *ns, const char *key)
{
    for (int i = 0; i < NV_MAX; i++) if (NV[i].used && !strcmp(NV[i].ns, ns) && !strcmp(NV[i].key, key)) return i;
    return -1;
}
static void nv_put(const char *ns, const char *key, const char *val)   // test set-up and the models of other firmware versions
{
    int i = nv_find(ns, key);
    for (int k = 0; i < 0 && k < NV_MAX; k++) if (!NV[k].used) i = k;
    NV[i].used = true; strcpy(NV[i].ns, ns); strcpy(NV[i].key, key); snprintf(NV[i].val, sizeof(NV[i].val), "%s", val);
}
static const char *nv_val(const char *ns, const char *key) { int i = nv_find(ns, key); return i < 0 ? NULL : NV[i].val; }
static bool nv_is(const char *ns, const char *key, const char *want)
{
    const char *v = nv_val(ns, key);
    return want ? v && !strcmp(v, want) : !v;
}
// One mutating NVS operation: counts, fails or cuts the power. true — carry the operation out.
static bool nv_op(bool *err)
{
    int k = NV_OPS++;
    CHECK(flash_held > 0, "NVS operation %d without the flash lock", k);
    *err = nv_dead || nv_fail || k == nv_fail_at;
    if (k == cut_at && !cut_applied) longjmp(CUT, 1);
    return !*err;
}
static void nv_after(void) { if (NV_OPS - 1 == cut_at && cut_applied) longjmp(CUT, 1); }

bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len)
{
    int i = nv_find(ns, key);
    buf[0] = 0;
    if (nv_dead || i < 0 || strlen(NV[i].val) + 1 > len) return false;
    strcpy(buf, NV[i].val);
    return true;
}
int cfg_port_set(const char *ns, const char *key, const char *val)
{
    bool err;
    if (!nv_op(&err)) return 1;
    nv_put(ns, key, val);
    nv_after();
    return 0;
}
int cfg_port_erase(const char *ns, const char *key)
{
    bool err;
    if (!nv_op(&err)) return 1;
    int i = nv_find(ns, key);
    if (i >= 0) NV[i].used = false;
    nv_after();
    return 0;
}
int cfg_port_nvs_format(void)
{
    bool err;
    bool go = nv_op(&err);
    if (!go && (nv_fail || NV_OPS - 1 == nv_fail_at)) return 1;   // a dead NVS is exactly what the format repairs
    memset(NV, 0, sizeof(NV));
    nv_dead = false;
    nv_after();
    return 0;
}
bool cfg_port_fpga_busy(void) { return busy_fpga; }
static const char *rd_err_key;         // this key cannot be read (not "absent")
int cfg_port_read(const char *ns, const char *key, char *buf, size_t len)
{
    if (rd_err_key && !strcmp(rd_err_key, key)) { buf[0] = 0; return CFG_RD_ERROR; }
    return cfg_port_get(ns, key, buf, len) ? CFG_RD_FOUND : CFG_RD_ABSENT;
}
static int cfg_locked;                 // settings lock: taken once at a time, given back by every exit
bool cfg_port_lock(void) { if (cfg_locked) return false; cfg_locked = 1; return true; }
void cfg_port_unlock(void) { cfg_locked--; }
bool cfg_port_flash_take(void) { if (take_refused) return false; flash_held++; return true; }
void cfg_port_flash_give(void) { flash_held--; }
bool cfg_port_update_busy(void) { return busy_upd; }
void cfg_port_net(struct cfg_net *n) { memset(n, 0, sizeof(*n)); }
void cfg_port_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(LOG + LOGN, sizeof(LOG) - LOGN, fmt, ap);
    va_end(ap);
    if (n > 0 && LOGN + n + 1 < sizeof(LOG)) { LOGN += n; LOG[LOGN++] = '\n'; LOG[LOGN] = 0; }
}
uint32_t upd_port_crc32(uint32_t crc, const uint8_t *p, size_t n) { (void)p; (void)n; return crc; }   // DSC1 CRC is M5 (test_upd.c)

// ---------------- helpers ----------------
static void ops_reset(void) { NV_OPS = 0; nv_fail_at = -1; cut_at = -1; nv_fail = false; }
static void wipe_all(void)
{
    memset(NV, 0, sizeof(NV));
    nv_dead = false; busy_upd = busy_fpga = take_refused = false; flash_held = 0;
    ops_reset();
}
static void power_on(void) { flash_held = 0; cfg_locked = 0; ops_reset(); auth_start(!nv_dead); }   // RAM is lost, NVS stays
static bool admin_is(const char *want)   // what the login check of the firmware would compare with
{
    char b[AUTH_PASS_BUF];
    bool ok = auth_admin_get(b, sizeof(b));
    return want ? ok && auth_ct_equal(b, strlen(b), want, strlen(want)) : !ok;
}
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static int f11(uint32_t op, const char *ssid, const char *pass)
{
    uint8_t p[128] = {0}, out[CFG_REPLY_LEN];
    wr32(p, op);
    if (ssid) { wr32(p + 4, strlen(ssid)); memcpy(p + 12, ssid, strlen(ssid)); }
    if (pass) { wr32(p + 8, strlen(pass)); memcpy(p + 44, pass, strlen(pass)); }
    cfg_frame11(p, 128, 1, out);
    return (int)rd32(out + 12);
}
#define L(s) (s), strlen(s)
// The first setup without a home network (an empty password: the choice "none").
static int su(const char *adm, size_t an, const char *ap, size_t apn, enum auth_why *w)
{
    struct auth_setup_in in = {.admin = adm, .an = an, .ap = ap, .apn = apn};
    return auth_setup(&in, w, NULL);
}
static bool ap_is(enum auth_ap want, const char *pass)   // how wifi_start would raise the access point
{
    char b[AUTH_PASS_BUF + 1];
    const enum auth_ap m = auth_ap_mode(b, sizeof(b));
    return m == want && (want == AUTH_AP_PASS ? !strcmp(b, pass) : !b[0]);
}

static const char *A1 = "Adm1n!first-PASS-1", *A2 = "Adm1n!second-PASS-22";
static const char *P1 = "Ap#first pass 1", *P2 = "Ap#second pass 22";      // access-point passwords may hold spaces
static const char *HOME = "HomeNet", *HOMEPW = "Zq7#home-secret-PASS-1";

// ---------------- M1: the state decision ----------------
static void m1_state(void)
{
    SC("M1: state at start — admin valid/invalid/absent x home present/absent x access-point password present/absent x NVS ok/failed (24)");
    int n = 0;
    for (int adm = 0; adm < 3; adm++) for (int home = 0; home < 2; home++) for (int ap = 0; ap < 2; ap++) for (int ok = 0; ok < 2; ok++) {
        wipe_all();
        if (adm == 1) nv_put("espcfg", "admin_pass", A1);
        if (adm == 2) nv_put("espcfg", "admin_pass", "bad pass");
        if (home) { nv_put("wifi", "ssid", HOME); nv_put("wifi", "pass", HOMEPW); }
        if (ap) nv_put("espcfg", "ap_pass", P1);
        nv_dead = !ok;
        auth_start(ok);
        // the table of spec §1.2, written out row by row
        enum auth_state want = !ok ? AUTH_LOCKED : adm == 1 ? AUTH_SET_UP : home ? AUTH_LOCKED : AUTH_NEVER_SET_UP;
        CHECK(auth_state_now() == want, "admin %d home %d ap %d nvs %d: state %d, want %d", adm, home, ap, ok, auth_state_now(), want);
        CHECK(admin_is(want == AUTH_SET_UP ? A1 : NULL), "admin %d home %d ap %d nvs %d: a login password exists only in SET UP", adm, home, ap, ok);
        CHECK(NV_OPS == 0, "the start writes nothing to NVS");
        n++;
    }
    CHECK(n == 24, "24 combinations");

    SC("M1: what counts as an invalid admin password and an absent home network");
    static const char *bad[] = {"has space-1", "non-ascii-\x80", "ctl-\x1F-char", "del-\x7F-char", "",
                                "0123456789012345678901234567890123456789012345678901234567890123",        // 64
                                "0123456789012345678901234567890123456789012345678901234567890123456789"};  // 70: does not fit the read buffer
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        wipe_all();
        nv_put("espcfg", "admin_pass", bad[i]);
        auth_start(true);
        CHECK(auth_state_now() == AUTH_NEVER_SET_UP && admin_is(NULL) && !auth_admin_stored(), "invalid admin %zu, no home: NEVER SET UP", i);
        nv_put("wifi", "ssid", HOME);
        auth_start(true);
        CHECK(auth_state_now() == AUTH_LOCKED && admin_is(NULL), "invalid admin %zu, home: LOCKED", i);
        CHECK(auth_state_decide(true, bad[i], NULL, NULL) == AUTH_NEVER_SET_UP && auth_state_decide(true, bad[i], NULL, HOME) == AUTH_LOCKED, "pure function %zu", i);
    }
    wipe_all();
    nv_put("wifi", "ssid", "");
    auth_start(true);
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "an empty network name is no home network");
    nv_put("espcfg", "admin_pass", "0123456789012345678901234567890123456789012345678901234567890-A");   // 63
    auth_start(true);
    CHECK(auth_state_now() == AUTH_SET_UP, "63 characters — valid");

    SC("M1: the state does not change until the next start; before the first start it is LOCKED");
    wipe_all();
    auth_start(true);
    CHECK(su(L(A1), L(P1), NULL) == UPD_OK, "setup");
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP && admin_is(NULL) && auth_admin_stored() && auth_changed(), "still NEVER SET UP, no login, restart needed");
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(A1) && !auth_changed(), "SET UP after the start");
    CHECK(AUTH_LOCKED == 0, "a firmware that never calls auth_start() is LOCKED");
    { char small[AUTH_PASS_BUF - 1]; CHECK(!auth_admin_get(small, sizeof(small)), "a buffer too small for 63 characters gets nothing"); }
}

// ---------------- M2: the password rules ----------------
static void m2_rules(void)
{
    char p[80];
    SC("M2: lengths — login 1…63 on the HTTP paths; access point 8…63 (WPA2); frames 8…63");
    static const int len[] = {0, 1, 7, 8, 63, 64};
    static const enum auth_why lw[4][6] = {
        /* admin, HTTP        */ {AUTH_WHY_LEN, AUTH_WHY_OK, AUTH_WHY_OK, AUTH_WHY_OK, AUTH_WHY_OK, AUTH_WHY_LEN},
        /* access point, HTTP */ {AUTH_WHY_AP_LEN, AUTH_WHY_AP_LEN, AUTH_WHY_AP_LEN, AUTH_WHY_OK, AUTH_WHY_OK, AUTH_WHY_AP_LEN},
        /* access point, frame*/ {AUTH_WHY_AP_LEN, AUTH_WHY_AP_LEN, AUTH_WHY_AP_LEN, AUTH_WHY_OK, AUTH_WHY_OK, AUTH_WHY_AP_LEN},
        /* admin, frame       */ {AUTH_WHY_LEN, AUTH_WHY_LEN, AUTH_WHY_LEN, AUTH_WHY_OK, AUTH_WHY_OK, AUTH_WHY_LEN},
    };
    for (int k = AUTH_K_ADMIN; k <= AUTH_K_ADMIN_FRAME; k++) for (int i = 0; i < 6; i++) {
        memset(p, 'a', sizeof(p));
        CHECK(auth_pass_check(k, p, len[i]) == lw[k][i], "kind %d length %d", k, len[i]);
    }
    CHECK(auth_pass_check(AUTH_K_ADMIN, NULL, 8) == AUTH_WHY_LEN && auth_pass_check(AUTH_K_AP, NULL, 8) == AUTH_WHY_AP_LEN, "nothing");
    CHECK(strstr(auth_why_text(AUTH_WHY_AP_LEN), "Wi-Fi itself"), "the 8-character rule is explained as a rule of Wi-Fi");

    SC("M2: bytes 0x00, 0x1F, 0x20, 0x21, 0x7E, 0x7F, 0x80, 0xFF at the first, a middle and the last place");
    static const unsigned char by[] = {0x00, 0x1F, 0x20, 0x21, 0x7E, 0x7F, 0x80, 0xFF};
    static const bool ok[4][8] = {
        /* admin: 0x21…0x7E                  */ {0, 0, 0, 1, 1, 0, 0, 0},
        /* access point, HTTP: 0x20…0x7E     */ {0, 0, 1, 1, 1, 0, 0, 0},
        /* access point, frame: >= 0x20, != 0x7F */ {0, 0, 1, 1, 1, 0, 1, 1},
        /* admin, frame: 0x21…0x7E           */ {0, 0, 0, 1, 1, 0, 0, 0},
    };
    for (int k = 0; k < 4; k++) for (int i = 0; i < 8; i++) for (int pos = 0; pos < 3; pos++) {
        memset(p, 'a', 12);
        p[pos == 0 ? 0 : pos == 1 ? 5 : 11] = (char)by[i];
        CHECK(auth_pass_check(k, p, 12) == (ok[k][i] ? AUTH_WHY_OK : AUTH_WHY_CHAR), "kind %d byte 0x%02X place %d", k, by[i], pos);
    }

    SC("M2: the user chooses — the published first-setup password and two equal passwords are ordinary values (project decision 2026-12-25)");
    for (int k = 0; k < 4; k++) CHECK(auth_pass_check(k, L(AUTH_SETUP_PASS)) == AUTH_WHY_OK, "kind %d", k);
    CHECK(!strcmp(AUTH_SETUP_PASS, "dpos-first-setup") && !strcmp(AUTH_USER, "admin"), "the published constants (spec §2.6, §3.1)");
    enum auth_why w = AUTH_WHY_OK;
    wipe_all(); auth_start(true);
    CHECK(su(L("SamePass#1"), L("SamePass#1"), &w) == UPD_OK && NV_OPS == 2, "one password for the network and the login");
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is("SamePass#1") && ap_is(AUTH_AP_PASS, "SamePass#1") && !auth_open(), "… in force for both");

    SC("M2: the same rules on every path — setup and change; a refusal writes nothing and names the rule, not the value");
    static const char LONG64[] = "0123456789012345678901234567890123456789012345678901234567890123";
    struct { const char *adm, *ap; enum auth_why why; } t[] = {
        {"GoodAdmin#1", "1234567", AUTH_WHY_AP_LEN}, {LONG64, "GoodApPass1", AUTH_WHY_LEN}, {"GoodAdmin#1", LONG64, AUTH_WHY_AP_LEN},
        {"Good Admin1", "GoodApPass1", AUTH_WHY_CHAR}, {"GoodAdmin#1", "Bad\x80pass1", AUTH_WHY_CHAR}, {"Zq", "~~", AUTH_WHY_AP_LEN},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(*t); i++) {
        w = AUTH_WHY_OK;
        wipe_all(); auth_start(true);
        CHECK(su(L(t[i].adm), L(t[i].ap), &w) == UPD_E_BAD_ARG && w == t[i].why && NV_OPS == 0, "setup %zu: why %d", i, w);
        CHECK(auth_why_text(w)[0] && !strstr(auth_why_text(w), t[i].adm) && !strstr(auth_why_text(w), t[i].ap), "the reason text has no value");
        wipe_all(); nv_put("espcfg", "admin_pass", A1); nv_put("espcfg", "ap_pass", P1); auth_start(true);
        w = AUTH_WHY_OK;
        CHECK(auth_change(L(t[i].adm), L(t[i].ap), &w) == UPD_E_BAD_ARG && w == t[i].why && NV_OPS == 0, "change %zu: why %d", i, w);
        CHECK(nv_is("espcfg", "admin_pass", A1) && nv_is("espcfg", "ap_pass", P1), "change %zu: NVS unchanged", i);
    }
    wipe_all(); nv_put("espcfg", "admin_pass", A1); nv_put("espcfg", "ap_pass", P1); auth_start(true);
    CHECK(auth_change(NULL, 0, NULL, 0, &w) == UPD_E_BAD_ARG && w == AUTH_WHY_NOTHING && NV_OPS == 0, "change of nothing");
    CHECK(auth_change(L("x"), NULL, 0, &w) == UPD_OK && nv_is("espcfg", "admin_pass", "x"), "a login password of one character is the user's choice");
    ops_reset();
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, "1234567") == UPD_E_BAD_ARG && f11(CFG_OP_SET_AP_PASS, NULL, "1234567") == UPD_E_BAD_ARG &&
          f11(CFG_OP_SET_ADMIN_PASS, NULL, "") == UPD_E_BAD_ARG && f11(CFG_OP_SET_AP_PASS, NULL, "") == UPD_E_BAD_ARG && NV_OPS == 0,
          "frames 11 op 2, op 4: 8…63 as before; length 0 is refused - no password cannot be chosen from the processor");

    SC("M2: comparison in constant time gives the right answer");
    CHECK(auth_ct_equal(L("abcdefgh"), L("abcdefgh")), "equal");
    CHECK(!auth_ct_equal(L("Xbcdefgh"), L("abcdefgh")) && !auth_ct_equal(L("abcdefgX"), L("abcdefgh")), "first and last byte differ");
    CHECK(!auth_ct_equal(L("abcdefg"), L("abcdefgh")) && !auth_ct_equal(L("abcdefghi"), L("abcdefgh")), "shorter and longer");
    CHECK(!auth_ct_equal("", 0, L("abcdefgh")) && !auth_ct_equal(L("abcdefgh"), "", 0) && auth_ct_equal("", 0, "", 0), "empty");
    CHECK(!auth_ct_equal("abcdefgh\0x", 10, "abcdefgh\0y", 10), "bytes after a NUL are compared too");

    SC("M2: who may do what — setup only in NEVER SET UP, change only in SET UP; busy and write errors");
    wipe_all(); nv_put("espcfg", "admin_pass", A1); auth_start(true);
    CHECK(su(L(A2), L(P1), &w) == UPD_E_STATE && NV_OPS == 0, "setup in SET UP: STATE");
    wipe_all(); nv_put("wifi", "ssid", HOME); auth_start(true);
    CHECK(su(L(A2), L(P1), &w) == UPD_E_STATE && auth_change(L(A2), NULL, 0, &w) == UPD_E_STATE && NV_OPS == 0, "LOCKED: neither");
    wipe_all(); nv_dead = true; auth_start(false);
    CHECK(su(L(A2), L(P1), &w) == UPD_E_STATE && auth_change(L(A2), NULL, 0, &w) == UPD_E_STATE, "no storage: neither");
    wipe_all(); auth_start(true);
    CHECK(auth_change(L(A2), NULL, 0, &w) == UPD_E_STATE && NV_OPS == 0, "change in NEVER SET UP: STATE");
    busy_upd = true;
    CHECK(su(L(A1), L(P1), &w) == UPD_E_BUSY_UPDATE && NV_OPS == 0, "update or trial: BUSY_UPDATE");
    busy_upd = false; busy_fpga = true;
    CHECK(su(L(A1), L(P1), &w) == UPD_E_BUSY_FPGA && NV_OPS == 0, "FPGA load: BUSY_FPGA");
    busy_fpga = false; take_refused = true;
    CHECK(su(L(A1), L(P1), &w) == UPD_E_BUSY_FPGA && NV_OPS == 0, "flash lock refused: BUSY_FPGA");
    take_refused = false;
    CHECK(flash_held == 0, "flash lock balanced");
    nv_fail_at = 1;
    CHECK(su(L(A1), L(P1), &w) == UPD_E_WRITE && nv_is("espcfg", "ap_pass", P1) && nv_is("espcfg", "admin_pass", NULL), "write 2 fails: WRITE (spec §1.4 row 5)");
    CHECK(flash_held == 0, "flash lock balanced");
    power_on();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "… and the module stays NEVER SET UP");
    nv_fail_at = 0;
    CHECK(su(L(A1), L(P2), &w) == UPD_E_WRITE && NV_OPS == 1 && nv_is("espcfg", "admin_pass", NULL), "write 1 fails: write 2 is not tried");
    ops_reset();
    CHECK(su(L(A1), L(P2), &w) == UPD_OK && nv_is("espcfg", "ap_pass", P2) && nv_is("espcfg", "admin_pass", A1) && NV_OPS == 2, "repeat: exactly two writes");
}

// ---------------- M3: power cut at every NVS write ----------------
// run() — the operation; check() — what must hold after the cut and the next start (k — operation, applied — it took effect).
// The operation is first run whole to count its NVS operations, then cut at each of them both ways.
static struct nv SNAP[NV_MAX];
static bool snap_dead;
static void (*op_run)(void);
static int cut_all(const char *name, void (*init)(void), void (*run)(void), void (*check)(const char *name, int k, bool applied))
{
    init(); power_on();
    run();
    int total = NV_OPS;
    CHECK(flash_held == 0, "%s: flash lock balanced", name);
    for (int k = 0; k < total; k++) for (int ap = 0; ap < 2; ap++) {
        init(); power_on();
        memcpy(SNAP, NV, sizeof(NV)); snap_dead = nv_dead;
        cut_at = k; cut_applied = ap;
        op_run = run;
        if (!setjmp(CUT)) { op_run(); CHECK(0, "%s: no power cut at operation %d", name, k); }
        if (!ap) CHECK(k > 0 || (!memcmp(SNAP, NV, sizeof(NV)) && snap_dead == nv_dead), "%s: cut before the first write changed NVS", name);
        power_on();
        check(name, k, ap);
    }
    return total;
}

static void init_empty(void) { wipe_all(); }
static void init_stale_ap(void) { wipe_all(); nv_put("espcfg", "ap_pass", "Stale#ap-pass-0"); }   // left by an interrupted setup
static void run_setup(void) { su(L(A1), L(P1), NULL); }
static void run_setup_frames(void) { f11(CFG_OP_SET_AP_PASS, NULL, P1); f11(CFG_OP_SET_ADMIN_PASS, NULL, A1); }
static void chk_setup(const char *name, int k, bool ap)
{
    enum auth_state s = auth_state_now();
    CHECK(s == AUTH_NEVER_SET_UP || s == AUTH_SET_UP, "%s cut %d/%d: state %d", name, k, ap, s);
    if (s == AUTH_SET_UP) {     // only after the commit write, and then both passwords are the new ones
        CHECK(k == 1 && ap, "%s cut %d/%d: SET UP before the commit write", name, k, ap);
        CHECK(admin_is(A1) && nv_is("espcfg", "ap_pass", P1), "%s cut %d/%d: SET UP with other passwords", name, k, ap);
        CHECK(su(L(A2), L(P2), NULL) == UPD_E_STATE, "%s: a second setup is refused", name);
    } else {                    // the user repeats; both keys are rewritten
        CHECK(nv_is("espcfg", "admin_pass", NULL) && admin_is(NULL), "%s cut %d/%d: NEVER SET UP with an admin password", name, k, ap);
        CHECK(su(L(A2), L(P2), NULL) == UPD_OK, "%s cut %d/%d: repeat", name, k, ap);
        power_on();
        CHECK(auth_state_now() == AUTH_SET_UP && admin_is(A2) && nv_is("espcfg", "ap_pass", P2), "%s cut %d/%d: repeat gives SET UP with the repeated values", name, k, ap);
    }
}

static void init_set_up(void)
{
    wipe_all();
    nv_put("wifi", "ssid", HOME); nv_put("wifi", "pass", HOMEPW);
    nv_put("espcfg", "ap_pass", P1); nv_put("espcfg", "admin_pass", A1); nv_put("fan", "pct", "40");
}
static void run_chg_admin(void) { auth_change(L(A2), NULL, 0, NULL); }
static void run_chg_ap(void) { auth_change(NULL, 0, L(P2), NULL); }
static void run_chg_both(void) { auth_change(L(A2), L(P2), NULL); }
static void init_set_up_q(void) { init_set_up(); nv_put("espcfg", "ap_pass", A2); }   // the new admin password is the old access-point one
static void run_chg_admin_frame(void) { f11(CFG_OP_SET_ADMIN_PASS, NULL, A2); }
static void run_chg_ap_frame(void) { f11(CFG_OP_SET_AP_PASS, NULL, P2); }
static void run_home(void) { f11(CFG_OP_SET_HOME, "Other", "otherpass1"); }
static void run_forget(void) { f11(CFG_OP_FORGET_HOME, NULL, NULL); }
static void chk_change(const char *name, int k, bool ap)
{
    const char *adm = nv_val("espcfg", "admin_pass"), *app = nv_val("espcfg", "ap_pass");
    CHECK(auth_state_now() == AUTH_SET_UP, "%s cut %d/%d: state %d, must stay SET UP", name, k, ap, auth_state_now());
    CHECK(adm && (!strcmp(adm, A1) || !strcmp(adm, A2)) && admin_is(adm), "%s cut %d/%d: admin password is neither the old nor the new one", name, k, ap);
    CHECK(app && (!strcmp(app, P1) || !strcmp(app, P2) || !strcmp(app, A2)), "%s cut %d/%d: access-point password is neither the old nor the new one", name, k, ap);
    CHECK(adm && app && strcmp(adm, app), "%s cut %d/%d: the two passwords became equal", name, k, ap);
    CHECK(nv_val("wifi", "ssid") && nv_is("fan", "pct", "40"), "%s cut %d/%d: other settings touched", name, k, ap);
}
static void chk_forget(const char *name, int k, bool ap)
{
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(A1) && nv_is("espcfg", "ap_pass", P1), "%s cut %d/%d: forgetting the home network touched the passwords or the state", name, k, ap);
}

static void run_reset(void) { f11(CFG_OP_RESET, NULL, NULL); }
static void chk_reset(const char *name, int k, bool ap)
{
    enum auth_state s = auth_state_now();
    CHECK(s == AUTH_SET_UP || s == AUTH_NEVER_SET_UP, "%s cut %d/%d: state %d — LOCKED is not allowed", name, k, ap, s);
    if (s == AUTH_SET_UP) {     // the owner's passwords are all still there: own access point with the owner's password
        CHECK(admin_is(A1) && nv_is("espcfg", "ap_pass", P1), "%s cut %d/%d: SET UP without the owner's passwords", name, k, ap);
        CHECK(k < 2 || (k == 2 && !ap), "%s cut %d/%d: SET UP after the commit erase", name, k, ap);
    } else {
        CHECK(nv_is("wifi", "ssid", NULL) && nv_is("wifi", "pass", NULL) && nv_is("espcfg", "admin_pass", NULL), "%s cut %d/%d: NEVER SET UP with leftovers", name, k, ap);
    }
    CHECK(nv_is("fan", "pct", "40"), "%s cut %d/%d: fan setting lost", name, k, ap);
    CHECK(f11(CFG_OP_RESET, NULL, NULL) == UPD_OK, "%s cut %d/%d: repeat", name, k, ap);
    power_on();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP && nv_is("espcfg", "ap_pass", NULL), "%s cut %d/%d: repeat gives NEVER SET UP, nothing left", name, k, ap);
}
static void init_locked(void) { wipe_all(); nv_put("wifi", "ssid", HOME); nv_put("wifi", "pass", HOMEPW); nv_put("espcfg", "ap_pass", P1); }
static void chk_locked_out(const char *name, int k, bool ap)   // LOCKED → NEVER SET UP by op 5 or op 3: never SET UP on the way
{
    enum auth_state s = auth_state_now();
    CHECK(s == AUTH_LOCKED || s == AUTH_NEVER_SET_UP, "%s cut %d/%d: state %d", name, k, ap, s);
    CHECK((s == AUTH_LOCKED) == (nv_val("wifi", "ssid") != NULL), "%s cut %d/%d: LOCKED exactly while the home network name is there", name, k, ap);
    CHECK(admin_is(NULL), "%s cut %d/%d: a login appeared", name, k, ap);
}
static void init_nostore(void) { wipe_all(); nv_put("wifi", "ssid", HOME); nv_dead = true; }
static void chk_nostore(const char *name, int k, bool ap)
{
    CHECK(auth_state_now() == (ap ? AUTH_NEVER_SET_UP : AUTH_LOCKED), "%s cut %d/%d: state %d", name, k, ap, auth_state_now());
}
static void chk_locked_setup(const char *name, int k, bool ap)   // LOCKED → SET UP by op 2 + op 4
{
    enum auth_state s = auth_state_now();
    CHECK(s == AUTH_LOCKED || s == AUTH_SET_UP, "%s cut %d/%d: state %d — NEVER SET UP is not allowed", name, k, ap, s);
    if (s == AUTH_SET_UP) CHECK(k == 1 && ap && admin_is(A1) && nv_is("espcfg", "ap_pass", P1), "%s cut %d/%d: SET UP too early or with other passwords", name, k, ap);
}

// Model of the bridge build 0.15.1 (spec §4): the seed writes each key only if it is absent, access-point password first.
// The real function is task A4 (branch from 0.15.0); here its required order is checked against the 0.16.0 state decision.
static const char *SEC_AP = "Owner#ap-PASS-55", *SEC_ADMIN = "Owner#admin-PASS-66";
static void model_bridge_seed(void)
{
    flash_held++;
    if (!nv_val("espcfg", "ap_pass")) cfg_port_set("espcfg", "ap_pass", SEC_AP);
    if (!nv_val("espcfg", "admin_pass")) cfg_port_set("espcfg", "admin_pass", SEC_ADMIN);
    flash_held--;
}
static void init_0150(void) { wipe_all(); nv_put("wifi", "ssid", HOME); nv_put("wifi", "pass", HOMEPW); nv_put("fan", "pct", "40"); nv_put("fan", "hz", "25000"); }
static void init_0150_ap(void) { init_0150(); nv_put("espcfg", "ap_pass", P1); }   // the owner has set an access-point password on 0.15.0
static void chk_seed(const char *name, int k, bool ap)
{
    // power_on() already ran auth_start(): this is what 0.16.0 would decide on this NVS
    enum auth_state s = auth_state_now();
    CHECK(s == AUTH_LOCKED || s == AUTH_SET_UP, "%s cut %d/%d: 0.16.0 would be NEVER SET UP — public access point on a fitted module", name, k, ap);
    if (s == AUTH_SET_UP) CHECK(admin_is(SEC_ADMIN) && nv_val("espcfg", "ap_pass"), "%s cut %d/%d: SET UP without both passwords", name, k, ap);
    model_bridge_seed();                               // the seed repeats at the next start of 0.15.1
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(SEC_ADMIN), "%s cut %d/%d: after the repeated seed — SET UP with the same password", name, k, ap);
    CHECK(nv_is("wifi", "ssid", HOME) && nv_is("wifi", "pass", HOMEPW) && nv_is("fan", "pct", "40"), "%s cut %d/%d: other settings touched", name, k, ap);
}

static void m3_cuts(void)
{
    SC("M3: first setup (POST /api/setup) — power cut at each of the 2 writes, before and after it took effect");
    CHECK(cut_all("setup", init_empty, run_setup, chk_setup) == 2, "two writes");
    CHECK(cut_all("setup over a stale access-point password", init_stale_ap, run_setup, chk_setup) == 2, "two writes");
    SC("M3: first setup by frames (op 2, then op 4)");
    CHECK(cut_all("setup by frames", init_empty, run_setup_frames, chk_setup) == 2, "two writes");
    SC("M3: password change in SET UP — admin, access point, both; by HTTP and by frames");
    CHECK(cut_all("change admin", init_set_up, run_chg_admin, chk_change) == 1, "one write");
    CHECK(cut_all("change access point", init_set_up, run_chg_ap, chk_change) == 1, "one write");
    CHECK(cut_all("change both", init_set_up, run_chg_both, chk_change) == 2, "two writes");
    CHECK(cut_all("change both, new admin = old access point", init_set_up_q, run_chg_both, chk_change) == 2, "two writes: access point first");
    CHECK(cut_all("op 4 in SET UP", init_set_up, run_chg_admin_frame, chk_change) == 1, "one write");
    CHECK(cut_all("op 2 in SET UP", init_set_up, run_chg_ap_frame, chk_change) == 1, "one write");
    SC("M3: home network set and forgotten in SET UP — the state stays SET UP");
    CHECK(cut_all("op 1 in SET UP", init_set_up, run_home, chk_change) == 2, "two writes");
    CHECK(cut_all("op 3 in SET UP", init_set_up, run_forget, chk_forget) == 2, "two erases");
    SC("M3: reset (op 5) from SET UP — power cut at each of the 4 erases; never LOCKED");
    CHECK(cut_all("reset", init_set_up, run_reset, chk_reset) == 4, "four erases");
    SC("M3: LOCKED — op 5, op 3 and op 2 + op 4; no storage — op 5");
    CHECK(cut_all("reset from LOCKED", init_locked, run_reset, chk_locked_out) == 4, "four erases");
    CHECK(cut_all("forget from LOCKED", init_locked, run_forget, chk_locked_out) == 2, "two erases");
    CHECK(cut_all("setup from LOCKED", init_locked, run_setup_frames, chk_locked_setup) == 2, "two writes");
    CHECK(cut_all("reset without storage", init_nostore, run_reset, chk_nostore) == 1, "one format");
    SC("M3: bridge seed (model of spec §4) — 0.16.0 on the NVS left by a cut is LOCKED or SET UP, never NEVER SET UP");
    CHECK(cut_all("seed", init_0150, model_bridge_seed, chk_seed) == 2, "two writes");
    CHECK(cut_all("seed, access-point password already set", init_0150_ap, model_bridge_seed, chk_seed) == 1, "one write");
    CHECK(nv_is("espcfg", "ap_pass", P1), "the seed keeps the owner's access-point password");
}

// ---------------- M6: migration ----------------
// Model of what 0.15.x reads at start (main.c of 0.15.0: nvs_get_home; wifi_start lines 1248-1262): strings "wifi"/"ssid",
// "wifi"/"pass", "espcfg"/"ap_pass" — good when 8…63 bytes, each >= 32 and != 127; the key "admin_pass" is not known to it.
struct v15 { char ssid[33], pass[65], ap[65]; bool ap_good; };
static void model_0150_read(struct v15 *r)
{
    memset(r, 0, sizeof(*r));
    if (!cfg_port_get("wifi", "ssid", r->ssid, sizeof(r->ssid))) r->ssid[0] = 0;
    if (!cfg_port_get("wifi", "pass", r->pass, sizeof(r->pass))) r->pass[0] = 0;
    if (!cfg_port_get("espcfg", "ap_pass", r->ap, sizeof(r->ap))) r->ap[0] = 0;
    size_t pl = strlen(r->ap);
    r->ap_good = pl >= 8 && pl <= 63;
    for (size_t i = 0; i < pl && r->ap_good; i++) r->ap_good = (unsigned char)r->ap[i] >= 32 && (unsigned char)r->ap[i] != 127;
}
static void m6_migration(void)
{
    struct v15 r;
    SC("M6: NVS as 0.15.0 leaves it -> 0.16.0 is LOCKED (no login, nothing written); with the owner's access-point password too");
    init_0150(); power_on();
    CHECK(auth_state_now() == AUTH_LOCKED && admin_is(NULL) && !auth_admin_stored() && NV_OPS == 0, "LOCKED");
    init_0150_ap(); power_on();
    CHECK(auth_state_now() == AUTH_LOCKED && admin_is(NULL) && NV_OPS == 0, "LOCKED with an access-point password");

    SC("M6: after the seed of 0.15.1 -> 0.16.0 is SET UP with the same admin password; home network and fan untouched");
    init_0150();
    model_bridge_seed();
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(SEC_ADMIN) && nv_is("espcfg", "ap_pass", SEC_AP), "SET UP, same passwords");
    CHECK(nv_is("wifi", "ssid", HOME) && nv_is("wifi", "pass", HOMEPW) && nv_is("fan", "pct", "40") && nv_is("fan", "hz", "25000"), "other keys untouched");
    CHECK(NV_OPS == 0, "0.16.0 writes nothing to NVS on its own");
    model_bridge_seed();
    CHECK(NV_OPS == 0, "a second seed writes nothing");

    SC("M6: 0.15.1 reads an NVS written by 0.16.0 — home network and access-point password as before, the admin key is ignored");
    CHECK(auth_change(L(A2), L(P2), NULL) == UPD_OK && f11(CFG_OP_SET_HOME, "Other", "otherpass1") == UPD_OK, "0.16.0 changes everything");
    model_0150_read(&r);
    CHECK(!strcmp(r.ssid, "Other") && !strcmp(r.pass, "otherpass1") && r.ap_good && !strcmp(r.ap, P2), "0.15.x reads: '%s', access point good %d", r.ssid, r.ap_good);
    CHECK(nv_is("fan", "pct", "40"), "fan as before");
    wipe_all(); auth_start(true);
    CHECK(su(L(A1), L("with space ~ and all !\"#$%&'()*+,-./"), NULL) == UPD_OK, "first setup on 0.16.0 with the widest access-point password");
    model_0150_read(&r);
    CHECK(r.ap_good && !r.ssid[0], "0.15.x accepts every access-point password that 0.16.0 can store");
    CHECK(strlen("admin_pass") <= 15 && strlen("espcfg") <= 15, "NVS names fit 15 characters");
}

static void s_like_never(void);

// ---------------- N: the user chooses the protection (project decision 2026-12-25) ----------------
static const char *WPW = "Wp#home-PASS-77";
static void n_state(void)
{
    SC("N: \"no login\" is a stored choice — only the exact value counts; an absent, other or unreadable key is not it");
    static const char *not_yes[] = {"", "no", "YES", "yes ", "1", "true", "yess"};
    for (size_t i = 0; i < sizeof(not_yes) / sizeof(*not_yes); i++) {
        wipe_all(); nv_put("espcfg", "admin_none", not_yes[i]); auth_start(true);
        CHECK(auth_state_now() == AUTH_NEVER_SET_UP && !auth_open() && !auth_admin_none_stored(), "value %zu, no home: NEVER SET UP", i);
        nv_put("wifi", "ssid", HOME); auth_start(true);
        CHECK(auth_state_now() == AUTH_LOCKED && !auth_open(), "value %zu, home: LOCKED", i);
        CHECK(auth_state_decide(true, NULL, not_yes[i], NULL) == AUTH_NEVER_SET_UP, "pure function %zu", i);
    }
    wipe_all(); nv_put("espcfg", "admin_none", "yes"); auth_start(true);
    CHECK(auth_state_now() == AUTH_SET_UP && auth_open() && admin_is(NULL) && auth_admin_none_stored() && !auth_admin_stored() &&
          auth_choice_stored(), "the stored choice: SET UP, no login asked, no password to compare with");
    CHECK(ap_is(AUTH_AP_OFF, NULL), "… and without an access-point choice there is no access point");
    nv_put("wifi", "ssid", HOME); auth_start(true);
    CHECK(auth_state_now() == AUTH_SET_UP && auth_open(), "with a home network: SET UP");
    nv_put("espcfg", "admin_pass", A1); auth_start(true);
    CHECK(auth_state_now() == AUTH_SET_UP && !auth_open() && admin_is(A1) && !auth_admin_none_stored(), "a valid password wins over the stored \"none\"");
    nv_put("espcfg", "admin_pass", "bad pass"); auth_start(true);
    CHECK(auth_state_now() == AUTH_SET_UP && auth_open(), "an invalid password next to \"none\": the choice holds");
    rd_err_key = "admin_none"; auth_start(true);
    CHECK(auth_state_now() == AUTH_LOCKED && !auth_open(), "the choice cannot be read: LOCKED, not open");
    rd_err_key = "admin_pass"; wipe_all(); nv_put("espcfg", "admin_none", "yes"); nv_put("espcfg", "admin_pass", A1); auth_start(true);
    CHECK(auth_state_now() == AUTH_LOCKED && !auth_open(), "the password cannot be read and \"none\" is stored: LOCKED, not open");
    rd_err_key = "admin_none";
    wipe_all(); nv_put("espcfg", "admin_none", "yes"); auth_start(true);
    CHECK(auth_state_now() == AUTH_LOCKED && !auth_open(), "the same without a home network: LOCKED, not NEVER SET UP");
    rd_err_key = NULL;
    wipe_all(); nv_put("espcfg", "admin_none", "yes"); nv_dead = true; auth_start(false);
    CHECK(auth_state_now() == AUTH_LOCKED && !auth_open(), "no storage: LOCKED");
    wipe_all(); nv_put("espcfg", "admin_none", "yes-and-much-more-than-fits"); auth_start(true);
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP && !auth_open(), "a longer value is not the choice");
    wipe_all(); auth_start(true);
    CHECK(!auth_open() && !auth_choice_stored(), "NEVER SET UP is not open");
    init_0150(); power_on();
    CHECK(auth_state_now() == AUTH_LOCKED && !auth_open() && ap_is(AUTH_AP_OFF, NULL), "0.15.x storage (home network, no keys of 0.16.0): LOCKED, never open");

    SC("N: the access point of a SET UP module — a password, open by the stored choice, or none; the password wins");
    wipe_all(); nv_put("espcfg", "admin_pass", A1); auth_start(true);
    CHECK(ap_is(AUTH_AP_OFF, NULL) && !auth_ap_none_stored(), "nothing stored: no access point");
    nv_put("espcfg", "ap_none", "yes");
    CHECK(ap_is(AUTH_AP_OPEN, NULL) && auth_ap_none_stored(), "stored choice: open");
    nv_put("espcfg", "ap_none", "no");
    CHECK(ap_is(AUTH_AP_OFF, NULL), "another value: no access point");
    nv_put("espcfg", "ap_none", "yes"); nv_put("espcfg", "ap_pass", P1);
    CHECK(ap_is(AUTH_AP_PASS, P1) && !auth_ap_none_stored(), "password and \"none\": the password");
    nv_put("espcfg", "ap_pass", "short");
    CHECK(ap_is(AUTH_AP_OPEN, NULL), "an invalid password next to \"none\": open");
    rd_err_key = "ap_none"; nv_put("espcfg", "ap_pass", "short");
    CHECK(ap_is(AUTH_AP_OFF, NULL), "the choice cannot be read: no access point");
    rd_err_key = NULL;
    { char small[AUTH_PASS_BUF]; nv_put("espcfg", "ap_pass", P1); CHECK(auth_ap_mode(small, sizeof(small)) == AUTH_AP_OFF, "a buffer too small: nothing"); }
    wipe_all(); nv_put("espcfg", "ap_none", "yes"); nv_put("espcfg", "ap_pass", P1); auth_start(true);
    CHECK(ap_is(AUTH_AP_OFF, NULL), "NEVER SET UP: stored access-point choices are ignored");
    nv_put("wifi", "ssid", HOME); auth_start(true);
    CHECK(ap_is(AUTH_AP_OFF, NULL), "LOCKED: no access point");

    SC("N: text of a network name — UTF-8 without control characters");
    static const struct { const char *s; size_t n; bool ok; } tx[] = {
        {"Home", 4, 1}, {"caf\xC3\xA9", 5, 1}, {"\xE2\x82\xAC", 3, 1}, {"\xF0\x9F\x98\x80", 4, 1}, {"a b", 3, 1}, {"\"q\\", 3, 1},
        {"a\x00" "b", 3, 0}, {"a\nb", 3, 0}, {"a\x1F", 2, 0}, {"a\x7F", 2, 0}, {"\x80", 1, 0}, {"\xC3", 1, 0}, {"\xC3(", 2, 0},
        {"\xC0\x80", 2, 0}, {"\xC1\xBF", 2, 0}, {"\xE0\x80\x80", 3, 0}, {"\xE0\x9F\xBF", 3, 0}, {"\xED\xA0\x80", 3, 0}, {"\xE2\x82", 2, 0},
        {"\xF0\x8F\xBF\xBF", 4, 0}, {"\xF4\x90\x80\x80", 4, 0}, {"\xF5\x80\x80\x80", 4, 0}, {"\xF0\x9F\x98", 3, 0}, {"\xFF", 1, 0},
        {"\xE2\x82\x28", 3, 0}, {"\xF0\x9F\x98\x28", 4, 0}, {"", 0, 1},
        {"\xC3\xA9", 1, 0}, {"\xE2\x82\xAC", 2, 0}, {"\xF0\x9F\x98\x80", 3, 0},   // cut in the middle: the bytes after the end are not looked at
    };
    for (size_t i = 0; i < sizeof(tx) / sizeof(*tx); i++) CHECK(auth_text_ok(tx[i].s, tx[i].n) == tx[i].ok, "text %zu", i);
    CHECK(auth_home_check(L("Home"), L("12345678")) == AUTH_WHY_OK && auth_home_check(L("Home"), "", 0) == AUTH_WHY_OK, "home network: good");
    CHECK(auth_home_check("", 0, "", 0) == AUTH_WHY_SSID && auth_home_check(NULL, 4, "", 0) == AUTH_WHY_SSID &&
          auth_home_check(L("012345678901234567890123456789012"), "", 0) == AUTH_WHY_SSID && auth_home_check(L("01234567890123456789012345678901"), "", 0) == AUTH_WHY_OK &&
          auth_home_check("a\x80", 2, "", 0) == AUTH_WHY_SSID, "home network: name 1…32 bytes of text");
    CHECK(auth_home_check(L("Home"), L("1234567")) == AUTH_WHY_HOME_PASS && auth_home_check(L("Home"), L("12345\x1F" "78")) == AUTH_WHY_HOME_PASS &&
          auth_home_check(L("Home"), L("12345\x7F" "78")) == AUTH_WHY_HOME_PASS && auth_home_check(L("Home"), NULL, 8) == AUTH_WHY_HOME_PASS &&
          auth_home_check(L("Home"), L("0123456789012345678901234567890123456789012345678901234567890123")) == AUTH_WHY_OK &&
          auth_home_check(L("Home"), L("01234567890123456789012345678901234567890123456789012345678901234")) == AUTH_WHY_HOME_PASS, "home network: password empty or 8…64");
}

// First setup in every variant, cut at every write. v: bit 0 - a login password, bit 1 - an access-point password, bit 2 - a home network.
static int n_var;
static void run_setup_var(void)
{
    struct auth_setup_in in = {.admin = n_var & 1 ? A1 : "", .an = n_var & 1 ? strlen(A1) : 0, .ap = n_var & 2 ? P1 : "", .apn = n_var & 2 ? strlen(P1) : 0};
    if (n_var & 4) { in.ssid = HOME; in.sn = strlen(HOME); in.wpass = WPW; in.wn = strlen(WPW); }
    auth_setup(&in, NULL, NULL);
}
static int n_commit;                    // number of the commit write in this variant
static void chk_setup_var(const char *name, int k, bool ap)
{
    const enum auth_state s = auth_state_now();
    const bool after = k > n_commit || (k == n_commit && ap);
    CHECK(s == (after ? AUTH_SET_UP : AUTH_NEVER_SET_UP), "%s v%d cut %d/%d: state %d - LOCKED or a state on the wrong side of the commit write", name, n_var, k, ap, s);
    if (s == AUTH_SET_UP) {             // a complete module: both choices as asked; the home network either whole or absent
        CHECK(n_var & 1 ? admin_is(A1) && !auth_open() : auth_open() && admin_is(NULL), "%s v%d cut %d/%d: login", name, n_var, k, ap);
        CHECK(n_var & 2 ? ap_is(AUTH_AP_PASS, P1) : ap_is(AUTH_AP_OPEN, NULL), "%s v%d cut %d/%d: access point", name, n_var, k, ap);
        const char *ss = nv_val("wifi", "ssid");
        CHECK(!ss || (!strcmp(ss, HOME) && nv_is("wifi", "pass", WPW)), "%s v%d cut %d/%d: a home network name without its password", name, n_var, k, ap);
        CHECK(!ss == !((n_var & 4) && k == n_commit + 1 && ap), "%s v%d cut %d/%d: home network", name, n_var, k, ap);
        CHECK(su(L(A2), L(P2), NULL) == UPD_E_STATE, "%s: a second setup is refused", name);
    } else {                            // the user repeats with other choices: nothing of the first try may remain in force
        CHECK(nv_is("wifi", "ssid", NULL), "%s v%d cut %d/%d: NEVER SET UP with a home network name", name, n_var, k, ap);
        CHECK(su("", 0, L(P2), NULL) == UPD_OK, "%s v%d cut %d/%d: repeat", name, n_var, k, ap);
        power_on();
        CHECK(auth_state_now() == AUTH_SET_UP && auth_open() && ap_is(AUTH_AP_PASS, P2) && nv_is("wifi", "ssid", NULL) && nv_is("wifi", "pass", NULL),
              "%s v%d cut %d/%d: the repeat (no login, access-point password, no home network) is what is in force", name, n_var, k, ap);
    }
}
static void init_stale_all(void)        // left by an interrupted first setup with other choices
{
    wipe_all();
    nv_put("espcfg", "ap_none", "yes"); nv_put("espcfg", "ap_pass", "Stale#ap-pass-0"); nv_put("wifi", "pass", "stale-home-pw");
    nv_put("espcfg", "admin_pass", "bad pass");
}
static void run_rm_admin(void) { auth_change("", 0, NULL, 0, NULL); }
static void run_rm_ap(void) { auth_change(NULL, 0, "", 0, NULL); }
static void run_rm_both(void) { auth_change("", 0, "", 0, NULL); }
static void chk_rm(const char *name, int k, bool ap)   // password -> none: the old password or no password, never anything else
{
    CHECK(auth_state_now() == AUTH_SET_UP, "%s cut %d/%d: state %d", name, k, ap, auth_state_now());
    CHECK(admin_is(A1) != auth_open(), "%s cut %d/%d: login is neither the old password nor \"none\"", name, k, ap);
    CHECK(ap_is(AUTH_AP_PASS, P1) || ap_is(AUTH_AP_OPEN, NULL), "%s cut %d/%d: access point is neither the old password nor open", name, k, ap);
    CHECK(nv_is("wifi", "ssid", HOME) && nv_is("fan", "pct", "40"), "%s cut %d/%d: other settings touched", name, k, ap);
}
static void init_open(void) { wipe_all(); nv_put("espcfg", "admin_none", "yes"); nv_put("espcfg", "ap_none", "yes"); nv_put("wifi", "ssid", HOME); nv_put("wifi", "pass", HOMEPW); nv_put("fan", "pct", "40"); }
static void run_set_both(void) { auth_change(L(A2), L(P2), NULL); }
static void run_set_frames(void) { f11(CFG_OP_SET_AP_PASS, NULL, P2); f11(CFG_OP_SET_ADMIN_PASS, NULL, A2); }
static void chk_set(const char *name, int k, bool ap)  // none -> password
{
    CHECK(auth_state_now() == AUTH_SET_UP, "%s cut %d/%d: state %d", name, k, ap, auth_state_now());
    CHECK(admin_is(A2) != auth_open(), "%s cut %d/%d: login is neither \"none\" nor the new password", name, k, ap);
    CHECK(ap_is(AUTH_AP_PASS, P2) || ap_is(AUTH_AP_OPEN, NULL), "%s cut %d/%d: access point is neither open nor the new password", name, k, ap);
    CHECK(nv_is("wifi", "ssid", HOME) && nv_is("fan", "pct", "40"), "%s cut %d/%d: other settings touched", name, k, ap);
}
static void chk_reset_open(const char *name, int k, bool ap)
{
    const enum auth_state s = auth_state_now();
    CHECK(s == AUTH_SET_UP || s == AUTH_NEVER_SET_UP, "%s cut %d/%d: state %d - LOCKED is not allowed", name, k, ap, s);
    if (s == AUTH_NEVER_SET_UP) CHECK(nv_is("wifi", "ssid", NULL) && !auth_open(), "%s cut %d/%d: NEVER SET UP with leftovers", name, k, ap);
    CHECK(f11(CFG_OP_RESET, NULL, NULL) == UPD_OK, "%s cut %d/%d: repeat", name, k, ap);
    power_on();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP && !auth_open() && nv_is("espcfg", "admin_none", NULL) && nv_is("espcfg", "ap_none", NULL) &&
          nv_is("espcfg", "admin_pass", NULL) && nv_is("espcfg", "ap_pass", NULL), "%s cut %d/%d: repeat gives NEVER SET UP, nothing left", name, k, ap);
}

static void n_setup(void)
{
    char nm[64];
    SC("N: first setup in all 8 variants (login / access-point password / home network, each present or not) — cut at every write");
    // writes: 1 access-point choice, [2 home password], 3 login choice = commit, [4 home name]
    for (n_var = 0; n_var < 8; n_var++) {
        const int want = n_var & 4 ? 4 : 2;
        n_commit = n_var & 4 ? 2 : 1;
        snprintf(nm, sizeof(nm), "setup");
        CHECK(cut_all(nm, init_empty, run_setup_var, chk_setup_var) == want, "variant %d: %d writes", n_var, want);
    }
    SC("N: the same over the leftovers of an interrupted setup with other choices — the leftovers are erased before the commit write");
    n_var = 0; n_commit = 4;            // ap_none, erase ap_pass, erase wifi/pass, erase the invalid admin_pass, admin_none
    CHECK(cut_all("setup over leftovers, nothing chosen", init_stale_all, run_setup_var, chk_setup_var) == 5, "five operations");
    n_var = 7; n_commit = 3;            // ap_pass, erase ap_none, wifi/pass, admin_pass, wifi/ssid
    CHECK(cut_all("setup over leftovers, everything chosen", init_stale_all, run_setup_var, chk_setup_var) == 5, "five operations");

    SC("N: first setup — refusals write nothing; the last write alone may fail");
    enum auth_why w = AUTH_WHY_OK;
    bool home = true;
    wipe_all(); auth_start(true);
    struct auth_setup_in in = {.admin = "", .ap = "", .ssid = "", .sn = 0, .wpass = "", .wn = 0};
    CHECK(auth_setup(&in, &w, &home) == UPD_E_BAD_ARG && w == AUTH_WHY_SSID && !home && NV_OPS == 0, "an empty network name");
    in.ssid = "bad\x80name"; in.sn = 8;
    CHECK(auth_setup(&in, &w, &home) == UPD_E_BAD_ARG && w == AUTH_WHY_SSID && NV_OPS == 0, "a name that is not text");
    in.ssid = HOME; in.sn = strlen(HOME); in.wpass = "1234567"; in.wn = 7;
    CHECK(auth_setup(&in, &w, &home) == UPD_E_BAD_ARG && w == AUTH_WHY_HOME_PASS && NV_OPS == 0, "a home password of 7");
    in.wpass = WPW; in.wn = strlen(WPW);
    for (int f = 0; f < 3; f++) {
        wipe_all(); auth_start(true); nv_fail_at = f;
        CHECK(auth_setup(&in, &w, &home) == UPD_E_WRITE && !home && NV_OPS == f + 1 && flash_held == 0, "write %d fails: error, the later ones are not tried", f + 1);
        power_on();
        CHECK(auth_state_now() == AUTH_NEVER_SET_UP && nv_is("wifi", "ssid", NULL), "… and the module stays NEVER SET UP");
    }
    wipe_all(); auth_start(true); nv_fail_at = 3;
    home = true;
    CHECK(auth_setup(&in, &w, &home) == UPD_OK && !home && auth_changed() && flash_held == 0, "write 4 (the network name) fails: saved, without a home network");
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && auth_open() && ap_is(AUTH_AP_OPEN, NULL) && nv_is("wifi", "ssid", NULL), "… a complete module without a home network");
    wipe_all(); auth_start(true);
    CHECK(auth_setup(&in, &w, &home) == UPD_OK && home && nv_is("wifi", "ssid", HOME) && nv_is("wifi", "pass", WPW), "all four written");
    wipe_all(); nv_put("espcfg", "admin_none", "yes"); 
    s_like_never();
    CHECK(su(L(A2), L(P2), &w) == UPD_E_STATE && NV_OPS == 0, "the choice \"no login\" was stored since the start: a second first setup is refused");
    wipe_all(); auth_start(true); rd_err_key = "admin_none";
    CHECK(su(L(A2), L(P2), &w) == UPD_E_STATE && NV_OPS == 0, "the choice cannot be read: refused");
    rd_err_key = NULL;

    SC("N: a password removed and set later (POST /api/passwords) — cut at every write: the old choice or the new one");
    CHECK(cut_all("remove the login", init_set_up, run_rm_admin, chk_rm) == 2, "two operations: \"none\" written, then the password erased");
    CHECK(cut_all("open the access point", init_set_up, run_rm_ap, chk_rm) == 2, "two operations");
    CHECK(cut_all("remove both", init_set_up, run_rm_both, chk_rm) == 4, "four operations");
    CHECK(cut_all("set both on an open module", init_open, run_set_both, chk_set) == 4, "four operations: password written, then \"none\" erased");
    CHECK(cut_all("set both by frames 11 op 2, op 4 on an open module", init_open, run_set_frames, chk_set) == 4, "four operations");
    init_open(); power_on(); run_set_both(); power_on();
    CHECK(admin_is(A2) && ap_is(AUTH_AP_PASS, P2) && nv_is("espcfg", "admin_none", NULL) && nv_is("espcfg", "ap_none", NULL), "after it: passwords, no \"none\" left");
    init_set_up(); power_on(); run_rm_both(); power_on();
    CHECK(auth_open() && ap_is(AUTH_AP_OPEN, NULL) && nv_is("espcfg", "admin_pass", NULL) && nv_is("espcfg", "ap_pass", NULL), "after it: no passwords left in the storage");
    CHECK(auth_change(L(A1), NULL, 0, &w) == UPD_OK, "an open module accepts a new password");

    SC("N: reset (op 5) of an open module — never LOCKED, nothing left");
    CHECK(cut_all("reset of an open module", init_open, run_reset, chk_reset_open) == 6, "six erases");
    init_open(); power_on();
    CHECK(f11(CFG_OP_RESET, NULL, NULL) == UPD_OK, "op 5");
    ops_reset();
    CHECK(auth_change(L(A2), NULL, 0, &w) == UPD_E_STATE && auth_change("", 0, "", 0, &w) == UPD_E_STATE && f11(CFG_OP_SET_HOME, "Home", "homepass1") == UPD_E_STATE &&
          auth_set_admin_frame(L(A2)) == UPD_E_STATE && NV_OPS == 0, "after the reset and before the restart nothing is stored");
    // a first setup cut after its first write leaves "ap_none" alone: op 4 on top of it must not give an open access point
    wipe_all(); nv_put("espcfg", "ap_none", "yes"); auth_start(true);
    CHECK(auth_set_admin_frame(L(A2)) == UPD_E_STATE && f11(CFG_OP_SET_ADMIN_PASS, NULL, A2) == UPD_E_STATE && NV_OPS == 0,
          "op 4 outside SET UP with only the open access point stored: STATE");
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, P2) == UPD_OK && f11(CFG_OP_SET_ADMIN_PASS, NULL, A2) == UPD_OK, "op 2 then op 4: allowed");
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(A2) && ap_is(AUTH_AP_PASS, P2), "… and the access point has the password");
    wipe_all(); auth_start(true);
    CHECK(su("", 0, "", 0, &w) == UPD_OK && auth_set_admin_frame(L(A2)) == UPD_OK, "op 4 after a finished setup with an open access point (before the restart): allowed");
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(A2) && ap_is(AUTH_AP_OPEN, NULL), "… the access point is open by the finished choice");

    SC("N: a key that cannot be read is erased all the same; an erase that fails stops the setup before the commit write");
    wipe_all(); nv_put("wifi", "pass", "stale-home-pw"); auth_start(true);
    rd_err_key = "pass";
    CHECK(su(L(A1), L(P1), &w) == UPD_OK && nv_is("wifi", "pass", NULL), "an unreadable leftover home password is erased");
    rd_err_key = NULL;
    wipe_all(); nv_put("wifi", "pass", "stale-home-pw"); auth_start(true);
    nv_fail_at = 1;                     // write 1 - the access-point password; operation 2 - the erase of the leftover
    CHECK(su(L(A1), L(P1), &w) == UPD_E_WRITE && NV_OPS == 2 && nv_is("espcfg", "admin_pass", NULL) && flash_held == 0, "the erase of the leftover home password fails: WRITE, no commit");
    power_on();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "… NEVER SET UP");
}
// The module started NEVER SET UP on an empty storage; what the storage holds now was written since then.
static void s_like_never(void) { struct nv save[NV_MAX]; memcpy(save, NV, sizeof(NV)); memset(NV, 0, sizeof(NV)); auth_start(true); memcpy(NV, save, sizeof(NV)); ops_reset(); }

// Return 2 of A2: what happens between a write and the restart, and a key that cannot be read.
static void r2_between(void)
{
    enum auth_why w;
    SC("R2: the pure decision — no storage is LOCKED whatever the keys say");
    CHECK(auth_state_decide(false, A1, NULL, NULL) == AUTH_LOCKED && auth_state_decide(false, NULL, "yes", NULL) == AUTH_LOCKED &&
          auth_state_decide(false, A1, NULL, "Home") == AUTH_LOCKED, "decide without storage");
    CHECK(auth_state_decide(true, A1, NULL, NULL) == AUTH_SET_UP && auth_state_decide(true, NULL, NULL, NULL) == AUTH_NEVER_SET_UP &&
          auth_state_decide(true, NULL, NULL, "Home") == AUTH_LOCKED, "decide with storage");

    SC("R2: a deciding key that cannot be read — LOCKED, never NEVER SET UP");
    wipe_all(); rd_err_key = "admin_pass"; auth_start(true);
    CHECK(auth_state_now() == AUTH_LOCKED, "empty storage, admin key unreadable: %s", auth_state_name(auth_state_now()));
    nv_put("espcfg", "admin_pass", A1); auth_start(true);
    CHECK(auth_state_now() == AUTH_LOCKED && !admin_is(A1), "set-up storage, admin key unreadable: %s", auth_state_name(auth_state_now()));
    wipe_all(); rd_err_key = "ssid"; auth_start(true);
    CHECK(auth_state_now() == AUTH_LOCKED, "network name unreadable: %s", auth_state_name(auth_state_now()));
    rd_err_key = NULL; auth_start(true);
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "readable again");

    SC("R2: NEVER SET UP, the processor stored both passwords (op 2, op 4) — the first setup and the change are refused until the restart");
    wipe_all(); auth_start(true);
    CHECK(auth_set_ap_frame(L(P1)) == UPD_OK && auth_set_admin_frame(L(A1)) == UPD_OK, "op 2, op 4");
    ops_reset();
    CHECK(su(L(A2), L(P2), &w) == UPD_E_STATE && NV_OPS == 0 && nv_is("espcfg", "admin_pass", A1), "first setup over a stored admin password");
    CHECK(auth_change(L(A2), NULL, 0, &w) == UPD_E_STATE && NV_OPS == 0, "change in a state that is not SET UP, admin password stored");
    rd_err_key = "admin_pass";
    nv_put("espcfg", "admin_pass", "has space");   // not a valid one — but the key cannot be read
    CHECK(su(L(A2), L(P2), &w) == UPD_E_STATE && NV_OPS == 0, "first setup with an unreadable admin key");
    rd_err_key = NULL;
    CHECK(su(L(A2), L(P2), &w) == UPD_OK && nv_is("espcfg", "admin_pass", A2), "first setup over an invalid stored admin password");
    CHECK(flash_held == 0 && cfg_locked == 0, "locks balanced");

    SC("R2: SET UP, reset by op 5 — no password and no home network is stored before the restart");
    wipe_all(); nv_put("espcfg", "admin_pass", A1); nv_put("espcfg", "ap_pass", P1); nv_put("wifi", "ssid", "Home"); auth_start(true);
    CHECK(auth_reset() == UPD_OK && auth_state_now() == AUTH_SET_UP, "op 5");
    ops_reset();
    CHECK(auth_change(L(A2), NULL, 0, &w) == UPD_E_STATE && auth_change(NULL, 0, L(P2), &w) == UPD_E_STATE, "change after the reset");
    CHECK(auth_set_admin_frame(L(A2)) == UPD_E_STATE, "op 4 without an access-point password after the reset");
    CHECK(f11(CFG_OP_SET_HOME, "Home", "homepass1") == UPD_E_STATE, "op 1 after the reset");
    CHECK(NV_OPS == 0, "nothing written after the reset (%d)", NV_OPS);
    CHECK(auth_set_ap_frame(L(P2)) == UPD_OK && auth_set_admin_frame(L(A2)) == UPD_OK, "op 2 then op 4 after the reset: a full setup by wire");
    power_on();
    CHECK(auth_state_now() == AUTH_SET_UP && admin_is(A2), "after the restart");
}

static void no_passwords_in_log(void)
{
    SC("no password in the log of any scenario above");
    const char *pw[] = {A1, A2, P1, P2, HOMEPW, "Wp#home-PASS-77", "SamePass#1", SEC_AP, SEC_ADMIN, AUTH_SETUP_PASS, "otherpass1", "Stale#ap-pass-0"};
    for (size_t i = 0; i < sizeof(pw) / sizeof(*pw); i++) CHECK(!strstr(LOG, pw[i]), "password %zu is in the log", i);
    CHECK(LOGN + 256 < sizeof(LOG), "the log buffer did not overflow (%zu)", LOGN);
    CHECK(LOGN > 1000 && strstr(LOG, "setup state: set_up") && strstr(LOG, "first setup: saved"), "the log was written");
}

int main(void)
{
    m1_state();
    m2_rules();
    m3_cuts();
    m6_migration();
    r2_between();
    n_state();
    n_setup();
    no_passwords_in_log();
    printf("%s AUTH: scenarios %d, checks %d, failures %d\n", fails ? "FAIL" : "OK", scen, checks, fails);
    return fails != 0;
}
