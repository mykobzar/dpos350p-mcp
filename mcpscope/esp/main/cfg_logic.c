// M0-B: ESP module settings via frame 11 (per the ESP module spec). Storage — namespace "wifi", keys "ssid", "pass" (home network, main.c
// nvs_get_home). The own access point password — "espcfg"/"ap_pass": the network takes it at startup (main.c wifi_start).
// T8: no password comes from the build; the admin password — "espcfg"/"admin_pass"; rules, state and the order of writes — auth_logic.c.
// The network does not change right away: from the next startup (FRAMES.md §4).
#include <string.h>
#include <stdio.h>
#include "cfg_logic.h"
#include "auth_logic.h"
#include "upd_logic.h"                 // result codes — shared with frame 10

int cfg_guard(void)
{
    if (cfg_port_update_busy()) return UPD_E_BUSY_UPDATE;   // the network does not change until confirmation (per the ESP module spec, S7)
    if (cfg_port_fpga_busy() || !cfg_port_flash_take()) return UPD_E_BUSY_FPGA;
    return UPD_OK;
}

static bool printable(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 32 || (unsigned char)s[i] == 127) return false;
    return true;
}

int cfg_set_home(const char *ssid, size_t ssid_len, const char *pass, size_t pass_len)
{
    if (ssid_len < 1 || ssid_len > 32 || memchr(ssid, 0, ssid_len)) return UPD_E_BAD_ARG;
    if (pass_len > 64 || (pass_len && pass_len < 8) || memchr(pass, 0, pass_len) || !printable(pass, pass_len))
        return UPD_E_BAD_ARG;
    // T8 §3.3: a home network without an admin password would turn NEVER SET UP into LOCKED at the next start.
    if (auth_state_now() == AUTH_NEVER_SET_UP) return UPD_E_STATE;
    // The same after a reset (op 5) that still waits for its restart: SET UP by the start, no admin password in the storage any more.
    if (auth_state_now() == AUTH_SET_UP && !auth_choice_stored()) return UPD_E_STATE;
    int e = cfg_guard();
    if (e) return e;
    char s[33], p[65];
    memcpy(s, ssid, ssid_len); s[ssid_len] = 0;
    memcpy(p, pass, pass_len); p[pass_len] = 0;
    e = cfg_port_set("wifi", "ssid", s) || cfg_port_set("wifi", "pass", p) ? UPD_E_WRITE : UPD_OK;
    auth_wipe(p, sizeof(p));
    cfg_port_flash_give();
    if (!e) auth_mark_changed();
    cfg_port_log("settings: home network '%s' %s (takes effect after a restart)", s, e ? "not saved" : "saved");
    return e;
}

int cfg_set_ap_pass(const char *pass, size_t pass_len)
{
    return auth_set_ap_frame(pass, pass_len);   // T8: rules of §3.1 — auth_logic.c
}

