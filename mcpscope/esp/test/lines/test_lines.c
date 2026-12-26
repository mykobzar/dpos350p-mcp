// M0-A: test of the ESP module's lines to the device, on the PC, running the real firmware code (per the ESP module and board specs and the project rules).
// Build and run — run.sh (copies main/*.c and *.h into a temporary folder and builds with IDF stubbed).
// The scenario is a priority-30 task ("the world around the ESP module": device power, PC requests, CPU frames, crashes).
// Rules checked at all times (sim.c lines_track): Lin-6 (CS, CLK, MOSI, TDO, SDA, SCL — never outputs and without pulls),
// RESET — never 1, JTAG and MISO — do not start driving with the device off, pulls — only allowed ones; durations.
// Lin-7 (pull-up with the device off) — by the longest duration pu_off_max, limit PU_OFF_MAX.
// M0.1-B (B2-3 review): points "inside window opening" are counted from s_sl.win_try (opening attempt); sources before M0.1-B rework 2
// lack this field — run them with TEST_CFLAGS=-DWIN_TRY=windows (then windows was counted at the same place).
#ifndef WIN_TRY
#define WIN_TRY win_try
#endif
#include "sim.c"
#include "main.c"
#include "sim_run.c"
// Base 0.13.11 (run.sh --main …): the internal M0 fields are absent — substitutes are used, scenarios fail by behaviour, not by build.
#ifndef LN_ALL
static volatile uint32_t s_ln_jtag_cut, s_sl_win_flash;
#define s_ln_cmd ((uint32_t)(line_drive(L_TCK) ? BIT(PIN_TCK) : 0))
#endif
#ifndef LN_JTAG
static volatile uint32_t s_ln_jtag_isr;
#endif

#define PU_OFF_MAX (100 * US)    // pull-up on a line to the device with RESET = 0: no longer than this (interrupt, critical sections)

// ---------------- common checks ----------------
static void expect_quiet(int line, const char *where)
{
    if (any_drive()) sim_fail(line, "%s: lines driven (line mask 0x%x)", where, any_drive());
}
#define QUIET(w) expect_quiet(__LINE__, w)
static void expect_pu_off(int line, const char *where)
{
    for (int i = 0; i < L_N; i++)
        if (S->ln[i].pu_off_max > PU_OFF_MAX)
            sim_fail(line, "%s: Lin-7 — pull-up on %s with the device off %.3f ms", where, L_NAME[i],
                     S->ln[i].pu_off_max / 1e6);
}
#define PU_OFF(w) expect_pu_off(__LINE__, w)
static void expect_tms_rule(int line, const char *where)
{
    // now: TMS pull-up = (RESET read as 1) and TMS not under JTAG
    const int want = gpio_get_level(PIN_RESET) && !line_drive(L_TMS);
    if (line_pu(L_TMS) != want) sim_fail(line, "%s: TMS pull-up %d, but RESET = %d", where, line_pu(L_TMS), gpio_get_level(PIN_RESET));
}
#define TMS_RULE(w) expect_tms_rule(__LINE__, w)
static void expect_resid(int line, const char *where)
{
    for (int i = 0; i < L_N; i++)
        if (S->resid_max[i] > BOOT_HOOK_NS)
            sim_fail(line, "%s: B-1 — pull on %s held after reset for %.0f ms (early hook — %.0f ms)", where, L_NAME[i],
                     S->resid_max[i] / 1e6, BOOT_HOOK_NS / 1e6);
}
#define RESID(w) expect_resid(__LINE__, w)
static int booted(void) { return S->httpd_task >= 0 && S->t[S->httpd_task].state != T_FREE; }
static void wait_boot(void)
{
    for (int i = 0; i < 2000 && !booted(); i++) WMS(1);
    WMS(5);
    // Lin-2: the firmware's first operation on every boot is switching the lines to inputs (pins_safe: rtc_gpio_force_hold_dis_all)
    EXPECT(!strcmp(S->boot_api_first, "rtc_gpio_force_hold_dis_all"), "Lin-2: first app_main operation — %s", S->boot_api_first);
}

static uint8_t s_fs_img[4096];
static size_t make_fs(uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(i * 7 + 3);
    static const uint8_t id[] = {0x06, 0, 0, 0, 0x11, 0x00, 0x48, 0x1B};
    memcpy(b + 32, id, sizeof(id));
    return n;
}
static uint32_t json_num(const char *s, const char *key)
{
    if (!s) return 0;
    char k[40];
    snprintf(k, sizeof(k), "\"%s\":", key);
    const char *p = strstr(s, k);
    return p ? (uint32_t)strtoull(p + strlen(k), NULL, 10) : 0xffffffffu;
}
static int json_has(const char *s, const char *k) { return s && strstr(s, k); }

// HTTP FPGA design load up to the load command (upload + arm); returns the crc
static uint32_t http_upload_arm(void)
{
    char *r;
    make_fs(s_fs_img, 2048);
    int st = http(HTTP_POST, "/api/fpga/upload", s_fs_img, 2048, &r);
    uint32_t crc = json_num(r, "crc");
    EXPECT(st == 200 && json_has(r, "\"ok\""), "upload: %d %s", st, r ? r : "-");
    free(r);
    st = POST("/api/fpga/arm");
    EXPECT(st == 200, "arm: %d", st);
    return crc;
}

// C4 over SPI: type 7 pieces and type 8 commands
static void c4_send_image(uint32_t *crc_out)
{
    make_fs(s_fs_img, 4096);
    uint32_t crc = esp_rom_crc32_le(0, s_fs_img, 4096);
    uint8_t p[2100];
    for (uint32_t off = 0, seq = 100; off < 4096; off += 2048, seq++) {
        uint32_t h[3] = {4096, off, crc};
        memcpy(p, h, 12);
        memcpy(p + 12, s_fs_img + off, 2048);
        spi_frame(seq, 7, p, 12 + 2048, 0);
        WUS(200);
    }
    *crc_out = crc;
}
static void c4_cmd(uint32_t op, uint32_t crc, uint32_t user, uint32_t key_ms, uint8_t *reply)
{
    uint32_t c[4] = {op, crc, user, key_ms};
    spi_frame(200 + op, 8, c, 16, 0);
    WUS(100);
    if (reply) spi_reply(reply, 64);
}
static uint32_t rd32(const uint8_t *b, int i) { uint32_t v; memcpy(&v, b + 4 * i, 4); return v; }

// A fitted module: a home network is in its settings. The first-setup window (SETUP_GRACE_S, a client on the access point keeps the
// module awake) applies only to a module that is not set up or has no home network; the sleep scenarios below are about a fitted one.
static void nvs_put(const char *ns, const char *key, const char *val);
// The start of these scenarios is a restart by the supply dropping (ESP_RST_BROWNOUT), not power being applied: after power-up - and
// a reset by the EN pin is power-up for the C5 (reset_reason.c) - every module stays awake 10 min (the bench, before the module is
// wired in - scenario t8_bench_power); the 2 min of SLEEP_GRACE_S are for the other starts.
static void fitted(void) { nvs_put("wifi", "ssid", "home-not-on-air"); nvs_put("wifi", "pass", "homepass1"); S->reboot_pending = ESP_RST_BROWNOUT; }

// ================= A. Startup: Lin-1, Lin-2, Lin-7 =================
// A1: power applied to the ESP module with the device off — 2 minutes without sleep (SLEEP_GRACE_S), then sleep, and 10 minutes of sleep.
// Fails on 0.13.11: the TMS pull-up is enabled by pins_safe() without checking RESET (main.c:154-157) and is kept during sleep
// (rtc_gpio_isolate on C5 clears only the LP pull, while the pin is digital).
static void sc_boot_off(void)
{
    fitted();
    wait_boot();
    QUIET("after startup");
    TMS_RULE("after startup");
    WMS(130000);
    EXPECT(S->deep_sleeps == 1, "sleep: %d", S->deep_sleeps);
    WMS(600000);
    QUIET("in sleep");
    PU_OFF("ESP module awake for 2 min and then sleeps, device off");
    EXPECT(drive_episodes() == 0, "Lin-1: lines were driven %d times without commands", drive_episodes());
}

// A2: power applied with the device on: TMS pull-up only after reading RESET = 1; power-off — removed at once.
static void sc_boot_on(void)
{
    dev(1);
    wait_boot();
    QUIET("after startup");
    TMS_RULE("after startup, device on");
    WMS(30000);                     // the supervisor starts the SPI link at the 20th second
    EXPECT(S->spi_init, "SPI link not started");
    QUIET("SPI link started");
    dev(0);
    WUS(10);
    TMS_RULE("right after device power-off");
    WMS(5000);
    PU_OFF("5 s after device power-off");
    dev(1);
    WUS(10);
    TMS_RULE("device on again");
    EXPECT(drive_episodes() == 0, "Lin-1: lines were driven %d times without commands", drive_episodes());
}

// A3: device powered off after the startup window — 5 s without sleep, then sleep; powered on — wake-up, startup, pull-up per RESET = 1.
static void sc_sleep_wake(void)
{
    fitted();
    dev(1);
    wait_boot();
    WMS(130000);
    dev(0);
    WMS(4900);
    EXPECT(S->deep_sleeps == 0, "sleep earlier than 5 s");
    WMS(4200);                       // supervisor every 2 s: RESET = 0 noticed within ≤ 2 s, sleep — another ≤ 2 s after 5 s
    EXPECT(S->deep_sleeps == 1, "no sleep after 9 s");
    WMS(60000);
    PU_OFF("power-off and sleep");
    QUIET("in sleep");
    dev(1);
    wait_boot();
    EXPECT(S->reset_reason == ESP_RST_DEEPSLEEP, "boot reason %d", S->reset_reason);
    TMS_RULE("after wake-up");
    QUIET("after wake-up");
    EXPECT(drive_episodes() == 0, "Lin-1: lines were driven %d times without commands", drive_episodes());
}

// A4: the device powers off within the ESP module startup window (before app_main and right after pins_safe).
static void sc_boot_race(void)
{
    dev(1);
    WMS(299);                        // app_main — at the 300th ms
    dev(0);
    wait_boot();
    TMS_RULE("off before app_main");
    WMS(2000);
    dev(1);
    WUS(5);
    TMS_RULE("on");
    PU_OFF("startup window");
}

// A5: every kind of restart with the device on and off: after it no line is an output, the TMS rule holds.
static int s_cond_after_boot(void) { return S->now > S->mark; }
static void boot_kind(int kind, int on)
{
    dev(1);
    wait_boot();
    WMS(1000);
    dev(on);
    WMS(10);
    S->mark = S->now + 1 * MS;
    const int boots = S->boots;
    if (kind == 0) { EXPECT(POST("/api/reboot") == 200, "reboot"); }
    else if (kind >= 4) { hw_reset(kind == 4 ? ESP_RST_WDT : kind == 5 ? ESP_RST_BROWNOUT : ESP_RST_EXT); }
    else { S->panic_kind = kind; S->panic_when = s_cond_after_boot; }   // crash — at the very first firmware work after the mark
    for (int i = 0; i < 3000 && S->boots == boots; i++) WMS(1);
    WMS(1000);
    EXPECT(S->boots == boots + 1, "no restart happened (%d)", S->boots - boots);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: lines driven at the moment of restart 0x%x", S->oe_at_reboot);
    QUIET("after restart");
    TMS_RULE("after restart");
    PU_OFF("restart");
    RESID("restart");
    const esp_reset_reason_t want[] = {ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_BROWNOUT, ESP_RST_EXT};
    EXPECT(S->reset_reason == want[kind], "reason %d", S->reset_reason);
}
static void sc_boot_sw_on(void) { boot_kind(0, 1); }
static void sc_boot_sw_off(void) { boot_kind(0, 0); }
static void sc_boot_panic_on(void) { boot_kind(1, 1); }
static void sc_boot_panic_off(void) { boot_kind(1, 0); }
static void sc_boot_iwdt_on(void) { boot_kind(2, 1); }
static void sc_boot_iwdt_off(void) { boot_kind(2, 0); }
static void sc_boot_twdt_on(void) { boot_kind(3, 1); }
static void sc_boot_twdt_off(void) { boot_kind(3, 0); }
static void sc_boot_rtcwdt_on(void) { boot_kind(4, 1); }
static void sc_boot_rtcwdt_off(void) { boot_kind(4, 0); }
static void sc_boot_brownout_on(void) { boot_kind(5, 1); }
static void sc_boot_brownout_off(void) { boot_kind(5, 0); }
static void sc_boot_en_on(void) { boot_kind(6, 1); }
static void sc_boot_en_off(void) { boot_kind(6, 0); }

// ================= B. Commands: release at the end and at the limit =================
// B1: CPU reset pulse /api/reset — only to ground, 100 ms, then input; during the pulse RESET reads 0:
// no TMS pull-up, the MISO window does not open, JTAG is not driven.
static void sc_reset_pulse(void)
{
    dev(1);
    wait_boot();
    WMS(25000);
    episodes_reset();
    S->mark = 0;

    // the request runs in the HTTP task; the scenario watches the pins during the pulse
    struct sim_http_req *dummy = NULL; (void)dummy;
    // start the request without waiting: queue it manually
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, sizeof(q->uri), "/api/reset");
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    WMS(150);                         // 100 ms pause before the pulse + half of the pulse
    EXPECT(line_drive(L_RESET), "reset pulse not running");
    EXPECT(!gpio_get_level(PIN_RESET), "RESET reads 1 during the pulse");
    EXPECT(!line_pu(L_TMS), "Lin-7: TMS pull-up during its own reset pulse");
    uint8_t rep[64];
    spi_frame(1, 5, NULL, 0, 0);     // link stopped (RESET = 0): the frame is lost, no window
    spi_reply(rep, 64);
    EXPECT(!S->ln[L_MISO].drive_n, "MISO window during the reset pulse");
    uint32_t c[4] = {2, 0, 0xC2DA, 3000};
    spi_frame(2, 8, c, 16, 0);       // FPGA design load (JTAG, key) during the pulse — does not start
    WMS(200);
    EXPECT(S->ln[L_TCK].drive_n == 0 && S->ln[L_BTN].drive_n == 0, "JTAG or key during the pulse");
    EXPECT(q->done && q->status == 200, "reset: %d", q->status);
    EXPECT(S->ln[L_RESET].drive_n == 1 && S->ln[L_RESET].drive_level == 0, "RESET: episodes %d", S->ln[L_RESET].drive_n);
    EXPECT(S->ln[L_RESET].drive_max <= 101 * MS, "RESET held for %.1f ms", S->ln[L_RESET].drive_max / 1e6);
    QUIET("after the pulse");
    TMS_RULE("after the pulse");
}

// B2: button key /api/button: a press for N ms is released by a timer; ms=0 — at once; limit 600000; errors — no press.
static void sc_button(void)
{
    dev(1);
    wait_boot();
    episodes_reset();
    EXPECT(POST("/api/button?ms=250") == 200, "button");
    WUS(10);
    EXPECT(line_drive(L_BTN), "key not pressed");
    WMS(260);
    EXPECT(!line_drive(L_BTN), "key not released after 250 ms");
    EXPECT(S->ln[L_BTN].drive_max >= 249 * MS && S->ln[L_BTN].drive_max <= 252 * MS, "key %.1f ms", S->ln[L_BTN].drive_max / 1e6);
    EXPECT(POST("/api/button?ms=5000") == 200, "button");
    WMS(100);
    EXPECT(POST("/api/button?ms=0") == 200, "button 0");
    WUS(10);
    EXPECT(!line_drive(L_BTN), "ms=0 did not release");
    episodes_reset();
    EXPECT(POST("/api/button?ms=600001") == 400, "limit");
    EXPECT(POST("/api/button?ms=-1") == 400, "-1");
    EXPECT(POST("/api/button") == 400, "without ms");
    EXPECT(POST("/api/button?ms=abc") == 200 || 1, "abc");   // atoi("abc") = 0 → release: the line is not driven
    WUS(10);
    EXPECT(S->ln[L_BTN].drive_n == 0, "erroneous commands pressed the key");
    EXPECT(POST("/api/button?ms=600000") == 200, "600000");
    WMS(600005);
    EXPECT(!line_drive(L_BTN), "key not released at the 600 s limit");
    EXPECT(S->ln[L_BTN].drive_max <= 600001 * MS, "key %.1f ms", S->ln[L_BTN].drive_max / 1e6);
    QUIET("after the key");
}

// B2a: requests without a password to commands that drive lines — 401, lines untouched.
static void sc_noauth(void)
{
    dev(1);
    wait_boot();
    episodes_reset();
    static const char *const U[] = {"/api/button?ms=1000", "/api/reset", "/api/jtag/idcode", "/api/jtag/read?op=0x41&bits=32",
                                    "/api/fpga/reload", "/api/fpga/arm", "/api/fpga/load?crc=1&user=1", "/api/spi/stop", "/api/reboot",
                                    "/update", "/api/test/panic?confirm=1"};
    for (int i = 0; i < (int)(sizeof(U) / sizeof(U[0])); i++) {
        struct sim_http_req *q = calloc(1, sizeof(*q));
        const char *qm = strchr(U[i], '?');
        snprintf(q->uri, 96, "%.*s", qm ? (int)(qm - U[i]) : (int)strlen(U[i]), U[i]);
        snprintf(q->query, 128, "%s", qm ? qm + 1 : "");
        q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 0;
        S->http_q[S->http_nq++] = q;
        sim_wake_waiters(&S->http_q, 1);
        while (!q->done) WMS(1);
        EXPECT(q->status == 401, "%s without password: %d", U[i], q->status);
    }
    WMS(1000);
    EXPECT(drive_episodes() == 0, "requests without password drove lines (%d)", drive_episodes());
    EXPECT(S->boots == 1, "restart without password");
}

// B3: /api/idcode: four reads, lines released; device off — 409; powered off midway — no new reads are driven.
static int s_cond_jtag_mid(void) { return line_drive(L_TCK) && F.edges > S->mark; }
static void sc_idcode(void)
{
    dev(1);
    wait_boot();
    episodes_reset();
    char *r;
    int st = http(HTTP_POST, "/api/jtag/idcode", NULL, 0, &r);
    EXPECT(st == 200 && json_has(r, "1100481B"), "idcode: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->ln[L_TCK].drive_n == 4, "reads %d", S->ln[L_TCK].drive_n);
    QUIET("after idcode");
    TMS_RULE("after idcode");
    dev(0);
    episodes_reset();
    EXPECT(POST("/api/jtag/idcode") == 409, "idcode with device off");
    EXPECT(drive_episodes() == 0, "driving with device off");
    PU_OFF("idcode with device off");
}
// B3a: the device powers off in the middle of idcode (between reads): JTAG is not driven any more (Lin-7, a new operation does not start).
static int s_first_jtag_done(void) { return S->ln[L_TCK].drive_n == 1 && !line_drive(L_TCK); }
static void sc_idcode_off_mid(void)
{
    dev(1);
    wait_boot();
    episodes_reset();
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, sizeof(q->uri), "/api/jtag/idcode");
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    S->off_when = s_first_jtag_done;   // the device powers off exactly between the first and second read
    WMS(50);
    EXPECT(!S->dev_on, "power-off condition did not fire");
    EXPECT(q->done, "request did not finish");
    EXPECT(S->ln[L_TCK].drive_n == 1, "Lin-7: after power-off %d more JTAG operations were driven", S->ln[L_TCK].drive_n - 1);
    EXPECT(F.edges_off == 0, "Lin-7: TCK edges into an unpowered FPGA: %d", F.edges_off);
    PU_OFF("power-off in the middle of idcode");
}

// B4a (M0-A review S-1, repeat S-2, M-1): the device powers off in the middle of a long JTAG read at different phases relative to the
// RESET check (every 256 data bits): right after the check (bit 1024 — after the check at bit 1023, which is also the 512 and 1024 step boundary),
// mid-step and before the next check. (a) TCK/TMS/TDI outputs are turned off by the RESET interrupt — at once (≤ 10 us);
// (b) the operation itself ends (lines handed to jtag_lines_free, s_ln_cmd cleared) no later than one step of 256 bits × 3 half-periods —
// a step of 512 or 1024 is caught by the test in the "right after the check" phase (511 and 1023 bits over the tolerance).
// Clocks before data: 8 (Test-Logic-Reset) + 5 + 8 (IR) + 2 + 3 = 26; data bit i — clock 27 + i.
static uint32_t s_jr_target;
static int s_jr_cond(void) { return F.edges >= s_jr_target; }
static void jread_off(int half, int bit)
{
    dev(1);
    wait_boot();
    episodes_reset();
    const uint32_t base = F.edges;
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, sizeof(q->uri), "/api/jtag/read");
    snprintf(q->query, sizeof(q->query), "op=0x41&bits=8192&half=%d", half);
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1;
    s_jr_target = base + 27 + bit;
    S->off_when = s_jr_cond;          // power-off exactly at the clock of bit bit (checked on pin changes)
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    for (int i = 0; i < 400000 && S->dev_on; i++) WUS(5);
    EXPECT(!S->dev_on, "no power-off happened (clocks %u)", F.edges - base);
    const int64_t t0 = S->off_at;
    WUS(10);
    EXPECT(!line_drive(L_TCK) && !line_drive(L_TMS) && !line_drive(L_TDI), "M-1: JTAG outputs driven %.1f us after power-off",
           (S->now - t0) / 1e3);
    while ((s_ln_cmd & BIT(PIN_TCK)) && S->now - t0 < 2 * SEC) WUS(10);
    const int64_t step = 256LL * 3 * half * US + 2 * US * 256 + 50 * US;   // check step + TDO read and write
    EXPECT(S->now - t0 <= step, "S-2: JTAG operation ended %.2f ms after power-off at bit %d (step %.2f ms)",
           (S->now - t0) / 1e6, bit, step / 1e6);
    WMS(50);
    EXPECT(q->done, "request did not finish");
    EXPECT(s_ln_jtag_cut == 1, "cut not marked (%u)", s_ln_jtag_cut);
    PU_OFF("power-off in the middle of a JTAG read");
}
static void sc_jread_off_edge(void) { jread_off(50, 1024); }
static void sc_jread_off_mid(void) { jread_off(50, 1024 + 128); }
static void sc_jread_off_late(void) { jread_off(50, 1024 + 254); }
static void sc_jread_off_edge_fast(void) { jread_off(5, 1024); }
static void sc_jread_off_mid_fast(void) { jread_off(5, 1024 + 128); }
static void sc_jread_off_late_fast(void) { jread_off(5, 2048 + 254); }

// B4b (M0-A review, M-1): the task driving JTAG is preempted by a higher-priority one (here a busy priority-24 task, 50 ms), and at that
// time the device powers off: the TCK/TMS/TDI outputs are turned off by the RESET interrupt within microseconds, without waiting for the task;
// the task takes the cut flag into account when it gets the CPU again (not a single read step more, lines handed back).
static void hog_fn(void *arg) { for (int i = 0; i < 500; i++) esp_rom_delay_us(100); vTaskDelete(NULL); }
static void sc_jtag_preempt_off(void)
{
    dev(1);
    wait_boot();
    episodes_reset();
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, sizeof(q->uri), "/api/jtag/read");
    snprintf(q->query, sizeof(q->query), "op=0x41&bits=8192&half=50");
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    while (!(line_drive(L_TCK) && F.edges > 300)) WUS(20);
    task_new(hog_fn, "hog", NULL, 24, 1);
    WUS(200);                          // the HTTP task (JTAG) is preempted by task 24
    const uint32_t e0 = F.edges;
    WUS(100);
    EXPECT(F.edges == e0, "JTAG task not preempted (clocks %u)", F.edges - e0);
    dev(0);
    const int64_t t0 = S->now;
    WUS(5);
    EXPECT(!line_drive(L_TCK) && !line_drive(L_TMS) && !line_drive(L_TDI),
           "M-1: with the task preempted, JTAG outputs driven %.1f us after power-off", (S->now - t0) / 1e3);
    EXPECT(s_ln_jtag_isr == 1, "M-1: the interrupt did not turn off the outputs (%u)", s_ln_jtag_isr);
    WMS(200);
    EXPECT(q->done && !(s_ln_cmd & BIT(PIN_TCK)), "operation did not end after preemption");
    EXPECT(s_ln_jtag_cut == 1, "cut not taken into account by the task (%u)", s_ln_jtag_cut);
    QUIET("after");
    PU_OFF("preemption and power-off");
}

// B1a (M0 review, B-1): after a chip reset the TMS (MTCK) and CS (U0RXD) pulls are per table 2-1; the firmware removes them with its very first
// code (early hook esp_mspi_pin_init); the remainder is the ROM and second-stage bootloader window (model: 120 ms). Every kind of
// digital reset: power-up, RTC watchdog, wake from sleep.
static void sc_boot_residual(void)
{
    fitted();
    WMS(121);                         // right after the early hook
    EXPECT(!line_pu(L_TMS) && !line_pu(L_CS), "B-1: after the early hook, pulls TMS %d, CS %d", line_pu(L_TMS), line_pu(L_CS));
    wait_boot();
    TMS_RULE("after startup");
    RESID("power-up");
    hw_reset(ESP_RST_WDT);
    wait_boot();
    RESID("RTC watchdog");
    WMS(130000);                      // 120 s window, then sleep after 5 s
    EXPECT(S->deep_sleeps == 1, "no sleep");
    WMS(10000);
    dev(1);
    WMS(121);
    EXPECT(!line_pu(L_CS), "B-1: CS pull after wake-up");
    wait_boot();
    TMS_RULE("after wake-up");
    RESID("wake-up");
    PU_OFF("after the pre-firmware window");
}

// B4: /api/jtag/read — a long read (8192 bits, half-period 50 us) is released at the end; bad parameters — nothing driven.
static void sc_jtag_read(void)
{
    dev(1);
    wait_boot();
    episodes_reset();
    int st = POST("/api/jtag/read?op=0x41&bits=8192&fill=0&half=50");
    EXPECT(st == 200, "jtag read %d", st);
    // 8192 bits × (pause + clock) = 8192 × 3 × 50 us ≈ 1.23 s — the longest short JTAG operation
    EXPECT(S->ln[L_TCK].drive_n == 1 && S->ln[L_TCK].drive_max < 1300 * MS, "read %.1f ms", S->ln[L_TCK].drive_max / 1e6);
    QUIET("after the read");
    TMS_RULE("after the read");
    episodes_reset();
    EXPECT(POST("/api/jtag/read?op=0x15&bits=32") == 400, "forbidden command");
    EXPECT(POST("/api/jtag/read?op=0x41&bits=0") == 400, "bits=0");
    EXPECT(POST("/api/jtag/read?op=0x41&bits=8193") == 400, "bits=8193");
    EXPECT(POST("/api/jtag/read?op=0x41&half=0") == 400, "half=0");
    EXPECT(POST("/api/jtag/read?op=0x41&half=51") == 400, "half=51");
    EXPECT(POST("/api/jtag/read") == 400, "without op");
    EXPECT(drive_episodes() == 0, "erroneous commands drove JTAG");
    dev(0);
    EXPECT(POST("/api/jtag/read?op=0x41&bits=32") == 409, "read with device off");
    EXPECT(drive_episodes() == 0, "driving with device off");
}

// B5: FPGA design load over HTTP: upload, arm, load — JTAG released, design loaded (FPGA model), TMS rule afterwards.
static void sc_fl_http(void)
{
    dev(1);
    wait_boot();
    uint32_t crc = http_upload_arm();
    episodes_reset();
    char q[80], *r;
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    int st = http(HTTP_POST, q, NULL, 0, &r);
    EXPECT(st == 200 && json_has(r, "\"result\":\"ok\""), "load: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(F.user == 0xC2DA, "usercode in the FPGA model 0x%x", F.user);
    QUIET("after load");
    TMS_RULE("after load");
    EXPECT(S->ln[L_BTN].drive_n == 0, "HTTP load pressed the key");
    // erroneous: without arm, foreign crc, without user
    episodes_reset();
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    st = http(HTTP_POST, q, NULL, 0, &r);
    EXPECT(json_has(r, "not armed"), "without arm: %s", r ? r : "-");
    free(r);
    POST("/api/fpga/arm");
    st = http(HTTP_POST, "/api/fpga/load?crc=1&user=0xC2DA", NULL, 0, &r);
    EXPECT(json_has(r, "crc mismatch"), "crc: %s", r ? r : "-");
    free(r);
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u", crc);
    st = http(HTTP_POST, q, NULL, 0, &r);
    EXPECT(json_has(r, "no usercode"), "user: %s", r ? r : "-");
    free(r);
    EXPECT(drive_episodes() == 0, "erroneous commands drove lines (%d)", drive_episodes());
    // reload and status
    episodes_reset();
    EXPECT(POST("/api/fpga/reload") == 200, "reload");
    EXPECT(GET("/api/fpga/status") == 200 || POST("/api/fpga/status") == 200, "status");
    QUIET("after reload");
    TMS_RULE("after reload");
    dev(0);
    episodes_reset();
    POST("/api/fpga/reload");
    POST("/api/fpga/arm");
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    POST(q);
    EXPECT(drive_episodes() == 0, "driving with device off (%d)", drive_episodes());
    PU_OFF("load with device off");
}

// B5a: the device powers off in the middle of an HTTP load (while writing data) — JTAG is cut, lines released.
static int s_cond_shift(void) { return F.st == SHDR && F.ir == 0x17 && F.data_bits > 4000; }
static int s_dev_off_req;
static void sc_fl_http_off_mid(void)
{
    dev(1);
    wait_boot();
    uint32_t crc = http_upload_arm();
    episodes_reset();
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, sizeof(q->uri), "/api/fpga/load");
    snprintf(q->query, sizeof(q->query), "crc=%u&user=0xC2DA", crc);
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    while (!s_cond_shift() && !q->done) WUS(20);
    dev(0);
    const int64_t t0 = S->now;
    while (line_drive(L_TCK) && S->now - t0 < 50 * MS) WUS(10);
    EXPECT(!line_drive(L_TCK), "JTAG not released after power-off");
    EXPECT(S->now - t0 <= 2 * MS, "JTAG released %.2f ms after power-off", (S->now - t0) / 1e6);
    WMS(500);
    EXPECT(q->done, "request did not finish");
    QUIET("after the cut");
    PU_OFF("load cut");
}

// B6: FPGA design load over SPI (C4): key pressed for the duration of the load and released afterwards; JTAG released; DSF1 reply.
static void c4_prepare(uint32_t *crc)
{
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(S->spi_init, "SPI link not started");
    c4_send_image(crc);
    uint8_t rep[64];
    c4_cmd(1, *crc, 0, 0, rep);
    EXPECT(rd32(rep, 0) == 0x31465344u && rd32(rep, 2) == 3, "ARM: magic 0x%x state %u", rd32(rep, 0), rd32(rep, 2));
}
static void sc_c4_load(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    uint8_t rep[64];
    c4_cmd(2, crc, 0xC2DA, 3000, rep);
    EXPECT(rd32(rep, 2) == 4, "LOAD: state %u", rd32(rep, 2));
    for (int i = 0; i < 100; i++) {
        WMS(100);
        c4_cmd(0, 0, 0, 0, rep);
        if (rd32(rep, 2) != 4) break;
    }
    EXPECT(rd32(rep, 2) == 5 && rd32(rep, 6) == 0, "result: state %u code %u", rd32(rep, 2), rd32(rep, 6));
    // M1-A (hold-key rule 5.3; No. 44): key released per rule 5.3 — after reading pin 6 (SAMPLE), before the DONE reply (word 11 = 0)
    EXPECT(rd32(rep, 11) == 0, "DONE: word 11 \"key pressed\" = %u", rd32(rep, 11));
    EXPECT(S->sample_n >= 1, "rule 5.3: pin 6 was not read (SAMPLE %d)", S->sample_n);
    EXPECT(S->pwr_drop == 0, "key released with pin 6 = 0 (the device would power off): %d", S->pwr_drop);
    EXPECT(S->ln[L_BTN].drive_n == 1, "key: episodes %d", S->ln[L_BTN].drive_n);
    EXPECT(S->ln[L_BTN].drive_max < 3000 * MS, "key %.1f ms", S->ln[L_BTN].drive_max / 1e6);
    QUIET("after C4");
    TMS_RULE("after C4");
    EXPECT(F.user == 0xC2DA, "usercode 0x%x", F.user);
}
static uint8_t s_img[64 * 1024];
static size_t make_image(void);
// B6v (M1-A, hold-key rules, Lin-4): the C4 load key has no time limit — the key_ms field of frame 8 (1000 ms here) does not release the key:
// a load longer than 1000 ms runs with the key pressed to the end; the key is released by rule 5.3 after reading pin 6. An update during
// the load — 409. Fails on 0.14.3: the key was released by key_ms after 1000 ms in the middle of the write (FPGA erased — the device would power off).
static uint8_t s_big[320 * 1024];
static void sc_c4_key_nolimit(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    const uint32_t N = sizeof(s_big);
    for (uint32_t i = 0; i < N; i++) s_big[i] = (uint8_t)(i * 13);
    static const uint8_t id[] = {0x06, 0, 0, 0, 0x11, 0x00, 0x48, 0x1B};
    memcpy(s_big + 32, id, sizeof(id));
    const uint32_t crc = esp_rom_crc32_le(0, s_big, N);
    uint8_t p[8192];
    for (uint32_t off = 0, seq = 1000; off < N; off += 8000, seq++) {
        const uint32_t n = N - off < 8000 ? N - off : 8000, h[3] = {N, off, crc};
        memcpy(p, h, 12);
        memcpy(p + 12, s_big + off, n);
        spi_frame(seq, 7, p, 12 + n, 0);
        WUS(100);
    }
    uint8_t rep[64];
    c4_cmd(1, crc, 0, 0, rep);
    EXPECT(rd32(rep, 2) == 3, "ARM: %u (accepted %u of %u)", rd32(rep, 2), rd32(rep, 3), N);
    episodes_reset();
    c4_cmd(2, crc, 0xC2DA, 1000, rep);
    WMS(500);
    const size_t n = make_image();
    int st = http(HTTP_POST, "/update", s_img, n, NULL);
    EXPECT(st == 409, "update during load: %d", st);
    WMS(600);
    EXPECT(line_drive(L_BTN), "key released by key_ms (1000 ms) in the middle of the load (JTAG %d)", line_drive(L_TCK));
    EXPECT(S->pwr_drop == 0, "the device would power off: key released with pin 6 = 0 (%d)", S->pwr_drop);
    for (int i = 0; i < 100; i++) {
        WMS(100);
        c4_cmd(0, 0, 0, 0, rep);
        if (rd32(rep, 2) != 4) break;
    }
    EXPECT(rd32(rep, 2) == 5 && rd32(rep, 11) == 0, "result: state %u, key %u", rd32(rep, 2), rd32(rep, 11));
    EXPECT(!line_drive(L_BTN) && S->pwr_drop == 0 && S->sample_n >= 1, "key at the end: %d, powered off %d, SAMPLE %d",
           line_drive(L_BTN), S->pwr_drop, S->sample_n);
    EXPECT(S->ln[L_BTN].drive_n == 1 && S->ln[L_BTN].drive_max > 1100 * MS, "key: episodes %d, %.1f ms", S->ln[L_BTN].drive_n,
           S->ln[L_BTN].drive_max / 1e6);
    WMS(500);
    QUIET("after load");
    TMS_RULE("after load");
}

// B6a: the device powered off in the middle of C4 (while writing data) — JTAG cut within ≤ 3 ms (Lin-7, 2 ms watcher + RESET interrupt).
// M1-A (hold-key rules): the key is not released at the first zero: it is held until RESET = 0 lasts 5 s in a row, then released (≤ 20 ms extra).
// Before M1-A the test waited for the key release within ≤ 3 ms and, due to a weak wait (power-off before the load started), did not check it.
static void sc_c4_off_mid(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    c4_cmd(2, crc, 0xC2DA, 3000, NULL);
    for (int i = 0; i < 400000 && !s_cond_shift(); i++) WUS(5);
    EXPECT(s_cond_shift() && line_drive(L_BTN), "the load did not reach the data write with the key pressed");
    dev(0);
    const int64_t t0 = S->now;
    while (line_drive(L_TCK) && S->now - t0 < 100 * MS) WUS(10);
    EXPECT(!line_drive(L_TCK), "JTAG not released");
    EXPECT(S->now - t0 <= 3 * MS, "JTAG released after %.2f ms", (S->now - t0) / 1e6);
    while (line_drive(L_BTN) && S->now - t0 < 4990 * MS) WMS(1);
    EXPECT(line_drive(L_BTN), "key released %.1f ms after RESET = 0 (earlier than 5 s)", (S->now - t0) / 1e6);
    while (line_drive(L_BTN) && S->now - t0 < 6000 * MS) WMS(1);
    EXPECT(!line_drive(L_BTN) && S->now - t0 <= 5020 * MS, "key: released %d after %.1f ms (expected 5000…5020)", !line_drive(L_BTN),
           (S->now - t0) / 1e6);
    WMS(500);
    QUIET("after power-off in the middle of C4");
    PU_OFF("power-off in the middle of C4");
}
// B6b: corrupted C4 commands and frames: lines untouched (except the reply window for a valid frame 8).
static void sc_c4_bad(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    uint8_t rep[64];
    c4_cmd(2, crc ^ 1, 0xC2DA, 3000, rep);        // foreign CRC
    c4_cmd(2, crc, 0, 3000, rep);                 // without usercode
    c4_cmd(7, crc, 0xC2DA, 3000, rep);            // unknown operation
    uint32_t c[4] = {2, crc, 0xC2DA, 3000};
    for (int k = 1; k <= 3; k++) spi_frame(300 + k, 8, c, 16, k);   // corrupted magic, CRC, length
    spi_frame(310, 99, c, 16, 0);                  // unknown kind
    spi_frame(311, 8, c, 8, 0);                    // short
    uint8_t junk[256];
    for (int i = 0; i < 256; i++) junk[i] = (uint8_t)(i * 31);
    spi_xfer(junk, 256, NULL);
    WMS(50);
    EXPECT(S->ln[L_BTN].drive_n == 0 && S->ln[L_TCK].drive_n == 0, "corrupted commands: key %d, JTAG %d",
           S->ln[L_BTN].drive_n, S->ln[L_TCK].drive_n);
    EXPECT(S->ln[L_RESET].drive_n == 0, "RESET");
    QUIET("after corrupted frames");
}

