// DPOS350P service ESP module: safe pins, Wi-Fi with web setup, Wi-Fi update with rollback, debugging without USB.
// In this version the firmware drives no signal on any line to the device.
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_he.h"
#include "esp_mac.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_core_dump.h"
#include "esp_flash.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/gpio.h"
#include "driver/temperature_sensor.h"
#include "driver/ledc.h"
#if CONFIG_IDF_TARGET_ESP32C5
#include "driver/rtc_io.h"
#endif
#include "soc/gpio_reg.h"
#include "soc/soc.h"
#include "cJSON.h"
#include "mdns.h"
#include "pins.h"
#include "auth_logic.h"         // T8: start-up state and password rules (no password comes from the build)
#include "cfg_logic.h"          // NVS port layer (defined in upd_esp.c)
#include "freertos/semphr.h"
#include "fan_logic.c"            // fan level decision: a pure function, PC test test/test_fan_logic.c
#include "key_logic.c"            // M1-A: hold key (ESP module spec, rules 5.3, 5.4) - pure decisions, PC test test/test_key_logic.c

static const char *TAG = "dposesp";

// M1-B: network timings (S3, S4, retry) are in net_logic.h; there is no restart without network (NET_REBOOT_S of 0.13.x) - S3, R-32
#define OTA_CONFIRM_S   300   // new firmware without confirmation from the PC is rolled back
#define SAMPLE_MAX_MS   500   // limit of the /api/pins/sample window
#define SLEEP_LOW_S       5   // device RESET at zero for this many seconds - the device is off, go to sleep
#define SLEEP_GRACE_S   120   // after power-up do not sleep: one can connect and update even if the device is off
#define STAY_MAX_MIN    240   // limit of /api/stay
#define FAN_MIN_PCT      20   // not lower than this: airflow is needed
// FAN_HOT_C, FAN_COOL_C, FAN_COOL_S, FAN_STREAM_PCT are in fan_logic.h
#define JTAG_HALF_US      5   // TCK half-period: about 100 kHz, the wires are long
#define LOG_SIZE       8192
#define HTTP_RECV_S      30   // HTTP server: wait for one piece of a request

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char setup_html_start[] asm("_binary_setup_html_start");   // T8: first-setup page (NEVER SET UP only)
extern const char setup_html_end[] asm("_binary_setup_html_end");
extern const char login_html_start[] asm("_binary_login_html_start");   // the module's own login page: one field, the password
extern const char login_html_end[] asm("_binary_login_html_end");

static esp_netif_t *s_sta, *s_ap;
static char s_sta_ssid[33];
static bool s_sta_configured, s_sta_connected, s_ap_on;
static volatile bool s_ota_pending;
static volatile bool s_ota_busy;       // firmware reception in progress
static int64_t s_stay_until_us;        // do not sleep before this moment (/api/stay, margin after start)
static int64_t s_sta_lost_us;      // when the network connection was lost (or never appeared) - for the HT40 and band fallback
static int64_t s_sta_up_us;        // when it appeared
static bool s_auth_set;            // false - no login is accepted (NEVER SET UP, LOCKED) or none is asked (SET UP by the choice "no login")
// T8 (D1): the admin password in force - the one that was stored when the module started. Read from NVS once (auth_load) and used by
// both logins, the web header above and the first line of port 5350, until the next start: a change by /api/passwords or by frame 11
// op 4, and a reset by op 5, take effect for both at the same moment - the restart.
static char s_admin_pw[AUTH_PASS_BUF];
static temperature_sensor_handle_t s_tsens;
static int s_fan_pct = 100, s_fan_hz;
static int s_fan_user_pct = 100, s_fan_user_hz = 25000;   // set level (NVS / /api/fan); 100 % for heating - temporary
static bool s_fan_hot;
// 0.12.3: while the ESP itself sends a stream over Wi-Fi (wtest: pattern or SPI -> UDP/TCP) - not below 75 %;
// 100 % - only when the chip is > 75 degC (also during a stream), back after <= 65 degC for 30 s. After the stream - the idle level (/api/fan pct).
// /api/fan?stream=0 (NVS) - the stream does not raise it. The decision is fan_decide() (fan_logic.c), applied by fan_update().
static bool s_fan_stream_boost = true;  // raising for the duration of a stream is allowed
static bool s_fan_stream;               // the level is currently raised by a stream
// 0.13.3: last chip temperature x10 degC (fan_update, every 2 s; INT16_MIN = none) - for the SPI status (spilink.c type 5)
static volatile int16_t s_temp_x10 = INT16_MIN;
static struct fan_state s_fan_st;
static SemaphoreHandle_t s_fan_mx;
static void fan_update(void);           // after wtest.c: looks at s_wt.busy

static const struct { const char *name; int pin; } PINS[] = {
    {"reset", PIN_RESET}, {"cs", PIN_CS}, {"mosi", PIN_MOSI}, {"clk", PIN_CLK}, {"miso", PIN_MISO},
    {"tck", PIN_TCK}, {"tms", PIN_TMS}, {"tdi", PIN_TDI}, {"tdo", PIN_TDO},
    {"fan", PIN_FAN}, {"sda", PIN_SDA}, {"scl", PIN_SCL},
};
#define PINS_N (sizeof(PINS) / sizeof(PINS[0]))

// ---------- in-memory log: read over the network when USB is not available ----------

static char *s_log;                    // PSRAM since 0.10.1 (8 KB of internal memory went to the SPI channel queues)
static size_t s_log_pos;
static bool s_log_wrapped;
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_log_next;

static int log_vprintf(const char *fmt, va_list ap)
{
    char buf[200];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(buf, sizeof(buf), fmt, copy);
    va_end(copy);
    if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
    portENTER_CRITICAL(&s_log_mux);
    for (int i = 0; i < n; i++) {
        s_log[s_log_pos++] = buf[i];
        if (s_log_pos == LOG_SIZE) {
            s_log_pos = 0;
            s_log_wrapped = true;
        }
    }
    portEXIT_CRITICAL(&s_log_mux);
    return s_log_next(fmt, ap);
}

// ---------- pins ----------

#include "lines.c"                     // M0-A: TMS pull-up by RESET (Lin-7), "line active without a command" (Lin-5)

static void pins_safe(void)
{
#if CONFIG_IDF_TARGET_ESP32C5
    // After sleep the low-power pins stay in RTC mode and on hold.
    rtc_gpio_force_hold_dis_all();
    rtc_gpio_deinit(PIN_RESET);
    rtc_gpio_deinit(PIN_TDO);
    rtc_gpio_deinit(PIN_TMS);
    rtc_gpio_deinit(PIN_TCK);
    rtc_gpio_deinit(PIN_BTN);
#endif
    // All lines to the device are inputs without pulls: they are set externally by resistors and by the device itself.
    gpio_config_t c = {
        .pin_bit_mask = BIT64(PIN_RESET) | BIT64(PIN_CS) | BIT64(PIN_MOSI) | BIT64(PIN_CLK) | BIT64(PIN_MISO) |
                        BIT64(PIN_TDI) | BIT64(PIN_TDO) | BIT64(PIN_FAN) | BIT64(PIN_SDA) | BIT64(PIN_SCL),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (s_fan_pct < 100) c.pin_bit_mask &= ~BIT64(PIN_FAN);   // do not drop the fan PWM: without it the fan runs at full speed
    gpio_config(&c);
    // TCK to ground - like the external resistor. TMS - input without pulls; the pull-up (keeps the FPGA JTAG idle) - only with
    // RESET = 1, set by ln_tms_pull_apply() at the end (M0-A, Lin-7; in 0.13.11 it was enabled here without checking RESET).
    c.pin_bit_mask = BIT64(PIN_TCK);
    c.pull_down_en = GPIO_PULLDOWN_ENABLE;
    gpio_config(&c);
    c.pin_bit_mask = BIT64(PIN_TMS);
    c.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config(&c);
#ifdef PIN_BTN
    // Button key: input with a pull-down in addition to the external 100 kOhm - the button is released.
    c.pin_bit_mask = BIT64(PIN_BTN);
    c.pull_up_en = GPIO_PULLUP_DISABLE;
    c.pull_down_en = GPIO_PULLDOWN_ENABLE;
    gpio_config(&c);
#endif
#if CONFIG_IDF_TARGET_ESP32C5
    // Clear the per-pin hold set by rtc_gpio_isolate() before sleep (bit LP_AON.gpio_hold0). force_hold_dis_all
    // clears only the global "hold all" and does not touch this bit; LP_AON survives sleep and a software reset. Without this, after
    // the first sleep the button key (GPIO3) is frozen as an input and does not press (2026-11-08). Cleared after configuration - the level is already set.
    static const gpio_num_t held[] = {PIN_TMS, PIN_TCK, PIN_TDO,
#ifdef PIN_BTN
                                      PIN_BTN,
#endif
    };
    for (int i = 0; i < sizeof(held) / sizeof(held[0]); i++) {
        rtc_gpio_hold_dis(held[i]);
        gpio_hold_dis(held[i]);
    }
#endif
    ln_tms_pull_apply();   // M0-A (Lin-7): RESET has been read (the input is already enabled) - TMS pull-up only when it is 1
}

// Which of the lines to the device are enabled as outputs: must be 0. The fan pin goes to its own transistor and is not counted.
static uint32_t pins_driven(void)
{
    uint32_t en = REG_READ(GPIO_ENABLE_REG), mask = 0;
    for (int i = 0; i < PINS_N; i++) mask |= BIT(PINS[i].pin);
    return en & mask & ~BIT(PIN_FAN);
}

#ifdef PIN_BTN
// Device power button via the AO3400A switch (drain -> K2, source -> K1 = ground; measured with the case opened 2026-11-08).
// 1 on the gate = button pressed: the device powers on or off, as with a finger; holding keeps the power on
// while the FPGA loads its design and releases its own hold line. Released = input with a pull-down.
#define BTN_MAX_MS 600000
static bool auth_ok(httpd_req_t *req);
static esp_err_t send_json(httpd_req_t *req, cJSON *j);
static esp_timer_handle_t s_btn_timer;
static int64_t s_btn_until_us;     // 0 = released
static uint32_t s_btn_presses;

// M1-A (ESP module spec rules 5.3, 5.4; Ch-007; key_logic.h). Two kinds of press:
//  - "press for N ms" (/api/button?ms=N) - a command of the requester: power the device on or off, as with a finger (safety rules items 13, 19);
//    the duration is set by the requester, the btn_timer_cb timer releases it (the requester's decision, not the module's - behaviour as in 0.13.11);
//  - "hold" (s_btn_hold): FPGA design loading by frames 7/8 (fs_task) and /api/button?hold=1 (direct PC path). No duration
//    (Lin-4): s_btn_until_us = INT64_MAX ("pressed", no timer). Released only by: rule 5.3 at the end of FPGA design
//    loading (key_rule_check - pin 6 = 1 via JTAG), a command of the requester (btn_cmd_release: frame 10 op 6 and /api/button/release -
//    unconditionally; /api/button?ms=0 - only when the JTAG flag is free, otherwise 409) and RESET = 0 for more than 5 s in a row (btn_off_cb).
//    A module restart, rollback, or sleep while the key is pressed waits (restart_later, monitor_task); there is no restart without network (M1-B, S3);
//    a crash is the residual case. While the key is pressed "for N ms", FPGA design loading does not start (key_ms_pressed, M1-S return 1).
static volatile bool s_btn_hold;          // key pressed as a hold (no duration)
static esp_timer_handle_t s_btn_off_timer;  // watcher for RESET = 0 in a row (only while s_btn_hold)
static struct key_off s_btn_off;
// counters (in /api/status "key"): rule 5.3 released / left pressed; requester command; RESET = 0 > 5 s; restart waited
static uint32_t s_key_rule_rel, s_key_rule_kept, s_key_cmd_rel, s_key_off_rel, s_key_restart_wait;
static uint32_t s_key_rule_torn;   // M1-S return 1 (M-3): a rule 5.3 read does not count - a RESET edge or a JTAG operation not put on the lines
static int s_key_last_pin6 = -1, s_key_last_ctl6 = -1, s_key_last_id = -1;   // last rule 5.3 read (-1 - none yet)

static void btn_release(void *arg)
{
    gpio_set_level(PIN_BTN, 0);
    gpio_set_direction(PIN_BTN, GPIO_MODE_INPUT);
    s_btn_until_us = 0;
    s_btn_hold = false;
    ln_cmd_clr(BIT(PIN_BTN));      // M0-A (Lin-5): after the output is disabled
}

// "Press for N ms" timer. The timer never releases a hold (M1-A): a hold press stops the timer, and if its
// handler is already queued in the esp_timer task, it sees s_btn_hold and does nothing.
static void btn_timer_cb(void *arg)
{
    if (!s_btn_hold) btn_release(NULL);
}

static void btn_press(int ms)
{
    if (!s_btn_timer) {
        const esp_timer_create_args_t a = {.callback = btn_timer_cb, .name = "btn"};
        esp_timer_create(&a, &s_btn_timer);
    }
    esp_timer_stop(s_btn_timer);
#if CONFIG_IDF_TARGET_ESP32C5
    rtc_gpio_hold_dis(PIN_BTN);    // in case of a hold after sleep (see pins_safe)
#endif
    gpio_hold_dis(PIN_BTN);
    ln_cmd_set(BIT(PIN_BTN));      // M0-A (Lin-5): before the output is enabled
    gpio_set_level(PIN_BTN, 1);
    gpio_set_direction(PIN_BTN, GPIO_MODE_OUTPUT);
    s_btn_until_us = esp_timer_get_time() + ms * 1000LL;
    s_btn_presses++;
    esp_timer_start_once(s_btn_timer, ms * 1000LL);
}

// M1-A: RESET watcher during a hold - step KEY_WATCH_US (esp_timer task), decision key_off_step: RESET = 0 in a row >= 5 s
// (edges are counted by the RESET interrupt, lines.c) - an intentional power-off, the key is released unconditionally (rule 5.3 exception).
static void btn_off_cb(void *arg)
{
    if (!s_btn_hold) return;
    if (key_off_step(&s_btn_off, esp_timer_get_time(), gpio_get_level(PIN_RESET), s_ln_rst_edges, s_ln_isr_err == ESP_OK) &&
        s_btn_hold) {
        btn_release(NULL);
        s_key_off_rel++;
        ESP_LOGW(TAG, "hold key released: RESET = 0 for longer than %d s (device off)", (int)(KEY_OFF_US / 1000000));
    }
}

// The watcher is created and running - without it a hold does not start (fs_task, /api/button?hold=1). The timer runs all the time after
// the first hold: without a hold the handler does nothing (does not touch pins).
static bool btn_hold_ready(void)
{
    if (!s_btn_off_timer) {
        const esp_timer_create_args_t a = {.callback = btn_off_cb, .name = "btn_off", .skip_unhandled_events = true};
        if (esp_timer_create(&a, &s_btn_off_timer) != ESP_OK) { s_btn_off_timer = NULL; return false; }
    }
    static bool running;
    if (!running) running = esp_timer_start_periodic(s_btn_off_timer, KEY_WATCH_US) == ESP_OK;
    return running;
}

// Press as a hold (the caller checked btn_hold_ready and RESET = 1). The "press for N ms" timer is stopped: a previous
// press for N ms becomes a hold.
static void btn_press_hold(void)
{
    if (s_btn_timer) esp_timer_stop(s_btn_timer);
    key_off_reset(&s_btn_off);
    s_btn_hold = true;             // before the output is enabled: the "press for N ms" timer and the watcher see the hold
    s_btn_until_us = INT64_MAX;
#if CONFIG_IDF_TARGET_ESP32C5
    rtc_gpio_hold_dis(PIN_BTN);
#endif
    gpio_hold_dis(PIN_BTN);
    ln_cmd_set(BIT(PIN_BTN));
    gpio_set_level(PIN_BTN, 1);
    gpio_set_direction(PIN_BTN, GPIO_MODE_OUTPUT);
    s_btn_presses++;
}

// Requester command "release key": an intentional power-off - an exception to rule 5.3, unconditional and at any
// moment (including during FPGA design loading). -> whether the key was pressed.
static bool btn_cmd_release(void)
{
    const bool was = s_btn_until_us != 0 || (s_ln_cmd & BIT(PIN_BTN));
    if (s_btn_timer) esp_timer_stop(s_btn_timer);
    btn_release(NULL);
    if (was) s_key_cmd_rel++;
    return was;
}

static bool btn_take(void);
static void fl_busy_give(void);
static int key_rule_check(void);
static bool key_id_ok(void);
// POST /api/button?ms=N: press for N ms (1...600000); ms=0 - release immediately (the "release key" command, including a hold),
// but, like all of /api/button, with the JTAG flag busy - 409 with no action; the unconditional command is /api/button/release (M-2).
// M1-A: ?hold=1 - press as a hold (direct PC path): only with RESET = 1 and the FPGA IDCODE; released by rule 5.3 at
// the end of /api/fpga/load, a command, or RESET = 0 > 5 s. A press for N ms during a hold - 409 (the timer would release the hold).
// The press is under the JTAG flag (btn_take): FPGA design loading and restart, once they own the flag, will not catch a press midway.
static bool jtag_busy_reply(httpd_req_t *req);
static esp_err_t h_button(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;   // 0.13.2: the key is held by FPGA design loading (release via /api/button/release)
    char q[48], v[12];
    int ms = -1, hold = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "ms", v, sizeof(v)) == ESP_OK) ms = atoi(v);
        if (httpd_query_key_value(q, "hold", v, sizeof(v)) == ESP_OK) hold = !strcmp(v, "1");
    }
    if (hold && ms < 0) ms = 1;                // hold=1 without ms
    if (ms < 0 || ms > BTN_MAX_MS || (hold && ms == 0)) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "ms=0..600000 | hold=1");
    }
    const char *why = NULL;
    if (ms == 0) {
        btn_cmd_release();
    } else if (!btn_take()) {
        why = "busy: FPGA load, JTAG or restart";
    } else {
        if (s_btn_hold) why = "key held for power (S3 5.3): release with /api/button/release";
        else if (hold && !gpio_get_level(PIN_RESET)) why = "instrument is off";
        else if (hold && !btn_hold_ready()) why = "no key watcher";
        else if (hold && !key_id_ok()) why = "idcode";
        else if (hold) btn_press_hold();
        else btn_press(ms);
        fl_busy_give();
    }
    if (why) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, why);
    }
    ESP_LOGW(TAG, "power button: %s %d ms", hold ? "hold" : "press", hold ? -1 : ms);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "ms", hold ? -1 : ms);
    cJSON_AddNumberToObject(j, "hold", s_btn_hold);
    cJSON_AddNumberToObject(j, "presses", s_btn_presses);
    cJSON_AddNumberToObject(j, "instrument_on", gpio_get_level(PIN_RESET));
    return send_json(req, j);
}

// M1-A: POST /api/button/release - the requester command "release key" over HTTP: unconditional, at any moment.
static esp_err_t h_button_release(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    const bool was = btn_cmd_release();
    ESP_LOGW(TAG, "power button: \"release key\" command (was held: %d)", was);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "released", was);
    cJSON_AddNumberToObject(j, "instrument_on", gpio_get_level(PIN_RESET));
    return send_json(req, j);
}
#endif

// ---------- crashes: pins on panic and a log that survives sleep (0.13.5, ESK-4 Z2/Z3) ----------
// A panic goes vectors.S -> panic_handler() -> esp_panic_handler() (esp_system/port/panic_handler.c, panic.c IDF 5.5.6), then
// register dump to UART, core dump to flash, panic_restart() -> esp_restart_noos(): only the processor is reset, GPIOs
// stay as they were until pins_safe() of the new start (~1 s). Handlers from esp_register_shutdown_handler() are called only by
// esp_restart() (esp_system.c); the panic path does not call them. Therefore esp_panic_handler() is wrapped (-Wl,--wrap, main/CMakeLists.txt):
// the wrapper first releases the button key and drops all outputs to the device, then writes the log and hands control to IDF.
#include "hal/gpio_ll.h"
#include "esp_private/panic_internal.h"
#include "esp_attr.h"
#if __riscv
#include "riscv/rvruntime-frames.h"
#endif

