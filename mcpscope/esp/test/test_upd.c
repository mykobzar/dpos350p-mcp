// M0-B: model tests of ESP module update and settings on the PC — the real main/upd_logic.c and main/cfg_logic.c with stubbed
// flash (second partition, otadata), NVS, time, FPGA design load and the ESP module bootloader (reverting an unconfirmed image).
// Run: test/run_tests.sh (builds twice: UPD_WIFI_APPLY=1 and =0). Scenarios follow the ESP module spec (update and settings); FRAMES.md.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "upd_logic.h"
#include "cfg_logic.h"
#include "auth_logic.h"

static int fails, checks, scen;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define SC(name) do { scen++; printf("%s\n", name); } while (0)

// ---------------- stubs ----------------
static uint32_t crc_tab[256];
static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
}
uint32_t upd_port_crc32(uint32_t crc, const uint8_t *p, size_t n)   // like esp_rom_crc32_le (= zlib crc32)
{
    crc = ~crc;
    while (n--) crc = crc_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

#define PART 0x300000u
static struct {
    int64_t now;
    bool fpga_busy, flash_fail_take, pending;
    int flash_held;                     // take/give balance
    // second partition and boot selection
    uint8_t *part;                      // contents of the second partition
    uint32_t wrote;                     // written in order since ota_begin
    bool ota_open, verify_fail, write_fail, begin_fail, setboot_fail, markvalid_fail;
    int ota_begins, ota_writes, ota_aborts, ota_ends, erased_sectors;
    uint8_t er[PART / 4096];            // M0-C (S-3): sector erased after ota_begin (1) — writing is allowed only into erased space
    int ops_in_take, erase_fail_at;     // partition flash operations per lock (must be one); erase failure at sector No. (−1 none)
    bool boot_new;                      // otadata: boot — second partition (new), not confirmed yet
    bool new_valid;                     // new one confirmed
    bool running_new;                   // new one running
    uint32_t valid_len;                 // length of the image that passed ota_end (0 — none)
    int restarts, mark_valids;
    uint32_t run_len, run_crc;
    bool run_known_fail;
    int64_t link_us;                    // when the SPI link was started; −1 — not started
} F;

static char LOG[1 << 16];
static size_t LOGN;
static void logv(const char *fmt, va_list ap)
{
    int n = vsnprintf(LOG + LOGN, sizeof(LOG) - LOGN, fmt, ap);
    if (n > 0) LOGN += (size_t)n < sizeof(LOG) - LOGN ? (size_t)n : sizeof(LOG) - LOGN - 1;
    if (LOGN < sizeof(LOG) - 1) LOG[LOGN++] = '\n';
    LOG[LOGN] = 0;
}
void upd_port_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); logv(fmt, ap); va_end(ap); }
void cfg_port_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); logv(fmt, ap); va_end(ap); }

int64_t upd_port_now_us(void) { return F.now; }
bool upd_port_fpga_busy(void) { return F.fpga_busy; }
static int take_fail_after = -1;        // M0-C: after how many successful takes to fail (−1 — never fail)
bool upd_port_flash_take(void)
{
    if (F.fpga_busy || F.flash_fail_take) return false;
    if (take_fail_after == 0) { take_fail_after = -1; return false; }
    if (take_fail_after > 0) take_fail_after--;
    F.flash_held++; F.ops_in_take = 0; return true;
}
static void flash_op1(const char *what)   // M0-C (S-3): every partition operation is under its own lock
{
    CHECK(F.flash_held > 0, "%s without flash_take", what);
    CHECK(++F.ops_in_take == 1, "%s: second flash operation under one lock", what);
}
void upd_port_flash_give(void) { F.flash_held--; }
bool upd_port_pending(void) { return F.pending; }
int upd_port_trial_left_s(void) { return 300 - (int)(F.now / 1000000); }
int upd_port_mark_valid(void) { if (F.markvalid_fail) return 1; F.mark_valids++; F.pending = false; F.new_valid = true; return 0; }
uint32_t upd_port_part_size(void) { return PART; }
uint16_t upd_port_chip_id(void) { return 0x0017; }
bool upd_port_run_image(uint32_t *len, uint32_t *crc) { if (F.run_known_fail) return false; *len = F.run_len; *crc = F.run_crc; return true; }
int upd_port_ota_begin(void)
{
    if (F.begin_fail) return 1;
    flash_op1("ota_begin");
    CHECK(!F.pending, "ota_begin while on trial");
    F.ota_begins++; F.ota_open = true; F.wrote = 0; F.valid_len = 0;
    memset(F.er, 0, sizeof(F.er));
    F.er[0] = 1; F.erased_sectors++;    // esp_ota_begin(…, UPD_SECTOR) erases the first sector
    F.boot_new = false;                 // IDF: begin does not touch otadata; writing to the partition invalidates the previous selection
    return 0;
}
int upd_port_ota_write(const uint8_t *p, size_t n)
{
    CHECK(F.ota_open, "ota_write without begin");
    flash_op1("ota_write");
    if (F.write_fail) return 1;
    for (uint32_t s = F.wrote / 4096; s * 4096 < F.wrote + n; s++)
        if (!F.er[s]) { CHECK(0, "write into unerased sector %u", (unsigned)s); break; }
    memcpy(F.part + F.wrote, p, n);
    F.wrote += n; F.ota_writes++;
    return 0;
}
int upd_port_ota_erase(uint32_t off)
{
    CHECK(F.ota_open, "erase without begin");
    flash_op1("erase");
    CHECK(off % 4096 == 0 && off < PART, "erase: offset %u", (unsigned)off);
    if ((int)(off / 4096) == F.erase_fail_at) return 1;
    CHECK(!F.er[off / 4096], "sector %u erased a second time", (unsigned)(off / 4096));
    F.er[off / 4096] = 1; F.erased_sectors++;
    return 0;
}
int upd_port_ota_end(void)
{
    CHECK(F.ota_open, "ota_end without begin");
    F.ota_open = false; F.ota_ends++;
    if (F.verify_fail) return 1;
    F.valid_len = F.wrote;
    return 0;
}
void upd_port_ota_abort(void) { CHECK(F.ota_open, "abort without begin"); F.ota_open = false; F.ota_aborts++; }
int upd_port_set_boot(void)
{
    flash_op1("set_boot");
    if (F.setboot_fail) return 1;
    CHECK(F.valid_len > 0, "set_boot to an unverified image");
    F.boot_new = true;
    return 0;
}
void upd_port_restart(void) { F.restarts++; }
int64_t upd_port_link_since_us(void) { return F.link_us; }

// NVS
#define NV_MAX 16
static struct { char ns[16], key[16], val[80]; bool used; } NV[NV_MAX];
static int nv_find(const char *ns, const char *key)
{
    for (int i = 0; i < NV_MAX; i++) if (NV[i].used && !strcmp(NV[i].ns, ns) && !strcmp(NV[i].key, key)) return i;
    return -1;
}
static bool nv_dead;                    // T8: NVS could not be initialised — nothing reads, nothing writes, until a format
bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len)
{
    int i = nv_find(ns, key);
    buf[0] = 0;
    if (nv_dead || i < 0 || strlen(NV[i].val) + 1 > len) return false;
    strcpy(buf, NV[i].val);
    return true;
}
static bool nv_fail;
static int nv_erase_fail_at = -1;       // T8: which erase (0-based, counted in NV_ERASES) reports an error
static int NV_ERASES, NV_FORMATS;
static char NV_TRACE[512];              // T8: order of the NVS operations: "s:ns/key " — write, "e:ns/key " — erase, "F " — format
static void nv_trace(const char *what, const char *ns, const char *key)
{
    size_t n = strlen(NV_TRACE);
    snprintf(NV_TRACE + n, sizeof(NV_TRACE) - n, "%s:%s/%s ", what, ns, key);
}
static void nv_put(const char *ns, const char *key, const char *val)   // test set-up, not through the logic
{
    int i = nv_find(ns, key);
    for (int k = 0; i < 0 && k < NV_MAX; k++) if (!NV[k].used) i = k;
    NV[i].used = true; strcpy(NV[i].ns, ns); strcpy(NV[i].key, key); snprintf(NV[i].val, sizeof(NV[i].val), "%s", val);
}
int cfg_port_nvs_format(void)
{
    CHECK(F.flash_held > 0, "NVS format without flash_take");
    NV_FORMATS++;
    snprintf(NV_TRACE + strlen(NV_TRACE), sizeof(NV_TRACE) - strlen(NV_TRACE), "F ");
    if (nv_fail) return 1;
    memset(NV, 0, sizeof(NV));
    nv_dead = false;
    return 0;
}
int cfg_port_set(const char *ns, const char *key, const char *val)
{
    CHECK(F.flash_held > 0, "NVS write without flash_take");
    nv_trace("s", ns, key);
    if (nv_fail || nv_dead) return 1;
    int i = nv_find(ns, key);
    for (int k = 0; i < 0 && k < NV_MAX; k++) if (!NV[k].used) i = k;
    NV[i].used = true; strcpy(NV[i].ns, ns); strcpy(NV[i].key, key); snprintf(NV[i].val, sizeof(NV[i].val), "%s", val);
    return 0;
}
int cfg_port_erase(const char *ns, const char *key)
{
    CHECK(F.flash_held > 0, "NVS erase without flash_take");
    nv_trace("e", ns, key);
    if (nv_dead || NV_ERASES++ == nv_erase_fail_at) return 1;
    int i = nv_find(ns, key);
    if (i >= 0) NV[i].used = false;
    return 0;
}
bool cfg_port_fpga_busy(void) { return F.fpga_busy; }
int cfg_port_read(const char *ns, const char *key, char *buf, size_t len)
{
    return cfg_port_get(ns, key, buf, len) ? CFG_RD_FOUND : CFG_RD_ABSENT;
}
static int cfg_locked;                 // settings lock: taken once at a time, given back by every exit
bool cfg_port_lock(void) { if (cfg_locked) return false; cfg_locked = 1; return true; }
void cfg_port_unlock(void) { cfg_locked--; }
bool cfg_port_flash_take(void) { return upd_port_flash_take(); }
void cfg_port_flash_give(void) { upd_port_flash_give(); }
bool cfg_port_update_busy(void) { int s = upd_state_peek(); return F.pending || s == UPD_RX || s == UPD_READY || s == UPD_APPLYING; }
static struct cfg_net NETP = {.sta_up = true, .rssi = -55, .ip = 0x0A00A8C0, .slot = 1, .mode = 1};   // M1-B: mode, S7, access point password
void cfg_port_net(struct cfg_net *n) { *n = NETP; }

