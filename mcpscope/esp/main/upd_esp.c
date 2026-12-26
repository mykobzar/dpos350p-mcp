// M0-B: ESP module firmware update and settings — glue between the logic (upd_logic.c, cfg_logic.c) and IDF 5.5.6, the SPI link and HTTP.
// Included from main.c after fpgaspi.c (needs s_fl_busy, flash_wr_take, s_ota_pending, restart_later, s_sl_tx).
// No pins to the device here: not a single call of gpio_* / rtc_gpio_* / esp_rom_gpio_*; the MISO reply window is opened and closed by
// spilink.c (sl_frame), as for frames 2, 5, 8. Layout — ../FRAMES.md.
#include "upd_logic.h"
#include "cfg_logic.h"
#include <stdlib.h>
#include "esp_partition.h"

#define UPD_HTTP_MAX_US (600LL * 1000000)       // image receive over HTTP — no longer than 10 minutes
static SemaphoreHandle_t s_upd_mx;
static StaticSemaphore_t s_upd_mx_buf;
static volatile bool s_upd_cpu_pending;          // a valid frame arrived: account for it on the next entry into the logic (entry time —
                                                 // not earlier than the frame, so the "silence" can only be shorter)
static volatile uint32_t s_upd_link_ms;          // when the SPI link was started (ms since ESP module startup; spilink.c sl_start_locked)
static uint32_t s_upd_sl_stack_min = UINT32_MAX;  // the smallest stack headroom of the spilink task after frames 9–11, bytes
static uint32_t s_upd_run_stack_min = UINT32_MAX; // stack headroom of upd_run after computing the checksum of the running firmware, bytes
static uint32_t s_upd_lock_miss;
static esp_ota_handle_t s_upd_ota;
static const esp_partition_t *s_upd_dst;
static volatile bool s_run_done;
static uint32_t s_run_len, s_run_crc;

static bool upd_lock(TickType_t wait)
{
    if (!s_upd_mx || xSemaphoreTake(s_upd_mx, wait) != pdTRUE) { s_upd_lock_miss++; return false; }
    if (s_upd_cpu_pending) { s_upd_cpu_pending = false; upd_cpu_frame(); }
    return true;
}
static void upd_unlock(void) { xSemaphoreGive(s_upd_mx); }

// ---- port layer for the logic (upd_logic.h, cfg_logic.h) ----
int64_t upd_port_now_us(void) { return esp_timer_get_time(); }
uint32_t upd_port_crc32(uint32_t c, const uint8_t *p, size_t n) { return esp_rom_crc32_le(c, p, n); }
bool upd_port_fpga_busy(void) { return s_fl_busy; }
// −1: the link task is not running (stopped by a PC command, device off or reset, supervision waits for the end of an HTTP receive)
int64_t upd_port_link_since_us(void)
{
    if (!__atomic_load_n(&s_sl_task, __ATOMIC_SEQ_CST)) return -1;
    return (int64_t)s_upd_link_ms * 1000;
}
// spilink.c sl_start_locked — before creating the link task: the "silence" countdown restarts
static void upd_link_started(void) { s_upd_link_ms = (uint32_t)(esp_timer_get_time() / 1000); }
bool upd_port_flash_take(void)
{
    if (flash_wr_take()) return true;           // main.c: ESP module flash writes and FPGA design loads are mutually exclusive (0.13.9)
    s_grd_flash_busy++;
    return false;
}
void upd_port_flash_give(void) { flash_wr_give(); }
bool upd_port_pending(void) { return s_ota_pending; }
int upd_port_trial_left_s(void) { return OTA_CONFIRM_S - (int)(esp_timer_get_time() / 1000000); }
int upd_port_mark_valid(void)
{
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    if (e == ESP_OK) s_ota_pending = false;
    return e != ESP_OK;
}
uint32_t upd_port_part_size(void)
{
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL);
    return p ? p->size : 0;
}
uint16_t upd_port_chip_id(void) { return CONFIG_IDF_FIRMWARE_CHIP_ID; }