#define CRASH_MAGIC 0x32534343u          // "CCS2" (0.13.11: + test_hdl_us, restarts, restart_held; an old CCS1 log is reset)
typedef struct {
    uint32_t magic;
    uint32_t boots, wakes, panics;       // starts in total, of which wake-ups from sleep; panics (including watchdogs)
    uint32_t last_boot;                  // number of the start in which the last panic happened
    uint32_t exc, pc, ra, cause, tval;   // panic_exception_t, mepc, ra, mcause, mtval
    int64_t uptime_us;                   // time from start to the panic
    char reason[40], task[16];
    int64_t test_trig_us, test_rel_us;   // test panic: timestamp before the crash and after the pins are released (same systimer scale)
    int64_t test_hdl_us;                 // 0.13.11: the same at entry to esp_panic_handler (the former release point, 84 us in r7 1g)
    uint32_t restarts, restart_held;     // 0.13.11: esp_restart() total; of these with the button key pressed (must be 0, W-5)
    uint32_t crc;                        // CRC32 of everything above
} crash_log_t;
static RTC_NOINIT_ATTR crash_log_t s_crash;   // C5 LP RAM stays powered during sleep (no SOC_PM_SUPPORT_RTC_FAST_MEM_PD), not cleared on reset
static crash_log_t s_crash_boot;              // copy at start time: this is what /api/status shows
static esp_err_t s_shutdown_err = ESP_FAIL;   // result of esp_register_shutdown_handler(pins_release_shutdown)
static uint32_t s_test_panic_aborted;          // test crash cancelled after the pause (key, window, update)

static uint32_t IRAM_ATTR crash_crc(const crash_log_t *c)
{
    // a simple mixing checksum: no ROM/flash functions, usable in the panic handler
    const uint32_t *w = (const uint32_t *)c;
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < offsetof(crash_log_t, crc) / 4; i++) h = (h ^ w[i]) * 0x01000193u;
    return h;
}

// All lines to the device become inputs. Registers only (inline gpio_ll), no locks and no code in flash: usable in a panic.
// Order for each pin: clear the GPIO output enable, then return the pin from the peripheral signal to plain GPIO -
// so there is no instantaneous output at the old GPIO level (MISO window: the SPI2 output is dropped in the second step).
static void IRAM_ATTR pins_release_now(void)
{
#ifdef PIN_BTN
    gpio_ll_set_level(&GPIO, PIN_BTN, 0);      // button key first: gate to ground, then input (100 kOhm to ground externally)
    gpio_ll_output_disable(&GPIO, PIN_BTN);
    gpio_ll_matrix_out_default(&GPIO, PIN_BTN);
    gpio_ll_pulldown_en(&GPIO, PIN_BTN);
#endif
    static const DRAM_ATTR uint8_t lines[] = {PIN_MISO, PIN_RESET, PIN_CS, PIN_MOSI, PIN_CLK, PIN_TDI, PIN_TCK, PIN_TMS, PIN_TDO};
    for (int i = 0; i < sizeof(lines); i++) {
        gpio_ll_output_disable(&GPIO, lines[i]);
        gpio_ll_matrix_out_default(&GPIO, lines[i]);
    }
    // M0-A (Lin-7): drop the TMS pull-up - nobody reads RESET until the new start (GPIOs survive a processor restart);
    // the new start enables it only after reading RESET = 1 (pins_safe -> ln_tms_pull_apply).
    gpio_ll_pullup_dis(&GPIO, PIN_TMS);
}

// 0.13.11 (T-042, 1g): the pins are released at the very entry to crash handling, before panic_handler(). Between exception entry
// and IDF esp_panic_handler() there is code in flash (CONFIG_ESP_PANIC_HANDLER_IRAM = n, esp_system/linker.lf): panic_handler,
// watchdogs (feed/enable_rtc/disable_timg), panic_soc/arch_fill_info - ~0.9 KB, ~28 cache lines of 32 B, each
// read from DIO 80 MHz flash on a miss (~2 us): that added up to 84 us (r7 1g). vectors.S calls xt_unhandled_exception
// (exception) and panicHandler (interrupt: watchdog, cache error) - both are IRAM_ATTR, global, called via
// an R_RISCV_CALL_PLT relocation from vectors.S.obj (libriscv.a), so -Wl,--wrap replaces them (main/CMakeLists.txt). Other
// callers (task_wdt.c task_wdt_timeout_abort, port.c coprocessor in ISR) are also crash-only. Single core
// (CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE): panic_handler always reaches esp_panic_handler, so releasing here changes
// only the timing, not the outcome. Before panic_enable_cache(): pins_release_now - registers and DRAM only; the timestamp - only in
// a test crash (cache is certainly enabled: h_test_panic runs in an ordinary task), esp_timer_get_time is in IRAM (ESP_TIMER_IN_IRAM).
// SEC-T-042 F2: the test-crash marker is in ordinary memory (.bss, cleared at every start) and uses a magic number, not fields
// of the RTC_NOINIT log (after power-up they hold garbage: a crash before esp_timer starts -> esp_timer_get_time through a null
// pointer -> repeated exception in a loop). Set only by h_test_panic in a critical section right before the crash.
#define TEST_PANIC_ARMED 0x54504e43u   // "CNPT"
static volatile uint32_t s_test_armed;
static int64_t s_rel_early_us;
void __real_xt_unhandled_exception(void *frame);
void __real_panicHandler(void *frame);
static inline void IRAM_ATTR panic_entry_release(void)
{
    pins_release_now();
    if (s_test_armed == TEST_PANIC_ARMED && !s_rel_early_us) s_rel_early_us = esp_timer_get_time();
}
void IRAM_ATTR __wrap_xt_unhandled_exception(void *frame)
{
    panic_entry_release();
    __real_xt_unhandled_exception(frame);
}
void IRAM_ATTR __wrap_panicHandler(void *frame)
{
    panic_entry_release();
    __real_panicHandler(frame);
}

void __real_esp_panic_handler(panic_info_t *info);
void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    pins_release_now();                        // second time (entry may not have gone through the wrappers above) - harmless
    int64_t now = esp_timer_get_time();        // esp_timer_impl_get_time: IRAM, no locks
    if (s_crash.magic == CRASH_MAGIC && s_crash.crc == crash_crc(&s_crash)) {
        s_crash.panics++;
        s_crash.last_boot = s_crash.boots;
        s_crash.exc = info->exception;
        s_crash.pc = (uint32_t)info->addr;
#if __riscv
        const RvExcFrame *f = info->frame;
        if (f) {
            s_crash.ra = f->ra;
            s_crash.cause = f->mcause;
            s_crash.tval = f->mtval;
        }
#endif
        s_crash.uptime_us = now;
        const char *r = info->reason ? info->reason : info->exception == PANIC_EXCEPTION_ABORT ? "abort" : "?";
        size_t i = 0;
        for (; i < sizeof(s_crash.reason) - 1 && r[i]; i++) s_crash.reason[i] = r[i];
        s_crash.reason[i] = 0;
        const char *t = pcTaskGetName(NULL);
        for (i = 0; t && i < sizeof(s_crash.task) - 1 && t[i]; i++) s_crash.task[i] = t[i];
        s_crash.task[i] = 0;
        if (s_crash.test_trig_us && !s_crash.test_rel_us) {
            s_crash.test_rel_us = s_rel_early_us ? s_rel_early_us : now;   // 0.13.11: release - at entry to the crash
            s_crash.test_hdl_us = now;
        }
        s_crash.crc = crash_crc(&s_crash);
    }
    __real_esp_panic_handler(info);
}

// esp_restart() (update, rollback, restart without network): the same pins before the restart.
// 0.13.11 (T-042, 1d): count of restarts and of restarts with the key pressed - W-5 requires /api/reboot and the restart after OTA
// to wait for FPGA design loading to finish; restart_held > 0 after a restart = the restart released the key, not the loading (bench check 1d).
static void pins_release_shutdown(void)
{
#ifdef PIN_BTN
    const bool held = s_btn_until_us || (REG_READ(GPIO_ENABLE_REG) & BIT(PIN_BTN));
#else
    const bool held = false;
#endif
    pins_release_now();
    if (s_crash.magic == CRASH_MAGIC && s_crash.crc == crash_crc(&s_crash)) {
        s_crash.restarts++;
        if (held) s_crash.restart_held++;
        s_crash.crc = crash_crc(&s_crash);
    }
}

// 0.13.11 (T-042, memory): the lowest internal-memory headroom while receiving a large HTTP body (FPGA design, ESP firmware).
// r7: internal_min 17156 -> 840 in step 0g (receiving a 444 KB design over HTTP): frames received but not yet read by the HTTP task
// sit in the internal Wi-Fi/lwIP buffers, as much as the TCP window allows (was 64 KB). Shown in /api/status upload_internal_min.
static uint32_t s_up_min_free = UINT32_MAX;
static void up_mem_note(void)
{
    uint32_t f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (f < s_up_min_free) s_up_min_free = f;
}

static void crash_boot(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    if (why == ESP_RST_POWERON || s_crash.magic != CRASH_MAGIC || s_crash.crc != crash_crc(&s_crash)) {
        memset(&s_crash, 0, sizeof(s_crash));
        s_crash.magic = CRASH_MAGIC;
    }
    s_crash.boots++;
    if (why == ESP_RST_DEEPSLEEP) s_crash.wakes++;
    s_crash.crc = crash_crc(&s_crash);
    s_crash_boot = s_crash;
    s_crash.test_trig_us = s_crash.test_rel_us = s_crash.test_hdl_us = 0;   // the test panic measurement is shown once
    s_crash.crc = crash_crc(&s_crash);
    s_shutdown_err = esp_register_shutdown_handler(pins_release_shutdown);   // rework 1: the result is visible in /api/status
    if (s_shutdown_err != ESP_OK) ESP_LOGE(TAG, "esp_restart handler not registered: %s", esp_err_to_name(s_shutdown_err));
}

static void crash_json(cJSON *j)
{
    const crash_log_t *c = &s_crash_boot;
    cJSON *o = cJSON_AddObjectToObject(j, "crash");
    cJSON_AddNumberToObject(o, "boots", c->boots);
    cJSON_AddNumberToObject(o, "wakes", c->wakes);
    cJSON_AddNumberToObject(o, "panics", c->panics);
    cJSON_AddBoolToObject(o, "restart_pins_ok", s_shutdown_err == ESP_OK);   // false: on esp_restart() the pins are not released in advance
    cJSON_AddNumberToObject(o, "test_aborted", s_test_panic_aborted);
    cJSON_AddNumberToObject(o, "restarts", c->restarts);             // 0.13.11: esp_restart() (reboot, OTA, rollback) since power-up
    cJSON_AddNumberToObject(o, "restart_held", c->restart_held);     // of these with the button key pressed: must be 0
    if (!c->panics) return;
    char hx[12];
    cJSON *l = cJSON_AddObjectToObject(o, "last");
    cJSON_AddNumberToObject(l, "boots_ago", c->boots - c->last_boot);
    cJSON_AddStringToObject(l, "reason", c->reason);
    cJSON_AddNumberToObject(l, "exception", c->exc);
    cJSON_AddStringToObject(l, "task", c->task);
    cJSON_AddNumberToObject(l, "uptime_s", c->uptime_us / 1000000.0);
    snprintf(hx, sizeof(hx), "0x%08lx", (unsigned long)c->pc);
    cJSON_AddStringToObject(l, "pc", hx);
    snprintf(hx, sizeof(hx), "0x%08lx", (unsigned long)c->ra);
    cJSON_AddStringToObject(l, "ra", hx);
    cJSON_AddNumberToObject(l, "mcause", c->cause);
    snprintf(hx, sizeof(hx), "0x%08lx", (unsigned long)c->tval);
    cJSON_AddStringToObject(l, "mtval", hx);
    if (c->test_trig_us && c->test_rel_us) cJSON_AddNumberToObject(l, "test_release_us", c->test_rel_us - c->test_trig_us);
    if (c->test_trig_us && c->test_hdl_us) cJSON_AddNumberToObject(l, "test_handler_us", c->test_hdl_us - c->test_trig_us);
}

// Fan: 100 % - the pin is an input again, the gate is held by the external pull-up to 3V3. An ESP restart gives the same.
static esp_err_t fan_set(int pct, int hz)
{
    if (pct >= 100) {
        if (s_fan_pct < 100) {
            ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 1);
            gpio_config_t c = {.pin_bit_mask = BIT64(PIN_FAN), .mode = GPIO_MODE_INPUT};
            gpio_config(&c);
        }
        s_fan_pct = 100;
        s_fan_hz = 0;
        return ESP_OK;
    }
    ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_0, .duty_resolution = LEDC_TIMER_10_BIT,
        .freq_hz = hz, .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t e = ledc_timer_config(&t);
    if (e != ESP_OK) return e;
    ledc_channel_config_t c = {
        .gpio_num = PIN_FAN, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0,
        .duty = 1023 * pct / 100,
    };
    e = ledc_channel_config(&c);
    if (e == ESP_OK) {
        s_fan_pct = pct;
        s_fan_hz = hz;
    }
    return e;
}

static void fan_load(void)
{
    nvs_handle_t h;
    int32_t pct = 100, hz = 25000;
    static StaticSemaphore_t mx;
    if (!s_fan_mx) s_fan_mx = xSemaphoreCreateMutexStatic(&mx);
    if (nvs_open("fan", NVS_READONLY, &h) != ESP_OK) return;
    nvs_get_i32(h, "pct", &pct);
    nvs_get_i32(h, "hz", &hz);
    int32_t sb = 1;
    if (nvs_get_i32(h, "stream", &sb) == ESP_OK) s_fan_stream_boost = sb != 0;
    nvs_close(h);
    s_fan_user_pct = pct;
    s_fan_user_hz = hz;
    if (pct < 100) fan_set(pct, hz);
}

static bool flash_wr_take(void);    // M0-A (S-3): below, next to s_flash_wr
static void flash_wr_give(void);
// M0-S (review of M0-A, M-3): NVS write errors are returned to the caller - an error reply to the PC, not "ok".
static esp_err_t fan_save(int pct, int hz)
{
    nvs_handle_t h;
    if (!flash_wr_take()) return ESP_ERR_INVALID_STATE;   // M0-A (S-3): an NVS write is a flash operation
    esp_err_t e = nvs_open("fan", NVS_READWRITE, &h);
    if (e != ESP_OK) { flash_wr_give(); return e; }
    e = nvs_set_i32(h, "pct", pct);
    if (e == ESP_OK) e = nvs_set_i32(h, "hz", hz);
    if (e == ESP_OK) e = nvs_set_i32(h, "stream", s_fan_stream_boost);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    flash_wr_give();
    return e;
}

// ---------- FPGA JTAG: read only ----------
// Lines are driven only for the duration of a read. Commands only from the jtag_op_ok() whitelist: no design loading, no Extest,
// no FPGA flash writes here, and there must not be any.

// Taking the lines. A plain gpio_set_direction is not enough: without a full reset the TMS pin (GPIO4) does not go to 0 (measured 2026-11-06, 0.8.9),
// and the JTAG state machine in the FPGA stays in Test-Logic-Reset. The SPI channel lines are not touched here.
// 0.13.1: FPGA design loading at the launcher's request is in progress (fpgaspi.c): all JTAG accesses over HTTP answer busy.
// 0.13.2: the flag is taken atomically (the HTTP task and the C4 SPI channel task are different): one design load/reload at a time.
static volatile bool s_fl_busy;
// 0.13.6 rework 1 (W-5): a restart waits for the flag (restart_later) - nobody else gets it any more (launcher LOAD -> FS_E_BUSY,
// HTTP JTAG -> 409), otherwise after the first load a second one could start and esp_restart would release the key in the middle of it.
static volatile bool s_restart_wait;
static portMUX_TYPE s_fl_mux = portMUX_INITIALIZER_UNLOCKED;
static bool fl_busy_take_any(bool for_restart)
{
    bool ok;
    portENTER_CRITICAL(&s_fl_mux);
    if (for_restart) s_restart_wait = true;          // from the first attempt: after that only the restart gets the flag
    ok = !s_fl_busy && (for_restart || !s_restart_wait);
    if (ok) s_fl_busy = true;
    portEXIT_CRITICAL(&s_fl_mux);
    return ok;
}
static bool fl_busy_take(void) { return fl_busy_take_any(false); }
static void fl_busy_give(void) { s_fl_busy = false; }
// M1-A: a key press over HTTP (/api/button) is under this same flag, but also while a restart is pending: the restart (restart_later) itself
// takes the flag for the duration of the "key not pressed" check and the esp_restart call, so a press cannot come between them.
static bool btn_take(void)
{
    bool ok;
    portENTER_CRITICAL(&s_fl_mux);
    ok = !s_fl_busy;
    if (ok) s_fl_busy = true;
    portEXIT_CRITICAL(&s_fl_mux);
    return ok;
}
// M1-A (rule 5.3): the key is pressed (by any kind of press) - restart, rollback, restart without network wait: the esp_restart handler would
// release the key without checking pin 6. A press for N ms is released by its timer (<= 600 s), a hold by rule 5.3, a command, or RESET = 0 > 5 s.
static bool key_pressed(void)
{
#ifdef PIN_BTN
    return s_btn_until_us != 0 || (s_ln_cmd & BIT(PIN_BTN));
#else
    return false;
#endif
}
// M1-S return 1 (review, S-2): the key is pressed "for N ms" (/api/button?ms=N) - its timer will release it without rule 5.3. While so, FPGA design
// loading does not start either over HTTP (h_fl_load - 409) or by frames 7/8 (fs_cmd LOAD - FS_E_BUSY): after the erase the timer would power off
// the device. A new press for N ms does not start without the JTAG flag (btn_take), so the check under the flag is final.
static bool key_ms_pressed(void)
{
#ifdef PIN_BTN
    return s_btn_until_us != 0 && !s_btn_hold;
#else
    return false;
#endif
}
// 0.13.9 (review W-5): a write to the ESP's own flash (OTA, otadata, NVS, coredump) stops all tasks (cache disabled), including
// the RESET watcher - releasing the key would be delayed by the erase time (up to ~0.4 s per sector, ~2 s per block). Therefore flash writes and
// FPGA design loading from the launcher are mutually exclusive in the same critical section: s_flash_wr is the number of writes in progress.
static volatile int s_flash_wr;
// M0-A (review of M0, S-3): s_flash_wr - only for the duration of the flash operation itself (the MISO window does not open during it); s_flash_req -
// the whole HTTP request that writes flash: during it FPGA design loading from the launcher does not start (as before), while replies to the processor
// between operations keep going (the module replies during an update, except for erase pauses).
static volatile int s_flash_req;
static uint32_t s_grd_flash_busy, s_grd_load_flash;
// M0-A (Lin-6, review of M0): flash writes and the MISO window are mutually exclusive. While the cache is disabled, the esp_timer task is stopped and the window timer
// (20 ms, spilink.c) would not close it - MISO would stay an output for the whole erase. Hence: s_flash_wr > 0 - the window does not open
// (sl_window_open checks it in the same s_fl_mux critical section); a write starts only after the window is closed (wait <= 50 ms:
// the window is closed by the reply read or the 20 ms timer). RULE for any code that writes the ESP module flash (OTA, otadata, NVS, coredump,
// image reception by frames 9-11): write only between flash_wr_take() == true and flash_wr_give(); the reply window - after give.
static volatile bool s_sl_window;      // MISO window open (defined in spilink.c)
static uint32_t s_grd_flash_win;       // flash write refused: the MISO window did not close within 50 ms
static bool flash_wr_win_wait(void)
{
    for (int i = 0; i < 50 && s_sl_window; i++) vTaskDelay(1);
    return !s_sl_window;
}
static void flash_wr_give(void);
static bool flash_wr_take(void)
{
    bool ok;
    portENTER_CRITICAL(&s_fl_mux);
    ok = !s_fl_busy;
    if (ok) s_flash_wr++;
    portEXIT_CRITICAL(&s_fl_mux);
    if (ok && !flash_wr_win_wait()) {
        flash_wr_give();
        s_grd_flash_win++;
        ok = false;
    }
    return ok;
}
// The same without the FPGA design loading check - for a path that holds s_fl_busy itself (firmware rollback in the supervisor). The MISO window did not
// close within 50 ms - false, writing is not allowed (review of M0).
static bool flash_wr_take_held(void)
{
    portENTER_CRITICAL(&s_fl_mux);
    s_flash_wr++;
    portEXIT_CRITICAL(&s_fl_mux);
    if (flash_wr_win_wait()) return true;
    flash_wr_give();
    s_grd_flash_win++;
    return false;
}
static void flash_wr_give(void)
{
    portENTER_CRITICAL(&s_fl_mux);
    s_flash_wr--;
    portEXIT_CRITICAL(&s_fl_mux);
}
// One ESP module flash operation: FW_OP(e, esp_ota_write(...)). Not taken (FPGA design loading or the MISO window did not close) - e = ESP_ERR_INVALID_STATE.
#define FW_OP(e, call) do { if (flash_wr_take()) { (e) = (call); flash_wr_give(); } else (e) = ESP_ERR_INVALID_STATE; } while (0)
// Launcher LOAD (fpgaspi.c fs_cmd): like fl_busy_take, plus refusal while a flash write or firmware reception is in progress.
static bool fl_busy_take_load(void)
{
    bool ok;
    portENTER_CRITICAL(&s_fl_mux);
    ok = !s_fl_busy && !s_restart_wait && !s_flash_wr && !s_flash_req && !s_ota_busy;
    if (ok) s_fl_busy = true;
    else if (s_flash_wr || s_flash_req || s_ota_busy) s_grd_load_flash++;
    portEXIT_CRITICAL(&s_fl_mux);
    return ok;
}
static esp_err_t fl_busy_409(httpd_req_t *req)
{
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "busy: FPGA load or another JTAG user");
}
static bool jtag_busy_reply(httpd_req_t *req)
{
    if (!s_fl_busy) return false;
    httpd_resp_set_status(req, "409 Conflict");
    httpd_resp_sendstr(req, "busy: FPGA load from the instrument");
    return true;
}
// 0.13.6 (W-5): paths that would release the button key (or disturb JTAG) while FPGA design loading is in progress take s_fl_busy themselves
// via fl_busy_take() for the duration of their action: busy - refuse or defer. The launcher holds the flag from LOAD until btn_release
// (fpgaspi.c fs_task), so "flag free" = the key is not held by loading. Counters are in /api/spi/stat ("fpga_guard").
static uint32_t s_grd_stop_busy, s_grd_reset_busy, s_grd_sleep_defer, s_grd_restart_defer, s_grd_rollback_defer;
// 0.13.7 (W-5 rework 2): the device powered off (RESET = 0) in the middle of FPGA design loading from the launcher - the key is released immediately, loading is aborted
// (a powered-off device turns on from a press of any length, 2026-11-15). Counter and release delay.
static uint32_t s_grd_load_off, s_grd_load_off_us;
static uint32_t s_grd_restore_unver;  // 0.13.10: 0x3C was sent, but Done = 1 / Edit = 0 not confirmed
static uint32_t s_grd_restore_off;    // 0.13.8: the stock FPGA design was not restored - RESET = 0 (device off), JTAG was not driven
static volatile bool s_fl_abort;          // fl_load: stop JTAG as soon as possible (set by the fpgaspi.c fs_watch_cb watcher)