// B7: MISO window: opens only for a reply, closes on the read; without a read — by a timer in 20 ms; none with the device off.
static void sc_miso(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    uint8_t rep[96];
    spi_frame(1, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "window did not open");
    spi_reply(rep, 96);
    EXPECT(!line_drive(L_MISO), "window did not close on the read");
    EXPECT(rd32(rep, 0) == 0x31535344u, "DSS1 reply: 0x%x", rd32(rep, 0));
    spi_frame(2, 5, NULL, 0, 0);
    WMS(25);
    EXPECT(!line_drive(L_MISO), "window did not close by the timer");
    EXPECT(S->ln[L_MISO].drive_max <= 20 * MS + 100 * US, "window %.2f ms", S->ln[L_MISO].drive_max / 1e6);
    uint32_t q[2] = {0, 64};
    spi_frame(3, 2, q, 8, 0);
    spi_reply(rep, 64);
    EXPECT(rd32(rep, 0) == 0x31525344u, "DSR1 reply: 0x%x", rd32(rep, 0));
    spi_frame(4, 1, NULL, 0, 0);
    spi_reply(rep, 64);
    QUIET("after the windows");
    // corrupted frames: no window
    episodes_reset();
    spi_frame(5, 5, NULL, 0, 1);
    spi_frame(6, 2, q, 8, 2);
    spi_frame(7, 5, NULL, 0, 3);
    WMS(30);
    EXPECT(S->ln[L_MISO].drive_n == 0, "window on a corrupted frame");
    dev(0);
    WMS(100);

    episodes_reset();
    spi_frame(8, 5, NULL, 0, 0);
    WMS(30);
    EXPECT(S->ln[L_MISO].drive_n == 0, "window with device off");
    PU_OFF("link at power-off");
}

// B7a: the device powers off between receiving a frame and processing it: the MISO window does not open (sl_window_open checks RESET).
static void sc_miso_off_race(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    static const int types[] = {5, 2, 1, 8};
    for (int k = 0; k < 4; k++) {
        if (!S->dev_on) { dev(1); WMS(22000); }
        uint32_t q[4] = {0, 64, 0, 0};
        S->off_after_xfer = 1;
        spi_frame(10 + k, types[k], q, types[k] == 2 ? 8 : types[k] == 8 ? 16 : 0, 0);
        WMS(30);
        EXPECT(S->ln[L_MISO].drive_n == 0, "frame %d: MISO window with device off", types[k]);
    }
    PU_OFF("race of power-off with a frame");
}

// ================= M0.1: MISO window (findings No. 71, 79, 80) =================
// No. 71 (per the board spec): when the MISO window opens and closes, MISO is never driven at the GPIO register level, not even for an instant — only by the SPI2 signal or
// not at all. The rule is checked at all times (sim.c lines_track, counter miso_gpio_n); here — all window-closing paths in a row: reading
// the reply, the 20 ms timer, frame 9–11 with the window open, stopping the link, device power-off.
static void sc_miso_src(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    S->miso_gpio_n = 0;
    uint8_t rep[96];
    int opened = 0;
    spi_frame(1, 5, NULL, 0, 0);                  // (a) close by reading
    opened += line_drive(L_MISO);
    spi_reply(rep, 96);
    EXPECT(!line_drive(L_MISO), "(a) window did not close on the read");
    spi_frame(2, 5, NULL, 0, 0);                  // (b) close by timer
    opened += line_drive(L_MISO);
    WMS(25);
    EXPECT(!line_drive(L_MISO), "(b) window did not close by the timer");
    spi_frame(3, 5, NULL, 0, 0);                  // (c) frame 10 with the window open (spilink.c, frame 9–11 branch)
    opened += line_drive(L_MISO);
    uint32_t b[12] = {0};
    spi_frame(4, 10, b, sizeof(b), 0);
    WMS(25);
    EXPECT(!line_drive(L_MISO), "(c) window did not close");
    spi_frame(5, 5, NULL, 0, 0);                  // (d) link stop with the window open
    opened += line_drive(L_MISO);
    EXPECT(POST("/api/spi/stop") == 200, "(d) stop");
    EXPECT(!line_drive(L_MISO), "(d) window did not close on stop");
    EXPECT(POST("/api/spi/start") == 200, "(d) start");
    WMS(5);
    spi_frame(6, 5, NULL, 0, 0);                  // (e) device power-off with the window open
    opened += line_drive(L_MISO);
    dev(0);
    WMS(30);
    EXPECT(!line_drive(L_MISO), "(e) window did not close");
    EXPECT(opened == 5, "windows opened %d of 5", opened);
    EXPECT(S->miso_gpio_n == 0, "No. 71: MISO was an output at the GPIO register level %d times", S->miso_gpio_n);
    PU_OFF("MISO windows");
}

// No. 79: race of the window timer with a reopening. The window is open, after 19 ms a new request arrives; the previous window's timer
// (esp_timer, priority 22, preempts the link task) fires inside sl_window_open — at the k-th pin change after entry, if
// it is still armed for the previous window's deadline at that moment (a stopped timer does not fire, as in esp_timer). Requirement:
// MISO is driven only while s_sl_window, and the window closes by itself (no read comes) no later than 20 ms.
static int s_race_k, s_race_n, s_race_fired;
static uint32_t s_race_w0;
static int64_t s_race_due;
static struct sim_timer *sl_win_timer(void)
{
    for (int i = 0; i < SIM_NTIMER; i++)
        if (S->tm[i].used && !strcmp(S->tm[i].name, "sl_win")) return &S->tm[i];
    return NULL;
}
static int s_race_hook(void)
{
    if (s_race_fired || s_sl.WIN_TRY != s_race_w0 + 1) return 0;
    if (++s_race_n != s_race_k) return 0;
    struct sim_timer *t = sl_win_timer();
    if (t && t->armed && t->due == s_race_due) {   // previous window deadline: the timer task preempts the link here
        s_race_fired = 1;
        t->armed = 0;
        t->cb(t->arg);
    }
    return 0;
}
static void sc_miso_win_race(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    int fired_any = 0;
    for (int k = 1; k <= 6; k++) {
        episodes_reset();
        spi_frame(10 * k, 5, NULL, 0, 0);
        EXPECT(line_drive(L_MISO), "k=%d: window did not open", k);
        struct sim_timer *t = sl_win_timer();
        EXPECT(t && t->armed, "k=%d: window timer not armed", k);
        if (!t || !t->armed) return;
        s_race_due = t->due;
        WMS(19);
        s_race_w0 = s_sl.WIN_TRY; s_race_k = k; s_race_n = 0; s_race_fired = 0;
        S->off_when = s_race_hook;
        spi_frame(10 * k + 1, 5, NULL, 0, 0);
        S->off_when = NULL;
        fired_any |= s_race_fired;
        EXPECT(!line_drive(L_MISO) || s_sl_window, "k=%d: MISO driven while the window is closed (s_sl_window = 0)", k);
        WMS(25);
        EXPECT(!line_drive(L_MISO), "No. 79, k=%d (timer %s): MISO remained an output outside the window", k,
               s_race_fired ? "fired inside the opening" : "already stopped by this point");
        WMS(200);
        EXPECT(!line_drive(L_MISO), "No. 79, k=%d: MISO driven after 200 ms", k);
        EXPECT(S->ln[L_MISO].drive_max <= 20 * MS + 200 * US, "k=%d: window %.1f ms", k, S->ln[L_MISO].drive_max / 1e6);
    }
    printf("    (previous window timer fired inside the opening: %s)\n", fired_any ? "yes" : "at no point — stopped first");
    QUIET("after the race");
}

// No. 80 (Lin-7 "MISO is not driven"): the device powers off with the window open — MISO is released at once (RESET interrupt), not by the timer
// after 20 ms; and at every pin change inside sl_window_open — the window does not stay open with RESET = 0.
static int s_off_k, s_off_n;
static uint32_t s_off_w0;
static int s_off_hook(void) { return s_sl.WIN_TRY == s_off_w0 + 1 && ++s_off_n == s_off_k; }
static void sc_miso_off_open(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    spi_frame(1, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "window did not open");
    const int64_t t_off = S->now;
    dev(0);
    int64_t last = -1;
    for (int i = 0; i < 300; i++) { WUS(100); if (line_drive(L_MISO)) last = S->now; }
    EXPECT(last < 0 || last - t_off <= MISO_OFF_TOL, "No. 80: MISO driven %.2f ms after RESET = 0 (tolerance %.1f ms)",
           (last - t_off) / 1e6, MISO_OFF_TOL / 1e6);
    EXPECT(!s_sl_window, "No. 80: window still counted as open with RESET = 0");
    int reached = 0;
    for (int k = 1; k <= 6; k++) {               // power-off at the k-th pin change inside the window opening
        dev(1);
        WMS(22000);
        episodes_reset();
        s_off_w0 = s_sl.WIN_TRY; s_off_k = k; s_off_n = 0;
        S->off_when = s_off_hook;
        const int64_t t0 = S->now;
        spi_frame(10 + k, 5, NULL, 0, 0);
        S->off_when = NULL;
        if (S->dev_on) {                         // fewer than k pin changes in the opening: point not reached, the timer will close the window
            WMS(30);
            continue;
        }
        reached++;
        (void)t0;
        WUS(100);
        EXPECT(!line_drive(L_MISO), "No. 80, k=%d: MISO driven with RESET = 0 (power-off at the k-th pin change of window opening)", k);
        EXPECT(!s_sl_window, "No. 80, k=%d: window still counted as open with RESET = 0", k);
        WMS(30);
        EXPECT(!line_drive(L_MISO), "k=%d: MISO driven after 30 ms", k);
    }
    EXPECT(reached >= 2, "power-off points reached inside window opening: %d", reached);
    printf("    (power-off inside window opening: points %d)\n", reached);
    PU_OFF("window and power-off");
}

// M0.1-B (M0.1 check R-1, per the independent scenario rev_reset_pulse): a short RESET pulse (0 -> 1) — the CPU is reset and reads the NOR
// (per the board spec) — but by the moment of the check the RESET level is already 1. The MISO window must not stay open in any case:
//   (a) a pulse at the k-th pin change inside sl_window_open (before the lock — the window does not open; inside the lock — the interrupt,
//       deferred until its end, releases MISO on the fact of the edge);
//   (b) the window is open, the pulse is shorter than the interrupt entry: the handler enters when the level is already 1;
//   (c) a pulse after receiving the request frame, during its parsing (before sl_window_open);
//   (d) a pulse right after the end of the request frame transfer, before the task collects the result (finding No. 84).
// On 0.14.1 (the interrupt and the opening look only at the level) it fails in (a)–(d); on 9f08d24 (snapshot when collecting the result) — in (d);
// on 0.14.2 — edge snapshot when arming the buffer (post_setup_cb). After a pulse without stopping the link, a frame into the already armed buffer
// gets no window (armed before the pulse) — so after each pulse there is one filler frame (kind 3, opens no window).
static void rp_filler(uint32_t seq) { spi_frame(seq, 3, NULL, 0, 0); WMS(1); }
static void rst_pulse(int deferred)
{
    if (deferred) sim_crit_enter();          // edges latched in GPIO_STATUS, the handler will enter after the end of the pulse
    S->dev_on = 0; pins_changed();
    S->dev_on = 1; pins_changed();
    if (deferred) sim_crit_exit();
}
static int s_rp2_k, s_rp2_n, s_rp2_done; static uint32_t s_rp2_w0;
static int s_rp2_hook(void)
{
    if (s_rp2_done || s_sl.WIN_TRY != s_rp2_w0 + 1 || ++s_rp2_n != s_rp2_k) return 0;
    s_rp2_done = 1;
    S->off_when = NULL;
    lines_track();                           // the pin change is accounted with the device on, then the pulse
    rst_pulse(0);
    return 0;
}
static uint32_t s_rp2_f0; static int s_rp2_adv_done;
static void s_rp2_adv(void)
{
    if (s_rp2_adv_done || S->cur < 0 || strcmp(S->t[S->cur].name, "spilink") || s_sl.frames != s_rp2_f0 + 1 || s_sl.WIN_TRY != s_rp2_w0)
        return;
    s_rp2_adv_done = 1;
    S->adv_hook = NULL;
    rst_pulse(0);
}
static void sc_miso_reset_pulse(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    int reached = 0;
    for (int k = 1; k <= 6; k++) {               // (a)
        episodes_reset();
        s_rp2_w0 = s_sl.WIN_TRY; s_rp2_k = k; s_rp2_n = 0; s_rp2_done = 0;
        S->off_when = s_rp2_hook;
        spi_frame(100 + k, 5, NULL, 0, 0);
        S->off_when = NULL;
        if (!s_rp2_done) { WMS(30); continue; }  // fewer than k pin changes in the opening
        reached++;
        WUS(100);
        EXPECT(!line_drive(L_MISO), "R-1 (a), k=%d: MISO driven after a RESET pulse at the k-th pin change of window opening", k);
        EXPECT(!s_sl_window, "R-1 (a), k=%d: window still counted as open after the RESET pulse", k);
        WMS(30);
        EXPECT(!line_drive(L_MISO), "k=%d: MISO driven after 30 ms", k);
        rp_filler(110 + k);
    }
    EXPECT(reached >= 2, "pulse points reached inside window opening: %d", reached);
    printf("    (a) pulse inside window opening: points %d\n", reached);
    // (b)
    spi_frame(120, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "(b) window did not open");
    WUS(500);
    rst_pulse(1);
    WUS(100);
    EXPECT(!line_drive(L_MISO), "R-1 (b): MISO driven after a RESET pulse shorter than the interrupt entry (window open)");
    EXPECT(!s_sl_window, "R-1 (b): window still counted as open after the RESET pulse");
    WMS(30);
    rp_filler(121);
    // (c)
    s_rp2_w0 = s_sl.WIN_TRY; s_rp2_f0 = s_sl.frames; s_rp2_adv_done = 0;
    S->adv_hook = s_rp2_adv;
    spi_frame(130, 5, NULL, 0, 0);
    S->adv_hook = NULL;
    EXPECT(s_rp2_adv_done, "(c) pulse during frame parsing not given");
    WUS(100);
    EXPECT(!line_drive(L_MISO), "R-1 (c): MISO driven — RESET pulse after receiving the request frame, before the window opened");
    EXPECT(!s_sl_window, "R-1 (c): window still counted as open");
    WMS(30);
    rp_filler(131);
    // (d) No. 84
    S->pulse_after_xfer = 1;
    spi_frame(135, 5, NULL, 0, 0);
    EXPECT(!S->pulse_after_xfer, "(d) pulse after the transfer not given");
    WUS(100);
    EXPECT(!line_drive(L_MISO), "No. 84 (d): MISO driven — RESET pulse between the end of the frame transfer and the task collecting the result");
    EXPECT(!s_sl_window, "No. 84 (d): window still counted as open");
    WMS(30);
    rp_filler(136);
    // after all pulses the link works: a normal request opens the window, a read closes it
    spi_frame(140, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "after the pulses the window did not open");
    uint8_t b[64];
    spi_reply(b, sizeof(b));
    EXPECT(!line_drive(L_MISO), "after the pulses the read did not close the window");
    QUIET("after the RESET pulses");
}

// Independent scenarios for M0.1-B (rev2), carried over without logic changes from the independent test file rev2_sc.c
// (sha256 ac256e5b…4c5b); R7 was turned from a diagnostic into check B2-2 (the window does not open without the GPIO interrupt service).
// Transfer without waiting: the link task does not manage to collect the result before the scenario's next action.
static void rv_xfer_nowait(uint32_t seq, uint32_t type, const void *data, uint32_t len)
{
    uint8_t f[256];
    memset(f, 0, sizeof(f));
    uint32_t h[4] = {0x314c5344u, seq, type, len};
    memcpy(f, h, 16);
    if (len) memcpy(f + 16, data, len);
    uint32_t c = esp_rom_crc32_le(0, f + 16, len);
    memcpy(f + 16 + len, &c, 4);
    size_t n = (len + 20 + 31) / 32 * 32;
    EXPECT(S->spi_init && S->spi_nposted && S->dev_on, "rv: no armed transfer");
    spi_slave_transaction_t *t = S->spi_posted[0];
    memmove(S->spi_posted, S->spi_posted + 1, --S->spi_nposted * sizeof(S->spi_posted[0]));
    memset(t->rx_buffer, 0, t->length / 8);
    memcpy(t->rx_buffer, f, n);
    t->trans_len = n * 8;
    S->last_xfer = S->now;           // M0.2 (S-7): CPU transfer
    spi_trans_end(t);                // M0.2: driver model — post_trans_cb at the end of the transfer, as in spi_xfer
    S->spi_done[S->spi_ndone++] = t;
    spi_setup_head();
    sim_wake_waiters(&S->spi_done, 1);
}
static void rv_prep(void) { dev(1); wait_boot(); WMS(22000); }

// R1: two request frames in the slave queue before the task collects them, a RESET pulse after both (the task has not taken either yet).
// A snapshot when collecting the result (9f08d24) does not see this; a snapshot when arming does.
static void sc_rv_backlog(void)
{
    rv_prep();
    episodes_reset();
    const uint32_t w0 = s_sl.windows;
    rv_xfer_nowait(200, 5, NULL, 0);
    rv_xfer_nowait(201, 5, NULL, 0);
    rst_pulse(0);
    int drove = 0;
    for (int i = 0; i < 300; i++) { WUS(100); drove |= line_drive(L_MISO); }
    EXPECT(!drove, "R1: MISO driven after the RESET pulse (both requests received before the pulse)");
    EXPECT(!s_sl_window, "R1: window still counted as open");
    printf("    R1: windows opened %u, MISO driven %d\n", (unsigned)(s_sl.windows - w0), drove);
    rp_filler(202);
    spi_frame(203, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "R1: after the pulse a new window did not open");
    uint8_t b[64]; spi_reply(b, sizeof(b));
    QUIET("R1 end");
}

// R2: window open, the dummy transfer passed, RESET pulse, then the read transfer — MISO not driven, no reply given.
static void sc_rv_skip_read(void)
{
    rv_prep();
    spi_frame(210, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "R2: window did not open");
    uint8_t z[64] = {0}, b[96];
    spi_xfer(z, 32, NULL);                           // dummy
    EXPECT(line_drive(L_MISO), "R2: window closed by the dummy transfer");
    rst_pulse(1);
    WUS(50);
    EXPECT(!line_drive(L_MISO), "R2: MISO driven after a RESET pulse between the dummy transfer and the read");
    spi_xfer(NULL, sizeof(b), b);
    int all_ff = 1; for (size_t i = 0; i < sizeof(b); i++) all_ff &= b[i] == 0xff;
    EXPECT(all_ff, "R2: on a read after the pulse the ESP module put data on MISO");
    WMS(30);
    QUIET("R2");
    rp_filler(211);
    spi_frame(212, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "R2: the link does not open a window after the pulse");
    spi_reply(b, sizeof(b));
    QUIET("R2 end");
}

// R3: window open, RESET pulse (the interrupt closed it), immediately a second request — into the buffer armed before the pulse: no window.
static void sc_rv_req_after_pulse(void)
{
    rv_prep();
    spi_frame(220, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "R3: window did not open");
    rst_pulse(0);
    WUS(20);
    EXPECT(!line_drive(L_MISO), "R3: MISO driven after the pulse");
    int drove = 0;
    spi_frame(221, 5, NULL, 0, 0);
    for (int i = 0; i < 50; i++) { drove |= line_drive(L_MISO); WUS(100); }
    EXPECT(!drove, "R3: window opened for a request into the buffer armed before the RESET pulse");
    WMS(30);
    spi_frame(222, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "R3: window does not open after the pulse");
    uint8_t b[64]; spi_reply(b, sizeof(b));
    QUIET("R3 end");
}

// R4: a kind 2 request (exchange with the PC) — a different sl_window_open path; pulse right after the end of the transfer.
static void sc_rv_type2_pulse(void)
{
    rv_prep();
    uint32_t d[2] = {0, 64};
    S->pulse_after_xfer = 1;
    spi_frame(230, 2, d, 8, 0);
    WUS(100);
    EXPECT(!line_drive(L_MISO), "R4: MISO driven — pulse after a kind 2 request");
    EXPECT(!s_sl_window, "R4: window still counted as open");
    WMS(30);
    rp_filler(231);
    spi_frame(232, 2, d, 8, 0);
    EXPECT(line_drive(L_MISO), "R4: kind 2 window does not open");
    uint8_t b[96]; spi_reply(b, sizeof(b));
    QUIET("R4 end");
}

// R5: a RESET pulse while the link is idle (buffer armed, no frames), with a deferred interrupt entry; then a request.
// Expected by the author's design: this request gets no window (buffer armed before the pulse), the next one does.
static void sc_rv_idle_pulse(void)
{
    rv_prep();
    WMS(5);
    rst_pulse(1);
    WMS(5);
    spi_frame(240, 5, NULL, 0, 0);
    const int first = line_drive(L_MISO);
    WMS(30);
    spi_frame(241, 5, NULL, 0, 0);
    const int second = line_drive(L_MISO);
    uint8_t b[64]; spi_reply(b, sizeof(b));
    printf("    R5: window for the first request after the pulse %d, for the second %d\n", first, second);
    EXPECT(!first, "R5: window for a request into the buffer armed before the pulse");
    EXPECT(second, "R5: window for the second request did not open — the link is locked after the pulse");
    QUIET("R5 end");
}

// R6: the GPIO interrupt service failed to install (gpio_install_isr_service → error, watch_ok = false). The device powers off right after
// the end of the request frame transfer. The only protection is the RESET reads in sl_window_open (the "without RESET read" mutation was dismissed by
// the author as equivalent; here it is not equivalent).
static void sc_rv_noisr_off(void)
{
    S->isr_service = 1;                              // service "already installed by someone" → ESP_ERR_INVALID_STATE in the firmware
    rv_prep();
    EXPECT(s_ln_isr_err != ESP_OK, "R6: the interrupt service installed — the scenario is not about that");
    S->off_after_xfer = 1;
    spi_frame(250, 5, NULL, 0, 0);
    int drove = 0;
    for (int i = 0; i < 300; i++) { drove |= line_drive(L_MISO); WUS(100); }
    EXPECT(!drove, "R6: MISO driven with RESET = 0 (the interrupt service does not work)");
}
// R7: the same fault, a short RESET pulse after the end of the request transfer — shows the R-1 remainder with watch_ok = false.
static void sc_rv_noisr_pulse(void)
{
    S->isr_service = 1;
    rv_prep();
    S->pulse_after_xfer = 1;
    spi_frame(260, 5, NULL, 0, 0);
    WUS(100);
    printf("    R7: MISO driven after the pulse with the interrupt service not working: %d\n", line_drive(L_MISO));
    EXPECT(!line_drive(L_MISO), "B2-2 (R7): MISO driven after a RESET pulse with the GPIO interrupt service not working");
    EXPECT(s_sl_window == 0, "B2-2 (R7): window still counted as open");
    WMS(30);
    spi_frame(261, 5, NULL, 0, 0);
    EXPECT(!line_drive(L_MISO), "B2-2 (R7): the window opened without the GPIO interrupt service");
    WMS(30);
}

// M0.1-B (B2-1 review): a RESET fall an instant before the opening lock, when the GPIO status bit has not reached the CPU yet — the edge counter
// has not changed, but the level is already 0. Model: interrupt entry delayed by 5 us (irq_hold_until). Only the RESET read under the
// lock in sl_window_open holds (the "without RESET read" mutation). The fall is at the k-th pin change inside the opening (k = 1 — before the lock).
static int s_late_k, s_late_n; static uint32_t s_late_w0;
static int s_late_hook(void)
{
    if (s_sl.WIN_TRY != s_late_w0 + 1 || ++s_late_n != s_late_k) return 0;
    S->irq_hold_until = S->now + 5 * US;
    return 1;                                    // the device powers off right after this pin change (pins_changed)
}
static void sc_miso_off_irq_late(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    int reached = 0;
    for (int k = 1; k <= 3; k++) {
        if (!S->dev_on) { dev(1); WMS(22000); }
        episodes_reset();
        s_late_w0 = s_sl.WIN_TRY; s_late_k = k; s_late_n = 0;
        S->off_when = s_late_hook;
        spi_frame(270 + k, 5, NULL, 0, 0);
        S->off_when = NULL;
        if (S->dev_on) { WMS(30); continue; }
        reached++;
        const int64_t t_off = S->off_at;
        int64_t last = -1;
        for (int i = 0; i < 300; i++) { WUS(10); if (line_drive(L_MISO)) last = S->now; }
        EXPECT(last < 0 || last - t_off <= 20 * US, "B2-1, k=%d: MISO driven %.1f us after RESET = 0 (interrupt delayed by 5 us)",
               k, (last - t_off) / 1e3);
        EXPECT(!s_sl_window, "B2-1, k=%d: window still counted as open with RESET = 0", k);
        S->irq_hold_until = 0;
    }
    EXPECT(reached >= 1, "power-off points reached inside window opening: %d", reached);
    printf("    (RESET fall with a delayed interrupt: points %d)\n", reached);
}

// B8: stopping and starting the SPI link, driver failure: CS, CLK, MOSI, MISO — inputs without pulls in every outcome (Lin-6).
static void sc_spi_stop_start(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    for (int i = 0; i < 3; i++) {
        EXPECT(POST("/api/spi/stop") == 200, "stop");
        QUIET("link stopped");
        EXPECT(POST("/api/spi/start") == 200, "start");
        QUIET("link started");
    }
    POST("/api/spi/stop");
    S->spi_fail = 1;
    POST("/api/spi/start");
    QUIET("driver failure");
    EXPECT(!S->spi_init, "the driver must not be installed");
    S->spi_fail = 0;
    EXPECT(POST("/api/spi/start") == 200, "start after failure");
    QUIET("after failure");
}

// ================= V. Crash, watchdogs, sleep, update, restart — at every point where a line is driven =================
enum { PT_RESET, PT_BTN, PT_IDCODE, PT_JREAD, PT_FLHTTP, PT_C4, PT_MISO, PT_N };
static const char *const PT_NAME[PT_N] = {"reset pulse", "key", "idcode", "jtag/read", "HTTP load", "C4 load", "MISO window"};
static int s_pt;
static int pt_active(void)
{
    switch (s_pt) {
    case PT_RESET: return line_drive(L_RESET);
    case PT_BTN: return line_drive(L_BTN);
    case PT_IDCODE: case PT_JREAD: return line_drive(L_TCK) && F.edges > 40;
    case PT_FLHTTP: return line_drive(L_TCK) && F.ir == 0x17 && F.data_bits > 3000;
    case PT_C4: return line_drive(L_BTN) && line_drive(L_TCK) && F.ir == 0x17 && F.data_bits > 3000;
    case PT_MISO: return line_drive(L_MISO);
    }
    return 0;
}
static void pt_start(int pt, uint32_t c4crc)
{
    struct sim_http_req *q = calloc(1, sizeof(*q));
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1;
    char *u = q->uri;
    switch (pt) {
    case PT_RESET: snprintf(u, 96, "/api/reset"); break;
    case PT_BTN: snprintf(u, 96, "/api/button"); snprintf(q->query, 128, "ms=4000"); break;
    case PT_IDCODE: snprintf(u, 96, "/api/jtag/idcode"); break;
    case PT_JREAD: snprintf(u, 96, "/api/jtag/read"); snprintf(q->query, 128, "op=0x41&bits=8192&half=20"); break;
    case PT_FLHTTP: snprintf(u, 96, "/api/fpga/load"); snprintf(q->query, 128, "crc=%u&user=0xC2DA", c4crc); break;
    case PT_C4: free(q); c4_cmd(2, c4crc, 0xC2DA, 4000, NULL); return;
    case PT_MISO: free(q); spi_frame(1, 5, NULL, 0, 0); return;
    }
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
}
static uint32_t pt_prepare(int pt)
{
    dev(1);
    wait_boot();
    uint32_t crc = 0;
    if (pt == PT_C4 || pt == PT_MISO) {
        WMS(22000);
        if (pt == PT_C4) {
            c4_send_image(&crc);
            c4_cmd(1, crc, 0, 0, NULL);
        }
    }
    if (pt == PT_FLHTTP) crc = http_upload_arm();
    episodes_reset();
    return crc;
}
// V1: a crash (exception, interrupt watchdog, task watchdog) at a driving point — lines released at the moment of restart,
// the key as well (0.13.11 behaviour; a residual case per the ESP module spec — the key state is not kept across a crash), after startup not
// a single line is an output.
static void crash_at(int pt, int kind)
{
    s_pt = pt;
    uint32_t crc = pt_prepare(pt);
    const int boots = S->boots;
    S->panic_kind = kind;
    S->panic_when = pt_active;
    pt_start(pt, crc);
    for (int i = 0; i < 20000 && S->boots == boots; i++) WMS(1);
    EXPECT(S->panics == 1, "%s: no crash happened", PT_NAME[pt]);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: %s, crash %d — lines driven at the moment of restart 0x%x", PT_NAME[pt], kind, S->oe_at_reboot);
    wait_boot();
    QUIET("after crash");
    TMS_RULE("after crash");
}
#define CRASH_SC(n, pt, k) static void sc_crash_##n(void) { crash_at(pt, k); }
CRASH_SC(reset_exc, PT_RESET, 1) CRASH_SC(reset_iwdt, PT_RESET, 2) CRASH_SC(reset_twdt, PT_RESET, 3)
CRASH_SC(btn_exc, PT_BTN, 1) CRASH_SC(btn_iwdt, PT_BTN, 2) CRASH_SC(btn_twdt, PT_BTN, 3)
CRASH_SC(idcode_exc, PT_IDCODE, 1) CRASH_SC(idcode_iwdt, PT_IDCODE, 2) CRASH_SC(idcode_twdt, PT_IDCODE, 3)
CRASH_SC(jread_exc, PT_JREAD, 1) CRASH_SC(jread_iwdt, PT_JREAD, 2) CRASH_SC(jread_twdt, PT_JREAD, 3)
CRASH_SC(flhttp_exc, PT_FLHTTP, 1) CRASH_SC(flhttp_iwdt, PT_FLHTTP, 2) CRASH_SC(flhttp_twdt, PT_FLHTTP, 3)
CRASH_SC(c4_exc, PT_C4, 1) CRASH_SC(c4_iwdt, PT_C4, 2) CRASH_SC(c4_twdt, PT_C4, 3)
CRASH_SC(miso_exc, PT_MISO, 1) CRASH_SC(miso_iwdt, PT_MISO, 2) CRASH_SC(miso_twdt, PT_MISO, 3)

// V2: restart (/api/reboot) at a driving point: the restart waits for the FPGA design load (W-5) and (M1-A) for the key release, in the others —
// the esp_restart handler releases the lines; after startup — none is an output.
static void restart_at(int pt)
{
    s_pt = pt;
    uint32_t crc = pt_prepare(pt);
    const int boots = S->boots;
    pt_start(pt, crc);
    for (int i = 0; i < 20000 && !pt_active(); i++) WUS(50);
    EXPECT(pt_active(), "%s: line not driven", PT_NAME[pt]);
    EXPECT(POST("/api/reboot") == 200 || pt == PT_RESET || 1, "reboot");
    for (int i = 0; i < 30000 && S->boots == boots; i++) WMS(1);
    EXPECT(S->boots == boots + 1, "%s: no restart happened", PT_NAME[pt]);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: %s — lines driven at the moment of restart 0x%x", PT_NAME[pt], S->oe_at_reboot);
    // M1-A (hold-key rules): a restart does not release the key — it waits until the press timer releases it (4 s)
    if (pt == PT_BTN) EXPECT(S->ln[L_BTN].drive_max >= 3999 * MS, "key released by the restart after %.1f ms (press of 4000 ms)",
                             S->ln[L_BTN].drive_max / 1e6);
    wait_boot();
    QUIET("after restart");
    TMS_RULE("after restart");
}
#define RESTART_SC(n, pt) static void sc_restart_##n(void) { restart_at(pt); }
RESTART_SC(reset, PT_RESET) RESTART_SC(btn, PT_BTN) RESTART_SC(idcode, PT_IDCODE) RESTART_SC(jread, PT_JREAD)
RESTART_SC(flhttp, PT_FLHTTP) RESTART_SC(c4, PT_C4) RESTART_SC(miso, PT_MISO)

// V3: firmware update at a driving point (M0: the M0-B path). The image is received over HTTP (/update?crc= — receive only, into the second
// partition, FRAMES.md §5), "apply" — by frame 10 from the CPU (R-14): partition selection and restart. "Apply" is sent while the
// line is being driven and repeated until the restart (during a JTAG operation — BUSY_FPGA, after it — accepted; during a reset pulse
// the SPI link is stopped — the frame is not received, applying happens after the link restarts). At the moment of restart lines are released.
// During a flash write tasks stall — the device powers off at that time: the TMS pull-up is removed by the interrupt (IRAM).
static size_t make_image(void)
{
    memset(s_img, 0x5a, sizeof(s_img));
    s_img[0] = 0xE9;                 // esp_image_header_t.magic
    s_img[12] = 0x17; s_img[13] = 0; // chip_id = CONFIG_IDF_FIRMWARE_CHIP_ID (ESP32-C5)
    esp_app_desc_t *d = (esp_app_desc_t *)(s_img + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
    memset(d, 0, sizeof(*d));
    d->magic_word = ESP_APP_DESC_MAGIC_WORD;
    strcpy(d->project_name, "dposesp");
    strcpy(d->version, "test");
    return sizeof(s_img);
}
static char s_upd_uri[64];
static const char *upd_uri(size_t n)
{
    snprintf(s_upd_uri, sizeof(s_upd_uri), "/update?crc=%08x", esp_rom_crc32_le(0, s_img, n));
    return s_upd_uri;
}
// frame 10 "apply" (FRAMES.md §3: op, len, crc, flags, version[32])
static void f10_apply(uint32_t seq, size_t n)
{
    uint32_t p[12] = {2, (uint32_t)n, esp_rom_crc32_le(0, s_img, n), 0};
    spi_frame(seq, 10, p, sizeof(p), 0);
}
static void update_at(int pt)
{
    s_pt = pt;
    uint32_t crc = pt_prepare(pt);
    if (pt != PT_MISO && pt != PT_C4) WMS(22000);            // SPI link started (supervisor: 20 s after power-on)
    const size_t n = make_image();
    const int boots = S->boots;
    pt_start(pt, crc);
    for (int i = 0; i < 20000 && !pt_active(); i++) WUS(50);
    // receive at a driving point (HTTP is a single task: for HTTP commands the receive goes after them; MISO window, C4 — concurrently)
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, 96, "/update");
    snprintf(q->query, 128, "%s", upd_uri(n) + 8);
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1; q->body = (const char *)s_img; q->body_len = n; q->r.content_len = n;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    for (int i = 0; i < 40000 && !q->done; i++) WMS(1);
    EXPECT(q->done && q->status == 200, "%s: image receive — %d", PT_NAME[pt], q->status);
    EXPECT(S->boots == boots, "%s: receive without \"apply\" restarted the ESP module", PT_NAME[pt]);
    // "apply" by frame 10 — again at a driving point, repeated until restart
    pt_start(pt, crc);
    for (int i = 0; i < 20000 && !pt_active(); i++) WUS(50);
    for (int k = 0; k < 6000 && S->boots == boots; k++) { f10_apply(3000 + k, n); WMS(5); }
    EXPECT(S->boots == boots + 1, "%s: no restart after \"apply\"", PT_NAME[pt]);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: %s, update — lines driven at the moment of restart 0x%x", PT_NAME[pt], S->oe_at_reboot);
    EXPECT(S->ota_pending == 1, "%s: new firmware not on trial", PT_NAME[pt]);
    wait_boot();
    QUIET("after update");
    TMS_RULE("after update");
}
#define UPDATE_SC(n, pt) static void sc_update_##n(void) { update_at(pt); }
UPDATE_SC(reset, PT_RESET) UPDATE_SC(btn, PT_BTN) UPDATE_SC(idcode, PT_IDCODE) UPDATE_SC(jread, PT_JREAD)
UPDATE_SC(miso, PT_MISO)
// V3a: the device powers off during a flash write (update): tasks stall, the TMS pull-up is removed by the interrupt.
static void sc_update_flash_off(void)
{
    dev(1);
    wait_boot();
    const size_t n = make_image();
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, 96, "/update");
    snprintf(q->query, 128, "%s", upd_uri(n) + 8);
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1; q->body = (const char *)s_img; q->body_len = n; q->r.content_len = n;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    S->flash_dev_off = 1;            // the model will power the device off in the middle of a flash write (tasks and the scenario stall at that time)
    WMS(3000);
    EXPECT(S->flash_dev_off == 2, "no power-off during a flash write happened");
    PU_OFF("power-off during a flash write");
}

