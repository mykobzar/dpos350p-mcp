// 0.13.0 (0.13.1 — key only after IDCODE, HTTP JTAG busy during a load): FPGA design load on request of the device launcher (C4, per the C4 loader spec §6). Included from main.c after
// fpgaload.c; frames arrive over the SPI link (spilink.c sl_frame): type 7 — a piece of the design file, type 8 — a command with a "DSF1" reply.
// The fpgaload.c rules do not change: SRAM only (fl_load, command whitelist), FPGA ID check in the file (fl_has_id),
// two steps — ARM (5-minute window), then LOAD with the same CRC. The button key is held during the load; if the load fails after
// the SRAM erase — the stock design from the FPGA flash is restored right away (0x3C; 0.13.8 — only with RESET = 1).
// M1-A (ESP module spec 2.14 §5.2 steps 10–11, §5.3, §5.4; Ch-007): the key is pressed as a hold (btn_press_hold — no time limit); at the end of the load
// it is released only by rule 5.3 (key_rule_check: FPGA pin 6 = 1 over JTAG), otherwise it stays pressed and the requester decides:
// the "release the key" command (frame 10 op 6) or a new load (accepted also with the key pressed). The key_ms field of frame 8 is not read.
#define FS_ST_IDLE    0
#define FS_ST_RX      1
#define FS_ST_HAVE    2
#define FS_ST_ARMED   3
#define FS_ST_LOADING 4
#define FS_ST_DONE    5
#define FS_ST_FAILED  6
#define FS_REPLY_MAGIC 0x31465344u   // "DSF1"

enum { FS_OK, FS_E_IDCODE, FS_E_NO_EDIT, FS_E_NOT_ERASED, FS_E_STATUS, FS_E_NOT_DONE, FS_E_USERCODE, FS_E_CRC,
       FS_E_NOT_ARMED, FS_E_OFF, FS_E_BAD_IMAGE, FS_E_BUSY, FS_E_NO_MEM, FS_E_EDIT_STUCK };

static struct {
    volatile uint32_t state, result, rx_next, total, crc_exp, user, restored, frames, cmds, loads;
} s_fs;

static uint32_t fs_code(const char *e)
{
    if (!e) return FS_OK;
    if (!strcmp(e, "idcode")) return FS_E_IDCODE;
    if (!strncmp(e, "no edit mode", 12)) return FS_E_NO_EDIT;
    if (!strcmp(e, "not erased")) return FS_E_NOT_ERASED;
    if (!strcmp(e, "status error")) return FS_E_STATUS;
    if (!strcmp(e, "not done")) return FS_E_NOT_DONE;
    if (!strcmp(e, "usercode differs")) return FS_E_USERCODE;
    if (!strncmp(e, "edit mode stuck", 15)) return FS_E_EDIT_STUCK;
    if (!strcmp(e, "instrument is off")) return FS_E_OFF;
    if (!strcmp(e, "aborted")) return FS_E_OFF;    // 0.13.9: abort on RESET = 0 (noise or the start of a power-off) — for the launcher it is the same as "off"
    return FS_E_STATUS;
}

#define FS_OFF_US   2000     // RESET = 0 this long in a row = device off (watcher)

static void fs_finish(uint32_t code)
{
    s_fs.result = code;
    s_fs.state = code == FS_OK ? FS_ST_DONE : FS_ST_FAILED;
    fl_busy_give();
}