// M0-A (Lin-7): RESET = 0 at the start of an operation - the lines are not driven at all (device off: the FPGA is unpowered). The operation's clocks
// then change only the output register (output disabled) - nothing reaches the pins; the callers check RESET anyway.
// Lines already driven finish the started operation.
static void jtag_lines_free(void);
static void jtag_lines_take(void)
{
    static const gpio_num_t p[] = {PIN_TCK, PIN_TMS, PIN_TDI};
    if (!gpio_get_level(PIN_RESET)) {
        s_ln_jtag_off++;
        return;
    }
    s_ln_jtag_abort = false;   // M0-S (M-1): before marking the command - an interrupt after it sets the flag again
    ln_cmd_set(BIT(PIN_TCK) | BIT(PIN_TMS) | BIT(PIN_TDI));
    for (int i = 0; i < 3; i++) {
        if (rtc_gpio_is_valid_gpio(p[i])) rtc_gpio_hold_dis(p[i]);
        gpio_hold_dis(p[i]);
        gpio_reset_pin(p[i]);
        gpio_set_pull_mode(p[i], GPIO_FLOATING);
        gpio_set_level(p[i], p[i] == PIN_TCK ? 0 : 1);
        gpio_set_direction(p[i], GPIO_MODE_OUTPUT);
    }
    // M0-S (M-1): the device powered off while the lines were driven (the interrupt could arrive before the outputs were enabled) - release immediately.
    if (s_ln_jtag_abort || !gpio_get_level(PIN_RESET)) {
        s_ln_jtag_abort = true;
        jtag_lines_free();
    }
}

static void jtag_lines_free(void)
{
    gpio_set_direction(PIN_TDI, GPIO_MODE_INPUT);
    gpio_set_direction(PIN_TMS, GPIO_MODE_INPUT);
    gpio_set_direction(PIN_TCK, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_TCK, GPIO_PULLDOWN_ONLY);
    ln_cmd_clr(BIT(PIN_TCK) | BIT(PIN_TMS) | BIT(PIN_TDI));
    ln_tms_pull_apply();   // M0-A (Lin-7): instead of the unconditional TMS pull-up (0.13.11) — only when RESET = 1
}

static inline void jtag_clock(int tms)
{
    gpio_set_level(PIN_TMS, tms);
    esp_rom_delay_us(JTAG_HALF_US);
    gpio_set_level(PIN_TCK, 1);
    esp_rom_delay_us(JTAG_HALF_US);
    gpio_set_level(PIN_TCK, 0);
}

// From Test-Logic-Reset shifts 64 DR bits: for a single device this is IDCODE, then ones from TDI.
static void jtag_read_dr(uint32_t *lo, uint32_t *hi)
{
    jtag_lines_take();
    for (int i = 0; i < 8; i++) jtag_clock(1);   // Test-Logic-Reset
    jtag_clock(0);                               // Run-Test/Idle
    jtag_clock(1);                               // Select-DR-Scan
    jtag_clock(0);                               // Capture-DR
    jtag_clock(0);                               // Shift-DR
    uint64_t v = 0;
    for (int i = 0; i < 64; i++) {
        esp_rom_delay_us(JTAG_HALF_US);
        v |= (uint64_t)gpio_get_level(PIN_TDO) << i;
        jtag_clock(i == 63);                     // on the last bit, Exit1-DR
        if (s_ln_jtag_abort) break;              // M0-S (M-1): the device powered off - the outputs are already disabled by the interrupt
    }
    if (!s_ln_jtag_abort)
        for (int i = 0; i < 6; i++) jtag_clock(1);   // back to Test-Logic-Reset
    jtag_lines_free();
    *lo = (uint32_t)v;
    *hi = (uint32_t)(v >> 32);
}

#define JTAG_BITS_MAX 8192
static int s_jtag_half = JTAG_HALF_US;

// IDCODE, USERCODE, status register, SAMPLE (pin snapshot, UG290 fig. 7-25). No other commands, intentionally.
static bool jtag_op_ok(int op)
{
    return op == 0x11 || op == 0x13 || op == 0x41 || op == 0x01;
}

static inline void jtag_tick(int tms, int tdi)
{
    gpio_set_level(PIN_TMS, tms);
    gpio_set_level(PIN_TDI, tdi);
    esp_rom_delay_us(s_jtag_half);
    gpio_set_level(PIN_TCK, 1);
    esp_rom_delay_us(s_jtag_half);
    gpio_set_level(PIN_TCK, 0);
}

// Command op (8 bits), then a shift of bits data bits filled with fill; LSB first.
static void jtag_read_op(int op, int bits, int fill, uint8_t *out)
{
    jtag_lines_take();
    for (int i = 0; i < 8; i++) jtag_tick(1, 1);   // Test-Logic-Reset
    jtag_tick(0, 1);                               // Run-Test/Idle
    jtag_tick(1, 1);                               // Select-DR-Scan
    jtag_tick(1, 1);                               // Select-IR-Scan
    jtag_tick(0, 1);                               // Capture-IR
    jtag_tick(0, 1);                               // Shift-IR
    for (int i = 0; i < 8; i++) jtag_tick(i == 7, (op >> i) & 1);   // on the last bit, Exit1-IR
    jtag_tick(1, 1);                               // Update-IR
    jtag_tick(0, 1);                               // Run-Test/Idle
    jtag_tick(1, fill);                            // Select-DR-Scan
    jtag_tick(0, fill);                            // Capture-DR
    jtag_tick(0, fill);                            // Shift-DR
    memset(out, 0, (bits + 7) / 8);
    for (int i = 0; i < bits; i++) {
        esp_rom_delay_us(s_jtag_half);
        out[i / 8] |= gpio_get_level(PIN_TDO) << (i % 8);
        jtag_tick(i == bits - 1, fill);
        if ((i & 255) == 255) {
            // M0-A (review of M0, S-1): the device powered off in the middle of a long read - release the lines immediately, do not read the rest.
            // Tolerance - one check step: 256 bits x 3 half-periods (<= 38.4 ms at half = 50 us, 3.84 ms at 5 us).
            // M0-S (M-1): or the RESET interrupt has already disabled the outputs (abort flag).
            if (!gpio_get_level(PIN_RESET) || s_ln_jtag_abort) {
                s_ln_jtag_cut++;
                jtag_lines_free();
                return;
            }
            taskYIELD();
        }
    }
    jtag_tick(1, 1);                               // Update-DR
    for (int i = 0; i < 6; i++) jtag_tick(1, 1);   // Test-Logic-Reset
    jtag_lines_free();
}

#ifdef PIN_BTN
// M1-A (rule 5.3): FPGA reads for the key. The caller holds the JTAG flag (s_fl_busy). Only with RESET = 1: jtag_lines_take with
// RESET = 0 does not drive the lines (Lin-7), the RESET interrupt aborts the operation (s_ln_jtag_abort) - then the read does not count.
#define KEY_BSR_CTL6 6     // BSDL gw1n_9c_eq176 (gw1n_9c_eq176.bsdl, lines 409-410): bit 6 - IOL3B control
#define KEY_BSR_PIN6 7     // bit 7 - IOL3B, pin 6 (power hold, `cst:101`); bit 0 comes out on TDO first
static bool key_id_ok(void)
{
    if (!gpio_get_level(PIN_RESET)) return false;
    uint8_t id[4];
    s_jtag_half = JTAG_HALF_US;
    jtag_read_op(0x11, 32, 0, id);
    return gpio_get_level(PIN_RESET) && !s_ln_jtag_abort &&
           (id[0] | id[1] << 8 | id[2] << 16 | (uint32_t)id[3] << 24) == 0x1100481B;
}
// Rule 5.3 for a key pressed as a hold: IDCODE and SAMPLE (the first 10 cells of the chain; there is no Extest in the firmware), decision
// key_rule_release. Releases the key only if pin 6 is an output with level 1 (the design holds the power). -> 1 released (or was not
// pressed as a hold), 0 left pressed. Pin 6 does not change without the key being pressed/released (Pit-2, Pit-3: a design of this family
// drops the hold only after a release and a new press; the stock one - immediately while the button is pressed), so the read and the release
// run back to back without stopping the scheduler.
static int key_rule_check(void)
{
    if (!s_btn_hold) return 1;
    uint8_t bs[2] = {0, 0};
    // M1-S return 1 (review, M-3): snapshot of the RESET edge counters and of the JTAG operations not put on the lines before IDCODE; if they changed by the end of
    // SAMPLE - there was a reset pulse between the reads or an operation did not reach the lines: the read does not count, the key stays held.
    const uint32_t edges0 = s_ln_rst_edges, off0 = s_ln_jtag_off;
    int on = gpio_get_level(PIN_RESET);
    const bool id = on && key_id_ok();
    if (on && id) {
        jtag_read_op(0x01, 10, 0, bs);              // SAMPLE (UG290 fig. 7-25; jtag_op_ok whitelist)
        on = gpio_get_level(PIN_RESET) && !s_ln_jtag_abort;
    }
    if (s_ln_rst_edges != edges0 || s_ln_jtag_off != off0) { on = 0; s_key_rule_torn++; }
    const int ctl6 = bs[0] >> KEY_BSR_CTL6 & 1, pin6 = bs[0] >> KEY_BSR_PIN6 & 1;
    s_key_last_id = id;
    s_key_last_ctl6 = on && id ? ctl6 : -1;
    s_key_last_pin6 = on && id ? pin6 : -1;
    if (!key_rule_release(on, id, ctl6, pin6)) {
        s_key_rule_kept++;
        ESP_LOGE(TAG, "hold key left held: RESET %d, IDCODE %s, pin 6 %d (control %d) — the requester decides",
                 on, id ? "ok" : "none", s_key_last_pin6, s_key_last_ctl6);
        return 0;
    }
    if (!s_btn_hold) return 1;                      // the "release" command came earlier
    btn_release(NULL);
    s_key_rule_rel++;
    return 1;
}
#endif

// ---------- sleep while the device is off ----------

#if CONFIG_IDF_TARGET_ESP32C5
// The device is on while its RESET line is high (measured 2026-11-05: on 1, off 0).
// Never put pulls on RESET under any circumstances: it is the reset of the device's processor. Hence EXT1 wake-up: when going to sleep,
// IDF 5.5.6 switches RESET to the LP function and enables the LP input, without changing pulls (sleep_modes.c:2091-2135 ext1_wakeup_prepare).
// GPIO wake-up (esp_deep_sleep_enable_gpio_wakeup) is not suitable: with CONFIG_ESP_SLEEP_GPIO_ENABLE_INTERNAL_RESISTORS=y
// it enables a pull (pull-down for level 1, sleep_modes.c:2183-2193). If the ESP ever pulls RESET down itself,
// this sensor must be disabled for that time.
static esp_err_t sl_stop(void);

// 0.13.6 (W-5): called only when the monitor has already taken s_fl_busy (fl_busy_take) - no FPGA design loading is running and none will start;
// the flag is not given back: next is deep sleep, after it a new start.
static void sleep_now(void)
{
    ESP_LOGI(TAG, "device off: sleep");
    sl_stop();                     // even on refusal (the start holds the lock > 2 s) we go to sleep: it shuts down both SPI2 and the tasks
    fan_set(100, 0);
    esp_wifi_stop();
    // The TMS and TCK pull-ups must not feed the unpowered FPGA. M0-A: rtc_gpio_isolate on the C5 drops pulls only in the
    // LP_IO_MUX registers (rtcio_ll_pullup_disable), while the pin is in digital mode - its pull is set by IO_MUX; hence the TMS rule is here too.
    ln_tms_pull_apply();
    rtc_gpio_isolate(PIN_TMS);
    rtc_gpio_isolate(PIN_TCK);
    rtc_gpio_isolate(PIN_TDO);
#ifdef PIN_BTN
    if (s_btn_timer) esp_timer_stop(s_btn_timer);
    btn_release(NULL);
    rtc_gpio_isolate(PIN_BTN);     // the gate is held by the external 100 kOhm to ground
#endif
    esp_sleep_enable_ext1_wakeup_io(BIT64(PIN_RESET), ESP_EXT1_WAKEUP_ANY_HIGH);
    esp_deep_sleep_start();
}
#endif

// ---------- Wi-Fi ----------
// M1-B: network (ESP module spec, S1-S8). The "AP / wait / connect" decision is pure functions in net_logic.c
// (PC test test/test_net_logic.c); here - execution via IDF. One saved network - the home one (NVS "wifi": ssid/pass);
// the second network of 0.12.0...0.14.3 (ssid2/pass2/pref) is not read and is erased at the start of confirmed firmware (No. 64).
// There is no module restart without network (S3, R-32). This section does not touch pins.
#include "net_logic.c"
#include "setup_logic.c"                                         // first setup: list of networks, stay-awake window, Host/Origin check

static struct net_state s_net;
static portMUX_TYPE s_net_mux = portMUX_INITIALIZER_UNLOCKED;   // s_net: driver events, supervisor, HTTP
static SemaphoreHandle_t s_net_mx;                               // target changes and supervisor actions - one at a time
static bool s_home_set;                                          // home network set - for the working network (S1)
static char s_home_ssid[33];
static char s_tmp_ssid[33], s_tmp_pass[65];                      // temporary network (S5): RAM only; the password is not printed
static wifi_config_t s_ap_cfg;                                   // own AP settings (S6: always with a password)
static bool s_ap_ok;                                             // AP with password configured and verified; otherwise it is not brought up
static bool s_ap_pass_nvs;                                       // AP password - from the settings (espcfg/ap_pass); false - the published one or none
static bool s_ap_open;                                           // AP without a password by the stored choice (espcfg/ap_none), SET UP only
static volatile int s_home_fail;                                 // reason of the last failed attempt to join the home network; 0 - none or online
static bool s_boot_awake;                                        // this start is not a wake-up from sleep: the first-setup window may apply
// Sessions of the login page; memory only. Touched by the single HTTP task alone (session_tok, h_login, h_logout, h_passwords), so no
// lock: the Cookie header of a request - text from anybody - is never looked at with interrupts off (the RESET interrupt must not wait).
static struct setup_sess s_sess[SETUP_SESS_N];
static char s_cookie_hdr[SETUP_COOKIE_HDR];                      // copy of the "Cookie:" header while it is looked at (one HTTP task); wiped after
static int64_t s_login_fail_us;                                  // the last wrong password on the login page (HTTP task only)
static char s_own_name[20];                                      // "dpos-esp-xxxx": this module's own mDNS name, the bytes of its access-point name
static bool s_mdns_up, s_mdns_own;                               // mDNS runs; the own name is announced
static uint32_t s_mdns_ip;                                       // the address announced under the own name
#define AFTER_SETUP_MAGIC 0x50555453u                            // "STUP"
static RTC_NOINIT_ATTR uint32_t s_after_setup;                   // set by the first setup just before its restart: that start gets the long margin
static struct setup_scan s_scan;                                 // search for networks of the first-setup page (under s_net_mux)
static struct setup_list s_scan_list;                            // its last result (under s_net_mux)
static bool s_radio;                                             // T8: Wi-Fi driver started (not without storage - LOCKED)
static uint32_t s_ap_refused, s_net_legacy_erased;
_Static_assert(sizeof(AUTH_SETUP_PASS) - 1 >= 8 && sizeof(AUTH_SETUP_PASS) - 1 <= 63, "C6: the published first-setup password must be 8…63 characters");
static unsigned net_busy_now(void);                              // below, after upd_esp.c: protected operation (S7)

static void nvs_get_home(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    nvs_handle_t h;
    ssid[0] = pass[0] = 0;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_str(h, "ssid", ssid, &ssid_len) != ESP_OK) ssid[0] = 0;
    if (nvs_get_str(h, "pass", pass, &pass_len) != ESP_OK) pass[0] = 0;
    nvs_close(h);
}

