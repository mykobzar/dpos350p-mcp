// M0-A (mcpscope, per the ESP module spec §5.6): ESP module lines to the device — TMS pull-up by the reset line (Lin-7) and counting of "line active without
// a command" (Lin-5). Included from main.c right after pins_driven(); the list of all places that change pins — check/LINES.md.
//
// Lin-7: with the device off (RESET = 0) the ESP module holds no pull-up on any line to the FPGA, the processor and the NOR.
// The only pull-up on lines to the device in the firmware is on TMS (like an external resistor: keeps the FPGA JTAG idle).
// It is enabled only when RESET reads as 1, and removed as soon as 0 is read:
//   - at startup (pins_safe) — after reading RESET;
//   - on every RESET edge — a GPIO interrupt in IRAM (works also during a flash write, when tasks are stalled);
//   - once every 1 ms — the ln_watch_cb timer (fallback path if an edge is missed);
//   - at the end of every JTAG operation (jtag_lines_free) — instead of the former unconditional pull-up (0.13.11 main.c:610-613);
//   - before sleep (sleep_now).
// While a JTAG command drives TMS (s_ln_cmd), the pull-up is not enabled: the output sets the line, jtag_lines_free will apply the rule.
// Reading the level and writing the pull-up — in one critical section (the RESET interrupt cannot squeeze in between them).
//
// Lin-5: s_ln_cmd — the lines currently driven by an explicit command (JTAG, key, reset pulse, MISO window); set before
// enabling the output and cleared after disabling it. A timer every 1 ms compares the output-enable and pull-up registers with
// s_ln_cmd: an output or a disallowed pull-up on a line without a command — a "line active without a command" event (counter, lines
// of the last event). Allowed pulls without a command: down on TCK and the button key; up on TMS only with RESET = 1.
#include "hal/gpio_ll.h"
#include "esp_rom_crc.h"

#ifdef PIN_BTN
#define LN_BTN_BIT BIT(PIN_BTN)
#else
#define LN_BTN_BIT 0
#endif
// All ESP module lines to the device (per the general spec §3.2), except the fan (its own transistor, not a line to the device chips).
#define LN_ALL (BIT(PIN_RESET) | BIT(PIN_CS) | BIT(PIN_MOSI) | BIT(PIN_CLK) | BIT(PIN_MISO) | BIT(PIN_TCK) | BIT(PIN_TMS) | \
                BIT(PIN_TDI) | BIT(PIN_TDO) | BIT(PIN_SDA) | BIT(PIN_SCL) | LN_BTN_BIT)
#define LN_PD_OK (BIT(PIN_TCK) | LN_BTN_BIT)   // a pull-down without a command is allowed (like the external resistors)
#define LN_WATCH_US 1000

static volatile uint32_t s_ln_cmd;          // lines under an explicit command now
static volatile uint32_t s_ln_uncmd;        // "line active without a command" events since startup
static volatile uint32_t s_ln_uncmd_mask;   // lines of the last such event
static uint32_t s_ln_seen;                  // lines already counted in the current event
static volatile uint32_t s_ln_jtag_off;     // JTAG operations not put on the lines: RESET = 0 at the start of the operation
static volatile uint32_t s_ln_jtag_cut;     // long JTAG reads aborted by RESET = 0 (jtag_read_op, 256-bit step)
// M0-S (review of M0-A, M-1): the RESET interrupt at RESET = 0 itself disables the TCK/TMS/TDI outputs if a JTAG command drives them, and sets
// an abort flag. All JTAG operations honour the flag (jtag_read_op, jtag_read_dr, fl_off → fl_shift, fl_poll, fl_load): no further
// clocks, the lines are released (jtag_lines_free). Cleared only in jtag_lines_take with RESET = 1. This way the lines are released within
// the interrupt entry time, even if the task driving JTAG is preempted or stalled (flash write).
#define LN_JTAG (BIT(PIN_TCK) | BIT(PIN_TMS) | BIT(PIN_TDI))
static volatile bool s_ln_jtag_abort;
static volatile uint32_t s_ln_jtag_isr;     // how many times the RESET interrupt itself disabled the JTAG outputs
static portMUX_TYPE s_ln_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_ln_timer;
static esp_err_t s_ln_isr_err = ESP_FAIL, s_ln_timer_err = ESP_FAIL;

