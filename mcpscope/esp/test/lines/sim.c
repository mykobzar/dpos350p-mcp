// M0-A: ESP32-C5 model for the lines test on the PC (per the ESP module spec). The firmware (main/main.c with all included .c files)
// is built together with this file as one translation unit; IDF is stubbed (fake/fake_idf.h), the behaviour of functions that change
// pins follows the ESP-IDF 5.5.6 sources (~/esp/esp-idf-v5.5, references at the functions). Time is model time (ns), FreeRTOS tasks are
// coroutines (ucontext) with priorities and preemption at points where time advances, the GPIO interrupt fires immediately on a level
// change (unless in a critical section). An ESP module restart restores the executable's .data/.bss from a snapshot taken at start
// (firmware static variables "as after startup"), except RTC_NOINIT; pins — according to the kind of restart.
// All mutable model state lives in area S at a fixed address (survives the .data/.bss restore).
#define _GNU_SOURCE
#include <ucontext.h>
#include <sys/mman.h>
#include <unistd.h>
#include <setjmp.h>
#include <sys/wait.h>
#include "fake_idf.h"

#define SIM_NPIN 29
#define SIM_NTASK 48
#define SIM_NTIMER 32
#define SIM_NOBJ 64
#define SIM_STACK (512 * 1024)
#define SIM_NVS 64
#define NS 1LL
#define US 1000LL
#define MS 1000000LL
#define SEC 1000000000LL
// M0-C (M0-A review, M-1): JTAG outputs after RESET = 0 are turned off by the RESET interrupt — tolerance 100 us (critical sections);
// previously (S-1 M0-A) — one jtag_read_op check step, 38.4 ms. The end of the operation itself — scenarios jread_off_* (S-2).
#define JTAG_OFF_TOL (100 * 1000LL)
// M0.1 (No. 80, Lin-7 "MISO is not driven"): MISO after RESET = 0 is released by the RESET interrupt — the same tolerance as JTAG;
// previously 20.2 ms (the window was closed only by a timer).
#define MISO_OFF_TOL JTAG_OFF_TOL
#define C7_FREE_NS (3025 * MS)    // M0.2: per the loader spec, the loader considers the window closed 3000 + 25 ms after the last transfer
#define SIM_NEVER INT64_MAX

// ---------- pins ----------
struct padst { uint8_t drive, level, pu, pd, ie; };
struct sim_pin {
    uint8_t ie, oe, out, od, pu, pd, oen_sel;
    uint16_t out_sel;
    uint8_t lp_mux, lp_ie, lp_oe, lp_pu, lp_pd, hold;
    uint8_t int_type, int_ena;
    struct padst latched;
    uint8_t last_in;
};
// Lines to the device (per the board spec) — numbers from pins.h (C5)
enum { L_RESET, L_CS, L_CLK, L_MOSI, L_MISO, L_TCK, L_TMS, L_TDI, L_TDO, L_BTN, L_SDA, L_SCL, L_N };
static const char *const L_NAME[L_N] = {"RESET", "CS", "CLK", "MOSI", "MISO", "TCK", "TMS", "TDI", "TDO", "BTN", "SDA", "SCL"};
static const int L_GPIO[L_N] = {0, 12, 8, 10, 9, 5, 4, 25, 1, 3, 23, 24};
struct sim_line {
    int64_t drive_since, pu_since, pd_since;   // -1 — none
    int64_t drive_max, pu_off_max;             // longest output duration; of a pull-up with the device off
    int drive_n;                               // output episodes
    int drive_level;                           // level in the current episode
    int64_t pu_off_since;                      // pull-up while the RESET line = 0 (device off)
    int64_t viol_off_at;                       // for which power-off the "driven after power-off" violation was already reported
    int gpio_lvl;                              // M0.1: an episode "MISO is an output at the GPIO register level" is in progress
    int c7_flag;                               // M0.2: the S-7 violation was already reported in this MISO episode
};

// T8: the firmware has no compiled-in passwords. These are the passwords of the model only (not real ones): run_one() puts them into
// the model NVS before every scenario, so that the module starts SET UP, and the model HTTP client logs in with them.
#define SIM_ADMIN_USER "admin"
#define SIM_ADMIN_PASS "test-admin-pass"
#define SIM_AP_PASS    "test-ap-pass"

// ---------- tasks ----------
enum { T_FREE, T_READY, T_BLOCKED, T_DEAD };
struct sim_task {
    ucontext_t ctx;
    char *stack;
    char name[16];
    int prio, state, fw, never_run;
    int64_t wake, slice_t0;
    uint64_t ready_seq;
    void *wait;
    int timedout;
    TaskFunction_t fn;
    void *arg;
};
struct sim_timer {
    int used, armed, periodic, skip;
    int64_t due, period;
    esp_timer_cb_t cb;
    void *arg;
    char name[16];
};
enum { O_FREE, O_QUEUE, O_MUTEX };
struct sim_obj {
    int kind, n, sz, head, cnt;
    uint8_t *buf;
};
struct sim_nvs { char ns[16], key[16]; int type; int32_t i; char s[96]; int used; };
struct sim_http_req {
    httpd_req_t r;
    char uri[96], query[128];
    const char *body;
    size_t body_len, body_pos;
    int auth;
    const char *auth_user, *auth_pass;   // T8: NULL — the test admin name and password
    const char *auth_raw;                // T8: the Authorization header value as it is (not NULL — used instead of user and password)
    const char *host, *origin;           // the Host and Origin header values (NULL — the header is absent, as from a plain tool)
    const char *cookie;                  // the Cookie header value (NULL — absent)
    int stall;                           // T8: 1 — after stall_at bytes of the body the client is silent; 2 — it sends one byte per trickle_ms
    size_t stall_at;
    int trickle_ms;
    int status;
    char *resp;
    size_t resp_len;
    int done, lost;
};
struct sim_uri { char uri[48]; int method; esp_err_t (*h)(httpd_req_t *); };
struct sim_viol { int64_t t; char msg[300]; };

struct sim_state {
    // time and tasks
    int64_t now;
    struct sim_task t[SIM_NTASK];
    int cur;                       // -1 — scheduler
    ucontext_t sched;
    int crit, susp, in_isr, flash_busy;
    uint64_t seq;
    int reboot_pending;
    esp_reset_reason_t reset_reason;
    int64_t boot_at;               // start app_main at this time (SIM_NEVER — no)
    int boots;
    int sleeping;
    int scenario;                  // scenario task number
    int scenario_done;
    // timers, objects
    struct sim_timer tm[SIM_NTIMER];
    int timer_task;
    struct sim_obj o[SIM_NOBJ];
    // pins
    struct sim_pin p[SIM_NPIN];
    int dev_on;                    // device on: RESET = 1 from outside
    struct sim_line ln[L_N];
    int pend_irq;                  // pending GPIO interrupts (mask)
    gpio_isr_t isr_fn[SIM_NPIN];
    void *isr_arg[SIM_NPIN];
    int isr_service;
    // violations
    int nviol;
    struct sim_viol viol[64];
    int quiet;
    // SPI slave
    int spi_init, spi_bad_pins;
    spi_slave_transaction_t *spi_posted[16];
    int spi_nposted;
    spi_slave_transaction_t *spi_done[16];
    int spi_ndone;
    uint32_t spi_cs_sig;            // what is connected to SPI2 CS (GPIO number or a constant)
    int spi_lost;
    // HTTP
    struct sim_uri uris[64];
    int nuris, httpd_task;
    struct sim_http_req *http_q[8];
    int http_nq;
    struct sim_http_req *http_cur;
    // NVS, OTA (flash — survives a restart)
    struct sim_nvs nvs[SIM_NVS];
    int ota_running;               // 0 — ota_0, 1 — ota_1
    int ota_pending;               // new image waits for confirmation
    int ota_next_boot;
    // panic on a condition
    int (*panic_when)(void);
    int panic_kind;                // 1 exception, 2 interrupt (interrupt watchdog), 3 task watchdog
    int panics;
    // restart information
    int restarts_sw, deep_sleeps;
    int64_t sleep_at;
    uint32_t oe_at_reboot;         // GPIO_ENABLE at the moment of restart (after release)
    char log_last[200];
    int verbose;
    // .data/.bss snapshot
    char *pristine;
    size_t pristine_len;
    // arbitrary scenario marks
    int64_t mark, panic_at;
    char boot_api_first[40];
    int spi_fail;
    int flash_dev_off;
    uint32_t iomux_shadow[64];     // M0-C (S-1): the last value the model wrote into the IO_MUX registers
    int iomux_direct;              // direct firmware writes to IO_MUX
    int nvs_fail;                  // M0-C (M-3): NVS writes fail
    void (*pre_flash_hook)(void);  // M0-C (M-2): call at the start of the next flash write (the task writing flash is preempted)
    int64_t flash_pause_max;       // longest single flash-write pause (cache off), ns — S-3
    int flash_ops;                 // update in progress (between esp_ota_begin and the end) — for the scenario
    int (*off_when)(void);
    void (*adv_hook)(void);
    slave_transaction_cb_t spi_setup_cb;   // M0.1-B: slave post_setup_cb
    slave_transaction_cb_t spi_trans_cb;   // M0.2: slave post_trans_cb (end of transfer, spi_slave.c:728-730)
    int64_t last_xfer;             // M0.2 (S-7): time of the last CPU transfer (0 — none)
    int64_t miso_after_xfer_max;   // M0.2: the largest "MISO driven this long after the last CPU transfer", ns
    int c7_viol;                   // M0.2: MISO driven later than 3025 ms after the last transfer (the loader considers the line free)
    int64_t sl_stall_ns;           // M0.2: the link task processes each frame slowly: this much per esp_rom_crc32_le
    int sl_stall_n;                // M0.2: how many more times to delay (−1 — unlimited)
    int pulse_after_xfer;
    int64_t irq_hold_until;        // M0.1-B (B2-1 review): GPIO interrupts do not enter until this moment — the status bit has not reached the CPU yet          // M0.1-B: RESET pulse right after the end of the next transfer, before the task collects the result        // M0.1-B: call on every task time advance (before interrupts and preemption)
    int off_after_xfer;
    int miso_gpio_n;               // M0.1 (No. 71): how many times MISO drove the pin at the GPIO register level (out_sel = GPIO)
    // B-1: pre-firmware window (ROM, second-stage bootloader, IDF startup up to the first firmware code touching the pins)
    int pre_fw;                    // pre-firmware window in progress
    int64_t reset_at, t_hook, t_init, off_at;
    int64_t resid_max[L_N], resid_off_max[L_N];   // pull-up in the pre-firmware window (longest per boot), and of that — with the device off
    int resid_boots;
    int dev_on_prev;            // power the device off right after a frame transfer, before the ESP module processes it         // power the device off at the moment the condition becomes true (checked on pin changes)             // 1 — power the device off in the middle of the next flash write; 2 — off                  // spi_slave_initialize will return an error (driver failure path)
    // M1-A: FPGA pin 6 (power hold, per the power and ESP module specs) — the FPGA state survives an ESP module restart
    int fp_design;                 // 0 — stock (from the FPGA flash), 1 — own design loaded (Done), 2 — erased / not loaded
    int fp_dropped;                // stock design dropped the hold: button (key) pressed with the stock FPGA design (D/36:275)
    int fp_nohold;                 // own FPGA design does not hold pin 6 (faulty build) — scenario
    int fp_fail;                   // 0x3A does not give Done (load fails after erase: "not done") — scenario
    int fp_norestore;              // 0x3C does not restore the stock design (the FPGA stays erased) — scenario
    int fp_btn;                    // key pressed (last state, for edges)
    int pwr_drop;                  // key released while pin 6 was not holding power and the device was on (the device powers off)
    int64_t pwr_drop_at;
    int sample_n;                  // SAMPLE reads (IR 0x01)
    // M1-B: Wi-Fi air — the outside world (survives an ESP module restart); driver state — the static variables below
    struct { char ssid[33], pass[65]; int up; } air[4];
    int ap_clients;                // clients on the ESP module access point while it is on air
    int ap_up_n, ap_open_n, sta_up_n, sta_tries;   // access point episodes; access point on air without a password (S6); connections; attempts
    int64_t ap_up_at, ap_down_at;  // start of the current access point episode (0 — no access point); end of the last one
    char sta_now[33];              // which network the ESP module is connected to ("" — none)
    // T8: start-up states. The model NVS is seeded with the test passwords before every scenario (run_one), as a set-up module.
    int nvs_down;                  // nvs_flash_init fails and the storage cannot be opened (LOCKED without storage)
    int nvs_erased_n;              // nvs_flash_erase calls (the firmware never erases the storage at start)
    int nvs_writes;                // successful writes of string keys
    int nvs_erases;                // erases of a key that was there
    int tcp_tasks, rst_tasks;      // "dpostcp" tasks created (port 5350); restart_later tasks
    int wifi_inits, mdns_inits;
    int nvs_fail_at;
    int in_hook;                   // pre_flash_hook is running
    // return 2 of A2
    int http_rcv_s;                // receive timeout the firmware set on the HTTP socket, s (0 — the server's own, 30)
    char nvs_rd_err[16];           // nvs_get_str of this key fails with an error that is not "not found"
    int wifi_noinit;               // Wi-Fi driver calls made although esp_wifi_init was never called
    char nvs_open_err[16];         // nvs_open of this namespace fails with an error that is not "not found"
    int ap_mode_down;              // 1 — the driver silently takes WPA2 where WPA2/WPA3 mixed was asked for; 2 — it silently takes an open network for any mode; 3 — it keeps the mode and drops the password
    int ap_cfg_refuse;             // esp_wifi_set_config for the access point fails: 1 — for the mixed mode only; 2 — for every mode
    int ap_cfg_sets;               // esp_wifi_set_config calls for the access point
    // first setup: the search for networks. The air of the search is separate from air[] (names of other people's networks, any bytes)
    struct { uint8_t ssid[33]; int rssi, open; } scan_air[48];
    int scan_air_n;
    int scan_ms;                   // how long the driver takes for one search (0 — 6000)
    int scan_refuse;               // esp_wifi_scan_start fails
    int scan_stop_event;           // esp_wifi_scan_stop is followed by a WIFI_EVENT_SCAN_DONE (the driver may or may not send one)
    int scan_starts, scan_stops, scan_blocking, scan_double, scan_done_n;   // calls; blocking calls; a start while one runs; ended searches
    int scan_held;                 // the driver holds a result list that was not taken or cleared (a leak if it stays)
    int mac_tail;                  // 1 — the last two bytes of the MAC are 3F 9A (letters in the names), else 11 11
    char http_set_cookie[128];     // the Set-Cookie value of the last reply that set one
    int http_challenges;           // replies with WWW-Authenticate (a browser would show its own login window)
    char mdns_own[24];             // the delegated mDNS host name and its address (0 — none)
    uint32_t mdns_own_ip;
    int mdns_own_sets;
    uint32_t rnd;                  // state of the model's random numbers
    char http_xfo[16];             // the X-Frame-Options value of the last reply that set one
    int scan_at_busy;              // a search was running at a moment the scenario marked as protected (sim_scan_running)
    int nfail;
    char fail[16][400];
    int sc;                        // scenario number
};
#define S ((struct sim_state *)0x5e0000000000ULL)