// Home network: set (ssid != NULL) or forget (NULL - the whole "wifi" namespace, with the remains of the second network). On write
// the remains of the 0.13.12 second network are erased (S1). Errors go to the caller (M0-S, M-3).
static esp_err_t nvs_set_home(const char *ssid, const char *pass)
{
    static const char *const legacy[] = {"ssid2", "pass2", "pref"};
    nvs_handle_t h;
    if (!flash_wr_take()) return ESP_ERR_INVALID_STATE;   // M0-A (S-3): an NVS write is a flash operation
    esp_err_t e = nvs_open("wifi", NVS_READWRITE, &h);
    if (e != ESP_OK) { flash_wr_give(); return e; }
    if (ssid) {
        e = nvs_set_str(h, "ssid", ssid);
        if (e == ESP_OK) e = nvs_set_str(h, "pass", pass ? pass : "");
        for (int i = 0; i < 3 && e == ESP_OK; i++) {
            e = nvs_erase_key(h, legacy[i]);
            if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        }
    } else {
        e = nvs_erase_all(h);
    }
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    flash_wr_give();
    return e;
}

// No. 64: the second network of 0.12.0...0.14.3 in NVS - erase at the start of confirmed firmware (not on trial: a rollback to the previous
// firmware sees its settings as they were). Only the presence of the keys is read.
static void net_legacy_cleanup(void)
{
    static const char *const legacy[] = {"ssid2", "pass2", "pref"};
    nvs_handle_t h;
    char tmp[65];
    bool have = false;
    if (s_ota_pending || nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return;
    for (int i = 0; i < 2 && !have; i++) {
        size_t n = sizeof(tmp);
        have = nvs_get_str(h, legacy[i], tmp, &n) == ESP_OK;
    }
    uint8_t v;
    if (!have) have = nvs_get_u8(h, "pref", &v) == ESP_OK;
    auth_wipe(tmp, sizeof(tmp));     // T8: may hold the password of the old second network
    nvs_close(h);
    if (!have || !flash_wr_take()) return;
    esp_err_t e = nvs_open("wifi", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        for (int i = 0; i < 3 && (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND); i++) e = nvs_erase_key(h, legacy[i]);
        if (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) e = nvs_commit(h);
        nvs_close(h);
    }
    flash_wr_give();
    s_net_legacy_erased = e == ESP_OK;
    ESP_LOGW(TAG, "second network of the previous firmware in NVS: %s", e == ESP_OK ? "erased" : esp_err_to_name(e));
}

// S6: the AP is brought up only with a password. IDF accepts AP settings only while the AP interface is enabled
// (esp_wifi.h, esp_wifi_set_config, @attention 1) - so after every enable they are set again and verified;
// on mismatch the AP is switched off immediately and never brought up again (s_ap_ok = 0). Cause of the open AP in 0.13.11 (T-062): in
// STA mode the AP settings were not accepted, and it came up with default settings - open.
static bool ap_cfg_check(void)
{
    wifi_config_t c;
    // An open access point is accepted only when the user stored that choice (s_ap_open) and the open mode was the one asked for.
    const bool open = s_ap_open && s_ap_cfg.ap.authmode == WIFI_AUTH_OPEN;
    bool ok = esp_wifi_get_config(WIFI_IF_AP, &c) == ESP_OK &&
              c.ap.authmode == s_ap_cfg.ap.authmode &&     // T8 §2.6: the mode in force is the requested one
              (open ? c.ap.authmode == WIFI_AUTH_OPEN && !c.ap.password[0]
                    : c.ap.authmode != WIFI_AUTH_OPEN && c.ap.password[0] && strnlen((char *)c.ap.password, sizeof(c.ap.password)) >= 8) &&
              !strcmp((char *)c.ap.ssid, (char *)s_ap_cfg.ap.ssid);
    auth_wipe(&c, sizeof(c));
    return ok;
}

// T8: the security mode in force of the own access point, for the log and GET /api/setup. "none" - no access point.
static const char *ap_auth_name(void)
{
    return !s_ap_ok ? "none" : s_ap_cfg.ap.authmode == WIFI_AUTH_WPA2_WPA3_PSK ? "wpa2_wpa3"
         : s_ap_cfg.ap.authmode == WIFI_AUTH_OPEN ? "open" : "wpa2";
}

static void ap_set(bool on)
{
    if (on == s_ap_on) return;
    if (on && !s_ap_ok) { s_ap_refused++; return; }
    if (on) {
        esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg) != ESP_OK || !ap_cfg_check()) {
            esp_wifi_set_mode(WIFI_MODE_STA);
            s_ap_ok = false;
            s_ap_refused++;
            ESP_LOGE(TAG, "access point: settings with the password not accepted — access point off and not raised again (C6)");
            return;
        }
    } else {
        esp_wifi_set_mode(WIFI_MODE_STA);
    }
    s_ap_on = on;
    ESP_LOGI(TAG, "access point %s", on ? "on" : "off");
}

static int ap_clients(void)
{
    wifi_sta_list_t sl;
    return s_ap_on && esp_wifi_ap_get_sta_list(&sl) == ESP_OK ? sl.num : 0;
}

static void sta_apply(const char *ssid, const char *pass)
{
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    strlcpy(s_sta_ssid, ssid, sizeof(s_sta_ssid));
    s_sta_configured = ssid[0] != 0;
    s_sta_lost_us = esp_timer_get_time();
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    auth_wipe(&wc, sizeof(wc));      // T8: holds the network password
    if (s_sta_configured) esp_wifi_connect();
}

// Target - the home network from NVS (start, return from the temporary one, "home" command). Call under s_net_mx.
static void net_go_home(void)
{
    char ssid[33], pass[65];
    nvs_get_home(ssid, sizeof(ssid), pass, sizeof(pass));
    s_home_set = ssid[0] != 0;
    strlcpy(s_home_ssid, ssid, sizeof(s_home_ssid));
    memset(s_tmp_pass, 0, sizeof(s_tmp_pass));
    s_tmp_ssid[0] = 0;
    portENTER_CRITICAL(&s_net_mux);
    net_target(&s_net, esp_timer_get_time(), 0);
    portEXIT_CRITICAL(&s_net_mux);
    sta_apply(ssid, pass);
    auth_wipe(pass, sizeof(pass));   // T8: not memset - a store to a buffer that is not read again is dropped by the compiler
}

// Radio mode at start (0.10.1): 5 GHz - 11a/n with 40 MHz width (measured 2026-11-08: UDP 9.2 MB/s vs 5.5 in 11ax HE20,
// TCP 5.1 vs 3.9). If no connection is made in this mode within HT40_FALLBACK_S - 11ax/ac 20 MHz.
#define HT40_FALLBACK_S 12
static bool s_ht40, s_ht40_ok;

#if CONFIG_IDF_TARGET_ESP32C5

static void wifi_mode_ht40(bool on)
{
    wifi_protocols_t p = {.ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AX,
                          .ghz_5g = on ? WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N
                                       : WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11AX};
    wifi_bandwidths_t w = {.ghz_2g = WIFI_BW_HT20, .ghz_5g = on ? WIFI_BW_HT40 : WIFI_BW_HT20};
    esp_err_t e1 = esp_wifi_set_protocols(WIFI_IF_STA, &p), e2 = esp_wifi_set_bandwidths(WIFI_IF_STA, &w);
    s_ht40 = on && e1 == ESP_OK && e2 == ESP_OK;
    ESP_LOGI(TAG, "5 GHz radio: %s (%s, %s)", on ? "11n HT40" : "11ax HE20", esp_err_to_name(e1), esp_err_to_name(e2));
}
#endif

// ---------- first setup: networks in reach ----------
// The search is started by GET /api/setup/scan (below, web) and never waited for: the handler returns at once, the driver reports
// the end by WIFI_EVENT_SCAN_DONE, and the result is copied here into a bounded list. The names are foreign bytes (setup_list_add).
#define SCAN_RECS 24                       // records taken from the driver per search; the rest is freed by the driver in the same call
static void scan_collect(void)
{
    static wifi_ap_record_t recs[SCAN_RECS];   // event task only; too large for its stack
    static struct setup_list l;
    uint16_t n = SCAN_RECS;
    if (esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) n = 0;   // frees the driver's list in every case (esp_wifi.h)
    if (n > SCAN_RECS) n = SCAN_RECS;
    memset(&l, 0, sizeof(l));
    for (int i = 0; i < n; i++) {
        size_t len = 0;
        while (len < 32 && recs[i].ssid[len]) len++;       // the name ends at the first NUL (wifi_ap_record_t: uint8_t ssid[33])
        setup_list_add(&l, recs[i].ssid, len, recs[i].rssi, recs[i].authmode != WIFI_AUTH_OPEN);
    }
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_net_mux);
    if (s_scan.running) {                      // a search that was stopped (time limit, protected operation) leaves the previous list
        s_scan_list = l;
        s_scan.have = true;
    }
    s_scan.running = false;
    s_scan.end_us = now;
    portEXIT_CRITICAL(&s_net_mux);
}

// Stops a search that runs too long or meets a protected operation (FPGA load, module update, install). Supervisor, every 2 s.
static void scan_watch(int64_t now)
{
    portENTER_CRITICAL(&s_net_mux);
    const bool running = s_scan.running, late = setup_scan_overdue(&s_scan, now);
    portEXIT_CRITICAL(&s_net_mux);
    if (!running || (!late && !net_busy_now())) return;
    portENTER_CRITICAL(&s_net_mux);
    s_scan.running = false;
    s_scan.end_us = now;
    portEXIT_CRITICAL(&s_net_mux);
    esp_wifi_scan_stop();
    esp_wifi_clear_ap_list();                  // whatever the driver collected so far is freed; a late end event finds nothing
    ESP_LOGW(TAG, "network search stopped: %s", late ? "time limit" : "a protected operation started");
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const int64_t now = esp_timer_get_time();
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *e = data;
        if (s_sta_connected) {
            s_sta_lost_us = now;
            ESP_LOGW(TAG, "network connection lost, reason %d", e->reason);
        }
        s_sta_connected = false;
        portENTER_CRITICAL(&s_net_mux);
        // Why the home network is not joined, for the page of the module. Our own esp_wifi_disconnect (ASSOC_LEAVE) says nothing.
        if (!s_net.temp && e->reason != WIFI_REASON_ASSOC_LEAVE) s_home_fail = e->reason;
        net_ev_down(&s_net, now);                   // retry - by the supervisor (net_decide), to the same target
        portEXIT_CRITICAL(&s_net_mux);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        scan_collect();                             // first-setup page: the list of networks in reach
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "online, IP " IPSTR, IP2STR(&e->ip_info.ip));
        s_sta_connected = true;
        s_sta_up_us = now;
        portENTER_CRITICAL(&s_net_mux);
        if (!s_net.temp) s_home_fail = 0;
        net_ev_up(&s_net, now);
        portEXIT_CRITICAL(&s_net_mux);
        if (s_ht40) s_ht40_ok = true;
    }
}

#define BAND_FALLBACK_S 25
static bool s_band5;
// Wi-Fi power saving (0.11.1): default "auto" - WIFI_PS_NONE during a stream and exchange (with it TCP 2.7 -> 3.1 MB/s,
// UDP 3.8 -> 5.7 MB/s, latency 2 ms vs 147), WIFI_PS_MIN_MODEM after PS_IDLE_S without activity (the battery drained
// during many hours of operation, 2026-11-08). Activity: SPI frames of types 3/4/6 and requests with PC data, client bytes on 5350, the
// /api/wtest measurement, OTA. The first frame after idle switches immediately. /api/wifi/mode?ps=auto|none|min|max - until reboot.
// Sleep while the device is off (sleep_now) stops Wi-Fi entirely, as before.
#define PS_IDLE_S 5
static bool s_ps_auto = true;
static wifi_ps_type_t s_ps = WIFI_PS_NONE;            // fixed mode when !s_ps_auto
static volatile wifi_ps_type_t s_ps_cur = (wifi_ps_type_t)-1;
static volatile int64_t s_act_us;
static uint32_t s_ps_switches;

static void ps_set(wifi_ps_type_t t)
{
    if (!s_radio || s_ps_cur == t) return;      // T8: without storage the Wi-Fi driver is not started
    s_ps_cur = t;
    esp_wifi_set_ps(t);
    s_ps_switches++;
}

// Something is happening on the link: no power save from now until PS_IDLE_S of quiet. Cheap when already awake.
static inline void ps_activity(void)
{
    s_act_us = esp_timer_get_time();
    if (s_ps_auto && s_ps_cur != WIFI_PS_NONE) ps_set(WIFI_PS_NONE);
}

static void wifi_start(void)
{
    static StaticSemaphore_t net_mx_buf;
    s_net_mx = xSemaphoreCreateMutexStatic(&net_mx_buf);
    net_legacy_cleanup();                                         // No. 64 - before reading the settings
    const enum auth_state as = auth_state_now();
    if (!auth_nvs_ok()) {
        // T8 (§1.2, R3): no storage - LOCKED, and the Wi-Fi driver (it keeps its data in NVS) is not started at all. The module is
        // reached over the wire only (frame 11 op 5 formats the storage); the supervisor has nothing to do.
        portENTER_CRITICAL(&s_net_mux);
        net_init(&s_net, esp_timer_get_time());
        portEXIT_CRITICAL(&s_net_mux);
        ESP_LOGE(TAG, "network: off — the settings storage cannot be read");
        return;
    }
    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, "dpos-esp");

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);   // we store the network ourselves in NVS
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);
    if (as == AUTH_NEVER_SET_UP) esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, wifi_event, NULL);   // first-setup page only

    // Own AP (choice of M1-B): address 192.168.4.1 (IDF default), channel 1, up to 2 clients; the last two bytes of the AP MAC in the name.
    // T8 (§2.6) - by the start-up state, no password comes from the build:
    //   NEVER SET UP - DPOS-SETUP-XXXX, the published first-setup password, WPA2/WPA3 mixed;
    //   SET UP       - DPOS-ESP-XXXX: WPA2 with the password from the settings (espcfg/ap_pass, 8...63); or open, when the user stored
    //                  that choice (espcfg/ap_none, project decision 2026-12-25); neither - no access point at all;
    //   LOCKED       - no access point, ever.
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_own_name, sizeof(s_own_name), "dpos-esp-%02x%02x", mac[4], mac[5]);
    int n = snprintf((char *)s_ap_cfg.ap.ssid, sizeof(s_ap_cfg.ap.ssid), as == AUTH_NEVER_SET_UP ? "DPOS-SETUP-%02X%02X" : "DPOS-ESP-%02X%02X",
                     mac[4], mac[5]);
    s_ap_cfg.ap.ssid_len = n;
    bool ap_pass = false;                                         // a password for the access point exists in this state
    s_ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    if (as == AUTH_NEVER_SET_UP) {
        strlcpy((char *)s_ap_cfg.ap.password, AUTH_SETUP_PASS, sizeof(s_ap_cfg.ap.password));
        s_ap_cfg.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;           // a WPA3 client is protected from passive listening (wifi-security.rst)
        s_ap_cfg.ap.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;              // as the IDF soft-AP example
        ap_pass = true;
    } else {                                                      // SET UP; in LOCKED auth_ap_mode says "no access point"
        char p[AUTH_PASS_BUF + 1];
        const enum auth_ap am = auth_ap_mode(p, sizeof(p));
        s_ap_pass_nvs = am == AUTH_AP_PASS;
        s_ap_open = am == AUTH_AP_OPEN;
        ap_pass = am != AUTH_AP_OFF;                              // "a password or the stored choice of none"
        if (am == AUTH_AP_PASS) strlcpy((char *)s_ap_cfg.ap.password, p, sizeof(s_ap_cfg.ap.password));
        if (am == AUTH_AP_OPEN) s_ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
        auth_wipe(p, sizeof(p));
    }
    s_ap_cfg.ap.max_connection = 2;
    s_ap_cfg.ap.channel = 1;

    char ssid[33], pass[65];
    nvs_get_home(ssid, sizeof(ssid), pass, sizeof(pass));
    s_home_set = ssid[0] != 0;
    strlcpy(s_home_ssid, ssid, sizeof(s_home_ssid));
    s_sta_configured = s_home_set;
    // AP settings - with the AP interface enabled and before esp_wifi_start (no radio yet); then the mode per S3.
    // T8: without a password for this state the AP interface is not enabled even here.
    if (ap_pass) ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    s_ap_ok = ap_pass && esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg) == ESP_OK && ap_cfg_check();
    if (ap_pass && !s_ap_ok && as == AUTH_NEVER_SET_UP) {
        // Owner's decision: a module that was never set up raises its access point. The driver refused the mixed mode or silently took
        // another one - one more try with plain WPA2 and the same password, in NEVER SET UP only. Never an open network: ap_cfg_check
        // accepts only a mode with a password that is the mode asked for. From here on s_ap_cfg holds the mode in force (ap_set).
        ESP_LOGW(TAG, "access point: WPA2/WPA3 mixed mode not accepted — trying WPA2");
        s_ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
        s_ap_cfg.ap.sae_pwe_h2e = WPA3_SAE_PWE_UNSPECIFIED;
        s_ap_ok = esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg) == ESP_OK && ap_cfg_check();
    }
    if (ap_pass && !s_ap_ok) ESP_LOGE(TAG, "access point: settings with the password not accepted — access point not raised (C6)");
    if (s_ap_ok) ESP_LOGI(TAG, "access point: security %s", ap_auth_name());
    if (!ap_pass) ESP_LOGW(TAG, "access point: none (%s)", as == AUTH_SET_UP ? "no access-point password or choice in the settings" : "locked");
    s_ap_on = !s_home_set && s_ap_ok;                             // S3: home network not configured - AP right away
    ESP_ERROR_CHECK(esp_wifi_set_mode(s_ap_on ? WIFI_MODE_APSTA : WIFI_MODE_STA));
    portENTER_CRITICAL(&s_net_mux);
    net_init(&s_net, esp_timer_get_time());
    portEXIT_CRITICAL(&s_net_mux);
    ESP_ERROR_CHECK(esp_wifi_start());
    s_radio = true;
    s_act_us = esp_timer_get_time();
    ps_set(s_ps_auto ? WIFI_PS_NONE : s_ps);      // awake at start; auto goes to MIN after PS_IDLE_S
#if CONFIG_ESP_WIFI_ENABLE_WIFI_TX_STATS
    esp_wifi_enable_tx_statistics(ESP_WIFI_ACI_BE, true);   // counters for /api/wifi/phy
#endif
#if CONFIG_IDF_TARGET_ESP32C5
    // Network - on 5 GHz: on 2.4 GHz TCP is half as fast and has pauses (measured). No network within BAND_FALLBACK_S - both bands.
    wifi_mode_ht40(true);
    s_band5 = s_home_set && !s_ap_on;
    if (s_band5) esp_wifi_set_band_mode(WIFI_BAND_MODE_5G_ONLY);
#endif
    if (s_home_set) sta_apply(ssid, pass);
    auth_wipe(pass, sizeof(pass));
    s_sta_lost_us = esp_timer_get_time();
    ESP_LOGI(TAG, "network: %s, access point %s", s_home_set ? ssid : "not set", s_ap_ok ? (char *)s_ap_cfg.ap.ssid : "none");
}

// ---------- web ----------