// ---------------- images and the "CPU" ----------------
static uint8_t *IMG, *OLD;
static uint32_t IMG_LEN, IMG_CRC, OLD_LEN, OLD_CRC;
static void make_img(uint8_t *b, uint32_t len, const char *ver, uint16_t chip, const char *proj, uint32_t seed)
{
    for (uint32_t i = 0; i < len; i++) { seed = seed * 1103515245u + 12345u; b[i] = seed >> 16; }
    b[0] = 0xE9; b[12] = chip & 0xFF; b[13] = chip >> 8;
    b[32] = 0x32; b[33] = 0x54; b[34] = 0xCD; b[35] = 0xAB;
    memset(b + 48, 0, 32); memcpy(b + 48, ver, strlen(ver));
    memset(b + 80, 0, 32); memcpy(b + 80, proj, strlen(proj));
}

// ESP module "power-on": what the ESP module bootloader will start (model of IDF rollback), then upd_init.
static void boot(void)
{
    if (F.boot_new && !F.new_valid) {
        if (F.running_new && F.pending) { F.running_new = false; F.boot_new = false; F.pending = false; }   // restart of an unconfirmed one — revert
        else { F.running_new = true; F.pending = true; }                                                     // first trial
    } else if (F.boot_new && F.new_valid) { F.running_new = true; F.pending = false; }
    else { F.running_new = false; F.pending = false; }
    F.run_len = F.running_new ? IMG_LEN : OLD_LEN;
    F.run_crc = F.running_new ? IMG_CRC : OLD_CRC;
    F.now = 0; F.ota_open = false; F.flash_held = 0;
    F.link_us = 20LL * 1000000;         // the 0.13.11 supervisor starts the link 20 s after RESET = 1
    upd_init(F.running_new ? "0.14.0" : "0.13.11");
}
// invariant "old or new working, never non-working": boot selection of the second partition — only onto a fully verified image
static void invariant(const char *where)
{
    if (F.boot_new) {
        CHECK(F.valid_len == IMG_LEN && !memcmp(F.part, IMG, IMG_LEN), "%s: boot selected onto an unverified image", where);
    }
    CHECK(F.flash_held == 0, "%s: flash_take not given back (%d)", where, F.flash_held);
}
// T8: the module starts in the state its NVS gives (auth_start, as app_main). reset_all() is a module that is SET UP — the fitted
// module after the bridge build: an admin password in NVS. The other states — reset_in().
static const char *PW_ADMIN = "Adm1n!secret-PASS-333";
enum { ST_S, ST_N, ST_L, ST_L_NOSTORE };
static void reset_in(int st)
{
    uint8_t *p = F.part;
    memset(&F, 0, sizeof(F));
    F.part = p;
    memset(F.part, 0xFF, PART);
    memset(NV, 0, sizeof(NV));
    LOGN = 0; LOG[0] = 0;
    nv_fail = false;
    nv_dead = st == ST_L_NOSTORE;
    nv_erase_fail_at = -1; NV_ERASES = 0; NV_FORMATS = 0; NV_TRACE[0] = 0;
    F.erase_fail_at = -1;
    if (st == ST_S) nv_put("espcfg", "admin_pass", PW_ADMIN);
    if (st == ST_L) { nv_put("wifi", "ssid", "HomeNet"); nv_put("wifi", "pass", "Zq7#home-secret-PASS-1"); }
    boot();
    auth_start(!nv_dead);
    F.now = 61000000;                   // ESP module has been running > 60 s
}
static void reset_all(void) { reset_in(ST_S); }
static void restart(void) { NV_TRACE[0] = 0; auth_start(!nv_dead); }   // module restart: NVS kept, state computed again

static uint8_t RB[256];
static uint32_t SEQ;
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// frame 10 from the "CPU": every frame with a correct checksum is valid (spilink.c calls upd_cpu_seen before parsing)
static uint32_t f10(uint32_t op, uint32_t len, uint32_t crc, uint32_t flags, const char *ver)
{
    uint8_t p[64] = {0};
    wr32(p, op); wr32(p + 4, len); wr32(p + 8, crc); wr32(p + 12, flags);
    if (ver) memcpy(p + 16, ver, strlen(ver));
    upd_cpu_frame();
    uint32_t n = upd_frame10(p, 48, ++SEQ, RB);
    CHECK(n == UPD_REPLY_LEN, "reply length %u", n);
    CHECK(rd32(RB) == UPD_REPLY_MAGIC && rd32(RB + 4) == SEQ && rd32(RB + 8) == op, "reply magic/seq/op");
    CHECK(upd_port_crc32(0, RB + 4, 136) == rd32(RB + 140), "DSU1 reply CRC");
    return rd32(RB + 12);
}
#define R_STATE   rd32(RB + 16)
#define R_RXNEXT  rd32(RB + 20)
#define R_FLAGS   rd32(RB + 32)
static void f9(uint32_t total, uint32_t off, uint32_t crc, const uint8_t *d, uint32_t n)
{
    static uint8_t p[8192];
    wr32(p, total); wr32(p + 4, off); wr32(p + 8, crc);
    memcpy(p + 12, d, n);
    upd_cpu_frame();
    upd_frame9(p, n + 12);
}
// the CPU sends the image in 4064-byte pieces from rx_next to the end (or up to stop_at)
static void send_all(const uint8_t *img, uint32_t len, uint32_t crc, uint32_t stop_at)
{
    for (int guard = 0; guard < 10000; guard++) {
        f10(UPD_OP_STATE, 0, 0, 0, NULL);
        uint32_t at = R_RXNEXT;
        if (R_STATE != UPD_RX && R_STATE != UPD_PROBE_RX) return;
        if (at >= stop_at) return;
        uint32_t n = len - at < 4064 ? len - at : 4064;
        f9(len, at, crc, img + at, n);
        F.now += 2000;
    }
}

// ---------------- scenarios ----------------
static void sc_happy_cpu(void)
{
    SC("CPU path: begin, pieces, READY, apply with the same length and CRC, trial, confirm");
    reset_all();
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK, "begin");
    CHECK(F.ota_begins == 0, "nothing erased before the first piece");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY, "READY, but %u (err %u)", R_STATE, rd32(RB + 68));
    CHECK(!memcmp(RB + 76, "0.14.0", 7), "version of the received image in the reply");
    CHECK(!F.boot_new && F.restarts == 0, "image not applied before \"apply\"");
    F.now += 3600LL * 1000000;          // an hour without "apply" — there is no apply timer
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY && !F.boot_new && F.restarts == 0, "not applied by a timer");
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_OK, "apply");
    CHECK(F.boot_new && F.restarts == 1 && R_STATE == UPD_APPLYING, "second partition selected, restart");
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_OK && F.restarts == 1, "repeated \"apply\" — no second restart");
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_E_STATE && R_STATE == UPD_APPLYING, "\"begin\" in APPLYING — STATE");
    CHECK(upd_begin(UPD_SRC_HTTP, 1000, 1, 0, "") == UPD_E_STATE && F.ota_begins == 1, "HTTP \"begin\" in APPLYING — STATE");
    CHECK(f10(UPD_OP_CANCEL, 0, 0, 0, NULL) == UPD_E_STATE && R_STATE == UPD_APPLYING, "\"cancel\" in APPLYING — STATE");
    invariant("after apply");
    boot();
    CHECK(F.running_new && F.pending, "new one on trial");
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_FLAGS & UPD_F_TRIAL, "\"on trial\" flag");
    CHECK(rd32(RB + 44) > 0, "time to self-revert > 0 s");
    CHECK(f10(UPD_OP_CONFIRM, 0, 0, 0, NULL) == UPD_OK && F.new_valid && !F.pending, "confirm");
    CHECK(f10(UPD_OP_CONFIRM, 0, 0, 0, NULL) == UPD_E_NOTHING, "repeated confirm — NOTHING");
    boot();
    CHECK(F.running_new && !F.pending, "after restart — new one is primary");
    invariant("end");
}

static void sc_no_confirm(void)
{
    SC("no confirmation: restart of an unconfirmed one — revert to the old one");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL);
    boot();
    CHECK(F.running_new && F.pending, "trial");
    F.now += 301LL * 1000000;           // the 0.13.11 monitor rolls back after OTA_CONFIRM_S — model: restart
    CHECK(F.mark_valids == 0, "the logic does not confirm by itself");
    boot();
    CHECK(!F.running_new && !F.pending, "old firmware after restart without confirmation");
    invariant("revert");
}

