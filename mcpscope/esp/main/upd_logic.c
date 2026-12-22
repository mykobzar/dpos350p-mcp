// M0-B: ESP module firmware update — logic (per the ESP module spec §9.2, §9.3; layout ../FRAMES.md). No IDF and no pins.
// Rules:
//  - pieces are received only in order, straight into the second partition (image > 1 MB of receive memory); refusal before erasing: wrong chip,
//    not our image, "already installed" (length and CRC-32 of the running one), firmware on probation (the return point is in the second partition);
//  - end of receive: CRC-32 of the whole image and image verification; then "waiting to be applied" — the image is NOT applied;
//  - "apply" — via frame 10 from the processor (R-14) or over HTTP only as an exception (build flag, processor silent ≥ 60 s,
//    no FPGA design load); the length and CRC-32 in "apply" must match the received image;
//  - probe (rule (b) of spec §9.3): pieces are checked by CRC-32 in memory, nothing is written to flash, also allowed on probation.
#include <string.h>
#include <stdio.h>
#include "upd_logic.h"

static struct {
    int st, src, last_err;
    uint32_t len, crc, flags, rx_next, crc_run;
    char ver[32], run_ver[32];
    bool ota_open;                 // upd_port_ota_begin done, ota_end/abort not yet
    uint32_t erased;               // M0-S (review of M0-A, S-3): erased in the second partition from the start, bytes (multiple of UPD_SECTOR)
    bool run_known;
    uint32_t run_len, run_crc;
    int64_t last_piece_us, cpu_us; // cpu_us: the last valid processor frame (0 — none since startup)
    uint32_t ok, dup, gap, foreign, busy;
} U;

static const char *const s_err[] = {"OK", "BUSY_FPGA", "BUSY_OTHER", "TRIAL", "SIZE", "SAME", "CHIP", "IMAGE", "CRC",
                                    "VERIFY", "WRITE", "STATE", "MISMATCH", "NEED_DEVICE", "NOTHING", "BAD_ARG", "TIMEOUT",
                                    "NO_MEM", "CANCELLED", "BUSY_UPDATE"};
const char *upd_err_name(int c) { return c >= 0 && c < (int)(sizeof(s_err) / sizeof(s_err[0])) ? s_err[c] : "?"; }

static void copy_str(char *d, const char *s, size_t n)
{
    size_t i = 0;
    if (s)
        for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    memset(d + i, 0, n - i);
}

void upd_init(const char *run_ver)
{
    memset(&U, 0, sizeof(U));
    copy_str(U.run_ver, run_ver, sizeof(U.run_ver));
}

void upd_cpu_frame(void) { U.cpu_us = upd_port_now_us(); if (!U.cpu_us) U.cpu_us = 1; }

// "Processor not responding" (spec §9.3): not a single valid frame in the last 60 s. Silence counts only while the SPI link is listening,
// and the countdown does not start before the link starts: link not started (stopped by the PC command /api/spi/stop, device off or reset by
// /api/reset, supervision does not restart the link during an HTTP receive — s_ota_busy) — condition not met. Otherwise the PC could
// create the "silence" itself (review of M0-B, S-1). The link starts no earlier than 20 s after power-on — "since ESP module startup" is covered by this.
bool upd_cpu_quiet(void)
{
    int64_t link = upd_port_link_since_us();
    if (link < 0) return false;
    int64_t ref = U.cpu_us > link ? U.cpu_us : link;
    return upd_port_now_us() - ref >= UPD_QUIET_US;
}

bool upd_wifi_apply_allowed(void) { return UPD_WIFI_APPLY && upd_cpu_quiet() && !upd_port_fpga_busy(); }

static bool rx_state(int st) { return st == UPD_RX || st == UPD_PROBE_RX; }

static void drop_ota(void)
{
    if (U.ota_open) upd_port_ota_abort();
    U.ota_open = false;
    U.erased = 0;
}

static void fail(int code)
{
    drop_ota();
    U.st = UPD_FAILED;
    U.last_err = code;
    upd_port_log("update: refused %s (received %u of %u)", upd_err_name(code), (unsigned)U.rx_next, (unsigned)U.len);
}

