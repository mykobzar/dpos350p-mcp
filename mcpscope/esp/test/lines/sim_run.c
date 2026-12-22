// M0-A: second part of the model — FPGA behind JTAG, scheduler, restarts, scenario API. Included after main.c.

// ================= GW1N-9 FPGA behind JTAG (only what fl_load / jtag_read_op need) =================
enum { TLR, RTI, SDR, CDR, SHDR, E1DR, PDR, E2DR, UDR, SIR, CIR, SHIR, E1IR, PIR, E2IR, UIR };
static struct {
    int st, ir, last_tck;
    uint64_t sr;
    int len;
    uint32_t user, status;
    int data_bits, loaded, w_user;
    int edges;                 // TCK edges with the device on
    int edges_off;             // TCK edges driven with the device off (TCK output = 1 into an unpowered FPGA)
} F;   // in .bss: reset on a model restart of the ESP module — but the FPGA is not the ESP module; so does a copy survive in S->mark? — no:
       // the FPGA state matters in the tests only within one load; on an ESP module restart the TAP is reset (TLR).
#define FS_EDIT BIT(7)
#define FS_ERASED BIT(5)
#define FS_DONE BIT(13)

static int pad_lvl(int p, int dflt)
{
    struct padst s = pad(p);
    return s.drive ? s.level : dflt;
}

static void fpga_reset(void)
{
    F.st = TLR; F.ir = 0x11; F.sr = 0; F.len = 0;
}

// M1-A: pin 6 via the SAMPLE chain (BSDL gw1n_9c_eq176: bit 6 — IOL3B control, 1 = input; bit 7 — IOL3B, package pin 6). Other
// cells: even (control) — 1, odd — 0. In edit mode or with an erased FPGA the pins are not driven: control 1, level 1
// (worst case: a weak pull-up gives 1 at the input but does not hold the power).
static void fp_pin6(int *ctl, int *val)
{
    if ((F.status & FS_EDIT) || S->fp_design == 2) { *ctl = 1; *val = 1; return; }
    *ctl = 0;
    *val = S->fp_design == 1 ? !S->fp_nohold : !S->fp_dropped;
}
static int fp_holds(void) { int c, v; fp_pin6(&c, &v); return !c && v; }
static uint64_t fp_sample(void)
{
    int c, v;
    fp_pin6(&c, &v);
    uint64_t sr = 0x5555555555555555ULL;
    sr &= ~(3ULL << 6);
    sr |= (uint64_t)c << 6 | (uint64_t)v << 7;
    return sr;
}
// Key press with the stock FPGA design — it drops the hold; a release while pin 6 is not holding, with the device on —
// the device powers off (per the ESP module spec): counted (pwr_drop), the model run is not changed (scenarios check the counter).
static void fp_btn_track(void)
{
    const struct padst b = pad(L_GPIO[L_BTN]);
    const int on = b.drive && b.level;
    if (on == S->fp_btn) return;
    if (on) {
        if (!(F.status & FS_EDIT) && S->fp_design == 0) S->fp_dropped = 1;
    } else {
        if (S->dev_on && !fp_holds()) { S->pwr_drop++; S->pwr_drop_at = S->now; }
        if (S->fp_design == 0) S->fp_dropped = 0;
    }
    S->fp_btn = on;
}

