// Loading our own FPGA design over JTAG, into SRAM only (FPGA research plan, stage 3). Included from main.c after jtag_read_op.
//
// Rules, they must not be changed:
// - commands only from the fl_ir() whitelist: FPGA flash writes (0x71, 0x75 and the like) are not here and never will be;
// - a load needs two steps: /api/fpga/arm (5-minute window) and /api/fpga/load with the same CRC that /api/fpga/upload returned;
// - the file is checked: the header must contain our FPGA ID code 0x1100481B.
// Order per UG290 §7.2 (SRAM Configuration, Erasing SRAM), cross-checked with openFPGALoader. Return to the stock design: 0x3C or power-off.
#include "soc/gpio_reg.h"
#include "esp_rom_crc.h"

#define FL_MAX        (1024 * 1024)
#define FL_ARM_US     (5 * 60 * 1000000LL)
#define FL_ST_CRC_ERR  BIT(0)
#define FL_ST_BAD_CMD  BIT(1)
#define FL_ST_ID_FAIL  BIT(2)
#define FL_ST_DONE     BIT(13)
#define FL_ST_ERASED   BIT(5)
#define FL_ST_EDIT     BIT(7)

static uint8_t *s_fl_buf;
static size_t s_fl_len;
static uint32_t s_fl_crc;
static int64_t s_fl_armed_until;
static uint32_t s_fl_st_before, s_fl_st_after;
static int s_fl_ms;
static uint32_t s_fl_user;
static volatile bool s_fl_touched;   // 0.13.8: fl_load reached ConfigEnable — the stock design may have been stopped/erased

// 0.13.8: the device is powering off (the fpgaspi.c watcher set s_fl_abort) or RESET = 0 right now — do not drive JTAG any further.
// The instantaneous level is stricter than the watcher filter (2 ms): noise on RESET only aborts the load, fs_task will restore the stock design.
// 0.13.9 (review of 460b566): the abort "sticks" (s_fl_cut) until the next fl_load — after it fl_load does not drive a single clock:
// otherwise after leaving fl_shift in the middle of Shift-DR (RESET 1 again) the next step would run with a desynchronised TAP state machine.
// An abort is possible only in Run-Test/Idle (between steps, in the erase clocks) or in Shift-DR (fl_shift): fl_ir/fl_dr32/jtag_read_op
// always run to the end.
static volatile bool s_fl_cut;
static bool fl_off(void)
{
    // M0-S (M-1): the RESET interrupt has already disabled the outputs of the current JTAG operation (lines.c ln_reset_isr; the flag of a previous, already
    // released operation does not count — it is cleared by the next jtag_lines_take)
    const bool isr_cut = s_ln_jtag_abort && (s_ln_cmd & LN_JTAG);
    if (!s_fl_cut && (s_fl_abort || isr_cut || !gpio_get_level(PIN_RESET))) s_fl_cut = true;
    return s_fl_cut;
}

// 0.13.9: pause of ms milliseconds checking RESET every 1 ms (FreeRTOS tick, CONFIG_FREERTOS_HZ = 1000); false — RESET = 0, pause aborted.
static bool fl_wait_on(int ms)
{
    for (int i = 0; i < ms; i++) {
        if (!gpio_get_level(PIN_RESET)) return false;
        vTaskDelay(1);
    }
    return gpio_get_level(PIN_RESET);
}

static bool fl_op_ok(int op)
{
    switch (op) {
    case 0x15:   // ConfigEnable
    case 0x05:   // EraseSRAM
    case 0x02:   // Noop
    case 0x09:   // SRAM Erase Done
    case 0x3A:   // ConfigDisable
    case 0x12:   // Address Initialize
    case 0x17:   // Transfer Configuration Data, goes to SRAM
    case 0x3C:   // Reprogram: load the stock design from flash
    case 0x41:   // status read
    case 0x0A:   // USERCODE write, only in the working design, like openFPGALoader
    case 0x08:   // end of USERCODE write
        return true;
    }
    return false;
}

// From Run-Test/Idle to Run-Test/Idle. Does not execute a foreign command.
static bool fl_ir(int op)
{
    if (!fl_op_ok(op)) return false;
    jtag_tick(1, 1); jtag_tick(1, 1); jtag_tick(0, 1); jtag_tick(0, 1);   // Shift-IR
    for (int i = 0; i < 8; i++) jtag_tick(i == 7, (op >> i) & 1);
    jtag_tick(1, 1); jtag_tick(0, 1);
    for (int i = 0; i < 6; i++) jtag_tick(0, 1);   // without these clocks the command is not applied (openFPGALoader, send_command)
    return true;
}

