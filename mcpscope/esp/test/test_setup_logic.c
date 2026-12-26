// First setup of the module, plain logic (main/setup_logic.c, the real file): list of networks in reach as bounded JSON, pacing of
// the search, stay-awake window, reason of a failed join, Host / Origin check, first line of port 5350 without a login.
// Run: test/run_tests.sh.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "setup_logic.h"
#include "auth_logic.h"

// auth_logic.c is linked for auth_text_ok(); its storage operations are not used here - the port layer goes nowhere.
#include "cfg_logic.h"
bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len) { (void)ns; (void)key; (void)len; buf[0] = 0; return false; }
int  cfg_port_read(const char *ns, const char *key, char *buf, size_t len) { (void)ns; (void)key; (void)len; buf[0] = 0; return CFG_RD_ABSENT; }
int  cfg_port_set(const char *ns, const char *key, const char *val) { (void)ns; (void)key; (void)val; return 1; }
int  cfg_port_erase(const char *ns, const char *key) { (void)ns; (void)key; return 1; }
int  cfg_port_nvs_format(void) { return 1; }
bool cfg_port_lock(void) { return false; }
void cfg_port_unlock(void) {}
void cfg_port_flash_give(void) {}
void cfg_port_log(const char *fmt, ...) { (void)fmt; }
int  cfg_guard(void) { return 1; }

static int fails, checks, scen;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define SC(name) do { scen++; printf("%s\n", name); } while (0)
#define S 1000000LL
#define U(s) (const uint8_t *)(s), strlen(s)

static void add(struct setup_list *l, const char *s, int rssi, bool lock) { setup_list_add(l, (const uint8_t *)s, strlen(s), rssi, lock); }