static void fpga_tck(void)
{
    const int tck = pad_lvl(L_GPIO[L_TCK], 0);   // 4.7 kOhm to ground
    if (tck == F.last_tck) return;
    F.last_tck = tck;
    if (!tck) return;
    if (!S->dev_on) { F.edges_off++; fpga_reset(); return; }
    F.edges++;
    const int tms = pad_lvl(L_GPIO[L_TMS], 1), tdi = pad_lvl(L_GPIO[L_TDI], 1);
    switch (F.st) {
    case CDR:
        switch (F.ir) {
        case 0x11: F.sr = 0x1100481B; F.len = 32; break;
        case 0x13: F.sr = F.user; F.len = 32; break;
        case 0x41: F.sr = F.status; F.len = 32; break;
        case 0x0A: F.sr = 0; F.len = 32; F.w_user = 1; break;
        case 0x17: F.sr = 0; F.len = 1; F.data_bits = 0; break;
        case 0x01: F.sr = fp_sample(); F.len = 64; S->sample_n++; break;   // M1-A: SAMPLE, the first 64 cells of the chain
        default: F.sr = 0; F.len = 1;
        }
        break;
    case CIR: F.sr = 0x01; F.len = 8; break;
    case SHDR:
        if (F.ir == 0x17) F.data_bits++;
        F.sr = (F.sr >> 1) | ((uint64_t)tdi << (F.len - 1));
        break;
    case SHIR: F.sr = (F.sr >> 1) | ((uint64_t)tdi << 7); break;
    }
    static const int nx[16][2] = {
        [TLR] = {RTI, TLR}, [RTI] = {RTI, SDR}, [SDR] = {CDR, SIR}, [CDR] = {SHDR, E1DR}, [SHDR] = {SHDR, E1DR},
        [E1DR] = {PDR, UDR}, [PDR] = {PDR, E2DR}, [E2DR] = {SHDR, UDR}, [UDR] = {RTI, SDR}, [SIR] = {CIR, TLR},
        [CIR] = {SHIR, E1IR}, [SHIR] = {SHIR, E1IR}, [E1IR] = {PIR, UIR}, [PIR] = {PIR, E2IR}, [E2IR] = {SHIR, UIR}, [UIR] = {RTI, SDR}};
    F.st = nx[F.st][tms];
    if (F.st == TLR) F.ir = 0x11;
    if (F.st == UIR) {
        F.ir = (int)(F.sr & 0xff);
        switch (F.ir) {
        case 0x15: F.status |= FS_EDIT; break;
        case 0x05: if (F.status & FS_EDIT) { F.status |= FS_ERASED; F.status &= ~FS_DONE; F.loaded = 0; S->fp_design = 2; } break;
        case 0x3A:
            F.status &= ~FS_EDIT;
            if (F.loaded && !S->fp_fail) { F.status |= FS_DONE; F.status &= ~FS_ERASED; S->fp_design = 1; }
            break;
        case 0x3C:   // stock FPGA design from the FPGA flash; with the button pressed it drops the hold at once (D/36:275)
            if (S->fp_norestore) break;
            F.status = FS_DONE; F.user = 0x5354; F.loaded = 0; S->fp_design = 0; S->fp_dropped = S->fp_btn; break;
        }
    }
    if (F.st == UDR) {
        if (F.ir == 0x0A && F.w_user) { F.user = (uint32_t)F.sr; F.w_user = 0; }
        if (F.ir == 0x17 && F.data_bits > 0) F.loaded = 1;
    }
}

static int fpga_tdo(void)
{
    if (!S->dev_on) return 0;
    return (F.st == SHDR || F.st == SHIR) ? (int)(F.sr & 1) : 0;
}

// ================= scheduler =================
static void boot_api(const char *name);
static void do_reboot(void);
void app_main(void);
static void main_task_fn(void *arg) { sim_fw_start(); app_main(); }
// B-1: the firmware's early hook (if any) and the IDF startup functions — timed by the startup window
void __wrap_esp_mspi_pin_init(void) __attribute__((weak));
void __real_esp_mspi_pin_init(void) {}
extern sim_init_fn_t __start_siminit[] __attribute__((weak)), __stop_siminit[] __attribute__((weak));
static void boot_stage_hook(void)
{
    if (__wrap_esp_mspi_pin_init) { sim_fw_start(); __wrap_esp_mspi_pin_init(); }
}
static void boot_stage_init(void)
{
    for (sim_init_fn_t *f = __start_siminit; f && f < __stop_siminit; f++) { sim_fw_start(); (*f)(); }
}

static void boot_firmware(void)
{
    S->boots++;
    S->timer_task = task_new(timer_task_fn, "esp_timer", NULL, 22, 1);
    task_new(main_task_fn, "main", NULL, 1, 1);
    fpga_reset();
}