static inline void ln_cmd_set(uint32_t m)
{
    portENTER_CRITICAL(&s_ln_mux);
    s_ln_cmd |= m;
    portEXIT_CRITICAL(&s_ln_mux);
}
static inline void ln_cmd_clr(uint32_t m)
{
    portENTER_CRITICAL(&s_ln_mux);
    s_ln_cmd &= ~m;
    portEXIT_CRITICAL(&s_ln_mux);
}

// TMS pull-up rule by the RESET level read right here. Registers only (inline gpio_ll): usable in an IRAM interrupt.
static inline void IRAM_ATTR ln_tms_pull_rule(void)
{
    if (!gpio_ll_get_level(&GPIO, PIN_RESET)) gpio_ll_pullup_dis(&GPIO, PIN_TMS);
    else if (!(s_ln_cmd & BIT(PIN_TMS))) gpio_ll_pullup_en(&GPIO, PIN_TMS);
}

static void IRAM_ATTR ln_tms_pull_apply(void)
{
    portENTER_CRITICAL_SAFE(&s_ln_mux);
    ln_tms_pull_rule();
    portEXIT_CRITICAL_SAFE(&s_ln_mux);
}

// M0.1 (No. 80): MISO window (spilink.c) — the flag is declared here, defined in main.c/spilink.c (one variable, internal linkage).
static volatile bool s_sl_window;
static volatile uint32_t s_ln_miso_isr;     // how many times the RESET interrupt itself released MISO (reply window)
// M0.1-B (review of M0.1 R-1): RESET edge counter — calls of ln_reset_isr (interrupt type — any edge; the status bit
// GPIO_STATUS latches and holds until cleared, the IDF ISR service clears it before calling the handler — an edge during the handler
// will call it once more: gpio.c:489-499, 166-167; TRM ESP32-C5 v1.1, reg. 8.11, 8.15). Two edges before entering the handler give
// one call — enough for the "was there a reset" check. The MISO window (spilink.c) takes a snapshot of the counter when the request frame is received
// and enables the output only if the counter has not changed: a short RESET pulse (0 → 1) that passed before the lock or is shorter than the
// interrupt entry is not visible by level, but is visible by the counter.
static volatile uint32_t s_ln_rst_edges;

static void IRAM_ATTR ln_reset_isr(void *arg)
{
    portENTER_CRITICAL_SAFE(&s_ln_mux);
    s_ln_rst_edges++;                // M0.1-B (R-1): every edge, whatever the level now
    // M0.1 (No. 80, Lin-7 "MISO is not driven"): an open MISO window is closed right here, not by the timer after ≈ 20 ms.
    // M0.1-B (R-1): on any RESET edge, without checking the level — a 0 → 1 pulse shorter than the interrupt entry has already
    // ended by this moment (level 1), but the processor was reset and is reading the NOR. The window opens only with RESET = 1, so any edge with
    // the window open — a reset or power-off of the device.
    // Like pins_release_now (main.c): clear the output-enable bit, then switch the pin back from the SPI2 signal to GPIO — registers only
    // (inline gpio_ll, hal/esp32c5 gpio_ll.h:291-294, 337-343), the output is not enabled even for an instant. The pin input (IE) is already enabled
    // by opening the window. The window flag is cleared: the window timer and reading the reply (spilink.c) no longer close it; enabling the output in
    // sl_window_open runs under this same lock and checks RESET, the flag and the edge counter.
    if (s_ln_cmd & BIT(PIN_MISO)) {
        gpio_ll_output_disable(&GPIO, PIN_MISO);
        gpio_ll_matrix_out_default(&GPIO, PIN_MISO);
        s_ln_cmd &= ~BIT(PIN_MISO);
        s_sl_window = false;
        s_ln_miso_isr++;
    }
    if (!gpio_ll_get_level(&GPIO, PIN_RESET) && (s_ln_cmd & LN_JTAG)) {
        // M0-S (M-1): registers only (gpio_ll_output_disable — write to enable_w1tc, inline; hal/esp32c5 gpio_ll.h:291-294)
        gpio_ll_output_disable(&GPIO, PIN_TCK);
        gpio_ll_output_disable(&GPIO, PIN_TMS);
        gpio_ll_output_disable(&GPIO, PIN_TDI);
        s_ln_jtag_abort = true;
        s_ln_jtag_isr++;
    }
    ln_tms_pull_rule();
    portEXIT_CRITICAL_SAFE(&s_ln_mux);
}