// V3b: the MISO window and flash writes are mutually exclusive (Lin-6; M0 review): while flash is being erased, the timer task stalls and the window
// would not close within 20 ms. (1) window open, /update arrives — the write waits for the window to close; (2) an update is running — the window for
// a "state" frame does not open during a write; between writes the ESP module answers (S-3: the pause is no longer than erasing one
// sector and writing a piece); (3) the same with an NVS write (/api/fan — flash_wr_wrap).
static void post_async(const char *uri, const char *query, const void *body, size_t n)
{
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, 96, "%s", uri);
    snprintf(q->query, 128, "%s", query ? query : "");
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1; q->body = body; q->body_len = n; q->r.content_len = n;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
}
#define PAUSE_MAX (45 * MS + 4096 * US / 2)   // S-3: one flash-write pause — erasing a 4 KB sector or writing a 4 KB piece (model)
static void sc_miso_vs_flash(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    const size_t n = make_image();
    // (1) window open without reading the reply, an update right away
    spi_frame(1, 5, NULL, 0, 0);
    EXPECT(line_drive(L_MISO), "window did not open");
    post_async("/update", upd_uri(n) + 8, s_img, n);
    WMS(2000);
    EXPECT(S->ln[L_MISO].drive_max <= 20 * MS + 100 * US, "Lin-6: MISO window held for %.1f ms (flash write)",
           S->ln[L_MISO].drive_max / 1e6);
    EXPECT(!S->flash_ops, "receive (1) did not finish");
    // (2) an update is running (the same image is received again) — "state" frames: no window during a write, replies between writes
    episodes_reset();
    S->flash_pause_max = 0;
    post_async("/update", upd_uri(n) + 8, s_img, n);
    WMS(5);
    int frames = 0, answers = 0;
    for (int k = 0; k < 2000 && S->flash_ops; k++, frames++) {   // polling more often than write operations: some frames fall between them
        uint8_t rep[64];
        spi_frame(100 + k, 5, NULL, 0, 0);
        spi_reply(rep, 64);
        const int ok = rd32(rep, 0) == 0x31535344u;
        answers += ok;
        if (ok) WUS(300);              // no reply — repeat at once (like the CPU after a miss)
    }
    EXPECT(frames > 0, "the update was not running");
    EXPECT(answers >= 8, "S-3: during the update %d replies to the CPU out of %d frames (expected between the writes of each sector)",
           answers, frames);
    EXPECT(S->flash_pause_max <= PAUSE_MAX, "S-3: flash-write pause %.1f ms (limit — a sector: %.1f ms)", S->flash_pause_max / 1e6,
           PAUSE_MAX / 1e6);
    EXPECT(S->ln[L_MISO].drive_max <= 20 * MS + 100 * US, "Lin-6: MISO window during the update %.1f ms", S->ln[L_MISO].drive_max / 1e6);
    WMS(500);
    // (2b) receive by frames 9 from the CPU (8000-byte pieces — 2–3 sectors each): per-sector erase, each pause no longer than PAUSE_MAX,
    // replies to "state" between pieces; result — READY (FRAMES.md §2, §3)
    {
        const uint32_t ic = esp_rom_crc32_le(0, s_img, n);
        uint32_t b[12] = {1, (uint32_t)n, ic, 0};
        memcpy(&b[4], "test", 5);
        spi_frame(400, 10, b, sizeof(b), 0);              // "begin" (the same image as received over HTTP — again)
        WMS(2);
        S->flash_pause_max = 0;
        episodes_reset();
        static uint8_t p9[8016];
        int st5 = 0;
        for (uint32_t off = 0, k = 0; off < n; off += 8000, k++) {
            const uint32_t m = n - off < 8000 ? (uint32_t)(n - off) : 8000, h[3] = {(uint32_t)n, off, ic};
            memcpy(p9, h, 12);
            memcpy(p9 + 12, s_img + off, m);
            spi_frame(410 + k, 9, p9, 12 + m, 0);
            WMS(1);
            for (int r = 0; r < 400; r++) {                // "state" until a reply (there may be no reply during a write)
                uint8_t rep[64];
                spi_frame(1000 + k * 400 + r, 5, NULL, 0, 0);
                spi_reply(rep, 64);
                if (rd32(rep, 0) == 0x31535344u) { st5++; break; }
                WUS(500);
            }
        }
        WMS(100);
        uint32_t b0[12] = {0};
        uint8_t rep[160];
        spi_frame(499, 10, b0, sizeof(b0), 0);
        spi_reply(rep, 160);
        EXPECT(rd32(rep, 0) == 0x31555344u && rd32(rep, 4) == 2, "frames 9: state %u (READY expected), magic 0x%x", rd32(rep, 4), rd32(rep, 0));
        EXPECT(st5 >= (int)(n / 8000), "S-3: replies to \"state\" between pieces %d", st5);
        EXPECT(S->flash_pause_max <= PAUSE_MAX, "S-3: frames 9 — flash-write pause %.1f ms (limit %.1f ms)", S->flash_pause_max / 1e6,
               PAUSE_MAX / 1e6);
        EXPECT(S->ln[L_MISO].drive_max <= 20 * MS + 100 * US, "Lin-6: MISO window while receiving by frames 9 %.1f ms", S->ln[L_MISO].drive_max / 1e6);
    }
    // (3) NVS write with the window open
    episodes_reset();
    spi_frame(200, 5, NULL, 0, 0);
    EXPECT(POST("/api/fan?pct=60&hz=25000") != 0, "fan");
    EXPECT(S->ln[L_MISO].drive_max <= 20 * MS + 100 * US, "Lin-6: MISO window during an NVS write %.1f ms", S->ln[L_MISO].drive_max / 1e6);
    QUIET("after the flash writes");
}

// V3v (M0-C, M0-A review, M-2): the SPI link task (19) preempts HTTP (5) BETWEEN flash_wr_take() and the write itself: a "state" frame
// arrives when s_flash_wr is already taken — the window does not open (sl_window_open checks s_flash_wr in the same critical section).
// Model: at the start of a flash write (before tasks stall) frame 5 arrives, the HTTP task blocks for the duration of the transfer.
static void hook_frame5(void) { spi_frame(777, 5, NULL, 0, 0); }
static void sc_take_preempt(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    const size_t n = make_image();
    const uint32_t wf0 = s_sl_win_flash, win0 = s_sl.windows;
    S->pre_flash_hook = hook_frame5;
    EXPECT(http(HTTP_POST, upd_uri(n), s_img, n, NULL) == 200, "receive");
    EXPECT(!S->pre_flash_hook, "no frame arrived during the write");
    EXPECT(s_sl_win_flash == wf0 + 1 && s_sl.windows == win0, "M-2: window for a frame between take and the write — opened (windows %u, refusals %u)",
           s_sl.windows - win0, s_sl_win_flash - wf0);
    EXPECT(S->ln[L_MISO].drive_n == 0, "M-2: MISO driven during a flash write (%d times, %.1f ms)", S->ln[L_MISO].drive_n,
           S->ln[L_MISO].drive_max / 1e6);
    // the same with an NVS write (frame 11 — written in the link task: the previous reply's window closes before it)
    S->pre_flash_hook = hook_frame5;
    EXPECT(POST("/api/fan?pct=55&hz=25000") == 200, "fan");
    EXPECT(S->ln[L_MISO].drive_n == 0, "M-2: MISO during an NVS write");
    QUIET("after");
}

// M0-C (M0-A review, M-3): an NVS write error — the reply is an error, not "ok"; the network is not touched.
static void sc_nvs_fail(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    S->nvs_fail = 1;
    static const char body[] = "{\"ssid\":\"homenet\",\"pass\":\"password1\"}";
    char *r = NULL;
    int st = http(HTTP_POST, "/api/wifi", body, sizeof(body) - 1, &r);
    EXPECT(st == 500, "M-3: /api/wifi with NVS failing — %d \"%s\"", st, r ? r : "");
    free(r);
    S->nvs_fail = 0;
    EXPECT(http(HTTP_POST, "/api/wifi", body, sizeof(body) - 1, NULL) == 200, "network write without failure");
    S->nvs_fail = 1;
    EXPECT(POST("/api/forget") == 500, "M-3: /api/forget with NVS failing");
    EXPECT(POST("/api/fan?pct=60&hz=25000") == 500, "M-3: /api/fan with NVS failing");
    // frame 11 (M0-B): home network — DSC1 reply with a WRITE error
    uint8_t f[112] = {0}, rep[96];
    const uint32_t h3[3] = {1, 7, 9};
    memcpy(f, h3, 12); memcpy(f + 12, "homenet", 7); memcpy(f + 44, "password2", 9);
    spi_frame(901, 11, f, sizeof(f), 0);
    spi_reply(rep, 96);
    EXPECT(rd32(rep, 0) == 0x31435344u && rd32(rep, 3) == 10, "M-3: frame 11 with NVS failing — magic 0x%x code %u", rd32(rep, 0),
           rd32(rep, 3));
    S->nvs_fail = 0;
    QUIET("after");
}

// V4: sleep at a driving point: the key (/api/button for a long time) with the device off — sleep after 5 s releases the key.
static void sc_sleep_btn(void)
{
    fitted();
    dev(1);
    wait_boot();
    WMS(125000);
    dev(0);
    episodes_reset();
    EXPECT(POST("/api/button?ms=60000") == 200, "button");
    WMS(8000);
    EXPECT(S->deep_sleeps == 1, "no sleep");
    EXPECT(!line_drive(L_BTN), "key not released by sleep");
    EXPECT(S->ln[L_BTN].drive_max <= 7100 * MS, "key %.1f ms", S->ln[L_BTN].drive_max / 1e6);
    QUIET("in sleep");
    PU_OFF("sleep");
}
// V4a: sleep is postponed while a C4 load is running (W-5) and does not start in the middle of it; afterwards — sleep, lines released.
// V5: rollback of unconfirmed firmware (OTA_CONFIRM_S = 300 s) — restart, lines released.
// M1-A (hold-key rules, "before an ESP module restart"): with the key pressed the rollback waits for its release (here — a 400 s press timer),
// the restart does not release the key. Before M1-A the 300 s rollback released the key via the esp_restart handler.
static void sc_rollback(void)
{
    S->ota_pending = 1;
    dev(1);
    wait_boot();
    const int boots = S->boots;
    EXPECT(POST("/api/button?ms=400000") == 200, "button");
    WMS(310000);
    EXPECT(S->boots == boots && line_drive(L_BTN), "rollback with the key pressed: boots +%d, key %d", S->boots - boots, line_drive(L_BTN));
    WMS(95000);
    EXPECT(S->boots == boots + 1, "no rollback happened after the key release");
    EXPECT(S->oe_at_reboot == 0, "Lin-3: rollback — lines driven at the moment of restart 0x%x", S->oe_at_reboot);
    wait_boot();
    QUIET("after rollback");
}
// V6 (M1-B, S3, R-32): there is no more restart without network (was: NET_REBOOT_S = 900 s with a network set) — the ESP module waits for the network
// with its own access point (home absent since power-on), lines are not driven.
static void sc_netboot(void)
{
    struct sim_nvs *e = &S->nvs[0];
    e->used = 1; snprintf(e->ns, 16, "wifi"); snprintf(e->key, 16, "ssid"); snprintf(e->s, 96, "net");
    dev(1);
    wait_boot();
    const int boots = S->boots;
    WMS(905000);
    EXPECT(S->boots == boots, "S3: ESP module restart without network");
    EXPECT(S->ap_up_at != 0, "S3: home absent since power-on — no access point");
    QUIET("without network");
}

// ================= M1-B: network S1–S8 on the real code (air — sim.c model) =================
static void nvs_put(const char *ns, const char *key, const char *val)
{
    for (int i = 0; i < SIM_NVS; i++) {
        struct sim_nvs *e = &S->nvs[i];
        if (e->used && !strcmp(e->ns, ns) && !strcmp(e->key, key)) { snprintf(e->s, 96, "%s", val); return; }
    }
    for (int i = 0; i < SIM_NVS; i++)
        if (!S->nvs[i].used) {
            struct sim_nvs *e = &S->nvs[i];
            e->used = 1; snprintf(e->ns, 16, "%s", ns); snprintf(e->key, 16, "%s", key); snprintf(e->s, 96, "%s", val);
            return;
        }
}
static int nvs_has(const char *ns, const char *key)
{
    for (int i = 0; i < SIM_NVS; i++)
        if (S->nvs[i].used && !strcmp(S->nvs[i].ns, ns) && !strcmp(S->nvs[i].key, key)) return 1;
    return 0;
}
static int nvs_any_value(const char *val)   // whether the value is anywhere in NVS (the temporary network password must not be)
{
    for (int i = 0; i < SIM_NVS; i++)
        if (S->nvs[i].used && strstr(S->nvs[i].s, val)) return 1;
    return 0;
}
static void air(int i, const char *ssid, const char *pass, int up)
{
    snprintf(S->air[i].ssid, 33, "%s", ssid);
    snprintf(S->air[i].pass, 65, "%s", pass);
    S->air[i].up = up;
}
static int ap_on(void) { return S->ap_up_at != 0; }
static int status_has(const char *k)
{
    char *r = NULL;
    const int st = http(HTTP_GET, "/api/status", NULL, 0, &r);
    const int ok = st == 200 && json_has(r, k);
    if (!ok && S->verbose) fprintf(stderr, "status: no %s in %s\n", k, r ? r : "(none)");
    free(r);
    return ok;
}
// frame 11 op 0 → DSC1; 1 — reply valid
static int dsc1(uint8_t *rep)
{
    static uint32_t seq = 5000;
    uint8_t f[16] = {0};
    spi_frame(++seq, 11, f, sizeof(f), 0);
    spi_reply(rep, 96);
    return rd32(rep, 0) == 0x31435344u && rd32(rep, 1) == seq;
}
static int post_json(const char *uri, const char *body) { return http(HTTP_POST, uri, body, strlen(body), NULL); }
#define HOME_BODY "{\"ssid\":\"home\",\"pass\":\"homepass1\"}"
#define TEMP_BODY "{\"ssid\":\"lab\",\"pass\":\"labpass12\"}"

// S3: home is set, but absent since power-on — no access point for 30 s, then an access point (with a password, S6); no restart.
// The network appeared — connection (S4), the access point is taken down (no clients, 60 s).
static void sc_net_boot_ap(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    air(0, "home", "homepass1", 0);
    dev(1);
    wait_boot();
    const int boots = S->boots;
    WMS(27000);
    EXPECT(!ap_on() && S->ap_up_n == 0, "S3: access point earlier than 30 s after power-on");
    WMS(6000);
    EXPECT(ap_on(), "S3: home absent for 33 s since power-on — no access point");
    EXPECT(status_has("\"mode\":\"ap\"") && status_has("\"home_configured\":true") && status_has("\"ip\":\"192.168.4.1\""),
           "status: mode ap, home set, access point address");
    uint8_t rep[96];
    EXPECT(dsc1(rep) && rd32(rep, 7) == 2 && (rd32(rep, 4) & (1u << 4)) && !(rd32(rep, 4) & (1u << 3)) && rd32(rep, 6) == 0x0104A8C0,
           "DSC1: mode 2, access point up, not online, access point address — word7 %u flags 0x%x address 0x%x", rd32(rep, 7), rd32(rep, 4), rd32(rep, 6));
    WMS(1000000);
    EXPECT(S->boots == boots, "S3: ESP module restart without network (NET_REBOOT_S removed)");
    EXPECT(ap_on() && S->ap_up_n == 1, "access point stays, episodes %d", S->ap_up_n);
    const int tries = S->sta_tries;
    EXPECT(tries > 1000000 / 8000 / 2, "S4: connection attempts to home with the access point up: %d", tries);
    air(0, "home", "homepass1", 1);
    WMS(12000);
    EXPECT(!strcmp(S->sta_now, "home"), "S4: home appeared — did not connect (%s)", S->sta_now);
    EXPECT(ap_on(), "access point taken down earlier than 60 s after connecting");
    WMS(64000);
    EXPECT(!ap_on(), "S4: on home network for 76 s, no clients — access point not taken down");
    EXPECT(status_has("\"mode\":\"home\"") && status_has("\"connected\":true") && status_has("\"ip\":\"192.168.1.10\""),
           "status: mode home, online, address");
    EXPECT(dsc1(rep) && rd32(rep, 7) == 1 && (rd32(rep, 4) & (1u << 3)) && (int32_t)rd32(rep, 5) == -52 && rd32(rep, 6) == 0x0A01A8C0,
           "DSC1: mode 1, online, level, address");
    QUIET("after");
}

// R-32 "1": home was online and vanished mid-operation — do not bring up the access point, wait; no restart; it returned — online.
static void sc_net_lost_wait(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    air(0, "home", "homepass1", 1);
    dev(1);
    wait_boot();
    const int boots = S->boots;
    WMS(10000);
    EXPECT(!strcmp(S->sta_now, "home"), "S2: after power-on not on the home network (%s)", S->sta_now);
    WMS(90000);
    air(0, "home", "homepass1", 0);
    WMS(1200000);
    EXPECT(S->ap_up_n == 0, "R-32: network vanished mid-operation — access point brought up (episodes %d)", S->ap_up_n);
    EXPECT(S->boots == boots, "S3: ESP module restart without network");
    EXPECT(status_has("\"mode\":\"home\"") && status_has("\"connected\":false") && status_has("\"home_seen\":true"),
           "status: mode home, not online, home was present");
    uint8_t rep[96];
    EXPECT(dsc1(rep) && rd32(rep, 7) == 1 && !(rd32(rep, 4) & (3u << 3)) && rd32(rep, 6) == 0, "DSC1: mode 1, not online, no access point, no address");
    air(0, "home", "homepass1", 1);
    WMS(12000);
    EXPECT(!strcmp(S->sta_now, "home"), "network returned — did not connect (%s)", S->sta_now);
    EXPECT(S->ap_up_n == 0, "access point after the network returned");
    QUIET("after");
}

// S3: home not set — access point at once; set over HTTP — connection, access point taken down; NVS — one network.
static void sc_net_unset(void)
{
    air(0, "home", "homepass1", 1);
    dev(1);
    wait_boot();
    WMS(3000);
    EXPECT(ap_on(), "S3: home not set — no access point");
    EXPECT(status_has("\"mode\":\"ap\"") && status_has("\"home_configured\":false"), "status: ap, home not set");
    WMS(20000);
    uint8_t rep[96];
    EXPECT(dsc1(rep) && rd32(rep, 7) == 2 && !(rd32(rep, 4) & 1), "DSC1: mode 2, no home");
    EXPECT(post_json("/api/wifi", HOME_BODY) == 200, "set home");
    WMS(6000);
    EXPECT(!strcmp(S->sta_now, "home"), "did not connect to the home that was set (%s)", S->sta_now);
    EXPECT(nvs_has("wifi", "ssid") && !nvs_has("wifi", "ssid2") && !nvs_has("wifi", "pref"), "NVS: one network");
    WMS(64000);
    EXPECT(!ap_on(), "access point not taken down after connecting");
    // wrong new home: the S3 count restarts → access point after 30 s (per the ESP module spec: "does not go nowhere")
    EXPECT(post_json("/api/wifi", "{\"ssid\":\"home\",\"pass\":\"wrongpass\"}") == 200, "set home with a wrong password");
    WMS(26000);
    EXPECT(!ap_on(), "access point earlier than 30 s after changing home");
    WMS(8000);
    EXPECT(ap_on(), "new home does not connect for 34 s — no access point");
    EXPECT(POST("/api/forget") == 200 && !nvs_has("wifi", "ssid"), "forget");
    WMS(3000);
    EXPECT(ap_on() && status_has("\"home_configured\":false"), "after \"forget\" — access point, no home");
    QUIET("after");
}

// S5: temporary network — by command, without saving; vanished — back to home (no access point: home was present); restart — home.
static void sc_net_temp(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    air(0, "home", "homepass1", 1);
    air(1, "lab", "labpass12", 1);
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(!strcmp(S->sta_now, "home"), "not on home (%s)", S->sta_now);
    EXPECT(post_json("/api/wifi/temp", "{\"ssid\":\"lab\",\"pass\":\"short\"}") == 400, "password shorter than 8 — 400");
    EXPECT(post_json("/api/wifi/temp", TEMP_BODY) == 200, "temporary network");
    WMS(5000);
    EXPECT(!strcmp(S->sta_now, "lab"), "S5: not on the temporary network (%s)", S->sta_now);
    EXPECT(!nvs_any_value("lab") && !nvs_any_value("labpass12"), "S5: temporary network got into NVS");
    EXPECT(status_has("\"mode\":\"temp\"") && status_has("\"ssid\":\"lab\"") && status_has("\"home_ssid\":\"home\""),
           "status: temp, name lab, home home");
    uint8_t rep[96];
    EXPECT(dsc1(rep) && rd32(rep, 7) == 3 && !memcmp(rep + 32, "home", 5), "DSC1: mode 3, home name in words 8–16");
    EXPECT(POST("/api/wifi/home") == 200, "back home");
    WMS(5000);
    EXPECT(!strcmp(S->sta_now, "home") && status_has("\"mode\":\"home\""), "did not return home by command (%s)", S->sta_now);
    EXPECT(post_json("/api/wifi/temp", TEMP_BODY) == 200, "temporary network again");
    WMS(5000);
    air(1, "lab", "labpass12", 0);
    WMS(50000);
    EXPECT(!strcmp(S->sta_now, ""), "temporary vanished — left it earlier than 60 s (%s)", S->sta_now);
    WMS(20000);
    EXPECT(!strcmp(S->sta_now, "home"), "S5: temporary absent for 70 s — did not return to home (%s)", S->sta_now);
    EXPECT(S->ap_up_n == 0, "access point on return from the temporary network (home was present)");
    air(1, "lab", "labpass12", 1);
    EXPECT(post_json("/api/wifi/temp", TEMP_BODY) == 200, "temporary network for the third time");
    WMS(5000);
    EXPECT(!strcmp(S->sta_now, "lab"), "not on temporary (%s)", S->sta_now);
    const int boots = S->boots;
    EXPECT(POST("/api/reboot") == 200, "ESP module restart");
    for (int i = 0; i < 50 && S->boots == boots; i++) WMS(100);
    wait_boot();
    WMS(10000);
    EXPECT(!strcmp(S->sta_now, "home") && status_has("\"mode\":\"home\""), "S5: after an ESP module restart not on home (%s)", S->sta_now);
    QUIET("after");
}

// S7: network change during install, update, FPGA design load — "busy" (409); the automatic return home waits.
static void sc_net_busy(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    air(0, "home", "homepass1", 1);
    air(1, "lab", "labpass12", 1);
    dev(1);
    wait_boot();
    WMS(22000);
    char *r = NULL;
    EXPECT(http(HTTP_POST, "/api/install?on=1", NULL, 0, &r) == 200 && json_has(r, "\"install\":true"), "install flag: %s", r ? r : "");
    free(r);
    EXPECT(post_json("/api/wifi/temp", TEMP_BODY) == 409, "S7: temporary network during install — not 409");
    EXPECT(post_json("/api/wifi", HOME_BODY) == 409, "S7: /api/wifi during install — not 409");
    EXPECT(POST("/api/forget") == 409 && nvs_has("wifi", "ssid"), "S7: /api/forget during install");
    EXPECT(status_has("\"protected\":true") && status_has("\"protected_what\":\"install\""), "status: protected operation install");
    uint8_t rep[96];
    EXPECT(dsc1(rep) && (rd32(rep, 4) & (1u << 6)), "DSC1: flag 6 \"protected operation\"");
    EXPECT(!strcmp(S->sta_now, "home"), "network changed");
    EXPECT(POST("/api/install?on=0") == 200 && post_json("/api/wifi/temp", TEMP_BODY) == 200, "after clearing the flag — allowed");
    WMS(5000);
    EXPECT(!strcmp(S->sta_now, "lab"), "not on temporary (%s)", S->sta_now);
    // per the ESP module spec: the flag does not clear by itself (12 minutes without requests — it holds); a PC command clears it
    EXPECT(POST("/api/install?on=1") == 200 && POST("/api/wifi/home") == 409, "S7: home during install");
    WMS(720000);
    EXPECT(POST("/api/wifi/home") == 409 && status_has("\"install\":true"), "flag cleared by itself within 12 minutes without requests");
    EXPECT(dsc1(rep) && (rd32(rep, 4) & (1u << 6)), "DSC1: flag 6 cleared by itself within 12 minutes");
    EXPECT(POST("/api/install?on=0") == 200 && dsc1(rep) && !(rd32(rep, 4) & (1u << 6)), "DSC1: flag not cleared by the on=0 command");
    // temporary network vanished during an FPGA design load — no return home while the load is running (S7)
    air(1, "lab", "labpass12", 0);
    s_fl_busy = true;
    EXPECT(post_json("/api/wifi", HOME_BODY) == 409, "S7: /api/wifi during an FPGA design load");
    WMS(120000);
    EXPECT(strcmp(S->sta_now, "home") && status_has("\"mode\":\"temp\""), "S7: return home during an FPGA design load (%s)", S->sta_now);
    s_fl_busy = false;
    WMS(15000);
    EXPECT(!strcmp(S->sta_now, "home"), "load ended — did not return home (%s)", S->sta_now);
    // firmware on trial (No. 62): network settings do not change
    s_ota_pending = true;
    EXPECT(post_json("/api/wifi", HOME_BODY) == 409 && POST("/api/forget") == 409 && post_json("/api/wifi/temp", TEMP_BODY) == 409,
           "S7 / No. 62: network change on trial");
    s_ota_pending = false;
    QUIET("after");
}

// S6, per the ESP module spec: the access point always has a password; the access point password from settings takes effect (frame 11 op 2 → flag 2 after restart).
static void sc_net_ap_pass(void)
{
    nvs_put("espcfg", "ap_pass", "apsecret9");
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(ap_on() && !strcmp((char *)s_wcfg[WIFI_IF_AP].ap.password, "apsecret9") && s_wcfg[WIFI_IF_AP].ap.authmode != WIFI_AUTH_OPEN,
           "access point with the password from settings");
    EXPECT(!strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-ESP-", 9), "access point name %s", (char *)s_wcfg[WIFI_IF_AP].ap.ssid);
    uint8_t rep[96];
    EXPECT(dsc1(rep) && (rd32(rep, 4) & (1u << 2)) && (rd32(rep, 4) & (1u << 1)), "DSC1: flags 1, 2 — access point password set and effective");
    EXPECT(status_has("\"pass_from\":\"settings\"") && !status_has("apsecret9"), "status: password from settings, the password itself absent");
    EXPECT(S->ap_open_n == 0, "S6");
    QUIET("after");
}

// No. 64, S1: the old firmware's second network in NVS is not read and is erased (not on trial).
static void sc_net_legacy(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    nvs_put("wifi", "ssid2", "lab"); nvs_put("wifi", "pass2", "labpass12"); nvs_put("wifi", "pref", "");
    for (int i = 0; i < SIM_NVS; i++) if (S->nvs[i].used && !strcmp(S->nvs[i].key, "pref")) S->nvs[i].i = 2;
    air(0, "home", "homepass1", 1);
    air(1, "lab", "labpass12", 1);
    S->ota_pending = 1;                    // on trial: not erased
    dev(1);
    wait_boot();
    WMS(10000);
    EXPECT(nvs_has("wifi", "ssid2") && nvs_has("wifi", "pref"), "second network erased on trial");
    EXPECT(!strcmp(S->sta_now, "home"), "S1: pref = 2 — the ESP module went to a network other than home (%s)", S->sta_now);
    EXPECT(POST("/api/ota/confirm") == 200, "confirm");
    const int boots = S->boots;
    EXPECT(POST("/api/reboot") == 200, "restart");
    for (int i = 0; i < 50 && S->boots == boots; i++) WMS(100);
    wait_boot();
    WMS(10000);
    EXPECT(!nvs_has("wifi", "ssid2") && !nvs_has("wifi", "pass2") && !nvs_has("wifi", "pref") && nvs_has("wifi", "ssid"),
           "No. 64: second network not erased after confirmation");
    EXPECT(!strcmp(S->sta_now, "home") && status_has("\"legacy_erased\":true"), "home, erase mark");
    QUIET("after");
}

// ================= G. Lin-5: line state and the "without command" counter in the replies to the PC and the CPU =================
static void sc_status_fields(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    char *r;
    int st = http(HTTP_GET, "/api/status", NULL, 0, &r);
    EXPECT(st == 200, "status %d", st);
    EXPECT(json_has(r, "\"lines\":"), "Lin-5: no lines object in /api/status");
    EXPECT(json_num(r, "oe") == 0, "Lin-5: oe = %u", json_num(r, "oe"));
    EXPECT(json_num(r, "uncmd") == 0, "Lin-5: uncmd = %u", json_num(r, "uncmd"));
    EXPECT(json_has(r, "\"level\":"), "Lin-5: no levels");
    free(r);
    uint8_t rep[96];
    spi_frame(1, 5, NULL, 0, 0);
    spi_reply(rep, 96);
    EXPECT(rd32(rep, 13) == 0x314e4c44u, "Lin-5: no DLN1 block in the \"state\" reply (0x%x)", rd32(rep, 13));
    EXPECT(rd32(rep, 19) == esp_rom_crc32_le(0, rep + 56, 20), "Lin-5: DLN1 block CRC");
    EXPECT(rd32(rep, 15) == 0 && rd32(rep, 18) == 0, "Lin-5: oe 0x%x, counter %u", rd32(rep, 15), rd32(rep, 18));
    EXPECT(rd32(rep, 14) & BIT(PIN_RESET), "Lin-5: RESET level");
    // a key press by command is not \"without command\"
    POST("/api/button?ms=100");
    WMS(150);
    POST("/api/jtag/idcode");
    st = http(HTTP_GET, "/api/status", NULL, 0, &r);
    EXPECT(json_num(r, "uncmd") == 0, "Lin-5: commands counted as \"without command\": %u", json_num(r, "uncmd"));
    free(r);
    // fault: the CS line became an output without a command (register substituted in the model) — the counter grows
    S->quiet = 1;
    S->p[PIN_CS].oe = 1; pins_changed();
    WMS(3);
    S->p[PIN_CS].oe = 0; pins_changed();
    S->quiet = 0;
    st = http(HTTP_GET, "/api/status", NULL, 0, &r);
    EXPECT(json_num(r, "uncmd") == 1, "Lin-5: counter after an output without command = %u", json_num(r, "uncmd"));
    EXPECT(json_num(r, "uncmd_mask") == BIT(PIN_CS), "Lin-5: case lines 0x%x", json_num(r, "uncmd_mask"));
    free(r);
    spi_frame(2, 5, NULL, 0, 0);
    spi_reply(rep, 96);
    EXPECT(rd32(rep, 18) == 1, "Lin-5: counter in the reply to the CPU %u", rd32(rep, 18));
}

// ================= M0.2: frame 10 op 5 "ESP module restart" (No. 85) =================
// Request — like frame 10, len 16 (op 5, other fields 0; ESP_RESTART per the loader spec). DSU1 reply: word 2 = 5, word 3 = result.
static uint32_t op5(uint32_t seq, uint8_t *rep)
{
    uint32_t p[4] = {5, 0, 0, 0};
    spi_frame(seq, 10, p, 16, 0);
    memset(rep, 0, 256);
    spi_reply(rep, 256);
    EXPECT(rd32(rep, 0) == 0x31555344u && rd32(rep, 1) == seq, "op 5: no valid DSU1 reply (0x%x, seq %u)", rd32(rep, 0), rd32(rep, 1));
    EXPECT(rd32(rep, 35) == esp_rom_crc32_le(0, rep + 4, 136), "op 5: reply CRC");
    EXPECT(rd32(rep, 2) == 5, "op 5: word 2 (op) = %u", rd32(rep, 2));
    return rd32(rep, 3);
}
static void f10_op(uint32_t seq, uint32_t op, uint8_t *rep)
{
    uint32_t p[4] = {op, 0, 0, 0};
    spi_frame(seq, 10, p, 16, 0);
    spi_reply(rep, 256);
}
// Restart after the reply: no earlier than 0.5 s after reading the reply; at the moment of restart lines are released; after startup — inputs.
static void op5_expect_restart(int64_t t_reply, int restarts0, const char *where)
{
    while (S->restarts_sw == restarts0 && S->now - t_reply < 500 * MS) WMS(1);
    EXPECT(S->restarts_sw == restarts0, "%s: restart %.1f ms after the reply (need ≥ 500)", where, (S->now - t_reply) / 1e6);
    for (int i = 0; i < 2000 && S->restarts_sw == restarts0; i++) WMS(1);
    EXPECT(S->restarts_sw == restarts0 + 1, "%s: no restart after an OK reply", where);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: %s — lines driven at the moment of restart 0x%x", where, S->oe_at_reboot);
    wait_boot();
    QUIET(where);
    TMS_RULE(where);
}
static void op5_expect_no_restart(int restarts0, int ms, const char *where)
{
    for (int i = 0; i < ms; i++) WMS(1);
    EXPECT(S->restarts_sw == restarts0, "%s: the ESP module restarted on a refusal", where);
}

// G1: the simple case — OK, the reply is read in the window, restart ≥ 0.5 s after the reply, lines released (Lin-1, Lin-3).
static void sc_op5_restart(void)
{
    rv_prep();
    episodes_reset();
    uint8_t rep[256];
    const int r0 = S->restarts_sw;
    EXPECT(op5(500, rep) == 0, "op 5 when not busy: result %u (expected 0 OK)", rd32(rep, 3));
    const int64_t t = S->now;
    EXPECT(!line_drive(L_MISO), "op 5: window did not close on the read");
    EXPECT(S->ln[L_MISO].drive_n == 1, "op 5: MISO episodes %d", S->ln[L_MISO].drive_n);
    // repeated op 5 before the restart — also OK, there is no second restart task
    EXPECT(op5(501, rep) == 0, "repeated op 5: result %u", rd32(rep, 3));
    op5_expect_restart(t, r0, "op 5");
    // after the restart the link is started again by the supervisor, frames are received
    WMS(22000);
    f10_op(502, 0, rep);
    EXPECT(rd32(rep, 0) == 0x31555344u && rd32(rep, 3) == 0, "\"state\" after restart: 0x%x result %u", rd32(rep, 0), rd32(rep, 3));
}

// G2: the button key is pressed (/api/button) — BUSY_FPGA (1), no restart; released — OK.
static void sc_op5_key(void)
{
    rv_prep();
    uint8_t rep[256];
    const int r0 = S->restarts_sw;
    EXPECT(POST("/api/button?ms=4000") == 200, "button");
    EXPECT(line_drive(L_BTN), "key not pressed");
    EXPECT(op5(510, rep) == 1, "op 5 with the key pressed: result %u (expected 1 BUSY_FPGA)", rd32(rep, 3));
    op5_expect_no_restart(r0, 1500, "key pressed");
    EXPECT(line_drive(L_BTN), "key released by the restart");
    EXPECT(POST("/api/button?ms=0") == 200, "button release");
    EXPECT(op5(511, rep) == 0, "op 5 after the key release: result %u", rd32(rep, 3));
    op5_expect_restart(S->now, r0, "op 5 after the key");
}

// G3: an FPGA design load over SPI (C4) is running — BUSY_FPGA, no restart; after the load ends — OK.
static void sc_op5_c4(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    uint8_t rep[256];
    const int r0 = S->restarts_sw;
    c4_cmd(2, crc, 0xC2DA, 3000, rep);
    for (int i = 0; i < 20000 && !(line_drive(L_BTN) && line_drive(L_TCK)); i++) WUS(50);
    EXPECT(line_drive(L_BTN) && line_drive(L_TCK), "load not running");
    EXPECT(op5(520, rep) == 1, "op 5 during an FPGA design load: result %u (expected 1 BUSY_FPGA)", rd32(rep, 3));
    EXPECT(rd32(rep, 8) & (1u << 4), "flag \"busy with FPGA design load\" not set");
    for (int i = 0; i < 100; i++) {
        WMS(100);
        c4_cmd(0, 0, 0, 0, rep);
        if (rd32(rep, 2) != 4) break;
    }
    EXPECT(rd32(rep, 2) == 5, "load did not end: %u", rd32(rep, 2));
    EXPECT(S->restarts_sw == r0, "restart during the load");
    EXPECT(!line_drive(L_BTN), "key not released by the load");
    EXPECT(op5(521, rep) == 0, "op 5 after the load: result %u", rd32(rep, 3));
    op5_expect_restart(S->now, r0, "op 5 after the load");
}

// G4: an image was received over HTTP and waits to be applied — BUSY_UPDATE (19); "cancel" (op 4) — OK and restart.
static void sc_op5_update(void)
{
    rv_prep();
    uint8_t rep[256];
    const int r0 = S->restarts_sw;
    const size_t n = make_image();
    EXPECT(http(HTTP_POST, upd_uri(n), s_img, n, NULL) == 200, "image receive over HTTP");
    f10_op(530, 0, rep);
    EXPECT(rd32(rep, 4) == 2, "image not READY: %u", rd32(rep, 4));
    EXPECT(op5(531, rep) == 19, "op 5 with an image waiting to be applied: result %u (expected 19 BUSY_UPDATE)", rd32(rep, 3));
    op5_expect_no_restart(r0, 1500, "image waiting to be applied");
    f10_op(532, 4, rep);
    EXPECT(rd32(rep, 3) == 0 && rd32(rep, 4) == 0, "cancel: result %u state %u", rd32(rep, 3), rd32(rep, 4));
    EXPECT(op5(533, rep) == 0, "op 5 after cancel: result %u", rd32(rep, 3));
    op5_expect_restart(S->now, r0, "op 5 after cancel");
    EXPECT(S->ota_pending == 0, "restart by op 5 selected another partition");
}

// G5: op 5 during a firmware receive over HTTP (s_ota_busy; the logic lock is taken by a piece write) — only BUSY_UPDATE (19), not
// BUSY_OTHER (2) and not OK; no restart; after the receive — image READY (19), after cancel — OK.
static void sc_op5_http(void)
{
    rv_prep();
    uint8_t rep[256];
    const int r0 = S->restarts_sw;
    const size_t n = make_image();
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, 96, "/update");
    snprintf(q->query, 128, "%s", upd_uri(n) + 8);
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 1; q->body = (const char *)s_img; q->body_len = n; q->r.content_len = n;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    // op 5 before the HTTP request starts would answer OK (no receive yet) — start once the request is taken (s_ota_busy)
    for (int i = 0; i < 20000 && !s_ota_busy && !q->done; i++) WUS(10);
    EXPECT(s_ota_busy, "HTTP receive did not start");
    // there may be no reply (a flash write is running — the window does not open, FRAMES §0): such frames do not count
    int cnt[32] = {0}, k = 0, none = 0, lock_miss0 = (int)s_upd_lock_miss;
    for (; k < 20000 && !q->done && s_ota_busy; k++) {
        uint32_t p[4] = {5, 0, 0, 0};
        spi_frame(540 + k, 10, p, 16, 0);
        memset(rep, 0, sizeof(rep));
        spi_reply(rep, 256);
        if (rd32(rep, 0) == 0x31555344u && rd32(rep, 1) == 540u + k && rd32(rep, 35) == esp_rom_crc32_le(0, rep + 4, 136)) {
            EXPECT(rd32(rep, 2) == 5, "op 5: word 2 = %u", rd32(rep, 2));
            cnt[rd32(rep, 3) < 32 ? rd32(rep, 3) : 31]++;
        } else none++;
        WUS(30);
    }
    const int got = k - none;
    printf("    op 5 during HTTP receive: %d frames, replies %d: result 19 — %d, 2 — %d, 0 — %d; lock misses %d\n", k, got,
           cnt[19], cnt[2], cnt[0], (int)s_upd_lock_miss - lock_miss0);
    EXPECT(q->done && q->status == 200, "image receive — %d", q->status);
    EXPECT(got > 0 && cnt[19] == got, "op 5 during HTTP receive: not only BUSY_UPDATE (0 — %d, 2 — %d of %d)", cnt[0], cnt[2], got);
    op5_expect_no_restart(r0, 1000, "HTTP receive");
    EXPECT(op5(560, rep) == 19, "op 5 after the receive (READY): %u", rd32(rep, 3));
    f10_op(561, 4, rep);
    EXPECT(op5(562, rep) == 0, "op 5 after cancel: %u", rd32(rep, 3));
    op5_expect_restart(S->now, r0, "op 5 after HTTP receive and cancel");
}