static void sc_cut_every_step(void)
{
    SC("power/link cut at every update step (begin, each piece, end, READY, apply, trial, confirm)");
    uint32_t npieces = (IMG_LEN + 4063) / 4064;
    for (uint32_t cut = 0; cut <= npieces + 4; cut++) {
        reset_all();
        f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
        if (cut <= npieces) send_all(IMG, IMG_LEN, IMG_CRC, cut * 4064);
        else send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
        if (cut >= npieces + 2) f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL);
        bool applied = F.boot_new;
        invariant("before cut");
        boot();                         // power cut: the ESP module starts again
        if (cut >= npieces + 3 && F.running_new) f10(UPD_OP_CONFIRM, 0, 0, 0, NULL);
        if (cut == npieces + 4) boot();
        CHECK(F.running_new == (applied && (cut != npieces + 4 || F.new_valid)) || (cut == npieces + 4 && F.running_new == F.new_valid),
              "cut %u: running %s", cut, F.running_new ? "new" : "old");
        CHECK(upd_state() == UPD_IDLE, "cut %u: after startup the pending state is lost", cut);
        // old one running → can begin again; on trial → TRIAL
        int r = f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
        if (F.pending) CHECK(r == UPD_E_TRIAL, "cut %u: receiving is forbidden on trial (%d)", cut, r);
        else if (F.running_new) CHECK(r == UPD_E_SAME, "cut %u: already installed (%d)", cut, r);
        else CHECK(r == UPD_OK, "cut %u: begin again (%d)", cut, r);
        invariant("after cut");
    }
}

static void sc_bad_crc(void)
{
    SC("wrong CRC-32: image not accepted, partition not selected; apply — STATE");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC ^ 0x55, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC ^ 0x55, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_CRC, "FAILED CRC");
    CHECK(F.ota_aborts == 1 && F.ota_ends == 0, "handle discarded without verification");
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC ^ 0x55, 0, NULL) == UPD_E_STATE && !F.boot_new, "apply — refused");
    invariant("crc");
    SC("image failed the library check (esp_ota_end) — VERIFY");
    reset_all();
    F.verify_fail = true;
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_VERIFY && !F.boot_new, "VERIFY");
    invariant("verify");
    SC("flash write error — WRITE, partition not selected");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, 8 * 4064);
    F.write_fail = true;
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_WRITE && F.ota_aborts == 1 && !F.boot_new, "WRITE");
    invariant("write");
}

static void sc_foreign(void)
{
    static uint8_t b[200000];
    struct { const char *name; uint16_t chip; const char *proj; const char *ver; const char *decl; int err; } T[] = {
        {"foreign chip (ESP32-S3, 0x0009)", 0x0009, "dposesp", "0.14.0", "0.14.0", UPD_E_CHIP},
        {"foreign chip (ESP32, 0x0000)", 0x0000, "dposesp", "0.14.0", "", UPD_E_CHIP},
        {"foreign project", 0x0017, "hello", "0.14.0", "0.14.0", UPD_E_IMAGE},
        {"version in the image differs from the one in \"begin\"", 0x0017, "dposesp", "0.14.1", "0.14.0", UPD_E_IMAGE},
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        SC(T[i].name);
        reset_all();
        make_img(b, 100000, T[i].ver, T[i].chip, T[i].proj, 7 + i);
        uint32_t c = upd_port_crc32(0, b, 100000);
        CHECK(f10(UPD_OP_BEGIN, 100000, c, 0, T[i].decl) == UPD_OK, "begin");
        send_all(b, 100000, c, ~0u);
        f10(UPD_OP_STATE, 0, 0, 0, NULL);
        CHECK(R_STATE == UPD_FAILED && (int)rd32(RB + 68) == T[i].err, "expected %s, got %s", upd_err_name(T[i].err), upd_err_name(rd32(RB + 68)));
        CHECK(F.ota_begins == 0 && F.erased_sectors == 0 && F.ota_writes == 0, "second partition untouched (erased %d)", F.erased_sectors);
        invariant(T[i].name);
    }
    SC("not an ESP image (no 0xE9) and a short first piece");
    reset_all();
    b[0] = 0;
    uint32_t c = upd_port_crc32(0, b, 100000);
    f10(UPD_OP_BEGIN, 100000, c, 0, "");
    send_all(b, 100000, c, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_IMAGE && F.ota_begins == 0, "IMAGE");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    f9(IMG_LEN, 0, IMG_CRC, IMG, 64);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_IMAGE && F.ota_begins == 0, "first piece < 112 bytes — IMAGE");
}

static void sc_same_trial_size(void)
{
    SC("\"already installed\": length and CRC-32 of the running one — refused before erasing");
    reset_all();
    CHECK(f10(UPD_OP_BEGIN, OLD_LEN, OLD_CRC, 0, "0.13.11") == UPD_E_SAME && F.ota_begins == 0, "SAME");
    SC("checksum of the running one unknown — \"begin\" does not refuse with SAME, length and checksum in the reply are zero");
    reset_all();
    F.run_known_fail = true;
    CHECK(f10(UPD_OP_BEGIN, OLD_LEN, OLD_CRC, 0, "") == UPD_OK && !(R_FLAGS & UPD_F_RUN_KNOWN), "without checksum of the running one");
    SC("size: 0 and larger than the partition — SIZE");
    reset_all();
    CHECK(f10(UPD_OP_BEGIN, 0, 1, 0, "") == UPD_E_SIZE, "0");
    CHECK(f10(UPD_OP_BEGIN, PART + 1, 1, 0, "") == UPD_E_SIZE, "> partition");
    CHECK(f10(UPD_OP_BEGIN, 1, 1, 6, "") == UPD_E_BAD_ARG, "unknown flag");
    CHECK(f10(77, 0, 0, 0, NULL) == UPD_E_BAD_ARG, "unknown operation");
    SC("on trial, receiving into flash is forbidden (frame 10 and HTTP), a path probe is allowed");
    reset_all();
    F.pending = true;
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_E_TRIAL, "frame 10 — TRIAL");
    CHECK(upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "") == UPD_E_TRIAL, "HTTP — TRIAL (409)");
    CHECK(F.ota_begins == 0, "partition untouched");
    CHECK(f10(UPD_OP_BEGIN, 4096, upd_port_crc32(0, IMG, 4096), UPD_FL_PROBE, NULL) == UPD_OK, "probe while on trial — allowed");
}

static void sc_pieces(void)
{
    SC("pieces: gap, repeat, foreign offset, foreign length/CRC, past the end — discarded, state unchanged");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    f9(IMG_LEN, 0, IMG_CRC, IMG, 4064);
    f9(IMG_LEN, 8128, IMG_CRC, IMG + 8128, 4064);            // gap
    f9(IMG_LEN, 0, IMG_CRC, IMG, 4064);                      // repeat
    f9(IMG_LEN, 100, IMG_CRC, IMG + 100, 4064);              // foreign offset inside the received part
    f9(IMG_LEN + 1, 4064, IMG_CRC, IMG + 4064, 4064);        // foreign length
    f9(IMG_LEN, 4064, IMG_CRC + 1, IMG + 4064, 4064);        // foreign CRC
    f9(IMG_LEN, IMG_LEN - 10, IMG_CRC, IMG, 4064);           // past the end
    { uint8_t p[8] = {0}; upd_cpu_frame(); upd_frame9(p, 8); }   // short frame
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_RX && R_RXNEXT == 4064, "receiving, rx_next 4064 (%u)", R_RXNEXT);
    CHECK(rd32(RB + 52) == 1 && rd32(RB + 56) == 2 && rd32(RB + 60) == 1 && rd32(RB + 64) == 4,
          "counters ok/dup/gap/foreign: %u %u %u %u", rd32(RB + 52), rd32(RB + 56), rd32(RB + 60), rd32(RB + 64));
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY && !memcmp(F.part, IMG, IMG_LEN), "after resending the rest — READY, contents correct");
    SC("pieces without \"begin\" — discarded");
    reset_all();
    f9(IMG_LEN, 0, IMG_CRC, IMG, 4064);
    CHECK(upd_state() == UPD_IDLE && F.ota_begins == 0, "IDLE");
    SC("receive cut midway: \"begin\" with the same parameters continues from rx_next; 60 s without pieces — TIMEOUT");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, 10 * 4064);
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK && R_RXNEXT == 10 * 4064, "repeated \"begin\" does not reset");
    F.now += 59LL * 1000000;
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_RX, "59 s — still receiving");
    F.now += 1000000;
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_TIMEOUT && F.ota_aborts == 1, "60 s — TIMEOUT, handle discarded");
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK && R_RXNEXT == 0, "after TIMEOUT — again from 0");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY, "again — READY");
    invariant("pieces");
    SC("\"cancel\" midway through receiving and after READY: partition not selected, IDLE");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, 3 * 4064);
    CHECK(f10(UPD_OP_CANCEL, 0, 0, 0, NULL) == UPD_OK && R_STATE == UPD_IDLE && F.ota_aborts == 1, "receive cancelled");
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    CHECK(f10(UPD_OP_CANCEL, 0, 0, 0, NULL) == UPD_OK && R_STATE == UPD_IDLE, "READY cancelled");
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_E_STATE && !F.boot_new, "nothing to apply after cancel");
    invariant("cancel");
    SC("FPGA design load during receiving: pieces are not written (flash busy), the CPU resends; \"begin\", \"apply\" — BUSY_FPGA");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, 5 * 4064);
    F.fpga_busy = true;
    f9(IMG_LEN, 5 * 4064, IMG_CRC, IMG + 5 * 4064, 4064);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_RXNEXT == 5 * 4064 && R_STATE == UPD_RX && (R_FLAGS & UPD_F_FPGA_BUSY), "piece not accepted, \"busy\" flag");
    CHECK(f10(UPD_OP_BEGIN, 100, 1, 0, "") == UPD_E_BUSY_FPGA, "begin another — BUSY_FPGA");
    F.fpga_busy = false;
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY, "resend after FPGA design load — READY");
    F.fpga_busy = true;
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_E_BUSY_FPGA && !F.boot_new, "apply during load — BUSY_FPGA");
    F.fpga_busy = false;
    invariant("fpga");
}