// From Run-Test/Idle: 32 DR bits LSB first, back to Run-Test/Idle. Does not reset the TAP.
static uint32_t fl_dr32(uint32_t out)
{
    uint32_t in = 0;
    jtag_tick(1, 1); jtag_tick(0, 1); jtag_tick(0, 1);
    for (int i = 0; i < 32; i++) {
        esp_rom_delay_us(JTAG_HALF_US);
        in |= (uint32_t)gpio_get_level(PIN_TDO) << i;
        jtag_tick(i == 31, (out >> i) & 1);
    }
    jtag_tick(1, 1); jtag_tick(0, 1);
    return in;
}

static uint32_t fl_status(void)
{
    fl_ir(0x41);
    return fl_dr32(0xFFFFFFFF);
}

static bool fl_poll(uint32_t mask, uint32_t val, int ms)
{
    for (int i = 0; i < ms && !fl_off(); i++) {     // 0.13.7/0.13.8: the device powered off — stop polling
        if ((fl_status() & mask) == val) return true;
        esp_rom_delay_us(1000);
    }
    return false;
}

static bool fl_cfg_on(void)
{
    fl_ir(0x15);
    return fl_poll(FL_ST_EDIT, FL_ST_EDIT, 100);
}

static bool fl_cfg_off(void)
{
    fl_ir(0x3A); fl_ir(0x02);
    return fl_poll(FL_ST_EDIT, 0, 100);
}

// Data MSB first (UG290: "from the MSB"). GPIO directly: about 1 MHz, a pause on an interrupt does not hurt TCK.
// 0.13.8: every 64 bytes (≈ 0.5 ms of clocks) — fl_off() check; power-off — abort without leaving Shift-DR (not a single clock more).
// 0.13.9: false — aborted (s_fl_cut is set, the TAP state machine stayed in Shift-DR).
static bool fl_shift(const uint8_t *p, size_t n)
{
    const uint32_t tck = BIT(PIN_TCK), tms = BIT(PIN_TMS), tdi = BIT(PIN_TDI);
    jtag_tick(1, 1); jtag_tick(0, 1); jtag_tick(0, 1);                    // Shift-DR
    for (size_t i = 0; i < n; i++) {
        uint8_t b = p[i];
        if ((i & 63) == 63) {
            if (fl_off()) return false;                                  // 0.13.7–0.13.9: the device powered off in the middle of the write
            if ((i & 4095) == 4095) taskYIELD();
        }
        for (int k = 7; k >= 0; k--) {
            if (i == n - 1 && k == 0) REG_WRITE(GPIO_OUT_W1TS_REG, tms);  // last bit: Exit1-DR
            REG_WRITE((b >> k) & 1 ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, tdi);
            REG_WRITE(GPIO_OUT_W1TS_REG, tck);
            esp_rom_delay_us(0);
            REG_WRITE(GPIO_OUT_W1TC_REG, tck);
        }
    }
    jtag_tick(1, 1); jtag_tick(0, 1);                                     // Update-DR, Run-Test/Idle
    return true;
}