// Length of the running image (with checksum and hash — like the .bin file) and its CRC-32: "already installed" and the state (spec §9.3 step 1).
static bool upd_run_compute(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_partition_pos_t pos = {.offset = run->address, .size = run->size};
    esp_image_metadata_t md;
    if (esp_image_get_metadata(&pos, &md) != ESP_OK || !md.image_len || md.image_len > run->size) return false;
    uint8_t *b = malloc(4096);
    if (!b) return false;
    uint32_t c = 0;
    bool ok = true;
    for (uint32_t off = 0; ok && off < md.image_len; off += 4096) {
        uint32_t k = md.image_len - off < 4096 ? md.image_len - off : 4096;
        ok = esp_partition_read(run, off, b, k) == ESP_OK;
        if (ok) c = esp_rom_crc32_le(c, b, k);
    }
    free(b);
    if (!ok) return false;
    s_run_len = md.image_len;
    s_run_crc = c;
    s_run_done = true;
    return true;
}
bool upd_port_run_image(uint32_t *len, uint32_t *crc)
{
    if (!s_run_done && !upd_run_compute()) return false;
    *len = s_run_len;
    *crc = s_run_crc;
    return true;
}
int upd_port_ota_begin(void)
{
    s_upd_dst = esp_ota_get_next_update_partition(NULL);
    if (!s_upd_dst || s_upd_dst->erase_size != UPD_SECTOR) return 1;   // M0-S: per-sector erase is designed for 4 KB
    // M0-S (review of M0-A, S-3): size UPD_SECTOR — esp_ota_begin erases only the first sector (esp_ota_ops.c:189-199,
    // need_erase = false); each next sector is erased by upd_port_ota_erase in a separate call under its own lock
    // (upd_logic.c upd_piece). OTA_WITH_SEQUENTIAL_WRITES does not fit: esp_ota_write would erase inside the write all sectors
    // of a piece (frame 9 — up to 8 KB, two or three sectors) in one pause (esp_ota_ops.c:329-338). Abort — the partition is not selected.
    return esp_ota_begin(s_upd_dst, UPD_SECTOR, &s_upd_ota) != ESP_OK;
}
int upd_port_ota_erase(uint32_t off)
{
    return !s_upd_dst || off % UPD_SECTOR || off + UPD_SECTOR > s_upd_dst->size ||
           esp_partition_erase_range(s_upd_dst, off, UPD_SECTOR) != ESP_OK;
}
int upd_port_ota_write(const uint8_t *p, size_t n) { return esp_ota_write(s_upd_ota, p, n) != ESP_OK; }
int upd_port_ota_end(void) { return esp_ota_end(s_upd_ota) != ESP_OK; }   // verifies the image; the handle is always freed
void upd_port_ota_abort(void) { esp_ota_abort(s_upd_ota); }
int upd_port_set_boot(void) { return !s_upd_dst || esp_ota_set_boot_partition(s_upd_dst) != ESP_OK; }
void upd_port_restart(void) { xTaskCreate(restart_later, "rst", 2048, NULL, 5, NULL); }   // 0.13.11: waits for the end of an FPGA design load
// M0.2 (No. 85, spec §9.2): frame 10 op 5 "ESP module restart". Key pressed — s_btn_until_us (btn_press) or a Lin-5 command on the key
// (s_ln_cmd is set before enabling the output and cleared after disabling it) — the same thing pins_release_shutdown treats as a "restart
// with the key pressed".
static bool upd_key_held(void)
{
#ifdef PIN_BTN
    return s_btn_until_us != 0 || (s_ln_cmd & BIT(PIN_BTN));
#else
    return false;
#endif
}
// Restart after the reply to op 5: the reply goes out in the MISO window ≤ 20 ms (SL_WINDOW_US), which opens after returning from
// frame parsing — i.e. after this task is created. restart_later waits 500 ms; UPD_RST_EXTRA_MS = 100 ms more on top — so that
// 0.5 s is counted also from the latest read of the reply (500 + 100 − 20 = 580 ms ≥ 500). One task per ESP module startup:
// a repeated op 5 before the restart answers OK and creates no new task. Priority 5 is below the link task (19): the reply is not delayed.
#define UPD_RST_EXTRA_MS 100
static volatile bool s_upd_rst_req;
static void upd_restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(UPD_RST_EXTRA_MS));
    restart_later(arg);                         // 500 ms, then waits for the end of an FPGA design load (s_restart_wait), then esp_restart
}
static int upd_restart_req(void)
{
    if (s_upd_rst_req) return 0;
    if (xTaskCreate(upd_restart_task, "rst", 2048, NULL, 5, NULL) != pdPASS) return 1;
    s_upd_rst_req = true;
    return 0;
}
// Reply to op 5 (under upd_lock): conditions — upd_restart_check (upd_logic.c); the task was not created — NO_MEM (no restart).
static void upd_op5(uint32_t seq)
{
    int r = upd_restart_check(upd_key_held(), s_ota_busy);
    if (r == UPD_OK && upd_restart_req()) r = UPD_E_NO_MEM;
    if (r == UPD_OK) upd_port_log("module: restart by frame 10 op 5 (not earlier than 0.5 s after the reply)");
    upd_reply(s_sl_tx, seq, UPD_OP_RESTART, r);
}
void upd_port_log(const char *fmt, ...)
{
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", b);
}

bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len)
{
    nvs_handle_t h;
    buf[0] = 0;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_str(h, key, buf, &len) == ESP_OK;
    if (!ok) buf[0] = 0;
    nvs_close(h);
    return ok;
}
int cfg_port_read(const char *ns, const char *key, char *buf, size_t len)
{
    nvs_handle_t h;
    buf[0] = 0;
    esp_err_t e = nvs_open(ns, NVS_READONLY, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) return CFG_RD_ABSENT;      // no such namespace yet: nothing was ever stored in it
    if (e != ESP_OK) return CFG_RD_ERROR;
    e = nvs_get_str(h, key, buf, &len);
    nvs_close(h);
    if (e == ESP_OK) return CFG_RD_FOUND;
    buf[0] = 0;
    return e == ESP_ERR_NVS_NOT_FOUND ? CFG_RD_ABSENT : CFG_RD_ERROR;
}
int cfg_port_set(const char *ns, const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return 1;
    esp_err_t e = nvs_set_str(h, key, val);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e != ESP_OK;
}
int cfg_port_erase(const char *ns, const char *key)
{
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return 1;
    esp_err_t e = nvs_erase_key(h, key);
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e != ESP_OK;
}
// T8: frame 11 op 5 without storage. The caller (auth_reset) holds the flash lock. The state decided at start stays until the restart.
int cfg_port_nvs_format(void)
{
    esp_err_t e = nvs_flash_erase();
    if (e == ESP_OK) e = nvs_flash_init();
    return e != ESP_OK;
}
// T8: settings lock (cfg_logic.h). A mutex taken without waiting: the SPI link task must answer the processor, an HTTP request gets 409.
static SemaphoreHandle_t s_cfg_mx;
static StaticSemaphore_t s_cfg_mx_buf;
static uint32_t s_cfg_lock_miss;
bool cfg_port_lock(void)
{
    if (s_cfg_mx && xSemaphoreTake(s_cfg_mx, 0) == pdTRUE) return true;
    s_cfg_lock_miss++;
    return false;
}
void cfg_port_unlock(void) { xSemaphoreGive(s_cfg_mx); }
bool cfg_port_fpga_busy(void) { return s_fl_busy; }
bool cfg_port_flash_take(void) { return upd_port_flash_take(); }
void cfg_port_flash_give(void) { flash_wr_give(); }
bool cfg_port_update_busy(void)
{
    int st = upd_state_peek();
    return s_ota_pending || s_ota_busy || st == UPD_RX || st == UPD_READY || st == UPD_APPLYING;
}
// M1-B: network state for DSC1 (spec §2 "what is visible from outside"): mode, address (when online — own address in it; otherwise with the access point
// up — the access point address), signal level (only when online), protected operation, access point password from the settings. No passwords.
void cfg_port_net(struct cfg_net *n)
{
    n->sta_up = s_sta_connected;
    n->ap_on = s_ap_on;
    n->slot = 0;
    n->rssi = 0;
    n->ip = 0;
    portENTER_CRITICAL(&s_net_mux);
    n->mode = net_mode(&s_net, s_ap_on, s_home_set);
    portEXIT_CRITICAL(&s_net_mux);
    n->busy = net_busy_now() != 0;
    n->ap_pass_active = s_ap_ok && s_ap_pass_nvs;     // the access point (when up) — with the password from the settings
    esp_netif_ip_info_t ip;
    if (s_sta_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) n->rssi = ap.rssi;
        if (s_sta && esp_netif_get_ip_info(s_sta, &ip) == ESP_OK) n->ip = ip.ip.addr;
    } else if (s_ap_on && s_ap && esp_netif_get_ip_info(s_ap, &ip) == ESP_OK) {
        n->ip = ip.ip.addr;
    }
}
void cfg_port_log(const char *fmt, ...)
{
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", b);
}