static void scan_list(void)
{
    static char js[SETUP_SCAN_JSON];
    struct setup_list l = {0};
    SC("list: one entry per name, the strongest; hidden and odd names are counted, not listed");
    add(&l, "Home", -70, true); add(&l, "Cafe", -50, false); add(&l, "Home", -60, true); add(&l, "Home", -80, false);
    setup_list_add(&l, (const uint8_t *)"", 0, -40, true);
    setup_list_add(&l, (const uint8_t *)"\0\0\0\0", 4, -41, true);            // a hidden network as some access points send it
    setup_list_add(&l, (const uint8_t *)"bad\x80", 4, -42, true);            // not UTF-8
    setup_list_add(&l, (const uint8_t *)"new\nline", 8, -43, true);          // a control character
    setup_list_add(&l, (const uint8_t *)"012345678901234567890123456789012", 33, -44, true);   // longer than a name can be
    CHECK(l.n == 2 && l.hidden == 2 && l.odd == 3, "n %d hidden %d odd %d", l.n, l.hidden, l.odd);
    int n = setup_list_json(js, sizeof(js), &l, "done", 3);
    CHECK(n == (int)strlen(js) && !strcmp(js, "{\"state\":\"done\",\"age_s\":3,\"hidden\":2,\"odd\":3,\"nets\":["
          "{\"ssid\":\"Cafe\",\"rssi\":-50,\"lock\":false},{\"ssid\":\"Home\",\"rssi\":-60,\"lock\":true}]}"), "%s", js);

    SC("list: names are foreign text — quotes and backslashes are escaped, markup is passed as text, UTF-8 is kept");
    memset(&l, 0, sizeof(l));
    add(&l, "a\"b\\c", -30, true); add(&l, "<img src=x onerror=alert(1)>", -31, false); add(&l, "caf\xC3\xA9 \xF0\x9F\x98\x80", -32, true);
    add(&l, "\",\"rssi\":0,\"x\":\"", -33, true);
    n = setup_list_json(js, sizeof(js), &l, "done", 0);
    CHECK(n > 0 && strstr(js, "{\"ssid\":\"a\\\"b\\\\c\",\"rssi\":-30,\"lock\":true}") && strstr(js, "\"ssid\":\"<img src=x onerror=alert(1)>\"") &&
          strstr(js, "\"ssid\":\"caf\xC3\xA9 \xF0\x9F\x98\x80\"") && strstr(js, "{\"ssid\":\"\\\",\\\"rssi\\\":0,\\\"x\\\":\\\"\",\"rssi\":-33,"), "%s", js);
    int q = 0;                                               // every quote inside a name is escaped: the unescaped ones come in pairs per entry
    for (const char *c = js; *c; c++) { if (*c == '\\') { c++; continue; } if (*c == '"') q++; }
    CHECK(q == 12 + 4 * 8, "unescaped quotes %d", q);

    SC("list: bounded — 16 entries, the weakest gives way; the longest possible reply fits the buffer");
    memset(&l, 0, sizeof(l));
    char nm[40];
    for (int i = 0; i < 40; i++) {                           // 32 bytes, every one needing an escape
        memset(nm, '"', 32); nm[32] = 0; nm[0] = (char)('A' + i % 26); nm[1] = (char)('a' + i / 26);
        add(&l, nm, -100 + i, true);
    }
    CHECK(l.n == SETUP_SCAN_MAX, "n %d", l.n);
    int weakest = 0;
    for (int i = 0; i < l.n; i++) if (l.net[i].rssi < weakest) weakest = l.net[i].rssi;
    CHECK(weakest == -100 + 40 - SETUP_SCAN_MAX, "the 16 strongest are kept (weakest %d)", weakest);
    add(&l, "weak", -120, true);
    weakest = 0;
    for (int i = 0; i < l.n; i++) if (l.net[i].rssi < weakest) weakest = l.net[i].rssi;
    CHECK(l.n == SETUP_SCAN_MAX && weakest == -100 + 40 - SETUP_SCAN_MAX, "a weaker network does not push a stronger one out (weakest %d)", weakest);
    for (int i = 0; i < l.n; i++) { l.net[i].rssi = -127; l.net[i].lock = false; }
    l.hidden = l.odd = 255;
    n = setup_list_json(js, sizeof(js), &l, "scanning", 2147483647);
    CHECK(n > 0 && n < SETUP_SCAN_JSON - 200 && js[n - 1] == '}' && js[n] == 0, "longest reply %d of %d", n, SETUP_SCAN_JSON);
    CHECK(setup_list_json(js, 200, &l, "done", 0) == -1 && setup_list_json(js, (size_t)n, &l, "scanning", 2147483647) == -1 &&
          setup_list_json(js, 40, &l, "done", 0) == -1, "a buffer too small: refused, not cut");
    for (size_t sz = 60; sz < 400; sz += 17) {              // a buffer of exactly this size: nothing is written past it
        char *small = malloc(sz);
        CHECK(setup_list_json(small, sz, &l, "done", 0) == -1, "buffer of %zu", sz);
        free(small);
    }
    memset(&l, 0, sizeof(l));
    CHECK(setup_list_json(js, sizeof(js), &l, "done", -1) > 0 && !strcmp(js, "{\"state\":\"done\",\"age_s\":-1,\"hidden\":0,\"odd\":0,\"nets\":[]}"), "empty: %s", js);
    add(&l, "x", 20, true); add(&l, "y", -200, true);
    CHECK(l.net[0].rssi == 0 && l.net[1].rssi == -127, "signal clamped to -127…0");
    l.n = 99;
    CHECK(setup_list_json(js, sizeof(js), &l, "done", 0) > 0, "a count out of range does not read past the list");
}

