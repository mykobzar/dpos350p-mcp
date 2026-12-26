// First setup of the module: plain logic, rules in setup_logic.h. No IDF and no pins.
#include <string.h>
#include <stdio.h>
#include "setup_logic.h"
#include "auth_logic.h"

#define SETUP_US(s) ((int64_t)(s) * 1000000LL)

void setup_list_add(struct setup_list *l, const void *name, size_t len, int rssi, bool lock)
{
    const unsigned char *ssid = name;
    if (rssi < -127) rssi = -127;
    if (rssi > 0) rssi = 0;
    if (len == 0 || ssid[0] == 0) { l->hidden++; return; }
    if (len > 32 || !auth_text_ok(ssid, len)) { l->odd++; return; }
    int at = -1;
    for (int i = 0; i < l->n; i++)
        if (l->net[i].len == len && !memcmp(l->net[i].ssid, ssid, len)) {
            if (rssi <= l->net[i].rssi) return;              // the same name, weaker: one entry per name
            at = i;
            break;
        }
    if (at < 0 && l->n < SETUP_SCAN_MAX) at = l->n++;
    if (at < 0) {                                            // full: the weakest entry gives way to a stronger network
        at = 0;
        for (int i = 1; i < l->n; i++) if (l->net[i].rssi < l->net[at].rssi) at = i;
        if (rssi <= l->net[at].rssi) return;
    }
    memset(&l->net[at], 0, sizeof(l->net[at]));
    memcpy(l->net[at].ssid, ssid, len);
    l->net[at].len = (uint8_t)len;
    l->net[at].rssi = (int8_t)rssi;
    l->net[at].lock = lock;
}

int setup_list_json(char *buf, size_t n, const struct setup_list *l, const char *state, int age_s)
{
    uint8_t ord[SETUP_SCAN_MAX];
    const int cnt = l->n < 0 ? 0 : l->n > SETUP_SCAN_MAX ? SETUP_SCAN_MAX : l->n;
    for (int i = 0; i < cnt; i++) {                          // insertion sort by signal, strongest first
        int j = i;
        for (; j > 0 && l->net[ord[j - 1]].rssi < l->net[i].rssi; j--) ord[j] = ord[j - 1];
        ord[j] = (uint8_t)i;
    }
    int w = snprintf(buf, n, "{\"state\":\"%s\",\"age_s\":%d,\"hidden\":%d,\"odd\":%d,\"nets\":[", state, age_s, l->hidden, l->odd);
    if (w < 0 || (size_t)w >= n) return -1;
    for (int i = 0; i < cnt; i++) {
        const struct setup_net *t = &l->net[ord[i]];
        char name[2 * 32 + 1];
        size_t k = 0;
        for (size_t c = 0; c < t->len; c++) {                // the name is text already (setup_list_add); escape what JSON needs
            if (t->ssid[c] == '"' || t->ssid[c] == '\\') name[k++] = '\\';
            name[k++] = t->ssid[c];
        }
        name[k] = 0;
        const int r = snprintf(buf + w, n - w, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"lock\":%s}", i ? "," : "", name, t->rssi,
                               t->lock ? "true" : "false");
        if (r < 0 || (size_t)r >= n - w) return -1;
        w += r;
    }
    if ((size_t)w + 3 > n) return -1;
    buf[w++] = ']'; buf[w++] = '}'; buf[w] = 0;
    return w;
}

int setup_scan_decide(const struct setup_scan *s, int64_t now, bool busy)
{
    if (s->running) return SETUP_SC_RUNNING;                 // one search at a time
    if (busy) return SETUP_SC_BUSY;                          // no search during an FPGA load, a module update or an install
    if (s->end_us && now - s->end_us < SETUP_US(SETUP_SCAN_GAP_S)) return SETUP_SC_RECENT;   // end_us: a search ended, was stopped or refused
    return SETUP_SC_START;
}

bool setup_scan_overdue(const struct setup_scan *s, int64_t now)
{
    return s->running && now - s->start_us > SETUP_US(SETUP_SCAN_LIMIT_S);
}

int64_t setup_stay_until(int64_t cur, int64_t now, int clients, bool window)
{
    if (!window || clients <= 0) return cur;
    int64_t t = now + SETUP_US(SETUP_HOLD_S);
    if (t > SETUP_US(SETUP_AWAKE_MAX_S)) t = SETUP_US(SETUP_AWAKE_MAX_S);    // the upper limit: the battery of the instrument
    return t > cur ? t : cur;
}