// 0.13.7 (W-5 follow-up 2). Normally RESET = 1 during the whole load: the launcher polls the ESP over SPI all this time (patch/plugin/loader_c4.c
// C4_OP_STATUS loop after LOAD), the device processor is running. RESET = 0 — fl_load is aborted (s_fl_abort; the esp_timer task,
// priority higher than fs_task, which may be inside fl_shift): JTAG is not driven onto an unpowered FPGA (Lin-7).
// M1-A (ESP module spec 2.14 §5.3): the key is NO longer released here — RESET = 0 for 2 ms also happens as a reset pulse (100 ms), and releasing with
// an erased FPGA (pin 6 = 0) would power the device off. The hold key will be released by the btn_off_cb watcher (main.c) if RESET = 0
// holds for 5 s in a row, otherwise — by rule 5.3 or a command from the requester.
// 0.13.8 (review W-5): real-time filter. The 1 ms timer (skip_unhandled_events: after the esp_timer task is delayed, missed
// calls do not come in a burst) only notices RESET = 0; the decision is in the same call: RESET is read in a loop, each read is sandwiched between
// two esp_timer_get_time calls (a ≤ read ≤ b). Series = reads of RESET = 0, neighbours no further apart than FS_GAP_US (b_next − a_prev); a larger gap
// (interrupt, Wi-Fi) — the series restarts. Triggers when a_last − b_first ≥ FS_OFF_US, i.e. RESET = 0 on all reads
// for at least 2 ms of real time with no gaps longer than 50 us. RESET = 1 on any read — exit without action. Series not collected
// within FS_POLL_US (the task was preempted) — exit, the next call starts over.
#define FS_GAP_US  50
#define FS_POLL_US 6000
static esp_timer_handle_t s_fs_watch;
static void fs_watch_cb(void *arg)
{
    if (s_fl_abort || gpio_get_level(PIN_RESET)) return;
    const int64_t t_end = esp_timer_get_time() + FS_POLL_US;
    int64_t run_b = 0, prev_a = 0;
    for (;;) {
        const int64_t a = esp_timer_get_time();
        const int hi = gpio_get_level(PIN_RESET);
        const int64_t b = esp_timer_get_time();
        if (hi) return;
        if (!run_b || b - prev_a > FS_GAP_US) run_b = b;      // start of a series (or a gap in the reads — continuity not proven)
        prev_a = a;
        if (a - run_b >= FS_OFF_US) break;
        if (b >= t_end) return;
    }
    s_fl_abort = true;
    s_grd_load_off_us = (uint32_t)(esp_timer_get_time() - run_b);   // M1-A: load abort delay (the key is not released)
    s_grd_load_off++;
    esp_timer_stop(s_fs_watch);
}

// 0.13.8 (review W-5): press only with RESET = 1 and without the abort flag; check and press — without a task switch
// (vTaskSuspendAll: the watcher — the esp_timer task — cannot squeeze in between them; single core, CONFIG_FREERTOS_UNICORE).
// M1-A: press as a hold (btn_press_hold: esp_timer_stop and gpio_* — only critical sections, nothing waits), no time limit;
// the RESET watcher of the key (btn_hold_ready) is started in advance. A key that stayed pressed after the previous load is pressed
// "again" — the level is the same, the pin does not change.
static bool fs_press_if_on(void)
{
    vTaskSuspendAll();
    const bool on = !s_fl_abort && gpio_get_level(PIN_RESET);
    if (on) btn_press_hold();
    xTaskResumeAll();
    return on;
}