extern char __data_start[], _end[];
extern char __start_simrtcnoinit[], __stop_simrtcnoinit[];

static void sim_fail(int line, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sim_fail(int line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (S->nfail < 16) {
        int k = snprintf(S->fail[S->nfail], sizeof(S->fail[0]), "line %d, %.3f s: ", line, S->now / 1e9);
        vsnprintf(S->fail[S->nfail] + k, sizeof(S->fail[0]) - k, fmt, ap);
    }
    S->nfail++;
    va_end(ap);
}
#define EXPECT(c, ...) do { if (!(c)) sim_fail(__LINE__, __VA_ARGS__); } while (0)
static void sim_viol(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sim_viol(const char *fmt, ...)
{
    if (S->quiet) return;
    va_list ap;
    va_start(ap, fmt);
    if (S->nviol < 64) {
        S->viol[S->nviol].t = S->now;
        vsnprintf(S->viol[S->nviol].msg, sizeof(S->viol[0].msg), fmt, ap);
        if (S->verbose) fprintf(stderr, "  ! %.3f ms: %s\n", S->now / 1e6, S->viol[S->nviol].msg);
    }
    S->nviol++;
    va_end(ap);
}

// ================= pins =================
static void sim_irq_run(void);
static void sim_do_panic_check(void);
static void fpga_tck(void);
static int fpga_tdo(void);
static void fp_btn_track(void);
static void boot_api(const char *name);
static int line_of(int gpio)
{
    for (int i = 0; i < L_N; i++)
        if (L_GPIO[i] == gpio) return i;
    return -1;
}

static struct padst pad(int p)
{
    struct sim_pin *x = &S->p[p];
    if (x->hold) return x->latched;
    struct padst s = {0};
    if (x->lp_mux) {
        s.drive = x->lp_oe; s.level = 0; s.pu = x->lp_pu; s.pd = x->lp_pd; s.ie = x->lp_ie;
        return s;
    }
    const int periph = x->out_sel != SIG_GPIO_OUT_IDX && !x->oen_sel;
    s.drive = periph ? 1 : x->oe;
    s.level = periph ? 1 : x->out;                // peripheral level unknown — assume 1 (worst case for a powered-off device)
    if (x->od && s.level) s.drive = 0;
    s.pu = x->pu; s.pd = x->pd; s.ie = x->ie;
    return s;
}

static int ext_level(int p)
{
    if (p == L_GPIO[L_RESET]) return S->dev_on;
    if (p == L_GPIO[L_CS]) return S->dev_on;       // CPU CS idle = 1 (NOR not selected)
    if (p == L_GPIO[L_TDO]) return fpga_tdo();
    return 0;
}

static int pin_in(int p)
{
    struct padst s = pad(p);
    if (!s.ie) return 0;                           // gpio_ll_get_level: input disabled — 0 (hal/esp32c5 gpio_ll.h:365)
    if (s.drive) return s.level;
    return ext_level(p);
}



// Tracking of the per-line rules: called on every pin change and on time advance.
static void lines_track(void)
{
    const int64_t now = S->now;
    if (S->dev_on_prev && !S->dev_on) S->off_at = now;
    S->dev_on_prev = S->dev_on;
    for (int i = 0; i < L_N; i++) {
        struct sim_line *l = &S->ln[i];
        struct padst s = pad(L_GPIO[i]);
        // output
        if (s.drive && l->drive_since < 0) {
            l->drive_since = now; l->drive_n++; l->drive_level = s.level;
            if (i == L_CS || i == L_CLK || i == L_MOSI || i == L_TDO || i == L_SDA || i == L_SCL)
                sim_viol("Lin-6: %s became an output", L_NAME[i]);
            if (i == L_RESET && s.level) sim_viol("reset: 1 driven on RESET (may only be pulled to ground)");
            if ((i == L_TCK || i == L_TMS || i == L_TDI || i == L_MISO) && !S->dev_on)
                sim_viol("Lin-7: %s driven with the device off (RESET = 0)", L_NAME[i]);
        } else if (s.drive && i == L_RESET && s.level) {
            sim_viol("reset: 1 driven on RESET");
        }
        // M0.1 (No. 71, per the board spec): MISO is driven only by the SPI2 signal, never at the GPIO register level (out_sel = GPIO with
        // the output enabled). Hold is a latch, not a signal selection: not counted.
        if (i == L_MISO && s.drive && !S->p[L_GPIO[i]].hold && !S->p[L_GPIO[i]].lp_mux &&
            S->p[L_GPIO[i]].out_sel == SIG_GPIO_OUT_IDX) {
            if (!l->gpio_lvl) { S->miso_gpio_n++; sim_viol("No. 71: MISO — output at the GPIO register level (%d)", s.level); }
            l->gpio_lvl = 1;
        } else if (i == L_MISO) {
            l->gpio_lvl = 0;
        }
        // S-1: driving JTAG/MISO after the device powers off — no longer than one check step
        if (s.drive && !S->dev_on && S->off_at >= 0) {
            const int64_t tol = i == L_MISO ? MISO_OFF_TOL : (i == L_TCK || i == L_TMS || i == L_TDI) ? JTAG_OFF_TOL : -1;
            if (tol >= 0 && now - S->off_at > tol && !(l->viol_off_at == S->off_at)) {
                l->viol_off_at = S->off_at;
                sim_viol("Lin-7: %s driven %.2f ms after device power-off (tolerance %.1f ms)", L_NAME[i], (now - S->off_at) / 1e6, tol / 1e6);
            }
        }
        if (l->drive_since >= 0) {
            int64_t d = now - l->drive_since;
            if (i == L_MISO && d > 20 * MS + 200 * US && l->drive_max <= 20 * MS + 200 * US)
                sim_viol("Lin-6: MISO window longer than 20 ms");
            if (d > l->drive_max) l->drive_max = d;
            if (!s.drive) l->drive_since = -1;
        }
        // M0.2 (S-7, per the loader spec): the loader considers the window closed 3000 + 25 ms after its last transfer —
        // ESP module MISO later than that drives a line the loader has already handed to the NOR.
        if (i == L_MISO && s.drive && S->last_xfer > 0) {
            const int64_t a = now - S->last_xfer;
            if (a > S->miso_after_xfer_max) S->miso_after_xfer_max = a;
            if (a > C7_FREE_NS && !l->c7_flag) {
                l->c7_flag = 1; S->c7_viol++;
                sim_viol("S-7: MISO driven %.1f ms after the last CPU transfer (the loader considers the line free after %.0f ms)",
                         a / 1e6, C7_FREE_NS / 1e6);
            }
        } else if (i == L_MISO) {
            l->c7_flag = 0;
        }
        // pulls (in the pre-firmware window they are not judged but measured — sim_fw_start)
        if (S->pre_fw) continue;
        if (s.pu && l->pu_since < 0) l->pu_since = now;
        if (!s.pu) {
            if (l->pu_since >= 0 && now > l->pu_since) {
                const int ok = i == L_TMS || ((i == L_TCK || i == L_TDI) && S->ln[i].drive_since >= 0);
                if (!ok) sim_viol("pull-up on %s (%.3f ms)", L_NAME[i], (now - l->pu_since) / 1e6);
            }
            l->pu_since = -1;
        } else if (now > l->pu_since && !(i == L_TMS || ((i == L_TCK || i == L_TDI) && l->drive_since >= 0))) {
            sim_viol("pull-up on %s", L_NAME[i]);
            l->pu_since = now;     // one message per episode
        }
        if (s.pd && l->pd_since < 0) l->pd_since = now;
        if (!s.pd) l->pd_since = -1;
        else if (now > l->pd_since && !(i == L_TCK || i == L_BTN)) {
            sim_viol("pull-down on %s", L_NAME[i]);
            l->pd_since = now;
        }
        // Lin-7: pull-up with the device off
        if (s.pu && !S->dev_on && i != L_BTN) {
            if (l->pu_off_since < 0) l->pu_off_since = now;
            const int64_t d = now - l->pu_off_since;
            if (d > l->pu_off_max) l->pu_off_max = d;
        } else {
            l->pu_off_since = -1;
        }
    }
}

// The first firmware code touching the pins (early hook or app_main): end of the pre-firmware window. Pulls present in the window are
// residual (measured); after that — the usual rules.
static void sim_fw_start(void)
{
    if (!S->pre_fw) return;
    S->pre_fw = 0;
    S->resid_boots++;
    for (int i = 0; i < L_N; i++) {
        struct padst s = pad(L_GPIO[i]);
        if (s.pu) {
            const int64_t d = S->now - S->reset_at;
            if (d > S->resid_max[i]) S->resid_max[i] = d;
            if (!S->dev_on) {
                const int64_t d0 = S->now - (S->off_at > S->reset_at ? S->off_at : S->reset_at);
                if (d0 > S->resid_off_max[i]) S->resid_off_max[i] = d0;
            }
        }
        S->ln[i].pu_since = S->ln[i].pd_since = S->ln[i].pu_off_since = -1;
    }
}

// M0-C (S-1): IO_MUX registers (fake_idf.h) ↔ model pin state. A direct firmware write (a value ≠ the last one
// written by the model) is carried into the pin's pulls and input and counted (S->iomux_direct); after every change the model
// writes its state back.
#define SIM_IOMUX ((volatile uint32_t *)SIM_IOMUX_ADDR)
static void iomux_pull_in(void)
{
    for (int p = 0; p < SIM_NPIN; p++) {
        const uint32_t v = SIM_IOMUX[p], o = S->iomux_shadow[p];
        if (v == o) continue;
        (void)o;   // the model writes pulls and input only after iomux_pull_in (in each function) — the register value here is newer
        S->p[p].pd = v >> 7 & 1; S->p[p].pu = v >> 8 & 1; S->p[p].ie = v >> 9 & 1;
        S->iomux_shadow[p] = v;
        S->iomux_direct++;
    }
}
static void iomux_push_out(void)
{
    for (int p = 0; p < SIM_NPIN; p++) {
        const uint32_t v = (SIM_IOMUX[p] & ~0x380u) | (uint32_t)S->p[p].pd << 7 | (uint32_t)S->p[p].pu << 8 | (uint32_t)S->p[p].ie << 9;
        SIM_IOMUX[p] = v;
        S->iomux_shadow[p] = v;
    }
}
static void pins_changed(void)
{
    iomux_pull_in();
    // edges for interrupts
    for (int p = 0; p < SIM_NPIN; p++) {
        const int v = pin_in(p);
        if (v != S->p[p].last_in) {
            const int t = S->p[p].int_type;
            if (S->p[p].int_ena && (t == GPIO_INTR_ANYEDGE || (t == GPIO_INTR_POSEDGE && v) || (t == GPIO_INTR_NEGEDGE && !v)))
                S->pend_irq |= 1 << p;
            S->p[p].last_in = v;
        }
    }
    fpga_tck();
    fp_btn_track();                // M1-A: FPGA pin 6 and the key
    // M0.1: conditional power-off — right after this pin change: the change is first accounted with the device on (otherwise
    // an output enabled at the same instant the device powers off would count as started after power-off), then the device powers off.
    if (S->off_when && S->off_when()) { S->off_when = NULL; lines_track(); S->dev_on = 0; pins_changed(); return; }
    lines_track();
    iomux_push_out();
    sim_irq_run();
    sim_do_panic_check();
}

static void pin_hold(int p, int on)
{
    if (on && !S->p[p].hold) {
        S->p[p].hold = 0;
        S->p[p].latched = pad(p);
        S->p[p].hold = 1;
    } else if (!on) {
        S->p[p].hold = 0;
    }
}

gpio_dev_t GPIO;
const spi_signal_conn_t spi_periph_signal[3] = {{0}, {.spiclk_in = 63, .spid_in = 64, .spiq_out = 65, .spics_in = 68}, {0}};

uint32_t sim_reg_read(uint32_t a)
{
    uint32_t v = 0;
    for (int p = 0; p < SIM_NPIN; p++) {
        int b = 0;
        if (a == GPIO_ENABLE_REG) b = S->p[p].oe;
        else if (a == GPIO_OUT_REG) b = S->p[p].out;
        else if (a == GPIO_IN_REG) b = pin_in(p);
        else { fprintf(stderr, "REG_READ 0x%x is not modelled\n", a); abort(); }
        v |= (uint32_t)b << p;
    }
    return v;
}

void sim_reg_write(uint32_t a, uint32_t v)
{
    for (int p = 0; p < SIM_NPIN; p++) {
        if (!(v & (1u << p))) continue;
        if (a == GPIO_OUT_W1TS_REG) S->p[p].out = 1;
        else if (a == GPIO_OUT_W1TC_REG) S->p[p].out = 0;
        else if (a == GPIO_ENABLE_W1TS_REG) S->p[p].oe = 1;
        else if (a == GPIO_ENABLE_W1TC_REG) S->p[p].oe = 0;
        else { fprintf(stderr, "REG_WRITE 0x%x is not modelled\n", a); abort(); }
    }
    pins_changed();
}

static int valid(int p) { return p >= 0 && p < SIM_NPIN; }
bool rtc_gpio_is_valid_gpio(gpio_num_t p) { return p >= 0 && p <= 6; }   // C5: LP GPIO 0..6 (SOC_RTCIO_PIN_COUNT 7)

// rtc_io.c:66-86 rtc_gpio_deinit: pin function — digital (LP_AON.gpio_mux_sel), LP registers untouched (LP IO not in use)
esp_err_t rtc_gpio_deinit(gpio_num_t p)
{
    if (!rtc_gpio_is_valid_gpio(p)) return ESP_ERR_INVALID_ARG;
    S->p[p].lp_mux = 0;
    pins_changed();
    return ESP_OK;
}
// rtc_io.c:250 → rtcio_ll_force_hold_disable (LP_AON.gpio_hold0)
esp_err_t rtc_gpio_hold_dis(gpio_num_t p)
{
    if (!rtc_gpio_is_valid_gpio(p)) return ESP_ERR_INVALID_ARG;
    pin_hold(p, 0);
    pins_changed();
    return ESP_OK;
}
// rtc_io.c:268 → rtcio_ll_force_unhold_all: clears only the global hold (PMU pad_hold_all), not the gpio_hold0 bits
esp_err_t rtc_gpio_force_hold_dis_all(void) { boot_api("rtc_gpio_force_hold_dis_all"); return ESP_OK; }
// rtc_io.c:279-289 → rtc_io_hal.c:80-86 rtcio_hal_isolate: pulls/input/output in the LP_IO_MUX/LP_GPIO registers (effective only
// with the LP function), then hold. The digital IO_MUX pull is unchanged (rtc_io_ll.h esp32c5:213-217).
esp_err_t rtc_gpio_isolate(gpio_num_t p)
{
    if (!rtc_gpio_is_valid_gpio(p)) return ESP_ERR_INVALID_ARG;
    S->p[p].lp_pu = S->p[p].lp_pd = S->p[p].lp_oe = S->p[p].lp_ie = 0;
    pins_changed();
    pin_hold(p, 1);
    return ESP_OK;
}

// gpio.c (IDF 5.5.6)
static void g_input_enable(int p) { iomux_pull_in(); S->p[p].ie = 1; }
static void g_input_disable(int p) { iomux_pull_in(); S->p[p].ie = 0; }
static void g_output_disable(int p)   // gpio.c:213-219
{
    S->p[p].oe = 0;
    S->p[p].oen_sel = 1;
}
static void g_output_enable(int p)    // gpio.c:221-227
{
    S->p[p].out_sel = SIG_GPIO_OUT_IDX;
    S->p[p].oen_sel = 0;
    S->p[p].oe = 1;
}
esp_err_t gpio_input_enable(gpio_num_t p)
{
    if (!valid(p)) return ESP_ERR_INVALID_ARG;
    g_input_enable(p);
    pins_changed();
    return ESP_OK;
}
esp_err_t gpio_set_level(gpio_num_t p, uint32_t l)   // gpio.c:245
{
    if (!valid(p)) return ESP_ERR_INVALID_ARG;
    S->p[p].out = !!l;
    pins_changed();
    return ESP_OK;
}
int gpio_get_level(gpio_num_t p) { return valid(p) ? pin_in(p) : 0; }
esp_err_t gpio_set_pull_mode(gpio_num_t p, gpio_pull_mode_t m)   // gpio.c:279-313
{
    if (!valid(p)) return ESP_ERR_INVALID_ARG;
    iomux_pull_in();
    S->p[p].pu = m == GPIO_PULLUP_ONLY || m == GPIO_PULLUP_PULLDOWN;
    S->p[p].pd = m == GPIO_PULLDOWN_ONLY || m == GPIO_PULLUP_PULLDOWN;
    pins_changed();
    return ESP_OK;
}
esp_err_t gpio_set_direction(gpio_num_t p, gpio_mode_t m)   // gpio.c:315-345
{
    if (!valid(p)) return ESP_ERR_INVALID_ARG;
    if (m & GPIO_MODE_DEF_INPUT) g_input_enable(p); else g_input_disable(p);
    if (m & GPIO_MODE_DEF_OUTPUT) g_output_enable(p); else g_output_disable(p);
    S->p[p].od = !!(m & GPIO_MODE_DEF_OD);
    pins_changed();
    return ESP_OK;
}
esp_err_t gpio_config(const gpio_config_t *c)   // gpio.c:347-443
{
    boot_api("gpio_config");
    if (!c->pin_bit_mask || (c->pin_bit_mask >> SIM_NPIN)) return ESP_ERR_INVALID_ARG;
    for (int p = 0; p < SIM_NPIN; p++) {
        if (!(c->pin_bit_mask & BIT64(p))) continue;
        if (rtc_gpio_is_valid_gpio(p)) S->p[p].lp_mux = 0;
        if (c->mode & GPIO_MODE_DEF_INPUT) g_input_enable(p); else g_input_disable(p);
        S->p[p].od = !!(c->mode & GPIO_MODE_DEF_OD);
        if (c->mode & GPIO_MODE_DEF_OUTPUT) g_output_enable(p); else g_output_disable(p);
        iomux_pull_in();
        S->p[p].pu = !!c->pull_up_en;
        S->p[p].pd = !!c->pull_down_en;
        S->p[p].int_type = c->intr_type;
        S->p[p].int_ena = c->intr_type != 0;
    }
    pins_changed();
    return ESP_OK;
}
esp_err_t gpio_reset_pin(gpio_num_t p)   // gpio.c:462-480: pull-up, input and output disabled
{
    if (!valid(p)) return ESP_ERR_INVALID_ARG;
    S->p[p].int_ena = 0;
    iomux_pull_in();
    S->p[p].pu = 1;
    S->p[p].pd = 0;
    g_input_disable(p);
    g_output_disable(p);
    if (rtc_gpio_is_valid_gpio(p)) S->p[p].lp_mux = 0;
    pins_changed();
    return ESP_OK;
}
esp_err_t gpio_hold_dis(gpio_num_t p)   // gpio.c:764: for LP pins — rtc_gpio_hold_dis
{
    if (!valid(p)) return ESP_ERR_INVALID_ARG;
    pin_hold(p, 0);
    pins_changed();
    return ESP_OK;
}
esp_err_t gpio_hold_en(gpio_num_t p)
{
    pin_hold(p, 1);
    return ESP_OK;
}
esp_err_t gpio_set_intr_type(gpio_num_t p, gpio_int_type_t t)
{
    boot_api("gpio_set_intr_type");
    S->p[p].int_type = t;
    return ESP_OK;
}
esp_err_t gpio_intr_enable(gpio_num_t p)
{
    S->p[p].int_ena = 1;
    return ESP_OK;
}
esp_err_t gpio_intr_disable(gpio_num_t p)
{
    S->p[p].int_ena = 0;
    return ESP_OK;
}
esp_err_t gpio_install_isr_service(int flags)
{
    boot_api("gpio_install_isr_service");
    if (S->isr_service) return ESP_ERR_INVALID_STATE;
    S->isr_service = 1;
    return ESP_OK;
}
esp_err_t gpio_isr_handler_add(gpio_num_t p, gpio_isr_t fn, void *arg)   // gpio.c:559-572: enables the pin interrupt
{
    if (!S->isr_service) return ESP_ERR_INVALID_STATE;
    S->isr_fn[p] = fn;
    S->isr_arg[p] = arg;
    S->p[p].int_ena = 1;
    S->p[p].last_in = pin_in(p);
    return ESP_OK;
}
// hal/esp32c5/include/hal/gpio_ll.h
void gpio_ll_set_level(gpio_dev_t *hw, uint32_t p, uint32_t l) { S->p[p].out = !!l; pins_changed(); }
int gpio_ll_get_level(gpio_dev_t *hw, uint32_t p) { return pin_in(p); }
void gpio_ll_output_disable(gpio_dev_t *hw, uint32_t p) { S->p[p].oe = 0; pins_changed(); }   // :291 only enable_w1tc
void gpio_ll_matrix_out_default(gpio_dev_t *hw, uint32_t p)   // :337: out_sel = GPIO, oen_sel = 0
{
    S->p[p].out_sel = SIG_GPIO_OUT_IDX;
    S->p[p].oen_sel = 0;
    pins_changed();
}
void gpio_ll_pulldown_en(gpio_dev_t *hw, uint32_t p) { iomux_pull_in(); S->p[p].pd = 1; pins_changed(); }
void gpio_ll_pullup_en(gpio_dev_t *hw, uint32_t p) { iomux_pull_in(); S->p[p].pu = 1; pins_changed(); }
void gpio_ll_pullup_dis(gpio_dev_t *hw, uint32_t p) { iomux_pull_in(); S->p[p].pu = 0; pins_changed(); }
void gpio_ll_get_io_config(gpio_dev_t *hw, uint32_t p, gpio_io_config_t *c)
{
    memset(c, 0, sizeof(*c));
    iomux_pull_in();
    c->pu = S->p[p].pu; c->pd = S->p[p].pd; c->ie = S->p[p].ie; c->oe = S->p[p].oe; c->od = S->p[p].od;
    c->sig_out = S->p[p].out_sel; c->oe_ctrl_by_periph = !S->p[p].oen_sel;
}
// C5 ROM gpio_matrix_out (esp32c5.rom.api.ld:21): signal selection and output enable (ENABLE_W1TS), see esp_rom/patches/esp_rom_gpio.c
// M0.1 (No. 71): two steps, as in the ROM (esp-rom-elfs 20260528, esp32c5_rev100_rom.elf 0x4002663e and rev0 0x40024ca4, disassembly):
// first a single GPIO_FUNCn_OUT_SEL_CFG write (out_sel = signal, oen_sel = 0 — output enable from the peripheral), then
// GPIO_ENABLE_W1TS. Between the steps the pin is visible to the rules (lines_track).
void esp_rom_gpio_connect_out_signal(uint32_t p, uint32_t sig, bool out_inv, bool oen_inv)
{
    S->p[p].out_sel = sig;
    S->p[p].oen_sel = 0;
    pins_changed();
    S->p[p].oe = 1;
    pins_changed();
}
// ROM gpio_matrix_in: only selects the peripheral signal input, does not change the pin
void esp_rom_gpio_connect_in_signal(uint32_t p, uint32_t sig, bool inv)
{
    if (sig == spi_periph_signal[SPI2_HOST].spics_in) S->spi_cs_sig = p;
}

// ================= time, tasks =================
static void sched_switch_out(void);
static int ready_higher(void);

static void sim_wake_due(void)
{
    for (int i = 0; i < SIM_NTASK; i++) {
        struct sim_task *t = &S->t[i];
        if (t->state == T_BLOCKED && !t->never_run && t->wake <= S->now) {
            t->state = T_READY; t->timedout = 1; t->wait = NULL; t->ready_seq = ++S->seq;
        }
    }
}

static void sim_timer_wake(void);

// Advance the current task's time by ns; then — interrupts, wake-ups, preemption.
static void sim_advance(int64_t ns)
{
    S->now += ns;
    iomux_pull_in();
    lines_track();
    sim_do_panic_check();
    if (S->cur < 0) return;
    if (S->adv_hook) S->adv_hook();
    sim_irq_run();
    sim_timer_wake();
    sim_wake_due();
    if (S->crit || S->susp || S->in_isr || S->flash_busy) return;
    if (ready_higher()) {
        S->t[S->cur].state = T_READY;
        S->t[S->cur].ready_seq = ++S->seq;
        sched_switch_out();
    }
}

int64_t esp_timer_get_time(void)
{
    sim_advance(200);
    return S->now / 1000;
}
uint32_t esp_log_timestamp(void) { return (uint32_t)(S->now / MS); }
void esp_rom_delay_us(uint32_t us) { sim_advance(us ? us * US : 250); }   // fl_shift: ~1 us per bit (4 writes + pause 0)

static int cur_prio(void) { return S->cur >= 0 ? S->t[S->cur].prio : 99; }

// There is a ready task above the current one (or at the same level if the 1 ms slice expired — FreeRTOS round robin).
static int ready_higher(void)
{
    const int cp = cur_prio();
    for (int i = 0; i < SIM_NTASK; i++) {
        if (i == S->cur || S->t[i].state != T_READY) continue;
        if (S->t[i].prio > cp) return 1;
        if (S->t[i].prio == cp && S->cur >= 0 && S->now - S->t[S->cur].slice_t0 >= MS) return 1;
    }
    return 0;
}

static void sched_switch_out(void)
{
    const int me = S->cur;
    S->cur = -1;
    swapcontext(&S->t[me].ctx, &S->sched);
    // back here — continue
}

static void sim_block(void *wait, int64_t timeout_ns)
{
    struct sim_task *t = &S->t[S->cur];
    t->state = T_BLOCKED;
    t->wait = wait;
    t->timedout = 0;
    t->wake = timeout_ns == SIM_NEVER ? SIM_NEVER : S->now + timeout_ns;
    sched_switch_out();
}

static void sim_wake_waiters(void *obj, int all)
{
    int best = -1;
    for (int i = 0; i < SIM_NTASK; i++) {
        if (S->t[i].state != T_BLOCKED || S->t[i].wait != obj) continue;
        if (all) { S->t[i].state = T_READY; S->t[i].wait = NULL; S->t[i].ready_seq = ++S->seq; continue; }
        if (best < 0 || S->t[i].prio > S->t[best].prio) best = i;
    }
    if (best >= 0) { S->t[best].state = T_READY; S->t[best].wait = NULL; S->t[best].ready_seq = ++S->seq; }
}

static void sim_preempt_point(void)
{
    if (S->cur < 0 || S->crit || S->susp || S->in_isr || S->flash_busy) return;
    if (ready_higher()) {
        S->t[S->cur].state = T_READY;
        S->t[S->cur].ready_seq = ++S->seq;
        sched_switch_out();
    }
}

static void task_tramp(void)
{
    struct sim_task *t = &S->t[S->cur];
    t->fn(t->arg);
    vTaskDelete(NULL);
}

static int task_new(TaskFunction_t fn, const char *name, void *arg, int prio, int fw)
{
    for (int i = 0; i < SIM_NTASK; i++) {
        struct sim_task *t = &S->t[i];
        if (t->state != T_FREE) continue;
        char *st = t->stack;
        memset(t, 0, sizeof(*t));
        t->stack = st ? st : malloc(SIM_STACK);
        getcontext(&t->ctx);
        t->ctx.uc_stack.ss_sp = t->stack;
        t->ctx.uc_stack.ss_size = SIM_STACK;
        t->ctx.uc_link = NULL;
        makecontext(&t->ctx, task_tramp, 0);
        snprintf(t->name, sizeof(t->name), "%s", name);
        t->prio = prio; t->fn = fn; t->arg = arg; t->fw = fw;
        t->state = T_READY; t->ready_seq = ++S->seq;
        // tasks the model does not need (network): created but not run
        if (!strcmp(name, "dpostcp") || !strcmp(name, "wtest")) { t->state = T_BLOCKED; t->never_run = 1; t->wake = SIM_NEVER; }
        if (!strcmp(name, "dpostcp")) S->tcp_tasks++;   // T8: the task that opens port 5350
        if (!strcmp(name, "rst")) S->rst_tasks++;       // T8: restart requests (restart_later)
        return i;
    }
    fprintf(stderr, "no room for task %s\n", name);
    abort();
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *h)
{
    boot_api("xTaskCreate");
    const int i = task_new(fn, name, arg, prio, 1);
    if (h) *h = (TaskHandle_t)&S->t[i];
    sim_preempt_point();
    return pdPASS;
}

void vTaskDelete(TaskHandle_t h)
{
    struct sim_task *t = h ? (struct sim_task *)h : &S->t[S->cur];
    t->state = T_DEAD;
    if (t == &S->t[S->cur]) {
        S->cur = -1;
        setcontext(&S->sched);
    }
}

void vTaskDelay(TickType_t ticks)
{
    if (S->cur < 0) { S->now += ticks * MS; return; }
    sim_block(NULL, (int64_t)ticks * MS);
}
void sim_yield(void)
{
    if (S->cur < 0) return;
    S->t[S->cur].slice_t0 = S->now - MS;   // yield the slice to tasks of the same priority
    sim_preempt_point();
}
void vTaskSuspendAll(void) { S->susp++; }
BaseType_t xTaskResumeAll(void)
{
    S->susp--;
    sim_preempt_point();
    return pdFALSE;
}
void sim_crit_enter(void) { S->crit++; }
void sim_crit_exit(void)
{
    if (--S->crit == 0) {
        sim_irq_run();
        sim_preempt_point();
    }
}
char *pcTaskGetName(TaskHandle_t h)
{
    if (!h && S->cur >= 0) return S->t[S->cur].name;
    return h ? ((struct sim_task *)h)->name : "?";
}
esp_err_t esp_task_wdt_add(TaskHandle_t h) { return ESP_OK; }
esp_err_t esp_task_wdt_reset(void) { return ESP_OK; }

// GPIO interrupts: ISR service handlers (gpio.c:483-530), unless in a critical section
static void sim_irq_run(void)
{
    if (S->crit || S->in_isr || !S->pend_irq || !S->isr_service || S->now < S->irq_hold_until) return;
    S->in_isr = 1;
    while (S->pend_irq) {
        const int p = __builtin_ctz(S->pend_irq);
        S->pend_irq &= ~(1 << p);
        if (S->isr_fn[p]) S->isr_fn[p](S->isr_arg[p]);
    }
    S->in_isr = 0;
}

// ---------- queues and mutexes ----------
static struct sim_obj *obj_new(int kind, int n, int sz)
{
    for (int i = 0; i < SIM_NOBJ; i++) {
        if (S->o[i].kind != O_FREE) continue;
        S->o[i].kind = kind; S->o[i].n = n; S->o[i].sz = sz; S->o[i].head = S->o[i].cnt = 0;
        S->o[i].buf = sz ? calloc(n, sz) : NULL;
        if (kind == O_MUTEX) S->o[i].cnt = 1;
        return &S->o[i];
    }
    abort();
}
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b) { boot_api("xSemaphoreCreateMutexStatic"); return obj_new(O_MUTEX, 1, 0); }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return obj_new(O_MUTEX, 1, 0); }
static int64_t ticks_ns(TickType_t t) { return t == portMAX_DELAY ? SIM_NEVER : (int64_t)t * MS; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t)
{
    int64_t end = t == portMAX_DELAY ? SIM_NEVER : S->now + ticks_ns(t);
    while (!s->cnt) {
        if (S->now >= end) return pdFALSE;
        sim_block(s, end == SIM_NEVER ? SIM_NEVER : end - S->now);
    }
    s->cnt--;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    s->cnt = 1;
    sim_wake_waiters(s, 0);
    sim_preempt_point();
    return pdTRUE;
}
QueueHandle_t xQueueCreate(UBaseType_t n, UBaseType_t sz) { return obj_new(O_QUEUE, n, sz); }
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t t)
{
    int64_t end = t == portMAX_DELAY ? SIM_NEVER : S->now + ticks_ns(t);
    while (q->cnt == q->n) {
        if (S->now >= end || S->cur < 0) return pdFALSE;
        sim_block(q, end == SIM_NEVER ? SIM_NEVER : end - S->now);
    }
    memcpy(q->buf + ((q->head + q->cnt) % q->n) * q->sz, item, q->sz);
    q->cnt++;
    sim_wake_waiters(q, 1);
    sim_preempt_point();
    return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t t)
{
    int64_t end = t == portMAX_DELAY ? SIM_NEVER : S->now + ticks_ns(t);
    while (!q->cnt) {
        if (S->now >= end || S->cur < 0) return pdFALSE;
        sim_block(q, end == SIM_NEVER ? SIM_NEVER : end - S->now);
    }
    memcpy(item, q->buf + q->head * q->sz, q->sz);
    q->head = (q->head + 1) % q->n;
    q->cnt--;
    sim_wake_waiters(q, 1);
    return pdTRUE;
}
BaseType_t xQueueReset(QueueHandle_t q) { q->cnt = q->head = 0; return pdPASS; }
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return q->cnt; }