// Pulls of the lines to the device from the IO_MUX registers (read only): up = true — up, otherwise down.
static uint32_t ln_pull_mask(bool up)
{
    uint32_t m = 0;
    for (int p = 0; p < 32; p++) {
        if (!(LN_ALL & BIT(p))) continue;
        gpio_io_config_t c;
        gpio_ll_get_io_config(&GPIO, p, &c);
        if (up ? c.pu : c.pd) m |= BIT(p);
    }
    return m;
}

// Lines active without a command, from the registers now (after applying the TMS rule).
static uint32_t ln_active_uncmd(void)
{
    portENTER_CRITICAL(&s_ln_mux);
    ln_tms_pull_rule();
    const uint32_t cmd = s_ln_cmd;
    portEXIT_CRITICAL(&s_ln_mux);
    const uint32_t oe = REG_READ(GPIO_ENABLE_REG) & LN_ALL;
    const uint32_t pu = ln_pull_mask(true), pd = ln_pull_mask(false);
    const uint32_t pu_ok = gpio_get_level(PIN_RESET) ? BIT(PIN_TMS) : 0;
    return (oe | (pu & ~pu_ok) | (pd & ~LN_PD_OK)) & ~cmd;
}

static void ln_watch_cb(void *arg)
{
    const uint32_t bad = ln_active_uncmd();
    const uint32_t fresh = bad & ~s_ln_seen;
    if (fresh) {
        s_ln_uncmd++;
        s_ln_uncmd_mask = fresh;
    }
    s_ln_seen = bad;
}

// Right after pins_safe(), before the network: interrupt on RESET edges and a 1 ms timer. Does not change pins (interrupt type and handler).
static void ln_watch_start(void)
{
    gpio_set_intr_type(PIN_RESET, GPIO_INTR_ANYEDGE);
    s_ln_isr_err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (s_ln_isr_err == ESP_OK) s_ln_isr_err = gpio_isr_handler_add(PIN_RESET, ln_reset_isr, NULL);
    const esp_timer_create_args_t a = {.callback = ln_watch_cb, .name = "ln_watch", .skip_unhandled_events = true};
    s_ln_timer_err = esp_timer_create(&a, &s_ln_timer);
    if (s_ln_timer_err == ESP_OK) s_ln_timer_err = esp_timer_start_periodic(s_ln_timer, LN_WATCH_US);
    ln_tms_pull_apply();   // an edge could have passed between pins_safe and installing the handler
}