// ---- startup (app_main, before the web server and the SPI link) ----
static void upd_run_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(3000));               // after the network starts
    if (upd_lock(portMAX_DELAY)) {
        upd_refresh_run();                          // checksum of the running firmware — in the state right away
        upd_unlock();
    }
    s_upd_run_stack_min = uxTaskGetStackHighWaterMark(NULL);
    vTaskDelete(NULL);
}
static void upd_boot_init(void)
{
    s_upd_mx = xSemaphoreCreateMutexStatic(&s_upd_mx_buf);
    s_cfg_mx = xSemaphoreCreateMutexStatic(&s_cfg_mx_buf);   // T8: before the web server and the SPI link
    upd_init(esp_app_get_description()->version);
    xTaskCreate(upd_run_task, "upd_run", 4096, NULL, 2, NULL);   // review: the estimate of 1 536 bytes without indirect calls — headroom
}

// ---- SPI link (calls from spilink.c sl_frame) ----
// Any valid frame (kinds 4, 6 — correct magic and length; others — correct CRC-32): clears "processor not responding". Without locking —
// called on every frame of the stream; accounted for on the next entry into the logic (upd_lock), with the entry time.
static void upd_cpu_seen(void) { s_upd_cpu_pending = true; }

// Stack headroom of the spilink task after the deepest paths (esp_ota_write/end, partition selection, confirmation, NVS) — in /api/status.
static void upd_stack_note(void)
{
    uint32_t w = uxTaskGetStackHighWaterMark(NULL);   // IDF: in bytes
    if (w < s_upd_sl_stack_min) s_upd_sl_stack_min = w;
}

// Frames 9, 10, 11 (p — the whole frame with the DSL1 header). true — the reply is in s_sl_tx, spilink.c opens the window.
static bool upd_sl_frame(uint8_t *p, uint32_t seq, uint32_t type, uint32_t len)
{
    uint8_t *d = p + 16;
    if (type == 11) {                                 // NVS is thread-safe; shared with the update logic — read only
        cfg_frame11(d, len, seq, s_sl_tx);
        upd_stack_note();
        return true;
    }
    // M0.2: op 5 — only with len ≥ 16 (shorter — "state", as in upd_frame10; loader spec §5.3.3 ESP_RESTART — exactly 16)
    const uint32_t op = type == 10 && len >= 16 ? d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24 : 0;
    // M1-A (spec §5.4 item 4, FRAMES.md §2): op 6 "release the key" — a command from the requester, intentional power-off (exception to rule
    // 5.3): unconditionally, before the update logic lock (an HTTP piece does not delay it). Reply DSU1, result 0; word 2 = 6.
    if (op == UPD_OP_KEY_RELEASE) {
        const bool was = btn_cmd_release();
        upd_port_log("module: frame 10 op 6 \"release key\" (was held: %d)", was);
        const bool lk = upd_lock(0);
        upd_reply(s_sl_tx, seq, UPD_OP_KEY_RELEASE, UPD_OK);   // without locking — like the BUSY_OTHER reply below (read only)
        if (lk) upd_unlock();
        return true;
    }
    if (!upd_lock(0)) {                               // an HTTP piece is in progress: the piece is not accepted (the processor will resend), a command — refused
        // M0.2: op 5 with the lock taken — BUSY_UPDATE if it is an HTTP receive (s_ota_busy), otherwise BUSY_OTHER, like the other ops
        if (type == 10) upd_reply(s_sl_tx, seq, len >= 4 ? d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24 : 0,
                                  op == UPD_OP_RESTART && s_ota_busy ? UPD_E_BUSY_UPDATE : UPD_E_BUSY_OTHER);
        return type == 10;
    }
    // T8 (return 2, §4 step 6): a trial firmware that came up LOCKED is not confirmed by the processor either. Nobody can log in to
    // it, so a confirmed one would stay locked with no return; refused, it goes back to the previous firmware by itself after 300 s
    // (monitor_task) or at the next reset. Result STATE (11); upd_logic.c is not touched.
    const uint32_t op10 = type == 10 && len >= 4 ? d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24 : 0;
    if (type == 9) upd_frame9(d, len);
    else if (op10 == UPD_OP_CONFIRM && auth_state_now() == AUTH_LOCKED) {
        upd_port_log("update: confirm refused — the module is locked (no admin password); the previous firmware returns by itself");
        upd_reply(s_sl_tx, seq, UPD_OP_CONFIRM, UPD_E_STATE);
    }
    else if (op == UPD_OP_RESTART) upd_op5(seq);     // M0.2 (No. 85): before upd_frame10 (there op 5 is BAD_ARG, as in 0.14.2)
    else upd_frame10(d, len, seq, s_sl_tx);
    upd_unlock();
    upd_stack_note();
    return type == 10;
}