// ---------- esp_timer: task of priority 22 (ESP_TIMER_TASK) ----------
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *h)
{
    boot_api("esp_timer_create");
    for (int i = 0; i < SIM_NTIMER; i++) {
        if (S->tm[i].used) continue;
        memset(&S->tm[i], 0, sizeof(S->tm[i]));
        S->tm[i].used = 1; S->tm[i].cb = a->callback; S->tm[i].arg = a->arg; S->tm[i].skip = a->skip_unhandled_events;
        snprintf(S->tm[i].name, sizeof(S->tm[i].name), "%s", a->name ? a->name : "");
        *h = &S->tm[i];
        return ESP_OK;
    }
    return ESP_ERR_NO_MEM;
}
static int64_t timers_next(void)
{
    int64_t n = SIM_NEVER;
    for (int i = 0; i < SIM_NTIMER; i++)
        if (S->tm[i].used && S->tm[i].armed && S->tm[i].due < n) n = S->tm[i].due;
    return n;
}
static void sim_timer_wake(void)
{
    if (S->timer_task < 0) return;
    struct sim_task *t = &S->t[S->timer_task];
    if (t->state == T_BLOCKED) t->wake = timers_next();
}
static esp_err_t timer_arm(esp_timer_handle_t h, uint64_t us, int periodic)
{
    if (h->armed) return ESP_ERR_INVALID_STATE;
    h->armed = 1; h->periodic = periodic; h->period = us * US; h->due = S->now + us * US;
    sim_timer_wake();
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us) { return timer_arm(h, us, 0); }
esp_err_t esp_timer_start_periodic(esp_timer_handle_t h, uint64_t us) { return timer_arm(h, us, 1); }
esp_err_t esp_timer_stop(esp_timer_handle_t h)
{
    if (!h->armed) return ESP_ERR_INVALID_STATE;
    h->armed = 0;
    return ESP_OK;
}
static void timer_task_fn(void *arg)
{
    for (;;) {
        int run = 0;
        for (int i = 0; i < SIM_NTIMER; i++) {
            struct sim_timer *x = &S->tm[i];
            if (!x->used || !x->armed || x->due > S->now) continue;
            if (x->periodic) {
                x->due += x->period;
                if (x->skip && x->due <= S->now) x->due = S->now + x->period;
            } else {
                x->armed = 0;
            }
            x->cb(x->arg);
            run = 1;
        }
        if (!run) sim_block(&S->tm, timers_next() - S->now);
    }
}