static void sched_loop(void)
{
    for (;;) {
        if (S->reboot_pending) do_reboot();
        if (S->scenario_done) return;
        for (int i = 0; i < SIM_NTASK; i++)
            if (S->t[i].state == T_DEAD) S->t[i].state = T_FREE;
        if (S->t_hook <= S->now) { S->t_hook = SIM_NEVER; boot_stage_hook(); }
        if (S->t_init <= S->now) { S->t_init = SIM_NEVER; boot_stage_init(); }
        if (S->boot_at <= S->now) {
            S->boot_at = SIM_NEVER;
            boot_firmware();
        }
        int best = -1;
        for (int i = 0; i < SIM_NTASK; i++) {
            if (S->t[i].state != T_READY) continue;
            if (best < 0 || S->t[i].prio > S->t[best].prio ||
                (S->t[i].prio == S->t[best].prio && S->t[i].ready_seq < S->t[best].ready_seq)) best = i;
        }
        if (best < 0) {
            int64_t next = S->boot_at;
            if (S->t_hook < next) next = S->t_hook;
            if (S->t_init < next) next = S->t_init;
            for (int i = 0; i < SIM_NTASK; i++)
                if (S->t[i].state == T_BLOCKED && !S->t[i].never_run && S->t[i].wake < next) next = S->t[i].wake;
            if (next == SIM_NEVER) {
                fprintf(stderr, "model: all tasks wait without a timeout (scenario not finished)\n");
                exit(3);
            }
            if (next > S->now) S->now = next;
            lines_track();
            sim_wake_due();
            continue;
        }
        S->cur = best;
        S->t[best].slice_t0 = S->now;
        swapcontext(&S->sched, &S->t[best].ctx);
        S->cur = -1;
    }
}

// ESP module restart: called in a task context (esp_restart, panic, sleep) — switches to the scheduler.
static void sim_reboot(esp_reset_reason_t why)
{
    S->reboot_pending = why;
    S->oe_at_reboot = 0;
    for (int i = 0; i < L_N; i++)
        if (pad(L_GPIO[i]).drive) S->oe_at_reboot |= 1u << i;
    if (S->cur >= 0) S->t[S->cur].state = T_DEAD;
    S->cur = -1;
    setcontext(&S->sched);
}

// B-1: pin state after a digital reset — ESP32-C5 datasheet v1.5, table 2-1, column "After Reset"
// (esp32-c5_datasheet_en.pdf, pp. 19-20): GPIO0 (XTAL_32K_P, RESET) and GPIO1
// (XTAL_32K_N, TDO) — nothing; MTMS (2), MTDI (3, key), MTDO (5, TCK), GPIO6…10 (8 CLK, 9 MISO, 10 MOSI), GPIO13, 23…26
// (23 SDA, 24 SCL, 25 TDI) — IE; MTCK (4, TMS) — IE, WPU; U0TXD (11) — IE, OE; U0RXD (12, CS) — IE, WPU; SPI (15…22) — IE,
// WPU; GPIO27, 28 — IE, WPU. keep_held — held pins (LP, after sleep) keep their latched state.
static void pins_after_reset(int keep_held)
{
    for (int p = 0; p < SIM_NPIN; p++) {
        struct sim_pin keep = S->p[p];
        memset(&S->p[p], 0, sizeof(S->p[p]));
        S->p[p].out_sel = SIG_GPIO_OUT_IDX;
        S->p[p].oen_sel = 1;
        S->p[p].ie = p >= 2;
        S->p[p].pu = p == 4 || p == 12 || (p >= 15 && p <= 22) || p == 27 || p == 28;
        S->p[p].oe = p == 11;
        if (keep_held && keep.hold) { S->p[p].hold = 1; S->p[p].latched = keep.latched; S->p[p].lp_pu = keep.lp_pu; S->p[p].lp_pd = keep.lp_pd; }
    }
    iomux_push_out();   // M0-C: IO_MUX registers — values after reset
}
static void pins_power_on(void) { pins_after_reset(0); }