static void sc_fuzz(void)
{
    SC("fake CPU: 200 runs with random gaps, repeats, reorderings, foreign pieces");
    uint32_t seed = 12345;
    for (int run = 0; run < 200; run++) {
        reset_all();
        f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
        int steps = 0;
        for (; steps < 20000; steps++) {
            f10(UPD_OP_STATE, 0, 0, 0, NULL);
            if (R_STATE != UPD_RX) break;
            uint32_t at = R_RXNEXT;
            seed = seed * 1664525u + 1013904223u;
            uint32_t r = seed >> 24, n = 1 + (seed >> 8) % 8160, off = at;
            if (r < 40) continue;                                           // frame lost
            if (r < 70 && at) off = (seed >> 4) % at;                       // repeat of an old one
            else if (r < 100) off = at + 1 + (seed >> 6) % 9000;           // running ahead
            if (off >= IMG_LEN) off = at;
            if (n > IMG_LEN - off) n = IMG_LEN - off;
            if (off == 0 && n < UPD_HEAD) n = UPD_HEAD;
            if (r >= 100 && r < 110) f9(IMG_LEN, off, IMG_CRC ^ 1, IMG + off, n);   // foreign session
            else f9(IMG_LEN, off, IMG_CRC, IMG + off, n);
            F.now += 1000;
        }
        f10(UPD_OP_STATE, 0, 0, 0, NULL);
        CHECK(R_STATE == UPD_READY && F.valid_len == IMG_LEN && !memcmp(F.part, IMG, IMG_LEN),
              "run %d: READY and contents (state %u, steps %d)", run, R_STATE, steps);
        invariant("fuzz");
    }
}

// M0-B review, S-1: the PC cannot create "CPU not responding" by itself — by stopping the link, resetting the CPU, or a long HTTP receive.
static void sc_link_rules(void)
{
    SC("S-1: link stopped by a PC command (/api/spi/stop) — 10 minutes of silence, HTTP \"apply\" — NEED_DEVICE");
    reset_all();
    upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "");
    for (uint32_t off = 0; off < IMG_LEN; off += 4096)
        upd_piece(UPD_SRC_HTTP, IMG_LEN, off, IMG_CRC, IMG + off, IMG_LEN - off < 4096 ? IMG_LEN - off : 4096);
    CHECK(upd_state() == UPD_READY, "image received over HTTP");
    upd_cpu_frame();                     // the loader is alive and talking
    F.link_us = -1;                      // the PC stopped the link
    F.now += 600LL * 1000000;
    CHECK(!upd_cpu_quiet() && !upd_wifi_apply_allowed(), "link not listening — no silence");
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE && !F.boot_new, "apply over HTTP — refused");
    { char js[1024]; upd_state_json(js, sizeof(js)); CHECK(strstr(js, "\"link_up\":false") != NULL, "link_up=false in the state"); }
    SC("S-1: link started again (/api/spi/start, or the supervisor after /api/reset, or after the end of an HTTP receive) — count restarts");
    F.link_us = F.now;
    F.now += 59LL * 1000000;
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE, "59 s after link start — refused");
    upd_cpu_frame();                     // a live loader answers within these 60 s — the condition is cleared
    F.now += 59LL * 1000000;
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE && !F.boot_new, "loader answers — refused");
    SC("S-1: a slow HTTP receive longer than 60 s with the link stopped (the supervisor does not restart it: s_ota_busy) — not silence");
    reset_all();
    upd_cpu_frame();
    F.link_us = -1;                      // /api/reset: link stopped on RESET = 0, the restart waits for the end of the HTTP receive
    upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "");
    for (uint32_t off = 0; off < IMG_LEN; off += 4096) {
        upd_piece(UPD_SRC_HTTP, IMG_LEN, off, IMG_CRC, IMG + off, IMG_LEN - off < 4096 ? IMG_LEN - off : 4096);
        F.now += 1000000;                // 1 s per piece: ~285 s
    }
    CHECK(upd_state() == UPD_READY && upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE && !F.boot_new,
          "right after receiving — refused");
    F.link_us = F.now + 20LL * 1000000; // the supervisor starts the link after 20 s
    F.now += 20LL * 1000000;
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE, "link just started — refused");
#if UPD_WIFI_APPLY
    F.now += 60LL * 1000000;
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_OK && F.boot_new, "60 s of real silence with a listening link — applied");
#endif
    invariant("link");
}

static void sc_apply_rules(void)
{
    SC("\"apply\" with the wrong length or CRC-32 — MISMATCH; without a received image — STATE");
    reset_all();
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_E_STATE, "no image");
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    CHECK(f10(UPD_OP_APPLY, IMG_LEN - 1, IMG_CRC, 0, NULL) == UPD_E_MISMATCH, "length");
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC ^ 0x80000000u, 0, NULL) == UPD_E_MISMATCH, "CRC");
    CHECK(!F.boot_new && F.restarts == 0 && R_STATE == UPD_READY, "image not applied, waiting");
    SC("\"apply\" over HTTP with a responding CPU — NEED_DEVICE (R-14)");
    upd_cpu_frame();
    F.now += 59LL * 1000000;
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE && !F.boot_new, "59 s after a frame — refused");
    F.now += 1000000;
#if UPD_WIFI_APPLY
    SC("Wi-Fi exception (development build): CPU silent for 60 s — HTTP \"apply\" allowed, but only with the same length and CRC");
    CHECK(upd_wifi_apply_allowed(), "allowed after 60 s");
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC + 1) == UPD_E_MISMATCH && !F.boot_new, "wrong CRC — MISMATCH");
    SC("the exception is cleared by any valid CPU frame");
    upd_cpu_frame();
    CHECK(!upd_wifi_apply_allowed() && upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE, "frame — refused again");
    F.now += 60LL * 1000000;
    SC("the exception does not apply while \"busy\" (FPGA design load)");
    F.fpga_busy = true;
    CHECK(!upd_wifi_apply_allowed() && upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE, "busy — refused");
    F.fpga_busy = false;
    CHECK(upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_OK && F.boot_new && F.restarts == 1, "silent for 60 s, not busy — applied");
    invariant("wifi apply");
    SC("exception: the silence count starts at link start (20 s after power-on), no frames yet");
    reset_all();
    F.now = 30LL * 1000000;
    CHECK(!upd_wifi_apply_allowed(), "30 s after start");
    F.now = 79LL * 1000000;
    CHECK(!upd_wifi_apply_allowed(), "59 s after link start");
    F.now = 80LL * 1000000;
    CHECK(upd_wifi_apply_allowed(), "60 s after link start without frames");
#else
    SC("exception disabled by the build flag (UPD_WIFI_APPLY=0): HTTP \"apply\" — always NEED_DEVICE");
    F.now += 3600LL * 1000000;
    CHECK(!upd_wifi_apply_allowed() && upd_apply(UPD_SRC_HTTP, IMG_LEN, IMG_CRC) == UPD_E_NEED_DEVICE && !F.boot_new, "disabled");
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(!(R_FLAGS & UPD_F_WIFI_BUILT), "no build flag in the reply");
#endif
    SC("field \"apply over Wi-Fi allowed\" in the frame 10 reply — 0 (the frame itself clears the condition); build flag visible");
    reset_all();
    F.now = 100LL * 1000000;
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(!(R_FLAGS & UPD_F_WIFI_APPLY) && !(R_FLAGS & UPD_F_CPU_QUIET), "after a frame — not allowed");
    CHECK(!!(R_FLAGS & UPD_F_WIFI_BUILT) == !!UPD_WIFI_APPLY, "build flag");
}

static void sc_http_path(void)
{
    SC("HTTP path: receive into the second partition without applying; frame 10 \"apply\" from the CPU applies it (Wi-Fi path)");
    reset_all();
    CHECK(upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "") == UPD_OK, "begin HTTP");
    CHECK(upd_begin(UPD_SRC_HTTP, 4096, 1, UPD_FL_PROBE, "") == UPD_E_BAD_ARG, "probe over HTTP — no");
    CHECK(f10(UPD_OP_BEGIN, 100, 1, 0, "") == UPD_E_BUSY_OTHER, "frame 10 \"begin\" during an HTTP receive — BUSY_OTHER");
    for (uint32_t off = 0; off < IMG_LEN; off += 4096) {
        uint32_t n = IMG_LEN - off < 4096 ? IMG_LEN - off : 4096;
        CHECK(upd_piece(UPD_SRC_HTTP, IMG_LEN, off, IMG_CRC, IMG + off, n) == UPD_OK, "piece %u", off);
    }
    CHECK(upd_state() == UPD_READY && !F.boot_new && F.restarts == 0, "READY, not applied");
    CHECK(f10(UPD_OP_STATE, 0, 0, 0, NULL) == UPD_OK && rd32(RB + 72) == UPD_SRC_HTTP, "source — HTTP");
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_OK && F.boot_new, "frame 10 applies the image received over HTTP");
    invariant("http");
    SC("HTTP path: connection cut — CANCELLED, partition not selected");
    reset_all();
    upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "");
    upd_piece(UPD_SRC_HTTP, IMG_LEN, 0, IMG_CRC, IMG, 4096);
    upd_fail(UPD_SRC_HTTP, UPD_E_CANCELLED);
    CHECK(upd_state() == UPD_FAILED && upd_last_err() == UPD_E_CANCELLED && F.ota_aborts == 1 && !F.boot_new, "CANCELLED");
    SC("an abandoned HTTP receive (60 s) does not block frame 10");
    reset_all();
    upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "");
    F.now += 61LL * 1000000;
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK, "after 60 s — allowed");
}