static void fs_task(void *arg)
{
    s_fs.loads++;
    s_fl_abort = false;
    s_fl_touched = false;
    // 0.13.1: the key is pressed only when the device is on and the FPGA answers over JTAG — on an early refusal (fl_load would return
    // "idcode" before the erase) a press with a release would just be a press of the power button.
    if (!gpio_get_level(PIN_RESET)) { fs_finish(FS_E_OFF); vTaskDelete(NULL); return; }
    if (fl_read32(0x11) != 0x1100481B) { fs_finish(FS_E_IDCODE); vTaskDelete(NULL); return; }
    if (!s_fs_watch) {
        const esp_timer_create_args_t a = {.callback = fs_watch_cb, .name = "fs_watch", .skip_unhandled_events = true};
        if (esp_timer_create(&a, &s_fs_watch) != ESP_OK) s_fs_watch = NULL;
    }
    // M1-A: without the RESET watcher of the hold key (RESET = 0 > 5 s — release) the key is not pressed; the hold has no time-limit timer.
    if (!s_fs_watch || !btn_hold_ready()) { fs_finish(FS_E_NO_MEM); vTaskDelete(NULL); return; }   // without watchers the key is not pressed
    // The watcher starts before the press: if it did not start — the key is not pressed at all. RESET = 0 or the flag already set — not pressed either.
    if (esp_timer_start_periodic(s_fs_watch, 1000) != ESP_OK) { fs_finish(FS_E_NO_MEM); vTaskDelete(NULL); return; }
    const bool pressed = fs_press_if_on();   // holds the power while the FPGA has no hold line of its own; no time limit
    // 0.13.9: pauses — polling RESET every 1 ms (fl_wait_on), not blind: if the watcher did not collect a series (preemption), the load
    // is aborted by fs_task within ≤ 1 ms after RESET = 0 in a pause (or within ≤ 0.5 ms of fl_shift/an fl_load step inside the load). M1-A: the key
    // is not released by this (rule 5.3 at the end; RESET = 0 > 5 s — the btn_off_cb watcher).
    const bool on = pressed && !s_fl_abort && fl_wait_on(300);
    const char *e = on && !s_fl_abort ? fl_load(s_fs.user) : "instrument is off";
    uint32_t code = fs_code(e);
    // The SRAM may have been erased (fl_load reached ConfigEnable) and the design is not ours — restore the stock one. 0.13.8: including after an abort
    // (false trigger: the device is on); fl_restore_stock itself does not drive JTAG if RESET = 0 (device off).
    if (code != FS_OK && s_fl_touched) {
        const int rs = fl_restore_stock(&s_btn_until_us);   // 0.13.10: in fpgaload.c; waits out noise only while the key is held
        if (rs == FL_RS_OK) s_fs.restored = 1;           // 0.13.10: only with Done = 1 and Edit = 0 after the restore
        else if (rs == FL_RS_OFF) s_grd_restore_off++;
        else s_grd_restore_unver++;
    }
    if (!s_fl_abort) fl_wait_on(100);   // 0.13.9: RESET = 0 — no pause
    esp_timer_stop(s_fs_watch);
    // M1-A (ESP module spec §5.2 step 11, §5.3): the key — only by rule 5.3 (pin 6 = 1 over JTAG); otherwise pressed, the requester decides (§5.4).
    // With RESET = 0 there is no read — the key stays, the RESET watcher (5 s in a row) or a command releases it. The JTAG flag is still ours.
    const int kept = pressed && !key_rule_check();
    if (s_fl_abort)
        ESP_LOGE(TAG, "C4: RESET = 0 in the middle of a design load — load aborted after %u us; key %s",
                 (unsigned)s_grd_load_off_us, kept ? "held (RESET = 0 > 5 s, rule 5.3 or command)" : "released");
    ESP_LOGW(TAG, "C4: design load %04x: %s in %d ms%s", (unsigned)s_fs.user, e ? e : "ok", s_fl_ms,
             s_fs.restored ? ", stock design restored" : s_fl_touched && code != FS_OK ? ", stock design not restored or not confirmed" : "");
    s_fl_abort = false;
    fs_finish(code);
    vTaskDelete(NULL);
}

// Type 7: u32 total, u32 offset, u32 crc_total, data. Accepted only in order (offset == rx_next); offset 0 — start over.
static void fs_piece(const uint8_t *p, uint32_t len)
{
    uint32_t total, off, crc;
    if (len < 12 || s_fs.state == FS_ST_LOADING) return;
    memcpy(&total, p, 4);
    memcpy(&off, p + 4, 4);
    memcpy(&crc, p + 8, 4);
    p += 12;
    len -= 12;
    s_fs.frames++;
    if (off == 0) {
        s_fl_len = 0;
        s_fl_armed_until = 0;
        s_fs.rx_next = 0;
        s_fs.total = total;
        s_fs.crc_exp = crc;
        s_fs.restored = 0;
        s_fs.result = FS_OK;
        s_fs.state = FS_ST_RX;
        if (total < 1024 || total > FL_MAX) { s_fs.state = FS_ST_FAILED; s_fs.result = FS_E_BAD_IMAGE; return; }
        if (!s_fl_buf) s_fl_buf = heap_caps_malloc(FL_MAX, MALLOC_CAP_SPIRAM);
        if (!s_fl_buf) { s_fs.state = FS_ST_FAILED; s_fs.result = FS_E_NO_MEM; return; }
    }
    if (s_fs.state != FS_ST_RX || total != s_fs.total || off != s_fs.rx_next || off + len > total) return;
    memcpy(s_fl_buf + off, p, len);
    s_fs.rx_next = off + len;
    if (s_fs.rx_next == total) {
        uint32_t c = esp_rom_crc32_le(0, s_fl_buf, total);
        if (c != s_fs.crc_exp || !fl_has_id(s_fl_buf, total)) {
            s_fs.state = FS_ST_FAILED;
            s_fs.result = c != s_fs.crc_exp ? FS_E_CRC : FS_E_BAD_IMAGE;
            return;
        }
        s_fl_len = total;
        s_fl_crc = c;
        s_fs.state = FS_ST_HAVE;
    }
}