// ---- HTTP ----
static int upd_http_code(int r)
{
    switch (r) {
    case UPD_OK: return 200;
    case UPD_E_SIZE: case UPD_E_CHIP: case UPD_E_IMAGE: case UPD_E_CRC: case UPD_E_VERIFY: case UPD_E_BAD_ARG: return 400;
    case UPD_E_WRITE: case UPD_E_NO_MEM: case UPD_E_TIMEOUT: case UPD_E_CANCELLED: return 500;
    default: return 409;
    }
}

static esp_err_t upd_http_reply(httpd_req_t *req, int r)
{
    char b[900];                                   // HTTP task stack (8 KB): internal memory is not used
    int n = snprintf(b, sizeof(b), "{\"result\":\"%s\",", upd_err_name(r));
    if (upd_lock(pdMS_TO_TICKS(2000))) {
        n += upd_state_json(b + n, sizeof(b) - n - 2);
        upd_unlock();
    } else n += snprintf(b + n, sizeof(b) - n - 2, "\"state\":\"locked\"");
    if (n > (int)sizeof(b) - 2) n = sizeof(b) - 2;
    b[n++] = '}';
    b[n] = 0;
    int code = upd_http_code(r);
    if (code != 200)
        httpd_resp_set_status(req, code == 400 ? "400 Bad Request" : code == 500 ? "500 Internal Server Error" : "409 Conflict");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, b, n);
}

static bool upd_q_u32(httpd_req_t *req, const char *key, uint32_t *v, int base)
{
    char q[96], s[16], *end;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK || httpd_query_key_value(q, key, s, sizeof(s)) != ESP_OK)
        return false;
    *v = strtoul(s, &end, base);
    return end != s && !*end;
}