static void sc_probe(void)
{
    SC("probe of the frame 9/10 path (rule (b)): no flash writes, CRC in memory, then \"cancel\"");
    reset_all();
    F.pending = true;                    // check (b) runs before confirmation — on trial
    uint32_t c = upd_port_crc32(0, IMG + 1000, 30000);
    CHECK(f10(UPD_OP_BEGIN, 30000, c, UPD_FL_PROBE, NULL) == UPD_OK && R_STATE == UPD_PROBE_RX && (R_FLAGS & UPD_F_PROBE), "begin probe");
    send_all(IMG + 1000, 30000, c, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_PROBE_OK, "PROBE_OK");
    CHECK(F.ota_begins == 0 && F.ota_writes == 0 && F.erased_sectors == 0 && !F.boot_new, "nothing in flash");
    CHECK(f10(UPD_OP_APPLY, 30000, c, 0, NULL) == UPD_E_STATE, "a probe cannot be applied");
    CHECK(f10(UPD_OP_CANCEL, 0, 0, 0, NULL) == UPD_OK && R_STATE == UPD_IDLE, "cancel");
    SC("probe with a wrong checksum — FAILED CRC; more than 64 KB — SIZE");
    f10(UPD_OP_BEGIN, 30000, c ^ 1, UPD_FL_PROBE, NULL);
    send_all(IMG + 1000, 30000, c ^ 1, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_CRC && F.ota_writes == 0, "CRC");
    CHECK(f10(UPD_OP_BEGIN, UPD_PROBE_MAX + 1, 1, UPD_FL_PROBE, NULL) == UPD_E_SIZE, "SIZE");
    CHECK(F.mark_valids == 0 && F.pending, "probe does not confirm");
}

// ---------------- M0.2: frame 10 op 5 "ESP module restart" (No. 85) ----------------
// Conditions — upd_restart_check (upd_logic.c); the op 5 frame itself is parsed by upd_esp.c before upd_frame10 (lines test op5_*).
// The 0.14.2 sources lack the function: weak reference — then every check below fails (the run "fails on 0.14.2"), not the build.
int upd_restart_check(bool key_held, bool rx_busy) __attribute__((weak));
static void op5_try(const char *what, bool key, bool rx, int want)
{
    const int a0 = F.restarts, st = upd_state_peek();
    const int r = upd_restart_check ? upd_restart_check(key, rx) : -1;
    CHECK(r == want, "op 5, %s: %d (expected %d)%s", what, r, want, upd_restart_check ? "" : " — no upd_restart_check (0.14.2)");
    CHECK(F.restarts == a0, "op 5, %s: restart via \"apply\"", what);
    CHECK(upd_state_peek() == st || (st == UPD_RX && upd_state_peek() == UPD_FAILED), "op 5, %s: state changed", what);
}
static void sc_restart(void)
{
    SC("M0.2 op 5: idle — OK; upd_frame10 on op 5 — BAD_ARG, as in 0.14.2 (PC models unchanged), len < 16 — \"state\"");
    reset_all();
    op5_try("idle", false, false, UPD_OK);
    CHECK(f10(5, 0, 0, 0, NULL) == UPD_E_BAD_ARG && F.restarts == 0, "upd_frame10 op 5: %u", rd32(RB + 12));
    {
        uint8_t p[16] = {5};
        upd_cpu_frame();
        upd_frame10(p, 4, ++SEQ, RB);
        CHECK(rd32(RB + 8) == UPD_OP_STATE && rd32(RB + 12) == UPD_OK, "len 4: op %u", rd32(RB + 8));
    }
    SC("M0.2 op 5: BUSY_UPDATE (19) — receiving by frames, probe, image waiting to be applied, \"apply\", on trial, HTTP receive");
    reset_all();
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK, "begin");
    op5_try("receive started (RX, no pieces)", false, false, UPD_E_BUSY_UPDATE);
    send_all(IMG, 50000, IMG_CRC, ~0u);
    op5_try("receiving (RX)", false, false, UPD_E_BUSY_UPDATE);
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY, "READY (%u)", R_STATE);
    op5_try("image waiting to be applied (READY)", false, false, UPD_E_BUSY_UPDATE);
    F.fpga_busy = true;
    op5_try("READY and FPGA design load — BUSY_UPDATE first", true, false, UPD_E_BUSY_UPDATE);
    F.fpga_busy = false;
    CHECK(f10(UPD_OP_APPLY, IMG_LEN, IMG_CRC, 0, NULL) == UPD_OK && R_STATE == UPD_APPLYING, "apply");
    op5_try("\"apply\" (APPLYING)", false, false, UPD_E_BUSY_UPDATE);
    boot();                               // new one on trial
    CHECK(F.pending, "on trial");
    op5_try("firmware on trial", false, false, UPD_E_BUSY_UPDATE);
    reset_all();
    uint32_t c = upd_port_crc32(0, IMG + 1000, 30000);
    CHECK(f10(UPD_OP_BEGIN, 30000, c, UPD_FL_PROBE, NULL) == UPD_OK && R_STATE == UPD_PROBE_RX, "probe");
    op5_try("probe running (PROBE_RX)", false, false, UPD_E_BUSY_UPDATE);
    send_all(IMG + 1000, 30000, c, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_PROBE_OK, "PROBE_OK");
    op5_try("HTTP firmware receive (s_ota_busy)", false, true, UPD_E_BUSY_UPDATE);
    upd_begin(UPD_SRC_HTTP, IMG_LEN, IMG_CRC, 0, "");
    op5_try("receiving over HTTP (RX, source HTTP)", false, false, UPD_E_BUSY_UPDATE);
    SC("M0.2 op 5: BUSY_FPGA (1) — FPGA design load, key pressed");
    reset_all();
    F.fpga_busy = true;
    op5_try("FPGA design load", false, false, UPD_E_BUSY_FPGA);
    F.fpga_busy = false;
    op5_try("key pressed", true, false, UPD_E_BUSY_FPGA);
    SC("M0.2 op 5: OK after a failure (FAILED), after a probe (PROBE_OK), an abandoned receive (60 s), a cancel");
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC ^ 1, 0, "0.14.0");
    send_all(IMG, IMG_LEN, IMG_CRC ^ 1, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED, "FAILED (%u)", R_STATE);
    op5_try("FAILED", false, false, UPD_OK);
    reset_all();
    f10(UPD_OP_BEGIN, 30000, c, UPD_FL_PROBE, NULL);
    send_all(IMG + 1000, 30000, c, ~0u);
    op5_try("PROBE_OK", false, false, UPD_OK);
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    send_all(IMG, 20000, IMG_CRC, ~0u);
    F.now += UPD_RX_IDLE_US + 1;
    op5_try("receive abandoned 60 s (tick → FAILED)", false, false, UPD_OK);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_TIMEOUT, "abandoned receive — FAILED TIMEOUT (%u)", R_STATE);
    reset_all();
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    f10(UPD_OP_CANCEL, 0, 0, 0, NULL);
    op5_try("after cancel", false, false, UPD_OK);
    invariant("op 5");
}

// ---------------- settings and passwords ----------------
static const char *PW_HOME = "Zq7#home-secret-PASS-1";
static const char *PW_AP = "Kx9!ap-secret-PASS-22";
static const char *PW_ADMIN2 = "Second#admin-PASS-4444";
static uint8_t CB[256];
static uint32_t f11(uint32_t op, const char *ssid, const char *pass, uint8_t *keep)
{
    uint8_t p[128] = {0};
    wr32(p, op);
    if (ssid) { wr32(p + 4, strlen(ssid)); memcpy(p + 12, ssid, strlen(ssid)); }
    if (pass) { wr32(p + 8, strlen(pass)); memcpy(p + 44, pass, strlen(pass)); }
    upd_cpu_frame();
    uint32_t n = cfg_frame11(p, 128, ++SEQ, CB);
    if (keep) memcpy(keep, p, 128);
    CHECK(n == CFG_REPLY_LEN && rd32(CB) == CFG_REPLY_MAGIC && rd32(CB + 4) == SEQ, "DSC1 reply");
    CHECK(upd_port_crc32(0, CB + 4, 64) == rd32(CB + 68), "DSC1 reply CRC");
    return rd32(CB + 12);
}
static bool mem_has(const void *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; i++) if (!memcmp((const char *)hay + i, needle, k)) return true;
    return false;
}