// Abandoned receive (60 s without pieces) — TIMEOUT refusal; checked on every call.
static void tick(void)
{
    if (rx_state(U.st) && upd_port_now_us() - U.last_piece_us >= UPD_RX_IDLE_US) fail(UPD_E_TIMEOUT);
}

static bool same_session(int src, uint32_t len, uint32_t crc, uint32_t flags, const char *ver)
{
    char v[32];
    copy_str(v, ver, sizeof(v));
    return U.src == src && U.len == len && U.crc == crc && U.flags == flags && !memcmp(U.ver, v, sizeof(v)) &&
           (U.st == UPD_RX || U.st == UPD_READY || U.st == UPD_PROBE_RX || U.st == UPD_PROBE_OK);
}

int upd_begin(int src, uint32_t len, uint32_t crc, uint32_t flags, const char *ver)
{
    tick();
    const bool probe = flags & UPD_FL_PROBE;
    if (flags & ~UPD_FL_PROBE) return UPD_E_BAD_ARG;
    if (src == UPD_SRC_HTTP && probe) return UPD_E_BAD_ARG;          // probe — only the frame 9/10 path
    if (U.st == UPD_APPLYING) return UPD_E_STATE;                     // already restarting into the new one
    if (rx_state(U.st) && U.src != src) return UPD_E_BUSY_OTHER;      // receive in progress via another path
    if (same_session(src, len, crc, flags, ver)) return UPD_OK;       // repeated "begin" (reply lost): continue from rx_next
    if (upd_port_fpga_busy()) return UPD_E_BUSY_FPGA;
    if (!len) return UPD_E_SIZE;
    if (probe) {
        if (len > UPD_PROBE_MAX) return UPD_E_SIZE;
    } else {
        if (upd_port_pending()) return UPD_E_TRIAL;                   // on probation the second partition is the return point
        if (len > upd_port_part_size()) return UPD_E_SIZE;
        if (!U.run_known) U.run_known = upd_port_run_image(&U.run_len, &U.run_crc);
        if (U.run_known && len == U.run_len && crc == U.run_crc) return UPD_E_SAME;
    }
    drop_ota();                                                       // the previous receive or received image — discarded
    U.st = probe ? UPD_PROBE_RX : UPD_RX;
    U.src = src;
    U.len = len;
    U.crc = crc;
    U.flags = flags;
    copy_str(U.ver, ver, sizeof(U.ver));
    U.rx_next = 0;
    U.crc_run = 0;
    U.last_err = UPD_OK;
    U.ok = U.dup = U.gap = U.foreign = U.busy = 0;
    U.last_piece_us = upd_port_now_us();
    upd_port_log("update: start %s, %u bytes, crc %08x, version '%s', source %s", probe ? "probe" : "receive",
                 (unsigned)len, (unsigned)crc, U.ver, src == UPD_SRC_CPU ? "CPU" : "HTTP");
    return UPD_OK;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// First piece: checks before erasing. Layout — esp_image_header_t (24) + segment (8) + esp_app_desc_t.
static int head_check(const uint8_t *d, uint32_t n)
{
    if (n < UPD_HEAD || d[0] != 0xE9) return UPD_E_IMAGE;
    if ((uint16_t)(d[12] | d[13] << 8) != upd_port_chip_id()) return UPD_E_CHIP;
    if (rd32(d + 32) != 0xABCD5432u) return UPD_E_IMAGE;
    char proj[33], ver[33];
    memcpy(proj, d + 80, 32); proj[32] = 0;
    memcpy(ver, d + 48, 32); ver[32] = 0;
    if (strcmp(proj, UPD_PROJECT)) return UPD_E_IMAGE;
    if (U.ver[0] && strncmp(ver, U.ver, sizeof(U.ver))) return UPD_E_IMAGE;
    copy_str(U.ver, ver, sizeof(U.ver));
    return UPD_OK;
}

int upd_piece(int src, uint32_t total, uint32_t off, uint32_t crc_total, const uint8_t *d, uint32_t n)
{
    tick();
    if (!rx_state(U.st) || src != U.src || total != U.len || crc_total != U.crc || !n || off > U.len || n > U.len - off) {
        U.foreign++;
        return UPD_IGNORED;
    }
    if (off < U.rx_next) { U.dup++; return UPD_IGNORED; }
    if (off > U.rx_next) { U.gap++; return UPD_IGNORED; }
    U.last_piece_us = upd_port_now_us();
    if (U.st == UPD_RX) {
        if (off == 0) {
            int e = head_check(d, n);
            if (e) { fail(e); return e; }
        }
        // M0-S (review of M0-A, S-3): every flash operation — under its own lock and no longer than erasing one sector: begin
        // (erases the first sector), then erasing each next sector separately, then writing the piece (a write is shorter than
        // a sector erase). In between the ESP module answers the processor (spec §4). Lock not taken (FPGA design load, MISO window not
        // closed) — the piece is not accepted, the state does not change, the erased extent is remembered: the processor will resend this piece.
        int e = UPD_OK;
        if (!U.ota_open) {
            if (!upd_port_flash_take()) { U.busy++; return UPD_IGNORED; }
            if (upd_port_ota_begin()) e = UPD_E_WRITE;
            else { U.ota_open = true; U.erased = UPD_SECTOR; }
            upd_port_flash_give();
            if (e) { fail(e); return e; }
        }
        while (U.erased < off + n) {
            if (!upd_port_flash_take()) { U.busy++; return UPD_IGNORED; }
            e = upd_port_ota_erase(U.erased) ? UPD_E_WRITE : UPD_OK;
            upd_port_flash_give();
            if (e) { fail(e); return e; }
            U.erased += UPD_SECTOR;
        }
        if (!upd_port_flash_take()) { U.busy++; return UPD_IGNORED; }
        e = upd_port_ota_write(d, n) ? UPD_E_WRITE : UPD_OK;
        upd_port_flash_give();
        if (e) { fail(e); return e; }
    }
    U.crc_run = upd_port_crc32(U.crc_run, d, n);
    U.rx_next += n;
    U.ok++;
    if (U.rx_next < U.len) return UPD_OK;
    if (U.crc_run != U.crc) { fail(UPD_E_CRC); return UPD_E_CRC; }
    if (U.st == UPD_PROBE_RX) {
        U.st = UPD_PROBE_OK;
        upd_port_log("update: probe matched, %u bytes", (unsigned)U.len);
        return UPD_OK;
    }
    if (!upd_port_flash_take()) { fail(UPD_E_BUSY_FPGA); return UPD_E_BUSY_FPGA; }
    int e = upd_port_ota_end();
    upd_port_flash_give();
    U.ota_open = false;                                  // ota_end frees the handle on failure too
    if (e) {
        U.st = UPD_FAILED;
        U.last_err = UPD_E_VERIFY;
        upd_port_log("update: image failed the check");
        return UPD_E_VERIFY;
    }
    U.st = UPD_READY;
    upd_port_log("update: image '%s' accepted (%u bytes, crc %08x), waiting to be applied", U.ver, (unsigned)U.len, (unsigned)U.crc);
    return UPD_OK;
}

int upd_apply(int src, uint32_t len, uint32_t crc)
{
    tick();
    if (src == UPD_SRC_HTTP && !upd_wifi_apply_allowed()) return UPD_E_NEED_DEVICE;
    if (src != UPD_SRC_CPU && src != UPD_SRC_HTTP) return UPD_E_BAD_ARG;
    if (U.st == UPD_APPLYING) return len == U.len && crc == U.crc ? UPD_OK : UPD_E_MISMATCH;
    if (U.st != UPD_READY) return UPD_E_STATE;
    if (len != U.len || crc != U.crc) return UPD_E_MISMATCH;
    if (upd_port_fpga_busy() || !upd_port_flash_take()) return UPD_E_BUSY_FPGA;
    int e = upd_port_set_boot();
    upd_port_flash_give();
    if (e) { U.st = UPD_FAILED; U.last_err = UPD_E_WRITE; return UPD_E_WRITE; }
    U.st = UPD_APPLYING;
    upd_port_log("update: apply '%s' (%s), restarting for a trial", U.ver, src == UPD_SRC_CPU ? "CPU" : "Wi-Fi, exception");
    upd_port_restart();
    return UPD_OK;
}

int upd_confirm(int src)
{
    (void)src;
    tick();
    if (!upd_port_pending()) return UPD_E_NOTHING;
    if (!upd_port_flash_take()) return UPD_E_BUSY_FPGA;
    int e = upd_port_mark_valid();
    upd_port_flash_give();
    if (e) return UPD_E_WRITE;
    upd_port_log("update: firmware confirmed (%s)", src == UPD_SRC_CPU ? "CPU" : "HTTP");
    return UPD_OK;
}

int upd_cancel(int src)
{
    (void)src;
    tick();
    if (U.st == UPD_APPLYING) return UPD_E_STATE;
    if (U.st != UPD_IDLE) upd_port_log("update: cancelled");
    drop_ota();
    U.st = UPD_IDLE;
    U.src = UPD_SRC_NONE;
    U.rx_next = 0;
    return UPD_OK;
}

// M0.2 (No. 85; spec §9.2 "ESP module restart frame — since 0.14.3", 2026-11-27): conditions for frame 10 op 5.
// BUSY_UPDATE — a receive is in progress (via frames or HTTP), a probe, "apply", an image waiting to be applied or firmware on probation;
// BUSY_FPGA — an FPGA design load is in progress (s_fl_busy) or the button key is pressed (only the key may be holding the power, spec §5.3: esp_restart
// would release it — pins_release_shutdown); both busy — BUSY_UPDATE (same order as frame 11, cfg_logic.c guard).
// A probe that has already matched (PROBE_OK) is not "in progress": a restart loses nothing. tick() moves an abandoned receive (60 s) to FAILED.
// The restart is scheduled by upd_esp.c (upd_sl_frame → upd_restart_req): no earlier than 0.5 s after the reply, like restart_later.
int upd_restart_check(bool key_held, bool rx_busy)
{
    tick();
    if (rx_state(U.st) || U.st == UPD_READY || U.st == UPD_APPLYING || upd_port_pending() || rx_busy) return UPD_E_BUSY_UPDATE;
    if (upd_port_fpga_busy() || key_held) return UPD_E_BUSY_FPGA;
    return UPD_OK;
}

void upd_fail(int src, int code)
{
    if (rx_state(U.st) && U.src == src) fail(code);
}

int upd_state(void) { tick(); return U.st; }
int upd_state_peek(void) { return U.st; }
void upd_refresh_run(void) { if (!U.run_known) U.run_known = upd_port_run_image(&U.run_len, &U.run_crc); }
uint32_t upd_rx_next(void) { return U.rx_next; }
int upd_last_err(void) { return U.last_err; }

static uint32_t flags_now(void)
{
    uint32_t f = 0;
    if (upd_port_pending()) f |= UPD_F_TRIAL;
    if (upd_wifi_apply_allowed()) f |= UPD_F_WIFI_APPLY;
    if (UPD_WIFI_APPLY) f |= UPD_F_WIFI_BUILT;
    if (upd_cpu_quiet()) f |= UPD_F_CPU_QUIET;
    if (upd_port_fpga_busy()) f |= UPD_F_FPGA_BUSY;
    if (U.flags & UPD_FL_PROBE) f |= UPD_F_PROBE;
    if (U.run_known) f |= UPD_F_RUN_KNOWN;
    if (upd_port_link_since_us() >= 0) f |= UPD_F_LINK;
    return f;
}

static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

uint32_t upd_reply(uint8_t *out, uint32_t seq, uint32_t op, int result)
{
    int64_t now = upd_port_now_us();
    memset(out, 0, UPD_REPLY_LEN);
    const uint32_t w[19] = {UPD_REPLY_MAGIC, seq, op, (uint32_t)result, (uint32_t)U.st, U.rx_next, U.len, U.crc, flags_now(),
                            U.run_known ? U.run_len : 0, U.run_known ? U.run_crc : 0,
                            upd_port_pending() ? (uint32_t)(upd_port_trial_left_s() > 0 ? upd_port_trial_left_s() : 0) : 0,
                            (uint32_t)((U.cpu_us ? now - U.cpu_us : now) / 1000000), U.ok, U.dup, U.gap, U.foreign,
                            (uint32_t)U.last_err, (uint32_t)U.src};
    for (int i = 0; i < 19; i++) wr32(out + 4 * i, w[i]);
    memcpy(out + 76, U.ver, 32);
    memcpy(out + 108, U.run_ver, 32);
    wr32(out + 140, upd_port_crc32(0, out + 4, 136));
    return UPD_REPLY_LEN;
}

void upd_frame9(const uint8_t *p, uint32_t len)
{
    if (len < 13) { U.foreign++; return; }
    upd_piece(UPD_SRC_CPU, rd32(p), rd32(p + 4), rd32(p + 8), p + 12, len - 12);
}

uint32_t upd_frame10(const uint8_t *p, uint32_t len, uint32_t seq, uint8_t *out)
{
    uint32_t op = UPD_OP_STATE, a = 0, c = 0, fl = 0;
    char ver[33] = {0};
    if (len >= 16) { op = rd32(p); a = rd32(p + 4); c = rd32(p + 8); fl = rd32(p + 12); }
    if (len >= 48) memcpy(ver, p + 16, 32);
    int r;
    switch (op) {
    case UPD_OP_STATE: tick(); r = UPD_OK; break;
    case UPD_OP_BEGIN: r = upd_begin(UPD_SRC_CPU, a, c, fl, ver); break;
    case UPD_OP_APPLY: r = upd_apply(UPD_SRC_CPU, a, c); break;
    case UPD_OP_CONFIRM: r = upd_confirm(UPD_SRC_CPU); break;
    case UPD_OP_CANCEL: r = upd_cancel(UPD_SRC_CPU); break;
    default: r = UPD_E_BAD_ARG; break;   // M0.2: op 5 (restart) does not get here — upd_esp.c upd_sl_frame parses it
    }
    return upd_reply(out, seq, op, r);
}

static const char *const s_st[] = {"idle", "rx", "ready", "applying", "failed", "probe_rx", "probe_ok"};

// Version names come from the image header — only printable ASCII without quotes and backslash goes into JSON.
static void safe(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = (s[i] >= 32 && s[i] < 127 && s[i] != '"' && s[i] != '\\') ? s[i] : '?';
    d[i] = 0;
}

int upd_state_json(char *buf, size_t n)
{
    tick();
    char v[33], rv[33];
    safe(v, U.ver, sizeof(v));
    safe(rv, U.run_ver, sizeof(rv));
    int64_t now = upd_port_now_us();
    return snprintf(buf, n,
                    "\"state\":\"%s\",\"rx_next\":%u,\"len\":%u,\"crc\":\"%08x\",\"version\":\"%s\",\"source\":%d,"
                    "\"last_err\":\"%s\",\"on_trial\":%s,\"trial_left_s\":%d,\"wifi_apply_allowed\":%s,"
                    "\"wifi_exception_built\":%s,\"link_up\":%s,\"cpu_quiet\":%s,\"cpu_quiet_s\":%lld,\"fpga_busy\":%s,"
                    "\"running_version\":\"%s\",\"running_len\":%u,\"running_crc\":\"%08x\","
                    "\"pieces\":{\"ok\":%u,\"dup\":%u,\"gap\":%u,\"foreign\":%u,\"flash_busy\":%u}",
                    s_st[U.st], (unsigned)U.rx_next, (unsigned)U.len, (unsigned)U.crc, v, U.src, upd_err_name(U.last_err),
                    upd_port_pending() ? "true" : "false", upd_port_pending() ? upd_port_trial_left_s() : 0,
                    upd_wifi_apply_allowed() ? "true" : "false", UPD_WIFI_APPLY ? "true" : "false",
                    upd_port_link_since_us() >= 0 ? "true" : "false", upd_cpu_quiet() ? "true" : "false", (long long)((U.cpu_us ? now - U.cpu_us : now) / 1000000),
                    upd_port_fpga_busy() ? "true" : "false", rv, U.run_known ? (unsigned)U.run_len : 0,
                    U.run_known ? (unsigned)U.run_crc : 0, (unsigned)U.ok, (unsigned)U.dup, (unsigned)U.gap,
                    (unsigned)U.foreign, (unsigned)U.busy);
}