// POST /update?crc=XXXXXXXX[&ver=…] — only receive into the second partition (spec §9.3 steps 2–4). Called from update_locked
// (main.c, under flash_wr_wrap and s_ota_busy, as in 0.13.11).
static esp_err_t upd_http_update(httpd_req_t *req)
{
    ps_activity();
    uint32_t crc, len = req->content_len > 0 ? (uint32_t)req->content_len : 0;
    char q[96], ver[33] = {0};
    if (!upd_q_u32(req, "crc", &crc, 16)) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need ?crc=<CRC-32 of the image, hex>");
    }
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) httpd_query_key_value(q, "ver", ver, sizeof(ver));
    int r = UPD_E_BUSY_OTHER;
    if (upd_lock(pdMS_TO_TICKS(2000))) {
        r = upd_begin(UPD_SRC_HTTP, len, crc, 0, ver);
        if (r == UPD_OK && (upd_state() != UPD_RX || upd_rx_next())) {   // the same image already received or started over HTTP: start over
            upd_cancel(UPD_SRC_HTTP);
            r = upd_begin(UPD_SRC_HTTP, len, crc, 0, ver);
        }
        upd_unlock();
    }
    if (r != UPD_OK) return upd_http_reply(req, r);
    static uint8_t buf[4096];
    uint32_t off = 0;
    // Receive time limit (review of M0-B): 60 s without data or 10 minutes in total — TIMEOUT; otherwise a hung connection would hold
    // s_ota_busy (and the ban on restarting the link, sleep, FPGA design load) forever.
    const int64_t t0 = esp_timer_get_time();
    int64_t t_data = t0;
    while (r == UPD_OK && off < len) {
        uint32_t want = len - off < sizeof(buf) ? len - off : sizeof(buf), got = 0;
        // the first piece — not shorter than UPD_HEAD (header check before the erase)
        uint32_t need = off == 0 ? (want < UPD_HEAD ? want : UPD_HEAD) : 1;
        bool late = false;
        do {
            int64_t now = esp_timer_get_time();
            if (now - t_data >= UPD_RX_IDLE_US || now - t0 >= UPD_HTTP_MAX_US) { late = true; got = 0; break; }
            int k = httpd_req_recv(req, (char *)buf + got, want - got);
            up_mem_note();
            if (k == HTTPD_SOCK_ERR_TIMEOUT) continue;
            if (k <= 0) { got = 0; break; }
            got += k;
            t_data = esp_timer_get_time();
        } while (got < need);
        if (!got) {
            if (upd_lock(portMAX_DELAY)) { upd_fail(UPD_SRC_HTTP, late ? UPD_E_TIMEOUT : UPD_E_CANCELLED); upd_unlock(); }
            if (late) return upd_http_reply(req, UPD_E_TIMEOUT);
            return ESP_FAIL;                          // connection dropped: the previous firmware, the partition is not selected
        }
        if (!upd_lock(pdMS_TO_TICKS(2000))) { r = UPD_E_BUSY_OTHER; break; }
        r = upd_piece(UPD_SRC_HTTP, len, off, crc, buf, got);
        if (r == UPD_IGNORED) { upd_fail(UPD_SRC_HTTP, UPD_E_WRITE); r = UPD_E_WRITE; }
        upd_unlock();
        off += got;
    }
    if (r == UPD_OK && upd_lock(pdMS_TO_TICKS(2000))) {
        if (upd_state() != UPD_READY) r = upd_last_err() ? upd_last_err() : UPD_E_STATE;
        upd_unlock();
    }
    return upd_http_reply(req, r);
}

// POST /api/ota/apply?len=N&crc=XXXXXXXX — only as the Wi-Fi exception (spec §9.3; build flag UPD_WIFI_APPLY).
static esp_err_t h_upd_apply(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    uint32_t len, crc;
    if (!upd_q_u32(req, "len", &len, 10) || !upd_q_u32(req, "crc", &crc, 16)) return upd_http_reply(req, UPD_E_BAD_ARG);
    int r = UPD_E_BUSY_OTHER;
    if (upd_lock(pdMS_TO_TICKS(2000))) {
        r = upd_apply(UPD_SRC_HTTP, len, crc);
        upd_unlock();
    }
    return upd_http_reply(req, r);
}

static esp_err_t h_upd_cancel(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    int r = UPD_E_BUSY_OTHER;
    if (upd_lock(pdMS_TO_TICKS(2000))) {
        r = upd_cancel(UPD_SRC_HTTP);
        upd_unlock();
    }
    return upd_http_reply(req, r);
}

static esp_err_t h_upd_state(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    return upd_http_reply(req, UPD_OK);
}

// /api/status: objects "upd" and "cfg" (no passwords: cfg_state_json gives only "set / not set").
static void upd_status_json(cJSON *j)
{
    char b[700];                                   // HTTP task stack
    b[0] = '{';
    int n = 1;
    if (upd_lock(pdMS_TO_TICKS(500))) {
        n += upd_state_json(b + n, sizeof(b) - n - 2);
        upd_unlock();
    }
    if (n > (int)sizeof(b) - 2) n = sizeof(b) - 2;
    b[n++] = '}';
    b[n] = 0;
    cJSON_AddRawToObject(j, "upd", b);
    b[0] = '{';
    n = 1 + cfg_state_json(b + 1, sizeof(b) - 3);
    if (n > (int)sizeof(b) - 2) n = sizeof(b) - 2;
    b[n++] = '}';
    b[n] = 0;
    cJSON_AddRawToObject(j, "cfg", b);
    cJSON *st = cJSON_AddObjectToObject(j, "upd_stack");   // the smallest stack headroom, bytes (−1 — not measured yet)
    cJSON_AddNumberToObject(st, "spilink_min_free", s_upd_sl_stack_min == UINT32_MAX ? -1 : (double)s_upd_sl_stack_min);
    cJSON_AddNumberToObject(st, "upd_run_min_free", s_upd_run_stack_min == UINT32_MAX ? -1 : (double)s_upd_run_stack_min);
}