static void sc_cfg(void)
{
    char js[2048];
    uint8_t kept[128];
    SC("frame 11: set the home network — in NVS \"wifi\"/\"ssid\", \"pass\" (where the 0.13.11 network takes it from)");
    reset_all();
    CHECK(f11(CFG_OP_SET_HOME, "HomeNet", PW_HOME, kept) == UPD_OK, "set");
    char v[80];
    CHECK(cfg_port_get("wifi", "ssid", v, sizeof(v)) && !strcmp(v, "HomeNet"), "ssid in NVS");
    CHECK(cfg_port_get("wifi", "pass", v, sizeof(v)) && !strcmp(v, PW_HOME), "pass in NVS");
    CHECK(!mem_has(kept, sizeof(kept), PW_HOME), "password wiped in the received buffer");
    CHECK((rd32(CB + 16) & CFG_F_HOME) && (rd32(CB + 16) & CFG_F_CHANGED) && !strcmp((char *)CB + 32, "HomeNet"), "flags and name");
    SC("frame 11: own access point password — \"espcfg\"/\"ap_pass\"; takes effect after restart (flag 2 comes from the network, M1-B)");
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, kept) == UPD_OK, "set");
    CHECK(cfg_port_get("espcfg", "ap_pass", v, sizeof(v)) && !strcmp(v, PW_AP), "in NVS");
    CHECK((rd32(CB + 16) & CFG_F_AP_SET) && (rd32(CB + 16) & CFG_F_CHANGED) && !(rd32(CB + 16) & CFG_F_AP_ACTIVE), "set, not effective until restart");
    NETP.ap_pass_active = true;
    CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && (rd32(CB + 16) & CFG_F_AP_ACTIVE), "the network took the password from settings — flag 2");
    NETP.ap_pass_active = false;
    SC("M1-B: DSC1 word 7 — network mode (1 home, 2 access point, 3 temporary); flag 6 — protected operation (S7); second network not visible");
    for (int m = 0; m <= 3; m++) {
        NETP.mode = m;
        CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && rd32(CB + 28) == (uint32_t)m, "mode %d — word 7 %u", m, rd32(CB + 28));
    }
    NETP.mode = 1;
    CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && !(rd32(CB + 16) & CFG_F_BUSY), "without an operation flag 6 = 0");
    NETP.busy = true;
    CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && (rd32(CB + 16) & CFG_F_BUSY), "install flag — flag 6");
    NETP.busy = false;
    F.fpga_busy = true;
    CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && (rd32(CB + 16) & CFG_F_BUSY), "FPGA design load — flag 6");
    F.fpga_busy = false;
    F.pending = true;
    CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && (rd32(CB + 16) & CFG_F_BUSY), "firmware on trial — flag 6");
    F.pending = false;
    F.flash_held++; cfg_port_set("wifi", "ssid2", "Legacy"); F.flash_held--;
    CHECK(f11(CFG_OP_STATE, NULL, NULL, NULL) == UPD_OK && !(rd32(CB + 16) & (1u << 6)), "the 0.13.x second network is not visible in the flags");
    F.flash_held++; cfg_port_erase("wifi", "ssid2"); F.flash_held--;
    CHECK(!mem_has(kept, sizeof(kept), PW_AP), "buffer wiped");
    SC("frame 11: length checks — name 0/33, password 1–7/65, access point < 8 and > 63, short frame");
    CHECK(f11(CFG_OP_SET_HOME, "", PW_HOME, NULL) == UPD_E_BAD_ARG, "empty name");
    CHECK(f11(CFG_OP_SET_HOME, "N", "short", NULL) == UPD_E_BAD_ARG, "password 5");
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, "1234567", NULL) == UPD_E_BAD_ARG, "access point 7");
    CHECK(f11(CFG_OP_SET_HOME, "Open", "", NULL) == UPD_OK, "open network (password 0) — allowed, as in 0.13.11");
    { uint8_t p[32] = {0}; wr32(p, CFG_OP_SET_HOME); CHECK(cfg_frame11(p, 32, 1, CB) && rd32(CB + 12) == UPD_E_BAD_ARG, "short frame"); }
    { uint8_t p[128] = {0}; wr32(p, 1); wr32(p + 4, 40); CHECK(cfg_frame11(p, 128, 1, CB) && rd32(CB + 12) == UPD_E_BAD_ARG, "ssid_len 40"); }
    CHECK(f11(9, NULL, NULL, NULL) == UPD_E_BAD_ARG, "unknown operation");
    SC("frame 11: forget the home network — network 1 keys erased");
    f11(CFG_OP_SET_HOME, "HomeNet", PW_HOME, NULL);
    CHECK(f11(CFG_OP_FORGET_HOME, NULL, NULL, NULL) == UPD_OK && !cfg_port_get("wifi", "ssid", v, sizeof(v)) &&
          !cfg_port_get("wifi", "pass", v, sizeof(v)) && !(rd32(CB + 16) & CFG_F_HOME), "forgotten");
    SC("frame 11: during an update, on trial and during FPGA design load — refused, NVS unchanged");
    f11(CFG_OP_SET_HOME, "HomeNet", PW_HOME, NULL);
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    CHECK(f11(CFG_OP_SET_HOME, "Other", "otherpass1", NULL) == UPD_E_BUSY_UPDATE, "receiving");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    CHECK(f11(CFG_OP_FORGET_HOME, NULL, NULL, NULL) == UPD_E_BUSY_UPDATE, "waiting to be applied");
    f10(UPD_OP_CANCEL, 0, 0, 0, NULL);
    F.pending = true;
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, "abcdefgh1", NULL) == UPD_E_BUSY_UPDATE, "on trial");
    F.pending = false;
    F.fpga_busy = true;
    CHECK(f11(CFG_OP_SET_HOME, "Other", "otherpass1", NULL) == UPD_E_BUSY_FPGA, "FPGA design load");
    F.fpga_busy = false;
    nv_fail = true;
    CHECK(f11(CFG_OP_SET_HOME, "Other", "otherpass1", NULL) == UPD_E_WRITE, "NVS not written — WRITE");
    nv_fail = false;
    CHECK(cfg_port_get("wifi", "ssid", v, sizeof(v)) && !strcmp(v, "HomeNet"), "NVS unchanged");
    invariant("cfg");

    SC("passwords nowhere: DSC1 and DSU1 replies, \"upd\" and \"cfg\" JSON, log — content search");
    reset_all();
    f11(CFG_OP_SET_HOME, "HomeNet", PW_HOME, NULL);
    f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, NULL);
    f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, NULL);   // T8: the admin password, the stored one and a new one
    const char *pws[] = {PW_HOME, PW_AP, PW_ADMIN, PW_ADMIN2};
    for (int k = 0; k < 4; k++) {
        f11(CFG_OP_STATE, NULL, NULL, NULL);
        CHECK(!mem_has(CB, sizeof(CB), pws[k]), "DSC1 contains password %d", k);
        f10(UPD_OP_STATE, 0, 0, 0, NULL);
        CHECK(!mem_has(RB, sizeof(RB), pws[k]), "DSU1 contains password %d", k);
        int n = cfg_state_json(js, sizeof(js));
        CHECK(n > 0 && !mem_has(js, n, pws[k]), "JSON cfg contains password %d", k);
        n = upd_state_json(js, sizeof(js));
        CHECK(n > 0 && !mem_has(js, n, pws[k]), "JSON upd contains password %d", k);
        CHECK(!mem_has(LOG, LOGN, pws[k]), "log contains password %d", k);
        // and 8-character password fragments — in case of truncation
        for (size_t i = 0; i + 8 <= strlen(pws[k]); i++) {
            char part[9];
            memcpy(part, pws[k] + i, 8); part[8] = 0;
            CHECK(!mem_has(LOG, LOGN, part) && !mem_has(CB, sizeof(CB), part), "password fragment \"%s\" found", part);
        }
    }
    cfg_state_json(js, sizeof(js));
    CHECK(strstr(js, "\"home_ssid\":\"HomeNet\"") && strstr(js, "\"ap_pass_set\":true"), "JSON cfg: name and \"set\" visible: %s", js);
}