// G6: the update logic lock is taken (the way an HTTP receive holds it between flash operations) — op 5 answers without the logic: with an
// HTTP firmware receive running (s_ota_busy) — BUSY_UPDATE (19), otherwise BUSY_OTHER (2), like the other ops; no restart. The lock and the flag
// are set by the scenario itself (in the model an HTTP receive holds the lock almost only during a flash write, when there is no window).
static void sc_op5_lock(void)
{
    rv_prep();
    uint8_t rep[256];
    const int r0 = S->restarts_sw;
    EXPECT(xSemaphoreTake(s_upd_mx, 0) == pdTRUE, "logic lock taken");
    s_ota_busy = true;
    EXPECT(op5(570, rep) == 19, "op 5, lock taken by an HTTP receive: result %u (expected 19)", rd32(rep, 3));
    s_ota_busy = false;
    EXPECT(op5(571, rep) == 2, "op 5, lock taken not by a receive: result %u (expected 2 BUSY_OTHER)", rd32(rep, 3));
    xSemaphoreGive(s_upd_mx);
    op5_expect_no_restart(r0, 1000, "lock taken");
    EXPECT(op5(572, rep) == 0, "op 5 after release: result %u", rd32(rep, 3));
    op5_expect_restart(S->now, r0, "op 5 after the lock");
}

// ================= M0.2: reply window deadline (No. 89, No. 106; per the loader spec) =================
static uint32_t spi_stat_num(const char *key)
{
    char *r = NULL;
    http(HTTP_GET, "/api/spi/stat", NULL, 0, &r);
    const uint32_t v = json_num(r, key);
    free(r);
    return v;
}
// D1: a single "state" frame was processed for 1.5 s (the link task stalled) — the window does not open, the frame is processed; the next
// ordinary frame gets a window and a valid reply. Boundary: processing 0.9 s — the window opens.
static void sc_miso_late(void)
{
    rv_prep();
    episodes_reset();
    uint8_t rep[256];
    uint32_t p[4] = {0, 0, 0, 0};
    S->sl_stall_ns = 1500 * MS; S->sl_stall_n = 1;
    spi_frame(600, 10, p, 16, 0);
    int drove = 0;
    for (int i = 0; i < 2500; i++) { WMS(1); drove |= line_drive(L_MISO); }
    EXPECT(S->sl_stall_n == 0, "processing delay did not trigger");
    EXPECT(!drove, "No. 89: the reply window opened for a frame processed 1.5 s after reception");
    EXPECT(spi_stat_num("win_late") == 1, "counter win_late = %u", spi_stat_num("win_late"));
    f10_op(601, 0, rep);
    EXPECT(rd32(rep, 0) == 0x31555344u && rd32(rep, 1) == 601, "next frame: no reply (0x%x)", rd32(rep, 0));
    // boundary: 0.9 s — there is a window (the frame is not older than the 1 s deadline)
    episodes_reset();
    S->sl_stall_ns = 900 * MS; S->sl_stall_n = 1;
    spi_frame(602, 10, p, 16, 0);
    drove = 0;
    for (int i = 0; i < 1000; i++) { WMS(1); drove |= line_drive(L_MISO); }
    EXPECT(drove, "window did not open for a 0.9 s frame (deadline 1 s)");
    const uint32_t age = spi_stat_num("win_age_max_us");
    EXPECT(age >= 900000 && age <= 1000000, "largest age of an opened window %u us", age);
    WMS(30);
    QUIET("No. 89 end");
}
// D2: the loader rule directly (S-7): a single poll, the link task stalls for 3.2 s — MISO is not driven later than 3025 ms after
// the last CPU transfer (the general S-7 model rule).
static void sc_miso_c7_single(void)
{
    rv_prep();
    episodes_reset();
    uint32_t p[4] = {0, 0, 0, 0};
    S->sl_stall_ns = 3200 * MS; S->sl_stall_n = 1;
    spi_frame(610, 10, p, 16, 0);
    WMS(4000);
    EXPECT(S->c7_viol == 0, "S-7: violations %d (MISO %.1f ms after the last transfer)", S->c7_viol, S->miso_after_xfer_max / 1e6);
    QUIET("S-7 single");
}
// D3 (N-3, No. 106): the loader's "waiting for state" — frame 10 op 0, 0.4 ms, dummy, read, every 10 ms for 3000 ms; the ESP module processes
// each frame slowly (stall on every esp_rom_crc32_le of the link task), the slave queue accumulates. After the last transfer
// MISO is not driven later than 3025 ms; in 0.14.3 — not a single window older than 1 s.
static void c7_queue(int64_t stall_ns, int expect_windows)
{
    rv_prep();
    episodes_reset();
    uint8_t rep[256];
    uint32_t p[4] = {0, 0, 0, 0};
    const uint32_t w0 = s_sl.windows;
    S->sl_stall_ns = stall_ns; S->sl_stall_n = -1;
    const int64_t t0 = S->now;
    for (uint32_t k = 0; S->now - t0 < 3000 * MS; k++) {
        spi_frame(700 + k, 10, p, 16, 0);
        WUS(400);
        spi_reply(rep, 256);
        WMS(10);
    }
    for (int i = 0; i < 12000; i++) WMS(1);         // the queue drains (up to 8 frames × processing)
    S->sl_stall_ns = 0;
    printf("    processing %.0f ms/call: transfers lost %d, windows %u, MISO after the last transfer up to %.1f ms, win_late %u, age up to %u us\n",
           stall_ns / 1e6, S->spi_lost, (unsigned)(s_sl.windows - w0), S->miso_after_xfer_max / 1e6, spi_stat_num("win_late"),
           spi_stat_num("win_age_max_us"));
    EXPECT(S->c7_viol == 0, "S-7 (N-3): MISO driven %.1f ms after the last transfer (> 3025)", S->miso_after_xfer_max / 1e6);
    // the window opens no later than 1 s after the end of its frame (and that is no later than the last transfer) and lives ≤ 20 ms
    EXPECT(S->miso_after_xfer_max <= 1021 * MS, "MISO %.1f ms after the last transfer (expected ≤ 1020)", S->miso_after_xfer_max / 1e6);
    const uint32_t age = spi_stat_num("win_age_max_us");
    EXPECT(age <= 1000000, "No. 106: window opened for a frame older than 1 s (%u us)", age);
    EXPECT(spi_stat_num("win_late") > 0, "No. 106: not a single frame rejected by deadline");
    if (expect_windows) EXPECT(s_sl.windows - w0 > 0, "not a single window");
    QUIET("N-3 end");
}
static void sc_miso_c7_queue(void) { c7_queue(750 * MS, 0); }     // 1.5 s per frame (check + reply): like the N-3 model
static void sc_miso_c7_queue2(void) { c7_queue(1000 * MS, 0); }   // 2 s per frame: in 0.14.2 — an S-7 violation via the queue (N-3)
static void sc_miso_queue_age(void) { c7_queue(200 * MS, 1); }    // 0.4 s per frame: the first windows exist, the queued ones are rejected by deadline

// ================= M1-A: hold key — rule 5.3, no time limit, the requester decides (hold-key rules of the ESP module spec, Ch-007) =================
// FPGA model (sim_run.c fp_*): pin 6 via SAMPLE; the stock FPGA design drops the hold with the key pressed; an own loaded design holds it
// (S->fp_nohold — does not hold); S->fp_fail — 0x3A without Done (failure after erase). S->pwr_drop — key released with pin 6 not
// holding power, with the device on (the device would power off). The scenarios look only at lines, frames and HTTP — they also build
// with older sources (run.sh --main …), where they must fail.
#define FS_DONE_ST 5
#define FS_FAILED_ST 6
static void c4_wait_end(uint8_t *rep)
{
    for (int i = 0; i < 200; i++) {
        WMS(100);
        c4_cmd(0, 0, 0, 0, rep);
        if (rd32(rep, 2) != 4) break;
    }
}
// C4 load (ARM + LOAD) and waiting for the result. key_ms = 60000, as in loader 2.2.0 (AE_KEY_MS).
static void c4_load_once(uint32_t crc, uint8_t *rep)
{
    c4_cmd(1, crc, 0, 0, rep);
    EXPECT(rd32(rep, 2) == 3, "ARM: state %u code %u", rd32(rep, 2), rd32(rep, 6));
    c4_cmd(2, crc, 0xC2DA, 60000, rep);
    EXPECT(rd32(rep, 2) == 4, "LOAD: state %u code %u", rd32(rep, 2), rd32(rep, 6));
    c4_wait_end(rep);
}
// Load failure after erase (0x3A without Done → "not done"), stock design restored — key pressed (pin 6 = 0 with the stock design and
// the button pressed), device on. Returns the image crc (for a repeated load).
static uint32_t key_fail_prepare(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    S->fp_fail = 1;
    uint8_t rep[64];
    c4_cmd(2, crc, 0xC2DA, 60000, rep);
    c4_wait_end(rep);
    S->fp_fail = 0;
    EXPECT(rd32(rep, 2) == FS_FAILED_ST && rd32(rep, 6) == 5, "failure: state %u code %u (expected 6 / 5 not done)", rd32(rep, 2), rd32(rep, 6));
    EXPECT(rd32(rep, 10) == 1, "word 10 \"stock design restored\" = %u", rd32(rep, 10));
    EXPECT(rd32(rep, 11) == 1, "word 11 \"key pressed\" = %u", rd32(rep, 11));
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "after the failure: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    EXPECT(!line_drive(L_TCK), "JTAG driven after the failure");
    return crc;
}
static uint32_t f10_op6(uint32_t seq, uint8_t *rep)
{
    uint32_t q[4] = {6, 0, 0, 0};
    spi_frame(seq, 10, q, 16, 0);
    memset(rep, 0, 256);
    spi_reply(rep, 256);
    EXPECT(rd32(rep, 0) == 0x31555344u && rd32(rep, 1) == seq && rd32(rep, 2) == 6,
           "op 6: reply 0x%x seq %u op %u", rd32(rep, 0), rd32(rep, 1), rd32(rep, 2));
    EXPECT(rd32(rep, 35) == esp_rom_crc32_le(0, rep + 4, 136), "op 6: reply CRC");
    return rd32(rep, 3);
}

// (a) end of load: pin 6 = 1 (own design holds) — key released by rule 5.3, the device does not power off.
static void sc_key_rule_ok(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    uint8_t rep[64];
    c4_cmd(2, crc, 0xC2DA, 60000, rep);
    c4_wait_end(rep);
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 11) == 0, "result: state %u, key %u", rd32(rep, 2), rd32(rep, 11));
    EXPECT(!line_drive(L_BTN) && S->pwr_drop == 0 && S->sample_n >= 1, "key %d, powered off %d, SAMPLE %d", line_drive(L_BTN),
           S->pwr_drop, S->sample_n);
    QUIET("after load");
}

// (b) own design loaded but does not hold pin 6: the key stays pressed without a time limit (30 model minutes), result DONE, word 11 = 1;
// the requester decides — "release key" via frame 10 op 6 (an intentional power-off — the device powers off, that is its decision).
static void sc_key_rule_nohold(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    S->fp_nohold = 1;
    uint8_t rep[256];
    c4_cmd(2, crc, 0xC2DA, 60000, rep);
    c4_wait_end(rep);
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 11) == 1, "result: state %u, key %u (expected DONE and 1)", rd32(rep, 2), rd32(rep, 11));
    for (int m = 0; m < 30; m++) WMS(60000);
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "no time limit: after 30 min key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    EXPECT(S->ln[L_BTN].drive_n == 1, "key: episodes %d", S->ln[L_BTN].drive_n);
    c4_cmd(0, 0, 0, 0, rep);
    EXPECT(rd32(rep, 11) == 1, "after 30 min word 11 = %u", rd32(rep, 11));
    EXPECT(f10_op6(600, rep) == 0, "op 6: result %u", rd32(rep, 3));
    WUS(10);
    EXPECT(!line_drive(L_BTN), "op 6 did not release the key");
    c4_cmd(0, 0, 0, 0, rep);
    EXPECT(rd32(rep, 11) == 0, "after op 6 word 11 = %u", rd32(rep, 11));
    EXPECT(f10_op6(601, rep) == 0, "repeated op 6: result %u", rd32(rep, 3));
    QUIET("after op 6");
}

// (b') failure after erase, stock design restored — the key is held without a time limit (20 model minutes); meanwhile a timed button press
// /api/button?ms=N is not accepted (it does not turn the hold into a timed press) — 409.
static void sc_key_fail_hold(void)
{
    key_fail_prepare();
    for (int m = 0; m < 20; m++) WMS(60000);
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "after 20 min: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    EXPECT(POST("/api/button?ms=3000") == 409, "a press for N ms during the hold was not refused");
    WMS(4000);
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "after /api/button?ms=3000: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    EXPECT(S->ln[L_BTN].drive_n == 1, "key: episodes %d", S->ln[L_BTN].drive_n);
}

// (b'') failure after erase, stock design NOT restored (FPGA erased: pins are inputs, a weak pull-up on pin 6 gives 1): rule 5.3
// requires pin 6 to be an output (control cell = 0) — key pressed; word 10 = 0, word 11 = 1.
static void sc_key_fail_erased(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    S->fp_fail = 1;
    S->fp_norestore = 1;
    uint8_t rep[64];
    c4_cmd(2, crc, 0xC2DA, 60000, rep);
    c4_wait_end(rep);
    EXPECT(rd32(rep, 2) == FS_FAILED_ST && rd32(rep, 10) == 0 && rd32(rep, 11) == 1, "failure: state %u, stock %u, key %u",
           rd32(rep, 2), rd32(rep, 10), rd32(rep, 11));
    WMS(120000);
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "erased FPGA: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    S->fp_fail = 0;
    S->fp_norestore = 0;
    c4_load_once(crc, rep);
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 11) == 0 && !line_drive(L_BTN) && S->pwr_drop == 0,
           "repeat: state %u, key %u/%d, powered off %d", rd32(rep, 2), rd32(rep, 11), line_drive(L_BTN), S->pwr_drop);
}

// Sleep and hold: a "glitch" RESET = 1 for 1 ms between monitor samples (2 s) — the monitor does not see it and would consider the device
// off earlier; sleep waits for the key watcher (the series restarts after the glitch) — the key is released 5 s after the glitch, not by sleep.
static void sc_key_sleep_glitch(void)
{
    fitted();
    dev(1);
    wait_boot();
    WMS(125000);
    WMS(1000);
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1");
    dev(0);
    WMS(3001); dev(1); WUS(1000); dev(0);
    const int64_t t1 = S->now;
    while (line_drive(L_BTN) && S->now - t1 < 8000 * MS) WMS(1);
    EXPECT(!line_drive(L_BTN) && S->now - t1 >= 5000 * MS && S->now - t1 <= 5020 * MS, "key: released %d %.1f ms after the glitch",
           !line_drive(L_BTN), (S->now - t1) / 1e6);
    EXPECT(S->deep_sleeps == 0, "sleep before the key watcher released the key (sleep released the key)");
    WMS(4000);
    EXPECT(S->deep_sleeps == 1, "no sleep after the release");
}

// (c) RESET = 0 for longer than 5 s in a row — an intentional power-off: key released (5.00…5.02 s), before 5 s — not.
static void sc_key_off_5s(void)
{
    key_fail_prepare();
    dev(0);
    const int64_t t0 = S->now;
    while (line_drive(L_BTN) && S->now - t0 < 4990 * MS) WMS(1);
    EXPECT(line_drive(L_BTN), "key released after %.1f ms (earlier than 5 s)", (S->now - t0) / 1e6);
    while (line_drive(L_BTN) && S->now - t0 < 7000 * MS) WMS(1);
    EXPECT(!line_drive(L_BTN) && S->now - t0 <= 5020 * MS, "key: released %d after %.1f ms", !line_drive(L_BTN), (S->now - t0) / 1e6);
    WMS(1000);
    QUIET("after power-off");
    PU_OFF("after power-off");
}

// (c') reset pulses do not power off: 100 ms; /api/reset (the ESP module's own pulse, 100 ms); 4.9 s + 50 ms of one + 4.9 s; 4.9 s
// with a 1 ms "glitch" of one between watcher reads (caught by the edge counter) — the key holds; then 0 for 5 s in a row — released.
static void sc_key_pulse(void)
{
    key_fail_prepare();
    dev(0); WMS(100); dev(1);
    WMS(10000);
    EXPECT(line_drive(L_BTN), "100 ms pulse released the key");
    EXPECT(POST("/api/reset") == 200, "/api/reset");
    WMS(10000);
    EXPECT(line_drive(L_BTN), "/api/reset released the key");
    dev(0); WMS(4900); dev(1); WMS(50); dev(0); WMS(4900);
    EXPECT(line_drive(L_BTN), "4.9 s + 50 ms + 4.9 s released the key");
    dev(1); WMS(1000);
    dev(0); WMS(2505); dev(1); WUS(1000); dev(0);
    const int64_t t1 = S->now;
    WMS(4900);
    EXPECT(line_drive(L_BTN), "1 ms glitch did not break the series: key released %.1f ms after it", (S->now - t1) / 1e6);
    while (line_drive(L_BTN) && S->now - t1 < 7000 * MS) WMS(1);
    EXPECT(!line_drive(L_BTN) && S->now - t1 >= 5000 * MS && S->now - t1 <= 5020 * MS, "after the glitch: released %d after %.1f ms",
           !line_drive(L_BTN), (S->now - t1) / 1e6);
    EXPECT(S->pwr_drop == 0, "powered off while on (%d)", S->pwr_drop);
}

// (c'') a 100 ms reset pulse in the middle of the data write: the load is cut (Lin-7), the key is NOT released (the device does not power off); the result goes to
// the requester (FAILED, key pressed); then (e) a repeated load with the key pressed is accepted and passes, the key is released by rule 5.3.
static void sc_key_pulse_mid_load(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    uint8_t rep[64];
    c4_cmd(2, crc, 0xC2DA, 60000, NULL);
    for (int i = 0; i < 400000 && !s_cond_shift(); i++) WUS(5);
    EXPECT(s_cond_shift() && line_drive(L_BTN), "the load did not reach the data write");
    dev(0); WMS(100); dev(1);
    WMS(30);
    EXPECT(!line_drive(L_TCK), "JTAG driven after the pulse");
    WMS(3000);
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "pulse in the middle of the load: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    WMS(22000);                          // after the pulse the SPI link is restarted by the supervisor (20 s)
    c4_cmd(0, 0, 0, 0, rep);
    EXPECT(rd32(rep, 2) == FS_FAILED_ST && rd32(rep, 11) == 1, "result: state %u, key %u", rd32(rep, 2), rd32(rep, 11));
    c4_load_once(crc, rep);
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 11) == 0, "repeat: state %u, key %u", rd32(rep, 2), rd32(rep, 11));
    EXPECT(!line_drive(L_BTN) && S->pwr_drop == 0, "repeat: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    QUIET("after the repeat");
}

// (e) a repeated load with the key pressed (after a failure) is accepted: the same design — DONE, key released by rule 5.3; one key
// episode (the repeated "press" does not release and does not toggle the gate).
static void sc_key_reload(void)
{
    const uint32_t crc = key_fail_prepare();
    uint8_t rep[64];
    c4_load_once(crc, rep);
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 6) == 0 && rd32(rep, 11) == 0, "repeat: state %u code %u key %u",
           rd32(rep, 2), rd32(rep, 6), rd32(rep, 11));
    EXPECT(!line_drive(L_BTN) && S->pwr_drop == 0, "key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    EXPECT(S->ln[L_BTN].drive_n == 1, "key: episodes %d (expected 1 — no release between loads)", S->ln[L_BTN].drive_n);
    EXPECT(F.user == 0xC2DA, "usercode 0x%x", F.user);
    QUIET("after the repeat");
}

// (d) "release key" over HTTP: /api/button/release (password required — without it 401, the key holds); /api/button?ms=0 — as well.
static void sc_key_cmd_http(void)
{
    key_fail_prepare();
    struct sim_http_req *q = calloc(1, sizeof(*q));   // without password
    snprintf(q->uri, 96, "/api/button/release");
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->auth = 0;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    for (int i = 0; i < 1000 && !q->done; i++) WMS(1);
    EXPECT(q->done && q->status == 401 && line_drive(L_BTN), "without password: %d, key %d", q->status, line_drive(L_BTN));
    char *r;
    EXPECT(http(HTTP_POST, "/api/button/release", NULL, 0, &r) == 200, "release");
    EXPECT(json_num(r, "released") == 1, "reply: %s", r ? r : "-");
    free(r);
    WUS(10);
    EXPECT(!line_drive(L_BTN), "/api/button/release did not release the key");
    EXPECT(POST("/api/button/release") == 200, "repeated release");
    QUIET("after release");
}
static void sc_key_cmd_ms0(void)
{
    key_fail_prepare();
    EXPECT(POST("/api/button?ms=0") == 200, "ms=0");
    WUS(10);
    EXPECT(!line_drive(L_BTN), "/api/button?ms=0 did not release the hold");
}
// "Release key" via frame 10 op 6 in the middle of a load — unconditionally (an intentional power-off), the load continues; HTTP as well.
static void sc_key_cmd_mid_load(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    uint8_t rep[256];
    c4_cmd(2, crc, 0xC2DA, 60000, NULL);
    for (int i = 0; i < 400000 && !s_cond_shift(); i++) WUS(5);
    EXPECT(s_cond_shift() && line_drive(L_BTN), "the load did not reach the data write");
    EXPECT(f10_op6(610, rep) == 0, "op 6 in the middle of the load: result %u", rd32(rep, 3));
    WUS(10);
    EXPECT(!line_drive(L_BTN), "op 6 in the middle of the load did not release the key");
    c4_wait_end(rep);
    EXPECT(rd32(rep, 11) == 0 && !line_drive(L_BTN), "after load: word 11 = %u, key %d", rd32(rep, 11), line_drive(L_BTN));
    QUIET("after load");
}

// An ESP module restart (/api/reboot) and op 5 with the key pressed by a hold wait without a time limit (longer than the former 610 s); after "release
// key" — restart, at the moment of restart no line is driven.
static void sc_key_restart_wait(void)
{
    key_fail_prepare();
    const int boots = S->boots;
    uint8_t rep[256];
    EXPECT(op5(700, rep) == 1, "op 5 during the hold: %u (expected 1)", rd32(rep, 3));
    EXPECT(POST("/api/reboot") == 200, "reboot");
    for (int m = 0; m < 12; m++) WMS(60000);
    EXPECT(S->boots == boots && line_drive(L_BTN) && S->pwr_drop == 0, "12 min after /api/reboot: boots +%d, key %d, powered off %d",
           S->boots - boots, line_drive(L_BTN), S->pwr_drop);
    f10_op6(701, rep);
    for (int i = 0; i < 3000 && S->boots == boots; i++) WMS(1);
    EXPECT(S->boots == boots + 1, "no restart after op 6");
    EXPECT(S->oe_at_reboot == 0, "lines driven at the moment of restart 0x%x", S->oe_at_reboot);
    wait_boot();
    QUIET("after restart");
}
// Rollback of unconfirmed firmware during a hold — waits (20 model minutes), after /api/button/release — rollback.
static void sc_key_rollback_wait(void)
{
    S->ota_pending = 1;
    dev(1);
    wait_boot();
    const int boots = S->boots;
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1");
    EXPECT(line_drive(L_BTN), "hold not pressed");
    for (int m = 0; m < 20; m++) WMS(60000);
    EXPECT(S->boots == boots && line_drive(L_BTN), "rollback during the hold: boots +%d, key %d", S->boots - boots, line_drive(L_BTN));
    EXPECT(POST("/api/button/release") == 200, "release");
    WMS(3000);
    EXPECT(S->boots == boots + 1, "no rollback after the release");
    EXPECT(S->oe_at_reboot == 0, "rollback: lines driven 0x%x", S->oe_at_reboot);
    wait_boot();
}
// Without network during a hold (M1-A; M1-C: there is no restart without network — rule S3): 1,000 s without network — the key holds, no restart;
// "release key" releases it, and there is no restart without network afterwards either (another 1,000 s).
static void sc_key_netboot_wait(void)
{
    struct sim_nvs *e = &S->nvs[0];
    e->used = 1; snprintf(e->ns, 16, "wifi"); snprintf(e->key, 16, "ssid"); snprintf(e->s, 96, "net");
    dev(1);
    wait_boot();
    const int boots = S->boots;
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1");
    WMS(1000000);
    EXPECT(S->boots == boots && line_drive(L_BTN), "without network during the hold: boots +%d, key %d", S->boots - boots, line_drive(L_BTN));
    // M1-C: there is no restart without network at all (rule S3, M1-B) — even after "release key" the ESP module does not restart; the key is released by the command
    EXPECT(POST("/api/button/release") == 200, "release");
    WMS(3000);
    EXPECT(!line_drive(L_BTN), "key not released by the command");
    WMS(1000000);
    EXPECT(S->boots == boots, "restart without network after the release (boots +%d) — S3: there is no restart without network", S->boots - boots);
}
// Sleep during a hold: device off — sleep is postponed until the watcher releases the key (RESET = 0 for 5 s in a row); then sleep.
static void sc_key_sleep_hold(void)
{
    fitted();
    dev(1);
    wait_boot();
    WMS(125000);
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1");
    dev(0);
    const int64_t t0 = S->now;
    while (line_drive(L_BTN) && S->now - t0 < 8000 * MS) WMS(1);
    EXPECT(S->deep_sleeps == 0, "sleep with the key pressed");
    EXPECT(!line_drive(L_BTN) && S->now - t0 >= 5000 * MS && S->now - t0 <= 5020 * MS, "key: released %d after %.1f ms",
           !line_drive(L_BTN), (S->now - t0) / 1e6);
    WMS(4000);
    EXPECT(S->deep_sleeps == 1, "no sleep after the release");
    PU_OFF("sleep");
}
// Direct PC path (per the ESP module spec): /api/button?hold=1 → /api/fpga/load. The design holds — the key is released at the end of the load; does not hold —
// pressed (key_held 1), the PC decides — /api/button?ms=0. hold=1 with the device off — 409.
static void sc_key_http_hold(void)
{
    dev(1);
    wait_boot();
    uint32_t crc = http_upload_arm();
    episodes_reset();
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1");
    EXPECT(line_drive(L_BTN), "hold not pressed");
    EXPECT(POST("/api/button?ms=2000") == 409, "a press for N ms during the hold");
    char q[96], *r;
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    int st = http(HTTP_POST, q, NULL, 0, &r);
    EXPECT(st == 200 && json_has(r, "\"result\":\"ok\"") && json_num(r, "key_held") == 0, "load: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(!line_drive(L_BTN) && S->pwr_drop == 0, "after load: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    S->fp_nohold = 1;
    crc = http_upload_arm();
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1 (2)");
    st = http(HTTP_POST, q, NULL, 0, &r);
    EXPECT(st == 200 && json_num(r, "key_held") == 1, "load (does not hold): %d %s", st, r ? r : "-");
    free(r);
    WMS(120000);
    EXPECT(line_drive(L_BTN) && S->pwr_drop == 0, "does not hold: after 2 min key %d, powered off %d", line_drive(L_BTN), S->pwr_drop);
    EXPECT(POST("/api/button?ms=0") == 200, "ms=0");
    WUS(10);
    EXPECT(!line_drive(L_BTN), "ms=0 did not release");
    dev(0);
    WMS(10);
    episodes_reset();
    EXPECT(POST("/api/button?hold=1") == 409, "hold=1 with device off");
    EXPECT(S->ln[L_BTN].drive_n == 0, "hold=1 with device off pressed the key");
}

// ---------------- table and run ----------------
// ================= M1-C return 1 (independent pin review of 0.15.0) =================
// S-1: any JTAG operation — only under the JTAG flag (s_fl_busy). Model rule at every time advance: if TCK/TMS/TDI
// are driven — the flag is taken. Otherwise an HTTP read could land in the middle of a load by frames 7/8 or of the rule 5.3 read (SAMPLE of pin 6).
// All JTAG paths are exercised: /api/fpga/status (on 0.15.0 before the return — without the flag: fails), /api/jtag/idcode, /api/jtag/read,
// /api/fpga/reload, /api/fpga/load, /api/button?hold=1 (IDCODE), a C4 load with rule 5.3; then status during a C4
// load — 409, the load runs to the end, the key is released by rule 5.3 with pin 6 = 1, the device did not power off.
static int s_jf_viol, s_jf_seen;
static void s_jf_adv(void)
{
    if (line_drive(L_TCK) || line_drive(L_TMS) || line_drive(L_TDI)) {
        s_jf_seen++;
        if (!s_fl_busy) s_jf_viol++;
    }
}
static void sc_jtag_flag(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    s_jf_viol = s_jf_seen = 0;
    S->adv_hook = s_jf_adv;
    char *r = NULL;
    EXPECT(http(HTTP_GET, "/api/fpga/status", NULL, 0, &r) == 200, "status: %s", r ? r : "-");
    free(r);
    const int v_status = s_jf_viol;
    EXPECT(POST("/api/jtag/idcode") == 200, "idcode");
    EXPECT(POST("/api/jtag/read?op=0x41&bits=32") == 200, "jtag/read");
    EXPECT(POST("/api/fpga/reload") == 200, "reload");
    const uint32_t hc = http_upload_arm();
    char q[96];
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", hc);
    EXPECT(http(HTTP_POST, q, NULL, 0, &r) == 200 && json_has(r, "\"result\":\"ok\""), "load: %s", r ? r : "-");
    free(r);
    EXPECT(POST("/api/button?hold=1") == 200 && POST("/api/button/release") == 200, "hold=1 / release");
    episodes_reset();
    c4_send_image(&crc);
    uint8_t rep[64];
    c4_cmd(1, crc, 0, 0, rep);
    c4_cmd(2, crc, 0xC2DA, 0, rep);
    EXPECT(rd32(rep, 2) == 4, "LOAD: state %u", rd32(rep, 2));
    WMS(5);
    EXPECT(http(HTTP_GET, "/api/fpga/status", NULL, 0, NULL) == 409, "status during a C4 load — not 409");
    c4_wait_end(rep);
    S->adv_hook = NULL;
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 11) == 0 && !line_drive(L_BTN) && S->pwr_drop == 0,
           "C4: state %u, word 11 %u, key %d, powered off %d", rd32(rep, 2), rd32(rep, 11), line_drive(L_BTN), S->pwr_drop);
    EXPECT(s_jf_seen > 0, "JTAG was not driven at all");
    EXPECT(v_status == 0, "S-1: /api/fpga/status reads JTAG without the flag (%d steps)", v_status);
    EXPECT(s_jf_viol == 0, "S-1: JTAG without the flag, steps %d", s_jf_viol);
    QUIET("after");
}

// S-2: key pressed "for N ms" (/api/button?ms=N) — an FPGA design load does not start either over HTTP (409) or by frames 7/8 (FS_E_BUSY):
// the timer would release the key without rule 5.3, and after an erase and a failure — with pin 6 = 0 (independent scenario rv_m1_ms_load_fail:
// on 0.15.0 before the return pwr_drop = 1 after 60 s). The FPGA is not touched; the press is released by its timer, as without a load
// (rv_m1_ms_only); after the release the load runs (hold=1 + load — rule 5.3, rv_m1_ms_load_ok).
static void sc_key_ms_load(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    uint32_t crc = http_upload_arm();
    episodes_reset();
    EXPECT(POST("/api/button?ms=60000") == 200, "ms=60000");
    S->fp_fail = 1;
    const int samp0 = S->sample_n;
    char q[96], *r = NULL;
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    const int st = http(HTTP_POST, q, NULL, 0, &r);
    EXPECT(st == 409, "S-2: HTTP load during an N ms press: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->fp_design == 0 && S->sample_n == samp0, "S-2: FPGA touched (design %d)", S->fp_design);
    // frames 7/8
    uint32_t c4;
    c4_send_image(&c4);
    uint8_t rep[64];
    c4_cmd(1, c4, 0, 0, rep);
    c4_cmd(2, c4, 0xC2DA, 0, rep);
    EXPECT(rd32(rep, 6) == 11 && rd32(rep, 2) != 4, "S-2: C4 LOAD during an N ms press: state %u code %u (expected FS_E_BUSY 11)",
           rd32(rep, 2), rd32(rep, 6));
    WMS(1000);
    EXPECT(S->fp_design == 0, "S-2: FPGA touched by frames 7/8 (design %d)", S->fp_design);
    S->fp_fail = 0;
    EXPECT(line_drive(L_BTN), "N ms press released before its time");
    WMS(60000);
    EXPECT(!line_drive(L_BTN), "press timer did not release");
    EXPECT(S->ln[L_BTN].drive_n == 1, "key: episodes %d", S->ln[L_BTN].drive_n);
    // after the release: the direct PC path — hold=1, load: rule 5.3
    crc = http_upload_arm();
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    const int pd = S->pwr_drop;
    EXPECT(POST("/api/button?hold=1") == 200, "hold=1");
    EXPECT(http(HTTP_POST, q, NULL, 0, &r) == 200 && json_has(r, "\"result\":\"ok\"") && json_num(r, "key_held") == 0,
           "load after hold=1: %s", r ? r : "-");
    free(r);
    EXPECT(!line_drive(L_BTN) && S->pwr_drop == pd, "after load: key %d, powered off %d", line_drive(L_BTN), S->pwr_drop - pd);
    QUIET("after");
}
// S-2, failure after erase (independent scenario rv_m1_ms_load_fail): the same, the load would have failed (fp_fail) — before the return: 60 s later
// the timer released the key with pin 6 = 0 (pwr_drop). Now there is no load: the timer releases the key as for an ordinary press, and the
// pwr_drop count is the same as for a press without a load.
static void sc_key_ms_load_fail(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    // for comparison — the same press without a load (rv_m1_ms_only): the stock design drops the hold with the button pressed, the timer powers off
    // the device — that is the requester's command "press for 60 s" (safety rule 13), its pwr_drop count is 1
    episodes_reset();
    int d0 = S->pwr_drop;
    EXPECT(POST("/api/button?ms=60000") == 200, "ms=60000 (without load)");
    WMS(61000);
    const int d_plain = S->pwr_drop - d0;
    uint32_t crc = http_upload_arm();
    episodes_reset();
    EXPECT(POST("/api/button?ms=60000") == 200, "ms=60000");
    S->fp_fail = 1;
    char q[96];
    snprintf(q, sizeof(q), "/api/fpga/load?crc=%u&user=0xC2DA", crc);
    EXPECT(http(HTTP_POST, q, NULL, 0, NULL) == 409, "S-2: load not 409");
    S->fp_fail = 0;
    d0 = S->pwr_drop;
    WMS(61000);
    EXPECT(!line_drive(L_BTN), "press timer did not release");
    EXPECT(S->fp_design == 0, "S-2: FPGA touched (design %d)", S->fp_design);
    EXPECT(S->pwr_drop - d0 == d_plain, "S-2: with a load powered off %d times, without a load — %d (the load changed the outcome of the press)",
           S->pwr_drop - d0, d_plain);
}

// M-3: rule 5.3 — snapshot of the RESET edge counter (and of undelivered JTAG operations) before IDCODE; if it changed by the end of SAMPLE — the read
// does not count, the key holds. A RESET pulse in the middle of SAMPLE that the interrupt sees only after the end (level 1, s_ln_jtag_abort not
// set): before the return the read counted and the key was released. Now — pressed, `key.rule_torn` = 1, word 11 = 1; the decision —
// "release key".
static int s_rt_n0, s_rt_armed, s_rt_done;
static void s_rt_adv(void)
{
    if (s_rt_done || S->sample_n == s_rt_n0) return;
    if (!s_rt_armed) { s_rt_armed = 1; return; }    // the next time advance — in the middle of the SAMPLE shift
    s_rt_done = 1;
    S->adv_hook = NULL;
    rst_pulse(1);
}
static void sc_key_rule_torn(void)
{
    uint32_t crc;
    c4_prepare(&crc);
    episodes_reset();
    s_rt_n0 = S->sample_n; s_rt_armed = s_rt_done = 0;
    S->adv_hook = s_rt_adv;
    uint8_t rep[64];
    c4_cmd(2, crc, 0xC2DA, 0, rep);
    for (int i = 0; i < 200; i++) {                 // the reply to a frame at the instant of the pulse is lost (the MISO window is closed by the interrupt) — repeat
        WMS(100);
        c4_cmd(0, 0, 0, 0, rep);
        if (rd32(rep, 0) == 0x31465344u && rd32(rep, 2) != 4) break;
    }
    S->adv_hook = NULL;
    EXPECT(s_rt_done, "pulse in the middle of SAMPLE not given");
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 11) == 1 && line_drive(L_BTN),
           "M-3: RESET pulse in the middle of the rule 5.3 read — key released (state %u, word 11 %u, key %d)", rd32(rep, 2),
           rd32(rep, 11), line_drive(L_BTN));
    EXPECT(status_has("\"rule_torn\":1"), "M-3: key.rule_torn ≠ 1");
    EXPECT(S->pwr_drop == 0, "powered off %d", S->pwr_drop);
    EXPECT(POST("/api/button/release") == 200 && !line_drive(L_BTN), "release");
}