static uint32_t fl_read32(int op)
{
    uint8_t b[4];
    if (!gpio_get_level(PIN_RESET)) return 0;   // 0.13.8: device off — do not drive the JTAG lines onto an unpowered FPGA
    s_jtag_half = JTAG_HALF_US;
    jtag_read_op(op, 32, 0, b);
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

// usercode: the checksum from the .fs file; it shows that exactly this design is loaded (Done also remains from the stock one).
// 0.13.8: before every JTAG step — fl_off() (FL_OFF_GOTO): power-off — straight to done, not a single clock more.
// 0.13.9: on an abort always e = FL_CUT (not NULL); after done with s_fl_cut — not a single clock or read.
#define FL_CUT "aborted"
#define FL_OFF_GOTO() do { if (fl_off()) { e = FL_CUT; goto done; } } while (0)
static const char *fl_load(uint32_t usercode)
{
    s_fl_touched = false;
    s_fl_cut = false;
    if (fl_off()) return "instrument is off";
    if (fl_read32(0x11) != 0x1100481B) return "idcode";
    s_fl_st_before = fl_read32(0x41);
    if (fl_off()) return "instrument is off";
    int64_t t0 = esp_timer_get_time();
    const char *e = NULL;
    jtag_lines_take();
    FL_OFF_GOTO();                                     // 0.13.10: before the first clocks
    s_fl_touched = true;
    for (int i = 0; i < 8; i++) jtag_tick(1, 1);
    jtag_tick(0, 1);
    // SRAM erase: from this point the stock design is stopped
    if (!fl_cfg_on()) { e = "no edit mode"; FL_OFF_GOTO(); fl_cfg_off(); goto done; }
    FL_OFF_GOTO();
    fl_ir(0x05); fl_ir(0x02);
    for (int i = 0; i < 20000; i++) {                  // clocks, not a pause; GW1N-9 needs 4 ms
        if ((i & 255) == 0) FL_OFF_GOTO();
        jtag_tick(0, 1);
    }
    if (!fl_poll(FL_ST_ERASED, FL_ST_ERASED, 200)) { e = "not erased"; FL_OFF_GOTO(); fl_cfg_off(); goto done; }
    FL_OFF_GOTO();
    fl_ir(0x09); fl_ir(0x02);
    if (!fl_cfg_off()) { e = "edit mode stuck"; goto done; }
    FL_OFF_GOTO();
    // write
    if (!fl_cfg_on()) { e = "no edit mode 2"; FL_OFF_GOTO(); fl_cfg_off(); goto done; }
    FL_OFF_GOTO();
    fl_ir(0x12); fl_ir(0x17);
    if (!fl_shift(s_fl_buf, s_fl_len)) { e = FL_CUT; goto done; }   // abort in the middle of Shift-DR — not a single clock more
    FL_OFF_GOTO();
    fl_ir(0x0A); fl_dr32(usercode); fl_ir(0x08);
    FL_OFF_GOTO();
    if (!fl_cfg_off()) e = "edit mode stuck 2";
done:
    jtag_lines_free();
    s_fl_ms = (int)((esp_timer_get_time() - t0) / 1000);
    // 0.13.7–0.13.9: abort — without status reads (do not drive the JTAG lines onto an unpowered FPGA; the TAP may have stayed in Shift-DR)
    if (fl_off()) return s_fl_abort || !gpio_get_level(PIN_RESET) ? "instrument is off" : FL_CUT;
    if (!fl_wait_on(100)) { s_fl_cut = true; return "instrument is off"; }   // UG290: the status is updated in 60 ms
    s_fl_st_after = fl_read32(0x41);
    s_fl_user = fl_read32(0x13);
    if (e) return e;
    if (s_fl_st_after & (FL_ST_CRC_ERR | FL_ST_BAD_CMD | FL_ST_ID_FAIL)) return "status error";
    if (s_fl_st_after & FL_ST_EDIT) return "edit mode stuck 3";   // 0.13.9: the design did not leave edit mode
    if (!(s_fl_st_after & FL_ST_DONE)) return "not done";
    if (s_fl_user != usercode) return "usercode differs";
    return NULL;
}

// ---------- 0.13.10: restoring the stock design after a failed load (C4 — fpgaspi.c fs_task, HTTP — h_fl_load) ----------
#define FL_OFF_US   2000     // RESET = 0 this long in a row (by the clock) = device off
#define FL_ON_US    5000     // RESET = 1 this long in a row before the restore clocks
#define FL_RETRY_US 50000    // total wait budget for the whole restore, including retries

// RESET = 1 on all reads in a row for FL_ON_US. Noise (RESET = 0 shorter than 2 ms) — the countdown restarts within the budget from t0. Immediate refusal:
// RESET = 0 in a row ≥ 2 ms by the clock (with preemptions — towards "off") or, if key_until is given, the key is already released (holding
// the key on a powered-off device for the sake of a retry is not allowed). Reads — in a loop without pauses.
static bool fl_wait_on_stable(int64_t t0, const volatile int64_t *key_until)
{
    int64_t hi0 = 0, lo0 = 0;
    for (;;) {
        const int64_t now = esp_timer_get_time();
        if (gpio_get_level(PIN_RESET)) {
            lo0 = 0;
            if (!hi0) hi0 = now;
            if (now - hi0 >= FL_ON_US) return true;
        } else {
            hi0 = 0;
            if (!lo0) lo0 = now;
            if (now - lo0 >= FL_OFF_US || (key_until && !*key_until)) return false;
        }
        if (now - t0 >= FL_RETRY_US) return false;
    }
}

// Like h_fl_reload: the stock design from the FPGA flash (0x3C), the flash does not change. Clocks — only after fl_wait_on_stable; RESET is read
// before the first clock, after Test-Logic-Reset, after 0x3C. RESET = 0 at any of these points — the lines are released and waiting resumes within the same
// budget (a retry is safe: Test-Logic-Reset, then 0x3C once more). The TAP state machine may have stayed in Shift-DR (fl_shift abort):
// clocks with TMS = 1 lead Shift-DR → Exit1-DR → Update-DR → Select-DR → Select-IR → Test-Logic-Reset, bypassing Update-IR — the instruction
// register is not updated, only 0x3C and 0x02 go to the FPGA (fl_ir whitelist). UG290 §7.2 "TAP Reset": ≥ 5 clocks with TMS = 1
// reset only the JTAG logic, "the CPU and peripherals are not reset", "all instructions will be reset or disabled".
// Result: FL_RS_OFF — not a single 0x3C (RESET = 0 / budget), FL_RS_SENT — 0x3C was sent, but Done/Edit not confirmed, FL_RS_OK — after
// 200 ms Done = 1 and Edit = 0.
enum { FL_RS_OFF, FL_RS_SENT, FL_RS_OK };
static int fl_restore_stock(const volatile int64_t *key_until)
{
    const int64_t t0 = esp_timer_get_time();
    bool sent = false;
    for (;;) {
        if (!fl_wait_on_stable(t0, key_until)) return sent ? FL_RS_SENT : FL_RS_OFF;
        jtag_lines_take();
        bool ok = gpio_get_level(PIN_RESET);
        if (ok) {
            for (int i = 0; i < 8; i++) jtag_tick(1, 1);
            jtag_tick(0, 1);
            ok = gpio_get_level(PIN_RESET);
        }
        if (ok) { fl_ir(0x3C); sent = true; ok = gpio_get_level(PIN_RESET); }
        if (ok) fl_ir(0x02);
        jtag_lines_free();
        if (ok) break;
    }
    if (!fl_wait_on(200) || !gpio_get_level(PIN_RESET)) return FL_RS_SENT;   // fl_read32 also checks RESET itself
    s_fl_st_after = fl_read32(0x41);
    s_fl_user = fl_read32(0x13);
    return (s_fl_st_after & FL_ST_DONE) && !(s_fl_st_after & FL_ST_EDIT) ? FL_RS_OK : FL_RS_SENT;
}
static int s_fl_restored = -1;   // HTTP: fl_restore_stock result of the last /api/fpga/load (-1 — not needed)

static bool fl_has_id(const uint8_t *p, size_t n)
{
    static const uint8_t id[] = {0x06, 0, 0, 0, 0x11, 0x00, 0x48, 0x1B};
    for (size_t i = 0; i + sizeof(id) <= n && i < 512; i++)
        if (!memcmp(p + i, id, sizeof(id))) return true;
    return false;
}

static esp_err_t fl_reply(httpd_req_t *req, const char *err)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "result", err ? err : "ok");
    cJSON_AddNumberToObject(j, "size", s_fl_len);
    cJSON_AddNumberToObject(j, "crc", s_fl_crc);
    cJSON_AddNumberToObject(j, "armed_s", s_fl_armed_until > esp_timer_get_time() ? (s_fl_armed_until - esp_timer_get_time()) / 1000000 : 0);
    cJSON_AddNumberToObject(j, "status_before", s_fl_st_before);
    cJSON_AddNumberToObject(j, "status_after", s_fl_st_after);
    cJSON_AddNumberToObject(j, "usercode", s_fl_user);
    cJSON_AddNumberToObject(j, "load_ms", s_fl_ms);
    cJSON_AddNumberToObject(j, "pins_driven_after", pins_driven());
    cJSON_AddNumberToObject(j, "key_held", s_btn_until_us != 0);   // M1-A: key pressed after the load (hold — the PC decides)
    cJSON_AddNumberToObject(j, "restored", s_fl_restored);   // 0.13.10: -1 not needed, 0 not restored (RESET = 0), 1 0x3C without confirmation, 2 stock is running
    return send_json(req, j);
}