// T8 (the T8 specification §3.3, model M5): frame 11 op 0…5 in each start-up state, refusals, flags 7–9,
// reply length and CRC (checked in f11 for every request), wipe of the password bytes, order of the NVS operations.
static uint32_t fl(void) { f11(CFG_OP_STATE, NULL, NULL, NULL); return rd32(CB + 16); }
static bool nv_is(const char *ns, const char *key, const char *want)   // want NULL — the key is absent
{
    int i = nv_find(ns, key);
    return want ? i >= 0 && !strcmp(NV[i].val, want) : i < 0;
}
static void sc_cfg_t8(void)
{
    char js[2048];
    uint8_t kept[128];
    static const uint32_t ST_BITS = CFG_F_NEVER_SET | CFG_F_LOCKED;

    SC("T8 frame 11: flags 7, 8, 9 and the cfg JSON name the start-up state; they do not change until a restart");
    reset_in(ST_S);
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET)) == CFG_F_ADMIN_SET, "SET UP: flag 7 only (%08x)", fl());
    cfg_state_json(js, sizeof(js));
    CHECK(strstr(js, "\"admin_set\":true") && strstr(js, "\"setup_state\":\"set_up\""), "%s", js);
    reset_in(ST_N);
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET)) == CFG_F_NEVER_SET, "NEVER SET UP: flag 8 only (%08x)", fl());
    cfg_state_json(js, sizeof(js));
    CHECK(strstr(js, "\"admin_set\":false") && strstr(js, "\"setup_state\":\"never_set_up\""), "%s", js);
    reset_in(ST_L);
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET)) == CFG_F_LOCKED, "LOCKED: flag 9 only (%08x)", fl());
    cfg_state_json(js, sizeof(js));
    CHECK(strstr(js, "\"admin_set\":false") && strstr(js, "\"setup_state\":\"locked\""), "%s", js);
    reset_in(ST_L_NOSTORE);
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET | CFG_F_HOME | CFG_F_AP_SET)) == CFG_F_LOCKED, "no storage: LOCKED (%08x)", fl());
    reset_in(ST_N);
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, NULL) == UPD_OK && f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN, NULL) == UPD_OK, "setup by frames");
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET | CFG_F_CHANGED)) == (CFG_F_NEVER_SET | CFG_F_ADMIN_SET | CFG_F_CHANGED),
          "before the restart: still NEVER SET UP, admin password stored, restart needed (%08x)", fl());
    restart();
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET)) == CFG_F_ADMIN_SET, "after the restart: SET UP (%08x)", fl());

    SC("T8 frame 11 op 1 (home network): refused with STATE in NEVER SET UP, nothing written; allowed in LOCKED and SET UP");
    reset_in(ST_N);
    CHECK(f11(CFG_OP_SET_HOME, "HomeNet", PW_HOME, kept) == UPD_E_STATE, "NEVER SET UP: STATE");
    CHECK(nv_is("wifi", "ssid", NULL) && nv_is("wifi", "pass", NULL) && !NV_TRACE[0], "nothing written: %s", NV_TRACE);
    CHECK(!mem_has(kept, sizeof(kept), PW_HOME), "password wiped in the received buffer of a refused request");
    CHECK(f11(CFG_OP_SET_HOME, "", PW_HOME, NULL) == UPD_E_BAD_ARG, "a bad argument is still BAD_ARG");
    restart();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "the refused request did not lead to LOCKED");
    reset_in(ST_L);
    CHECK(f11(CFG_OP_SET_HOME, "Other", "otherpass1", NULL) == UPD_OK && nv_is("wifi", "ssid", "Other"), "LOCKED: allowed");
    reset_in(ST_S);
    CHECK(f11(CFG_OP_SET_HOME, "HomeNet", PW_HOME, NULL) == UPD_OK && nv_is("wifi", "ssid", "HomeNet"), "SET UP: allowed");

    SC("T8 frame 11 op 2 (access-point password): stored in every state; rules — length 8…63, bytes as 0.15.0; the published one and one equal to the admin one are ordinary values");
    for (int st = ST_S; st <= ST_L; st++) {
        reset_in(st);
        CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, kept) == UPD_OK && nv_is("espcfg", "ap_pass", PW_AP), "state %d: stored", st);
        CHECK(!mem_has(kept, sizeof(kept), PW_AP), "state %d: wiped", st);
        CHECK(f11(CFG_OP_SET_AP_PASS, NULL, "1234567", NULL) == UPD_E_BAD_ARG && f11(CFG_OP_SET_AP_PASS, NULL, "", NULL) == UPD_E_BAD_ARG &&
              nv_is("espcfg", "ap_pass", PW_AP), "state %d: 7 characters and none are refused (no \"open\" from the processor)", st);
        CHECK(f11(CFG_OP_SET_AP_PASS, NULL, AUTH_SETUP_PASS, NULL) == UPD_OK && nv_is("espcfg", "ap_pass", AUTH_SETUP_PASS),
              "state %d: the published password is the user's choice (project decision 2026-12-25)", st);
    }
    reset_in(ST_S);
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_ADMIN, NULL) == UPD_OK && nv_is("espcfg", "ap_pass", PW_ADMIN), "equal to the admin password — the user's choice");
    reset_in(ST_S);
    nv_put("espcfg", "ap_none", "yes");
    CHECK((fl() & (CFG_F_AP_NONE | CFG_F_ADMIN_NONE | CFG_F_AP_SET)) == CFG_F_AP_NONE, "stored choice of an open access point: flag 11 only (%08x)", fl());
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, NULL) == UPD_OK && nv_is("espcfg", "ap_pass", PW_AP) && nv_is("espcfg", "ap_none", NULL) &&
          !strcmp(NV_TRACE, "s:espcfg/ap_pass e:espcfg/ap_none "), "op 2 on an open access point: the password, then the choice erased: %s", NV_TRACE);
    CHECK((fl() & (CFG_F_AP_NONE | CFG_F_AP_SET)) == CFG_F_AP_SET, "… flag 1, not flag 11 (%08x)", fl());
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, "with space \x80\xFF ok", NULL) == UPD_OK, "space and bytes >= 0x80 — accepted as by 0.15.0");
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, "bad\x7F" "char-1", NULL) == UPD_E_BAD_ARG && f11(CFG_OP_SET_AP_PASS, NULL, "bad\x1F" "char-1", NULL) == UPD_E_BAD_ARG,
          "0x7F and 0x1F — refused as by 0.15.0");
    reset_in(ST_L_NOSTORE);
    CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, NULL) == UPD_E_WRITE, "no storage: WRITE");

    SC("T8 frame 11 op 4 (admin password): layout of op 2; rules; outside SET UP needs the access-point password first");
    reset_in(ST_S);
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, kept) == UPD_OK && nv_is("espcfg", "admin_pass", PW_ADMIN2), "SET UP: changed");
    CHECK(!strcmp(NV_TRACE, "s:espcfg/admin_pass "), "one key written: %s", NV_TRACE);
    CHECK(!mem_has(kept, sizeof(kept), PW_ADMIN2), "password wiped in the received buffer");
    CHECK(fl() & CFG_F_CHANGED, "restart needed");
    {   // the bytes of the request really are at +8 and +44
        uint8_t p[128] = {0};
        wr32(p, CFG_OP_SET_ADMIN_PASS); wr32(p + 8, 9); memcpy(p + 44, "Layout#44", 9); memset(p + 12, 'x', 32);
        CHECK(cfg_frame11(p, 108, 1, CB) == CFG_REPLY_LEN && rd32(CB + 12) == UPD_OK && nv_is("espcfg", "admin_pass", "Layout#44"), "layout +8, +44");
        wr32(p, CFG_OP_SET_ADMIN_PASS); wr32(p + 8, 9); memcpy(p + 44, "Short#107", 9);
        CHECK(cfg_frame11(p, 107, 1, CB) && rd32(CB + 12) == UPD_E_BAD_ARG && nv_is("espcfg", "admin_pass", "Layout#44"), "frame of 107 bytes — BAD_ARG");
        CHECK(!mem_has(p, sizeof(p), "Short#107"), "short frame: the password bytes are wiped all the same");
        wr32(p, CFG_OP_SET_ADMIN_PASS); wr32(p + 8, 65);
        CHECK(cfg_frame11(p, 128, 1, CB) && rd32(CB + 12) == UPD_E_BAD_ARG, "pass_len 65 — BAD_ARG");
    }
    reset_in(ST_S);
    nv_put("espcfg", "ap_pass", PW_AP);
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, "1234567", NULL) == UPD_E_BAD_ARG, "7 characters");
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, "with space1", NULL) == UPD_E_BAD_ARG, "a space");
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, "non-ascii\x80", NULL) == UPD_E_BAD_ARG, "byte 0x80");
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, "", NULL) == UPD_E_BAD_ARG, "none: no \"no login\" from the processor");
    CHECK(nv_is("espcfg", "admin_pass", PW_ADMIN) && !NV_TRACE[0], "refusals wrote nothing: %s", NV_TRACE);
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, AUTH_SETUP_PASS, NULL) == UPD_OK && f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_AP, NULL) == UPD_OK,
          "the published password and one equal to the access-point password are the user's choice");
    // a module without a login (the stored choice): flags, state JSON, and op 4 gives it a password
    reset_in(ST_N);
    nv_put("espcfg", "admin_none", "yes"); nv_put("espcfg", "ap_none", "yes");
    restart();
    CHECK(auth_state_now() == AUTH_SET_UP && auth_open(), "the stored choice \"no login\": SET UP, open");
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET | CFG_F_ADMIN_NONE | CFG_F_AP_NONE)) == (CFG_F_ADMIN_NONE | CFG_F_AP_NONE), "flags 10 and 11, not 7, 8, 9 (%08x)", fl());
    {
        char js[400];
        cfg_state_json(js, sizeof(js));
        CHECK(strstr(js, "\"admin_set\":false") && strstr(js, "\"admin_none\":true") && strstr(js, "\"ap_none\":true") && strstr(js, "\"setup_state\":\"set_up\""), "%s", js);
    }
    NV_TRACE[0] = 0;
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, NULL) == UPD_OK && !strcmp(NV_TRACE, "s:espcfg/admin_pass e:espcfg/admin_none "),
          "op 4 on a module without a login: the password, then the choice erased: %s", NV_TRACE);
    CHECK((fl() & (CFG_F_ADMIN_SET | CFG_F_ADMIN_NONE)) == CFG_F_ADMIN_SET && auth_open(), "flag 7 at once; no login asked until the restart");
    restart();
    CHECK(auth_state_now() == AUTH_SET_UP && !auth_open(), "after the restart the login is asked");
    reset_in(ST_S);
    nv_put("espcfg", "ap_pass", PW_AP);
    for (int st = ST_N; st <= ST_L; st++) {
        reset_in(st);
        CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN, kept) == UPD_E_STATE && nv_is("espcfg", "admin_pass", NULL) && !NV_TRACE[0],
              "state %d without an access-point password: STATE, nothing written", st);
        CHECK(!mem_has(kept, sizeof(kept), PW_ADMIN), "state %d: wiped on refusal", st);
        nv_put("espcfg", "ap_pass", "short");
        CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN, NULL) == UPD_E_STATE, "state %d with an invalid access-point password: STATE", st);
        CHECK(f11(CFG_OP_SET_AP_PASS, NULL, PW_AP, NULL) == UPD_OK && f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN, NULL) == UPD_OK, "state %d: op 2, then op 4", st);
        restart();
        CHECK(auth_state_now() == AUTH_SET_UP, "state %d: SET UP after the restart", st);
    }
    reset_in(ST_L_NOSTORE);
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN, NULL) != UPD_OK, "no storage: refused");

    SC("T8 frame 11 op 5 (reset): order — home network, admin password, access-point password; NEVER SET UP after the restart");
    reset_in(ST_S);
    nv_put("wifi", "ssid", "HomeNet"); nv_put("wifi", "pass", PW_HOME); nv_put("espcfg", "ap_pass", PW_AP);
    nv_put("fan", "pct", "40");
    {
        uint8_t p[16] = {0};
        wr32(p, CFG_OP_RESET);
        upd_cpu_frame();
        CHECK(cfg_frame11(p, 16, ++SEQ, CB) == CFG_REPLY_LEN && rd32(CB + 8) == CFG_OP_RESET && rd32(CB + 12) == UPD_OK, "frame of 16 bytes");
    }
    CHECK(!strcmp(NV_TRACE, "e:wifi/ssid e:wifi/pass e:espcfg/admin_pass e:espcfg/ap_pass "), "order: %s", NV_TRACE);
    CHECK(nv_is("wifi", "ssid", NULL) && nv_is("wifi", "pass", NULL) && nv_is("espcfg", "admin_pass", NULL) && nv_is("espcfg", "ap_pass", NULL), "four keys erased");
    CHECK(nv_is("fan", "pct", "40"), "other settings kept");
    CHECK((fl() & (ST_BITS | CFG_F_ADMIN_SET | CFG_F_CHANGED)) == CFG_F_CHANGED, "until the restart: still SET UP, restart needed (%08x)", fl());
    restart();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "NEVER SET UP after the restart");
    reset_in(ST_L);
    CHECK(f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_OK, "LOCKED: accepted");
    restart();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "LOCKED -> NEVER SET UP");
    reset_in(ST_N);
    CHECK(f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_OK && !(fl() & CFG_F_CHANGED), "NEVER SET UP: nothing to do, no restart needed");
    for (int i = 0; i < NV_MAX; i++) CHECK(!NV[i].used, "NEVER SET UP: NVS stays empty");
    reset_in(ST_L_NOSTORE);
    CHECK(f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_OK && NV_FORMATS == 1 && !strcmp(NV_TRACE, "F "), "no storage: the partition is formatted (%s)", NV_TRACE);
    restart();
    CHECK(auth_state_now() == AUTH_NEVER_SET_UP, "no storage -> NEVER SET UP");
    reset_in(ST_S);
    CHECK(f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_OK && NV_FORMATS == 0, "with storage the partition is never formatted");

    SC("T8 frame 11 op 5: an erase that fails stops the sequence — the admin password is never erased before the home network");
    for (int k = 0; k < 4; k++) {
        reset_in(ST_S);
        nv_put("wifi", "ssid", "HomeNet"); nv_put("wifi", "pass", PW_HOME); nv_put("espcfg", "ap_pass", PW_AP);
        nv_erase_fail_at = k;
        CHECK(f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_E_WRITE && NV_ERASES == k + 1, "erase %d fails: WRITE, %d erases", k, NV_ERASES);
        CHECK(k >= 2 ? nv_is("wifi", "ssid", NULL) : nv_is("espcfg", "admin_pass", PW_ADMIN), "erase %d fails: admin password kept while the home network is", k);
        restart();
        CHECK(auth_state_now() == (k <= 2 ? AUTH_SET_UP : AUTH_NEVER_SET_UP), "erase %d fails: state %d — never LOCKED", k, auth_state_now());
        invariant("op 5 failed");
    }

    SC("T8 frame 11 op 4, 5: refused during an update, on trial and during FPGA design load; write error — WRITE; NVS unchanged");
    reset_in(ST_S);
    nv_put("espcfg", "ap_pass", PW_AP);
    f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0");
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, NULL) == UPD_E_BUSY_UPDATE && f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_E_BUSY_UPDATE, "receiving");
    f10(UPD_OP_CANCEL, 0, 0, 0, NULL);
    F.pending = true;
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, NULL) == UPD_E_BUSY_UPDATE && f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_E_BUSY_UPDATE, "on trial");
    F.pending = false;
    F.fpga_busy = true;
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, NULL) == UPD_E_BUSY_FPGA && f11(CFG_OP_RESET, NULL, NULL, NULL) == UPD_E_BUSY_FPGA, "FPGA design load");
    F.fpga_busy = false;
    nv_fail = true;
    CHECK(f11(CFG_OP_SET_ADMIN_PASS, NULL, PW_ADMIN2, NULL) == UPD_E_WRITE, "NVS not written — WRITE");
    nv_fail = false;
    CHECK(nv_is("espcfg", "admin_pass", PW_ADMIN) && nv_is("espcfg", "ap_pass", PW_AP), "NVS unchanged");
    CHECK(f11(6, NULL, NULL, NULL) == UPD_E_BAD_ARG, "op 6 — unknown");
    invariant("cfg t8");
}