// Startup window (model, 🟡 estimate from the sources, not measured): ROM + second-stage bootloader (checking a ~1.2 MB image) — 120 ms to
// call_start_cpu0; the first mspi_init call (early hook) — at the same point; PSRAM 8 MB init and test — up to 250 ms
// (ESP_SYSTEM_INIT_FN of the CORE stage); app_main — 300 ms. The figures are model parameters; not measured on the ESP module (M0-A, B-1).
#define BOOT_HOOK_NS (120 * MS)
#define BOOT_INIT_NS (250 * MS)
#define BOOT_MAIN_NS (300 * MS)
static void sim_boot_schedule(void)
{
    S->pre_fw = 1;
    S->reset_at = S->now;
    if (S->sleeping) { S->t_hook = S->t_init = S->boot_at = SIM_NEVER; return; }
    S->t_hook = S->now + BOOT_HOOK_NS;
    S->t_init = S->now + BOOT_INIT_NS;
    S->boot_at = S->now + BOOT_MAIN_NS;
}

static void do_reboot(void)
{
    const esp_reset_reason_t why = S->reboot_pending;
    S->reboot_pending = 0;
    for (int i = 0; i < SIM_NTASK; i++)
        if (S->t[i].fw && S->t[i].state != T_FREE) S->t[i].state = T_FREE;
    S->timer_task = -1;
    S->httpd_task = -1;
    if (S->http_cur) { S->http_cur->lost = 1; S->http_cur->done = 1; sim_wake_waiters(S->http_cur, 1); S->http_cur = NULL; }
    for (int i = 0; i < S->http_nq; i++) { S->http_q[i]->lost = 1; S->http_q[i]->done = 1; sim_wake_waiters(S->http_q[i], 1); }
    S->http_nq = 0;
    // firmware static variables — as after startup; RTC_NOINIT is preserved (garbage on power-up)
    const size_t rl = __stop_simrtcnoinit - __start_simrtcnoinit;
    char rtc[512];
    memcpy(rtc, __start_simrtcnoinit, rl);
    memcpy(__data_start, S->pristine, S->pristine_len);
    if (why == ESP_RST_POWERON) memset(rtc, 0xA5, rl);
    memcpy(__start_simrtcnoinit, rtc, rl);
    for (int i = 0; i < SIM_NOBJ; i++) {
        free(S->o[i].buf);
        memset(&S->o[i], 0, sizeof(S->o[i]));
    }
    memset(S->tm, 0, sizeof(S->tm));
    S->isr_service = 0;
    memset(S->isr_fn, 0, sizeof(S->isr_fn));
    S->pend_irq = 0;
    S->nuris = 0;
    S->spi_init = 0; S->spi_nposted = S->spi_ndone = 0; S->spi_cs_sig = GPIO_MATRIX_CONST_ONE_INPUT;
    S->crit = S->susp = S->in_isr = S->flash_busy = 0;
    if (S->ap_up_at) { S->ap_up_at = 0; S->ap_down_at = S->now; S->ap_clients = 0; }   // M1-B: restart — radio off
    S->sta_now[0] = 0;
    S->reset_reason = why;
    if (S->ota_next_boot >= 0 && why == ESP_RST_SW) {
        if (S->ota_next_boot != S->ota_running) { S->ota_running = S->ota_next_boot; S->ota_pending = 1; }
        S->ota_next_boot = -1;
    }
    if (why == ESP_RST_POWERON || why == ESP_RST_WDT || why == ESP_RST_BROWNOUT || why == ESP_RST_EXT) {
        pins_power_on();         // digital reset (RTC watchdog, brownout, EN): GPIO registers — defaults
    } else if (why == ESP_RST_DEEPSLEEP) {
        // deep sleep: digital domain unpowered — pins without sleep hold are released (assumption ❓: in table 2-1 the column
        // "At Reset" is empty for them), held ones stay as they were; RESET — LP function, input (ext1). On wake-up — dev(): per table 2-1
        for (int p = 0; p < SIM_NPIN; p++) {
            if (S->p[p].hold) continue;
            struct sim_pin keep = S->p[p];
            memset(&S->p[p], 0, sizeof(S->p[p]));
            S->p[p].out_sel = SIG_GPIO_OUT_IDX; S->p[p].oen_sel = 1;
            S->p[p].lp_pu = keep.lp_pu; S->p[p].lp_pd = keep.lp_pd;
        }
        S->p[0].lp_mux = 1; S->p[0].lp_ie = 1;
        S->sleeping = 1;
        S->sleep_at = S->now;
    }
    // CPU and peripherals reset; pins (except power-up and sleep) stay as they were (esp_restart_noos, main.c "crashes")
    for (int p = 0; p < SIM_NPIN; p++) { S->p[p].int_ena = 0; S->p[p].last_in = pin_in(p); }
    lines_track();
    S->boot_api_first[0] = 0;
    sim_boot_schedule();
}