// T8: the login is checked only in SET UP (s_auth_set); in every other state it is refused whatever the header says - the second
// barrier behind the route tables of web_start. A header longer than the longest valid one does not fit h and is refused.
// The comparison takes the same time for every content (auth_ct_equal).
// Was the request addressed to this module? (setup_logic.h) A page of another web site, open in the user's browser, can send requests
// to the module: with "Origin" it is refused unless the origin is the module itself; with a "Host" that is not the module's name or
// address (DNS rebinding) it is refused too. PC programs send no Origin and the module's address as Host: nothing changes for them.
// Checked on every route in every state, before the login. false - 403 sent.
static bool req_local_ok(httpd_req_t *req)
{
    char host[80], origin[96];
    uint32_t ip[2] = {0, 0};
    esp_netif_ip_info_t ii = {0};
    if (s_sta && esp_netif_get_ip_info(s_sta, &ii) == ESP_OK) ip[0] = ii.ip.addr;
    if (s_ap && esp_netif_get_ip_info(s_ap, &ii) == ESP_OK) ip[1] = ii.ip.addr;
    const esp_err_t eh = httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
    const esp_err_t eo = httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    // ESP_ERR_NOT_FOUND - the header is absent; any other failure (a value that does not fit) is a refusal.
    const bool ok = (eh == ESP_OK ? setup_host_ok(host, ip, 2, s_own_name) : eh == ESP_ERR_NOT_FOUND) &&
                    (eo == ESP_OK ? setup_origin_ok(origin, ip, 2, s_own_name) : eo == ESP_ERR_NOT_FOUND);
    if (ok) return true;
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_sendstr(req, "refused: open the module by its address or as dpos-esp.local");
    return false;
}

// Login (return 2): no user name anywhere. A request is let in by a session cookie of the module's own login page, or by an
// "Authorization: Basic" header whose password is the admin password - the user name in it is not looked at, so PC programs that
// send "admin" work as before. Both comparisons take the same time for every content. Only in SET UP with a password (s_auth_set).
// The open session among the cookies of the request: its token is copied to tok (2 * SETUP_TOKEN_LEN + 1). false - none (tok
// empty). The copy of the header is wiped; the caller wipes tok.
static bool session_tok(httpd_req_t *req, char *tok)
{
    tok[0] = 0;
    bool ok = false;
    if (httpd_req_get_hdr_value_str(req, "Cookie", s_cookie_hdr, sizeof(s_cookie_hdr)) == ESP_OK) {
        ok = setup_cookie_sess(s_sess, s_cookie_hdr, tok);
    }
    auth_wipe(s_cookie_hdr, sizeof(s_cookie_hdr));
    return ok;
}
static bool session_ok(httpd_req_t *req)
{
    char tok[2 * SETUP_TOKEN_LEN + 1];
    const bool ok = session_tok(req, tok);
    auth_wipe(tok, sizeof(tok));
    return ok;
}
static bool basic_ok(httpd_req_t *req)
{
    char h[SETUP_BASIC_HDR], pw[AUTH_PASS_BUF];
    int n = -1;
    if (httpd_req_get_hdr_value_str(req, "Authorization", h, sizeof(h)) == ESP_OK) n = setup_basic_pass(h, pw, sizeof(pw));
    const bool ok = n >= 0 && auth_ct_equal(pw, (size_t)n, s_admin_pw, strlen(s_admin_pw));
    auth_wipe(h, sizeof(h));
    auth_wipe(pw, sizeof(pw));
    return ok;
}
// SET UP by the stored choice "no login" (project decision 2026-12-25): nothing is asked. Otherwise a session or the password.
static bool login_ok(httpd_req_t *req)
{
    if (auth_open()) return true;
    return s_auth_set && (session_ok(req) || basic_ok(req));
}
// No "WWW-Authenticate" in the refusal: a browser would show its own window with a user-name field. The page of the module goes back
// to the login page on a 401; the PC programs send their header with every request and do not need the challenge.
static bool auth_ok(httpd_req_t *req)
{
    if (!req_local_ok(req)) return false;
    if (login_ok(req)) return true;
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_send(req, "auth required", HTTPD_RESP_USE_STRLEN);
    return false;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *j)
{
    char *s = cJSON_PrintUnformatted(j);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, s);
    free(s);
    cJSON_Delete(j);
    return ESP_OK;
}

// GET /: the page of the module - or, without a session and without the password, its login page (200, one field).
static esp_err_t h_index(httpd_req_t *req)
{
    if (!req_local_ok(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");   // the page is never shown inside a page of another site
    if (!login_ok(req)) return httpd_resp_send(req, login_html_start, login_html_end - login_html_start);
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start);
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_DEEPSLEEP: return "wake from sleep";
    case ESP_RST_EXT: return "button/EN";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "error (panic)";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "USB";
    default: return "other";
    }
}

static void upd_status_json(cJSON *j);   // M0-B upd_esp.c
static uint32_t s_http_uri_failed;        // M0-B (review S-3): HTTP handlers not accepted by the server
// M1-B: what is visible from outside: mode, name, address, level, whether home is configured, whether a protected operation is running (S7).
// No passwords. "sta" and "ap" - as in 0.13.11 (without slot/ssid2 of the second network), "net" - new.
static void net_status_json(cJSON *j)
{
    struct net_state ns;
    portENTER_CRITICAL(&s_net_mux);
    ns = s_net;
    portEXIT_CRITICAL(&s_net_mux);
    const unsigned busy = net_busy_now();
    const int mode = net_mode(&ns, s_ap_on, s_home_set);
    static const char *const mode_name[] = {"none", "home", "ap", "temp"};
    char buf[16];
    esp_netif_ip_info_t ip = {0};
    wifi_ap_record_t ap;
    bool have_ap = false;
    if (s_sta_connected) {
        esp_netif_get_ip_info(s_sta, &ip);
        have_ap = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    }

    cJSON *sta = cJSON_AddObjectToObject(j, "sta");
    cJSON_AddBoolToObject(sta, "configured", s_sta_configured);
    cJSON_AddStringToObject(sta, "ssid", s_sta_ssid);
    cJSON_AddBoolToObject(sta, "connected", s_sta_connected);
    if (s_sta_connected) {
        cJSON_AddStringToObject(sta, "ip", esp_ip4addr_ntoa(&ip.ip, buf, sizeof(buf)));
        if (have_ap) {
            cJSON_AddNumberToObject(sta, "rssi", ap.rssi);
            cJSON_AddNumberToObject(sta, "channel", ap.primary);
            cJSON_AddNumberToObject(sta, "ghz", ap.primary > 14 ? 5 : 2);
            cJSON_AddNumberToObject(sta, "second", ap.second);
            cJSON_AddBoolToObject(sta, "ax", ap.phy_11ax);
            cJSON_AddBoolToObject(sta, "n", ap.phy_11n);
        }
    }
    cJSON *apj = cJSON_AddObjectToObject(j, "ap");
    cJSON_AddBoolToObject(apj, "on", s_ap_on);
    cJSON_AddStringToObject(apj, "ssid", (char *)s_ap_cfg.ap.ssid);
    cJSON_AddNumberToObject(apj, "clients", ap_clients());
    cJSON_AddBoolToObject(apj, "ok", s_ap_ok);
    cJSON_AddStringToObject(apj, "pass_from", s_ap_pass_nvs ? "settings" : "none");   // T8: no password from the build any more
    cJSON_AddBoolToObject(apj, "open", s_ap_ok && s_ap_cfg.ap.authmode == WIFI_AUTH_OPEN);

    cJSON *n = cJSON_AddObjectToObject(j, "net");
    cJSON_AddStringToObject(n, "mode", mode_name[mode & 3]);
    cJSON_AddStringToObject(n, "ssid", mode == NET_MODE_AP && !s_sta_connected ? (char *)s_ap_cfg.ap.ssid : s_sta_ssid);
    if (s_sta_connected) cJSON_AddStringToObject(n, "ip", esp_ip4addr_ntoa(&ip.ip, buf, sizeof(buf)));
    else if (s_ap_on) {
        esp_netif_ip_info_t aip = {0};
        esp_netif_get_ip_info(s_ap, &aip);
        cJSON_AddStringToObject(n, "ip", esp_ip4addr_ntoa(&aip.ip, buf, sizeof(buf)));
    } else cJSON_AddStringToObject(n, "ip", "");
    cJSON_AddNumberToObject(n, "rssi", have_ap ? ap.rssi : 0);
    cJSON_AddBoolToObject(n, "connected", s_sta_connected);
    cJSON_AddBoolToObject(n, "home_configured", s_home_set);
    cJSON_AddStringToObject(n, "home_ssid", s_home_ssid);
    cJSON_AddBoolToObject(n, "home_seen", ns.home_seen);
    // Why the home network is not joined (the last failed attempt): "", "not_found", "password", "refused", "other" + the IDF reason code.
    const int hf = s_home_set && !s_sta_connected && !ns.temp ? s_home_fail : 0;
    cJSON_AddStringToObject(n, "home_fail", setup_sta_why(hf));
    cJSON_AddNumberToObject(n, "home_fail_reason", hf);
    cJSON_AddBoolToObject(n, "protected", busy != 0);
    cJSON_AddStringToObject(n, "protected_what", net_busy_name(busy));
    cJSON_AddBoolToObject(n, "install", (busy & NET_BUSY_INSTALL) != 0);
    cJSON_AddNumberToObject(n, "refused", ns.refused);
    cJSON_AddNumberToObject(n, "ap_ups", ns.ap_ups);
    cJSON_AddNumberToObject(n, "temp_back", ns.temp_back);
    cJSON_AddNumberToObject(n, "ap_refused", s_ap_refused);
    cJSON_AddBoolToObject(n, "legacy_erased", s_net_legacy_erased);
}

static esp_err_t h_status(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    cJSON *j = cJSON_CreateObject();
    const esp_app_desc_t *d = esp_app_get_description();
    cJSON_AddStringToObject(j, "version", d->version);
    {   // 0.13.2: ELF hash from the image description (also in the .bin at offset 32 + 0x90) - the installer checks "already installed"
        char hx[65];
        for (int i = 0; i < 32; i++) snprintf(hx + 2 * i, 3, "%02x", d->app_elf_sha256[i]);
        cJSON_AddStringToObject(j, "elf_sha256", hx);
    }
    cJSON_AddStringToObject(j, "built", d->date);
    cJSON_AddStringToObject(j, "idf", d->idf_ver);
    cJSON_AddStringToObject(j, "chip", CONFIG_IDF_TARGET);
    cJSON_AddNumberToObject(j, "uptime_s", esp_timer_get_time() / 1000000);
    cJSON_AddStringToObject(j, "reset", reset_name(esp_reset_reason()));
    crash_json(j);                                              // 0.13.5: panics, survive sleep (ESK-4 Z3)
    cJSON_AddNumberToObject(j, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(j, "heap_min", esp_get_minimum_free_heap_size());
    float t;
    if (s_tsens && temperature_sensor_get_celsius(s_tsens, &t) == ESP_OK) cJSON_AddNumberToObject(j, "chip_temp_c", (int)(t * 10) / 10.0);

    net_status_json(j);

    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(run, &st);
    cJSON *ota = cJSON_AddObjectToObject(j, "ota");
    cJSON_AddStringToObject(ota, "partition", run->label);
    cJSON_AddStringToObject(ota, "state", s_ota_pending ? "pending" : st == ESP_OTA_IMG_VALID ? "valid" : "factory");
    if (s_ota_pending) cJSON_AddNumberToObject(ota, "rollback_in_s", OTA_CONFIRM_S - esp_timer_get_time() / 1000000);

    size_t cd_addr, cd_size;
    cJSON_AddNumberToObject(j, "coredump_size", esp_core_dump_image_get(&cd_addr, &cd_size) == ESP_OK ? cd_size : 0);

    int64_t stay = (s_stay_until_us - esp_timer_get_time()) / 1000000;
    cJSON_AddNumberToObject(j, "stay_s", stay > 0 ? stay : 0);
    cJSON_AddNumberToObject(j, "fan_pct", s_fan_pct);
    cJSON_AddNumberToObject(j, "fan_user_pct", s_fan_user_pct);
    cJSON_AddBoolToObject(j, "fan_hot", s_fan_hot);
    cJSON_AddBoolToObject(j, "fan_stream", s_fan_stream);
    cJSON_AddBoolToObject(j, "fan_stream_boost", s_fan_stream_boost);
    cJSON_AddNumberToObject(j, "fan_hz", s_fan_hz);
    cJSON_AddNumberToObject(j, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(j, "internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(j, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(j, "upload_internal_min", s_up_min_free == UINT32_MAX ? -1 : (double)s_up_min_free);   // 0.13.11
    cJSON_AddNumberToObject(j, "pins_driven", pins_driven());   // 0 = no line to the device is an output
    ln_json(j);                                                 // M0-A (Lin-5): all lines to the device, with the key
#ifdef PIN_BTN
    // M1-A: hold - no duration, button_ms_left = -1
    cJSON_AddNumberToObject(j, "button_ms_left", s_btn_hold ? -1 : s_btn_until_us ? (s_btn_until_us - esp_timer_get_time()) / 1000 : 0);
    cJSON_AddNumberToObject(j, "button_presses", s_btn_presses);
    cJSON *k = cJSON_AddObjectToObject(j, "key");   // M1-A (ESP module spec rules 5.3, 5.4)
    cJSON_AddBoolToObject(k, "hold", s_btn_hold);
    cJSON_AddNumberToObject(k, "rule_released", s_key_rule_rel);
    cJSON_AddNumberToObject(k, "rule_kept", s_key_rule_kept);
    cJSON_AddNumberToObject(k, "rule_torn", s_key_rule_torn);   // M1-S return 1 (M-3)
    cJSON_AddNumberToObject(k, "cmd_released", s_key_cmd_rel);
    cJSON_AddNumberToObject(k, "off_released", s_key_off_rel);
    cJSON_AddNumberToObject(k, "restart_wait", s_key_restart_wait);
    cJSON_AddNumberToObject(k, "last_idcode_ok", s_key_last_id);
    cJSON_AddNumberToObject(k, "last_pin6", s_key_last_pin6);
    cJSON_AddNumberToObject(k, "last_ctl6", s_key_last_ctl6);
#endif
    cJSON *p = cJSON_AddObjectToObject(j, "pins");
    for (int i = 0; i < PINS_N; i++) cJSON_AddNumberToObject(p, PINS[i].name, gpio_get_level(PINS[i].pin));
    upd_status_json(j);                                         // M0-B: update and settings (without passwords)
    cJSON_AddNumberToObject(j, "http_uri_failed", s_http_uri_failed);   // M0-B: 0 - all HTTP handlers registered
    return send_json(req, j);
}

// Read only: how many times the line changed within the window. Shows whether the wiring is alive, driving nothing.
static esp_err_t h_sample(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[32], v[8];
    int ms = 100;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "ms", v, sizeof(v)) == ESP_OK) ms = atoi(v);
    if (ms < 1) ms = 1;
    if (ms > SAMPLE_MAX_MS) ms = SAMPLE_MAX_MS;
    uint32_t edges[PINS_N] = {0}, highs[PINS_N] = {0}, n = 0;
    bool last[PINS_N];
    for (int i = 0; i < PINS_N; i++) last[i] = gpio_get_level(PINS[i].pin);
    int64_t end = esp_timer_get_time() + ms * 1000LL;
    while (esp_timer_get_time() < end) {
        for (int i = 0; i < PINS_N; i++) {
            bool b = gpio_get_level(PINS[i].pin);
            highs[i] += b;
            edges[i] += b != last[i];
            last[i] = b;
        }
        n++;
    }
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "ms", ms);
    cJSON_AddNumberToObject(j, "samples", n);
    cJSON *p = cJSON_AddObjectToObject(j, "pins");
    for (int i = 0; i < PINS_N; i++) {
        cJSON *o = cJSON_AddObjectToObject(p, PINS[i].name);
        cJSON_AddNumberToObject(o, "edges", edges[i]);
        cJSON_AddNumberToObject(o, "high_pct", n ? 100 * highs[i] / n : 0);
    }
    return send_json(req, j);
}

static esp_err_t h_log(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    // Copy in PSRAM: 8 KB of internal memory went to the Wi-Fi buffers (0.10.0).
    static char *copy;
    if (!copy) copy = heap_caps_malloc(LOG_SIZE, MALLOC_CAP_SPIRAM);
    if (!copy || !s_log) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    size_t len;
    portENTER_CRITICAL(&s_log_mux);
    if (s_log_wrapped) {
        memcpy(copy, s_log + s_log_pos, LOG_SIZE - s_log_pos);
        memcpy(copy + LOG_SIZE - s_log_pos, s_log, s_log_pos);
        len = LOG_SIZE;
    } else {
        memcpy(copy, s_log, s_log_pos);
        len = s_log_pos;
    }
    portEXIT_CRITICAL(&s_log_mux);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, copy, len);
}

static esp_err_t h_coredump(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    size_t addr, size;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_sendstr(req, "no coredump");
    }
    static char buf[1024];
    httpd_resp_set_type(req, "application/octet-stream");
    for (size_t off = 0; off < size;) {
        size_t n = size - off < sizeof(buf) ? size - off : sizeof(buf);
        if (esp_flash_read(NULL, buf, addr + off, n) != ESP_OK) break;
        if (httpd_resp_send_chunk(req, buf, n) != ESP_OK) return ESP_FAIL;
        off += n;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t h_coredump_erase_body(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    esp_err_t e;
    FW_OP(e, esp_core_dump_image_erase());   // M0-A (S-3)
    return httpd_resp_sendstr(req, esp_err_to_name(e));
}

static esp_err_t h_scan(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    wifi_scan_config_t sc = {.show_hidden = false};
    esp_err_t e = esp_wifi_scan_start(&sc, true);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, esp_err_to_name(e));
    }
    uint16_t n = 20;
    static wifi_ap_record_t recs[20];
    esp_wifi_scan_get_ap_records(&n, recs);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", (char *)recs[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", recs[i].rssi);
        cJSON_AddNumberToObject(o, "channel", recs[i].primary);
        cJSON_AddBoolToObject(o, "open", recs[i].authmode == WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(arr, o);
    }
    return send_json(req, arr);
}

static int recv_body(httpd_req_t *req, char *buf, size_t len)
{
    if (req->content_len >= len) return -1;
    int got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r <= 0) return -1;
        got += r;
    }
    buf[got] = 0;
    return got;
}

// M1-B: parse {ssid, pass}: name 1...32, password 0 or 8...64 printable characters (as in frame 11). The password from the body and from cJSON is wiped by the caller.
static cJSON *net_parse_body(httpd_req_t *req, char *body, size_t blen, const char **ssid, const char **pass)
{
    cJSON *j = recv_body(req, body, blen) < 0 ? NULL : cJSON_Parse(body);
    const cJSON *s = cJSON_GetObjectItem(j, "ssid"), *p = cJSON_GetObjectItem(j, "pass");
    *ssid = cJSON_IsString(s) ? s->valuestring : NULL;
    *pass = p == NULL ? "" : cJSON_IsString(p) ? p->valuestring : NULL;
    bool ok = *ssid && *pass && (*ssid)[0] && strlen(*ssid) <= 32 && strlen(*pass) <= 64 && (!(*pass)[0] || strlen(*pass) >= 8);
    for (const char *c = ok ? *pass : ""; *c && ok; c++) ok = (unsigned char)*c >= 32 && (unsigned char)*c != 127;
    if (!ok) *ssid = NULL;
    return j;
}
static void net_body_wipe(cJSON *j, char *body, size_t blen)
{
    cJSON *p = cJSON_GetObjectItem(j, "pass");
    if (cJSON_IsString(p)) auth_wipe(p->valuestring, strlen(p->valuestring));   // T8: not memset - a store before free() is dropped
    cJSON_Delete(j);
    auth_wipe(body, blen);
}
// S7: a protected operation is running - "busy" refusal (409) with its name. Call under s_net_mx.
static bool net_busy_reply(httpd_req_t *req)
{
    const unsigned busy = net_busy_now();
    portENTER_CRITICAL(&s_net_mux);
    const int ok = net_cmd_allowed(&s_net, busy);
    portEXIT_CRITICAL(&s_net_mux);
    if (ok) return false;
    char m[48];
    snprintf(m, sizeof(m), "busy: %s (network change not allowed)", net_busy_name(busy));
    httpd_resp_set_status(req, "409 Conflict");
    httpd_resp_sendstr(req, m);
    return true;
}
// The reply is sent before the network change (the change drops the connection it goes over); within 300 ms a protected operation may have started -
// then there is no change (S7), logged.
static bool net_switch_after_reply(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "ok");
    vTaskDelay(pdMS_TO_TICKS(300));
    const unsigned busy = net_busy_now();
    if (!busy) return true;
    portENTER_CRITICAL(&s_net_mux);
    s_net.refused++;
    portEXIT_CRITICAL(&s_net_mux);
    ESP_LOGW(TAG, "network: change cancelled — a protected operation started (%s)", net_busy_name(busy));
    return false;
}