// ================= HTTP =================
esp_err_t httpd_start(httpd_handle_t *h, const httpd_config_t *c);
static void httpd_task_fn(void *arg)
{
    for (;;) {
        while (!S->http_nq) sim_block(&S->http_q, SIM_NEVER);
        struct sim_http_req *q = S->http_q[0];
        memmove(S->http_q, S->http_q + 1, --S->http_nq * sizeof(S->http_q[0]));
        S->http_cur = q;
        int found = 0;
        for (int i = 0; i < S->nuris; i++) {
            if (S->uris[i].method != q->r.method || strcmp(S->uris[i].uri, q->uri)) continue;
            found = 1;
            S->uris[i].h(&q->r);
            break;
        }
        if (!found) q->status = 404;
        S->http_cur = NULL;
        q->done = 1;
        sim_wake_waiters(q, 1);
    }
}
esp_err_t httpd_start(httpd_handle_t *h, const httpd_config_t *c)
{
    boot_api("httpd_start");
    S->httpd_task = task_new(httpd_task_fn, "httpd", NULL, c->task_priority, 1);
    *h = (httpd_handle_t)1;
    return ESP_OK;
}
esp_err_t httpd_register_uri_handler(httpd_handle_t h, const httpd_uri_t *u)
{
    struct sim_uri *x = &S->uris[S->nuris++];
    snprintf(x->uri, sizeof(x->uri), "%s", u->uri);
    x->method = u->method; x->h = u->handler;
    return ESP_OK;
}
static struct sim_http_req *R(httpd_req_t *r) { return (struct sim_http_req *)r; }
esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t n)
{
    if (!R(r)->query[0]) return ESP_ERR_NOT_FOUND;
    if (strlen(R(r)->query) >= n) return ESP_ERR_INVALID_SIZE;
    strcpy(buf, R(r)->query);
    return ESP_OK;
}
esp_err_t httpd_query_key_value(const char *q, const char *k, char *v, size_t n)
{
    const size_t kl = strlen(k);
    for (const char *p = q; p && *p;) {
        const char *e = strchr(p, '&');
        if (!strncmp(p, k, kl) && p[kl] == '=') {
            const char *s = p + kl + 1;
            size_t l = e ? (size_t)(e - s) : strlen(s);
            if (l >= n) { memcpy(v, s, n - 1); v[n - 1] = 0; return ESP_ERR_INVALID_SIZE; }   // like IDF: truncation
            memcpy(v, s, l); v[l] = 0;
            return ESP_OK;
        }
        p = e ? e + 1 : NULL;
    }
    return ESP_ERR_NOT_FOUND;
}
int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *f, char *v, size_t n)
{
    if (!strcmp(f, "Host") || !strcmp(f, "Origin") || !strcmp(f, "Cookie")) {
        const char *hv = f[0] == 'H' ? R(r)->host : f[0] == 'O' ? R(r)->origin : R(r)->cookie;
        if (!hv) return ESP_ERR_NOT_FOUND;
        if (strlen(hv) >= n) { snprintf(v, n, "%s", hv); return ESP_ERR_HTTPD_RESULT_TRUNC; }   // like IDF: httpd_parse.c
        strcpy(v, hv);
        return ESP_OK;
    }
    if (strcmp(f, "Authorization") || !R(r)->auth) return ESP_ERR_NOT_FOUND;
    static char raw[160], full[240];     // not on the stack of the HTTP task: the scenarios look there for what the firmware leaves
    static unsigned char b[220];
    size_t ol;
    if (R(r)->auth_raw) {
        if (strlen(R(r)->auth_raw) >= n) { snprintf(v, n, "%s", R(r)->auth_raw); return ESP_ERR_HTTPD_RESULT_TRUNC; }
        strcpy(v, R(r)->auth_raw);
        return ESP_OK;
    }
    // test passwords, not real ones; a scenario may name another user or password for one request
    snprintf(raw, sizeof(raw), "%s:%s", R(r)->auth_user ? R(r)->auth_user : SIM_ADMIN_USER, R(r)->auth_pass ? R(r)->auth_pass : SIM_ADMIN_PASS);
    mbedtls_base64_encode(b, sizeof(b), &ol, (unsigned char *)raw, strlen(raw));
    snprintf(full, sizeof(full), "Basic %s", b);
    const int fits = strlen(full) < n;
    if (n) { const size_t k = strlen(full) < n ? strlen(full) : n - 1; memcpy(v, full, k); v[k] = 0; }   // like IDF: httpd_parse.c (strlcpy)
    memset(raw, 0, sizeof(raw)); memset(full, 0, sizeof(full)); memset(b, 0, sizeof(b));   // the model leaves no copy on the stack of the HTTP task
    return fits ? ESP_OK : ESP_ERR_HTTPD_RESULT_TRUNC;
}
int httpd_req_recv(httpd_req_t *r, char *buf, size_t n)
{
    struct sim_http_req *q = R(r);
    size_t left = q->body_len - q->body_pos;
    if (q->stall == 1 && q->body_pos >= q->stall_at) {       // silent client: the socket timeout passes, nothing arrives
        if (!S->in_hook) sim_advance((int64_t)(S->http_rcv_s ? S->http_rcv_s : 30) * SEC);
        return HTTPD_SOCK_ERR_TIMEOUT;
    }
    if (q->stall == 2 && left) {                             // one byte now and then
        if (q->trickle_ms >= (S->http_rcv_s ? S->http_rcv_s : 30) * 1000) { sim_advance((int64_t)(S->http_rcv_s ? S->http_rcv_s : 30) * SEC); return HTTPD_SOCK_ERR_TIMEOUT; }
        sim_advance((int64_t)q->trickle_ms * MS);
        buf[0] = q->body[q->body_pos++];
        return 1;
    }
    if (!left) return 0;
    if (q->stall == 1 && left > q->stall_at - q->body_pos) left = q->stall_at - q->body_pos;   // only what the client sent before it went silent
    if (n > left) n = left;
    if (n > 1436) n = 1436;
    memcpy(buf, q->body + q->body_pos, n);
    q->body_pos += n;
    if (!S->in_hook) sim_advance(100 * US);     // network receive (T8: a handler called from the flash hook takes no model time)
    return (int)n;
}
#define SIM_HTTP_FD 777
int httpd_req_to_sockfd(httpd_req_t *r) { return SIM_HTTP_FD; }
// T8: the firmware changes the receive timeout of the HTTP socket (main.c pw_recv); every other socket call goes nowhere in the model
static int sim_setsockopt(int fd, int level, int opt, const void *v, unsigned n)
{
    if (fd == SIM_HTTP_FD && opt == SO_RCVTIMEO) S->http_rcv_s = (int)((const struct timeval *)v)->tv_sec;
    return 0;
}
#define setsockopt sim_setsockopt
esp_err_t httpd_sess_trigger_close(httpd_handle_t h, int fd) { return ESP_OK; }
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *s) { R(r)->status = atoi(s); return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *t) { return ESP_OK; }
esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *f, const char *v)
{
    if (!strcmp(f, "X-Frame-Options")) snprintf(S->http_xfo, sizeof(S->http_xfo), "%s", v);
    if (!strcmp(f, "Set-Cookie")) snprintf(S->http_set_cookie, sizeof(S->http_set_cookie), "%s", v);
    if (!strcmp(f, "WWW-Authenticate")) S->http_challenges++;
    return ESP_OK;
}
static void resp_add(struct sim_http_req *q, const char *b, size_t n)
{
    q->resp = realloc(q->resp, q->resp_len + n + 1);
    memcpy(q->resp + q->resp_len, b, n);
    q->resp_len += n;
    q->resp[q->resp_len] = 0;
}
esp_err_t httpd_resp_send(httpd_req_t *r, const char *b, ssize_t n)
{
    if (!R(r)->status) R(r)->status = 200;
    if (b) resp_add(R(r), b, n == HTTPD_RESP_USE_STRLEN ? strlen(b) : (size_t)n);
    return ESP_OK;
}
esp_err_t httpd_resp_send_chunk(httpd_req_t *r, const char *b, ssize_t n) { return b ? httpd_resp_send(r, b, n) : ESP_OK; }
esp_err_t httpd_resp_send_err(httpd_req_t *r, int code, const char *m) { R(r)->status = code; return ESP_OK; }