// ---------- B-1 (review of M0): the earliest removal of the pulls enabled by the chip reset ----------
// ESP32-C5 datasheet v1.5, table 2-1 "After Reset": MTCK (GPIO4 = TMS) — IE, WPU; U0RXD (GPIO12 = CS) — IE, WPU; the other lines to the
// device — only IE or nothing (GPIO0, GPIO1). So after every reset of the digital part (power-up, wake from
// deep sleep, RTC watchdog, brownout, EN) TMS and CS have a pull-up until the firmware removes it; with the
// device off — onto the unpowered FPGA and processor. The ROM and the second-stage bootloader (it is not changed by a Wi-Fi update) do not
// touch it; the earliest place in the app (IDF 5.5.6, cpu_start.c:945-989 call_start_cpu0): the first call in mspi_init() —
// esp_mspi_pin_init() (cpu_start.c:598, spi_flash/flash_ops.c:144). Before it — only init_cpu, init_bss, cache_init,
// sys_rtc_init (static, cannot be intercepted, microseconds 🟡); after it — PSRAM initialisation and test
// (CONFIG_SPIRAM_MEMTEST, hundreds of ms 🟡) and everything else. Interception with -Wl,--wrap (main/CMakeLists.txt); bss is already zeroed, code and
// data — IRAM/DRAM. Fallback path — ESP_SYSTEM_INIT_FN of the CORE stage with priority 0
// (the first of the startup functions, startup.c:168 do_core_init). Registers only (the cache is already on, but the code is in IRAM). The TMS pull-up
// is not enabled here for any RESET: pins_safe() will enable it after reading RESET = 1. TCK (4.7 kOhm to ground externally) has no clocks
// — the FPGA JTAG state machine does not move without the TMS pull-up.
static void IRAM_ATTR ln_early_pulls_off(void)
{
    gpio_ll_pullup_dis(&GPIO, PIN_TMS);
    gpio_ll_pullup_dis(&GPIO, PIN_CS);
}
void __real_esp_mspi_pin_init(void);
void IRAM_ATTR __wrap_esp_mspi_pin_init(void)
{
    ln_early_pulls_off();
    __real_esp_mspi_pin_init();
}
#include "esp_private/startup_internal.h"
ESP_SYSTEM_INIT_FN(ln_early_init, CORE, BIT(0), 0)
{
    ln_early_pulls_off();
    return ESP_OK;
}

// Reply to the PC: levels, output enable, pulls, commands, counter (Lin-5). Masks — by GPIO number (pins.h).
static void ln_json(cJSON *j)
{
    cJSON *o = cJSON_AddObjectToObject(j, "lines");
    cJSON_AddNumberToObject(o, "all", LN_ALL);
    cJSON_AddNumberToObject(o, "level", REG_READ(GPIO_IN_REG) & LN_ALL);
    cJSON_AddNumberToObject(o, "oe", REG_READ(GPIO_ENABLE_REG) & LN_ALL);
    cJSON_AddNumberToObject(o, "pu", ln_pull_mask(true));
    cJSON_AddNumberToObject(o, "pd", ln_pull_mask(false));
    cJSON_AddNumberToObject(o, "cmd", s_ln_cmd);
    cJSON_AddNumberToObject(o, "uncmd", s_ln_uncmd);
    cJSON_AddNumberToObject(o, "uncmd_mask", s_ln_uncmd_mask);
    cJSON_AddNumberToObject(o, "jtag_off", s_ln_jtag_off);
    cJSON_AddNumberToObject(o, "jtag_cut", s_ln_jtag_cut);
    cJSON_AddNumberToObject(o, "jtag_isr", s_ln_jtag_isr);
    cJSON_AddNumberToObject(o, "miso_isr", s_ln_miso_isr);
    cJSON_AddBoolToObject(o, "watch_ok", s_ln_isr_err == ESP_OK && s_ln_timer_err == ESP_OK);
}

// "State" reply to the processor (frame 5, spilink.c), bytes 52..79 after "DSS1"/"DST1": "DLN1"; u32 levels; u32 output
// enable; u32 pull-ups; u32 pull-downs; u32 "without a command" counter; CRC-32 of bytes 56..75. Masks — by GPIO number.
#define LN_SL_MAGIC 0x314e4c44u   // "DLN1"
#define LN_SL_END   80
static void ln_sl_status(uint32_t *r)
{
    r[13] = LN_SL_MAGIC;
    r[14] = REG_READ(GPIO_IN_REG) & LN_ALL;
    r[15] = REG_READ(GPIO_ENABLE_REG) & LN_ALL;
    r[16] = ln_pull_mask(true);
    r[17] = ln_pull_mask(false);
    r[18] = s_ln_uncmd;
    r[19] = esp_rom_crc32_le(0, (const uint8_t *)&r[14], 20);
}