static void scan_pace(void)
{
    struct setup_scan s = {0};
    SC("search: one at a time, not more often than every 5 s, not during a protected operation, 15 s at most");
    CHECK(setup_scan_decide(&s, 10 * S, false) == SETUP_SC_START, "the first request starts a search");
    CHECK(setup_scan_decide(&s, 10 * S, true) == SETUP_SC_BUSY, "… unless a protected operation is in progress");
    s.running = true; s.start_us = 10 * S;
    CHECK(setup_scan_decide(&s, 11 * S, false) == SETUP_SC_RUNNING && setup_scan_decide(&s, 11 * S, true) == SETUP_SC_RUNNING, "running: no second one");
    CHECK(!setup_scan_overdue(&s, 25 * S) && setup_scan_overdue(&s, 25 * S + 1), "limit: 15 s");
    s.running = false; s.have = true; s.end_us = 16 * S;
    CHECK(!setup_scan_overdue(&s, 99 * S), "a search that ended is not overdue");
    CHECK(setup_scan_decide(&s, 16 * S, false) == SETUP_SC_RECENT && setup_scan_decide(&s, 21 * S - 1, false) == SETUP_SC_RECENT, "4.999 s after the end: the list as it is");
    CHECK(setup_scan_decide(&s, 21 * S, false) == SETUP_SC_START, "5 s after the end: a new search");
    CHECK(setup_scan_decide(&s, 16 * S, true) == SETUP_SC_BUSY && setup_scan_decide(&s, 30 * S, true) == SETUP_SC_BUSY, "busy wins over the pause");
    s.have = false;
    CHECK(setup_scan_decide(&s, 17 * S, false) == SETUP_SC_RECENT, "the pause holds after a search that was stopped or refused (no list)");
    CHECK(SETUP_SCAN_GAP_S == 5 && SETUP_SCAN_LIMIT_S == 15 && SETUP_SCAN_MAX == 16 && SETUP_SCAN_HOME_MS >= 30 && SETUP_SCAN_HOME_MS <= 150 &&
          SETUP_SCAN_CHAN_MS <= 1500, "the numbers of the specification; the driver's limits (esp_wifi.h)");
}

static void stay(void)
{
    SC("stay awake: a client on the access point moves the moment by 60 s, only in the window, never past 30 min from the start");
    CHECK(setup_stay_until(600 * S, 100 * S, 0, true) == 600 * S && setup_stay_until(120 * S, 100 * S, 0, true) == 120 * S, "no client: unchanged");
    CHECK(setup_stay_until(600 * S, 100 * S, 1, false) == 600 * S && setup_stay_until(0, 100 * S, 2, false) == 0, "outside the window: unchanged");
    CHECK(setup_stay_until(120 * S, 100 * S, 1, true) == 160 * S, "client: now + 60 s");
    CHECK(setup_stay_until(600 * S, 100 * S, 1, true) == 600 * S, "never earlier than it was (the start margin, /api/stay)");
    CHECK(setup_stay_until(120 * S, 1739 * S, 1, true) == 1799 * S && setup_stay_until(120 * S, 1740 * S, 1, true) == 1800 * S, "up to the limit");
    CHECK(setup_stay_until(120 * S, 1741 * S, 2, true) == 1800 * S && setup_stay_until(1800 * S, 5000 * S, 1, true) == 1800 * S, "the limit: 30 min from the start");
    CHECK(setup_stay_until(7200 * S, 5000 * S, 1, true) == 7200 * S, "a later moment set by /api/stay is not cut");
    int64_t t = 600 * S;                                     // a client that never leaves: the module is free to sleep after 30 min
    for (int64_t now = 2 * S; now < 4000 * S; now += 2 * S) t = setup_stay_until(t, now, 1, true);
    CHECK(t == 1800 * S, "a client that stays for ever: %lld s", (long long)(t / S));
    CHECK(setup_stay_until(600 * S, 100 * S, -1, true) == 600 * S, "a negative count is no client");
    CHECK(SETUP_GRACE_S == 600 && SETUP_HOLD_S == 60 && SETUP_AWAKE_MAX_S == 1800 && SETUP_GRACE_S < SETUP_AWAKE_MAX_S, "the numbers of the specification");
}