// ================= SPI slave (driver/spi_slave.c 5.5.6) =================
// M0.1-B: arming the transfer at the head of the queue — post_setup_cb in the SPI2 interrupt handler (spi_slave.c:758-793): when
// queued into an empty queue and at the end of the previous transfer (sim_run.c spi_xfer).
static void spi_setup_head(void)
{
    if (!S->spi_nposted || !S->spi_setup_cb) return;
    const int was = S->in_isr;
    S->in_isr = 1;
    S->spi_setup_cb(S->spi_posted[0]);
    S->in_isr = was;
}
// M0.2: end of transfer — post_trans_cb in the same SPI2 interrupt handler, before the result is handed out (spi_slave.c:728-734)
static void spi_trans_end(spi_slave_transaction_t *t)
{
    if (!S->spi_trans_cb) return;
    const int was = S->in_isr;
    S->in_isr = 1;
    S->spi_trans_cb(t);
    S->in_isr = was;
}
// No pins are given to the driver (all -1): then IDF touches no pin (spi_common.c:651-716, 745-757). If a pin is given —
// the model repeats IDF: spi_slave_free → spicommon_bus_free_io_cfg → gpio_reset_pin (pull-up) — and that is a violation.
static int s_spi_pins[5];
esp_err_t spi_slave_initialize(spi_host_device_t h, const spi_bus_config_t *b, const spi_slave_interface_config_t *s, int dma)
{
    const int pins[5] = {b->mosi_io_num, b->miso_io_num, b->sclk_io_num, s->spics_io_num, b->quadwp_io_num};
    memcpy(s_spi_pins, pins, sizeof(pins));
    for (int i = 0; i < 5; i++)
        if (pins[i] >= 0) { S->spi_bad_pins++; sim_viol("Lin-6: pin %d given to the SPI driver", pins[i]); }
    if (S->spi_fail) return ESP_ERR_NO_MEM;
    S->spi_init = 1;
    S->spi_nposted = S->spi_ndone = 0;
    S->spi_setup_cb = s->post_setup_cb;
    S->spi_trans_cb = s->post_trans_cb;
    return ESP_OK;
}
esp_err_t spi_slave_free(spi_host_device_t h)
{
    for (int i = 0; i < 5; i++)
        if (s_spi_pins[i] >= 0) gpio_reset_pin(s_spi_pins[i]);
    S->spi_init = 0;
    S->spi_nposted = S->spi_ndone = 0;
    return ESP_OK;
}
esp_err_t spi_slave_queue_reset(spi_host_device_t h)
{
    S->spi_nposted = 0;
    return ESP_OK;
}
esp_err_t spi_slave_queue_trans(spi_host_device_t h, const spi_slave_transaction_t *t, TickType_t w)
{
    if (!S->spi_init || S->spi_nposted >= 16) return ESP_FAIL;
    S->spi_posted[S->spi_nposted++] = (spi_slave_transaction_t *)t;
    if (S->spi_nposted == 1) spi_setup_head();   // hardware free: the transfer is armed at once (spi_slave.c:495-500 esp_intr_enable → spi_intr)
    return ESP_OK;
}
esp_err_t spi_slave_get_trans_result(spi_host_device_t h, spi_slave_transaction_t **t, TickType_t w)
{
    int64_t end = S->now + ticks_ns(w);
    while (!S->spi_ndone) {
        if (S->now >= end) return ESP_ERR_TIMEOUT;
        sim_block(&S->spi_done, end - S->now);
    }
    *t = S->spi_done[0];
    memmove(S->spi_done, S->spi_done + 1, --S->spi_ndone * sizeof(S->spi_done[0]));
    return ESP_OK;
}