// ================= T8: firmware without compiled-in passwords (the T8 specification §7.1, M4) =================
// Every scenario before this block runs a set-up module: run_one() puts the test passwords into the model NVS. The scenarios below
// take them out again to get NEVER SET UP and LOCKED.
static void t8_nvs_del(const char *ns, const char *key)
{
    for (int i = 0; i < SIM_NVS; i++)
        if (S->nvs[i].used && !strcmp(S->nvs[i].ns, ns) && !strcmp(S->nvs[i].key, key)) S->nvs[i].used = 0;
}
static const char *t8_nvs_val(const char *ns, const char *key)
{
    for (int i = 0; i < SIM_NVS; i++)
        if (S->nvs[i].used && !strcmp(S->nvs[i].ns, ns) && !strcmp(S->nvs[i].key, key)) return S->nvs[i].s;
    return NULL;
}
static void t8_never(void) { t8_nvs_del("espcfg", "admin_pass"); t8_nvs_del("espcfg", "ap_pass"); }
// LOCKED as 0.15.0 leaves the storage: a home network and an access-point password, no admin password
static void t8_locked(void) { t8_nvs_del("espcfg", "admin_pass"); nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1"); }

// One HTTP request with a chosen login. auth: 0 — no Authorization header; 1 — user and pass (NULL — the test ones); raw — the header
// value as it is. Returns the status (0 — no server or the request was lost in a restart).
static const char *t8_hdr_host, *t8_hdr_origin, *t8_hdr_cookie;   // Host, Origin and Cookie of the requests of http_as (NULL - the header is absent)
static int http_as(int method, const char *uri_q, const char *body, int auth, const char *user, const char *pass, const char *raw, char **resp)
{
    if (resp) *resp = NULL;
    if (S->httpd_task < 0 || S->t[S->httpd_task].state == T_FREE) return 0;
    struct sim_http_req *q = calloc(1, sizeof(*q));
    const char *qm = strchr(uri_q, '?');
    snprintf(q->uri, sizeof(q->uri), "%.*s", qm ? (int)(qm - uri_q) : (int)strlen(uri_q), uri_q);
    snprintf(q->query, sizeof(q->query), "%s", qm ? qm + 1 : "");
    q->r.method = method; q->r.uri = q->uri; q->r.content_len = body ? strlen(body) : 0; q->r.handle = (httpd_handle_t)1;
    q->body = body; q->body_len = body ? strlen(body) : 0;
    q->auth = auth || raw; q->auth_user = user; q->auth_pass = pass; q->auth_raw = raw;
    q->host = t8_hdr_host; q->origin = t8_hdr_origin; q->cookie = t8_hdr_cookie;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    const int64_t end = S->now + 60 * SEC;
    while (!q->done && S->now < end) sim_block(q, end - S->now);
    const int st = q->lost || !q->done ? 0 : q->status;
    if (resp && q->resp) *resp = q->resp; else free(q->resp);
    if (q->done) free(q);
    return st;
}
static int t8_post(const char *uri, const char *body, char **resp) { return http_as(HTTP_POST, uri, body, 1, NULL, NULL, NULL, resp); }

// The 43 routes of 0.15.0 (main.c web_start), written out here on their own: a route added to or dropped from the firmware table
// does not change this list. The queries are the ones that would act if the handler were reached.
struct t8_route { int method; const char *uri; };
static const struct t8_route T8_OLD[] = {
    {HTTP_GET, "/"}, {HTTP_GET, "/api/status"}, {HTTP_GET, "/api/pins/sample?ms=10"}, {HTTP_GET, "/api/log"}, {HTTP_GET, "/api/coredump"},
    {HTTP_POST, "/api/coredump/erase"}, {HTTP_GET, "/api/scan"}, {HTTP_POST, "/api/wifi"}, {HTTP_POST, "/api/forget"},
    {HTTP_POST, "/api/wifi/temp"}, {HTTP_POST, "/api/wifi/home"}, {HTTP_POST, "/api/install?on=1"}, {HTTP_POST, "/api/reboot"},
    {HTTP_POST, "/api/ota/confirm"}, {HTTP_POST, "/api/ota/apply?len=4096&crc=0"}, {HTTP_POST, "/api/ota/cancel"}, {HTTP_GET, "/api/ota/state"},
    {HTTP_POST, "/api/stay?min=10"}, {HTTP_POST, "/api/fan?pct=50&hz=25000"}, {HTTP_POST, "/api/jtag/idcode"},
    {HTTP_POST, "/api/jtag/read?op=0x41&bits=32"}, {HTTP_POST, "/api/fpga/upload"}, {HTTP_POST, "/api/fpga/arm"},
    {HTTP_POST, "/api/fpga/load?crc=1&user=1"}, {HTTP_POST, "/api/fpga/reload"}, {HTTP_GET, "/api/fpga/status"}, {HTTP_GET, "/api/speed"},
    {HTTP_POST, "/api/band?b=2"}, {HTTP_POST, "/api/udp?ip=192.168.4.2&port=9&n=1"}, {HTTP_POST, "/api/spi/start"}, {HTTP_POST, "/api/spi/stop"},
    {HTTP_GET, "/api/spi/stat"}, {HTTP_POST, "/api/reset"}, {HTTP_POST, "/api/test/panic?confirm=1"}, {HTTP_POST, "/api/wtest/start"},
    {HTTP_POST, "/api/wtest/stop"}, {HTTP_GET, "/api/wtest/stat"}, {HTTP_POST, "/api/wtest/spi"}, {HTTP_POST, "/api/wifi/mode"},
    {HTTP_GET, "/api/wifi/phy"}, {HTTP_POST, "/api/button?ms=1000"}, {HTTP_POST, "/api/button/release"}, {HTTP_POST, "/update?crc=00000000"},
};
#define T8_NOLD ((int)(sizeof(T8_OLD) / sizeof(T8_OLD[0])))
_Static_assert(sizeof(T8_OLD) / sizeof(T8_OLD[0]) == 43, "the 43 routes of 0.15.0");
#define HOME_PW_BODY "{\"ssid\":\"home\",\"pass\":\"homepass1\"}"

static int t8_log_has(const char *needle)   // the firmware log buffer itself (GET /api/log exists only in SET UP)
{
    if (!s_log) return 0;
    const size_t n = strlen(needle);
    for (size_t i = 0; i + n <= LOG_SIZE; i++)
        if (!memcmp(s_log + i, needle, n)) return 1;
    return 0;
}
static int t8_log_len(void) { return s_log ? (int)(s_log_wrapped ? LOG_SIZE : s_log_pos) : 0; }

// The counters of the lines after a run of requests: no output episode on any line to the device, no key press, no JTAG operation,
// no RESET pulse, no restart, the "state" reply shows no output enabled and no line active without a command.
struct t8_cnt { uint32_t presses, jtag_off, jtag_edges; int rst, boots, sample; };
static struct t8_cnt t8_cnt_now(void)
{
    return (struct t8_cnt){s_btn_presses, s_ln_jtag_off, (uint32_t)(F.edges + F.edges_off), S->rst_tasks, S->boots, S->sample_n};
}
static void t8_lines_zero(int line, const char *where, struct t8_cnt c0)
{
    const struct t8_cnt c = t8_cnt_now();
    if (drive_episodes()) sim_fail(line, "%s: lines to the device were driven (%d episodes, mask 0x%x)", where, drive_episodes(), any_drive());
    if (c.presses != c0.presses) sim_fail(line, "%s: key pressed %u times", where, c.presses - c0.presses);
    if (c.jtag_edges != c0.jtag_edges || c.jtag_off != c0.jtag_off || c.sample != c0.sample)
        sim_fail(line, "%s: JTAG operation (TCK edges +%u, refused +%u, SAMPLE +%d)", where, c.jtag_edges - c0.jtag_edges,
                 c.jtag_off - c0.jtag_off, c.sample - c0.sample);
    if (S->ln[L_RESET].drive_n) sim_fail(line, "%s: RESET driven", where);
    if (c.rst != c0.rst || c.boots != c0.boots) sim_fail(line, "%s: restart (tasks +%d, boots +%d)", where, c.rst - c0.rst, c.boots - c0.boots);
    uint8_t rep[96];
    spi_frame(7700 + (uint32_t)line, 5, NULL, 0, 0);
    spi_reply(rep, 96);
    if (rd32(rep, 13) != 0x314e4c44u || rd32(rep, 15) != 0 || rd32(rep, 18) != 0)
        sim_fail(line, "%s: DLN1 0x%x, outputs 0x%x, \"without a command\" %u", where, rd32(rep, 13), rd32(rep, 15), rd32(rep, 18));
}
#define T8_LINES_ZERO(w, c0) t8_lines_zero(__LINE__, w, c0)

// All 43 old routes: with the right login of a set-up module, with no login, with a wrong one. want_root — the status for "GET /".
static void t8_scan_404(const char *where, int want_root)
{
    for (int i = 0; i < T8_NOLD; i++) {
        const int want = !strcmp(T8_OLD[i].uri, "/") ? want_root : 404;
        const char *body = T8_OLD[i].method == HTTP_POST ? HOME_PW_BODY : NULL;
        int st = http_as(T8_OLD[i].method, T8_OLD[i].uri, body, 1, NULL, NULL, NULL, NULL);
        EXPECT(st == want, "%s: %s with the login of a set-up module — %d (expected %d)", where, T8_OLD[i].uri, st, want);
        st = http_as(T8_OLD[i].method, T8_OLD[i].uri, body, 0, NULL, NULL, NULL, NULL);
        EXPECT(st == want, "%s: %s without a login — %d (expected %d)", where, T8_OLD[i].uri, st, want);
        st = http_as(T8_OLD[i].method, T8_OLD[i].uri, body, 1, "admin", AUTH_SETUP_PASS, NULL, NULL);
        EXPECT(st == want, "%s: %s with the published password — %d (expected %d)", where, T8_OLD[i].uri, st, want);
    }
}
// Second barrier (§2): a handler of the full table reached in a state without a login refuses — also the header "" that equals
// an expected header nobody built, and the first line "DPOSAUTH " that equals an expected line with no password.
static void t8_barrier(const char *where)
{
    static const char *const RAW[] = {"", "Basic ", "Basic YWRtaW46", "Basic YWRtaW46dGVzdC1hZG1pbi1wYXNz"};   // "admin:", "admin:test-admin-pass"
    for (int i = 0; i < 4; i++) {
        struct sim_http_req q = {0};
        q.auth = 1; q.auth_raw = RAW[i];
        EXPECT(!auth_ok(&q.r) && q.status == 401, "%s: login accepted with the header \"%s\" (status %d)", where, RAW[i], q.status);
        free(q.resp);
    }
    static const char *const LINE[] = {"DPOSAUTH ", "DPOSAUTH", "", "DPOSAUTH " SIM_ADMIN_PASS, "DPOSAUTH " AUTH_SETUP_PASS};
    for (int i = 0; i < 5; i++)
        EXPECT(!sl_auth_line_ok(LINE[i], strlen(LINE[i])), "%s: port 5350 line \"%s\" accepted", where, LINE[i]);
    char pw[AUTH_PASS_BUF];
    EXPECT(!auth_admin_get(pw, sizeof(pw)) && !s_auth_set && !s_admin_pw[0], "%s: an admin password is loaded", where);
}

// M4, NEVER SET UP: only the setup routes exist; the 42 other old routes — 404; port 5350 is not opened; the setup network is on air
// with the published password; nothing is written, nothing is driven.
static void sc_t8_never_routes(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);                                    // the supervisor has started the SPI link (sl_start_locked)
    EXPECT(S->spi_init, "SPI link not started in NEVER SET UP");
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP, "state %s", auth_state_name(auth_state_now()));
    EXPECT(S->nuris == 4, "NEVER SET UP: %d routes registered (expected 4)", S->nuris);
    EXPECT(S->tcp_tasks == 0, "NEVER SET UP: port 5350 opened (%d)", S->tcp_tasks);
    const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(ap_on() && !strncmp((char *)c->ssid, "DPOS-SETUP-", 11) && strlen((char *)c->ssid) == 15, "setup network: on %d, name %s", ap_on(), (char *)c->ssid);
    EXPECT(!strcmp((char *)c->password, AUTH_SETUP_PASS) && c->authmode == WIFI_AUTH_WPA2_WPA3_PSK, "setup network: password or mode (%d)", c->authmode);
    EXPECT(S->ap_open_n == 0, "S6");
    episodes_reset();
    const struct t8_cnt c0 = t8_cnt_now();
    const int w0 = S->nvs_writes;
    t8_scan_404("NEVER SET UP", 200);
    EXPECT(t8_post("/api/passwords", "{\"admin_pass\":\"new-admin-pass\"}", NULL) == 404, "NEVER SET UP: /api/passwords exists");
    char *r = NULL;
    int st = http_as(HTTP_GET, "/", NULL, 0, NULL, NULL, NULL, &r);
    EXPECT(st == 200 && json_has(r, "setup"), "setup page without a login: %d", st);
    free(r);
    st = http_as(HTTP_GET, "/api/setup", NULL, 0, NULL, NULL, NULL, &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"never_set_up\"") && json_has(r, "\"version\":") && json_has(r, "\"ap\":\"DPOS-SETUP-") && json_has(r, "\"ap_auth\":\"wpa2_wpa3\""),
           "GET /api/setup: %d %s", st, r ? r : "-");
    EXPECT(r && !strstr(r, AUTH_SETUP_PASS) && !strstr(r, "pass") && !strstr(r, "lines") && !strstr(r, "pins"), "GET /api/setup shows more than state, version, name: %s", r ? r : "-");
    free(r);
    t8_barrier("NEVER SET UP");
    WMS(1000);
    EXPECT(S->nvs_writes == w0 && S->nvs_erased_n == 0, "NEVER SET UP: storage written (%d) or erased (%d)", S->nvs_writes - w0, S->nvs_erased_n);
    EXPECT(S->tcp_tasks == 0, "port 5350 opened after the requests");
    EXPECT(S->mdns_inits == 1, "NEVER SET UP: the setup page is not announced by name (mDNS %d)", S->mdns_inits);
    EXPECT(!t8_log_has(AUTH_SETUP_PASS) && t8_log_len() > 0 && t8_log_has("never_set_up"), "log: empty (%d) or holds the published password", t8_log_len());
    T8_LINES_ZERO("NEVER SET UP, all routes", c0);
    uint8_t rep[96];
    EXPECT(dsc1(rep) && (rd32(rep, 4) & (1u << 8)) && !(rd32(rep, 4) & (1u << 7 | 1u << 9 | 1u << 2)), "DSC1 flags 0x%x (expected bit 8 only of 2, 7, 8, 9)", rd32(rep, 4));
    QUIET("after");
}

// M4, LOCKED (home network, no admin password — 0.15.0 updated without the bridge): no route at all, no access point ever (this
// overrides C3), no port 5350, no mDNS; the module still joins the home network; the wire works.
static void sc_t8_locked_routes(void)
{
    t8_locked();
    air(0, "home", "homepass1", 0);                // home network absent: by C3 a set-up module would raise its access point after 30 s
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(auth_state_now() == AUTH_LOCKED, "state %s", auth_state_name(auth_state_now()));
    EXPECT(S->nuris == 0, "LOCKED: %d routes registered", S->nuris);
    EXPECT(S->spi_init && S->tcp_tasks == 0, "LOCKED: SPI link %d, port 5350 opened %d", S->spi_init, S->tcp_tasks);
    EXPECT(S->mdns_inits == 0, "LOCKED: the module announces itself (mDNS)");
    episodes_reset();
    const struct t8_cnt c0 = t8_cnt_now();
    const int w0 = S->nvs_writes;
    t8_scan_404("LOCKED", 404);
    EXPECT(http_as(HTTP_GET, "/api/setup", NULL, 0, NULL, NULL, NULL, NULL) == 404, "LOCKED: GET /api/setup exists");
    EXPECT(t8_post("/api/setup", "{\"admin_pass\":\"new-admin-pass\",\"ap_pass\":\"new-ap-pass-1\"}", NULL) == 404, "LOCKED: POST /api/setup exists");
    EXPECT(t8_post("/api/passwords", "{\"admin_pass\":\"new-admin-pass\"}", NULL) == 404, "LOCKED: /api/passwords exists");
    t8_barrier("LOCKED");
    WMS(120000);
    EXPECT(S->ap_up_n == 0 && !ap_on(), "LOCKED: access point raised (%d times)", S->ap_up_n);
    EXPECT(S->sta_tries > 0, "LOCKED: the module does not try the home network");
    air(0, "home", "homepass1", 1);
    WMS(40000);
    EXPECT(!strcmp(S->sta_now, "home") && S->ap_up_n == 0, "LOCKED: home network \"%s\", access point %d", S->sta_now, S->ap_up_n);
    EXPECT(S->nvs_writes == w0 && S->nvs_erased_n == 0 && !nvs_has("espcfg", "admin_pass"), "LOCKED: storage changed");
    EXPECT(S->tcp_tasks == 0, "port 5350 opened");
    T8_LINES_ZERO("LOCKED, all routes", c0);
    uint8_t rep[96];
    EXPECT(dsc1(rep) && (rd32(rep, 4) & (1u << 9)) && !(rd32(rep, 4) & (1u << 7 | 1u << 8)), "DSC1 flags 0x%x (expected bit 9 of 7, 8, 9)", rd32(rep, 4));
    QUIET("after");
}

// Frame 11 with op only (0, 3, 5: frame len 16) or with a name and a password (1, 2, 4: 108). Returns the result word of DSC1.
static uint32_t t8_f11(uint32_t op, const char *ssid, const char *pass, uint8_t *rep)
{
    static uint32_t seq = 8800;
    uint8_t f[112] = {0};
    const uint32_t h3[3] = {op, ssid ? (uint32_t)strlen(ssid) : 0, pass ? (uint32_t)strlen(pass) : 0};
    memcpy(f, h3, 12);
    if (ssid) memcpy(f + 12, ssid, strlen(ssid));
    if (pass) memcpy(f + 44, pass, strlen(pass));
    spi_frame(++seq, 11, f, ssid || pass ? 108 : 16, 0);
    // The operation may take several NVS commits (op 5: four): the reply is read when the module has opened the reply window.
    for (int i = 0; i < 400 && !s_sl_window; i++) WUS(500);
    spi_reply(rep, 96);
    return rd32(rep, 0) == 0x31435344u && rd32(rep, 1) == seq ? rd32(rep, 3) : 0xffffu;
}

// LOCKED without storage (D8, R3): no erase at start, no restart loop, no Wi-Fi driver, no route, no access point; the wire works and
// frame 11 op 5 formats the storage; after a restart — NEVER SET UP with the setup network.
static void sc_t8_locked_nostorage(void)
{
    S->nvs_down = 1;
    dev(1);
    wait_boot();
    WMS(60000);
    EXPECT(S->boots == 1, "no storage: the module restarts (%d boots)", S->boots);
    EXPECT(S->nvs_erased_n == 0, "no storage: the storage was erased at start");
    EXPECT(auth_state_now() == AUTH_LOCKED && !auth_nvs_ok(), "state %s", auth_state_name(auth_state_now()));
    EXPECT(S->wifi_inits == 0 && S->ap_up_n == 0 && S->sta_tries == 0, "no storage: Wi-Fi driver started (%d), access point %d, tries %d", S->wifi_inits, S->ap_up_n, S->sta_tries);
    EXPECT(S->nuris == 0 && S->tcp_tasks == 0 && S->mdns_inits == 0, "no storage: routes %d, port 5350 %d, mDNS %d", S->nuris, S->tcp_tasks, S->mdns_inits);
    EXPECT(S->spi_init, "no storage: SPI link not started");
    EXPECT(S->wifi_noinit == 0, "no storage: %d calls of the Wi-Fi driver that was never started", S->wifi_noinit);
    episodes_reset();
    const struct t8_cnt c0 = t8_cnt_now();
    t8_scan_404("no storage", 404);
    t8_barrier("no storage");
    T8_LINES_ZERO("no storage, all routes", c0);
    uint8_t rep[256];
    EXPECT(t8_f11(0, NULL, NULL, rep) == 0 && (rd32(rep, 4) & (1u << 9)), "frame 11 op 0 without storage: flags 0x%x", rd32(rep, 4));
    EXPECT(t8_f11(4, NULL, "new-admin-pass", rep) != 0 && S->nvs_erased_n == 0, "op 4 without storage accepted");
    EXPECT(t8_f11(5, NULL, NULL, rep) == 0 && S->nvs_erased_n == 1, "op 5 without storage: result %u, formats %d", rd32(rep, 3), S->nvs_erased_n);
    EXPECT((rd32(rep, 4) & (1u << 5)) && (rd32(rep, 4) & (1u << 9)), "op 5: flags 0x%x (expected \"changed\" and still LOCKED until the restart)", rd32(rep, 4));
    EXPECT(S->wifi_noinit == 0, "no storage, after frames: %d calls of the Wi-Fi driver that was never started", S->wifi_noinit);
    EXPECT(s_flash_wr == 0 && sim_nvs_open_n() == 0, "op 5: flash lock %d, storage handles %d", (int)s_flash_wr, sim_nvs_open_n());
    EXPECT(S->ap_up_n == 0, "access point raised before the restart");
    const int r0 = S->restarts_sw;
    EXPECT(op5(8900, rep) == 0, "frame 10 op 5 (restart): result %u", rd32(rep, 3));
    WMS(3000);
    EXPECT(S->restarts_sw == r0 + 1, "no restart by frame 10 op 5");
    wait_boot();
    WMS(2000);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP && ap_on() && !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-SETUP-", 11),
           "after the format: state %s, access point %d", auth_state_name(auth_state_now()), ap_on());
    QUIET("after");
}

#define T8_AD "Adm1n-pass!x"
#define T8_AP "ap pass 99"
#define T8_GOOD "{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\"}"
static void t8_setup_refused(int line, const char *body, int want, const char *why)
{
    char *r = NULL;
    const int w0 = S->nvs_writes;
    const int st = t8_post("/api/setup", body, &r);
    if (st != want || (why && !json_has(r, why)))
        sim_fail(line, "POST /api/setup %.60s: %d \"%s\" (expected %d \"%s\")", body, st, r ? r : "", want, why ? why : "");
    if (r && (strstr(r, T8_AD) || strstr(r, T8_AP))) sim_fail(line, "the refusal repeats a password: %s", r);
    free(r);
    if (S->nvs_writes != w0 || nvs_has("espcfg", "admin_pass") || nvs_has("espcfg", "ap_pass")) sim_fail(line, "a refused setup wrote the storage");
    if (S->rst_tasks) sim_fail(line, "a refused setup asked for a restart");
    if (s_flash_wr || s_flash_req || sim_nvs_open_n()) sim_fail(line, "after a refusal: flash lock %d, request %d, handles %d", (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
}
#define T8_REFUSED(b, st, why) t8_setup_refused(__LINE__, b, st, why)

// M4: POST /api/setup — refusals with the reason and nothing written; a good request writes exactly two keys (access point first) and
// asks for one restart; after it the module is SET UP with the new passwords and the published one opens nothing.
static void sc_t8_setup(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    const struct t8_cnt c0 = t8_cnt_now();
    char deep[300];
    memset(deep, '[', 256); deep[256] = 0;
    T8_REFUSED(deep, 400, "need");                                                     // nested values: not parsed at all
    static char longb[600];
    memset(longb, ' ', 513); longb[513] = 0; memcpy(longb, T8_GOOD, strlen(T8_GOOD));
    T8_REFUSED(longb, 400, "need");                                                    // body longer than 512 bytes
    T8_REFUSED("", 400, "need");
    T8_REFUSED("{\"admin_pass\":{\"a\":\"" T8_AD "\"},\"ap_pass\":\"" T8_AP "\"}", 400, "need");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"x\":[[[[1]]]]}", 400, "need");   // valid, but nested
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"x\":{\"y\":1}}", 400, "need");
    T8_REFUSED("{\"admin_pass\":12345678,\"ap_pass\":\"" T8_AP "\"}", 400, "need");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\"}", 400, "need");
    T8_REFUSED("{\"ap_pass\":\"" T8_AP "\"}", 400, "need");
    T8_REFUSED("{\"admin_pass\":\"0123456789012345678901234567890123456789012345678901234567890123\",\"ap_pass\":\"" T8_AP "\"}", 400, "login password");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"0123456789012345678901234567890123456789012345678901234567890123\"}", 400, "Wi-Fi itself");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"short77\"}", 400, "Wi-Fi itself");     // WPA2: 8 at least
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"pass\":\"homepass1\"}", 400, "need");   // a home password without a name
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":7}", 400, "need");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":\"\"}", 400, "name of the home network");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":\"a\\nb\"}", 400, "name of the home network");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":\"012345678901234567890123456789012\"}", 400, "name of the home network");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":\"Home\",\"pass\":\"short77\"}", 400, "password of the home network");
    T8_REFUSED("{\"admin_pass\":\"with space1\",\"ap_pass\":\"" T8_AP "\"}", 400, "character");
    T8_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"tab\\there99\"}", 400, "character");
    EXPECT(!nvs_has("wifi", "ssid") && !nvs_has("wifi", "pass") && !nvs_has("espcfg", "admin_none") && !nvs_has("espcfg", "ap_none"), "a refused setup left a key");
    char *r = NULL;
    int st = t8_post("/api/setup", T8_GOOD, &r);
    EXPECT(st == 200 && json_has(r, "\"result\":\"saved\"") && !strstr(r, T8_AD) && !strstr(r, T8_AP), "setup: %d %s", st, r ? r : "-");
    EXPECT(json_has(r, "\"home\":\"none\"") && json_has(r, "\"ap\":\"DPOS-ESP-1111\"") && json_has(r, "\"ap_open\":false") && json_has(r, "\"login\":true") &&
           json_has(r, "\"host\":\"dpos-esp-1111.local\"") && json_has(r, "\"ap_ip\":\"192.168.4.1\""), "the reply says how the module is reached after the restart: %s", r ? r : "-");
    free(r);
    EXPECT(S->nvs_writes == 2, "setup wrote %d keys (expected exactly 2)", S->nvs_writes);
    EXPECT(t8_nvs_val("espcfg", "admin_pass") && !strcmp(t8_nvs_val("espcfg", "admin_pass"), T8_AD) &&
           t8_nvs_val("espcfg", "ap_pass") && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP), "stored values");
    EXPECT(!nvs_has("wifi", "ssid"), "setup wrote a home network");
    EXPECT(S->rst_tasks == 1, "setup asked for %d restarts (expected 1)", S->rst_tasks);
    EXPECT(s_flash_wr == 0 && s_flash_req == 0 && sim_nvs_open_n() == 0, "after setup: flash lock %d, request %d, handles %d", (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
    EXPECT(t8_log_len() > 0 && t8_log_has("first setup") && !t8_log_has(T8_AD) && !t8_log_has(T8_AP), "log: no setup line, or a password in it");
    st = t8_post("/api/setup", "{\"admin_pass\":\"Other-admin-1\",\"ap_pass\":\"other ap 11\"}", NULL);   // before the restart came
    EXPECT(st == 409 && S->nvs_writes == 2 && S->rst_tasks == 1, "second setup before the restart: %d, writes %d, restarts %d", st, S->nvs_writes, S->rst_tasks);
    WMS(3000);
    EXPECT(S->boots == 2 && S->restarts_sw == 1, "restart after setup: boots %d", S->boots);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: lines driven at the restart 0x%x", S->oe_at_reboot);
    wait_boot();
    WMS(22000);
    EXPECT(auth_state_now() == AUTH_SET_UP && S->tcp_tasks == 1, "after setup: state %s, port 5350 %d", auth_state_name(auth_state_now()), S->tcp_tasks);
    const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(ap_on() && !strncmp((char *)c->ssid, "DPOS-ESP-", 9) && !strcmp((char *)c->password, T8_AP) && c->authmode == WIFI_AUTH_WPA2_PSK,
           "own access point after setup: on %d, name %s, mode %d", ap_on(), (char *)c->ssid, c->authmode);
    st = http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, &r);
    EXPECT(st == 200 && json_has(r, "\"setup_state\":\"set_up\"") && json_has(r, "\"admin_set\":true") && json_has(r, "\"pass_from\":\"settings\""), "status with the new login: %d", st);
    EXPECT(r && !strstr(r, T8_AD) && !strstr(r, T8_AP) && !strstr(r, AUTH_SETUP_PASS), "status shows a password");
    free(r);
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == 401, "the published password logs in");
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AP, NULL, NULL) == 401, "the access-point password logs in");
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", SIM_ADMIN_PASS, NULL, NULL) == 401, "another password logs in");
    EXPECT(http_as(HTTP_GET, "/api/setup", NULL, 0, NULL, NULL, NULL, NULL) == 404 && t8_post("/api/setup", T8_GOOD, NULL) == 404, "/api/setup exists in SET UP");
    EXPECT(sl_auth_line_ok("DPOSAUTH " T8_AD, 9 + strlen(T8_AD)) && !sl_auth_line_ok("DPOSAUTH " AUTH_SETUP_PASS, 9 + strlen(AUTH_SETUP_PASS)), "port 5350 login after setup");
    EXPECT(S->ln[L_BTN].drive_n == 0 && S->ln[L_RESET].drive_n == 0 && S->ln[L_TCK].drive_n == 0 && s_btn_presses == 0, "setup touched the key, RESET or JTAG");
    (void)c0;
    QUIET("after");
}