// M0-C (M0-A review, S-3): the second partition is erased sector by sector, each under its own lock (flash_op1 catches two operations
// under one); writes go only into erased space; lock not taken midway through a piece — the piece is not accepted, the erased state is
// remembered, a repeat of the same piece continues without a second erase; erase failure — WRITE, partition not selected.
// take_fail_after (declared next to the upd_port_flash_take stub): after how many successful takes to fail (−1 — never fail)
static void sc_sector_erase(void)
{
    SC("S-3: per-sector erase under its own lock; an 8 KB piece not on a boundary; lock failure midway through a piece; erase failure");
    reset_all();
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK, "begin");
    f9(IMG_LEN, 0, IMG_CRC, IMG, 1000);                       // first piece: begin (erases sector 0) + write
    CHECK(F.ota_begins == 1 && F.erased_sectors == 1 && F.wrote == 1000, "first piece: 1 sector erased (%d)", F.erased_sectors);
    f9(IMG_LEN, 1000, IMG_CRC, IMG + 1000, 8128);             // 1000..9128: sectors 1 and 2 — each separately
    CHECK(F.erased_sectors == 3 && F.wrote == 9128, "8 KB piece: 3 sectors erased in total (%d), written %u", F.erased_sectors, F.wrote);
    // lock not taken midway through a piece (after erasing sector 3): piece not accepted, repeat — without a second erase of sector 3
    F.fpga_busy = false;
    take_fail_after = 1;
    f9(IMG_LEN, 9128, IMG_CRC, IMG + 9128, 8128);             // 9128..17256: sectors 3, 4
    take_fail_after = -1;
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_RX && R_RXNEXT == 9128, "piece not accepted: rx_next %u", R_RXNEXT);
    CHECK(F.erased_sectors == 4 && F.wrote == 9128, "only sector 3 erased (%d), no write happened", F.erased_sectors);
    f9(IMG_LEN, 9128, IMG_CRC, IMG + 9128, 8128);
    CHECK(F.erased_sectors == 5 && F.wrote == 17256, "repeat: completed, sector 3 not erased a second time (%d)", F.erased_sectors);
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_READY, "READY after repeat (%u)", R_STATE);
    CHECK(F.erased_sectors == (int)((IMG_LEN + 4095) / 4096), "exactly %u sectors erased (%d)", (IMG_LEN + 4095) / 4096, F.erased_sectors);
    invariant("S-3 receive");
    // sector erase failure — FAILED WRITE, partition not selected
    reset_all();
    F.erase_fail_at = 5;
    CHECK(f10(UPD_OP_BEGIN, IMG_LEN, IMG_CRC, 0, "0.14.0") == UPD_OK, "begin");
    send_all(IMG, IMG_LEN, IMG_CRC, ~0u);
    f10(UPD_OP_STATE, 0, 0, 0, NULL);
    CHECK(R_STATE == UPD_FAILED && rd32(RB + 68) == UPD_E_WRITE && !F.boot_new && F.ota_aborts == 1, "erase failure — WRITE, %u", R_STATE);
    invariant("S-3 erase failure");
}
static void sc_json(void)
{
    char js[2048];
    SC("state JSON: fields \"waiting to be applied\", \"on trial\", \"apply over Wi-Fi allowed\"; quotes in the version are escaped");
    reset_all();
    static uint8_t b[50000];
    make_img(b, 50000, "0.1\"x\\y", 0x17, "dposesp", 99);
    uint32_t c = upd_port_crc32(0, b, 50000);
    upd_begin(UPD_SRC_HTTP, 50000, c, 0, "");
    for (uint32_t off = 0; off < 50000; off += 4096) upd_piece(UPD_SRC_HTTP, 50000, off, c, b + off, 50000 - off < 4096 ? 50000 - off : 4096);
    int n = upd_state_json(js, sizeof(js));
    CHECK(n > 0 && n < (int)sizeof(js) && strstr(js, "\"state\":\"ready\"") && strstr(js, "\"on_trial\":false") &&
          strstr(js, "\"wifi_apply_allowed\":") && strstr(js, "\"version\":\"0.1?x?y\""), "%s", js);
    CHECK(n < 650, "JSON fits in the 700-byte buffer of upd_esp.c (%d)", n);
}

int main(void)
{
    crc_init();
    F.part = malloc(PART);
    IMG_LEN = 1166832;                  // size of r8c dposesp.bin: larger than the 1 MB in-memory receive limit
    IMG = malloc(IMG_LEN); OLD = malloc(IMG_LEN);
    make_img(IMG, IMG_LEN, "0.14.0", 0x17, "dposesp", 1);
    OLD_LEN = 1100000;
    make_img(OLD, OLD_LEN, "0.13.11", 0x17, "dposesp", 2);
    IMG_CRC = upd_port_crc32(0, IMG, IMG_LEN);
    OLD_CRC = upd_port_crc32(0, OLD, OLD_LEN);
    printf("UPD_WIFI_APPLY=%d\n", UPD_WIFI_APPLY);
    sc_happy_cpu();
    sc_no_confirm();
    sc_cut_every_step();
    sc_bad_crc();
    sc_foreign();
    sc_same_trial_size();
    sc_pieces();
    sc_fuzz();
    sc_apply_rules();
    sc_link_rules();
    sc_http_path();
    sc_probe();
    sc_restart();
    sc_cfg();
    sc_cfg_t8();
    sc_json();
    sc_sector_erase();
    printf("%s: scenarios %d, checks %d, failures %d\n", fails ? "FAIL" : "OK", scen, checks, fails);
    return fails != 0;
}