// ================= other stubs =================
static const esp_partition_t s_parts[2] = {{.label = "ota_0", .size = 0x300000, .erase_size = 4096},
                                           {.label = "ota_1", .size = 0x300000, .address = 0x320000, .erase_size = 4096}};
static esp_app_desc_t s_app = {.magic_word = ESP_APP_DESC_MAGIC_WORD, .version = "sim", .project_name = "dposesp"};
const esp_app_desc_t *esp_app_get_description(void) { return &s_app; }
const esp_partition_t *esp_ota_get_running_partition(void) { return &s_parts[S->ota_running]; }
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *s) { return &s_parts[!S->ota_running]; }
esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *s)
{
    *s = S->ota_pending ? ESP_OTA_IMG_PENDING_VERIFY : ESP_OTA_IMG_VALID;
    return ESP_OK;
}
static void flash_op(int64_t ns)
{
    // flash write: cache off — tasks and timers stall, IRAM interrupts run (ESP_INTR_FLAG_IRAM)
    if (S->pre_flash_hook) { void (*h)(void) = S->pre_flash_hook; S->pre_flash_hook = NULL; S->in_hook++; h(); S->in_hook--; }
    S->flash_busy++;
    if (ns > S->flash_pause_max) S->flash_pause_max = ns;
    const int64_t end = S->now + ns;
    while (S->now < end) {
        sim_advance(50 * US);
        if (S->flash_dev_off == 1 && S->now > end - ns / 2) { S->flash_dev_off = 2; S->dev_on = 0; pins_changed(); }
    }
    S->flash_busy--;
    sim_preempt_point();
}
// Erasing a 4 KB sector — 45 ms (typical for 64 Mbit flash; model), writing — 0.5 us per byte. IDF 5.5.6 esp_ota_ops.c:
// begin erases ALIGN_UP(sz) (or the whole partition for 0/OTA_SIZE_UNKNOWN), with OTA_WITH_SEQUENTIAL_WRITES — nothing, and write erases
// the touched sectors itself (:329-338). The longest single flash-write pause — S->flash_pause_max (S-3, M0-A review).
#define SIM_SECTOR_NS (45 * MS)
static int s_ota_seq;
static uint32_t s_ota_wrote;
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t sz, esp_ota_handle_t *h)
{
    S->flash_ops = 1;
    s_ota_seq = sz == OTA_WITH_SEQUENTIAL_WRITES;
    s_ota_wrote = 0;
    const size_t er = s_ota_seq ? 0 : (sz == 0 || sz == OTA_SIZE_UNKNOWN) ? p->size : (sz + 4095) / 4096 * 4096;
    if (er) flash_op(SIM_SECTOR_NS * (int64_t)(er / 4096));
    *h = 1;
    return ESP_OK;
}
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *d, size_t n)
{
    int64_t ns = (int64_t)n * US / 2;
    if (s_ota_seq && n) {
        const uint32_t a = s_ota_wrote / 4096, b = (s_ota_wrote + n - 1) / 4096;
        ns += SIM_SECTOR_NS * (int64_t)(b - a + (s_ota_wrote % 4096 == 0));
    }
    s_ota_wrote += n;
    flash_op(ns);
    return ESP_OK;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t n) { flash_op(SIM_SECTOR_NS * (int64_t)((n + 4095) / 4096)); return ESP_OK; }
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t n) { memset(dst, 0xff, n); return ESP_OK; }
esp_err_t esp_image_get_metadata(const esp_partition_pos_t *part, esp_image_metadata_t *md) { memset(md, 0, sizeof(*md)); return ESP_FAIL; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t h) { return 4096; }
esp_err_t esp_ota_end(esp_ota_handle_t h) { flash_op(20 * MS); S->flash_ops = 0; return ESP_OK; }
esp_err_t esp_ota_abort(esp_ota_handle_t h) { S->flash_ops = 0; return ESP_OK; }
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p) { S->ota_next_boot = p == &s_parts[1]; flash_op(30 * MS); return ESP_OK; }
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { S->ota_pending = 0; return ESP_OK; }
static void sim_reboot(esp_reset_reason_t why);
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void)
{
    S->ota_running = !S->ota_running;
    S->ota_pending = 0;
    esp_restart();
}
esp_err_t esp_core_dump_image_get(size_t *addr, size_t *size) { return ESP_ERR_NOT_FOUND; }
esp_err_t esp_core_dump_image_erase(void) { flash_op(50 * MS); return ESP_OK; }
esp_flash_t *esp_flash_default_chip;
esp_err_t esp_flash_read(esp_flash_t *c, void *buf, uint32_t addr, uint32_t len) { memset(buf, 0xff, len); return ESP_OK; }
esp_err_t nvs_flash_init(void) { boot_api("nvs_flash_init"); return S->nvs_down ? ESP_ERR_NVS_NO_FREE_PAGES : ESP_OK; }
esp_err_t nvs_flash_erase(void) { memset(S->nvs, 0, sizeof(S->nvs)); S->nvs_erased_n++; S->nvs_down = 0; flash_op(6 * SIM_SECTOR_NS); return ESP_OK; }
static char s_nvs_open_ns[8][16];
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h)
{
    if (S->nvs_down) return ESP_ERR_NVS_NOT_INITIALIZED;
    if (S->nvs_open_err[0] && !strcmp(S->nvs_open_err, ns)) return ESP_FAIL;   // T8: the namespace cannot be opened (not "not found")
    for (int i = 0; i < 8; i++)
        if (!s_nvs_open_ns[i][0]) { snprintf(s_nvs_open_ns[i], 16, "%s", ns); *h = i + 1; return ESP_OK; }
    return ESP_FAIL;
}
void nvs_close(nvs_handle_t h) { s_nvs_open_ns[h - 1][0] = 0; }
// M0-C (M-3): S->nvs_fail — NVS writes fail (ESP_ERR_NVS_NOT_ENOUGH_SPACE), reads work
#define SIM_NVS_FAIL 0x1105
esp_err_t nvs_commit(nvs_handle_t h) { flash_op(5 * MS); return S->nvs_fail ? SIM_NVS_FAIL : ESP_OK; }
static struct sim_nvs *nvs_find(nvs_handle_t h, const char *k, int create)
{
    const char *ns = s_nvs_open_ns[h - 1];
    for (int i = 0; i < SIM_NVS; i++)
        if (S->nvs[i].used && !strcmp(S->nvs[i].ns, ns) && !strcmp(S->nvs[i].key, k)) return &S->nvs[i];
    if (!create) return NULL;
    for (int i = 0; i < SIM_NVS; i++)
        if (!S->nvs[i].used) {
            S->nvs[i].used = 1;
            snprintf(S->nvs[i].ns, 16, "%s", ns);
            snprintf(S->nvs[i].key, 16, "%s", k);
            return &S->nvs[i];
        }
    return NULL;
}
esp_err_t nvs_erase_all(nvs_handle_t h)
{
    if (S->nvs_fail) return SIM_NVS_FAIL;
    for (int i = 0; i < SIM_NVS; i++)
        if (S->nvs[i].used && !strcmp(S->nvs[i].ns, s_nvs_open_ns[h - 1])) S->nvs[i].used = 0;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k)
{
    if (S->nvs_fail) return SIM_NVS_FAIL;
    struct sim_nvs *e = nvs_find(h, k, 0);
    if (e) { e->used = 0; S->nvs_erases++; }
    return e ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_get_i32(nvs_handle_t h, const char *k, int32_t *v)
{
    struct sim_nvs *e = nvs_find(h, k, 0);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    *v = e->i;
    return ESP_OK;
}
esp_err_t nvs_set_i32(nvs_handle_t h, const char *k, int32_t v) { if (S->nvs_fail) return SIM_NVS_FAIL; nvs_find(h, k, 1)->i = v; return ESP_OK; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    struct sim_nvs *e = nvs_find(h, k, 0);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    *v = (uint8_t)e->i;
    return ESP_OK;
}
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { if (S->nvs_fail) return SIM_NVS_FAIL; nvs_find(h, k, 1)->i = v; return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *len)
{
    if (S->nvs_rd_err[0] && !strcmp(S->nvs_rd_err, k)) return ESP_FAIL;   // T8: the key cannot be read (not "not found")
    struct sim_nvs *e = nvs_find(h, k, 0);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    if (strlen(e->s) + 1 > *len) return ESP_ERR_INVALID_SIZE;
    strcpy(v, e->s);
    *len = strlen(e->s) + 1;
    return ESP_OK;
}
// T8: nvs_fail_at = k — the k-th string write from now fails (the ones before it succeed); nvs_writes counts the successful ones
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v)
{
    if (S->nvs_fail || (S->nvs_fail_at && !--S->nvs_fail_at)) return SIM_NVS_FAIL;
    snprintf(nvs_find(h, k, 1)->s, 96, "%s", v);
    S->nvs_writes++;
    return ESP_OK;
}
static int sim_nvs_open_n(void)   // handles not closed
{
    int n = 0;
    for (int i = 0; i < 8; i++) n += s_nvs_open_ns[i][0] != 0;
    return n;
}
esp_err_t temperature_sensor_install(const temperature_sensor_config_t *c, temperature_sensor_handle_t *h) { *h = (void *)1; return ESP_OK; }
esp_err_t temperature_sensor_enable(temperature_sensor_handle_t h) { return ESP_OK; }
esp_err_t temperature_sensor_get_celsius(temperature_sensor_handle_t h, float *t) { *t = 45; return ESP_OK; }
// Fan PWM: pin 7 is not a line to the device (its own transistor). Model: output on pin 7.
esp_err_t ledc_timer_config(const ledc_timer_config_t *c) { return ESP_OK; }
esp_err_t ledc_channel_config(const ledc_channel_config_t *c)
{
    if (line_of(c->gpio_num) >= 0) sim_viol("PWM on a line to the device (pin %d)", c->gpio_num);
    S->p[c->gpio_num].oe = 1; S->p[c->gpio_num].out_sel = 100; S->p[c->gpio_num].oen_sel = 0;
    pins_changed();
    return ESP_OK;
}
esp_err_t ledc_stop(ledc_mode_t m, ledc_channel_t ch, uint32_t idle) { return ESP_OK; }
esp_err_t esp_sleep_enable_ext1_wakeup_io(uint64_t mask, esp_sleep_ext1_wakeup_mode_t m) { return ESP_OK; }

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    // M0.2 (No. 89, No. 106): slow frame processing by the link task — time passes, only higher tasks preempt it (scenario)
    if (S->sl_stall_ns && S->sl_stall_n && S->cur >= 0 && !S->in_isr && !S->crit && !strcmp(S->t[S->cur].name, "spilink")) {
        if (S->sl_stall_n > 0) S->sl_stall_n--;
        for (int64_t e = S->now + S->sl_stall_ns; S->now < e; ) sim_advance(e - S->now < MS ? e - S->now : MS);
    }
    crc = ~crc;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int k = 0; k < 8; k++) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}