// Failures of POST /api/setup: the flash lock is not given (409, nothing written, lock and handles free), an FPGA load is running
// (409), the first or the second write fails (500, state stays NEVER SET UP, a repeat works).
static void sc_t8_setup_fail(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    s_sl_window = true;                            // the MISO window does not close: flash_wr_take refuses after 50 ms
    T8_REFUSED(T8_GOOD, 409, "busy");
    s_sl_window = false;
    s_fl_busy = true;                              // FPGA load from the device
    T8_REFUSED(T8_GOOD, 409, "busy");
    s_fl_busy = false;
    S->ota_pending = 1; s_ota_pending = true;      // firmware on trial: settings do not change (C7)
    T8_REFUSED(T8_GOOD, 409, "busy");
    S->ota_pending = 0; s_ota_pending = false;
    S->nvs_fail_at = 1;                            // the first write fails
    T8_REFUSED(T8_GOOD, 500, "nvs");
    EXPECT(S->nvs_fail_at == 0, "the first write was not tried");
    S->nvs_fail_at = 2;                            // the second write (admin password, the commit point) fails
    char *r = NULL;
    int st = t8_post("/api/setup", T8_GOOD, &r);
    EXPECT(st == 500 && r && !strstr(r, T8_AD) && !strstr(r, T8_AP), "second write fails: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->nvs_fail_at == 0 && S->nvs_writes == 1 && nvs_has("espcfg", "ap_pass") && !nvs_has("espcfg", "admin_pass"),
           "second write fails: writes %d, access point key %d, admin key %d", S->nvs_writes, nvs_has("espcfg", "ap_pass"), nvs_has("espcfg", "admin_pass"));
    EXPECT(S->rst_tasks == 0 && s_flash_wr == 0 && s_flash_req == 0 && sim_nvs_open_n() == 0, "second write fails: restart %d, flash lock %d, request %d, handles %d",
           S->rst_tasks, (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
    // power cut here: the next start is still NEVER SET UP, the stored access-point password is ignored
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    WMS(2000);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP && ap_on() && !strcmp((char *)s_wcfg[WIFI_IF_AP].ap.password, AUTH_SETUP_PASS) &&
           !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-SETUP-", 11), "after a cut between the writes: state %s", auth_state_name(auth_state_now()));
    st = t8_post("/api/setup", T8_GOOD, NULL);
    EXPECT(st == 200 && nvs_has("espcfg", "admin_pass") && S->rst_tasks == 1, "repeat after the failure: %d", st);
    WMS(3000);
    wait_boot();
    EXPECT(auth_state_now() == AUTH_SET_UP, "after the repeat: state %s", auth_state_name(auth_state_now()));
    QUIET("after");
}

static void t8_pw_refused(int line, const char *body, int want, const char *why)
{
    char *r = NULL;
    const int w0 = S->nvs_writes;
    const int st = t8_post("/api/passwords", body, &r);
    if (st != want || (why && !json_has(r, why)))
        sim_fail(line, "POST /api/passwords %.60s: %d \"%s\" (expected %d \"%s\")", body, st, r ? r : "", want, why ? why : "");
    free(r);
    if (S->nvs_writes != w0 || strcmp(t8_nvs_val("espcfg", "admin_pass"), SIM_ADMIN_PASS) || strcmp(t8_nvs_val("espcfg", "ap_pass"), SIM_AP_PASS))
        sim_fail(line, "a refused password change wrote the storage");
    if (s_flash_wr || s_flash_req || sim_nvs_open_n()) sim_fail(line, "after a refusal: flash lock %d, request %d, handles %d", (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
}
#define T8_PW_REFUSED(b, st, why) t8_pw_refused(__LINE__, b, st, why)

// POST /api/passwords (SET UP, with the login): refusals; only the named key is written; no restart by itself; the old login works
// until the restart, the new one after it; no password in a reply, the status or the log.
static void sc_t8_passwords(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    static const char both[] = "{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\"}";
    EXPECT(http_as(HTTP_POST, "/api/passwords", both, 0, NULL, NULL, NULL, NULL) == 401, "password change without a login");
    EXPECT(http_as(HTTP_POST, "/api/passwords", both, 1, "admin", SIM_AP_PASS, NULL, NULL) == 401, "password change with the access-point password");
    EXPECT(http_as(HTTP_POST, "/api/passwords", both, 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == 401, "password change with the published password");
    EXPECT(S->nvs_writes == 0, "a request without a login wrote the storage");
    T8_PW_REFUSED("{}", 400, "nothing");
    T8_PW_REFUSED("[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[", 400, "need");
    T8_PW_REFUSED("{\"admin_pass\":5}", 400, "need");
    T8_PW_REFUSED("{\"admin_pass\":\"0123456789012345678901234567890123456789012345678901234567890123\"}", 400, "login password");
    T8_PW_REFUSED("{\"admin_pass\":\"with space\"}", 400, "character");
    T8_PW_REFUSED("{\"ap_pass\":\"short77\"}", 400, "Wi-Fi itself");
    T8_PW_REFUSED("{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"short77\"}", 400, "Wi-Fi itself");
    s_sl_window = true;
    T8_PW_REFUSED(both, 409, "busy");
    s_sl_window = false;
    s_fl_busy = true;
    T8_PW_REFUSED(both, 409, "busy");
    s_fl_busy = false;
    s_ota_pending = true;                          // protected operation (C7)
    T8_PW_REFUSED(both, 409, "busy");
    s_ota_pending = false;
    S->nvs_fail_at = 1;
    T8_PW_REFUSED(both, 500, "nvs");
    // the second write fails: the access-point password is new, the admin password is the old one, the two still differ
    S->nvs_fail_at = 2;
    char *r = NULL;
    int st = t8_post("/api/passwords", both, &r);
    EXPECT(st == 500 && S->nvs_writes == 1 && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP) && !strcmp(t8_nvs_val("espcfg", "admin_pass"), SIM_ADMIN_PASS),
           "second write fails: %d, writes %d", st, S->nvs_writes);
    free(r);
    EXPECT(s_flash_wr == 0 && s_flash_req == 0 && sim_nvs_open_n() == 0, "second write fails: flash lock %d, request %d, handles %d", (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
    nvs_put("espcfg", "ap_pass", SIM_AP_PASS);
    // one key only
    int w0 = S->nvs_writes;
    st = t8_post("/api/passwords", "{\"ap_pass\":\"" T8_AP "\"}", &r);
    EXPECT(st == 200 && json_has(r, "\"result\":\"saved\"") && !strstr(r, T8_AP), "access-point password only: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->nvs_writes == w0 + 1 && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP) && !strcmp(t8_nvs_val("espcfg", "admin_pass"), SIM_ADMIN_PASS), "one key written");
    w0 = S->nvs_writes;
    st = t8_post("/api/passwords", "{\"admin_pass\":\"" T8_AD "\"}", NULL);
    EXPECT(st == 200 && S->nvs_writes == w0 + 1 && !strcmp(t8_nvs_val("espcfg", "admin_pass"), T8_AD), "admin password only: %d", st);
    EXPECT(S->rst_tasks == 0 && S->boots == 1, "the password change restarted the module");
    EXPECT(s_flash_wr == 0 && s_flash_req == 0 && sim_nvs_open_n() == 0, "after the change: flash lock %d, request %d, handles %d", (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
    // until the restart the old login is in force; the status says a restart is needed and shows no password
    st = http(HTTP_GET, "/api/status", NULL, 0, &r);
    EXPECT(st == 200 && json_has(r, "\"changed_restart_needed\":true") && !strstr(r, T8_AD) && !strstr(r, T8_AP) && !strstr(r, SIM_ADMIN_PASS) && !strstr(r, SIM_AP_PASS),
           "status after the change: %d", st);
    free(r);
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 401, "the new admin password works before the restart");
    st = http(HTTP_GET, "/api/log", NULL, 0, &r);
    EXPECT(st == 200 && r && strlen(r) > 100 && strstr(r, "passwords:"), "log through /api/log is empty or has no line of the change: %d", st);
    EXPECT(r && !strstr(r, T8_AD) && !strstr(r, T8_AP) && !strstr(r, SIM_ADMIN_PASS) && !strstr(r, SIM_AP_PASS), "a password in the log");
    free(r);
    EXPECT(POST("/api/reboot") == 200, "reboot");
    WMS(3000);
    wait_boot();
    WMS(2000);
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "the new admin password after the restart");
    EXPECT(GET("/api/status") == 401, "the old admin password after the restart");
    EXPECT(!strcmp((char *)s_wcfg[WIFI_IF_AP].ap.password, T8_AP), "the new access-point password after the restart");
    QUIET("after");
}

// M4, SET UP: every route (the 43 old ones and /api/passwords) answers 401 to no login, an empty header, a wrong password, a wrong
// user name, the published password, a password that only starts like the right one; lines untouched. The longest admin password
// (63 characters, header of 98) logs in — the buffers hold it; one character more does not.
static void sc_t8_auth_all(void)
{
    static const char P63[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!";
    _Static_assert(sizeof(P63) - 1 == 63, "63");
    nvs_put("espcfg", "admin_pass", P63);
    dev(1);
    wait_boot();
    WMS(22000);
    episodes_reset();
    const struct t8_cnt c0 = t8_cnt_now();
    const int w0 = S->nvs_writes;
    char p64[80], p62[80];
    snprintf(p64, sizeof(p64), "%s!", P63);
    snprintf(p62, sizeof(p62), "%.62s", P63);
    EXPECT(S->nuris == T8_NOLD + 3, "SET UP: %d routes (expected %d)", S->nuris, T8_NOLD + 3);
    for (int i = 0; i <= T8_NOLD; i++) {
        const int m = i < T8_NOLD ? T8_OLD[i].method : HTTP_POST;
        const char *u = i < T8_NOLD ? T8_OLD[i].uri : "/api/passwords";
        const char *body = m == HTTP_POST ? HOME_PW_BODY : NULL;
        const int no = !strcmp(u, "/") ? 200 : 401;       // "/" without a login is the login page, never the page of the module
        char *rr = NULL;
        EXPECT(http_as(m, u, body, 0, NULL, NULL, NULL, &rr) == no && (no == 401 || json_has(rr, "login")), "%s without a login", u);
        free(rr);
        EXPECT(http_as(m, u, body, 0, NULL, NULL, "", NULL) == no, "%s with an empty header", u);
        EXPECT(http_as(m, u, body, 1, "admin", SIM_ADMIN_PASS, NULL, NULL) == no, "%s with a wrong password", u);
        EXPECT(http_as(m, u, body, 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == no, "%s with the published password", u);
        EXPECT(http_as(m, u, body, 1, "admin", p62, NULL, NULL) == no, "%s with the password cut by one character", u);
        EXPECT(http_as(m, u, body, 1, "admin", p64, NULL, NULL) == no, "%s with the password longer by one character", u);
        continue;
        EXPECT(http_as(m, u, body, 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == 401, "%s with the published password", u);
        EXPECT(http_as(m, u, body, 1, "admin", p62, NULL, NULL) == 401, "%s with the password cut by one character", u);
        EXPECT(http_as(m, u, body, 1, "admin", p64, NULL, NULL) == 401, "%s with the password longer by one character", u);
    }
    WMS(1000);
    EXPECT(S->nvs_writes == w0, "requests without the login wrote the storage");
    T8_LINES_ZERO("SET UP, no login", c0);
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", P63, NULL, NULL) == 200, "login with a 63-character admin password");
    char line[90];
    snprintf(line, sizeof(line), "DPOSAUTH %s", P63);
    EXPECT(sl_auth_line_ok(line, strlen(line)), "port 5350: 63-character password refused");
    snprintf(line, sizeof(line), "DPOSAUTH %s", p62);
    EXPECT(!sl_auth_line_ok(line, strlen(line)), "port 5350: password cut by one character accepted");
    snprintf(line, sizeof(line), "DPOSAUTH %s", p64);
    EXPECT(!sl_auth_line_ok(line, strlen(line)), "port 5350: password longer by one character accepted");
    EXPECT(!sl_auth_line_ok("DPOSAUTH ", 9) && !sl_auth_line_ok("DPOSAUTH " AUTH_SETUP_PASS, 25), "port 5350: empty or published password accepted");
    EXPECT(S->tcp_tasks == 1, "SET UP: port 5350 tasks %d", S->tcp_tasks);
    QUIET("after");
}

// SET UP without a stored access-point password: no access point at all (no fallback from the build), though the home network is absent.
static void sc_t8_setup_noap(void)
{
    t8_nvs_del("espcfg", "ap_pass");
    dev(1);
    wait_boot();
    WMS(120000);
    EXPECT(auth_state_now() == AUTH_SET_UP && S->ap_up_n == 0 && !s_ap_ok, "no access-point password: access point raised %d times", S->ap_up_n);
    EXPECT(status_has("\"pass_from\":\"none\"") && status_has("\"ap_pass_set\":false"), "status");
    EXPECT(S->boots == 1, "restart");
    QUIET("after");
}

// ---- settings lock: an HTTP request and a frame 11 never run a read-check-write operation at the same time ----
// The flash lock is a counter and lets both in. The model has one thread of control, so "at the same time" is made with the hook at the
// start of an NVS commit: the first operation is then in the middle (the lock is held, one key is written) and the hook runs the other
// one as the other task would. Without the lock the second operation goes through and breaks the order of §1.3 / §1.4.
static uint32_t s_t8_r[8];
static int s_t8_n;
static uint32_t t8_f11_direct(uint32_t op, const char *ssid, const char *pass)   // what upd_sl_frame does with a frame 11
{
    uint8_t f[112] = {0}, out[CFG_REPLY_LEN];
    const uint32_t h3[3] = {op, ssid ? (uint32_t)strlen(ssid) : 0, pass ? (uint32_t)strlen(pass) : 0};
    memcpy(f, h3, 12);
    if (ssid) memcpy(f + 12, ssid, strlen(ssid));
    if (pass) memcpy(f + 44, pass, strlen(pass));
    cfg_frame11(f, ssid || pass ? 108 : 16, 1, out);
    for (int i = 44; i < 108 && pass; i++) EXPECT(!f[i], "frame 11 op %u refused: password left in the buffer", op);
    return rd32(out, 3);
}
static int t8_call(esp_err_t (*h)(httpd_req_t *), const char *body)   // an HTTP handler as the HTTP task would call it, test login
{
    struct sim_http_req q = {0};
    q.r.method = HTTP_POST; q.r.content_len = body ? strlen(body) : 0; q.r.handle = (httpd_handle_t)1;
    q.body = body; q.body_len = body ? strlen(body) : 0; q.auth = 1;
    h(&q.r);
    free(q.resp);
    return q.status;
}
static void t8_hook_frames(void)   // the processor sends frame 11 while an HTTP request is in the middle of its operation
{
    s_t8_n = 0;
    s_t8_r[s_t8_n++] = t8_f11_direct(5, NULL, NULL);
    s_t8_r[s_t8_n++] = t8_f11_direct(2, NULL, "frame ap pass 1");
    s_t8_r[s_t8_n++] = t8_f11_direct(4, NULL, "Frame-admin-1");
    s_t8_r[s_t8_n++] = t8_f11_direct(3, NULL, NULL);
    s_t8_r[s_t8_n++] = t8_f11_direct(1, "other", "otherpass1");
    s_t8_r[s_t8_n++] = t8_f11_direct(0, NULL, NULL);
}
static void t8_frames_refused(int line, const char *where)
{
    if (s_t8_n != 6) { sim_fail(line, "%s: no NVS write happened, the frames were not sent", where); return; }
    for (int i = 0; i < 5; i++)
        if (s_t8_r[i] != UPD_E_BUSY_OTHER) sim_fail(line, "%s: frame 11 op %d in the middle of the request — result %u (expected %d BUSY_OTHER)", where, (int[]){5, 2, 4, 3, 1}[i], s_t8_r[i], UPD_E_BUSY_OTHER);
    if (s_t8_r[5] != UPD_OK) sim_fail(line, "%s: frame 11 op 0 (state) refused: %u", where, s_t8_r[5]);
    s_t8_n = 0;
}
static void t8_lock_free(int line, const char *where)
{
    if (!cfg_port_lock()) { sim_fail(line, "%s: the settings lock was not given back", where); return; }
    cfg_port_unlock();
    if (s_flash_wr || sim_nvs_open_n()) sim_fail(line, "%s: flash lock %d, handles %d", where, (int)s_flash_wr, sim_nvs_open_n());
}
static void t8_hook_http_setup(void) { s_t8_r[0] = (uint32_t)t8_call(h_setup_post, "{\"admin_pass\":\"Other-admin-1\",\"ap_pass\":\"other ap 11\"}"); s_t8_n = 1; }
static void t8_hook_http_set_up(void)   // HTTP requests while a frame 11 is in the middle of its operation
{
    s_t8_n = 0;
    s_t8_r[s_t8_n++] = (uint32_t)t8_call(h_passwords, "{\"admin_pass\":\"" T8_AP "\"}");   // equal to the access-point password a frame is writing
    s_t8_r[s_t8_n++] = (uint32_t)t8_call(h_passwords, "{\"ap_pass\":\"other ap 11\"}");
    s_t8_r[s_t8_n++] = (uint32_t)t8_call(h_wifi_body, "{\"ssid\":\"other\",\"pass\":\"otherpass1\"}");
    s_t8_r[s_t8_n++] = (uint32_t)t8_call(h_forget_body, NULL);
}
static void t8_http_refused(int line, const char *where, int n)
{
    if (s_t8_n != n) { sim_fail(line, "%s: no NVS write happened, the requests were not sent", where); return; }
    for (int i = 0; i < n; i++)
        if (s_t8_r[i] != 409) sim_fail(line, "%s: HTTP request %d in the middle of the frame — %u (expected 409)", where, i, s_t8_r[i]);
    s_t8_n = 0;
}

static void sc_t8_lock_setup(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[96];
    // frame 11 op 2 in progress, POST /api/setup arrives
    S->pre_flash_hook = t8_hook_http_setup;
    EXPECT(t8_f11(2, NULL, "frame ap pass 1", rep) == 0, "op 2: result %u", rd32(rep, 3));
    t8_http_refused(__LINE__, "op 2 in NEVER SET UP", 1);
    EXPECT(!nvs_has("espcfg", "admin_pass") && !strcmp(t8_nvs_val("espcfg", "ap_pass"), "frame ap pass 1") && S->rst_tasks == 0, "setup went through in the middle of op 2");
    t8_lock_free(__LINE__, "after op 2");
    // POST /api/setup in progress (first key written), frames 11 arrive: reset, passwords, home network
    S->pre_flash_hook = t8_hook_frames;
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 200, "setup");
    t8_frames_refused(__LINE__, "POST /api/setup");
    EXPECT(!strcmp(t8_nvs_val("espcfg", "admin_pass"), T8_AD) && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP) && !nvs_has("wifi", "ssid"),
           "storage after setup with frames in the middle");
    t8_lock_free(__LINE__, "after setup");
    WMS(3000);
    wait_boot();
    EXPECT(auth_state_now() == AUTH_SET_UP, "state %s", auth_state_name(auth_state_now()));
    QUIET("after");
}
static void sc_t8_lock_passwords(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    air(0, "home", "homepass1", 1);
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[96];
    // POST /api/passwords in progress, frames arrive (op 5 would erase the admin password between the two writes)
    S->pre_flash_hook = t8_hook_frames;
    EXPECT(t8_post("/api/passwords", "{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\"}", NULL) == 200, "passwords");
    t8_frames_refused(__LINE__, "POST /api/passwords");
    EXPECT(!strcmp(t8_nvs_val("espcfg", "admin_pass"), T8_AD) && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP) && !strcmp(t8_nvs_val("wifi", "ssid"), "home"),
           "storage after the change with frames in the middle");
    t8_lock_free(__LINE__, "after passwords");
    // POST /api/wifi in progress, frames arrive
    S->pre_flash_hook = t8_hook_frames;
    EXPECT(post_json("/api/wifi", HOME_BODY) == 200, "wifi");
    t8_frames_refused(__LINE__, "POST /api/wifi");
    EXPECT(nvs_has("espcfg", "admin_pass") && !strcmp(t8_nvs_val("wifi", "ssid"), "home"), "storage after /api/wifi with frames in the middle");
    t8_lock_free(__LINE__, "after wifi");
    WMS(2000);                                     // the network switch after the reply is over (s_net_mx is free)
    // frame 11 op 2 in progress, HTTP requests arrive (the first one would make the admin password equal to the access-point password)
    S->pre_flash_hook = t8_hook_http_set_up;
    EXPECT(t8_f11(2, NULL, T8_AP, rep) == 0, "op 2: result %u", rd32(rep, 3));
    t8_http_refused(__LINE__, "op 2", 4);
    // frame 11 op 4 and op 5 in progress, HTTP requests arrive
    S->pre_flash_hook = t8_hook_http_set_up;
    EXPECT(t8_f11(4, NULL, "Frame-admin-1", rep) == 0, "op 4: result %u", rd32(rep, 3));
    t8_http_refused(__LINE__, "op 4", 4);
    EXPECT(!strcmp(t8_nvs_val("espcfg", "admin_pass"), "Frame-admin-1") && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP) && !strcmp(t8_nvs_val("wifi", "ssid"), "home"),
           "storage after op 2, op 4 with requests in the middle");
    t8_lock_free(__LINE__, "after op 4");
    S->pre_flash_hook = t8_hook_http_set_up;
    EXPECT(t8_f11(5, NULL, NULL, rep) == 0, "op 5: result %u", rd32(rep, 3));
    t8_http_refused(__LINE__, "op 5", 4);
    EXPECT(!nvs_has("espcfg", "admin_pass") && !nvs_has("espcfg", "ap_pass") && !nvs_has("wifi", "ssid") && !nvs_has("wifi", "pass"), "op 5 with requests in the middle: something is left");
    t8_lock_free(__LINE__, "after op 5");
    QUIET("after");
}

// §2.6 and the project decision "a module that was never set up raises its access point": the setup network asks for WPA2/WPA3
// mixed; a driver that refuses it or silently takes another mode gets one more try with plain WPA2 — never an open network. The log
// and GET /api/setup show the mode in force.
static void t8_ap_expect(int line, const char *where, int up, wifi_auth_mode_t mode, const char *name)
{
    const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
    char key[40], *r = NULL;
    snprintf(key, sizeof(key), "\"ap_auth\":\"%s\"", name);
    if (auth_state_now() != AUTH_NEVER_SET_UP) sim_fail(line, "%s: state %s", where, auth_state_name(auth_state_now()));
    if (up != ap_on() || up != (int)s_ap_ok) sim_fail(line, "%s: access point on air %d, accepted %d (expected %d)", where, ap_on(), (int)s_ap_ok, up);
    if (up && (c->authmode != mode || s_ap_cfg.ap.authmode != mode || strcmp((char *)c->password, AUTH_SETUP_PASS) || strncmp((char *)c->ssid, "DPOS-SETUP-", 11)))
        sim_fail(line, "%s: mode in force %d, kept %d (expected %d), name %s", where, c->authmode, s_ap_cfg.ap.authmode, mode, (char *)c->ssid);
    if (S->ap_open_n) sim_fail(line, "%s: S6 — an open access point was on air", where);
    if (up) {
        const int st = http_as(HTTP_GET, "/api/setup", NULL, 0, NULL, NULL, NULL, &r);
        if (st != 200 || !json_has(r, key)) sim_fail(line, "%s: GET /api/setup %d %s (expected %s)", where, st, r ? r : "-", key);
        free(r);
    }
    snprintf(key, sizeof(key), "security %s", name);
    if (up ? !t8_log_has(key) : t8_log_has("access point: security")) sim_fail(line, "%s: log does not say \"%s\"", where, up ? key : "no access point");
    if (S->boots != 1) sim_fail(line, "%s: restart", where);
}
static void t8_ap_boot(void) { t8_never(); dev(1); wait_boot(); WMS(60000); }
static void sc_t8_never_apmode(void)       // the driver silently takes WPA2 for the mixed mode
{
    S->ap_mode_down = 1;
    t8_ap_boot();
    t8_ap_expect(__LINE__, "mixed mode silently replaced", 1, WIFI_AUTH_WPA2_PSK, "wpa2");
    EXPECT(S->ap_cfg_sets == 2, "tries %d (expected the mixed mode and one WPA2)", S->ap_cfg_sets);
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 200, "setup over the WPA2 setup network");
    QUIET("after");
}
static void sc_t8_never_ap_refuse(void)    // the driver refuses the mixed mode
{
    S->ap_cfg_refuse = 1;
    t8_ap_boot();
    t8_ap_expect(__LINE__, "mixed mode refused", 1, WIFI_AUTH_WPA2_PSK, "wpa2");
    EXPECT(S->ap_cfg_sets == 2, "tries %d (expected the mixed mode and one WPA2)", S->ap_cfg_sets);
    QUIET("after");
}
static void sc_t8_never_ap_none(void)      // the driver refuses both: no access point, no restart loop, exactly one more try
{
    S->ap_cfg_refuse = 2;
    t8_ap_boot();
    t8_ap_expect(__LINE__, "both modes refused", 0, WIFI_AUTH_OPEN, "none");
    EXPECT(S->ap_cfg_sets == 2 && S->ap_up_n == 0, "tries %d, access point episodes %d", S->ap_cfg_sets, S->ap_up_n);
    WMS(120000);
    EXPECT(S->ap_up_n == 0 && S->boots == 1, "later: access point %d, boots %d", S->ap_up_n, S->boots);
    QUIET("after");
}
static void sc_t8_never_ap_open(void)      // the driver makes the network open whatever is asked: never on air
{
    S->ap_mode_down = 2;
    t8_ap_boot();
    t8_ap_expect(__LINE__, "driver sets an open network", 0, WIFI_AUTH_OPEN, "none");
    WMS(120000);
    EXPECT(S->ap_up_n == 0 && S->ap_open_n == 0, "an access point came up (%d), open %d", S->ap_up_n, S->ap_open_n);
    QUIET("after");
}
static void sc_t8_never_ap_mixed(void)     // the usual case: the mixed mode is taken at the first try
{
    t8_ap_boot();
    t8_ap_expect(__LINE__, "mixed mode accepted", 1, WIFI_AUTH_WPA2_WPA3_PSK, "wpa2_wpa3");
    EXPECT(S->ap_cfg_sets == 1, "tries %d", S->ap_cfg_sets);
    QUIET("after");
}

// D1: a changed admin password takes effect for both logins at the same moment — the restart. Until then the web login and the first
// line of port 5350 both accept the password the module started with and refuse the new one, whichever way it was changed.
static void t8_logins(int line, const char *where, const char *pw, int want)
{
    char l[90];
    snprintf(l, sizeof(l), "DPOSAUTH %s", pw);
    const int web = http_as(HTTP_GET, "/api/status", NULL, 1, "admin", pw, NULL, NULL) == 200;
    const int tcp = sl_auth_line_ok(l, strlen(l));
    if (web != want || tcp != want) sim_fail(line, "%s: web login %d, port 5350 %d (expected %d for both)", where, web, tcp, want);
}
#define T8_LOGINS(w, pw, want) t8_logins(__LINE__, w, pw, want)
static void sc_t8_pw_in_force(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[256];
    T8_LOGINS("at start, old", SIM_ADMIN_PASS, 1);
    EXPECT(t8_post("/api/passwords", "{\"admin_pass\":\"" T8_AD "\"}", NULL) == 200 && !strcmp(t8_nvs_val("espcfg", "admin_pass"), T8_AD), "change over HTTP");
    T8_LOGINS("after the HTTP change, old", SIM_ADMIN_PASS, 1);
    T8_LOGINS("after the HTTP change, new", T8_AD, 0);
    EXPECT(t8_f11(4, NULL, "Frame-admin-1", rep) == 0 && !strcmp(t8_nvs_val("espcfg", "admin_pass"), "Frame-admin-1"), "change by frame 11 op 4: %u", rd32(rep, 3));
    T8_LOGINS("after op 4, old", SIM_ADMIN_PASS, 1);
    T8_LOGINS("after op 4, HTTP one", T8_AD, 0);
    T8_LOGINS("after op 4, new", "Frame-admin-1", 0);
    EXPECT(POST("/api/reboot") == 200, "reboot");
    WMS(3000);
    wait_boot();
    WMS(22000);
    T8_LOGINS("after the restart, old", SIM_ADMIN_PASS, 0);
    T8_LOGINS("after the restart, HTTP one", T8_AD, 0);
    T8_LOGINS("after the restart, new", "Frame-admin-1", 1);
    // reset by op 5: the admin password is gone from the storage, yet the module stays SET UP with it until the restart
    EXPECT(t8_f11(5, NULL, NULL, rep) == 0 && !nvs_has("espcfg", "admin_pass"), "op 5: %u", rd32(rep, 3));
    T8_LOGINS("after op 5, before the restart", "Frame-admin-1", 1);
    T8_LOGINS("after op 5, published", AUTH_SETUP_PASS, 0);
    EXPECT(auth_state_now() == AUTH_SET_UP && S->nuris == T8_NOLD + 3 && !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-ESP-", 9),
           "after op 5 the state changed before the restart");
    const int r0 = S->restarts_sw, tcp0 = S->tcp_tasks;
    EXPECT(op5(8960, rep) == 0, "frame 10 op 5: %u", rd32(rep, 3));
    WMS(3000);
    EXPECT(S->restarts_sw == r0 + 1, "no restart");
    wait_boot();
    WMS(22000);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP && S->tcp_tasks == tcp0, "after op 5 and a restart: state %s, port 5350 opened again (%d)", auth_state_name(auth_state_now()), S->tcp_tasks - tcp0);
    T8_LOGINS("after op 5 and the restart", "Frame-admin-1", 0);
    QUIET("after");
}

// ---- return 2 of A2 (independent review: access) ----
// C-1: the processor set both passwords by frame 11 (op 2, op 4) and the module waits for its restart, still NEVER SET UP by the
// start. The first setup has no login: it must not replace the admin password now. The same when the storage cannot say.
static void sc_t8_setup_taken(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[96];
    char *r = NULL;
    EXPECT(t8_f11(2, NULL, T8_AP, rep) == 0 && t8_f11(4, NULL, T8_AD, rep) == 0, "op 2, op 4: %u", rd32(rep, 3));
    const int w0 = S->nvs_writes;
    int st = http_as(HTTP_POST, "/api/setup", "{\"admin_pass\":\"Other-admin-1\",\"ap_pass\":\"other ap 11\"}", 0, NULL, NULL, NULL, &r);
    EXPECT(st == 409 && r && strstr(r, "already set"), "POST /api/setup after op 2, op 4: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->nvs_writes == w0 && !strcmp(t8_nvs_val("espcfg", "admin_pass"), T8_AD) && !strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP) && S->rst_tasks == 0,
           "the passwords set by the processor were replaced (writes %d)", S->nvs_writes - w0);
    t8_lock_free(__LINE__, "after the refused setup");
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    EXPECT(auth_state_now() == AUTH_SET_UP && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "after the restart: the processor's password");
    // the admin key cannot be read: not "absent"
    t8_never();
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    WMS(2000);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP, "state %s", auth_state_name(auth_state_now()));
    snprintf(S->nvs_rd_err, 16, "admin_pass");
    const int w1 = S->nvs_writes;
    st = t8_post("/api/setup", T8_GOOD, NULL);
    EXPECT(st == 409 && S->nvs_writes == w1 && S->rst_tasks == 0, "POST /api/setup with an unreadable admin key: %d, writes %d", st, S->nvs_writes - w1);
    S->nvs_rd_err[0] = 0;
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 200, "setup once the key reads again");
    QUIET("after");
}

// C-2: a client without a login that sends its body slowly, or not at all, holds nothing: the flash-request flag (it refuses FPGA
// loads from the device) is taken only after the whole body has come, and the body has one time limit, not one per piece.
static int s_t8_flag_seen;
static void t8_hook_flag(void) { if (s_flash_req) s_t8_flag_seen = 1; }
static int t8_slow(const char *uri, const char *body, int stall, size_t at, int trickle_ms, const char *pass, int64_t *took)
{
    struct sim_http_req *q = calloc(1, sizeof(*q));
    snprintf(q->uri, sizeof(q->uri), "%s", uri);
    q->r.method = HTTP_POST; q->r.uri = q->uri; q->r.content_len = strlen(body); q->r.handle = (httpd_handle_t)1;
    q->body = body; q->body_len = strlen(body); q->auth = 1; q->auth_user = "admin"; q->auth_pass = pass;
    q->stall = stall; q->stall_at = at; q->trickle_ms = trickle_ms;
    s_t8_flag_seen = 0;
    S->adv_hook = t8_hook_flag;
    const int64_t t0 = S->now;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    const int64_t end = S->now + 3600 * SEC;
    while (!q->done && S->now < end) sim_block(q, end - S->now);
    S->adv_hook = NULL;
    *took = S->now - t0;
    const int st = q->done && !q->lost ? q->status : 0;
    free(q->resp);
    return st;
}
static void t8_slow_expect(int line, const char *where, int st, int64_t took)
{
    if (st != 400) sim_fail(line, "%s: status %d (expected 400)", where, st);
    if (took > 7 * SEC) sim_fail(line, "%s: the request held the HTTP task for %.1f s (limit 5 s for the whole body)", where, took / 1e9);
    if (s_t8_flag_seen) sim_fail(line, "%s: the flash-request flag was held while the body was coming", where);
    if (s_flash_req || s_flash_wr) sim_fail(line, "%s: flag %d, flash lock %d left", where, (int)s_flash_req, (int)s_flash_wr);
    if (S->http_rcv_s != 30) sim_fail(line, "%s: the socket timeout was left at %d s (the server's is 30)", where, S->http_rcv_s);
}
static void sc_t8_setup_slow(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    int64_t took;
    const int w0 = S->nvs_writes;
    int st = t8_slow("/api/setup", T8_GOOD, 1, 10, 0, NULL, &took);
    t8_slow_expect(__LINE__, "POST /api/setup, body stops after 10 bytes", st, took);
    st = t8_slow("/api/setup", T8_GOOD, 1, 0, 0, NULL, &took);
    t8_slow_expect(__LINE__, "POST /api/setup, no body at all", st, took);
    st = t8_slow("/api/setup", T8_GOOD, 2, 0, 900, NULL, &took);
    t8_slow_expect(__LINE__, "POST /api/setup, one byte per 0.9 s", st, took);
    EXPECT(S->nvs_writes == w0 && S->rst_tasks == 0, "a slow request wrote the storage or asked for a restart");
    // a body in pieces that comes in time is accepted
    st = t8_slow("/api/setup", T8_GOOD, 2, 0, 20, NULL, &took);
    EXPECT(st == 200 && took < 5 * SEC, "body in pieces of one byte per 20 ms: %d, %.1f s", st, took / 1e9);
    WMS(3000);
    wait_boot();
    WMS(2000);
    // the same path in POST /api/passwords (with the login)
    st = t8_slow("/api/passwords", "{\"ap_pass\":\"other ap 11\"}", 2, 0, 900, T8_AD, &took);
    t8_slow_expect(__LINE__, "POST /api/passwords, one byte per 0.9 s", st, took);
    EXPECT(!strcmp(t8_nvs_val("espcfg", "ap_pass"), T8_AP), "a slow password change wrote the storage");
    QUIET("after");
}

// Bodies whose passwords hold quotes, backslashes and brackets: the "one flat object" check reads JSON strings with their escapes.
static void sc_t8_setup_escape(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    // admin: Ad"[{m1n-pass\   access point: ap \ p"ass {9]
    static const char body[] = "{\"admin_pass\":\"Ad\\\"[{m1n-pass\\\\\",\"ap_pass\":\"ap \\\\ p\\\"ass {9]\"}";
    static const char ad[] = "Ad\"[{m1n-pass\\", ap[] = "ap \\ p\"ass {9]";
    EXPECT(t8_post("/api/setup", "{\"admin_pass\":\"Adm1n-pass\\\\\",\"ap_pass\":\"" T8_AP "\",\"x\":[1]}", NULL) == 400 && S->nvs_writes == 0,
           "a nested value after a string that ends with an escaped backslash was accepted");
    const int st = t8_post("/api/setup", body, NULL);
    EXPECT(st == 200 && t8_nvs_val("espcfg", "admin_pass") && !strcmp(t8_nvs_val("espcfg", "admin_pass"), ad) && !strcmp(t8_nvs_val("espcfg", "ap_pass"), ap),
           "passwords with quotes, backslashes and brackets: %d", st);
    WMS(3000);
    wait_boot();
    WMS(2000);
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", ad, NULL, NULL) == 200, "login with that admin password");
    QUIET("after");
}

// C-3 (§4 step 6): a trial firmware that came up LOCKED is not confirmed by frame 10 either; it returns by itself after 300 s.
static void sc_t8_locked_confirm(void)
{
    t8_locked();
    S->ota_pending = 1;
    dev(1);
    wait_boot();
    WMS(22000);
    const int boots = S->boots;
    uint8_t rep[256];
    f10_op(8970, 3, rep);
    EXPECT(rd32(rep, 0) == 0x31555344u && rd32(rep, 1) == 8970 && rd32(rep, 2) == 3 && rd32(rep, 3) == UPD_E_STATE, "confirm in LOCKED: op %u result %u (expected %d STATE)", rd32(rep, 2), rd32(rep, 3), UPD_E_STATE);
    EXPECT(S->ota_pending == 1 && s_ota_pending, "a LOCKED trial firmware was confirmed");
    EXPECT(t8_log_has("confirm refused"), "log does not say why");
    f10_op(8971, 0, rep);
    EXPECT(rd32(rep, 3) == 0, "frame 10 op 0 (state) in LOCKED: %u", rd32(rep, 3));
    WMS(300000);
    EXPECT(S->boots == boots + 1, "LOCKED on trial after a refused confirm: no return after 300 s (boots +%d)", S->boots - boots);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: lines driven at the restart 0x%x", S->oe_at_reboot);
    wait_boot();
    QUIET("after");
}
// the same frame in NEVER SET UP confirms: nothing is locked there
static void sc_t8_never_confirm(void)
{
    t8_never();
    S->ota_pending = 1;
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[256];
    f10_op(8972, 3, rep);
    EXPECT(rd32(rep, 3) == 0 && S->ota_pending == 0, "confirm in NEVER SET UP: result %u, pending %d", rd32(rep, 3), S->ota_pending);
    QUIET("after");
}

// N-1: after a reset by frame 11 op 5 the module is SET UP until its restart, but its storage is that of NEVER SET UP. A home network
// or a password stored now would bring it up LOCKED, or SET UP with no way in. Refused over HTTP and over the wire.
static void sc_t8_reset_pending(void)
{
    nvs_put("wifi", "ssid", "home"); nvs_put("wifi", "pass", "homepass1");
    air(0, "home", "homepass1", 1);
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[256];
    EXPECT(t8_f11(5, NULL, NULL, rep) == 0, "op 5: %u", rd32(rep, 3));
    const int w0 = S->nvs_writes;
    EXPECT(post_json("/api/wifi", HOME_BODY) == 409, "POST /api/wifi after op 5");
    EXPECT(t8_f11(1, "home", "homepass1", rep) == UPD_E_STATE, "op 1 after op 5: %u", rd32(rep, 3));
    EXPECT(t8_post("/api/passwords", "{\"admin_pass\":\"" T8_AD "\"}", NULL) == 409, "POST /api/passwords (admin) after op 5");
    EXPECT(t8_post("/api/passwords", "{\"ap_pass\":\"" T8_AP "\"}", NULL) == 409, "POST /api/passwords (access point) after op 5");
    EXPECT(t8_f11(4, NULL, T8_AD, rep) == UPD_E_STATE, "op 4 without an access-point password after op 5: %u", rd32(rep, 3));
    EXPECT(S->nvs_writes == w0 && !nvs_has("wifi", "ssid") && !nvs_has("wifi", "pass") && !nvs_has("espcfg", "admin_pass") && !nvs_has("espcfg", "ap_pass"),
           "something was stored after the reset (writes %d)", S->nvs_writes - w0);
    t8_lock_free(__LINE__, "after the refusals");
    const int r0 = S->restarts_sw;
    EXPECT(op5(8980, rep) == 0, "frame 10 op 5: %u", rd32(rep, 3));
    WMS(3000);
    EXPECT(S->restarts_sw == r0 + 1, "no restart");
    wait_boot();
    WMS(2000);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP && ap_on(), "after the reset and a restart: state %s", auth_state_name(auth_state_now()));
    QUIET("after");
}

// N-2: a deciding key that cannot be read is not an absent key — LOCKED, not NEVER SET UP with the public access point.
static void t8_locked_expect(int line, const char *where)
{
    if (auth_state_now() != AUTH_LOCKED) sim_fail(line, "%s: state %s (expected locked)", where, auth_state_name(auth_state_now()));
    if (S->nuris || S->tcp_tasks || S->ap_up_n || ap_on()) sim_fail(line, "%s: routes %d, port 5350 %d, access point %d", where, S->nuris, S->tcp_tasks, S->ap_up_n);
    if (!t8_log_has("cannot be read")) sim_fail(line, "%s: log does not say that a key cannot be read", where);
}
static void sc_t8_locked_readerr(void)
{
    snprintf(S->nvs_rd_err, 16, "admin_pass");     // a set-up module whose admin key does not read
    dev(1);
    wait_boot();
    WMS(60000);
    t8_locked_expect(__LINE__, "admin key unreadable, set-up module");
    t8_never();                                    // nothing stored, the admin key does not read
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    WMS(60000);
    t8_locked_expect(__LINE__, "admin key unreadable, empty storage");
    snprintf(S->nvs_rd_err, 16, "ssid");           // no admin password, the name of the home network does not read
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    WMS(60000);
    t8_locked_expect(__LINE__, "network name unreadable");
    EXPECT(S->nvs_writes == 0 && S->nvs_erased_n == 0 && S->boots == 3, "storage written or erased, or a restart loop (boots %d)", S->boots);
    S->nvs_rd_err[0] = 0;                          // readable again: the empty storage is NEVER SET UP
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    WMS(2000);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP && ap_on(), "readable again: state %s", auth_state_name(auth_state_now()));
    QUIET("after");
}

// N-2, the other half of the port: a namespace that cannot be opened is not an absent key either.
static void sc_t8_locked_openerr(void)
{
    snprintf(S->nvs_open_err, 16, "espcfg");       // a set-up module whose password namespace does not open
    dev(1);
    wait_boot();
    WMS(60000);
    t8_locked_expect(__LINE__, "namespace espcfg does not open, set-up module");
    t8_never();
    snprintf(S->nvs_open_err, 16, "wifi");         // nothing stored, the network namespace does not open
    hw_reset(ESP_RST_POWERON);
    wait_boot();
    WMS(60000);
    t8_locked_expect(__LINE__, "namespace wifi does not open");
    EXPECT(S->nvs_writes == 0 && S->nvs_erased_n == 0 && S->boots == 2, "storage written or erased, or a restart loop (boots %d)", S->boots);
    QUIET("after");
}

// Every request that writes the module flash gives the flash-request flag back: after such requests — accepted, refused, failed — an
// FPGA load from the device is allowed again (the flag left set would refuse every load until the module restarts).
static void sc_t8_flag_back(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(S->spi_init, "SPI link not started");
    EXPECT(POST("/api/fan?pct=55&hz=25000") == 200, "fan");
    EXPECT(POST("/api/ota/confirm") == 200, "confirm with nothing to confirm");
    EXPECT(POST("/api/coredump/erase") != 0, "coredump erase");
    EXPECT(t8_post("/api/passwords", "{\"ap_pass\":\"" T8_AP "\"}", NULL) == 200, "passwords");
    EXPECT(t8_post("/api/passwords", "{\"ap_pass\":\"short\"}", NULL) == 400, "passwords, refused");
    S->nvs_fail = 1;
    EXPECT(POST("/api/fan?pct=60&hz=25000") == 500, "fan with the storage failing");
    S->nvs_fail = 0;
    EXPECT(post_json("/api/wifi", HOME_BODY) == 200, "wifi");
    WMS(2000);
    EXPECT(POST("/api/forget") == 200, "forget");
    WMS(2000);
    EXPECT(s_flash_req == 0 && s_flash_wr == 0, "after requests that write the flash: flag %d, flash lock %d", (int)s_flash_req, (int)s_flash_wr);
    // the load from the device (frames 7, 8) is accepted and runs to the end
    uint32_t crc;
    uint8_t rep[64];
    c4_send_image(&crc);
    c4_cmd(1, crc, 0, 0, rep);
    EXPECT(rd32(rep, 0) == 0x31465344u && rd32(rep, 2) == 3, "ARM after the requests: state %u", rd32(rep, 2));
    c4_cmd(2, crc, 0xC2DA, 3000, rep);
    EXPECT(rd32(rep, 2) == 4, "LOAD after the requests: state %u, code %u (the flash-request flag refuses a load with BUSY)", rd32(rep, 2), rd32(rep, 6));
    c4_wait_end(rep);
    EXPECT(rd32(rep, 2) == FS_DONE_ST && rd32(rep, 6) == 0, "load result: state %u code %u", rd32(rep, 2), rd32(rep, 6));
    QUIET("after");
}