static void why(void)
{
    SC("why the home network was not joined");
    CHECK(!strcmp(setup_sta_why(0), ""), "nothing");
    CHECK(!strcmp(setup_sta_why(201), "not_found") && !strcmp(setup_sta_why(210), "not_found") && !strcmp(setup_sta_why(211), "not_found") &&
          !strcmp(setup_sta_why(212), "not_found"), "NO_AP_FOUND and its variants");
    CHECK(!strcmp(setup_sta_why(15), "password") && !strcmp(setup_sta_why(204), "password"), "the two handshake timeouts");
    CHECK(!strcmp(setup_sta_why(202), "refused") && !strcmp(setup_sta_why(203), "refused"), "AUTH_FAIL, ASSOC_FAIL");
    CHECK(!strcmp(setup_sta_why(2), "other") && !strcmp(setup_sta_why(200), "other") && !strcmp(setup_sta_why(205), "other") &&
          !strcmp(setup_sta_why(8), "other") && !strcmp(setup_sta_why(-1), "other") && !strcmp(setup_sta_why(14), "other") && !strcmp(setup_sta_why(16), "other"), "everything else");
}

#define OWN "dpos-esp-3f9a"
static void local(void)
{
    const uint32_t ip[2] = {0x0A01A8C0, 0x0104A8C0};         // 192.168.1.10, 192.168.4.1 (lwIP order)
    const uint32_t ap_only[2] = {0, 0x0104A8C0};
    SC("Host: the module's own names and addresses, with or without a port; nothing else");
    static const char *good[] = {"dpos-esp-3f9a.local", "dpos-esp-3f9a", "DPOS-ESP-3F9A.local:80", "dpos-esp-2.local", "dpos-esp-17.local:80", "dpos-esp-3", "dpos-esp.lan", "dpos-esp.home", "dpos-esp.internal",
                                 "dpos-esp.localdomain", "dpos-esp.home.arpa", "DPOS-ESP.LAN:8080", "192.168.1.10", "192.168.4.1", "192.168.4.1:80", "192.168.1.10:8080", "dpos-esp", "dpos-esp.local", "DPOS-ESP.Local",
                                 "dpos-esp.local:80", "dpos-esp:65535"};
    static const char *bad[] = {"dpos-esp-3f9b.local", "dpos-esp-3f9a.lan", "dpos-esp-3f9a.evil.example", "dpos-esp-3f9ax.local", "dpos-esp-3f9a.localx", "dpos-esp-3f.local",
                                "dpos-esp-.local", "dpos-esp-x.local", "dpos-esp-2x.local", "dpos-esp-2.lan", "dpos-esp-2.home.arpa", "dpos-esp.fritz.box",
                                "dpos-esp.lan.evil.example", "dpos-esp.lanx", "dpos-esp.arpa", "dpos-esp-2.evil.example", "dpos-esp2.local", "dpos-esp--2.local",
                                "dpos-esp.box", "dpos-espx", "", "evil.example", "dpos-esp.evil.example", "dpos-esp.local.evil.example", "dpos-esp.com", "xdpos-esp.local", "dpos-esp.locals",
                                "192.168.4.10", "192.168.4.1.evil.example", "192.168.4.1:", ":80", "192.168.4.1:123456", "192.168.4.1:8a", "192.168.4.1 ",
                                " 192.168.4.1", "192.168.4.1/", "192.168.4.1@evil.example", "evil.example@192.168.4.1", "0.0.0.0", "1.4.168.192", "localhost",
                                "[::1]", "dpos-esp.local.", "192.168.4.1:80:80", "192.168.1.100", "192.168.1.1", "dpos-esp\tx",
                                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"};
    for (size_t i = 0; i < sizeof(good) / sizeof(*good); i++) CHECK(setup_host_ok(good[i], ip, 2, OWN), "good host %zu: %s", i, good[i]);
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) CHECK(!setup_host_ok(bad[i], ip, 2, OWN), "bad host %zu: %s", i, bad[i]);
    CHECK(setup_host_ok(NULL, ip, 2, OWN), "no Host header: a tool, not a browser");
    CHECK(!setup_host_ok("192.168.1.10", ap_only, 2, OWN) && setup_host_ok("192.168.4.1", ap_only, 2, OWN) && !setup_host_ok("0.0.0.0", ap_only, 2, OWN),
          "an interface without an address accepts nothing; 0.0.0.0 is no address");
    CHECK(!setup_host_ok("192.168.4.1", ip, 0, OWN) && setup_host_ok("dpos-esp.local", ip, 0, OWN), "no addresses: names only");

    CHECK(!setup_host_ok("dpos-esp-3f9a.local", ip, 2, NULL) && !setup_host_ok("dpos-esp-3f9a.local", ip, 2, "") && setup_host_ok("dpos-esp.local", ip, 2, NULL) &&
          !setup_host_ok("x", ip, 2, "") && !setup_host_ok(".local", ip, 2, ""), "without an own name only the common names");
    CHECK(setup_origin_ok("http://dpos-esp-3f9a.local", ip, 2, OWN) && !setup_origin_ok("http://dpos-esp-3f9b.local", ip, 2, OWN), "origin: the own name");

    SC("Origin: absent, or the module itself; any other site, \"null\", https and a path are refused");
    CHECK(setup_origin_ok(NULL, ip, 2, OWN), "no Origin header: PC programs, same-origin GET");
    CHECK(setup_origin_ok("http://192.168.4.1", ip, 2, OWN) && setup_origin_ok("http://dpos-esp.local", ip, 2, OWN) && setup_origin_ok("http://192.168.1.10:80", ip, 2, OWN), "the module's own page");
    static const char *ob[] = {"null", "", "http://", "http://evil.example", "https://192.168.4.1", "http://192.168.4.1/", "http://192.168.4.1/x", "192.168.4.1",
                               "http://dpos-esp.evil.example", "file://", "HTTP://192.168.4.1x", "http://192.168.4.1 http://evil.example", "ftp://192.168.4.1"};
    for (size_t i = 0; i < sizeof(ob) / sizeof(*ob); i++) CHECK(!setup_origin_ok(ob[i], ip, 2, OWN), "bad origin %zu: %s", i, ob[i]);

    SC("port 5350 without a login: a DPOSAUTH line with any password or none; never a request line of a browser");
#define LN(s) (s), strlen(s)
    CHECK(setup_open_line_ok(LN("DPOSAUTH")) && setup_open_line_ok(LN("DPOSAUTH ")) && setup_open_line_ok(LN("DPOSAUTH x")) &&
          setup_open_line_ok(LN("DPOSAUTH any-old-password!~")), "DPOSAUTH lines of the PC tools");
    CHECK(setup_open_line_ok(LN("DPOSAUTH 012345678901234567890123456789012345678901234567890123456789012")) &&
          !setup_open_line_ok(LN("DPOSAUTH 0123456789012345678901234567890123456789012345678901234567890123")), "63 characters at most");
    CHECK(!setup_open_line_ok(LN("DPOSAUTH / HTTP/1.1")) && !setup_open_line_ok(LN("DPOSAUTH / HTTP/1.1\r")) && !setup_open_line_ok(LN("GET / HTTP/1.1")) &&
          !setup_open_line_ok(LN("POST /api/reset HTTP/1.1")) && !setup_open_line_ok(LN("OPTIONS / HTTP/1.1")), "request lines of a browser (two spaces) - refused");
    CHECK(setup_open_line_ok(LN("DPOSAUTH /x")), "one token after DPOSAUTH is a password");
    CHECK(!setup_open_line_ok(LN("")) && !setup_open_line_ok(LN("DPOSAUT")) && !setup_open_line_ok(LN("dposauth x")) && !setup_open_line_ok(LN("DPOSAUTHx")) &&
          !setup_open_line_ok(LN("DPOSAUTH\tx")) && !setup_open_line_ok(LN("DPOSAUTH x\r")) && !setup_open_line_ok(LN("DPOSAUTH  x")) &&
          !setup_open_line_ok(LN("DPOSAUTH x y")) && !setup_open_line_ok("DPOSAUTH x\0y", 12) && !setup_open_line_ok(LN("DPOSAUTH \x7F")) &&
          !setup_open_line_ok(LN("XDPOSAUTH x")) && !setup_open_line_ok(LN("DPOSAUTH \x80")), "anything else - refused");
}