void *heap_caps_malloc(size_t n, uint32_t caps) { return malloc(n); }
void *heap_caps_calloc(size_t n, size_t sz, uint32_t caps) { boot_api("heap_caps_calloc"); return calloc(n, sz); }
void *heap_caps_aligned_alloc(size_t al, size_t n, uint32_t caps) { return aligned_alloc(al, (n + al - 1) / al * al); }
void heap_caps_free(void *p) { free(p); }
size_t heap_caps_get_free_size(uint32_t caps) { return 200000; }
size_t heap_caps_get_minimum_free_size(uint32_t caps) { return 150000; }
size_t heap_caps_get_largest_free_block(uint32_t caps) { return 100000; }
uint32_t esp_get_free_heap_size(void) { return 200000; }
uint32_t esp_get_minimum_free_heap_size(void) { return 150000; }
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t t) { memset(mac, 0x11, 6); if (S->mac_tail) { mac[4] = 0x3F; mac[5] = 0x9A; } return ESP_OK; }
esp_reset_reason_t esp_reset_reason(void) { return S->reset_reason; }
static shutdown_handler_t s_shutdown[4];
esp_err_t esp_register_shutdown_handler(shutdown_handler_t h)
{
    boot_api("esp_register_shutdown_handler");
    for (int i = 0; i < 4; i++)
        if (!s_shutdown[i]) { s_shutdown[i] = h; return ESP_OK; }
    return ESP_ERR_NO_MEM;
}
// esp_system.c esp_restart: shutdown handlers, then esp_restart_noos (CPU reset; GPIO stay as they were)
void esp_restart(void)
{
    for (int i = 3; i >= 0; i--)
        if (s_shutdown[i]) s_shutdown[i]();
    S->restarts_sw++;
    sim_reboot(ESP_RST_SW);
    abort();
}
// panic: vectors.S → xt_unhandled_exception / panicHandler → panic_handler → esp_panic_handler → restart
void __wrap_esp_panic_handler(panic_info_t *info);
static void sim_panic_tail(int kind)
{
    panic_info_t info = {.exception = kind == 1 ? PANIC_EXCEPTION_FAULT : kind == 2 ? PANIC_EXCEPTION_IWDT : PANIC_EXCEPTION_TWDT,
                         .reason = kind == 1 ? "Load access fault" : kind == 2 ? "Interrupt wdt timeout" : "Task watchdog"};
    __wrap_esp_panic_handler(&info);
}
void __real_xt_unhandled_exception(void *frame) { sim_panic_tail(S->panic_kind ? S->panic_kind : 1); }
void __real_panicHandler(void *frame) { sim_panic_tail(2); }
void __real_esp_panic_handler(panic_info_t *info)
{
    S->panics++;
    sim_reboot(info->exception == PANIC_EXCEPTION_IWDT ? ESP_RST_INT_WDT :
               info->exception == PANIC_EXCEPTION_TWDT ? ESP_RST_TASK_WDT : ESP_RST_PANIC);
    abort();
}
// Deep sleep: ext1 on RESET (sleep_modes.c:2091-2135 — LP function, input, no pulls), wake-up at RESET = 1.
void esp_deep_sleep_start(void)
{
    S->deep_sleeps++;
    sim_reboot(ESP_RST_DEEPSLEEP);
    abort();
}