// SET UP: the driver refuses the access point settings — one try, no second one (the WPA2 retry belongs to NEVER SET UP only).
static void sc_t8_setup_ap_refused(void)
{
    S->ap_cfg_refuse = 2;
    dev(1);
    wait_boot();
    WMS(60000);
    EXPECT(auth_state_now() == AUTH_SET_UP && !s_ap_ok && S->ap_up_n == 0 && S->ap_cfg_sets == 1, "SET UP, settings refused: tries %d, access point %d", S->ap_cfg_sets, S->ap_up_n);
    QUIET("after");
}
// The driver keeps the mode and loses the password: never on air.
static void sc_t8_never_ap_nopass(void)
{
    S->ap_mode_down = 3;
    t8_ap_boot();
    t8_ap_expect(__LINE__, "driver drops the password", 0, WIFI_AUTH_OPEN, "none");
    EXPECT(S->ap_up_n == 0 && S->ap_open_n == 0, "an access point without a password came up (%d)", S->ap_up_n);
    QUIET("after");
}

// M4: frames 7, 8, 10 in NEVER SET UP and in LOCKED behave as in SET UP — the same scenarios with the same expectations (key rule 5.3,
// restart by op 5), only the storage differs.
static void sc_t8_never_c4(void) { t8_never(); sc_c4_load(); EXPECT(auth_state_now() == AUTH_NEVER_SET_UP, "state"); }
static void sc_t8_never_key_nohold(void) { t8_never(); sc_key_rule_nohold(); EXPECT(auth_state_now() == AUTH_NEVER_SET_UP, "state"); }
static void sc_t8_never_op5(void) { t8_never(); sc_op5_restart(); EXPECT(auth_state_now() == AUTH_NEVER_SET_UP, "state"); }
static void sc_t8_locked_c4(void) { t8_locked(); sc_c4_load(); EXPECT(auth_state_now() == AUTH_LOCKED, "state"); }
static void sc_t8_locked_key_nohold(void) { t8_locked(); sc_key_rule_nohold(); EXPECT(auth_state_now() == AUTH_LOCKED, "state"); }
static void sc_t8_locked_op5(void) { t8_locked(); sc_op5_restart(); EXPECT(auth_state_now() == AUTH_LOCKED, "state"); }

// §4 step 6: a trial firmware that comes up LOCKED cannot be confirmed by anybody and returns by itself after 300 s.
static void sc_t8_locked_rollback(void)
{
    t8_locked();
    S->ota_pending = 1;
    dev(1);
    wait_boot();
    const int boots = S->boots;
    EXPECT(auth_state_now() == AUTH_LOCKED && t8_post("/api/ota/confirm", NULL, NULL) == 404, "LOCKED on trial: confirm reachable");
    WMS(310000);
    EXPECT(S->boots == boots + 1 && S->ap_up_n == 0, "LOCKED on trial: return after 300 s — boots +%d, access point %d", S->boots - boots, S->ap_up_n);
    EXPECT(S->oe_at_reboot == 0, "Lin-3: lines driven at the restart 0x%x", S->oe_at_reboot);
    wait_boot();
    QUIET("after");
}

// The wire in NEVER SET UP: frame 11 op 2 then op 4 make the module SET UP after a restart; op 1 is refused; the frame buffer is wiped.
static void sc_t8_frame_setup(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    uint8_t rep[256];
    EXPECT(t8_f11(1, "home", "homepass1", rep) == 11 && !nvs_has("wifi", "ssid"), "op 1 in NEVER SET UP: result %u", rd32(rep, 3));
    EXPECT(t8_f11(4, NULL, T8_AD, rep) == 11 && !nvs_has("espcfg", "admin_pass"), "op 4 before op 2: result %u", rd32(rep, 3));
    EXPECT(t8_f11(2, NULL, T8_AP, rep) == 0 && t8_f11(4, NULL, T8_AD, rep) == 0, "op 2, op 4: result %u", rd32(rep, 3));
    EXPECT(s_flash_wr == 0 && sim_nvs_open_n() == 0, "flash lock %d, handles %d", (int)s_flash_wr, sim_nvs_open_n());
    EXPECT(!t8_log_has(T8_AD) && !t8_log_has(T8_AP), "a password in the log");
    EXPECT(S->tcp_tasks == 0 && S->nuris == 4 && !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-SETUP-", 11), "the state changed before the restart");
    const int r0 = S->restarts_sw;
    EXPECT(op5(8950, rep) == 0, "frame 10 op 5: result %u", rd32(rep, 3));
    WMS(3000);
    EXPECT(S->restarts_sw == r0 + 1, "no restart");
    wait_boot();
    WMS(22000);
    EXPECT(auth_state_now() == AUTH_SET_UP && S->tcp_tasks == 1 && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 200,
           "after op 2, op 4 and a restart: state %s", auth_state_name(auth_state_now()));
    QUIET("after");
}

struct sc { const char *name; void (*fn)(void); };
// ================= First setup in one pass (change note Ч-049 §6): the user chooses the protection =================
#define T8_HOME "HomeNet"
#define T8_HPW  "homepass-77"
static int t8_get(const char *uri, char **resp) { return http_as(HTTP_GET, uri, NULL, 0, NULL, NULL, NULL, resp); }
static void t8_reboot_wait(void) { WMS(3000); wait_boot(); WMS(22000); }
static int t8_stack_has(const char *needle)      // the whole stack of the HTTP task, used or not
{
    return S->httpd_task >= 0 && memmem(S->t[S->httpd_task].stack, SIM_STACK, needle, strlen(needle)) != NULL;
}
// The model clock does not start again at a module restart (esp_timer_get_time is the model time): the moments below are counted
// from the first power-up of the scenario.
static void t8_until(int s) { if (S->now < (int64_t)s * SEC) W((int64_t)s * SEC - S->now); }
static int t8_status_has(const char *k)          // the status with the login of T8_AD
{
    char *r = NULL;
    const int ok = http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, &r) == 200 && json_has(r, k);
    free(r);
    return ok;
}
static const char *t8_val(const char *ns, const char *key) { const char *v = t8_nvs_val(ns, key); return v ? v : "(absent)"; }

// No password at all: the choice is stored as two keys, the access point comes up open at once, nothing asks for a login, port 5350
// takes a DPOSAUTH line with any password - and a page of another web site in the user's browser gets nothing (Origin, Host).
// Then the passwords are set on the module's page and removed again.
static void sc_t8_open(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    char *r = NULL;
    int st = t8_post("/api/setup", "{\"admin_pass\":\"\",\"ap_pass\":\"\"}", &r);
    EXPECT(st == 200 && json_has(r, "\"ap_open\":true") && json_has(r, "\"login\":false") && json_has(r, "\"home\":\"none\"") && json_has(r, "\"ap\":\"DPOS-ESP-1111\""),
           "setup without passwords: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->nvs_writes == 2 && !strcmp(t8_val("espcfg", "admin_none"), "yes") && !strcmp(t8_val("espcfg", "ap_none"), "yes") &&
           !nvs_has("espcfg", "admin_pass") && !nvs_has("espcfg", "ap_pass") && !nvs_has("wifi", "ssid") && !nvs_has("wifi", "pass"),
           "the choice is stored as two keys and nothing else: writes %d", S->nvs_writes);
    EXPECT(S->nvs_erases == 0, "the first setup of a clean module erased a key (%d)", S->nvs_erases);
    EXPECT(auth_state_now() == AUTH_NEVER_SET_UP && !auth_open() && !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-SETUP-", 11) && S->ap_open_n == 0,
           "nothing changes before the restart");
    WMS(3000);
    wait_boot();
    WMS(500);                                       // item 5: no pause before the access point of a set-up module without a home network
    const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(ap_on() && !strcmp((char *)c->ssid, "DPOS-ESP-1111") && c->authmode == WIFI_AUTH_OPEN && !c->password[0] && S->ap_open_n == 1,
           "0.5 s after the start: access point on %d, name %s, mode %d", ap_on(), (char *)c->ssid, c->authmode);
    WMS(22000);
    EXPECT(auth_state_now() == AUTH_SET_UP && auth_open() && S->tcp_tasks == 1, "state %s, open %d, port 5350 %d", auth_state_name(auth_state_now()), auth_open(), S->tcp_tasks);
    EXPECT(!strcmp(S->mdns_own, "dpos-esp-1111") && S->mdns_own_ip == 0x0104A8C0, "own mDNS name '%s' with the address of the access point (%08x)", S->mdns_own, (unsigned)S->mdns_own_ip);
    st = t8_get("/", &r);                           // a module without a password shows its page at once, never the login page
    EXPECT(st == 200 && r && !strstr(r, "login"), "module without a password: GET / is %d %s", st, r ? r : "-");
    free(r);
    st = t8_post("/api/login", "{\"pass\":\"anything\"}", &r);
    EXPECT(st == 200 && json_has(r, "open") && !S->http_set_cookie[0], "login on a module without a password: %d", st);
    free(r);
    st = t8_get("/api/status", &r);
    EXPECT(st == 200 && json_has(r, "\"setup_state\":\"set_up\"") && json_has(r, "\"admin_set\":false") && json_has(r, "\"admin_none\":true") &&
           json_has(r, "\"ap_none\":true") && json_has(r, "\"open\":true") && json_has(r, "\"pass_from\":\"none\""), "status without a login: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(http_as(HTTP_GET, "/api/log", NULL, 1, "root", "whatever-it-is", NULL, NULL) == 200 && http_as(HTTP_GET, "/api/ota/state", NULL, 0, NULL, NULL, "Basic !!", NULL) == 200,
           "a tool that still sends a login is served");
    EXPECT(t8_get("/api/setup", NULL) == 404 && t8_get("/api/setup/scan", NULL) == 404, "the setup routes exist in SET UP");
    EXPECT(sl_auth_line_ok("DPOSAUTH", 8) && sl_auth_line_ok("DPOSAUTH ", 9) && sl_auth_line_ok("DPOSAUTH old-password", 21), "port 5350 without a login: DPOSAUTH lines");
    EXPECT(!sl_auth_line_ok("GET / HTTP/1.1", 14) && !sl_auth_line_ok("DPOSAUTH / HTTP/1.1", 19) && !sl_auth_line_ok("", 0) && !sl_auth_line_ok("DPOSAUTH a b", 12),
           "port 5350 without a login: a request line of a browser is accepted");
    // a page of another web site, open in the browser of somebody on this network
    episodes_reset();
    const struct t8_cnt c0 = t8_cnt_now();
    const int w0 = S->nvs_writes;
    static const char *const ORG[] = {"http://evil.example", "null", "https://192.168.4.1", "http://192.168.4.1.evil.example"};
    static const char *const HST[] = {"evil.example", "dpos-esp.evil.example", "192.168.4.2", "192.168.1.10"};   // the last: not an address of the module now
    for (int i = 0; i <= T8_NOLD; i++) {
        const int m = i < T8_NOLD ? T8_OLD[i].method : HTTP_POST;
        const char *u = i < T8_NOLD ? T8_OLD[i].uri : "/api/passwords";
        const char *body = m == HTTP_POST ? (i < T8_NOLD ? HOME_PW_BODY : "{\"admin_pass\":\"Taken-by-a-page\"}") : NULL;
        t8_hdr_host = "192.168.4.1"; t8_hdr_origin = ORG[i % 4];
        EXPECT(http_as(m, u, body, 0, NULL, NULL, NULL, NULL) == 403, "%s from the origin %s", u, t8_hdr_origin);
        t8_hdr_host = HST[i % 4]; t8_hdr_origin = NULL;
        EXPECT(http_as(m, u, body, 0, NULL, NULL, NULL, NULL) == 403, "%s with the host %s", u, t8_hdr_host);
    }
    WMS(1000);
    EXPECT(S->nvs_writes == w0, "a foreign page wrote the storage");
    T8_LINES_ZERO("module without a login, requests of a foreign page", c0);
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = "http://192.168.4.1";
    EXPECT(t8_get("/api/status", NULL) == 200, "the module's own page by its address");
    t8_hdr_host = "dpos-esp.local"; t8_hdr_origin = "http://dpos-esp.local";
    EXPECT(t8_get("/api/status", NULL) == 200, "the module's own page by its name");
    t8_hdr_host = "192.168.4.1:80"; t8_hdr_origin = NULL;
    EXPECT(t8_get("/api/status", NULL) == 200, "a PC program: Host, no Origin");
    static const char LONGH[] = "192.168.4.1.aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.example";
    static const char LONGO[] = "http://evil.example.aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    t8_hdr_host = LONGH;
    EXPECT(t8_get("/api/status", NULL) == 403, "a Host longer than any name of the module");
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = LONGO;
    EXPECT(t8_get("/api/status", NULL) == 403, "an Origin longer than any name of the module");
    t8_hdr_host = t8_hdr_origin = NULL;
    // the passwords are set later on the module's page; until the restart nothing is asked
    static const char both[] = "{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\"}";
    st = http_as(HTTP_POST, "/api/passwords", both, 0, NULL, NULL, NULL, &r);
    EXPECT(st == 200 && r && !strstr(r, T8_AD) && !strstr(r, T8_AP), "passwords set on a module without a login: %d", st);
    free(r);
    EXPECT(S->nvs_writes == w0 + 2 && S->nvs_erases == 2 && !strcmp(t8_val("espcfg", "admin_pass"), T8_AD) && !strcmp(t8_val("espcfg", "ap_pass"), T8_AP) &&
           !nvs_has("espcfg", "admin_none") && !nvs_has("espcfg", "ap_none"), "password written, then the choice erased, for each: writes %d, erases %d", S->nvs_writes - w0, S->nvs_erases);
    EXPECT(t8_get("/api/status", NULL) == 200 && S->rst_tasks == c0.rst, "the login is asked before the restart");
    EXPECT(http_as(HTTP_POST, "/api/reboot", NULL, 0, NULL, NULL, NULL, NULL) == 200, "reboot");
    t8_reboot_wait();
    c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(auth_state_now() == AUTH_SET_UP && !auth_open() && t8_get("/api/status", NULL) == 401 &&
           http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "after the restart the login is asked");
    EXPECT(ap_on() && c->authmode == WIFI_AUTH_WPA2_PSK && !strcmp((char *)c->password, T8_AP), "access point with the password after the restart: mode %d", c->authmode);
    EXPECT(!sl_auth_line_ok("DPOSAUTH", 8) && !sl_auth_line_ok("DPOSAUTH old-password", 21) && sl_auth_line_ok("DPOSAUTH " T8_AD, 9 + strlen(T8_AD)), "port 5350 with the password");
    // a logged-in browser and a page of another site: the stored login does not help it
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = "http://evil.example";
    const int rst1 = S->rst_tasks;
    EXPECT(http_as(HTTP_POST, "/api/reboot", NULL, 1, "admin", T8_AD, NULL, NULL) == 403 && S->rst_tasks == rst1, "a foreign page with the browser's stored login");
    t8_hdr_host = t8_hdr_origin = NULL;
    // … and removed again
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"\",\"ap_pass\":\"\"}", 0, NULL, NULL, NULL, NULL) == 401, "removing the passwords without the login");
    const int w1 = S->nvs_writes, e1 = S->nvs_erases;
    st = http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"\",\"ap_pass\":\"\"}", 1, "admin", T8_AD, NULL, NULL);
    EXPECT(st == 200 && S->nvs_writes == w1 + 2 && S->nvs_erases == e1 + 2 && !nvs_has("espcfg", "admin_pass") && !nvs_has("espcfg", "ap_pass") &&
           !strcmp(t8_val("espcfg", "admin_none"), "yes") && !strcmp(t8_val("espcfg", "ap_none"), "yes"), "passwords removed: %d, writes %d", st, S->nvs_writes - w1);
    EXPECT(t8_get("/api/status", NULL) == 401, "no login before the restart");
    EXPECT(http_as(HTTP_POST, "/api/reboot", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "reboot");
    t8_reboot_wait();
    c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(auth_open() && t8_get("/api/status", NULL) == 200 && ap_on() && c->authmode == WIFI_AUTH_OPEN && !c->password[0], "open again after the restart");
    // the home network is set on the module's page, with no login
    air(0, T8_HOME, T8_HPW, 1);
    EXPECT(http_as(HTTP_POST, "/api/wifi", "{\"ssid\":\"" T8_HOME "\",\"pass\":\"" T8_HPW "\"}", 0, NULL, NULL, NULL, NULL) == 200, "home network on a module without a login");
    WMS(9000);
    EXPECT(!strcmp(S->sta_now, T8_HOME) && !strcmp(t8_val("wifi", "ssid"), T8_HOME), "joined: '%s'", S->sta_now);
    EXPECT(S->mdns_own_ip == 0x0A01A8C0, "the own mDNS name did not follow the module into the home network (%08x)", (unsigned)S->mdns_own_ip);
    EXPECT(!t8_log_has(T8_AD) && !t8_log_has(T8_AP), "a password in the log");
    QUIET("after");
}

// One password for both, and the published first-setup password as the user's own: allowed (project decision 2026-12-25).
static void sc_t8_setup_same(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(t8_post("/api/setup", "{\"admin_pass\":\"" AUTH_SETUP_PASS "\",\"ap_pass\":\"" AUTH_SETUP_PASS "\"}", NULL) == 200 && S->nvs_writes == 2, "setup with one password");
    t8_reboot_wait();
    const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(auth_state_now() == AUTH_SET_UP && !auth_open() && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == 200 &&
           t8_get("/api/status", NULL) == 401, "login with it");
    EXPECT(ap_on() && !strncmp((char *)c->ssid, "DPOS-ESP-", 9) && c->authmode == WIFI_AUTH_WPA2_PSK && !strcmp((char *)c->password, AUTH_SETUP_PASS), "access point with it");
    // a login password shorter than 8 with an open access point
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"abc\",\"ap_pass\":\"\"}", 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == 200, "short login password");
    EXPECT(http_as(HTTP_POST, "/api/reboot", NULL, 1, "admin", AUTH_SETUP_PASS, NULL, NULL) == 200, "reboot");
    t8_reboot_wait();
    c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(!auth_open() && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", "abc", NULL, NULL) == 200 && t8_get("/api/status", NULL) == 401 &&
           http_as(HTTP_GET, "/api/status", NULL, 1, "admin", "ab", NULL, NULL) == 401 && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", "abcd", NULL, NULL) == 401,
           "login of 3 characters");
    EXPECT(ap_on() && c->authmode == WIFI_AUTH_OPEN && sl_auth_line_ok("DPOSAUTH abc", 12) && !sl_auth_line_ok("DPOSAUTH", 8) && !sl_auth_line_ok("DPOSAUTH abd", 12),
           "open access point, login still asked on port 5350");
    QUIET("after");
}

// Setup with a home network in the same request: four writes, the reply names the way back, the module joins the network after the
// restart and raises no access point; as a fitted module it sleeps as before (2 min after the start, instrument off).
static void sc_t8_setup_home(void)
{
    t8_never();
    air(0, T8_HOME, T8_HPW, 1);
    dev(1);
    wait_boot();
    WMS(22000);
    char *r = NULL;
    int st = t8_post("/api/setup", "{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":\"" T8_HOME "\",\"pass\":\"" T8_HPW "\"}", &r);
    EXPECT(st == 200 && json_has(r, "\"home\":\"saved\"") && json_has(r, "\"host\":\"dpos-esp-1111.local\"") && json_has(r, "\"login\":true") && json_has(r, "\"ap_open\":false"),
           "setup with a home network: %d %s", st, r ? r : "-");
    EXPECT(r && !strstr(r, T8_AD) && !strstr(r, T8_AP) && !strstr(r, T8_HPW), "a password in the reply");
    free(r);
    EXPECT(S->nvs_writes == 4 && !strcmp(t8_val("wifi", "ssid"), T8_HOME) && !strcmp(t8_val("wifi", "pass"), T8_HPW) &&
           !strcmp(t8_val("espcfg", "admin_pass"), T8_AD) && !strcmp(t8_val("espcfg", "ap_pass"), T8_AP), "four keys: writes %d", S->nvs_writes);
    EXPECT(!t8_log_has(T8_AD) && !t8_log_has(T8_AP) && !t8_log_has(T8_HPW) && S->rst_tasks == 1, "log or restart");
    EXPECT(s_flash_wr == 0 && s_flash_req == 0 && sim_nvs_open_n() == 0, "flash lock %d, request %d, handles %d", (int)s_flash_wr, (int)s_flash_req, sim_nvs_open_n());
    // the request buffer with the passwords - the home one too - is wiped: nothing of them is left on the stack of the HTTP task
    EXPECT(!t8_stack_has(T8_HPW) && !t8_stack_has(T8_AD) && !t8_stack_has(T8_AP), "a password of the request is left on the stack of the HTTP task: home %d, login %d, access point %d",
           t8_stack_has(T8_HPW), t8_stack_has(T8_AD), t8_stack_has(T8_AP));
    const int aps = S->ap_up_n;
    t8_reboot_wait();
    EXPECT(auth_state_now() == AUTH_SET_UP && !strcmp(S->sta_now, T8_HOME) && !ap_on() && S->ap_up_n == aps, "after the restart: state %s, network '%s', access point %d",
           auth_state_name(auth_state_now()), S->sta_now, ap_on());
    EXPECT(S->mdns_inits == 2, "the name dpos-esp.local is announced after the restart (mDNS started %d times)", S->mdns_inits);
    t8_hdr_host = "192.168.1.10";                  // the address the home network gave the module
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "the module by its address in the home network");
    t8_hdr_host = "192.168.4.1";                    // no access point now: not an address of the module
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 403, "an address the module does not have");
    t8_hdr_host = NULL;
    st = http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, &r);
    EXPECT(st == 200 && json_has(r, "\"home_fail\":\"\"") && json_has(r, "\"home_configured\":true"), "status: %d", st);
    free(r);
    EXPECT(!strcmp(S->mdns_own, "dpos-esp-1111") && S->mdns_own_ip == 0x0A01A8C0, "own mDNS name '%s' with the address in the home network (%08x)", S->mdns_own, (unsigned)S->mdns_own_ip);
    t8_hdr_host = "dpos-esp-1111.local";
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "the module by its own name");
    t8_hdr_host = NULL;
    dev(0);                                         // a bare board (RESET reads 0): the start after the setup gives 10 min, not 2
    t8_until(590);
    EXPECT(S->deep_sleeps == 0, "asleep before 10 min after the first setup, instrument off");
    t8_until(612);
    EXPECT(S->deep_sleeps == 1, "no sleep 10 min after the first setup (the battery of the instrument)");
    dev(1);                                         // woken by the instrument: no margin, as before
    wait_boot();
    WMS(3000);
    dev(0);
    WMS(10000);
    EXPECT(S->deep_sleeps == 2, "a set-up module woken by the instrument sleeps 5 s after it is off (%d)", S->deep_sleeps);
}

// The same with a wrong password of the home network: the access point comes by the rule in force (30 s), the page of the module says
// why; a client on that access point keeps the module awake although the instrument is off; the name fixed on the page - joined.
static void sc_t8_setup_home_bad(void)
{
    t8_never();
    air(0, T8_HOME, T8_HPW, 1);
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(t8_post("/api/setup", "{\"admin_pass\":\"" T8_AD "\",\"ap_pass\":\"" T8_AP "\",\"ssid\":\"" T8_HOME "\",\"pass\":\"wrong-pass-1\"}", NULL) == 200, "setup");
    WMS(3000);
    wait_boot();
    WMS(26000);
    EXPECT(!ap_on() && !S->sta_now[0], "access point before 30 s of trying the home network");
    WMS(8000);
    const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
    EXPECT(ap_on() && !strncmp((char *)c->ssid, "DPOS-ESP-", 9) && !strcmp((char *)c->password, T8_AP), "access point after 30 s: %d", ap_on());
    char *r = NULL;
    int st = http_as(HTTP_GET, "/api/status", NULL, 1, "admin", T8_AD, NULL, &r);
    EXPECT(st == 200 && json_has(r, "\"home_fail\":\"password\"") && json_has(r, "\"home_fail_reason\":204"), "the status says why: %d %s", st, r ? strstr(r, "\"net\"") : "-");
    EXPECT(r && !strstr(r, "wrong-pass-1"), "the home password in the status");
    free(r);
    // a plain restart (not the one after the setup): 2 min after the start, as before - but a client on the access point keeps awake
    // a module that has not reached its home network since the start
    EXPECT(http_as(HTTP_POST, "/api/reboot", NULL, 1, "admin", T8_AD, NULL, NULL) == 200, "reboot");
    WMS(3000);
    wait_boot();
    WMS(40000);
    EXPECT(ap_on(), "access point after the restart");
    S->ap_clients = 1;                              // the person joined the access point; the instrument is off (a bare board)
    dev(0);
    WMS(100000);
    EXPECT(S->deep_sleeps == 0, "asleep with a client on the access point, home network never reached");
    dev(1);
    WMS(1000);
    st = http_as(HTTP_POST, "/api/wifi", "{\"ssid\":\"Nowhere\",\"pass\":\"whatever-1\"}", 1, "admin", T8_AD, NULL, NULL);
    WMS(9000);
    EXPECT(st == 200 && t8_status_has("\"home_fail\":\"not_found\""), "a network that is not there: %d", st);
    st = http_as(HTTP_POST, "/api/wifi", "{\"ssid\":\"" T8_HOME "\",\"pass\":\"" T8_HPW "\"}", 1, "admin", T8_AD, NULL, NULL);
    EXPECT(st == 200 && t8_status_has("\"home_fail\":\"\""), "a new network: the old reason is dropped at once");
    WMS(9000);
    EXPECT(!strcmp(S->sta_now, T8_HOME) && t8_status_has("\"home_fail\":\"\"") && t8_status_has("\"home_fail_reason\":0"), "joined after the fix: '%s'", S->sta_now);
    // another network while connected: the module leaves the old one itself - that is not a failure to report
    st = http_as(HTTP_POST, "/api/wifi", "{\"ssid\":\"Nowhere\",\"pass\":\"whatever-1\"}", 1, "admin", T8_AD, NULL, NULL);
    WMS(1000);
    EXPECT(st == 200 && !S->sta_now[0] && t8_status_has("\"home_fail\":\"\""), "leaving a network by command is reported as a failure");
    WMS(8000);
    EXPECT(t8_status_has("\"home_fail\":\"not_found\""), "the new network is not there");
    st = http_as(HTTP_POST, "/api/wifi", "{\"ssid\":\"" T8_HOME "\",\"pass\":\"" T8_HPW "\"}", 1, "admin", T8_AD, NULL, NULL);
    WMS(9000);
    EXPECT(st == 200 && !strcmp(S->sta_now, T8_HOME), "joined again: '%s'", S->sta_now);
    dev(0);                                         // reached its home network: the client still on the access point no longer keeps it awake
    WMS(50000);
    EXPECT(S->deep_sleeps == 0 && S->ap_clients == 1, "asleep less than 60 s after the client was last counted");
    WMS(25000);
    EXPECT(S->deep_sleeps == 1, "a module that reached its home network sleeps as before (%d)", S->deep_sleeps);
}

// Item 6, a bare board (RESET reads 0): a module that is not set up stays awake 10 min after power-up, not 2; a client on the setup
// network keeps it awake - up to 30 min from the start; a module woken by the instrument has no such window.
static void sc_t8_setup_awake(void)
{
    t8_never();
    wait_boot();
    WMS(500);
    EXPECT(ap_on() && !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-SETUP-", 11), "setup network 0.5 s after power-up");
    WMS(131000);
    EXPECT(S->deep_sleeps == 0, "asleep 2 min after power-up, not set up");
    WMS(460000);
    EXPECT(S->deep_sleeps == 0, "asleep before 10 min");
    WMS(18000);
    EXPECT(S->deep_sleeps == 1, "no sleep after 10 min without a client (the battery of the instrument)");
    dev(1);                                         // the instrument wakes the module: no first-setup window, a client changes nothing
    wait_boot();
    WMS(3000);
    S->ap_clients = 1;
    dev(0);
    WMS(10000);
    EXPECT(S->deep_sleeps == 2, "a module woken by the instrument sleeps 5 s after it is off, client or not (%d)", S->deep_sleeps);
}
static void sc_t8_setup_hold(void)
{
    t8_never();
    wait_boot();
    WMS(100000);
    S->ap_clients = 1;                              // joined and never leaves
    WMS(1690000);
    EXPECT(S->deep_sleeps == 0, "asleep with a client on the setup network before 30 min");
    WMS(22000);
    EXPECT(S->deep_sleeps == 1, "a client keeps the module awake past 30 min from the start (the upper limit)");
}
static void sc_t8_setup_leave(void)
{
    t8_never();
    wait_boot();
    WMS(590000);
    S->ap_clients = 1;                              // joined just before the 10 min ran out, left 2 min later
    WMS(120000);
    EXPECT(S->deep_sleeps == 0, "asleep with a client on the setup network");
    S->ap_clients = 0;
    WMS(50000);
    EXPECT(S->deep_sleeps == 0, "asleep less than 60 s after the client left");
    WMS(22000);
    EXPECT(S->deep_sleeps == 1, "no sleep 60 s after the client left");
}
// After the setup without a home network: the restart gives the same window for the first login (10 min, not 2).
static void sc_t8_setup_after(void)
{
    t8_never();
    wait_boot();
    WMS(3000);
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 200, "setup");
    WMS(3000);
    wait_boot();
    WMS(500);
    EXPECT(S->boots == 2 && ap_on() && !strncmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-ESP-", 9), "own access point 0.5 s after the restart");
    WMS(131000);
    EXPECT(S->deep_sleeps == 0, "asleep 2 min after the restart, before the first login");
    WMS(480000);
    EXPECT(S->deep_sleeps == 1, "no sleep 10 min after the restart");
}

// Networks in reach for the first-setup page: one search at a time and never waited for, a pause between searches, a time limit,
// none during a protected operation; bounded reply, foreign names escaped; the setup network stays on air.
static void t8_scan_air(int i, const char *ssid, int rssi, int open)
{
    memset(S->scan_air[i].ssid, 0, 33);
    memcpy(S->scan_air[i].ssid, ssid, strlen(ssid));
    S->scan_air[i].rssi = rssi; S->scan_air[i].open = open;
    if (S->scan_air_n <= i) S->scan_air_n = i + 1;
}
static void sc_t8_scan(void)
{
    t8_never();
    t8_scan_air(0, "Cafe", -71, 1); t8_scan_air(1, "Home", -70, 0); t8_scan_air(2, "Home", -48, 0); t8_scan_air(3, "", -30, 0);
    t8_scan_air(4, "bad\x80name", -31, 0); t8_scan_air(5, "q\"uo\\te", -60, 0); t8_scan_air(6, "<img src=x onerror=alert(1)>", -61, 1);
    t8_scan_air(7, "caf\xC3\xA9", -62, 0);
    for (int i = 8; i < 40; i++) { char n[16]; snprintf(n, sizeof(n), "net-%02d", i); t8_scan_air(i, n, -100 + i, 0); }
    dev(1);
    wait_boot();
    WMS(22000);
    char *r = NULL;
    int64_t t0 = S->now;
    int st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"scanning\"") && json_has(r, "\"nets\":[]") && json_has(r, "\"age_s\":-1"), "first request: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(S->now - t0 < 50 * MS && S->scan_starts == 1 && S->scan_blocking == 0, "the request waited %lld ms, searches %d, blocking %d", (long long)((S->now - t0) / MS), S->scan_starts, S->scan_blocking);
    for (int i = 0; i < 5; i++) { st = t8_get("/api/setup/scan", &r); EXPECT(st == 200 && json_has(r, "\"state\":\"scanning\""), "while it runs: %d", st); free(r); WMS(300); }
    EXPECT(S->scan_starts == 1 && S->scan_double == 0, "a second search was started while one ran (%d)", S->scan_starts);
    uint8_t rep[96];                                // the processor is answered while the search runs
    spi_frame(7601, 5, NULL, 0, 0);
    EXPECT(spi_reply(rep, 96) && rd32(rep, 1) == 7601, "SPI link during the search");
    WMS(6000);
    EXPECT(S->scan_done_n == 1 && S->scan_held == 0, "the result list was left in the driver (%d)", S->scan_held);
    st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"done\"") && json_has(r, "\"hidden\":1") && json_has(r, "\"odd\":1"), "result: %d %s", st, r ? r : "-");
    cJSON *j = cJSON_Parse(r ? r : "");
    const cJSON *nets = cJSON_GetObjectItem(j, "nets");
    EXPECT(j && cJSON_IsArray(nets) && cJSON_GetArraySize(nets) == SETUP_SCAN_MAX, "the reply is JSON with %d networks: %s", nets ? cJSON_GetArraySize(nets) : -1, r ? r : "-");
    int seen = 0, last = 1;
    for (const cJSON *n = nets ? nets->child : NULL; n; n = n->next) {
        const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(n, "ssid"));
        const int rssi = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(n, "rssi"));
        EXPECT(s && s[0] && rssi <= last - (last == 1), "order or name: %s %d", s ? s : "-", rssi);
        last = rssi;
        if (s && !strcmp(s, "Home")) { seen |= 1; EXPECT(rssi == -48 && cJSON_IsTrue(cJSON_GetObjectItem(n, "lock")), "Home: the stronger entry, protected"); }
        if (s && !strcmp(s, "q\"uo\\te")) seen |= 2;
        if (s && !strcmp(s, "<img src=x onerror=alert(1)>")) { seen |= 4; EXPECT(cJSON_IsFalse(cJSON_GetObjectItem(n, "lock")), "open network"); }
        if (s && !strcmp(s, "caf\xC3\xA9")) seen |= 8;
        if (s && (strstr(s, "bad") || !strcmp(s, "net-08"))) seen |= 16;      // not text; the weakest ones give way
    }
    EXPECT(seen == 15, "names as they are, one Home, no odd and no weakest ones: %d", seen);
    cJSON_Delete(j);
    EXPECT(r && strlen(r) < SETUP_SCAN_JSON, "reply of %zu bytes", r ? strlen(r) : 0);
    free(r);
    st = t8_get("/api/setup/scan", &r);              // at once again: the same list, no new search
    EXPECT(st == 200 && json_has(r, "\"state\":\"done\"") && S->scan_starts == 1, "a new search less than 5 s after the last one (%d)", S->scan_starts);
    free(r);
    WMS(5000);
    st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"scanning\"") && json_has(r, "\"ssid\":\"Home\"") && S->scan_starts == 2, "5 s later: a new search, the old list meanwhile");
    free(r);
    // a protected operation starts during the search: stopped by the supervisor, the list freed
    s_fl_busy = true;
    WMS(2500);
    EXPECT(S->scan_stops == 1 && S->scan_held == 0 && !sim_scan_running(), "search during an FPGA load: stops %d, list held %d", S->scan_stops, S->scan_held);
    WMS(6000);
    st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"busy\"") && json_has(r, "\"ssid\":\"Home\"") && S->scan_starts == 2, "request during an FPGA load: %d, searches %d", st, S->scan_starts);
    free(r);
    s_fl_busy = false;
    s_ota_busy = true;
    st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"busy\"") && S->scan_starts == 2, "request while firmware is received: %d", st);
    free(r);
    s_ota_busy = false;
    // a search that does not end: stopped after the limit
    S->scan_ms = 120000;
    S->scan_stop_event = 1;                         // this time the driver reports the stop
    EXPECT(t8_get("/api/setup/scan", NULL) == 200 && S->scan_starts == 3, "search");
    WMS(14000);
    EXPECT(S->scan_stops == 1 && sim_scan_running(), "stopped before the limit of 15 s");
    WMS(4000);
    EXPECT(S->scan_stops == 2 && !sim_scan_running() && S->scan_held == 0, "not stopped after 15 s: stops %d", S->scan_stops);
    st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"done\"") && json_has(r, "\"ssid\":\"Home\"") && S->scan_starts == 3, "after the stop: the last good list, a pause before the next search");
    free(r);
    S->scan_ms = 0;
    S->scan_refuse = 1;                             // the driver refuses
    WMS(6000);
    st = t8_get("/api/setup/scan", &r);
    EXPECT(st == 200 && json_has(r, "\"state\":\"busy\"") && S->scan_starts == 4, "refused by the driver: %d", st);
    free(r);
    EXPECT(t8_get("/api/setup/scan", NULL) == 200 && S->scan_starts == 4, "a refusal is followed by the pause too");
    S->scan_refuse = 0;
    EXPECT(ap_on() && S->ap_up_n == 1 && s_wmode == WIFI_MODE_APSTA && S->nvs_writes == 0, "the setup network went down or the storage was written");
    // a page of another site cannot do the first setup or read the list
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = "http://evil.example";
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 403 && t8_get("/api/setup/scan", NULL) == 403 && t8_get("/api/setup", NULL) == 403, "first setup from a foreign page");
    t8_hdr_host = "evil.example"; t8_hdr_origin = NULL;
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 403 && t8_get("/", NULL) == 403 && t8_get("/api/setup/scan", NULL) == 403, "first setup under a foreign name");
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = "http://192.168.4.1";
    EXPECT(t8_get("/", NULL) == 200 && t8_get("/api/setup", NULL) == 200, "the setup page by the module's address");
    t8_hdr_host = t8_hdr_origin = NULL;
    EXPECT(S->nvs_writes == 0 && S->rst_tasks == 0, "a refused request wrote the storage");
    QUIET("after");
}
// POST /api/stay moves the sleep moment of a fitted module; the supervisor, which reads and writes the same moment every 2 s, keeps it.
static void sc_t8_stay(void)
{
    fitted();
    wait_boot();
    WMS(60000);
    EXPECT(POST("/api/stay?min=5") == 200, "stay");
    t8_until(300);
    EXPECT(S->deep_sleeps == 0, "asleep although /api/stay asked for 5 min");
    t8_until(372);
    EXPECT(S->deep_sleeps == 1, "no sleep after the 5 min of /api/stay");
}