// POST /api/wifi {ssid, pass} - set the home network (S1) and switch to it; the S3 countdown restarts (wrong settings -> AP).
static esp_err_t h_wifi_body(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char body[256];
    const char *ssid, *pw;
    cJSON *j = net_parse_body(req, body, sizeof(body), &ssid, &pw);
    if (!ssid) {
        net_body_wipe(j, body, sizeof(body));
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need {ssid, pass}: ssid 1..32, pass empty or 8..64 printable");
    }
    xSemaphoreTake(s_net_mx, portMAX_DELAY);
    if (net_busy_reply(req)) goto out;
    if (!cfg_port_lock()) {                                 // T8: a frame 11 from the processor is changing the settings right now
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "busy: settings are being changed by another request");
        goto out;
    }
    if (!auth_choice_stored()) {                            // T8: reset by frame 11 op 5, waiting for the restart - a home network now
        cfg_port_unlock();                                  // would bring the module up LOCKED instead of NEVER SET UP
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "not allowed: the module was reset and waits for its restart");
        goto out;
    }
    const esp_err_t we = nvs_set_home(ssid, pw);
    cfg_port_unlock();
    if (we != ESP_OK) {                                     // M0-S (M-3): not written - error, the network is not touched
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "nvs write failed");
        goto out;
    }
    ESP_LOGI(TAG, "home network: %s", ssid);
    if (net_switch_after_reply(req)) {
        s_home_set = true;
        strlcpy(s_home_ssid, ssid, sizeof(s_home_ssid));
        memset(s_tmp_pass, 0, sizeof(s_tmp_pass));
        s_tmp_ssid[0] = 0;
        portENTER_CRITICAL(&s_net_mux);
        s_home_fail = 0;
        net_home_changed(&s_net, esp_timer_get_time());
        portEXIT_CRITICAL(&s_net_mux);
        sta_apply(ssid, pw);
    }
out:
    xSemaphoreGive(s_net_mx);
    net_body_wipe(j, body, sizeof(body));
    return ESP_OK;
}

// POST /api/wifi/temp {ssid, pass} - temporary network (S5): RAM only, not saved; a module restart returns to home.
static esp_err_t h_wifi_temp(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char body[256];
    const char *ssid, *pw;
    cJSON *j = net_parse_body(req, body, sizeof(body), &ssid, &pw);
    if (!ssid) {
        net_body_wipe(j, body, sizeof(body));
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need {ssid, pass}: ssid 1..32, pass empty or 8..64 printable");
    }
    xSemaphoreTake(s_net_mx, portMAX_DELAY);
    if (!net_busy_reply(req) && net_switch_after_reply(req)) {
        strlcpy(s_tmp_ssid, ssid, sizeof(s_tmp_ssid));
        strlcpy(s_tmp_pass, pw, sizeof(s_tmp_pass));
        portENTER_CRITICAL(&s_net_mux);
        net_target(&s_net, esp_timer_get_time(), 1);
        portEXIT_CRITICAL(&s_net_mux);
        ESP_LOGI(TAG, "temporary network (not saved): %s", s_tmp_ssid);
        sta_apply(s_tmp_ssid, s_tmp_pass);
    }
    xSemaphoreGive(s_net_mx);
    net_body_wipe(j, body, sizeof(body));
    return ESP_OK;
}

// POST /api/wifi/home - back from the temporary network to the home one.
static esp_err_t h_wifi_home(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    xSemaphoreTake(s_net_mx, portMAX_DELAY);
    if (!s_net.temp) httpd_resp_sendstr(req, "ok: already home");
    else if (!net_busy_reply(req) && net_switch_after_reply(req)) {
        ESP_LOGI(TAG, "network: back to home by command");
        net_go_home();
    }
    xSemaphoreGive(s_net_mx);
    return ESP_OK;
}

// POST /api/forget - forget the home network: AP right away (S3, supervisor), the countdown restarts.
static esp_err_t h_forget_body(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    xSemaphoreTake(s_net_mx, portMAX_DELAY);
    if (net_busy_reply(req)) goto out;
    if (!cfg_port_lock()) {                     // T8: a frame 11 from the processor is changing the settings right now
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "busy: settings are being changed by another request");
        goto out;
    }
    const esp_err_t we = nvs_set_home(NULL, NULL);
    cfg_port_unlock();
    if (we != ESP_OK) {                         // M0-S (M-3): not erased - error, the network is not touched
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "nvs write failed");
        goto out;
    }
    if (net_switch_after_reply(req)) {
        s_home_set = false;
        s_home_ssid[0] = 0;
        memset(s_tmp_pass, 0, sizeof(s_tmp_pass));
        s_tmp_ssid[0] = 0;
        portENTER_CRITICAL(&s_net_mux);
        s_home_fail = 0;
        net_home_changed(&s_net, esp_timer_get_time());
        portEXIT_CRITICAL(&s_net_mux);
        sta_apply("", "");
    }
out:
    xSemaphoreGive(s_net_mx);
    return ESP_OK;
}

// POST /api/install?on=1|0 - the "installation in progress" flag (S7): set and cleared only by the PC; it does not clear by itself, lives
// only in memory (lost on module restart, including sleep after the device powers off). Reply - the state of the flag and of the operation.
static esp_err_t h_install(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[32], v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK || httpd_query_key_value(q, "on", v, sizeof(v)) != ESP_OK ||
        (strcmp(v, "0") && strcmp(v, "1"))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need on=0|1");
    }
    portENTER_CRITICAL(&s_net_mux);
    net_install(&s_net, v[0] == '1');
    portEXIT_CRITICAL(&s_net_mux);
    const unsigned busy = net_busy_now();
    char m[96];
    snprintf(m, sizeof(m), "{\"install\":%s,\"protected\":%s,\"protected_what\":\"%s\"}",
             busy & NET_BUSY_INSTALL ? "true" : "false", busy ? "true" : "false", net_busy_name(busy));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, m);
}

static void restart_later(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    // 0.13.6 (W-5): the esp_restart handler releases the key - during FPGA design loading wait for it to finish (take the flag and do not give it back:
    // a new one will not start). Rework 1: s_restart_wait is set by the very first attempt - new loads after it do not start.
    // M1-A (rule 5.3): and while the key is pressed - with no limit: a press for N ms is released by the timer, a hold - by rule 5.3 at the end
    // of loading, a requester command, or RESET = 0 > 5 s. While waiting for the key, the flag is given back (the "release" command needs no flag;
    // the key cannot be pressed again: /api/button and loading will not get it for longer than the check). The loading flag - the previous limit
    // 610 s (no press for N ms holds the key longer than 600 s); after it - only if the key is not pressed.
    // The key was released while the restart was waiting (the "release key" command by frame 10 op 6 or over HTTP) - another 0.5 s before esp_restart:
    // the reply to the command (MISO window <= 20 ms, HTTP) has time to go out.
    bool waited = false, keyw = false;
    int free_n = 0;
    for (int i = 0;; i++) {
        const bool got = fl_busy_take_any(true);
        const bool key = got && key_pressed();
        if (got && !key && (!keyw || ++free_n > 5)) break;   // the flag is ours, the key is released - proceed to esp_restart without switching
        if (key) free_n = 0;
        if (got) fl_busy_give();
        if (got && !key) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        if (got || (i >= 6100 && key_pressed())) {
            if (!keyw) { keyw = true; s_key_restart_wait++; ESP_LOGW(TAG, "restart waits for the key release"); }
        } else if (i >= 6100) {
            break;                                 // the previous 610 s limit on the loading flag; the key is not pressed
        } else if (!waited) { waited = true; s_grd_restart_defer++; ESP_LOGW(TAG, "restart waits for the end of the design load"); }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    esp_restart();
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    httpd_resp_sendstr(req, "rebooting");
    xTaskCreate(restart_later, "rst", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t h_confirm_body(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (!s_ota_pending) return httpd_resp_sendstr(req, "nothing to confirm");
    esp_err_t e;
    FW_OP(e, esp_ota_mark_app_valid_cancel_rollback());   // M0-A (S-3)
    if (e == ESP_OK) {
        s_ota_pending = false;
        ESP_LOGI(TAG, "firmware confirmed from the PC");
    }
    return httpd_resp_sendstr(req, esp_err_to_name(e));
}

// Do not sleep for N minutes: debugging while the device is off. 0 - cancel.
static esp_err_t h_stay(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[32], v[8];
    int min = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "min", v, sizeof(v)) == ESP_OK) min = atoi(v);
    if (min < 0) min = 0;
    if (min > STAY_MAX_MIN) min = STAY_MAX_MIN;
    const int64_t until = esp_timer_get_time() + min * 60000000LL;
    portENTER_CRITICAL(&s_net_mux);                      // the supervisor (net_step) reads and writes the same moment
    s_stay_until_us = until;
    portEXIT_CRITICAL(&s_net_mux);
    return httpd_resp_sendstr(req, "ok");
}

// Fan speed: ?pct=20..100&hz=20..30000.
// Wi-Fi throughput measurement: the module sends mb megabytes to the PC, the PC measures the time.
static esp_err_t h_speed(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    static char *chunk;            // PSRAM (0.10.0): lwIP copies the data into its own buffers anyway
    if (!chunk) chunk = heap_caps_calloc(1, 4096, MALLOC_CAP_SPIRAM);
    if (!chunk) return ESP_FAIL;
    char q[32], v[8];
    int mb = 10;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        httpd_query_key_value(q, "mb", v, sizeof(v)) == ESP_OK) mb = atoi(v);
    if (mb < 1) mb = 1;
    if (mb > 200) mb = 200;
    // Straight into the socket: small HTTP service chunks would wait for a TCP ACK for about 40 ms each.
    int fd = httpd_req_to_sockfd(req), one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    char head[128];
    int hl = snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                      "Content-Length: %d\r\nConnection: close\r\n\r\n", mb * 1048576);
    send(fd, head, hl, 0);
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < mb * 256; ) {
        size_t off = 0;
        while (off < 4096) {
            int r = send(fd, chunk + off, 4096 - off, 0);
            if (r <= 0) return ESP_FAIL;
            off += r;
        }
        i++;
    }
    ESP_LOGI(TAG, "measurement: %d MB in %d ms", mb, (int)((esp_timer_get_time() - t0) / 1000));
    httpd_sess_trigger_close(req->handle, fd);
    return ESP_OK;
}

// Radio measurement without TCP: mb megabytes in UDP packets to address ip, port 5005; the PC counts losses by packet numbers.
static esp_err_t h_udp(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    static char pkt[1400];
    char q[64], ip[20] = "", v[8];
    int mb = 10;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "ip", ip, sizeof(ip));
        if (httpd_query_key_value(q, "mb", v, sizeof(v)) == ESP_OK) mb = atoi(v);
    }
    if (mb < 1 || mb > 100 || !ip[0]) return httpd_resp_sendstr(req, "bad args");
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(5005), .sin_addr.s_addr = inet_addr(ip)};
    int total = mb * 1048576 / sizeof(pkt), blocked = 0;
    int64_t t0 = esp_timer_get_time();
    for (uint32_t n = 0; n < total; ) {
        memcpy(pkt, &n, 4);
        if (sendto(s, pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
            blocked++;                  // queues full: the radio cannot keep up
            vTaskDelay(1);
            continue;
        }
        n++;
    }
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    close(s);
    char r[80];
    snprintf(r, sizeof(r), "{\"packets\":%d,\"ms\":%d,\"blocked\":%d}", total, ms, blocked);
    return httpd_resp_sendstr(req, r);
}

// Wi-Fi band until reboot: b=2, 5 or a (both); bw=20 or 40 MHz on 5 GHz. Not saved: a bad choice is fixed by a restart.
static esp_err_t h_band(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[40], v[4];
    wifi_ps_type_t ps = s_ps;
    wifi_band_mode_t m = WIFI_BAND_MODE_AUTO;
    wifi_bandwidths_t w = {.ghz_2g = WIFI_BW_HT20, .ghz_5g = WIFI_BW_HT20};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "b", v, sizeof(v)) == ESP_OK)
            m = v[0] == '2' ? WIFI_BAND_MODE_2G_ONLY : v[0] == '5' ? WIFI_BAND_MODE_5G_ONLY : WIFI_BAND_MODE_AUTO;
        if (httpd_query_key_value(q, "bw", v, sizeof(v)) == ESP_OK && atoi(v) == 40) w.ghz_5g = WIFI_BW_HT40;
        if (httpd_query_key_value(q, "ps", v, sizeof(v)) == ESP_OK) {   // 0 = always awake, otherwise auto
            ps = WIFI_PS_NONE;
            s_ps_auto = v[0] != '0';
        }
    }
    httpd_resp_sendstr(req, "ESP_OK");
    vTaskDelay(pdMS_TO_TICKS(200));
    s_band5 = false;
    s_ht40 = false;
    esp_wifi_disconnect();
    esp_err_t e = esp_wifi_set_band_mode(m), e2 = esp_wifi_set_bandwidths(WIFI_IF_STA, &w);
    ESP_LOGI(TAG, "band %d, %s, %s", m, esp_err_to_name(e), esp_err_to_name(e2));
    s_ps = ps;
    if (!s_ps_auto) ps_set(ps);
    else ps_activity();
    esp_wifi_connect();
    return ESP_OK;
}

#include "esp_check.h"
#include "wtest.c"                     // Wi-Fi measurement without the device, radio mode and state (0.10.0)
#include "spilink.c"                   // experiment: SPI channel processor <-> ESP

// Fan level by fan_decide(): the monitor (every 2 s), start and end of a wtest stream (any path: stop, sec, limit, error
// - all end in wt_task, s_wt.busy = false), /api/fan. Changes the PWM only if the level is different.
static void fan_update(void)
{
    float t = 0;
    struct fan_in in = {
        .wifi_stream = s_wt.busy, .boost = s_fan_stream_boost, .now_us = esp_timer_get_time(), .user_pct = s_fan_user_pct,
    };
    in.temp_ok = s_tsens && temperature_sensor_get_celsius(s_tsens, &t) == ESP_OK;
    in.temp_c = t;
    s_temp_x10 = in.temp_ok ? (int16_t)(t * 10.0f + (t >= 0 ? 0.5f : -0.5f)) : INT16_MIN;
    if (s_fan_mx) xSemaphoreTake(s_fan_mx, portMAX_DELAY);
    int was_hot = s_fan_st.hot;
    int pct = fan_decide(&s_fan_st, &in);
    int hz = pct >= 100 ? 0 : s_fan_user_hz;
    if (pct != s_fan_pct || (pct < 100 && hz != s_fan_hz)) {
        ESP_LOGI(TAG, "fan %d → %d %% (chip %.0f °C%s, stream %d, overheat %d)", s_fan_pct, pct, t, in.temp_ok ? "" : " ?",
                 in.wifi_stream, s_fan_st.hot);
        fan_set(pct, hz);
    } else if (was_hot != s_fan_st.hot) {
        ESP_LOGI(TAG, "chip %.0f °C: overheat %s", t, s_fan_st.hot ? "started" : "cleared");
    }
    s_fan_hot = s_fan_st.hot;
    s_fan_stream = !s_fan_st.hot && in.wifi_stream && in.boost && pct > s_fan_user_pct;
    if (s_fan_mx) xSemaphoreGive(s_fan_mx);
}

static esp_err_t h_fan_body(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[48], v[8];
    int pct = 100, hz = 25000;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "pct", v, sizeof(v)) == ESP_OK) pct = atoi(v);
        if (httpd_query_key_value(q, "hz", v, sizeof(v)) == ESP_OK) hz = atoi(v);
        if (httpd_query_key_value(q, "stream", v, sizeof(v)) == ESP_OK) s_fan_stream_boost = atoi(v) != 0;
        if (httpd_query_key_value(q, "pct", v, sizeof(v)) != ESP_OK) {   // only stream=: the level is not touched
            pct = s_fan_user_pct;
            hz = s_fan_user_hz;
        }
    }
    if (pct < FAN_MIN_PCT) pct = FAN_MIN_PCT;
    if (pct > 100) pct = 100;
    if (hz < 20) hz = 20;
    if (hz > 30000) hz = 30000;
    // The idle level changes immediately; what to run now is decided by fan_update (stream >= 75 %, overheat 100 %).
    // A manual command does not clear the overheat (in 0.12.1 it did): it is cleared only by cooling down.
    s_fan_user_pct = pct;
    s_fan_user_hz = hz;
    const esp_err_t e = fan_save(pct, hz);      // M0-S (M-3): write error - in the reply (the level is already in effect)
    fan_update();
    ESP_LOGI(TAG, "fan: idle %d %%, %d Hz, boost while streaming %s; now %d %%", pct, hz,
             s_fan_stream_boost ? "yes" : "no", s_fan_pct);
    if (e != ESP_OK) httpd_resp_set_status(req, "500 Internal Server Error");
    return httpd_resp_sendstr(req, esp_err_to_name(e));
}

// IDCODE read. Refused while the device is off: signals must not be applied to an unpowered FPGA.
static esp_err_t h_idcode(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    if (!gpio_get_level(PIN_RESET)) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "instrument is off");
    }
    if (!fl_busy_take()) return fl_busy_409(req);   // 0.13.3: JTAG busy for the whole read (a C4 load will not start midway)
    cJSON *j = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(j, "reads");
    for (int i = 0; i < 4; i++) {
        uint32_t lo, hi;
        char b[32];
        jtag_read_dr(&lo, &hi);
        snprintf(b, sizeof(b), "%08lX %08lX", (unsigned long)lo, (unsigned long)hi);
        cJSON_AddItemToArray(arr, cJSON_CreateString(b));
        ESP_LOGI(TAG, "JTAG DR: %s", b);
    }
    fl_busy_give();
    cJSON_AddNumberToObject(j, "pins_driven_after", pins_driven());
    return send_json(req, j);
}

// POST /api/jtag/read?op=0x41&bits=32&fill=0&half=5 -> {"hex": least significant byte first}
static esp_err_t h_jtag_read(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (jtag_busy_reply(req)) return ESP_OK;
    if (!gpio_get_level(PIN_RESET)) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "instrument is off");
    }
    char q[64] = "", v[12];
    int op = -1, bits = 32, fill = 0, half = JTAG_HALF_US;
    httpd_req_get_url_query_str(req, q, sizeof(q));
    if (httpd_query_key_value(q, "op", v, sizeof(v)) == ESP_OK) op = strtol(v, NULL, 0);
    if (httpd_query_key_value(q, "bits", v, sizeof(v)) == ESP_OK) bits = atoi(v);
    if (httpd_query_key_value(q, "fill", v, sizeof(v)) == ESP_OK) fill = atoi(v) != 0;
    if (httpd_query_key_value(q, "half", v, sizeof(v)) == ESP_OK) half = atoi(v);
    if (!jtag_op_ok(op) || bits < 1 || bits > JTAG_BITS_MAX || half < 1 || half > 50) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "bad op, bits or half");
    }
    int n = (bits + 7) / 8;
    uint8_t *b = malloc(n);
    char *h = malloc(2 * n + 1);
    if (!b || !h) {
        free(b); free(h);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "no memory");
    }
    if (!fl_busy_take()) {                         // 0.13.3: JTAG busy for the whole read
        free(b); free(h);
        return fl_busy_409(req);
    }
    s_jtag_half = half;
    jtag_read_op(op, bits, fill, b);
    fl_busy_give();
    for (int i = 0; i < n; i++) sprintf(h + 2 * i, "%02X", b[i]);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "op", op);
    cJSON_AddNumberToObject(j, "bits", bits);
    cJSON_AddStringToObject(j, "hex", h);
    cJSON_AddNumberToObject(j, "pins_driven_after", pins_driven());
    free(b); free(h);
    return send_json(req, j);
}