int cfg_forget_home(void)
{
    int e = cfg_guard();
    if (e) return e;
    int a = cfg_port_erase("wifi", "ssid"), b = cfg_port_erase("wifi", "pass");
    cfg_port_flash_give();
    e = a || b ? UPD_E_WRITE : UPD_OK;
    if (!e) auth_mark_changed();
    cfg_port_log("settings: home network %s", e ? "not forgotten" : "forgotten (takes effect after a restart)");
    return e;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static uint32_t flags_now(char *home, size_t home_len)
{
    char tmp[65];
    struct cfg_net n = {0};
    uint32_t f = 0;
    if (cfg_port_get("wifi", "ssid", home, home_len) && home[0]) f |= CFG_F_HOME;
    else home[0] = 0;
    if (cfg_port_get("espcfg", "ap_pass", tmp, sizeof(tmp)) && tmp[0]) f |= CFG_F_AP_SET;   // only present/absent
    auth_wipe(tmp, sizeof(tmp));
    cfg_port_net(&n);
    if (n.sta_up) f |= CFG_F_STA_UP;
    if (n.ap_on) f |= CFG_F_AP_ON;
    if (n.ap_pass_active) f |= CFG_F_AP_ACTIVE;
    if (n.busy || cfg_port_update_busy() || cfg_port_fpga_busy()) f |= CFG_F_BUSY;   // S7
    if (auth_changed()) f |= CFG_F_CHANGED;                                          // settings changed after startup
    if (auth_admin_stored()) f |= CFG_F_ADMIN_SET;                                   // T8: only present/absent
    if (auth_admin_none_stored()) f |= CFG_F_ADMIN_NONE;                             // project decision 2026-12-25: stored "no login"
    if (auth_ap_none_stored()) f |= CFG_F_AP_NONE;                                   // stored "open access point"
    if (auth_state_now() == AUTH_NEVER_SET_UP) f |= CFG_F_NEVER_SET;
    if (auth_state_now() == AUTH_LOCKED) f |= CFG_F_LOCKED;
    return f;
}

uint32_t cfg_frame11(uint8_t *p, uint32_t len, uint32_t seq, uint8_t *out)
{
    uint32_t op = len >= 4 ? rd32(p) : CFG_OP_STATE;
    int r = UPD_OK;
    // T8: the whole of a changing operation (read, check, write) under the settings lock; taken by an HTTP request — refusal, no wait.
    const bool change = op >= CFG_OP_SET_HOME && op <= CFG_OP_RESET;
    const bool locked = change && cfg_port_lock();
    if (change && !locked) r = UPD_E_BUSY_OTHER;
    else if (op == CFG_OP_SET_HOME || op == CFG_OP_SET_AP_PASS || op == CFG_OP_SET_ADMIN_PASS) {
        if (len < CFG_REQ_LEN) r = UPD_E_BAD_ARG;
        else {
            uint32_t sl = rd32(p + 4), pl = rd32(p + 8);
            if (sl > 32 || pl > 64) r = UPD_E_BAD_ARG;
            else if (op == CFG_OP_SET_HOME) r = cfg_set_home((const char *)p + 12, sl, (const char *)p + 44, pl);
            else if (op == CFG_OP_SET_AP_PASS) r = cfg_set_ap_pass((const char *)p + 44, pl);
            else r = auth_set_admin_frame((const char *)p + 44, pl);
        }
    } else if (op == CFG_OP_FORGET_HOME) r = cfg_forget_home();
    else if (op == CFG_OP_RESET) r = auth_reset();
    else if (op != CFG_OP_STATE) r = UPD_E_BAD_ARG;
    if (locked) cfg_port_unlock();
    if (op == CFG_OP_SET_HOME || op == CFG_OP_SET_AP_PASS || op == CFG_OP_SET_ADMIN_PASS) {
        uint32_t end = len < CFG_REQ_LEN ? len : CFG_REQ_LEN;   // password (bytes 44…107) in the received buffer — wipe it, refused or not
        if (end > 44) memset(p + 44, 0, end - 44);
    }

    char home[36] = {0};
    struct cfg_net n = {0};
    memset(out, 0, CFG_REPLY_LEN);
    uint32_t f = flags_now(home, sizeof(home));
    cfg_port_net(&n);
    wr32(out, CFG_REPLY_MAGIC); wr32(out + 4, seq); wr32(out + 8, op); wr32(out + 12, (uint32_t)r); wr32(out + 16, f);
    wr32(out + 20, (uint32_t)n.rssi); wr32(out + 24, n.ip); wr32(out + 28, (uint32_t)n.mode);
    memcpy(out + 32, home, 36);
    wr32(out + 68, upd_port_crc32(0, out + 4, 64));
    return CFG_REPLY_LEN;
}

int cfg_state_json(char *buf, size_t n)
{
    char home[36] = {0}, h[36];
    uint32_t f = flags_now(home, sizeof(home));
    size_t i = 0;
    for (; home[i] && i + 1 < sizeof(h); i++) h[i] = (home[i] >= 32 && home[i] < 127 && home[i] != '"' && home[i] != '\\') ? home[i] : '?';
    h[i] = 0;
    return snprintf(buf, n,
                    "\"home_configured\":%s,\"home_ssid\":\"%s\",\"ap_pass_set\":%s,\"ap_pass_active\":%s,"
                    "\"changed_restart_needed\":%s,\"protected\":%s,\"admin_set\":%s,\"admin_none\":%s,\"ap_none\":%s,"
                    "\"setup_state\":\"%s\"",
                    f & CFG_F_HOME ? "true" : "false", h, f & CFG_F_AP_SET ? "true" : "false",
                    f & CFG_F_AP_ACTIVE ? "true" : "false", f & CFG_F_CHANGED ? "true" : "false", f & CFG_F_BUSY ? "true" : "false",
                    f & CFG_F_ADMIN_SET ? "true" : "false", f & CFG_F_ADMIN_NONE ? "true" : "false",
                    f & CFG_F_AP_NONE ? "true" : "false", auth_state_name(auth_state_now()));
}