static void boot_api(const char *name)
{
    if (S->cur >= 0 && !strcmp(S->t[S->cur].name, "main") && !S->boot_api_first[0])
        snprintf(S->boot_api_first, sizeof(S->boot_api_first), "%s", name);
}

static void sim_do_panic_check(void)
{
    if (!S->panic_when || S->cur < 0 || !S->t[S->cur].fw || S->in_isr) return;
    if (!S->panic_when()) return;
    S->panic_when = NULL;
    const int k = S->panic_kind;
    S->panic_at = S->now;
    if (k == 2) __wrap_panicHandler(NULL);
    else __wrap_xt_unhandled_exception(NULL);
}

// ================= scenario API (runs in the scenario task, priority 30) =================
static void W(int64_t ns) { sim_block(NULL, ns); }
#define WMS(ms) W((int64_t)(ms) * MS)
#define WUS(us) W((int64_t)(us) * US)

// Hardware reset at the scenario's will (RTC watchdog, brownout, EN button) — the firmware takes no part in it.
static void hw_reset(esp_reset_reason_t why)
{
    S->oe_at_reboot = 0;
    for (int i = 0; i < SIM_NTASK; i++)
        if (S->t[i].fw && S->t[i].state != T_FREE) S->t[i].state = T_FREE;
    S->reboot_pending = why;
    W(1);
}


static void dev(int on)
{
    S->dev_on = on;
    pins_changed();
    if (on && S->sleeping) {
        S->sleeping = 0;
        pins_after_reset(1);              // wake-up: digital reset, held (LP) pins stay as they were
        pins_changed();
        sim_boot_schedule();
    }
}

static int http(int method, const char *uri_q, const void *body, size_t blen, char **resp)
{
    if (resp) *resp = NULL;
    if (S->httpd_task < 0 || S->t[S->httpd_task].state == T_FREE) return 0;
    struct sim_http_req *q = calloc(1, sizeof(*q));
    const char *qm = strchr(uri_q, '?');
    snprintf(q->uri, sizeof(q->uri), "%.*s", qm ? (int)(qm - uri_q) : (int)strlen(uri_q), uri_q);
    snprintf(q->query, sizeof(q->query), "%s", qm ? qm + 1 : "");
    q->r.method = method; q->r.uri = q->uri; q->r.content_len = blen; q->r.handle = (httpd_handle_t)1;
    q->body = body; q->body_len = blen; q->auth = 1;
    S->http_q[S->http_nq++] = q;
    sim_wake_waiters(&S->http_q, 1);
    const int64_t end = S->now + 60 * SEC;
    while (!q->done && S->now < end) sim_block(q, end - S->now);
    const int st = q->lost || !q->done ? 0 : q->status;
    if (resp && q->resp) *resp = q->resp; else free(q->resp);
    if (q->done) free(q);   // not ready — the request stays with HTTP (a leak is acceptable in the test)
    return st;
}
#define GET(u) http(HTTP_GET, (u), NULL, 0, NULL)
#define POST(u) http(HTTP_POST, (u), NULL, 0, NULL)