static void login(void)
{
    char out[AUTH_PASS_BUF];
    SC("Basic header: the password after the first colon, whatever the user name; anything else - no password");
#define BP(h, want) do { int n_ = setup_basic_pass(h, out, sizeof(out)); CHECK(n_ == (int)strlen(want) && !strcmp(out, want), "%s -> %d '%s'", h, n_, out); } while (0)
#define BN(h) CHECK(setup_basic_pass(h, out, sizeof(out)) == -1 && !out[0], "%s accepted", h ? h : "(null)")
    BP("Basic YWRtaW46cGFzcw==", "pass");                    // admin:pass
    BP("Basic cm9vdDpwYXNz", "pass");                        // root:pass
    BP("Basic OnBhc3M=", "pass");                            // :pass
    BP("Basic OnBhc3M", "pass");                             // the same without padding
    BP("Basic YWRtaW46", "");                                // admin:  (an empty password - compared and refused by the caller)
    BP("Basic YTpiOmM=", "b:c");                             // a:b:c - the password may hold a colon
    BP("Basic YWRtaW46cA==", "p");                           // admin:p
    BP("Basic YWRtaW46fiEvKys/", "~!/++?");                  // + and / in the base64 text
    BP("Basic YWRtaW46MDEyMzQ1Njc4OTAxMjM0NTY3ODkwMTIzNDU2Nzg5MDEyMzQ1Njc4OTAxMjM0NTY3ODkwMTIzNDU2Nzg5MDEy", "012345678901234567890123456789012345678901234567890123456789012");   // 63
    BN("Basic YWRtaW46MDEyMzQ1Njc4OTAxMjM0NTY3ODkwMTIzNDU2Nzg5MDEyMzQ1Njc4OTAxMjM0NTY3ODkwMTIzNDU2Nzg5MDEyMw==");   // 64: does not fit
    BN(NULL); BN(""); BN("Basic"); BN("Basic "); BN("basic YWRtaW46cGFzcw=="); BN("Bearer YWRtaW46cGFzcw=="); BN("BasicYWRtaW46cGFzcw==");
    BN("Basic YWRtaW5wYXNz");                                // adminpass - no colon
    BN("Basic YWRt aW46cGFzcw=="); BN("Basic YWRtaW46cGFzcw=!"); BN("Basic YWRtaW46cGFzcw==="); BN("Basic YWRtaW46cGFzcw="); BN("Basic Y"); BN("Basic =YWRtaW46cGFzcw");
    BN("Basic YWRtaW46cGFzcw==\r"); BN("Basic *WRtaW46cGFzcw==");
    { char big[400]; memset(big, 'A', sizeof(big)); memcpy(big, "Basic ", 6); big[399] = 0; const char *bp = big; BN(bp); big[398] = 0; BN(bp); big[6 + 392] = 0; BN(bp); big[6 + 192] = 0; BN(bp); big[6 + 191] = 0; BN(bp); big[6 + 188] = 0;
      CHECK(setup_basic_pass(big, out, sizeof(out)) == -1, "188 characters without a colon"); }
    { char small[4]; CHECK(setup_basic_pass("Basic YWRtaW46cGFzcw==", small, sizeof(small)) == -1 && setup_basic_pass("Basic YWRtaW46cGFz", small, sizeof(small)) == 3, "the output buffer is not overrun"); }

    SC("sessions: 4 at most, the oldest gives way; found only by the whole token; log out; all closed at once");
    struct setup_sess t[SETUP_SESS_N] = {0};
    char hex[6][2 * SETUP_TOKEN_LEN + 1];
    uint8_t tok[SETUP_TOKEN_LEN];
    for (int i = 0; i < 4; i++) { memset(tok, 0x10 + i, sizeof(tok)); tok[0] = 0xAB; tok[15] = (uint8_t)i; setup_sess_new(t, tok, hex[i]); }
    CHECK(!strcmp(hex[0], "ab101010101010101010101010101000") && strlen(hex[3]) == 32, "the cookie value is the token in hexadecimal: %s", hex[0]);
    for (int i = 0; i < 4; i++) CHECK(setup_sess_ok(t, hex[i], 32), "session %d", i);
    CHECK(!setup_sess_ok(t, hex[0], 31) && !setup_sess_ok(t, hex[0], 33) && !setup_sess_ok(t, NULL, 32) && !setup_sess_ok(t, "", 0) &&
          !setup_sess_ok(t, "ab101010101010101010101010101001", 32) && !setup_sess_ok(t, "bb101010101010101010101010101000", 32) &&
          !setup_sess_ok(t, "AB101010101010101010101010101000", 32) && !setup_sess_ok(t, "00000000000000000000000000000000", 32), "a part, another or an upper-case token");
    memset(tok, 0x77, sizeof(tok)); setup_sess_new(t, tok, hex[4]);
    CHECK(!setup_sess_ok(t, hex[0], 32) && setup_sess_ok(t, hex[1], 32) && setup_sess_ok(t, hex[2], 32) && setup_sess_ok(t, hex[3], 32) && setup_sess_ok(t, hex[4], 32), "the fifth pushes the first out");
    CHECK(setup_sess_drop(t, hex[2], 32) && !setup_sess_ok(t, hex[2], 32) && !setup_sess_drop(t, hex[2], 32) && setup_sess_ok(t, hex[3], 32), "log out closes one");
    CHECK(!setup_sess_ok(t, "00000000000000000000000000000000", 32), "the freed place does not answer to a zero token");
    memset(tok, 0x55, sizeof(tok)); setup_sess_new(t, tok, hex[5]);
    CHECK(setup_sess_ok(t, hex[1], 32) && setup_sess_ok(t, hex[3], 32) && setup_sess_ok(t, hex[4], 32) && setup_sess_ok(t, hex[5], 32), "a new one takes the free place, nobody is pushed out");
    memset(tok, 0x66, sizeof(tok)); setup_sess_new(t, tok, hex[0]);
    CHECK(!setup_sess_ok(t, hex[1], 32) && setup_sess_ok(t, hex[3], 32) && setup_sess_ok(t, hex[5], 32), "then the oldest again");
    setup_sess_clear(t);
    for (int i = 0; i < 6; i++) CHECK(!setup_sess_ok(t, hex[i], 32), "session %d after all were closed", i);
    CHECK(!setup_sess_ok(t, "00000000000000000000000000000000", 32), "an empty table has no session of zeros");

    SC("cookie header: the value of our cookie among others");
    char v[40];
    CHECK(setup_cookie_get("dpos_s=abc", "dpos_s", 0, v, sizeof(v)) == 3 && !strcmp(v, "abc"), "alone");
    CHECK(setup_cookie_get("a=1; dpos_s=abc; b=2", "dpos_s", 0, v, sizeof(v)) == 3 && !strcmp(v, "abc"), "in the middle");
    CHECK(setup_cookie_get("a=1;dpos_s=xyz", "dpos_s", 0, v, sizeof(v)) == 3 && !strcmp(v, "xyz"), "no space after the semicolon");
    CHECK(setup_cookie_get("xdpos_s=abc", "dpos_s", 0, v, sizeof(v)) == -1 && setup_cookie_get("dpos_sx=abc", "dpos_s", 0, v, sizeof(v)) == -1 &&
          setup_cookie_get("a=dpos_s=abc", "dpos_s", 0, v, sizeof(v)) == -1 && setup_cookie_get("dpos_s", "dpos_s", 0, v, sizeof(v)) == -1 &&
          setup_cookie_get("", "dpos_s", 0, v, sizeof(v)) == -1 && setup_cookie_get(NULL, "dpos_s", 0, v, sizeof(v)) == -1, "other names");
    CHECK(setup_cookie_get("dpos_s=", "dpos_s", 0, v, sizeof(v)) == 0, "an empty value");
    CHECK(setup_cookie_get("dpos_s=0123456789012345678901234567890123456789", "dpos_s", 0, v, sizeof(v)) == 0 && !v[0] &&
          setup_cookie_get("dpos_s=012345678901234567890123456789012345678", "dpos_s", 0, v, sizeof(v)) == 39, "a value that does not fit");

    CHECK(setup_cookie_get("dpos_s=a; x=1; dpos_s=bb;dpos_s=ccc", "dpos_s", 0, v, sizeof(v)) == 1 && setup_cookie_get("dpos_s=a; x=1; dpos_s=bb;dpos_s=ccc", "dpos_s", 1, v, sizeof(v)) == 2 &&
          !strcmp(v, "bb") && setup_cookie_get("dpos_s=a; x=1; dpos_s=bb;dpos_s=ccc", "dpos_s", 2, v, sizeof(v)) == 3 && !strcmp(v, "ccc") &&
          setup_cookie_get("dpos_s=a; x=1; dpos_s=bb;dpos_s=ccc", "dpos_s", 3, v, sizeof(v)) == -1, "several cookies of our name, one by one");
    {
        struct setup_sess s2[SETUP_SESS_N] = {0};
        char h1[33], h2[33], got[33], hdr[700];
        uint8_t k[SETUP_TOKEN_LEN];
        memset(k, 0x21, sizeof(k)); setup_sess_new(s2, k, h1);
        memset(k, 0x43, sizeof(k)); setup_sess_new(s2, k, h2);
        snprintf(hdr, sizeof(hdr), "dpos_s=00000000000000000000000000000000; other=1; dpos_s=tooshort; dpos_s=%s0123456789; dpos_s=%s; dpos_s=%s", h1, h2, h1);
        CHECK(setup_cookie_sess(s2, hdr, got) && !strcmp(got, h2), "the session among stale cookies of the same name: %s", got);
        CHECK(!setup_cookie_sess(s2, "dpos_s=00000000000000000000000000000000; dpos_s=", got) && !got[0] && !setup_cookie_sess(s2, "", got) && !setup_cookie_sess(s2, NULL, got), "no session among them");
        snprintf(hdr, sizeof(hdr), "dpos_s=; dpos_s=; dpos_s=; dpos_s=%s", h1);
        CHECK(setup_cookie_sess(s2, hdr, got) && SETUP_COOKIE_TRIES == 4, "the session as the fourth cookie of our name");
        snprintf(hdr, sizeof(hdr), "dpos_s=; dpos_s=; dpos_s=; dpos_s=; dpos_s=%s", h1);
        CHECK(!setup_cookie_sess(s2, hdr, got) && !got[0], "the fifth cookie of our name is not looked at");
        char longh[700] = "x=";
        memset(longh + 2, 'y', 500); snprintf(longh + 502, sizeof(longh) - 502, "; dpos_s=%s", h1);
        CHECK(setup_cookie_sess(s2, longh, got) && !strcmp(got, h1) && strlen(longh) < SETUP_COOKIE_HDR && strlen(longh) > 500, "a session behind 500 bytes of other cookies");
        // a change of the password from a session keeps that one and closes the others
        setup_sess_keep(s2, h2, 32);
        CHECK(setup_sess_ok(s2, h2, 32) && !setup_sess_ok(s2, h1, 32), "keep one: the others are closed");
        memset(k, 0x21, sizeof(k)); setup_sess_new(s2, k, h1);
        setup_sess_keep(s2, "00000000000000000000000000000000", 32);
        CHECK(!setup_sess_ok(s2, h2, 32) && !setup_sess_ok(s2, h1, 32), "keep a token that is no session: all are closed");
        setup_sess_new(s2, k, h1); setup_sess_keep(s2, NULL, 0);
        CHECK(!setup_sess_ok(s2, h1, 32), "keep none: all are closed");
    }

    SC("guessing: after a wrong password nothing is judged for 1 s");
    CHECK(setup_login_may(0, 5 * S) && !setup_login_may(5 * S, 5 * S) && !setup_login_may(5 * S, 6 * S - 1) && setup_login_may(5 * S, 6 * S) && SETUP_LOGIN_PAUSE_MS == 1000 &&
          SETUP_SESS_N == 4 && SETUP_TOKEN_LEN == 16, "the pause and the numbers");
}

int main(void)
{
    scan_list();
    scan_pace();
    stay();
    why();
    local();
    login();
    printf("%s SETUP: scenarios %d, checks %d, failures %d\n", fails ? "FAIL" : "OK", scen, checks, fails);
    return fails != 0;
}