// Type 8: u32 op (0 state, 1 ARM, 2 LOAD), u32 crc, u32 usercode, u32 key_ms. The reply — always the state (52 bytes).
// M1-A: key_ms stays in the layout, the ESP module does not read it (FRAMES.md §7). Reply: word 10 — stock restored, word 11 — key
// pressed (after a failure — held until the requester decides).
static void fs_cmd(const uint8_t *p, uint32_t len, uint32_t seq)
{
    uint32_t op = 0, crc = 0, user = 0, key = 0;
    if (len >= 16) {
        memcpy(&op, p, 4); memcpy(&crc, p + 4, 4); memcpy(&user, p + 8, 4); memcpy(&key, p + 12, 4);
    }
    s_fs.cmds++;
    if (op == 1) {                                        // ARM: 5-minute window, like /api/fpga/arm
        if (s_fs.state == FS_ST_LOADING) s_fs.result = FS_E_BUSY;
        else if (!s_fl_len || crc != s_fl_crc) s_fs.result = FS_E_CRC;
        else { s_fl_armed_until = esp_timer_get_time() + FL_ARM_US; s_fs.state = FS_ST_ARMED; s_fs.result = FS_OK; }
    } else if (op == 2) {                                 // LOAD: only after ARM, the same CRC; once
        if (s_fs.state == FS_ST_LOADING) s_fs.result = FS_E_BUSY;
        else if (s_fs.state != FS_ST_ARMED || esp_timer_get_time() >= s_fl_armed_until) s_fs.result = FS_E_NOT_ARMED;
        else if (!s_fl_len || crc != s_fl_crc) s_fs.result = FS_E_CRC;
        else if (!gpio_get_level(PIN_RESET)) s_fs.result = FS_E_OFF;
        else if (!user) s_fs.result = FS_E_USERCODE;
        else if (!fl_busy_take_load()) s_fs.result = FS_E_BUSY;     // 0.13.2: an FPGA design load over HTTP is in progress; 0.13.9: or an ESP flash write
        else if (key_ms_pressed()) { fl_busy_give(); s_fs.result = FS_E_BUSY; }   // M1-S return 1 (S-2): key "for N ms" — timer
        else {
            s_fl_armed_until = 0;
            s_fs.user = user;
            (void)key;                                    // M1-A: key_ms does not set the key time limit (spec §5.4 item 2; FRAMES.md §7)
            s_fs.restored = 0;
            s_fs.state = FS_ST_LOADING;
            s_fs.result = FS_OK;
            // the flag was taken above (fl_busy_take): HTTP JTAG/load — busy until the end (main.c jtag_busy_reply)
            if (xTaskCreate(fs_task, "c4load", 4096, NULL, 5, NULL) != pdPASS) {
                s_fs.state = FS_ST_FAILED;
                s_fs.result = FS_E_NO_MEM;
                fl_busy_give();
            }
        }
    }
    uint32_t *r = (uint32_t *)s_sl_tx;
    r[0] = FS_REPLY_MAGIC; r[1] = seq; r[2] = s_fs.state; r[3] = s_fs.rx_next; r[4] = s_fs.total;
    r[5] = s_fl_len ? s_fl_crc : 0; r[6] = s_fs.result; r[7] = s_fl_user; r[8] = s_fl_st_after; r[9] = s_fl_ms;
    r[10] = s_fs.restored; r[11] = s_btn_until_us != 0;
    r[12] = esp_rom_crc32_le(0, s_sl_tx + 4, 44);
    memset(s_sl_tx + 52, 0, LN_SL_END - 52);   // M0-A: without the "DLN1" block of the previous status (frame 5)
    s_sl_skip = 1;
    sl_window_open();
}

static bool fs_frame(uint8_t *p, uint32_t seq, uint32_t type, uint32_t len)
{
    if (type == 7) fs_piece(p + 16, len);
    else fs_cmd(p + 16, len, seq);
    return false;
}