// SPI: a transfer from the CPU. Returns 0 — frame lost (no transfer queued on the slave, or SPI2 CS not on the CS pin).
static int spi_xfer(const void *tx, size_t n, uint8_t *miso)
{
    if (S->dev_on) S->last_xfer = S->now;   // M0.2 (S-7): any CPU transfer, including one not accepted by the ESP module
    struct padst m = pad(L_GPIO[L_MISO]);
    const int win = m.drive && S->p[L_GPIO[L_MISO]].out_sel == spi_periph_signal[SPI2_HOST].spiq_out;
    if (!S->spi_init || S->spi_cs_sig != (uint32_t)L_GPIO[L_CS] || !S->spi_nposted || !S->dev_on) {
        S->spi_lost++;
        if (miso) memset(miso, 0xff, n);
        return 0;
    }
    spi_slave_transaction_t *t = S->spi_posted[0];
    memmove(S->spi_posted, S->spi_posted + 1, --S->spi_nposted * sizeof(S->spi_posted[0]));
    size_t cap = t->length / 8;
    if (miso) {
        if (win && t->tx_buffer) memcpy(miso, t->tx_buffer, n < cap ? n : cap);
        else memset(miso, 0xff, n);
    }
    if (t->rx_buffer) {
        memset(t->rx_buffer, 0, cap);
        if (tx) memcpy(t->rx_buffer, tx, n < cap ? n : cap);
    }
    t->trans_len = n * 8;
    spi_trans_end(t);           // M0.2: post_trans_cb — at the end of the transfer, before the result is handed out (spi_slave.c:728-734)
    S->spi_done[S->spi_ndone++] = t;
    spi_setup_head();           // M0.1-B: the same SPI2 handler arms the next transfer (spi_slave.c:728-793)
    sim_wake_waiters(&S->spi_done, 1);
    if (S->off_after_xfer) { S->off_after_xfer = 0; S->dev_on = 0; pins_changed(); }
    if (S->pulse_after_xfer) { S->pulse_after_xfer = 0; S->dev_on = 0; pins_changed(); S->dev_on = 1; pins_changed(); }
    W(20 * US);                 // transfer and processing
    return 1;
}

// DSL1 frame: magic, number, kind, length, data, CRC-32 of the data; the length is a multiple of 32
static uint32_t s_frame_seq_unused;
static int spi_frame(uint32_t seq, uint32_t type, const void *data, uint32_t len, int corrupt)
{
    uint8_t f[8192];
    memset(f, 0, sizeof(f));
    uint32_t h[4] = {0x314c5344u, seq, type, len};
    memcpy(f, h, 16);
    if (len) memcpy(f + 16, data, len);
    uint32_t c = esp_rom_crc32_le(0, f + 16, len);
    if (corrupt == 1) f[0] ^= 1;                // magic
    if (corrupt == 2) c ^= 0x80;                // CRC
    if (corrupt == 3) { uint32_t bad = 9000; memcpy(f + 12, &bad, 4); }   // length
    memcpy(f + 16 + len, &c, 4);
    size_t n = (len + 20 + 31) / 32 * 32;
    return spi_xfer(f, n, NULL);
}
// Reading the reply: a dummy transfer, then the read (sl_task: s_sl_skip = 1)
static int spi_reply(uint8_t *buf, size_t n)
{
    uint8_t z[64] = {0};
    spi_xfer(z, 32, NULL);
    return spi_xfer(NULL, n, buf);
}

static int line_drive(int l) { return pad(L_GPIO[l]).drive; }
static int line_pu(int l) { return pad(L_GPIO[l]).pu; }
static int any_drive(void)
{
    int m = 0;
    for (int i = 0; i < L_N; i++) if (line_drive(i)) m |= 1 << i;
    return m;
}
static int drive_episodes(void)
{
    int n = 0;
    for (int i = 0; i < L_N; i++) n += S->ln[i].drive_n;
    return n;
}
static void episodes_reset(void)
{
    for (int i = 0; i < L_N; i++) { S->ln[i].drive_n = 0; S->ln[i].drive_max = 0; S->ln[i].pu_off_max = 0; }
}