// Network — a model (M1-B): does not touch the lines to the device. Air — S->air (networks with name, password, "on air"); driver — static
// variables (reset by an ESP module restart, as in IDF). Behaviour per IDF 5.5.6 where the network logic depends on it:
// esp_wifi_set_config for the AP interface — only when the AP is enabled in the mode, otherwise ESP_ERR_WIFI_MODE (esp_wifi.h:1030,
// @attention 1); events "address obtained" / "connection lost" — from the event task (priority 20), asynchronously.
#define SIM_ERR_WIFI_MODE 0x3005
esp_event_base_t WIFI_EVENT = "WIFI_EVENT", IP_EVENT = "IP_EVENT";
static esp_event_handler_t s_wev_h, s_ip_h, s_scan_h;
static int s_scan_run;             // 1 - a search is running; 2 - it was stopped and the driver still owes its event
static int64_t s_scan_due;
static void *s_wev_arg, *s_ip_arg;
static wifi_config_t s_wcfg[2];
static int s_wcfg_set[2];
static wifi_mode_t s_wmode;
static int s_wstarted, s_wconn, s_wev_kind, s_wev_idx, s_wev_task_up, s_wev_reason;
static int64_t s_wev_due;
esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
esp_err_t esp_event_handler_register(esp_event_base_t b, int32_t id, esp_event_handler_t h, void *arg)
{
    if (b == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) { s_wev_h = h; s_wev_arg = arg; }
    if (b == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { s_ip_h = h; s_ip_arg = arg; }
    if (b == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) s_scan_h = h;
    return ESP_OK;
}
esp_err_t esp_netif_init(void) { boot_api("esp_netif_init"); return ESP_OK; }
esp_netif_t *esp_netif_create_default_wifi_sta(void) { return (esp_netif_t *)1; }
esp_netif_t *esp_netif_create_default_wifi_ap(void) { return (esp_netif_t *)2; }
static int sim_ap_air(void) { return s_wstarted && (s_wmode == WIFI_MODE_AP || s_wmode == WIFI_MODE_APSTA); }
esp_err_t esp_netif_get_ip_info(esp_netif_t *n, esp_netif_ip_info_t *i)
{
    memset(i, 0, sizeof(*i));
    if (n == (esp_netif_t *)1 && s_wconn) i->ip.addr = 0x0A01A8C0;        // 192.168.1.10
    if (n == (esp_netif_t *)2 && sim_ap_air()) i->ip.addr = 0x0104A8C0;   // 192.168.4.1
    return ESP_OK;
}
esp_err_t esp_netif_set_hostname(esp_netif_t *n, const char *h) { return ESP_OK; }
char *esp_ip4addr_ntoa(const esp_ip4_addr_t *a, char *buf, int n)
{
    snprintf(buf, n, "%u.%u.%u.%u", a->addr & 255, a->addr >> 8 & 255, a->addr >> 16 & 255, a->addr >> 24);
    return buf;
}
uint32_t ipaddr_addr(const char *s) { return 0; }
// access point on air: episodes and S6 (on air without a password — a violation in any scenario)
static void sim_ap_track(void)
{
    const int on = sim_ap_air();
    if (on && !S->ap_up_at) {
        S->ap_up_at = S->now ? S->now : 1;
        S->ap_up_n++;
        const wifi_ap_config_t *c = &s_wcfg[WIFI_IF_AP].ap;
        // Open only by the choice the user stored (project decision 2026-12-25): the model reads its own NVS, not the firmware's variables.
        int chosen = 0;
        for (int i = 0; i < SIM_NVS; i++)
            if (S->nvs[i].used && !strcmp(S->nvs[i].ns, "espcfg") && !strcmp(S->nvs[i].key, "ap_none") && !strcmp(S->nvs[i].s, "yes")) chosen = 1;
        const int open = c->authmode == WIFI_AUTH_OPEN || strlen((const char *)c->password) < 8;
        if (open) S->ap_open_n++;
        if (!s_wcfg_set[WIFI_IF_AP] || (open && !(chosen && c->authmode == WIFI_AUTH_OPEN && !c->password[0])))
            sim_viol("S6: access point on air without a password and without the stored choice (settings %s)", s_wcfg_set[WIFI_IF_AP] ? "open" : "default");
    } else if (!on && S->ap_up_at) {
        S->ap_up_at = 0;
        S->ap_down_at = S->now;
        S->ap_clients = 0;
    }
}
static void sim_wev_post(int kind, int idx, int64_t delay, int reason)
{
    s_wev_kind = kind; s_wev_idx = idx; s_wev_due = S->now + delay; s_wev_reason = reason;
}
static void sim_sta_drop(int reason)
{
    s_wconn = 0;
    S->sta_now[0] = 0;
    if (s_wev_h) {
        wifi_event_sta_disconnected_t e = {.reason = (uint8_t)reason};
        s_wev_h(s_wev_arg, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &e);
    }
}
static void sim_wev_task(void *arg)
{
    for (;;) {
        sim_block(&s_wev_kind, 100 * MS);
        if (s_wconn && !S->air[s_wconn - 1].up) sim_sta_drop(200);          // network vanished from the air (BEACON_TIMEOUT)
        if (s_scan_run && S->now >= s_scan_due) {                           // the search ended (or was stopped): the driver's event
            const int stopped = s_scan_run == 2;
            s_scan_run = 0;
            if (!stopped) { S->scan_held = 1; S->scan_done_n++; }
            wifi_event_sta_scan_done_t e = {.status = (uint32_t)stopped, .number = (uint8_t)(stopped ? 0 : S->scan_air_n)};
            if (s_scan_h) s_scan_h(NULL, WIFI_EVENT, WIFI_EVENT_SCAN_DONE, &e);
        }
        if (s_wev_kind && S->now >= s_wev_due) {
            const int k = s_wev_kind;
            s_wev_kind = 0;
            if (k == 1 && S->air[s_wev_idx].up) {
                s_wconn = s_wev_idx + 1;
                snprintf(S->sta_now, sizeof(S->sta_now), "%s", S->air[s_wev_idx].ssid);
                S->sta_up_n++;
                ip_event_got_ip_t e = {.ip_info.ip.addr = 0x0A01A8C0};
                if (s_ip_h) s_ip_h(s_ip_arg, IP_EVENT, IP_EVENT_STA_GOT_IP, &e);
            } else {
                sim_sta_drop(k == 1 ? 200 : s_wev_reason);
            }
        }
    }
}
// T8: the Wi-Fi driver keeps its data in NVS — without storage esp_wifi_init fails (the firmware must not call it then)
esp_err_t esp_wifi_init(const wifi_init_config_t *c) { boot_api("esp_wifi_init"); S->wifi_inits++; return S->nvs_down ? ESP_ERR_NVS_NOT_INITIALIZED : ESP_OK; }
esp_err_t esp_wifi_set_storage(wifi_storage_t s) { return ESP_OK; }
esp_err_t esp_wifi_set_mode(wifi_mode_t m) { if (!S->wifi_inits) S->wifi_noinit++; s_wmode = m; sim_ap_track(); return ESP_OK; }
esp_err_t esp_wifi_get_config(wifi_interface_t i, wifi_config_t *c) { *c = s_wcfg[i]; return ESP_OK; }
esp_err_t esp_wifi_set_config(wifi_interface_t i, wifi_config_t *c)
{
    if (i == WIFI_IF_AP && s_wmode != WIFI_MODE_AP && s_wmode != WIFI_MODE_APSTA) return SIM_ERR_WIFI_MODE;
    if (i == WIFI_IF_AP) S->ap_cfg_sets++;
    if (i == WIFI_IF_AP && (S->ap_cfg_refuse == 2 || (S->ap_cfg_refuse == 1 && c->ap.authmode == WIFI_AUTH_WPA2_WPA3_PSK))) return ESP_FAIL;
    s_wcfg[i] = *c;
    s_wcfg_set[i] = 1;
    if (i == WIFI_IF_AP && S->ap_mode_down == 1 && c->ap.authmode == WIFI_AUTH_WPA2_WPA3_PSK) s_wcfg[i].ap.authmode = WIFI_AUTH_WPA2_PSK;
    if (i == WIFI_IF_AP && S->ap_mode_down == 2) s_wcfg[i].ap.authmode = WIFI_AUTH_OPEN;
    if (i == WIFI_IF_AP && S->ap_mode_down == 3) memset(s_wcfg[i].ap.password, 0, sizeof(s_wcfg[i].ap.password));   // mode kept, password lost
    return ESP_OK;
}
esp_err_t esp_wifi_start(void)
{
    s_wstarted = 1;
    if (!s_wev_task_up) { s_wev_task_up = 1; task_new(sim_wev_task, "sys_evt", NULL, 20, 1); }
    sim_ap_track();
    return ESP_OK;
}
esp_err_t esp_wifi_stop(void) { s_wstarted = 0; s_wconn = 0; S->sta_now[0] = 0; s_wev_kind = 0; sim_ap_track(); return ESP_OK; }
esp_err_t esp_wifi_connect(void)
{
    if (!S->wifi_inits) S->wifi_noinit++;
    if (!s_wstarted) return 0x3002;   // ESP_ERR_WIFI_NOT_STARTED
    if (s_wconn) return ESP_OK;
    // The driver reports "left the network" (esp_wifi_disconnect, ASSOC_LEAVE) before the new attempt starts; the model has one
    // pending event, so that report is delivered here instead of being replaced by the outcome of the attempt.
    if (s_wev_kind == 2 && s_wev_reason == WIFI_REASON_ASSOC_LEAVE) { s_wev_kind = 0; sim_sta_drop(WIFI_REASON_ASSOC_LEAVE); }
    S->sta_tries++;
    const char *ss = (const char *)s_wcfg[WIFI_IF_STA].sta.ssid, *pw = (const char *)s_wcfg[WIFI_IF_STA].sta.password;
    for (int i = 0; i < 4; i++)
        if (S->air[i].up && S->air[i].ssid[0] && !strcmp(S->air[i].ssid, ss) && !strcmp(S->air[i].pass, pw)) {
            sim_wev_post(1, i, 1500 * MS, 0);
            return ESP_OK;
        }
    for (int i = 0; i < 4; i++)           // the network is there, the password is not its password: the handshake times out (wifi.rst)
        if (S->air[i].up && S->air[i].ssid[0] && !strcmp(S->air[i].ssid, ss) && S->air[i].pass[0] && pw[0]) {
            sim_wev_post(2, 0, 3000 * MS, WIFI_REASON_HANDSHAKE_TIMEOUT);
            return ESP_OK;
        }
    sim_wev_post(2, 0, 3000 * MS, 201);   // NO_AP_FOUND — the attempt failed
    return ESP_OK;
}
esp_err_t esp_wifi_disconnect(void)
{
    s_wev_kind = 0;
    if (s_wconn) { s_wconn = 0; S->sta_now[0] = 0; sim_wev_post(2, 0, 10 * MS, 8); }   // ASSOC_LEAVE
    return ESP_OK;
}
esp_err_t esp_wifi_set_ps(wifi_ps_type_t t) { if (!S->wifi_inits) S->wifi_noinit++; return ESP_OK; }
esp_err_t esp_wifi_get_ps(wifi_ps_type_t *t) { *t = WIFI_PS_NONE; return ESP_OK; }
esp_err_t esp_wifi_ap_get_sta_list(wifi_sta_list_t *l) { memset(l, 0, sizeof(*l)); l->num = sim_ap_air() ? S->ap_clients : 0; return ESP_OK; }
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *r)
{
    if (!s_wconn) return ESP_FAIL;
    memset(r, 0, sizeof(*r));
    r->rssi = -52; r->primary = 36;
    return ESP_OK;
}
// Search for networks (esp_wifi.h:520-555, 607, 640, 674): the result list lives in the driver until it is taken or cleared.
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *c, bool block)
{
    if (!S->wifi_inits) S->wifi_noinit++;
    if (!s_wstarted) return 0x3002;
    S->scan_starts++;
    if (block) S->scan_blocking++;
    if (S->scan_refuse) return ESP_FAIL;
    if (s_scan_run == 1) { S->scan_double++; return ESP_FAIL; }
    S->scan_held = 0;                         // a new search drops the previous list
    s_scan_run = 1;
    s_scan_due = S->now + (int64_t)(S->scan_ms ? S->scan_ms : 6000) * MS;
    return ESP_OK;
}
esp_err_t esp_wifi_scan_stop(void)
{
    S->scan_stops++;
    if (s_scan_run == 1) { S->scan_held = 1; s_scan_run = S->scan_stop_event ? 2 : 0; s_scan_due = S->now + 10 * MS; }
    return ESP_OK;
}
esp_err_t esp_wifi_clear_ap_list(void) { S->scan_held = 0; return ESP_OK; }
esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *r)
{
    int ord[48], cnt = S->scan_held ? S->scan_air_n : 0;
    for (int i = 0; i < cnt; i++) {           // strongest first, as the driver sorts
        int j = i;
        for (; j > 0 && S->scan_air[ord[j - 1]].rssi < S->scan_air[i].rssi; j--) ord[j] = ord[j - 1];
        ord[j] = i;
    }
    if (cnt > *n) cnt = *n;
    for (int i = 0; i < cnt; i++) {
        memset(&r[i], 0, sizeof(r[i]));
        memcpy(r[i].ssid, S->scan_air[ord[i]].ssid, 33);
        r[i].rssi = (int8_t)S->scan_air[ord[i]].rssi;
        r[i].authmode = S->scan_air[ord[i]].open ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    }
    *n = (uint16_t)cnt;
    S->scan_held = 0;                         // "frees the memory" whatever the count
    return ESP_OK;
}
static int sim_scan_running(void) { return s_scan_run == 1; }
esp_err_t esp_wifi_set_band_mode(wifi_band_mode_t m) { return ESP_OK; }
esp_err_t esp_wifi_get_band_mode(wifi_band_mode_t *m) { *m = WIFI_BAND_MODE_AUTO; return ESP_OK; }
esp_err_t esp_wifi_set_protocols(wifi_interface_t i, wifi_protocols_t *p) { return ESP_OK; }
esp_err_t esp_wifi_get_protocols(wifi_interface_t i, wifi_protocols_t *p) { memset(p, 0, sizeof(*p)); return ESP_OK; }
esp_err_t esp_wifi_set_bandwidths(wifi_interface_t i, wifi_bandwidths_t *b) { return ESP_OK; }
esp_err_t esp_wifi_get_bandwidths(wifi_interface_t i, wifi_bandwidths_t *b) { memset(b, 0, sizeof(*b)); return ESP_OK; }
esp_err_t esp_wifi_sta_get_negotiated_phymode(wifi_phy_mode_t *m) { return ESP_FAIL; }
int64_t esp_wifi_get_tsf_time(wifi_interface_t i) { return 0; }
esp_err_t esp_wifi_enable_tx_statistics(esp_wifi_aci_t a, bool en) { return ESP_OK; }
esp_err_t esp_wifi_get_tx_statistics(esp_wifi_aci_t a, esp_test_tx_statistics_t *ts, esp_test_tx_fail_statistics_t *tf) { return ESP_FAIL; }
esp_err_t esp_wifi_clr_tx_statistics(esp_wifi_aci_t a) { return ESP_OK; }
void esp_test_clr_hw_statistics(void) {}
esp_err_t mdns_init(void) { S->mdns_inits++; S->mdns_own[0] = 0; S->mdns_own_ip = 0; return ESP_OK; }   // a start of the module: nothing is announced yet
esp_err_t mdns_hostname_set(const char *h) { return ESP_OK; }
// A second host name with its own address list (mdns.h:256, 271): add once, then set the address.
esp_err_t mdns_delegate_hostname_add(const char *h, const mdns_ip_addr_t *a)
{
    if (!S->mdns_inits || S->mdns_own[0]) return ESP_FAIL;
    snprintf(S->mdns_own, sizeof(S->mdns_own), "%s", h);
    S->mdns_own_ip = a->addr.u_addr.ip4.addr; S->mdns_own_sets++;
    return ESP_OK;
}
esp_err_t mdns_delegate_hostname_set_address(const char *h, const mdns_ip_addr_t *a)
{
    if (strcmp(S->mdns_own, h)) return ESP_FAIL;
    S->mdns_own_ip = a->addr.u_addr.ip4.addr; S->mdns_own_sets++;
    return ESP_OK;
}
uint32_t esp_random(void) { S->rnd = S->rnd * 1664525u + 1013904223u + (uint32_t)S->now; return S->rnd ^ (S->rnd >> 15); }
esp_err_t mdns_service_add(const char *inst, const char *svc, const char *proto, uint16_t port, void *txt, size_t n) { return ESP_OK; }
int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < slen; i += 3) {
        uint32_t v = src[i] << 16 | (i + 1 < slen ? src[i + 1] << 8 : 0) | (i + 2 < slen ? src[i + 2] : 0);
        if (o + 4 >= dlen) return -1;
        dst[o++] = T[v >> 18 & 63];
        dst[o++] = T[v >> 12 & 63];
        dst[o++] = i + 1 < slen ? T[v >> 6 & 63] : '=';
        dst[o++] = i + 2 < slen ? T[v & 63] : '=';
    }
    dst[o] = 0;
    *olen = o;
    return 0;
}
const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : e == ESP_ERR_TIMEOUT ? "ESP_ERR_TIMEOUT" : "ESP_ERR"; }
void sim_error_check_failed(esp_err_t e, const char *file, int line, const char *expr)
{
    fprintf(stderr, "ESP_ERROR_CHECK %s:%d %s = %d\n", file, line, expr, e);
    abort();
}
size_t strlcpy(char *dst, const char *src, size_t n)
{
    size_t l = strlen(src);
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(dst, src, c); dst[c] = 0; }
    return l;
}
static vprintf_like_t s_vpf;
static int sim_vsink(const char *fmt, va_list ap) { return 0; }   // the console: nothing is printed by the model
vprintf_like_t esp_log_set_vprintf(vprintf_like_t f) { boot_api("esp_log_set_vprintf"); vprintf_like_t o = s_vpf; s_vpf = f; return o ? o : sim_vsink; }
void esp_log_level_set(const char *tag, esp_log_level_t l) {}
static void sim_vpf_call(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    s_vpf(fmt, ap);
    va_end(ap);
}
void sim_log(int lvl, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(S->log_last, sizeof(S->log_last), fmt, ap);
    va_end(ap);
    if (S->verbose > 1) fprintf(stderr, "    [%.3f %s] %s\n", S->now / 1e6, S->cur >= 0 ? S->t[S->cur].name : "-", S->log_last);
    // T8: the message also goes through the function the firmware registered (esp_log_set_vprintf → main.c log_vprintf → s_log), as in
    // IDF: otherwise GET /api/log is empty in the model and "no password in the log" proves nothing.
    if (s_vpf) {
        char line[260];
        snprintf(line, sizeof(line), "%c %s: %s\n", "?EWI"[lvl & 3], tag, S->log_last);
        sim_vpf_call("%s", line);
    }
}
const char sim_index_html_start[] __asm__("_binary_index_html_start") = "<html></html>";
__asm__(".globl _binary_index_html_end\n.set _binary_index_html_end, _binary_index_html_start + 13");   // the end follows the start
const char sim_setup_html_start[] __asm__("_binary_setup_html_start") = "<html>setup</html>";
const char sim_login_html_start[] __asm__("_binary_login_html_start") = "<html>login</html>";
__asm__(".globl _binary_login_html_end\n.set _binary_login_html_end, _binary_login_html_start + 18");
__asm__(".globl _binary_setup_html_end\n.set _binary_setup_html_end, _binary_setup_html_start + 18");   // the end follows the start