// POST /api/fpga/upload, body — the binary design file. Only into ESP module memory, does not touch the FPGA.
static esp_err_t h_fl_upload(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    size_t n = req->content_len;
    s_fl_len = 0;
    s_fl_armed_until = 0;
    if (n < 1024 || n > FL_MAX) return fl_reply(req, "bad size");
    if (!s_fl_buf) s_fl_buf = heap_caps_malloc(FL_MAX, MALLOC_CAP_SPIRAM);
    if (!s_fl_buf) return fl_reply(req, "no memory");
    for (size_t got = 0; got < n;) {
        int r = httpd_req_recv(req, (char *)s_fl_buf + got, n - got);
        up_mem_note();                         // 0.13.11: internal memory headroom during the receive (main.c)
        if (r <= 0) return fl_reply(req, "receive failed");
        got += r;
    }
    if (!fl_has_id(s_fl_buf, n)) return fl_reply(req, "not for this fpga");
    s_fl_len = n;
    s_fl_crc = esp_rom_crc32_le(0, s_fl_buf, n);
    return fl_reply(req, NULL);
}

static esp_err_t h_fl_arm(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    if (!s_fl_len) return fl_reply(req, "nothing uploaded");
    s_fl_armed_until = esp_timer_get_time() + FL_ARM_US;
    return fl_reply(req, NULL);
}