const char *setup_sta_why(int reason)
{
    switch (reason) {
    case 0:   return "";
    case 201: case 210: case 211: case 212: return "not_found";   // NO_AP_FOUND and its three "found, but…" variants
    case 15:  case 204: return "password";                         // 4WAY_HANDSHAKE_TIMEOUT, HANDSHAKE_TIMEOUT
    case 202: case 203: return "refused";                          // AUTH_FAIL, ASSOC_FAIL
    default:  return "other";
    }
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool setup_host_ok(const char *host, const uint32_t *ip, int nip, const char *own)
{
    char h[72], a[16];
    if (!host) return true;
    size_t n = strlen(host);
    if (n == 0 || n >= sizeof(h)) return false;
    for (size_t i = 0; i < n; i++) h[i] = lower(host[i]);
    h[n] = 0;
    size_t d = n;                                            // optional ":port" - 1 to 5 digits
    while (d > 0 && h[d - 1] >= '0' && h[d - 1] <= '9') d--;
    if (d > 0 && d < n && n - d <= 5 && h[d - 1] == ':') { n = d - 1; h[n] = 0; }
    if (n == 0) return false;
    if (own && own[0]) {                                     // this module's own unique name
        const size_t on = strlen(own);
        if (!strncmp(h, own, on) && (!h[on] || !strcmp(h + on, ".local"))) return true;
    }
    if (!strncmp(h, "dpos-esp", 8)) {
        // dpos-esp, dpos-esp-<number> (mDNS gives the number to a second module on the same network), then nothing, ".local" or one
        // of the suffixes home routers append. A fixed list: any suffix would also admit dpos-esp.<somebody's domain>.
        static const char *const suf[] = {"", ".local", ".lan", ".home", ".internal", ".localdomain", ".home.arpa"};
        size_t k = 8;
        if (h[k] == '-' && h[k + 1] >= '0' && h[k + 1] <= '9') {
            k++;
            while (h[k] >= '0' && h[k] <= '9') k++;
        }
        for (size_t i = 0; i < sizeof(suf) / sizeof(suf[0]); i++)
            if (!strcmp(h + k, suf[i]) && (i < 2 || k == 8)) return true;   // the number only with "" and ".local"
    }
    for (int i = 0; i < nip; i++) {
        if (!ip[i]) continue;
        snprintf(a, sizeof(a), "%u.%u.%u.%u", (unsigned)(ip[i] & 255), (unsigned)(ip[i] >> 8 & 255), (unsigned)(ip[i] >> 16 & 255),
                 (unsigned)(ip[i] >> 24));
        if (!strcmp(h, a)) return true;
    }
    return false;
}

bool setup_origin_ok(const char *origin, const uint32_t *ip, int nip, const char *own)
{
    if (!origin) return true;
    if (strncmp(origin, "http://", 7)) return false;        // "null", https and every other scheme
    return setup_host_ok(origin + 7, ip, nip, own);               // a path or anything else after the host makes it a foreign name
}

bool setup_open_line_ok(const char *line, size_t n)
{
    if (n < 8 || memcmp(line, "DPOSAUTH", 8)) return false;
    if (n == 8) return true;
    if (line[8] != ' ' || n > 9 + AUTH_PASS_MAX) return false;
    for (size_t i = 9; i < n; i++)
        if ((unsigned char)line[i] < 0x21 || (unsigned char)line[i] > 0x7E) return false;
    return true;
}

static int b64v(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

int setup_basic_pass(const char *hdr, char *out, size_t n)
{
    unsigned char raw[(SETUP_BASIC_HDR / 4) * 3 + 3];
    size_t rn = 0, len;
    int r = -1;
    if (n) out[0] = 0;
    if (!hdr || strncmp(hdr, "Basic ", 6)) return -1;
    hdr += 6;
    const size_t full = strlen(hdr);
    len = full;
    while (len && full - len < 3 && hdr[len - 1] == '=') len--;
    // padding: none, or what fills the last group of four - one or two characters
    if (full - len > 2 || len >= SETUP_BASIC_HDR || len % 4 == 1 || (full != len && full % 4)) return -1;
    for (size_t i = 0; i < len; i += 4) {
        int v[4] = {0, 0, 0, 0};
        const size_t k = len - i < 4 ? len - i : 4;
        for (size_t j = 0; j < k; j++) if ((v[j] = b64v(hdr[i + j])) < 0) goto out;
        raw[rn++] = (unsigned char)(v[0] << 2 | v[1] >> 4);
        if (k > 2) raw[rn++] = (unsigned char)(v[1] << 4 | v[2] >> 2);
        if (k > 3) raw[rn++] = (unsigned char)(v[2] << 6 | v[3]);
    }
    for (size_t c = 0; c < rn; c++)
        if (raw[c] == ':') {                                 // the first colon ends the user name, whatever it is
            const size_t pn = rn - c - 1;
            if (pn < n) { memcpy(out, raw + c + 1, pn); out[pn] = 0; r = (int)pn; }
            break;
        }
out:
    auth_wipe(raw, sizeof(raw));
    return r;
}

void setup_sess_new(struct setup_sess *t, const uint8_t tok[SETUP_TOKEN_LEN], char hex[2 * SETUP_TOKEN_LEN + 1])
{
    int at = 0;
    uint32_t top = 0;
    for (int i = 0; i < SETUP_SESS_N; i++) if (t[i].used && t[i].seq > top) top = t[i].seq;
    for (int i = 0; i < SETUP_SESS_N; i++) {                 // a free place, else the oldest session gives way
        if (!t[i].used) { at = i; break; }
        if (t[i].seq < t[at].seq) at = i;
    }
    memcpy(t[at].tok, tok, SETUP_TOKEN_LEN);
    t[at].seq = top + 1;
    t[at].used = true;
    for (int i = 0; i < SETUP_TOKEN_LEN; i++) {
        hex[2 * i] = "0123456789abcdef"[tok[i] >> 4];
        hex[2 * i + 1] = "0123456789abcdef"[tok[i] & 15];
    }
    hex[2 * SETUP_TOKEN_LEN] = 0;
}

// Index of the session with this cookie value, -1 - none. Every session is compared whole, whatever the outcome.
static int sess_find(const struct setup_sess *t, const char *hex, size_t len)
{
    int at = -1;
    if (!hex || len != 2 * SETUP_TOKEN_LEN) return -1;
    for (int i = 0; i < SETUP_SESS_N; i++) {
        unsigned char d = 0;
        for (int k = 0; k < SETUP_TOKEN_LEN; k++) {
            const char a = "0123456789abcdef"[t[i].tok[k] >> 4], b = "0123456789abcdef"[t[i].tok[k] & 15];
            d |= (unsigned char)(a ^ hex[2 * k]) | (unsigned char)(b ^ hex[2 * k + 1]);
        }
        if (t[i].used && d == 0) at = i;
    }
    return at;
}
bool setup_sess_ok(const struct setup_sess *t, const char *hex, size_t len) { return sess_find(t, hex, len) >= 0; }
bool setup_sess_drop(struct setup_sess *t, const char *hex, size_t len)
{
    const int i = sess_find(t, hex, len);
    if (i < 0) return false;
    auth_wipe(&t[i], sizeof(t[i]));
    return true;
}
void setup_sess_clear(struct setup_sess *t) { auth_wipe(t, SETUP_SESS_N * sizeof(*t)); }
void setup_sess_keep(struct setup_sess *t, const char *hex, size_t len)
{
    const int keep = sess_find(t, hex, len);
    for (int i = 0; i < SETUP_SESS_N; i++)
        if (i != keep) auth_wipe(&t[i], sizeof(t[i]));
}

int setup_cookie_get(const char *hdr, const char *name, int k, char *out, size_t n)
{
    const size_t nn = strlen(name);
    if (n) out[0] = 0;
    for (const char *p = hdr; p && *p;) {
        while (*p == ' ') p++;
        const char *end = strchr(p, ';');
        const size_t el = end ? (size_t)(end - p) : strlen(p);
        if (el > nn && !strncmp(p, name, nn) && p[nn] == '=' && k-- == 0) {
            const size_t vl = el - nn - 1;
            if (vl >= n) return 0;                           // does not fit: no value
            memcpy(out, p + nn + 1, vl);
            out[vl] = 0;
            return (int)vl;
        }
        p = end ? end + 1 : NULL;
    }
    return -1;
}

bool setup_cookie_sess(const struct setup_sess *t, const char *hdr, char *out)
{
    char v[2 * SETUP_TOKEN_LEN + 1];
    bool ok = false;
    out[0] = 0;
    for (int k = 0; !ok && k < SETUP_COOKIE_TRIES; k++) {
        const int n = setup_cookie_get(hdr, SETUP_COOKIE, k, v, sizeof(v));
        if (n < 0) break;
        if (n > 0 && setup_sess_ok(t, v, (size_t)n)) { memcpy(out, v, sizeof(v)); ok = true; }
    }
    auth_wipe(v, sizeof(v));
    return ok;
}

bool setup_login_may(int64_t last_fail_us, int64_t now_us)
{
    return !last_fail_us || now_us - last_fail_us >= (int64_t)SETUP_LOGIN_PAUSE_MS * 1000;
}
