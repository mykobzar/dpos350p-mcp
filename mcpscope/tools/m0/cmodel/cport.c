// M0-V: replacement of the upd_port_* / cfg_port_* ports for building the ACTUAL main/upd_logic.c and main/cfg_logic.c (branch M0-b) into a shared
// library for the PC. This is not a copy of the logic: the logic is the firmware files; here only flash, NVS, time and test control knobs.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "upd_logic.h"
#include "cfg_logic.h"

static struct {
    int64_t now;
    int fpga_busy, flash_ok, pending, trial_left, setboot_fail, markvalid_fail, begin_fail, write_fail, end_fail;
    uint32_t part_size, run_len, run_crc;
    int run_ok, chip_id, flash_held;
    int restarts, setboots, marks, ota_begins, ota_writes, ota_ends, ota_aborts, flash_ok_nvs, erases;
    uint32_t wrote;
    uint8_t *part;
    int sta_up, ap_on;
    int64_t link_since;
} P = {.flash_ok = 1, .trial_left = 300, .part_size = 0x300000, .chip_id = 23, .run_ok = 1, .run_len = 1000, .run_crc = 0x1234, .link_since = 0};

static char LOG[1 << 16];
static size_t LOGN;
static struct { char ns[16], key[16], val[80]; int used; } NV[16];

static uint32_t crc_tab[256];
static int crc_ready;
uint32_t upd_port_crc32(uint32_t crc, const uint8_t *p, size_t n)
{
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_tab[i] = c; }
        crc_ready = 1;
    }
    crc = ~crc;
    while (n--) crc = crc_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