// POST /api/fpga/load?crc=N. Works once: the window closes.
static esp_err_t h_fl_load(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    if (!gpio_get_level(PIN_RESET)) return fl_reply(req, "instrument is off");
    char q[64] = "", v[16] = "", u[16] = "";
    httpd_req_get_url_query_str(req, q, sizeof(q));
    httpd_query_key_value(q, "crc", v, sizeof(v));
    httpd_query_key_value(q, "user", u, sizeof(u));
    if (!u[0]) return fl_reply(req, "no usercode");
    if (!s_fl_len || strtoul(v, NULL, 0) != s_fl_crc) return fl_reply(req, "crc mismatch");
    if (esp_timer_get_time() >= s_fl_armed_until) return fl_reply(req, "not armed");
    if (!fl_busy_take()) return jtag_busy_reply(req) ? ESP_OK : fl_reply(req, "busy");   // 0.13.2: not together with C4
    if (key_ms_pressed()) {          // M1-S return 1 (S-2): a key "for N ms" would be released by the timer without rule 5.3 — no load
        fl_busy_give();
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "key pressed for N ms (/api/button?ms=N): release it or press with hold=1 (S3 5.3)");
    }
    s_fl_armed_until = 0;
    s_fl_restored = -1;
    const char *e = fl_load(strtoul(u, NULL, 0));
    // 0.13.10: a load that failed after ConfigEnable (including an abort by RESET) — restore the stock design by the same safe path as C4
    if (e && s_fl_touched) s_fl_restored = fl_restore_stock(NULL);
    // M1-A (ESP module spec §5.3, §5.5): a key pressed as a hold (/api/button?hold=1 or left over after a failed load) — by rule
    // 5.3 at the end of the load: pin 6 = 1 over JTAG — release, otherwise pressed (the requester decides). A press for N ms is not touched.
    // Reads — like in fl_restore_stock: only with RESET = 1, from any TAP state via Test-Logic-Reset (jtag_read_op).
    if (s_btn_hold) key_rule_check();
    fl_busy_give();
    return fl_reply(req, e);
}

// POST /api/fpga/reload: restore the stock design from the FPGA flash, without changing it (UG290, 0x3C + Noop).
static esp_err_t h_fl_reload(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    if (!gpio_get_level(PIN_RESET)) return fl_reply(req, "instrument is off");
    if (!fl_busy_take()) return jtag_busy_reply(req) ? ESP_OK : fl_reply(req, "busy");   // 0.13.2: not together with C4
    jtag_lines_take();
    for (int i = 0; i < 8; i++) jtag_tick(1, 1);
    jtag_tick(0, 1);
    fl_ir(0x3C); fl_ir(0x02);
    jtag_lines_free();
    vTaskDelay(pdMS_TO_TICKS(200));
    s_fl_st_after = fl_read32(0x41);
    s_fl_user = fl_read32(0x13);
    fl_busy_give();
    return fl_reply(req, NULL);
}

static esp_err_t h_fl_status(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    // M1-S return 1 (review, S-1): the read — under the JTAG flag, like /api/jtag/read: otherwise it could land in the middle of a frame 7/8 load
    // or the rule 5.3 read (SAMPLE of pin 6) and spoil it.
    if (!fl_busy_take()) return jtag_busy_reply(req) ? ESP_OK : fl_reply(req, "busy");
    s_fl_st_after = fl_read32(0x41);
    fl_busy_give();
    return fl_reply(req, NULL);
}