#include "fpgaload.c"                  // loading our own FPGA design into SRAM only
#include "fpgaspi.c"                   // 0.13.0: the same loading at the request of the device's launcher over SPI (C4)
#include "upd_esp.c"                    // M0-B: ESP module update and settings - frames 9-11, HTTP (FRAMES.md)

// POST /api/test/panic?confirm=1 (0.13.5): an intentional crash (read from an invalid address, as in ESK-4) to measure the time
// until the pins are released: a systimer timestamp before the crash and in the panic wrapper after pins_release_now() -> crash.last.test_release_us.
// Not while the key is pressed, the MISO window is open, an FPGA design is loading, firmware is being received or is unconfirmed (reset -> rollback).
static esp_err_t h_test_panic(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[32], v[4];
    const char *why = NULL;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK || httpd_query_key_value(q, "confirm", v, sizeof(v)) != ESP_OK ||
        strcmp(v, "1") != 0) why = "confirm=1";
#ifdef PIN_BTN
    else if (s_btn_until_us) why = "button pressed";
#endif
    else if (s_sl_window) why = "window open";
    else if (s_ota_pending || s_ota_busy) why = "ota";
    // rework 1: JTAG is taken before the pause - the launcher (fpgaspi.c fl_busy_take -> btn_press) and /api/button (jtag_busy_reply)
    // will not start FPGA design loading or press the key while we wait for the reply to go out.
    else if (!fl_busy_take()) why = "jtag busy";
    if (why) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, why);
    }
    httpd_resp_sendstr(req, "ESP_OK");
    vTaskDelay(pdMS_TO_TICKS(200));    // the reply goes out
    // After the pause - again: key, MISO window, update. Otherwise cancel (the reply has already gone: visible in crash.test_aborted).
    // Rework 2: the check and the crash are in a critical section: interrupts disabled, single core, the spilink task (19) and the window
    // timer cannot open the MISO window or press the key between the check and the crash.
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    taskENTER_CRITICAL(&mux);
    why = s_sl_window ? "window open" : (s_ota_pending || s_ota_busy) ? "ota" : NULL;
#ifdef PIN_BTN
    if (s_btn_until_us || gpio_ll_get_level(&GPIO, PIN_BTN) || (REG_READ(GPIO_ENABLE_REG) & BIT(PIN_BTN))) why = "button pressed";
#endif
    if (!why) {
        s_crash.test_rel_us = s_crash.test_hdl_us = 0;
        s_test_armed = TEST_PANIC_ARMED;       // SEC-T-042 F2: early timestamp - only by this marker
        s_crash.test_trig_us = esp_timer_get_time();
        s_crash.crc = crash_crc(&s_crash);
        (void)*(volatile uint32_t *)0x0fc0bf3fu;   // Load access fault, address from the ESK-4 dump
    }
    taskEXIT_CRITICAL(&mux);
    s_test_panic_aborted++;
    fl_busy_give();
    ESP_LOGW(TAG, "test crash cancelled: %s", why);
    return ESP_OK;
}

// M0-B: POST /update - only reception into the second partition (upd_esp.c upd_http_update); applying is done by frame 10 from the processor
// or, as an exception, over Wi-Fi (/api/ota/apply). The former 0.13.11 body (reception + partition selection + restart) is removed.

// 0.13.9: handlers that write the ESP flash - only when no FPGA design is loading, otherwise 409; for the duration of the request the launcher's LOAD gets
// FS_E_BUSY (fl_busy_take_load). M0-A (review of M0, S-3): the request holds only s_flash_req; the flash writes in the bodies are each
// in flash_wr_take()/flash_wr_give() (FW_OP), so that the module replies to the processor between them.
// T8 (return 2): the flag is taken by flash_req_enter() and given back by flash_req_leave(); a handler without a login (POST /api/setup)
// takes it only after the whole body is received and parsed, so a slow or silent client cannot hold FPGA loads off.
static bool flash_req_enter(httpd_req_t *req)
{
    bool ok;
    portENTER_CRITICAL(&s_fl_mux);
    ok = !s_fl_busy;
    if (ok) s_flash_req++;
    portEXIT_CRITICAL(&s_fl_mux);
    if (!ok) {
        s_grd_flash_busy++;
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "busy: FPGA load from the instrument (no flash writes now)");
    }
    return ok;
}
static void flash_req_leave(void)
{
    portENTER_CRITICAL(&s_fl_mux);
    s_flash_req--;
    portEXIT_CRITICAL(&s_fl_mux);
}
static esp_err_t flash_wr_wrap(httpd_req_t *req, esp_err_t (*body)(httpd_req_t *))
{
    if (!auth_ok(req)) return ESP_OK;
    if (!flash_req_enter(req)) return ESP_OK;
    esp_err_t e = body(req);
    flash_req_leave();
    return e;
}
static esp_err_t update_locked(httpd_req_t *req)
{
    s_ota_busy = true;
    esp_err_t e = upd_http_update(req);
    s_ota_busy = false;
    return e;
}
static esp_err_t h_update(httpd_req_t *req) { return flash_wr_wrap(req, update_locked); }
static esp_err_t h_coredump_erase(httpd_req_t *req) { return flash_wr_wrap(req, h_coredump_erase_body); }
static esp_err_t h_wifi(httpd_req_t *req) { return flash_wr_wrap(req, h_wifi_body); }
static esp_err_t h_forget(httpd_req_t *req) { return flash_wr_wrap(req, h_forget_body); }
static esp_err_t h_confirm(httpd_req_t *req) { return flash_wr_wrap(req, h_confirm_body); }
static esp_err_t h_fan(httpd_req_t *req) { return flash_wr_wrap(req, h_fan_body); }

// ---------- T8: first setup and password change (the T8 specification §2.1; rules and NVS order - auth_logic.c) ----------
// No password ever goes into a reply or the log. The request body and the parsed copies are wiped before the reply.
#define PW_BODY_MAX 512         // two passwords of 63, a network name of 32 (escaped: 64) and its password of 64, with the keys
#define PW_BODY_S   5           // the whole body of a password request arrives within this many seconds

// The body must be one flat JSON object: outside strings exactly one '{' and no '['. cJSON parses nested values by recursion; without
// this check a body made of brackets would run the HTTP task out of stack - and POST /api/setup is open to anyone on the setup network.
static bool pw_json_flat(const char *s)
{
    bool in = false;
    int open = 0;
    for (; *s; s++) {
        if (in) {
            if (*s == '\\' && s[1]) s++;
            else if (*s == '"') in = false;
        } else if (*s == '"') in = true;
        else if (*s == '[' || (*s == '{' && ++open > 1)) return false;
    }
    return open == 1;
}
// A string member: *p = NULL when absent; false when present but not a string.
static bool pw_member(const cJSON *j, const char *key, const char **p, size_t *n)
{
    const cJSON *it = cJSON_GetObjectItem(j, key);
    *p = NULL;
    *n = 0;
    if (!it) return true;
    if (!cJSON_IsString(it) || !it->valuestring) return false;
    *p = it->valuestring;
    *n = strlen(it->valuestring);
    return true;
}
// The body of a password request, with one time limit for the whole of it (PW_BODY_S; the server's own limit, HTTP_RECV_S, is per
// piece: a client that sends a byte now and then would hold the only HTTP task for hours). Returns the length or -1.
static int pw_recv(httpd_req_t *req, char *buf, size_t len)
{
    buf[0] = 0;
    if (req->content_len >= len) return -1;
    const int fd = httpd_req_to_sockfd(req);
    const int64_t end = esp_timer_get_time() + PW_BODY_S * 1000000LL;
    struct timeval tv = {.tv_sec = 1};
    size_t got = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (got < req->content_len && esp_timer_get_time() < end) {
        const int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) break;
        got += r;
    }
    tv.tv_sec = HTTP_RECV_S;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    buf[got] = 0;
    return got == req->content_len ? (int)got : -1;
}
static cJSON *pw_parse(httpd_req_t *req, char *body, size_t blen)
{
    if (pw_recv(req, body, blen) < 0 || !pw_json_flat(body)) return NULL;
    return cJSON_Parse(body);
}
static void pw_wipe(cJSON *j, char *body, size_t blen)
{
    for (cJSON *c = j ? j->child : NULL; c; c = c->next)
        if (cJSON_IsString(c) && c->valuestring) auth_wipe(c->valuestring, strlen(c->valuestring));
    cJSON_Delete(j);
    auth_wipe(body, blen);
}
// Result of auth_setup / auth_change as an HTTP reply; the reason of a refusal names the rule, never the value.
static esp_err_t pw_reply(httpd_req_t *req, int e, enum auth_why why, const char *ok_json)
{
    switch (e) {
    case UPD_OK:
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, ok_json);
    case UPD_E_BAD_ARG:
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, auth_why_text(why));
    case UPD_E_BUSY_UPDATE:
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy: module update in progress (no settings change now)");
    case UPD_E_BUSY_FPGA:
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy: FPGA load from the instrument (no flash writes now)");
    case UPD_E_BUSY_OTHER:
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy: settings are being changed by another request");
    case UPD_E_STATE:
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "not allowed: this module is already set up or its storage cannot be read; restart the module");
    default:
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "nvs write failed");
    }
}

// GET / in NEVER SET UP: the first-setup page, no login.
static esp_err_t h_setup_page(httpd_req_t *req)
{
    if (!req_local_ok(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");   // the page is never shown inside a page of another site
    return httpd_resp_send(req, setup_html_start, setup_html_end - setup_html_start);
}
// The working name of the access point (after the setup): DPOS-ESP-XXXX with the same two bytes as the setup network.
static void ap_work_name(char *b, size_t n)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(b, n, "DPOS-ESP-%02X%02X", mac[4], mac[5]);
}
// GET /api/setup: state, version, the name of the setup network and its security mode in force, the name the access point gets after
// the setup. No passwords, no line state.
static esp_err_t h_setup_get(httpd_req_t *req)
{
    char m[256], wn[20];
    if (!req_local_ok(req)) return ESP_OK;
    ap_work_name(wn, sizeof(wn));
    snprintf(m, sizeof(m), "{\"state\":\"%s\",\"version\":\"%s\",\"ap\":\"%s\",\"ap_auth\":\"%s\",\"ap_after\":\"%s\",\"host\":\"%s.local\"}",
             auth_state_name(auth_state_now()), esp_app_get_description()->version, (char *)s_ap_cfg.ap.ssid, ap_auth_name(), wn, s_own_name);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, m);
}
// GET /api/setup/scan: the networks in reach, for the first-setup page; no login, NEVER SET UP only (the route exists in no other
// state). Never waits: the first request starts a search and answers "scanning", later ones answer "scanning" until the driver is done,
// then the list. One search at a time; a new one not earlier than SETUP_SCAN_GAP_S after the previous one; none during an FPGA load, a
// module update or an install (the reply then is the last list, state "busy"). The reply is bounded (SETUP_SCAN_JSON); the names are
// escaped. Nothing here takes a lock of the SPI link, the flash or the settings.
static esp_err_t h_setup_scan(httpd_req_t *req)
{
    static char out[SETUP_SCAN_JSON];          // one HTTP task
    static struct setup_list l;
    if (!req_local_ok(req)) return ESP_OK;
    if (auth_state_now() != AUTH_NEVER_SET_UP) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "not allowed in this state");
    }
    const int64_t now = esp_timer_get_time();
    const bool busy = net_busy_now() != 0;
    portENTER_CRITICAL(&s_net_mux);
    int d = setup_scan_decide(&s_scan, now, busy);
    if (d == SETUP_SC_START) { s_scan.running = true; s_scan.start_us = now; }   // claimed here: a second request cannot start another
    portEXIT_CRITICAL(&s_net_mux);
    if (d == SETUP_SC_START) {
        wifi_scan_config_t sc = {.show_hidden = false, .scan_type = WIFI_SCAN_TYPE_ACTIVE,
                                 .scan_time = {.active = {.min = 0, .max = SETUP_SCAN_CHAN_MS}, .passive = SETUP_SCAN_CHAN_MS},
                                 .home_chan_dwell_time = SETUP_SCAN_HOME_MS};
        if (esp_wifi_scan_start(&sc, false) != ESP_OK) {     // not blocking: the end comes as WIFI_EVENT_SCAN_DONE
            portENTER_CRITICAL(&s_net_mux);
            s_scan.running = false;
            s_scan.end_us = now;                             // the pause applies after a refusal too
            portEXIT_CRITICAL(&s_net_mux);
            d = SETUP_SC_BUSY;
        } else d = SETUP_SC_RUNNING;
    }
    portENTER_CRITICAL(&s_net_mux);
    l = s_scan_list;
    const int age = s_scan.have ? (int)((now - s_scan.end_us) / 1000000LL) : -1;
    portEXIT_CRITICAL(&s_net_mux);
    const int n = setup_list_json(out, sizeof(out), &l, d == SETUP_SC_RUNNING ? "scanning" : d == SETUP_SC_BUSY ? "busy" : "done", age);
    if (n < 0) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "list too long");
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, out, n);
}
// POST /api/setup {"admin_pass","ap_pass"[,"ssid","pass"]}: NEVER SET UP -> SET UP. Both passwords must be named; an empty string is
// the choice "no password" (project decision 2026-12-25). "ssid" (optional) is the home network, "pass" its password. The NVS writes
// and their order - auth_logic.c auth_setup. Then the reply, then a restart through restart_later (as /api/reboot: it waits for an
// FPGA load and for the key). The reply says what was saved and how the module is reached after the restart; no password is in it.
// Once per start: with a login choice in the storage - written by this handler or by the processor - auth_setup refuses (409).
static esp_err_t h_setup_post(httpd_req_t *req)
{
    char body[PW_BODY_MAX + 1];
    struct auth_setup_in in = {0};
    const char *wp = NULL;
    enum auth_why why = AUTH_WHY_OK;
    bool home = false;
    if (!req_local_ok(req)) return ESP_OK;
    if (auth_state_now() != AUTH_NEVER_SET_UP) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "not allowed in this state");
    }
    cJSON *j = pw_parse(req, body, sizeof(body));           // the whole body first: nothing is held while a client is slow
    const bool ok = j && pw_member(j, "admin_pass", &in.admin, &in.an) && pw_member(j, "ap_pass", &in.ap, &in.apn) && in.admin && in.ap &&
                    pw_member(j, "ssid", &in.ssid, &in.sn) && pw_member(j, "pass", &wp, &in.wn) && (in.ssid || !wp);
    if (!ok) {
        pw_wipe(j, body, sizeof(body));
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need {\"admin_pass\", \"ap_pass\"} (an empty string: no password) and, for a home network, {\"ssid\", \"pass\"}");
    }
    in.wpass = wp ? wp : "";
    if (!flash_req_enter(req)) {                            // 409 sent
        pw_wipe(j, body, sizeof(body));
        return ESP_OK;
    }
    const int e = auth_setup(&in, &why, &home);
    flash_req_leave();
    const bool with_home = in.ssid != NULL, open_ap = in.apn == 0, open_login = in.an == 0;
    pw_wipe(j, body, sizeof(body));
    char okj[224], wn[20];
    ap_work_name(wn, sizeof(wn));
    snprintf(okj, sizeof(okj), "{\"result\":\"saved\",\"home\":\"%s\",\"ap\":\"%s\",\"ap_open\":%s,\"login\":%s,\"host\":\"%s.local\",\"ap_ip\":\"192.168.4.1\"}",
             !with_home ? "none" : home ? "saved" : "not_saved", wn, open_ap ? "true" : "false", open_login ? "false" : "true", s_own_name);
    const esp_err_t r = pw_reply(req, e, why, okj);
    if (e == UPD_OK) s_after_setup = AFTER_SETUP_MAGIC;     // the start that follows gets the long margin before sleep (app_main)
    if (e == UPD_OK) xTaskCreate(restart_later, "rst", 2048, NULL, 5, NULL);
    return r;
}
// POST /api/passwords {"admin_pass"?, "ap_pass"?}: SET UP, with the login (when one is set). Only the named keys are written; an empty
// string removes that password (stored as the choice "none"). In force after a restart.
static esp_err_t h_passwords(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char body[PW_BODY_MAX + 1];
    const char *ad = NULL, *ap = NULL;
    size_t an = 0, apn = 0;
    enum auth_why why = AUTH_WHY_OK;
    cJSON *j = pw_parse(req, body, sizeof(body));           // as /api/setup: the body before the flash-request flag
    const bool ok = j && pw_member(j, "admin_pass", &ad, &an) && pw_member(j, "ap_pass", &ap, &apn);
    if (!ok) {
        pw_wipe(j, body, sizeof(body));
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need {\"admin_pass\"} and/or {\"ap_pass\"}: a password, or an empty string to remove it");
    }
    if (!flash_req_enter(req)) {
        pw_wipe(j, body, sizeof(body));
        return ESP_OK;
    }
    const int e = auth_change(ad, an, ap, apn, &why);
    flash_req_leave();
    if (e == UPD_OK && ad) {
        // The login changed or was removed (in force after the restart): every other session of the page is closed at once; the one
        // this request came with stays open until the restart - the old password is still the one in force, and without a session
        // the person could not press "Restart". A request with the password in a header (a PC program) closes all.
        char tok[2 * SETUP_TOKEN_LEN + 1];
        session_tok(req, tok);
        setup_sess_keep(s_sess, tok[0] ? tok : NULL, strlen(tok));
        auth_wipe(tok, sizeof(tok));
    }
    pw_wipe(j, body, sizeof(body));
    return pw_reply(req, e, why, "{\"result\":\"saved\",\"restart_needed\":true}");
}