int64_t upd_port_now_us(void) { return P.now; }
bool upd_port_fpga_busy(void) { return P.fpga_busy; }
bool upd_port_flash_take(void) { if (!P.flash_ok || P.fpga_busy) return false; P.flash_held++; return true; }
void upd_port_flash_give(void) { P.flash_held--; }
bool upd_port_pending(void) { return P.pending; }
int upd_port_trial_left_s(void) { return P.trial_left; }
int upd_port_mark_valid(void) { P.marks++; if (P.markvalid_fail) return 1; P.pending = 0; return 0; }
uint32_t upd_port_part_size(void) { return P.part_size; }
uint16_t upd_port_chip_id(void) { return (uint16_t)P.chip_id; }
bool upd_port_run_image(uint32_t *len, uint32_t *crc) { if (!P.run_ok) return false; *len = P.run_len; *crc = P.run_crc; return true; }
static uint8_t s_er[0x300000 / 4096];   // M0-S (S-3): erased sectors - writes only into erased ones
int upd_port_ota_begin(void)
{
    P.ota_begins++;
    if (P.begin_fail) return 1;
    if (!P.part) P.part = malloc(0x300000);
    P.wrote = 0;
    memset(s_er, 0, sizeof(s_er));
    s_er[0] = 1;                          // esp_ota_begin(…, UPD_SECTOR) erases the first sector
    return 0;
}
int upd_port_ota_erase(uint32_t off)      // M0-S: one sector under its own lock (upd_logic.c upd_piece)
{
    if (!P.flash_held || off % 4096 || off >= 0x300000) return 1;
    s_er[off / 4096] = 1;
    P.erases++;
    return 0;
}
int upd_port_ota_write(const uint8_t *p, size_t n)
{
    P.ota_writes++;
    if (P.write_fail || P.wrote + n > 0x300000) return 1;
    for (uint32_t s = P.wrote / 4096; s * 4096 < P.wrote + n; s++)
        if (!s_er[s]) return 1;           // write into a non-erased sector - logic error
    memcpy(P.part + P.wrote, p, n);
    P.wrote += (uint32_t)n;
    return 0;
}
int upd_port_ota_end(void) { P.ota_ends++; return P.end_fail; }
void upd_port_ota_abort(void) { P.ota_aborts++; }
int upd_port_set_boot(void) { P.setboots++; return P.setboot_fail; }
void upd_port_restart(void) { P.restarts++; }
int64_t upd_port_link_since_us(void) { return P.link_since; }
void upd_port_log(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(LOG + LOGN, sizeof(LOG) - LOGN, fmt, ap);
    va_end(ap);
    if (n > 0 && LOGN + n + 2 < sizeof(LOG)) { LOGN += n; LOG[LOGN++] = '\n'; LOG[LOGN] = 0; }
}
void cfg_port_log(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(LOG + LOGN, sizeof(LOG) - LOGN, fmt, ap);
    va_end(ap);
    if (n > 0 && LOGN + n + 2 < sizeof(LOG)) { LOGN += n; LOG[LOGN++] = '\n'; LOG[LOGN] = 0; }
}
static int nv_find(const char *ns, const char *key)
{
    for (int i = 0; i < 16; i++) if (NV[i].used && !strcmp(NV[i].ns, ns) && !strcmp(NV[i].key, key)) return i;
    return -1;
}
bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len)
{
    int i = nv_find(ns, key);
    buf[0] = 0;
    if (i < 0) return false;
    strncpy(buf, NV[i].val, len - 1); buf[len - 1] = 0;
    return true;
}
int cfg_port_set(const char *ns, const char *key, const char *val)
{
    if (P.flash_ok_nvs) return 1;
    int i = nv_find(ns, key);
    if (i < 0) for (i = 0; i < 16 && NV[i].used; i++) ;
    if (i >= 16) return 1;
    NV[i].used = 1; strncpy(NV[i].ns, ns, 15); strncpy(NV[i].key, key, 15); strncpy(NV[i].val, val, 79);
    return 0;
}
int cfg_port_erase(const char *ns, const char *key)   // T8: the storage that refuses writes refuses erases too
{
    if (P.flash_ok_nvs) return 1;
    int i = nv_find(ns, key);
    if (i >= 0) NV[i].used = 0;
    return 0;
}
int cfg_port_nvs_format(void) { memset(NV, 0, sizeof(NV)); return 0; }   // T8: frame 11 op 5 without storage
bool cfg_port_fpga_busy(void) { return P.fpga_busy; }
#ifndef CPORT_BEFORE_0160          // sources older than 0.16.0 (the rehearsal of an update from 0.15.0) have no such function; set by upd_model.build
int cfg_port_read(const char *ns, const char *key, char *buf, size_t len) { return cfg_port_get(ns, key, buf, len) ? CFG_RD_FOUND : CFG_RD_ABSENT; }   // T8
#endif
// The stored settings as they are, for a test that carries them from one firmware model to the next one (a module restart).
// t_nv_get(i): entry i -> 1 and its namespace, key and value, or 0. t_nv_put: writes regardless of the "storage refuses" knob.
int t_nv_get(int i, char *ns, char *key, char *val)
{
    if (i < 0 || i >= 16 || !NV[i].used) return 0;
    strcpy(ns, NV[i].ns); strcpy(key, NV[i].key); strcpy(val, NV[i].val);
    return 1;
}
void t_nv_put(const char *ns, const char *key, const char *val)
{
    int f = P.flash_ok_nvs;
    P.flash_ok_nvs = 0;
    cfg_port_set(ns, key, val);
    P.flash_ok_nvs = f;
}
bool cfg_port_lock(void) { return true; }   // T8: settings lock — one thread in the model
void cfg_port_unlock(void) {}
bool cfg_port_flash_take(void) { return upd_port_flash_take(); }
void cfg_port_flash_give(void) { upd_port_flash_give(); }
bool cfg_port_update_busy(void)    // as upd_esp.c: s_ota_pending || s_ota_busy(0) || RX / READY / APPLYING
{
    int st = upd_state_peek();
    return P.pending || st == UPD_RX || st == UPD_READY || st == UPD_APPLYING;
}
void cfg_port_net(struct cfg_net *n) { n->sta_up = P.sta_up; n->ap_on = P.ap_on; n->slot = 1; n->rssi = -50; n->ip = 0x0100a8c0; }

// ---- test knobs
void t_set(const char *name, int64_t v)
{
#define F(x) if (!strcmp(name, #x)) { P.x = v; return; }
    F(now) F(fpga_busy) F(flash_ok) F(pending) F(trial_left) F(setboot_fail) F(markvalid_fail) F(begin_fail) F(write_fail) F(end_fail)
    F(part_size) F(run_len) F(run_crc) F(run_ok) F(chip_id) F(flash_ok_nvs) F(sta_up) F(ap_on) F(link_since)
}
int64_t t_get(const char *name)
{
#define G(x) if (!strcmp(name, #x)) return P.x;
    G(restarts) G(setboots) G(marks) G(ota_begins) G(ota_writes) G(ota_ends) G(ota_aborts) G(flash_held) G(wrote) G(erases)
    return -1;
}
void t_part(uint8_t *out, uint32_t n) { if (P.part) memcpy(out, P.part, n); }
const char *t_log(void) { return LOG; }