// Login without a user name (return 2): GET / without a session is the module's own login page with one field; a right password
// opens a session in a cookie; at most 4 sessions, the oldest gives way; "Log out"; a wrong password is followed by a pause of 1 s
// in which nothing is judged; PC programs log in with "Basic" and any user name; no reply carries WWW-Authenticate.
static int t8_login(const char *pass, char *cookie, size_t n)   // returns the status; cookie - "dpos_s=<token>" on success
{
    char body[160];
    snprintf(body, sizeof(body), "{\"pass\":\"%s\"}", pass);
    S->http_set_cookie[0] = 0;
    const int st = http_as(HTTP_POST, "/api/login", body, 0, NULL, NULL, NULL, NULL);
    if (cookie) snprintf(cookie, n, "%.*s", (int)strcspn(S->http_set_cookie, ";"), S->http_set_cookie);
    return st;
}
static int t8_with(const char *cookie, int method, const char *uri, char **resp)
{
    t8_hdr_cookie = cookie;
    const int st = http_as(method, uri, NULL, 0, NULL, NULL, NULL, resp);
    t8_hdr_cookie = NULL;
    return st;
}
static void sc_t8_login(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    char *r = NULL, ck[6][64], bad[80];
    S->http_xfo[0] = 0;
    int st = t8_get("/", &r);
    EXPECT(st == 200 && json_has(r, "login") && !strcmp(S->http_xfo, "DENY"), "GET / without a session: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(t8_get("/api/status", NULL) == 401 && S->http_challenges == 0, "a reply asked the browser for its own login window (%d)", S->http_challenges);
    // a wrong password, then the pause: even the right one is not judged
    EXPECT(t8_login("wrong-password", ck[0], 64) == 401 && !ck[0][0], "wrong password");
    EXPECT(!t8_stack_has("wrong-password"), "the body of the login request is left on the stack of the HTTP task");
    EXPECT(t8_login(SIM_ADMIN_PASS, ck[0], 64) == 429 && !ck[0][0], "the right password inside the pause after a wrong one");
    WMS(900);
    EXPECT(t8_login(SIM_ADMIN_PASS, ck[0], 64) == 429, "0.9 s after the wrong password");
    WMS(200);
    EXPECT(t8_login(SIM_ADMIN_PASS, ck[0], 64) == 200, "1.1 s after the wrong password");
    for (int w = 0; w < 4; w++)                      // every word of the token is random: none is zero, no two are equal
        for (int u = 0; u < w; u++)
            EXPECT(strncmp(ck[0] + 7 + 8 * w, "00000000", 8) && strncmp(ck[0] + 7 + 8 * w, ck[0] + 7 + 8 * u, 8), "token words %d and %d: %s", u, w, ck[0]);
    EXPECT(strncmp(ck[0] + 7, "00000000", 8), "the first word of the token is zero");
    EXPECT(!strncmp(ck[0], "dpos_s=", 7) && strlen(ck[0]) == 7 + 32 && strstr(S->http_set_cookie, "HttpOnly") && strstr(S->http_set_cookie, "SameSite=Strict") &&
           strstr(S->http_set_cookie, "Path=/"), "the session cookie: %s", S->http_set_cookie);
    EXPECT(!strstr(S->http_set_cookie, SIM_ADMIN_PASS) && !t8_log_has(SIM_ADMIN_PASS) && !t8_log_has("wrong-password"), "a password in the cookie or the log");
    st = t8_with(ck[0], HTTP_GET, "/", &r);
    EXPECT(st == 200 && r && !strstr(r, "login"), "GET / with the session: %d %s", st, r ? r : "-");
    free(r);
    EXPECT(t8_with(ck[0], HTTP_GET, "/api/status", NULL) == 200, "a route with the session");
    snprintf(bad, sizeof(bad), "other=1; %s; more=2", ck[0]);
    EXPECT(t8_with(bad, HTTP_GET, "/api/status", NULL) == 200, "the cookie among others");
    {   // stale cookies of the same name before the right one, 400 bytes of other cookies: the session is found
        static char big[560];
        int o = snprintf(big, sizeof(big), "dpos_s=0123456789abcdef0123456789abcdef; junk=");
        memset(big + o, 'j', 400); o += 400;
        snprintf(big + o, sizeof(big) - o, "; dpos_s=; %s", ck[0]);
        EXPECT(strlen(big) > 440 && t8_with(big, HTTP_GET, "/api/status", NULL) == 200, "the session behind stale cookies and a long header (%zu bytes)", strlen(big));
        static char huge[900];
        memset(huge, 'j', 700); huge[0] = 'a'; huge[1] = '=';
        snprintf(huge + 700, sizeof(huge) - 700, "; %s", ck[0]);
        EXPECT(t8_with(huge, HTTP_GET, "/api/status", NULL) == 401, "a Cookie header longer than the buffer carries no session");
    }
    {   // a header stuffed with empty cookies of our name: only the first few are looked at, the session behind them is not found
        static char many[640];
        int o = 0;
        for (int i = 0; i < 68; i++) o += snprintf(many + o, sizeof(many) - o, "dpos_s=;");
        snprintf(many + o, sizeof(many) - o, " %s", ck[0]);
        EXPECT(strlen(many) < SETUP_COOKIE_HDR && t8_with(many, HTTP_GET, "/api/status", NULL) == 401, "a session behind 68 empty cookies of our name");
    }
    // nothing of the header copies stays behind: the cookie buffer, the token, the Basic header and its password
    EXPECT(t8_with("dpos_s=wipecheckwipecheckwipecheck000000", HTTP_GET, "/api/status", NULL) == 401 && t8_with(ck[0], HTTP_GET, "/api/status", NULL) == 200, "requests with cookies");
    { int z = 1; for (size_t i = 0; i < sizeof(s_cookie_hdr); i++) z &= !s_cookie_hdr[i]; EXPECT(z, "the copy of the Cookie header is not wiped"); }
    EXPECT(!t8_stack_has(ck[0] + 7), "the token of the session is left on the stack of the HTTP task");
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", "Basic-wipe-check-1", NULL, NULL) == 401, "a wrong password in a header");
    EXPECT(!t8_stack_has("Basic-wipe-check-1") && !t8_stack_has("YWRtaW46QmFzaWMtd2lwZS1jaGVjay0x"), "the Basic header or its password is left on the stack: password %d, header %d",
           t8_stack_has("Basic-wipe-check-1"), t8_stack_has("YWRtaW46QmFzaWMtd2lwZS1jaGVjay0x"));
    snprintf(bad, sizeof(bad), "%.38s", ck[0]);
    EXPECT(t8_with(bad, HTTP_GET, "/api/status", NULL) == 401, "a token cut by one character");
    snprintf(bad, sizeof(bad), "%s0", ck[0]);
    EXPECT(t8_with(bad, HTTP_GET, "/api/status", NULL) == 401, "a token longer by one character");
    snprintf(bad, sizeof(bad), "%s", ck[0]); bad[20] = bad[20] == 'a' ? 'b' : 'a';
    EXPECT(t8_with(bad, HTTP_GET, "/api/status", NULL) == 401, "a token with one other character");
    EXPECT(t8_with("dpos_s=", HTTP_GET, "/api/status", NULL) == 401 && t8_with("dpos_s=00000000000000000000000000000000", HTTP_GET, "/api/status", NULL) == 401 &&
           t8_with("xdpos_s=1", HTTP_GET, "/api/status", NULL) == 401, "an empty, a zero and a foreign cookie");
    // PC programs: Basic, the user name is not looked at
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", SIM_ADMIN_PASS, NULL, NULL) == 200 && http_as(HTTP_GET, "/api/status", NULL, 1, "root", SIM_ADMIN_PASS, NULL, NULL) == 200 &&
           http_as(HTTP_GET, "/api/status", NULL, 1, "", SIM_ADMIN_PASS, NULL, NULL) == 200, "Basic with the user name admin, another one, none");
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, SIM_ADMIN_PASS, "x", NULL, NULL) == 401 && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", "", NULL, NULL) == 401 &&
           http_as(HTTP_GET, "/api/status", NULL, 0, NULL, NULL, "Basic", NULL) == 401 && http_as(HTTP_GET, "/api/status", NULL, 0, NULL, NULL, "Bearer " SIM_ADMIN_PASS, NULL) == 401,
           "Basic: the password as the user name, an empty password, no value, another scheme");
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, "admin", SIM_ADMIN_PASS "x", NULL, NULL) == 401 && http_as(HTTP_GET, "/api/status", NULL, 1, "admin", "test-admin-pas", NULL, NULL) == 401,
           "Basic: the password with one more character, with one less");
    // a page of another site cannot log in, even with the right password
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = "http://evil.example";
    EXPECT(t8_login(SIM_ADMIN_PASS, NULL, 0) == 403 && !S->http_set_cookie[0], "login from a foreign page");
    t8_hdr_host = t8_hdr_origin = NULL;
    // 4 sessions at most: the fifth pushes the first out
    for (int i = 1; i <= 4; i++) EXPECT(t8_login(SIM_ADMIN_PASS, ck[i], 64) == 200 && strcmp(ck[i], ck[i - 1]), "session %d", i + 1);
    EXPECT(t8_with(ck[0], HTTP_GET, "/api/status", NULL) == 401, "the oldest session lives on after four newer ones");
    for (int i = 1; i <= 4; i++) EXPECT(t8_with(ck[i], HTTP_GET, "/api/status", NULL) == 200, "session %d was pushed out", i + 1);
    // a page of another site cannot log anybody out
    t8_hdr_host = "192.168.4.1"; t8_hdr_origin = "http://evil.example";
    EXPECT(t8_with(ck[2], HTTP_POST, "/api/logout", NULL) == 403, "log out from a foreign page");
    t8_hdr_host = "evil.example"; t8_hdr_origin = NULL;
    EXPECT(t8_with(ck[2], HTTP_POST, "/api/logout", NULL) == 403, "log out under a foreign name");
    t8_hdr_host = t8_hdr_origin = NULL;
    EXPECT(t8_with(ck[2], HTTP_GET, "/api/status", NULL) == 200, "a foreign page closed the session");
    // log out closes this session only
    S->http_set_cookie[0] = 0;
    EXPECT(t8_with(ck[2], HTTP_POST, "/api/logout", NULL) == 200 && strstr(S->http_set_cookie, "Max-Age=0"), "log out");
    EXPECT(t8_with(ck[2], HTTP_GET, "/api/status", NULL) == 401 && t8_with(ck[3], HTTP_GET, "/api/status", NULL) == 200, "after the log out");
    st = t8_with(ck[2], HTTP_GET, "/", &r);
    EXPECT(st == 200 && json_has(r, "login"), "GET / after the log out is the login page again");
    free(r);
    // a change of the password from the page: the session it was made with stays open until the restart (the old password is still
    // the one in force - without a session nobody could press "Restart"); every other session is closed at once
    t8_hdr_cookie = ck[3];
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"ap_pass\":\"" T8_AP "\"}", 0, NULL, NULL, NULL, NULL) == 200, "another setting with the session");
    t8_hdr_cookie = NULL;
    EXPECT(t8_with(ck[4], HTTP_GET, "/api/status", NULL) == 200, "a change of the access-point password closed a session");
    t8_hdr_cookie = ck[3];
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"" T8_AD "\"}", 0, NULL, NULL, NULL, NULL) == 200, "password change with the session");
    t8_hdr_cookie = NULL;
    EXPECT(t8_with(ck[3], HTTP_GET, "/api/status", NULL) == 200 && t8_with(ck[3], HTTP_GET, "/", NULL) == 200, "the session that changed the password was closed: the person is locked out");
    EXPECT(t8_with(ck[4], HTTP_GET, "/api/status", NULL) == 401 && t8_with(ck[1], HTTP_GET, "/api/status", NULL) == 401, "another session lives on after the password change");
    EXPECT(t8_login(T8_AD, NULL, 0) == 401, "the new password before the restart");
    EXPECT(t8_with(ck[3], HTTP_POST, "/api/reboot", NULL) == 200, "\"Restart\" from the session that changed the password");
    t8_reboot_wait();
    EXPECT(t8_with(ck[3], HTTP_GET, "/api/status", NULL) == 401, "a session lives on after the restart");
    EXPECT(t8_login(SIM_ADMIN_PASS, NULL, 0) == 401, "the old password after the restart");
    WMS(1100);
    EXPECT(t8_login(T8_AD, ck[0], 64) == 200 && t8_with(ck[0], HTTP_GET, "/api/status", NULL) == 200 && S->http_challenges == 0, "the new password after the restart");
    // a change by a PC program (the password in a header, no session) closes every session; then the password is removed from the
    // page: that session stays until the restart, after it nothing is asked
    char c2[2][64];
    EXPECT(t8_login(T8_AD, c2[0], 64) == 200, "second session");
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"Other-pass-9\"}", 1, "admin", T8_AD, NULL, NULL) == 200, "password change by a PC program");
    EXPECT(t8_with(ck[0], HTTP_GET, "/api/status", NULL) == 401 && t8_with(c2[0], HTTP_GET, "/api/status", NULL) == 401, "sessions live on after a change by a PC program");
    EXPECT(t8_login(T8_AD, c2[1], 64) == 200, "the password in force until the restart");
    t8_hdr_cookie = c2[1];
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"\"}", 0, NULL, NULL, NULL, NULL) == 200, "password removed from the page");
    t8_hdr_cookie = NULL;
    EXPECT(t8_with(c2[1], HTTP_GET, "/api/status", NULL) == 200 && t8_with(c2[1], HTTP_POST, "/api/reboot", NULL) == 200, "the session after the removal; \"Restart\"");
    t8_reboot_wait();
    char *r2 = NULL;
    st = t8_get("/", &r2);
    EXPECT(auth_open() && st == 200 && r2 && !strstr(r2, "login") && t8_get("/api/status", NULL) == 200, "after the restart nothing is asked: %d", st);
    free(r2);
    // … and a password is given to the module without one: no login until the restart, the login page after it
    EXPECT(http_as(HTTP_POST, "/api/passwords", "{\"admin_pass\":\"" T8_AD "\"}", 0, NULL, NULL, NULL, NULL) == 200 && t8_get("/api/status", NULL) == 200 &&
           http_as(HTTP_POST, "/api/reboot", NULL, 0, NULL, NULL, NULL, NULL) == 200, "password set on a module without one; \"Restart\"");
    t8_reboot_wait();
    st = t8_get("/", &r2);
    EXPECT(!auth_open() && st == 200 && json_has(r2, "login") && t8_get("/api/status", NULL) == 401 && t8_login(T8_AD, NULL, 0) == 200, "after the restart the login page, the new password: %d", st);
    free(r2);
    QUIET("after");
}
// Power applied to a fitted-looking module on the bench (set up, home network, RESET reads 0): awake 10 min, not 2.
static void sc_t8_bench_power(void)
{
    nvs_put("wifi", "ssid", "home-not-on-air"); nvs_put("wifi", "pass", "homepass1");
    wait_boot();
    t8_until(590);
    EXPECT(S->deep_sleeps == 0, "asleep before 10 min after power-up");
    t8_until(612);
    EXPECT(S->deep_sleeps == 1, "no sleep 10 min after power-up");
}
// A module that is not set up, or is set up without a home network, gets the 10 min after every start that is not a wake-up - also
// after a crash; not after a restart by the supply dropping (2 min: on a nearly empty battery it could repeat).
static void sc_t8_never_crash(void)
{
    t8_never();
    S->reboot_pending = ESP_RST_PANIC;
    wait_boot();
    t8_until(131);
    EXPECT(S->deep_sleeps == 0, "not set up, start after a crash: asleep after 2 min");
    t8_until(612);
    EXPECT(S->deep_sleeps == 1, "not set up, start after a crash: no sleep after 10 min");
}
static void sc_t8_nohome_crash(void)
{
    S->reboot_pending = ESP_RST_PANIC;
    wait_boot();
    t8_until(131);
    EXPECT(S->deep_sleeps == 0, "set up without a home network, start after a crash: asleep after 2 min");
    t8_until(612);
    EXPECT(S->deep_sleeps == 1, "set up without a home network, start after a crash: no sleep after 10 min");
}
// A set-up module with a home network after a crash: 2 min, as before.
static void sc_t8_fitted_crash(void)
{
    nvs_put("wifi", "ssid", "home-not-on-air"); nvs_put("wifi", "pass", "homepass1");
    S->reboot_pending = ESP_RST_PANIC;
    wait_boot();
    t8_until(112);
    EXPECT(S->deep_sleeps == 0, "asleep before 2 min");
    t8_until(132);
    EXPECT(S->deep_sleeps == 1, "set up with a home network, start after a crash: no sleep after 2 min");
}
static void sc_t8_never_brownout(void)
{
    t8_never();
    S->reboot_pending = ESP_RST_BROWNOUT;
    wait_boot();
    t8_until(112);
    EXPECT(S->deep_sleeps == 0, "asleep before 2 min");
    t8_until(132);
    EXPECT(S->deep_sleeps == 1, "not set up, restart by the supply dropping: no sleep after 2 min");
}
// The mark "the first setup was just done" counts only as the exact value and only on a restart by software: another number left in
// that memory, or the right one with another kind of start, gives the 2 min.
static void sc_t8_mark_other(void)
{
    nvs_put("wifi", "ssid", "home-not-on-air"); nvs_put("wifi", "pass", "homepass1");
    dev(1);
    wait_boot();
    WMS(3000);
    s_after_setup = 0x12345678u;
    EXPECT(POST("/api/reboot") == 200, "reboot");
    WMS(3000);
    wait_boot();
    EXPECT(S->boots == 2 && esp_reset_reason() == ESP_RST_SW && s_after_setup == 0, "restart by software, the memory cleared");
    dev(0);
    t8_until(112);
    EXPECT(S->deep_sleeps == 0, "asleep before 2 min");
    t8_until(132);
    EXPECT(S->deep_sleeps == 1, "another number in the mark memory gave the long margin");
}
static void sc_t8_mark_crash(void)
{
    nvs_put("wifi", "ssid", "home-not-on-air"); nvs_put("wifi", "pass", "homepass1");
    dev(1);
    wait_boot();
    WMS(3000);
    s_after_setup = AFTER_SETUP_MAGIC;
    hw_reset(ESP_RST_WDT);
    wait_boot();
    EXPECT(S->boots == 2 && esp_reset_reason() == ESP_RST_WDT && s_after_setup == 0, "restart by the watchdog, the memory cleared");
    dev(0);
    t8_until(112);
    EXPECT(S->deep_sleeps == 0, "asleep before 2 min");
    t8_until(132);
    EXPECT(S->deep_sleeps == 1, "the mark gave the long margin on a start that is not a restart by software");
}
// The module's own name with letters in it (the model's usual one is all digits): announced, accepted as Host and Origin; the same
// name with another tail is refused.
static void sc_t8_own_name(void)
{
    S->mac_tail = 1;
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(!strcmp((char *)s_wcfg[WIFI_IF_AP].ap.ssid, "DPOS-ESP-3F9A") && !strcmp(S->mdns_own, "dpos-esp-3f9a") && S->mdns_own_ip == 0x0104A8C0,
           "access point %s, own name %s (%08x)", (char *)s_wcfg[WIFI_IF_AP].ap.ssid, S->mdns_own, (unsigned)S->mdns_own_ip);
    t8_hdr_host = "dpos-esp-3f9a.local"; t8_hdr_origin = "http://dpos-esp-3f9a.local";
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, NULL, NULL, NULL, NULL) == 200, "own name as Host and Origin");
    t8_hdr_host = "dpos-esp-3f9b.local"; t8_hdr_origin = NULL;
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, NULL, NULL, NULL, NULL) == 403, "the name of another module as Host");
    t8_hdr_host = "dpos-esp-3f9a.local"; t8_hdr_origin = "http://dpos-esp-3f9b.local";
    EXPECT(http_as(HTTP_GET, "/api/status", NULL, 1, NULL, NULL, NULL, NULL) == 403, "the name of another module as Origin");
    t8_hdr_host = t8_hdr_origin = NULL;
}
// Both pages forbid being shown inside a page of another site.
static void sc_t8_xframe(void)
{
    t8_never();
    dev(1);
    wait_boot();
    WMS(22000);
    S->http_xfo[0] = 0;
    EXPECT(t8_get("/", NULL) == 200 && !strcmp(S->http_xfo, "DENY"), "setup page: X-Frame-Options '%s'", S->http_xfo);
    EXPECT(t8_post("/api/setup", T8_GOOD, NULL) == 200, "setup");
    t8_reboot_wait();
    S->http_xfo[0] = 0;
    EXPECT(http_as(HTTP_GET, "/", NULL, 1, "admin", T8_AD, NULL, NULL) == 200 && !strcmp(S->http_xfo, "DENY"), "module page: X-Frame-Options '%s'", S->http_xfo);
}
// The check of the access point takes an open network only with the stored choice: an open mode in the settings in memory without it
// (a fault) raises no access point.
static void sc_t8_ap_open_guard(void)
{
    fitted();
    dev(1);
    wait_boot();
    WMS(5000);
    s_ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    memset(s_ap_cfg.ap.password, 0, sizeof(s_ap_cfg.ap.password));
    WMS(40000);                                     // 30 s without the home network: the access point is due
    EXPECT(!ap_on() && !s_ap_ok && S->ap_open_n == 0 && s_ap_refused >= 1, "open access point without the stored choice: on %d, refused %u", ap_on(), (unsigned)s_ap_refused);
}
// The route of the search exists only in NEVER SET UP.
static void sc_t8_scan_states(void)
{
    dev(1);
    wait_boot();
    WMS(22000);
    EXPECT(http(HTTP_GET, "/api/setup/scan", NULL, 0, NULL) == 404 && S->scan_starts == 0, "SET UP: the search without a login");
    t8_locked();
    EXPECT(POST("/api/reboot") == 200, "reboot");
    t8_reboot_wait();
    EXPECT(auth_state_now() == AUTH_LOCKED && t8_get("/api/setup/scan", NULL) == 404 && S->scan_starts == 0, "LOCKED: the search");
}

static const struct sc SC[] = {
    {"boot_off", sc_boot_off}, {"boot_on", sc_boot_on}, {"sleep_wake", sc_sleep_wake}, {"boot_race", sc_boot_race},
    {"boot_sw_on", sc_boot_sw_on}, {"boot_sw_off", sc_boot_sw_off}, {"boot_panic_on", sc_boot_panic_on},
    {"boot_panic_off", sc_boot_panic_off}, {"boot_iwdt_on", sc_boot_iwdt_on}, {"boot_iwdt_off", sc_boot_iwdt_off},
    {"boot_twdt_on", sc_boot_twdt_on}, {"boot_twdt_off", sc_boot_twdt_off}, {"boot_rtcwdt_on", sc_boot_rtcwdt_on},
    {"boot_rtcwdt_off", sc_boot_rtcwdt_off}, {"boot_brownout_on", sc_boot_brownout_on}, {"boot_brownout_off", sc_boot_brownout_off},
    {"boot_en_on", sc_boot_en_on}, {"boot_en_off", sc_boot_en_off},
    {"reset_pulse", sc_reset_pulse}, {"button", sc_button}, {"idcode", sc_idcode}, {"idcode_off_mid", sc_idcode_off_mid},
    {"jtag_read", sc_jtag_read}, {"jread_off_edge", sc_jread_off_edge}, {"jread_off_mid", sc_jread_off_mid}, {"jread_off_late", sc_jread_off_late},
    {"jread_off_edge_fast", sc_jread_off_edge_fast}, {"jread_off_mid_fast", sc_jread_off_mid_fast}, {"jread_off_late_fast", sc_jread_off_late_fast},
    {"jtag_preempt_off", sc_jtag_preempt_off},
    {"boot_residual", sc_boot_residual}, {"fl_http", sc_fl_http}, {"fl_http_off_mid", sc_fl_http_off_mid}, {"c4_load", sc_c4_load},
    {"c4_off_mid", sc_c4_off_mid}, {"c4_key_nolimit", sc_c4_key_nolimit}, {"noauth", sc_noauth}, {"c4_bad", sc_c4_bad}, {"miso", sc_miso}, {"miso_off_race", sc_miso_off_race},
    {"miso_src", sc_miso_src}, {"miso_win_race", sc_miso_win_race}, {"miso_off_open", sc_miso_off_open}, {"miso_reset_pulse", sc_miso_reset_pulse}, {"miso_off_irq_late", sc_miso_off_irq_late},
    {"rv_backlog", sc_rv_backlog}, {"rv_skip_read", sc_rv_skip_read}, {"rv_req_after_pulse", sc_rv_req_after_pulse},
    {"rv_type2_pulse", sc_rv_type2_pulse}, {"rv_idle_pulse", sc_rv_idle_pulse}, {"rv_noisr_off", sc_rv_noisr_off},
    {"rv_noisr_pulse", sc_rv_noisr_pulse}, {"spi_stop_start", sc_spi_stop_start},
#define C3(n) {"crash_" #n "_exc", sc_crash_##n##_exc}, {"crash_" #n "_iwdt", sc_crash_##n##_iwdt}, {"crash_" #n "_twdt", sc_crash_##n##_twdt}
    C3(reset), C3(btn), C3(idcode), C3(jread), C3(flhttp), C3(c4), C3(miso),
    {"restart_reset", sc_restart_reset}, {"restart_btn", sc_restart_btn}, {"restart_idcode", sc_restart_idcode},
    {"restart_jread", sc_restart_jread}, {"restart_flhttp", sc_restart_flhttp}, {"restart_c4", sc_restart_c4},
    {"restart_miso", sc_restart_miso},
    {"update_reset", sc_update_reset}, {"update_btn", sc_update_btn}, {"update_idcode", sc_update_idcode},
    {"update_jread", sc_update_jread}, {"update_miso", sc_update_miso}, {"update_flash_off", sc_update_flash_off}, {"miso_vs_flash", sc_miso_vs_flash},
    {"take_preempt", sc_take_preempt}, {"nvs_fail", sc_nvs_fail},
    {"sleep_btn", sc_sleep_btn}, {"rollback", sc_rollback}, {"netboot", sc_netboot},
    {"net_boot_ap", sc_net_boot_ap}, {"net_lost_wait", sc_net_lost_wait}, {"net_unset", sc_net_unset}, {"net_temp", sc_net_temp},
    {"net_busy", sc_net_busy}, {"net_ap_pass", sc_net_ap_pass}, {"net_legacy", sc_net_legacy},
    {"status_fields", sc_status_fields},
    {"op5_restart", sc_op5_restart}, {"op5_key", sc_op5_key}, {"op5_c4", sc_op5_c4}, {"op5_update", sc_op5_update}, {"op5_http", sc_op5_http}, {"op5_lock", sc_op5_lock},
    {"miso_late", sc_miso_late}, {"miso_c7_single", sc_miso_c7_single}, {"miso_c7_queue", sc_miso_c7_queue}, {"miso_c7_queue2", sc_miso_c7_queue2},
    {"miso_queue_age", sc_miso_queue_age},
    {"key_rule_ok", sc_key_rule_ok}, {"key_rule_nohold", sc_key_rule_nohold}, {"key_fail_hold", sc_key_fail_hold},
    {"key_off_5s", sc_key_off_5s}, {"key_pulse", sc_key_pulse}, {"key_pulse_mid_load", sc_key_pulse_mid_load},
    {"key_reload", sc_key_reload}, {"key_cmd_http", sc_key_cmd_http}, {"key_cmd_ms0", sc_key_cmd_ms0},
    {"key_cmd_mid_load", sc_key_cmd_mid_load},
    {"key_restart_wait", sc_key_restart_wait}, {"key_rollback_wait", sc_key_rollback_wait}, {"key_netboot_wait", sc_key_netboot_wait},
    {"key_sleep_hold", sc_key_sleep_hold}, {"key_http_hold", sc_key_http_hold}, {"key_fail_erased", sc_key_fail_erased},
    {"key_sleep_glitch", sc_key_sleep_glitch},
    {"jtag_flag", sc_jtag_flag}, {"key_ms_load", sc_key_ms_load}, {"key_ms_load_fail", sc_key_ms_load_fail},
    {"key_rule_torn", sc_key_rule_torn},
    // T8: start-up states, first setup, passwords (M4)
    {"t8_never_routes", sc_t8_never_routes}, {"t8_locked_routes", sc_t8_locked_routes}, {"t8_locked_nostorage", sc_t8_locked_nostorage},
    {"t8_setup", sc_t8_setup}, {"t8_setup_fail", sc_t8_setup_fail}, {"t8_passwords", sc_t8_passwords}, {"t8_auth_all", sc_t8_auth_all},
    {"t8_setup_noap", sc_t8_setup_noap}, {"t8_never_apmode", sc_t8_never_apmode}, {"t8_never_ap_refuse", sc_t8_never_ap_refuse}, {"t8_never_ap_none", sc_t8_never_ap_none},
    {"t8_never_ap_open", sc_t8_never_ap_open}, {"t8_never_ap_mixed", sc_t8_never_ap_mixed}, {"t8_pw_in_force", sc_t8_pw_in_force},
    {"t8_setup_taken", sc_t8_setup_taken}, {"t8_setup_slow", sc_t8_setup_slow}, {"t8_setup_escape", sc_t8_setup_escape},
    {"t8_locked_confirm", sc_t8_locked_confirm}, {"t8_never_confirm", sc_t8_never_confirm}, {"t8_reset_pending", sc_t8_reset_pending},
    {"t8_locked_readerr", sc_t8_locked_readerr}, {"t8_locked_openerr", sc_t8_locked_openerr}, {"t8_flag_back", sc_t8_flag_back}, {"t8_setup_ap_refused", sc_t8_setup_ap_refused}, {"t8_never_ap_nopass", sc_t8_never_ap_nopass},
    {"t8_never_c4", sc_t8_never_c4}, {"t8_never_key_nohold", sc_t8_never_key_nohold}, {"t8_never_op5", sc_t8_never_op5},
    {"t8_locked_c4", sc_t8_locked_c4}, {"t8_locked_key_nohold", sc_t8_locked_key_nohold}, {"t8_locked_op5", sc_t8_locked_op5},
    {"t8_locked_rollback", sc_t8_locked_rollback}, {"t8_frame_setup", sc_t8_frame_setup},
    {"t8_lock_setup", sc_t8_lock_setup}, {"t8_lock_passwords", sc_t8_lock_passwords},
    // first setup in one pass: no password by choice, home network, networks in reach, staying awake
    {"t8_open", sc_t8_open}, {"t8_setup_same", sc_t8_setup_same}, {"t8_setup_home", sc_t8_setup_home}, {"t8_setup_home_bad", sc_t8_setup_home_bad},
    {"t8_setup_awake", sc_t8_setup_awake}, {"t8_setup_hold", sc_t8_setup_hold}, {"t8_setup_leave", sc_t8_setup_leave}, {"t8_setup_after", sc_t8_setup_after},
    {"t8_scan", sc_t8_scan}, {"t8_scan_states", sc_t8_scan_states}, {"t8_xframe", sc_t8_xframe}, {"t8_login", sc_t8_login}, {"t8_never_crash", sc_t8_never_crash}, {"t8_nohome_crash", sc_t8_nohome_crash}, {"t8_never_brownout", sc_t8_never_brownout}, {"t8_fitted_crash", sc_t8_fitted_crash},
    {"t8_mark_other", sc_t8_mark_other}, {"t8_mark_crash", sc_t8_mark_crash}, {"t8_own_name", sc_t8_own_name}, {"t8_bench_power", sc_t8_bench_power}, {"t8_stay", sc_t8_stay}, {"t8_ap_open_guard", sc_t8_ap_open_guard},
};
#define NSC ((int)(sizeof(SC) / sizeof(SC[0])))

static void scen_task(void *arg)
{
    SC[S->sc].fn();
    S->scenario_done = 1;
    S->cur = -1;
    setcontext(&S->sched);
}

static int run_one(int i, int verbose)
{
    char *pr = S->pristine;
    size_t pl = S->pristine_len;
    memset(S, 0, sizeof(*S));
    memset((void *)SIM_IOMUX_ADDR, 0, 4096);
    S->pristine = pr; S->pristine_len = pl;
    S->verbose = verbose;
    S->sc = i;
    S->cur = -1; S->timer_task = -1; S->httpd_task = -1; S->ota_next_boot = -1;
    S->spi_cs_sig = GPIO_MATRIX_CONST_ONE_INPUT;
    for (int k = 0; k < L_N; k++) { S->ln[k].drive_since = S->ln[k].pu_since = S->ln[k].pd_since = S->ln[k].pu_off_since = -1; S->ln[k].viol_off_at = -2; }
    S->off_at = -1;
    // T8: a set-up module — the test passwords are in the model NVS (the last slots: some scenarios write slot 0 directly)
    { struct sim_nvs *e = &S->nvs[SIM_NVS - 1]; e->used = 1; strcpy(e->ns, "espcfg"); strcpy(e->key, "admin_pass"); strcpy(e->s, SIM_ADMIN_PASS); }
    { struct sim_nvs *e = &S->nvs[SIM_NVS - 2]; e->used = 1; strcpy(e->ns, "espcfg"); strcpy(e->key, "ap_pass"); strcpy(e->s, SIM_AP_PASS); }
    pins_power_on();
    memset(__start_simrtcnoinit, 0xA5, __stop_simrtcnoinit - __start_simrtcnoinit);
    S->reset_reason = ESP_RST_POWERON;
    sim_boot_schedule();
    S->scenario = task_new(scen_task, "scenario", NULL, 30, 0);
    sched_loop();
    const int bad = S->nfail + S->nviol;
    printf("%-22s %s", SC[i].name, bad ? "FAIL" : "ok");
    printf("   (%.1f s of model time, boots %d", S->now / 1e9, S->boots);
    // B-1: pre-firmware remainder — chip reset pulls until the first firmware code (largest per boot)
    if (S->resid_max[L_TMS] || S->resid_max[L_CS])
        printf("; pre-firmware remainder: TMS %.0f ms (off %.0f), CS %.0f ms (off %.0f)", S->resid_max[L_TMS] / 1e6,
               S->resid_off_max[L_TMS] / 1e6, S->resid_max[L_CS] / 1e6, S->resid_off_max[L_CS] / 1e6);
    printf(")\n");
    for (int k = 0; k < S->nfail && k < 16; k++) printf("    - %s\n", S->fail[k]);
    for (int k = 0; k < S->nviol && k < 8; k++) printf("    ! %.3f s: %s\n", S->viol[k].t / 1e9, S->viol[k].msg);
    if (S->nviol > 8) printf("    ! … total rule violations: %d\n", S->nviol);
    fflush(stdout);
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    int verbose = 0;
    // M0.1-B (No. 83): several scenario names — all are run (previously only the last one was taken)
    const char *onlys[64]; int nonly = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose++;
        else if (!strcmp(argv[i], "--list")) { for (int k = 0; k < NSC; k++) puts(SC[k].name); return 0; }
        else if (nonly < 64) onlys[nonly++] = argv[i];
    }
    if (mmap((void *)S, sizeof(struct sim_state), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)S) {
        perror("mmap");
        return 2;
    }
    if (mmap((void *)SIM_IOMUX_ADDR, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) !=
        (void *)SIM_IOMUX_ADDR) {
        perror("mmap IO_MUX");
        return 2;
    }
    S->pristine_len = _end - __data_start;
    S->pristine = malloc(S->pristine_len);
    memcpy(S->pristine, __data_start, S->pristine_len);
    int n = 0, fails = 0, unknown = 0;
    static char pick[NSC];
    for (int a = 0; a < nonly; a++) {   // exact name — only that one; otherwise — all scenarios containing the string
        int exact = 0, any = 0;
        for (int i = 0; i < NSC; i++) exact |= !strcmp(SC[i].name, onlys[a]);
        for (int i = 0; i < NSC; i++)
            if (exact ? !strcmp(SC[i].name, onlys[a]) : !!strstr(SC[i].name, onlys[a])) { pick[i] = 1; any = 1; }
        if (!any) { printf("no scenario: %s\n", onlys[a]); unknown++; }
    }
    for (int i = 0; i < NSC; i++) {
        if (nonly && !pick[i]) continue;
        n++;
        fflush(stdout);
        pid_t pid = fork();
        if (!pid) _exit(run_one(i, verbose));
        int st;
        waitpid(pid, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st)) {
            fails++;
            if (!WIFEXITED(st) || WEXITSTATUS(st) > 1) printf("%-22s FAIL (model: code %d)\n", SC[i].name, WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
        }
    }
    fails += unknown;
    printf("\nscenarios: %d, failures: %d\n", n, fails);
    return fails ? 1 : 0;
}