// POST /api/login {"pass"}: the login page. A right password opens a session: a random token (esp_random - the radio is on) in a
// cookie that scripts cannot read and that is not sent with requests of other sites. After a wrong password no attempt is judged for
// SETUP_LOGIN_PAUSE_MS (429) - nothing waits, the single HTTP task is not held. No password in the reply or the log.
static esp_err_t h_login(httpd_req_t *req)
{
    static char ck[2 * SETUP_TOKEN_LEN + 64];              // the header value must live until the reply is sent; one HTTP task
    char body[PW_BODY_MAX + 1], hex[2 * SETUP_TOKEN_LEN + 1];
    const char *pw = NULL;
    size_t pn = 0;
    if (!req_local_ok(req)) return ESP_OK;
    httpd_resp_set_type(req, "application/json");
    if (auth_open()) return httpd_resp_sendstr(req, "{\"result\":\"open\"}");
    const int64_t now = esp_timer_get_time();
    const bool may = setup_login_may(s_login_fail_us, now);
    if (!s_auth_set || !may) {
        httpd_resp_set_status(req, s_auth_set ? "429 Too Many Requests" : "401 Unauthorized");
        return httpd_resp_sendstr(req, s_auth_set ? "{\"result\":\"wait\"}" : "{\"result\":\"refused\"}");
    }
    cJSON *j = pw_parse(req, body, sizeof(body));
    const bool ok = j && pw_member(j, "pass", &pw, &pn) && pw && auth_ct_equal(pw, pn, s_admin_pw, strlen(s_admin_pw));
    pw_wipe(j, body, sizeof(body));
    if (!ok) {
        s_login_fail_us = now;
        httpd_resp_set_status(req, "401 Unauthorized");
        return httpd_resp_sendstr(req, "{\"result\":\"wrong\"}");
    }
    uint32_t r[SETUP_TOKEN_LEN / 4];
    uint8_t tok[SETUP_TOKEN_LEN];
    for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++) r[i] = esp_random();
    memcpy(tok, r, sizeof(tok));
    setup_sess_new(s_sess, tok, hex);
    snprintf(ck, sizeof(ck), SETUP_COOKIE "=%s; Path=/; HttpOnly; SameSite=Strict", hex);
    auth_wipe(r, sizeof(r));
    auth_wipe(tok, sizeof(tok));
    auth_wipe(hex, sizeof(hex));
    httpd_resp_set_hdr(req, "Set-Cookie", ck);
    const esp_err_t e = httpd_resp_sendstr(req, "{\"result\":\"ok\"}");
    auth_wipe(ck, sizeof(ck));
    return e;
}
// POST /api/logout: closes the session of the cookie that came with the request.
static esp_err_t h_logout(httpd_req_t *req)
{
    char tok[2 * SETUP_TOKEN_LEN + 1];
    if (!req_local_ok(req)) return ESP_OK;
    if (session_tok(req, tok)) {
        setup_sess_drop(s_sess, tok, strlen(tok));
    }
    auth_wipe(tok, sizeof(tok));
    httpd_resp_set_hdr(req, "Set-Cookie", SETUP_COOKIE "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return httpd_resp_sendstr(req, "ok");
}

// T8: the admin password in force is read from NVS once - in SET UP only. Otherwise no login is accepted.
static void auth_load(void)
{
    char pw[AUTH_PASS_BUF];
    s_auth_set = false;
    if (auth_admin_get(pw, sizeof(pw))) {
        memcpy(s_admin_pw, pw, sizeof(s_admin_pw));     // the same password for the web login and port 5350 (spilink.c sl_auth_line_ok)
        s_auth_set = true;
    }
    auth_wipe(pw, sizeof(pw));
}

// The module's own name "dpos-esp-xxxx.local" (the bytes of DPOS-ESP-XXXX): a second mDNS name next to "dpos-esp", which another
// module on the same network may already hold. It is announced with one address - the one in the home network when the module is
// in it, else the one of its access point - and follows a change of that address (supervisor, every 2 s).
static void mdns_own_update(void)
{
    if (!s_mdns_up || !s_own_name[0]) return;
    esp_netif_ip_info_t ii = {0};
    uint32_t ip = 0;
    if (s_sta_connected && s_sta && esp_netif_get_ip_info(s_sta, &ii) == ESP_OK) ip = ii.ip.addr;
    else if (s_ap_on && s_ap && esp_netif_get_ip_info(s_ap, &ii) == ESP_OK) ip = ii.ip.addr;
    if (!ip || ip == s_mdns_ip) return;
    mdns_ip_addr_t a = {0};
    a.addr.type = ESP_IPADDR_TYPE_V4;
    a.addr.u_addr.ip4.addr = ip;
    const esp_err_t e = s_mdns_own ? mdns_delegate_hostname_set_address(s_own_name, &a) : mdns_delegate_hostname_add(s_own_name, &a);
    if (e != ESP_OK) return;                              // next time
    s_mdns_own = true;
    s_mdns_ip = ip;
}

// T8 (§2.1): one of three route tables, chosen by the start-up state. SET UP - everything, with the login; NEVER SET UP - only the
// setup page and /api/setup; LOCKED - nothing (every request gets 404). The state does not change until the next start.
static void web_start(void)
{
    const enum auth_state as = auth_state_now();
    if (as == AUTH_SET_UP) auth_load();

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 56;          // M0-B (review S-3): was 40 with 40 handlers - margin; every registration is checked
    cfg.recv_wait_timeout = HTTP_RECV_S;
    cfg.lru_purge_enable = true;
    httpd_handle_t srv;
    ESP_ERROR_CHECK(httpd_start(&srv, &cfg));
    static const httpd_uri_t setup_uris[] = {                  // NEVER SET UP
        {.uri = "/", .method = HTTP_GET, .handler = h_setup_page},
        {.uri = "/api/setup", .method = HTTP_GET, .handler = h_setup_get},
        {.uri = "/api/setup", .method = HTTP_POST, .handler = h_setup_post},
        {.uri = "/api/setup/scan", .method = HTTP_GET, .handler = h_setup_scan},
    };
    const httpd_uri_t uris[] = {                               // SET UP
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/api/status", .method = HTTP_GET, .handler = h_status},
        {.uri = "/api/pins/sample", .method = HTTP_GET, .handler = h_sample},
        {.uri = "/api/log", .method = HTTP_GET, .handler = h_log},
        {.uri = "/api/coredump", .method = HTTP_GET, .handler = h_coredump},
        {.uri = "/api/coredump/erase", .method = HTTP_POST, .handler = h_coredump_erase},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = h_scan},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = h_wifi},
        {.uri = "/api/forget", .method = HTTP_POST, .handler = h_forget},
        {.uri = "/api/wifi/temp", .method = HTTP_POST, .handler = h_wifi_temp},     // M1-B: S5
        {.uri = "/api/wifi/home", .method = HTTP_POST, .handler = h_wifi_home},     // M1-B: S5
        {.uri = "/api/install", .method = HTTP_POST, .handler = h_install},         // M1-B: S7
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot},
        {.uri = "/api/ota/confirm", .method = HTTP_POST, .handler = h_confirm},
        {.uri = "/api/ota/apply", .method = HTTP_POST, .handler = h_upd_apply},     // M0-B
        {.uri = "/api/ota/cancel", .method = HTTP_POST, .handler = h_upd_cancel},   // M0-B
        {.uri = "/api/ota/state", .method = HTTP_GET, .handler = h_upd_state},      // M0-B
        {.uri = "/api/stay", .method = HTTP_POST, .handler = h_stay},
        {.uri = "/api/fan", .method = HTTP_POST, .handler = h_fan},
        {.uri = "/api/jtag/idcode", .method = HTTP_POST, .handler = h_idcode},
        {.uri = "/api/jtag/read", .method = HTTP_POST, .handler = h_jtag_read},
        {.uri = "/api/fpga/upload", .method = HTTP_POST, .handler = h_fl_upload},
        {.uri = "/api/fpga/arm", .method = HTTP_POST, .handler = h_fl_arm},
        {.uri = "/api/fpga/load", .method = HTTP_POST, .handler = h_fl_load},
        {.uri = "/api/fpga/reload", .method = HTTP_POST, .handler = h_fl_reload},
        {.uri = "/api/fpga/status", .method = HTTP_GET, .handler = h_fl_status},
        {.uri = "/api/speed", .method = HTTP_GET, .handler = h_speed},
        {.uri = "/api/band", .method = HTTP_POST, .handler = h_band},
        {.uri = "/api/udp", .method = HTTP_POST, .handler = h_udp},
        {.uri = "/api/spi/start", .method = HTTP_POST, .handler = h_spi_start},
        {.uri = "/api/spi/stop", .method = HTTP_POST, .handler = h_spi_stop},
        {.uri = "/api/spi/stat", .method = HTTP_GET, .handler = h_spi_stat},
        {.uri = "/api/reset", .method = HTTP_POST, .handler = h_reset},
        {.uri = "/api/test/panic", .method = HTTP_POST, .handler = h_test_panic},
        {.uri = "/api/wtest/start", .method = HTTP_POST, .handler = h_wt_start},
        {.uri = "/api/wtest/stop", .method = HTTP_POST, .handler = h_wt_stop},
        {.uri = "/api/wtest/stat", .method = HTTP_GET, .handler = h_wt_stat},
        {.uri = "/api/wtest/spi", .method = HTTP_POST, .handler = h_wt_spi},
        {.uri = "/api/wifi/mode", .method = HTTP_POST, .handler = h_wifi_mode},
        {.uri = "/api/wifi/phy", .method = HTTP_GET, .handler = h_wifi_phy},
#ifdef PIN_BTN
        {.uri = "/api/button", .method = HTTP_POST, .handler = h_button},
        {.uri = "/api/button/release", .method = HTTP_POST, .handler = h_button_release},   // M1-A: "release key"
#endif
        {.uri = "/update", .method = HTTP_POST, .handler = h_update},
        {.uri = "/api/passwords", .method = HTTP_POST, .handler = h_passwords},     // T8
        {.uri = "/api/login", .method = HTTP_POST, .handler = h_login},             // login page: one field, the password
        {.uri = "/api/logout", .method = HTTP_POST, .handler = h_logout},
    };
    const httpd_uri_t *tab = as == AUTH_SET_UP ? uris : as == AUTH_NEVER_SET_UP ? setup_uris : NULL;
    const int ntab = as == AUTH_SET_UP ? (int)(sizeof(uris) / sizeof(uris[0]))
                   : as == AUTH_NEVER_SET_UP ? (int)(sizeof(setup_uris) / sizeof(setup_uris[0])) : 0;
    for (int i = 0; i < ntab; i++) {
        esp_err_t re = httpd_register_uri_handler(srv, &tab[i]);
        if (re != ESP_OK) {             // M0-B (review S-3): refusal - to the log and to /api/status "http_uri_failed"
            s_http_uri_failed++;
            ESP_LOGE(TAG, "handler %s not registered: %s", tab[i].uri, esp_err_to_name(re));
        }
    }

    if (as != AUTH_LOCKED && mdns_init() == ESP_OK) {          // T8 §2.3: LOCKED does not announce itself
        mdns_hostname_set("dpos-esp");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
        s_mdns_up = true;
        mdns_own_update();                                 // the own name, as soon as the module has an address
    }
}

// ---------- supervisor: network (M1-B) ----------

// S7: protected operation - an ESP module update (reception by frames or HTTP, trial, image waiting to be applied, "apply", firmware on
// trial), FPGA design loading (and JTAG reads - the same flag), the installation flag from the PC.
static unsigned net_busy_now(void)
{
    const int st = upd_state_peek();
    const bool upd = cfg_port_update_busy() || st == UPD_PROBE_RX;
    portENTER_CRITICAL(&s_net_mux);
    const unsigned b = net_busy(&s_net, upd, s_fl_busy);
    portEXIT_CRITICAL(&s_net_mux);
    return b;
}

// Network supervisor step: decision by net_decide, execution here (outside the critical section; target changes - under s_net_mx).
static void net_step(int64_t now, int clients)
{
    // First setup (setup_logic.h): on a start that is not a wake-up from sleep, a client on the module's access point keeps it awake
    // while the module is not set up, has no home network or has not reached it since the start - up to SETUP_AWAKE_MAX_S from the
    // start. A module that reached its home network, or that was woken by the instrument, sleeps as before.
    portENTER_CRITICAL(&s_net_mux);
    const bool seen = s_net.home_seen;
    portEXIT_CRITICAL(&s_net_mux);
    const enum auth_state as = auth_state_now();
    const bool window = s_boot_awake && (as == AUTH_NEVER_SET_UP || (as == AUTH_SET_UP && (!s_home_set || !seen)));
    portENTER_CRITICAL(&s_net_mux);                      // read and write as one step: /api/stay may set the moment meanwhile
    s_stay_until_us = setup_stay_until(s_stay_until_us, now, clients, window);
    portEXIT_CRITICAL(&s_net_mux);
    if (!s_radio) return;                                // T8: no storage - the Wi-Fi driver is not started (LOCKED)
    mdns_own_update();                                   // the own mDNS name follows the address of the module
    scan_watch(now);                                     // first-setup page: a search has a time limit and yields to protected operations
    if (xSemaphoreTake(s_net_mx, 0) != pdTRUE) return;   // a network change command is in progress - step next time
    struct net_in in = {.now_us = now, .home_set = s_home_set, .ap_on = s_ap_on, .ap_ok = s_ap_ok, .ap_clients = clients,
                        .busy = net_busy_now()};
    portENTER_CRITICAL(&s_net_mux);
    const int act = net_decide(&s_net, &in);
    portEXIT_CRITICAL(&s_net_mux);
    if (act & NET_A_GO_HOME) {
        ESP_LOGW(TAG, "no temporary network for %d s — back to home", NET_TEMP_LOST_S);
        net_go_home();
    }
    if (act & NET_A_AP_ON) {
        ESP_LOGW(TAG, "no home network%s — own access point for setup", s_home_set ? " since power-on" : " (not set)");
        ap_set(true);
    }
    if (act & NET_A_AP_OFF) ap_set(false);
    if (act & NET_A_CONNECT) esp_wifi_connect();
    xSemaphoreGive(s_net_mx);
}

// ---------- supervisor: network, access point, firmware rollback ----------

static void monitor_task(void *arg)
{
    esp_task_wdt_add(NULL);
#if CONFIG_IDF_TARGET_ESP32C5
    int64_t low_since = 0;
#endif
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_task_wdt_reset();
        int64_t now = esp_timer_get_time();
        int clients = ap_clients();
        fan_update();                       // stream, overheat and cooling (fan_logic.c)
        if (s_ps_auto && s_ps_cur == WIFI_PS_NONE && !s_wt.busy && now - s_act_us > PS_IDLE_S * 1000000LL)
            ps_set(WIFI_PS_MIN_MODEM);  // quiet link: power save (the next frame wakes it, ps_activity)
        // 0.13.6 (W-5): rollback and sleep release the key - during FPGA design loading they are deferred: the loading flag
        // is taken as the last condition (fl_busy_take, not given back - next is sleep/restart); busy - retry in 2 s.
        // M1-A (rule 5.3): and while the key is pressed (key_pressed) - the flag is given back, retry in 2 s.
        if (s_ota_pending && now > OTA_CONFIRM_S * 1000000LL && (fl_busy_take() || (s_grd_rollback_defer++, false)) &&
            (!key_pressed() || (fl_busy_give(), s_key_restart_wait++, false))) {
            ESP_LOGE(TAG, "firmware not confirmed from the PC, rollback");
            if (flash_wr_take_held()) {    // M0-A: otadata write - not while the MISO window is open; otherwise retry in 2 s
                esp_ota_mark_app_invalid_rollback_and_reboot();
                flash_wr_give();
            }
            fl_busy_give();                // we came back - the rollback failed, there will be no restart
        }
#if CONFIG_IDF_TARGET_ESP32C5
        if (gpio_get_level(PIN_RESET)) low_since = 0;
        else if (!low_since) low_since = now;
        else if (now - low_since > SLEEP_LOW_S * 1000000LL && now > s_stay_until_us && !s_ota_pending && !s_ota_busy) {
            // M1-A: a hold (s_btn_hold) is released only by the btn_off_cb watcher - on RESET = 0 for 5 s in a row; the monitor's samples
            // every 2 s do not prove this; while the hold key is pressed - sleep is deferred.
            if (!s_btn_hold && fl_busy_take()) sleep_now();
            else s_grd_sleep_defer++;
        }
#endif
#if CONFIG_IDF_TARGET_ESP32C5
        if (s_ht40 && !s_ht40_ok && s_sta_configured && !s_sta_connected && now - s_sta_lost_us > HT40_FALLBACK_S * 1000000LL) {
            ESP_LOGW(TAG, "could not connect in 11n HT40, using 11ax 20 MHz");
            esp_wifi_disconnect();
            wifi_mode_ht40(false);
            esp_wifi_connect();
        }
        if (s_band5 && !s_sta_connected && now - s_sta_lost_us > BAND_FALLBACK_S * 1000000LL) {
            ESP_LOGW(TAG, "no network on 5 GHz, using both bands");
            s_band5 = false;
            esp_wifi_disconnect();
            esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
            esp_wifi_connect();
        }
#endif
        // Channel to the device: not earlier than 20 s after power-on, while the processor reads the NOR at start.
        static int64_t reset_high_us;
        if (!gpio_get_level(PIN_RESET)) reset_high_us = 0;
        else if (!reset_high_us) reset_high_us = now;
        if (reset_high_us && now - reset_high_us > 20000000LL && !__atomic_load_n(&s_sl_task, __ATOMIC_SEQ_CST) && !s_ota_busy)
            sl_start();                    // 0.13.6: under the channel lock (spilink.c sl_ctl_take), like /api/spi/start
        net_step(now, clients);            // M1-B: network S1-S8 (net_logic.c); there is no restart without network (S3, R-32)
    }
}

void app_main(void)
{
    pins_safe();   // first of all
    ln_watch_start();   // M0-A: TMS pull-up by RESET edges and the "without a command" count - before the network and everything else
    sl_ctl_init(); // 0.13.6: lock for starting/stopping the SPI channel - before the web server and the monitor
    crash_boot();  // 0.13.5: crash log in LP RAM and pin release on esp_restart()

    // Log in PSRAM: written by tasks, and during a flash write the scheduler is stopped, so access with the cache disabled is excluded.
    s_log = heap_caps_calloc(1, LOG_SIZE, MALLOC_CAP_SPIRAM);
    if (!s_log) s_log = calloc(1, LOG_SIZE);
    if (s_log) s_log_next = esp_log_set_vprintf(log_vprintf);
    esp_log_level_set("wifi", ESP_LOG_WARN);   // otherwise service messages push the log out within a minute
    // T8 (D8, §1.2): the storage is never erased at start and a failure does not restart the module. With an automatic erase a fitted,
    // set-up module could silently become NEVER SET UP and raise the public access point; a restart would repeat for ever. A storage
    // that cannot be read means LOCKED: no login, no access point; the way out is frame 11 op 5 over the wire.
    const esp_err_t nvs_e = nvs_flash_init();
    if (nvs_e != ESP_OK) ESP_LOGE(TAG, "settings storage: %s — the module is locked", esp_err_to_name(nvs_e));
    auth_start(nvs_e == ESP_OK);   // the state is decided once, here; it changes only at the next start

    if (esp_reset_reason() != ESP_RST_DEEPSLEEP) s_stay_until_us = SLEEP_GRACE_S * 1000000LL;

    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    s_ota_pending = esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
    upd_boot_init();   // M0-B: update and settings logic - before the web server and the SPI channel

    fan_load();

    temperature_sensor_config_t tc = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
    if (temperature_sensor_install(&tc, &s_tsens) == ESP_OK) temperature_sensor_enable(s_tsens);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_start();
    // First setup: a module that is not set up, or is set up without a home network, gets SETUP_GRACE_S instead of SLEEP_GRACE_S after
    // a start that is not a wake-up - time for a person to join its network and fill in the page (setup_logic.h).
    // The same after power was applied (a module that is fitted is fed from the battery all the time and woken by the instrument:
    // power-up is the bench, before the module is wired in) and on the start that follows the first setup.
    s_boot_awake = esp_reset_reason() != ESP_RST_DEEPSLEEP;
    const bool after_setup = esp_reset_reason() == ESP_RST_SW && s_after_setup == AFTER_SETUP_MAGIC;
    s_after_setup = 0;
    // Not after a restart by the supply dropping (the chip names it: ESP_RST_BROWNOUT): on a nearly empty battery that could repeat.
    if (esp_reset_reason() != ESP_RST_BROWNOUT && (esp_reset_reason() == ESP_RST_POWERON || after_setup ||
        (s_boot_awake && (auth_state_now() == AUTH_NEVER_SET_UP || (auth_state_now() == AUTH_SET_UP && !s_home_set)))))
        s_stay_until_us = SETUP_GRACE_S * 1000000LL;
    web_start();
    xTaskCreate(monitor_task, "mon", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "version %s, start: %s, partition %s%s", esp_app_get_description()->version, reset_name(esp_reset_reason()),
             run->label, s_ota_pending ? ", waiting for confirmation" : "");
}
