// M0-A: ESP-IDF 5.5.6 stub for building the ESP module firmware (the whole of mcpscope/esp/main/main.c) on the PC.
// Types and declarations only; behaviour is in ../sim.c (model of ESP32-C5 pins, time, FreeRTOS tasks, timers, drivers).
// The behaviour of functions that change pins follows the IDF 5.5.6 sources (references are in sim.c at each function).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

// ---------- sdkconfig (values of the c5 build: sdkconfig.c5) ----------
#define CONFIG_IDF_TARGET_ESP32C5 1
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE 1
#define CONFIG_FREERTOS_UNICORE 1
#define CONFIG_ESP_TIMER_IN_IRAM 1
#define CONFIG_IDF_TARGET "esp32c5"

// ---------- general ----------
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_HTTPD_RESULT_TRUNC 0xb004   // esp_http_server.h: ESP_ERR_HTTPD_BASE 0xb000 + 4
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_NVS_NO_FREE_PAGES 0x110d
#define ESP_ERR_NVS_NEW_VERSION_FOUND 0x1110
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NVS_NOT_INITIALIZED 0x1101
#ifndef BIT
#define BIT(n) (1UL << (n))
#endif
#define BIT64(n) (1ULL << (n))
#define IRAM_ATTR
#define DRAM_ATTR
#define FORCE_INLINE_ATTR static inline
#define RTC_NOINIT_ATTR __attribute__((section("simrtcnoinit")))
const char *esp_err_to_name(esp_err_t e);
void sim_error_check_failed(esp_err_t e, const char *file, int line, const char *expr);
#define ESP_ERROR_CHECK(x) do { esp_err_t _e = (x); if (_e != ESP_OK) sim_error_check_failed(_e, __FILE__, __LINE__, #x); } while (0)
#define ESP_RETURN_ON_ERROR(x, tag, msg) do { esp_err_t _e = (x); if (_e != ESP_OK) return _e; } while (0)
size_t strlcpy(char *dst, const char *src, size_t n);

// ---------- IDF startup functions (esp_private/startup_internal.h): the model calls them in the startup window ----------
typedef esp_err_t (*sim_init_fn_t)(void);
#define ESP_SYSTEM_INIT_FN(f, stage_, c, priority, ...) \
    static esp_err_t __esp_system_init_fn_##f(void); \
    __attribute__((used, section("siminit"))) sim_init_fn_t sim_init_fn_##f = __esp_system_init_fn_##f; \
    static esp_err_t __esp_system_init_fn_##f(void)

// ---------- log ----------
typedef enum { ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO, ESP_LOG_DEBUG, ESP_LOG_VERBOSE } esp_log_level_t;
typedef int (*vprintf_like_t)(const char *, va_list);
void sim_log(int lvl, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#define ESP_LOGE(tag, ...) sim_log(1, tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) sim_log(2, tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) sim_log(3, tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) do {} while (0)
#define ESP_EARLY_LOGI(tag, ...) sim_log(3, tag, __VA_ARGS__)
vprintf_like_t esp_log_set_vprintf(vprintf_like_t f);
void esp_log_level_set(const char *tag, esp_log_level_t l);

// ---------- registers ----------
#define SIM_REG_BASE 0x60091000u
#define GPIO_OUT_REG        (SIM_REG_BASE + 0x04)
#define GPIO_OUT_W1TS_REG   (SIM_REG_BASE + 0x08)
#define GPIO_OUT_W1TC_REG   (SIM_REG_BASE + 0x0c)
#define GPIO_ENABLE_REG     (SIM_REG_BASE + 0x34)
#define GPIO_ENABLE_W1TS_REG (SIM_REG_BASE + 0x38)
#define GPIO_ENABLE_W1TC_REG (SIM_REG_BASE + 0x3c)
#define GPIO_IN_REG         (SIM_REG_BASE + 0x64)
uint32_t sim_reg_read(uint32_t a);
void sim_reg_write(uint32_t a, uint32_t v);
#define REG_READ(a) sim_reg_read((uint32_t)(a))
#define REG_WRITE(a, v) sim_reg_write((uint32_t)(a), (uint32_t)(v))

// ---------- GPIO (driver/gpio.h, hal/gpio_ll.h, soc) ----------
typedef int gpio_num_t;
typedef enum { GPIO_MODE_DISABLE = 0, GPIO_MODE_INPUT = 1, GPIO_MODE_OUTPUT = 2, GPIO_MODE_OUTPUT_OD = 6,
               GPIO_MODE_INPUT_OUTPUT_OD = 7, GPIO_MODE_INPUT_OUTPUT = 3 } gpio_mode_t;
#define GPIO_MODE_DEF_INPUT 1
#define GPIO_MODE_DEF_OUTPUT 2
#define GPIO_MODE_DEF_OD 4
typedef enum { GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY, GPIO_PULLUP_PULLDOWN, GPIO_FLOATING } gpio_pull_mode_t;
typedef enum { GPIO_PULLUP_DISABLE = 0, GPIO_PULLUP_ENABLE = 1 } gpio_pullup_t;
typedef enum { GPIO_PULLDOWN_DISABLE = 0, GPIO_PULLDOWN_ENABLE = 1 } gpio_pulldown_t;
typedef enum { GPIO_INTR_DISABLE = 0, GPIO_INTR_POSEDGE, GPIO_INTR_NEGEDGE, GPIO_INTR_ANYEDGE, GPIO_INTR_LOW_LEVEL,
               GPIO_INTR_HIGH_LEVEL, GPIO_INTR_MAX } gpio_int_type_t;
typedef struct {
    uint64_t pin_bit_mask;
    gpio_mode_t mode;
    gpio_pullup_t pull_up_en;
    gpio_pulldown_t pull_down_en;
    gpio_int_type_t intr_type;
} gpio_config_t;
typedef void (*gpio_isr_t)(void *);
typedef struct { uint32_t sig_out; int drv; bool pu, pd, ie, oe, oe_ctrl_by_periph, oe_inv, od, slp_sel; uint32_t fun_sel; } gpio_io_config_t;
esp_err_t gpio_config(const gpio_config_t *c);
esp_err_t gpio_reset_pin(gpio_num_t p);
esp_err_t gpio_set_direction(gpio_num_t p, gpio_mode_t m);
esp_err_t gpio_set_level(gpio_num_t p, uint32_t l);
int gpio_get_level(gpio_num_t p);
esp_err_t gpio_set_pull_mode(gpio_num_t p, gpio_pull_mode_t m);
esp_err_t gpio_hold_dis(gpio_num_t p);
esp_err_t gpio_hold_en(gpio_num_t p);
esp_err_t gpio_input_enable(gpio_num_t p);
esp_err_t gpio_set_intr_type(gpio_num_t p, gpio_int_type_t t);
esp_err_t gpio_intr_enable(gpio_num_t p);
esp_err_t gpio_intr_disable(gpio_num_t p);
esp_err_t gpio_install_isr_service(int flags);
esp_err_t gpio_isr_handler_add(gpio_num_t p, gpio_isr_t fn, void *arg);
#define ESP_INTR_FLAG_IRAM (1 << 10)
#define ESP_INTR_FLAG_INTRDISABLED (1 << 11)
typedef struct { int dummy; } gpio_dev_t;
extern gpio_dev_t GPIO;
// M0-C (M0-A review, S-1): IO_MUX — an array of registers (one per pin, like io_mux_dev_t.gpio[n] on C5: FUN_WPD bit 7,
// FUN_WPU bit 8, FUN_IE bit 9; soc/esp32c5/register/soc/io_mux_struct.h:57-74). A direct firmware write to it
// (`((volatile uint32_t *)&IO_MUX)[n] |= BIT(8)`) is visible to the model: sim.c iomux_pull_in carries it into the pin state.
// A separate page at a fixed address — survives a model restart (like the registers across esp_restart).
#define SIM_IOMUX_ADDR 0x5e8000000000ULL
#define IO_MUX (*(volatile uint32_t (*)[64])SIM_IOMUX_ADDR)
void gpio_ll_set_level(gpio_dev_t *hw, uint32_t p, uint32_t l);
int gpio_ll_get_level(gpio_dev_t *hw, uint32_t p);
void gpio_ll_output_disable(gpio_dev_t *hw, uint32_t p);
void gpio_ll_matrix_out_default(gpio_dev_t *hw, uint32_t p);
void gpio_ll_pulldown_en(gpio_dev_t *hw, uint32_t p);
void gpio_ll_pullup_en(gpio_dev_t *hw, uint32_t p);
void gpio_ll_pullup_dis(gpio_dev_t *hw, uint32_t p);
void gpio_ll_get_io_config(gpio_dev_t *hw, uint32_t p, gpio_io_config_t *c);
#define SIG_GPIO_OUT_IDX 256
#define GPIO_MATRIX_CONST_ONE_INPUT 0x40
#define GPIO_MATRIX_CONST_ZERO_INPUT 0x60
void esp_rom_gpio_connect_in_signal(uint32_t gpio, uint32_t sig, bool inv);
void esp_rom_gpio_connect_out_signal(uint32_t gpio, uint32_t sig, bool out_inv, bool oen_inv);
// rtc_io
bool rtc_gpio_is_valid_gpio(gpio_num_t p);
esp_err_t rtc_gpio_deinit(gpio_num_t p);
esp_err_t rtc_gpio_hold_dis(gpio_num_t p);
esp_err_t rtc_gpio_force_hold_dis_all(void);
esp_err_t rtc_gpio_isolate(gpio_num_t p);
// SPI (peripheral): SPI2 input/output signal numbers
typedef struct { uint32_t spiclk_in, spid_in, spiq_out, spics_in; } spi_signal_conn_t;
extern const spi_signal_conn_t spi_periph_signal[3];

// ---------- time ----------
int64_t esp_timer_get_time(void);
void esp_rom_delay_us(uint32_t us);
typedef struct sim_timer *esp_timer_handle_t;
typedef void (*esp_timer_cb_t)(void *);
typedef enum { ESP_TIMER_TASK } esp_timer_dispatch_t;
typedef struct {
    esp_timer_cb_t callback;
    void *arg;
    esp_timer_dispatch_t dispatch_method;
    const char *name;
    bool skip_unhandled_events;
} esp_timer_create_args_t;
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *h);
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t h, uint64_t us);
esp_err_t esp_timer_stop(esp_timer_handle_t h);
uint32_t esp_log_timestamp(void);

// ---------- FreeRTOS ----------
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define tskIDLE_PRIORITY 0
#define tskNO_AFFINITY 0x7fffffff
typedef struct sim_task *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
typedef struct sim_obj *QueueHandle_t;
typedef QueueHandle_t SemaphoreHandle_t;
typedef struct { int dummy[4]; } StaticSemaphore_t;
typedef struct { int owner; int count; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0, 0}
void sim_crit_enter(void);
void sim_crit_exit(void);
#define portENTER_CRITICAL(m) ((void)(m), sim_crit_enter())
#define portEXIT_CRITICAL(m) ((void)(m), sim_crit_exit())
#define portENTER_CRITICAL_SAFE(m) ((void)(m), sim_crit_enter())
#define portEXIT_CRITICAL_SAFE(m) ((void)(m), sim_crit_exit())
#define taskENTER_CRITICAL(m) portENTER_CRITICAL(m)
#define taskEXIT_CRITICAL(m) portEXIT_CRITICAL(m)
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *h);
void vTaskDelete(TaskHandle_t h);
void vTaskDelay(TickType_t t);
void sim_yield(void);
#define taskYIELD() sim_yield()
void vTaskSuspendAll(void);
BaseType_t xTaskResumeAll(void);
char *pcTaskGetName(TaskHandle_t h);
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
QueueHandle_t xQueueCreate(UBaseType_t n, UBaseType_t sz);
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t t);
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t t);
BaseType_t xQueueReset(QueueHandle_t q);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q);
esp_err_t esp_task_wdt_add(TaskHandle_t h);
esp_err_t esp_task_wdt_reset(void);

// ---------- system ----------
typedef enum { ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT,
               ESP_RST_WDT, ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT, ESP_RST_SDIO, ESP_RST_USB, ESP_RST_JTAG, ESP_RST_EFUSE,
               ESP_RST_PWR_GLITCH, ESP_RST_CPU_LOCKUP } esp_reset_reason_t;
esp_reset_reason_t esp_reset_reason(void);
void esp_restart(void) __attribute__((noreturn));
typedef void (*shutdown_handler_t)(void);
esp_err_t esp_register_shutdown_handler(shutdown_handler_t h);
uint32_t esp_get_free_heap_size(void);
uint32_t esp_get_minimum_free_heap_size(void);
typedef enum { ESP_MAC_WIFI_STA, ESP_MAC_WIFI_SOFTAP } esp_mac_type_t;
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t t);
// panic (esp_private/panic_internal.h)
typedef enum { PANIC_EXCEPTION_DEBUG, PANIC_EXCEPTION_IWDT, PANIC_EXCEPTION_TWDT, PANIC_EXCEPTION_ABORT,
               PANIC_EXCEPTION_FAULT, PANIC_EXCEPTION_CACHE_ERR } panic_exception_t;
typedef struct { int core; panic_exception_t exception; const char *reason; const char *description; void *details;
                 const void *state; void *addr; void *frame; bool pseudo_excause; } panic_info_t;
// sleep
typedef enum { ESP_EXT1_WAKEUP_ANY_LOW = 0, ESP_EXT1_WAKEUP_ANY_HIGH = 1 } esp_sleep_ext1_wakeup_mode_t;
esp_err_t esp_sleep_enable_ext1_wakeup_io(uint64_t mask, esp_sleep_ext1_wakeup_mode_t m);
void esp_deep_sleep_start(void) __attribute__((noreturn));
// memory
#define MALLOC_CAP_DMA (1 << 3)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_DEFAULT (1 << 12)
#define MALLOC_CAP_8BIT (1 << 2)
void *heap_caps_malloc(size_t n, uint32_t caps);
void *heap_caps_calloc(size_t n, size_t sz, uint32_t caps);
void *heap_caps_aligned_alloc(size_t al, size_t n, uint32_t caps);
void heap_caps_free(void *p);
size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_minimum_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len);

// ---------- app, update, flash ----------
#define ESP_APP_DESC_MAGIC_WORD 0xABCD5432
typedef struct {
    uint32_t magic_word, secure_version, reserv1[2];
    char version[32], project_name[32], time[16], date[16], idf_ver[32];
    uint8_t app_elf_sha256[32];
    uint16_t min_efuse_blk_rev_full, max_efuse_blk_rev_full;
    uint8_t mmu_page_size, reserv3[3];
    uint32_t reserv2[18];
} esp_app_desc_t;
const esp_app_desc_t *esp_app_get_description(void);
typedef struct { uint8_t magic, segment_count, spi_mode, spi_speed_size, entry[4], rest[16]; } esp_image_header_t;
typedef struct { uint32_t load_addr, data_len; } esp_image_segment_header_t;
typedef struct { int type, subtype; uint32_t address, size, erase_size; char label[17]; bool encrypted; } esp_partition_t;
typedef uint32_t esp_ota_handle_t;
typedef enum { ESP_OTA_IMG_NEW = 0, ESP_OTA_IMG_PENDING_VERIFY = 1, ESP_OTA_IMG_VALID = 2, ESP_OTA_IMG_INVALID = 3,
               ESP_OTA_IMG_ABORTED = 4, ESP_OTA_IMG_UNDEFINED = -1 } esp_ota_img_states_t;
const esp_partition_t *esp_ota_get_running_partition(void);
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *start);
esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *s);
#define OTA_SIZE_UNKNOWN 0xffffffff
#define OTA_WITH_SEQUENTIAL_WRITES 0xfffffffe
#define CONFIG_IDF_FIRMWARE_CHIP_ID 0x0017
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t sz, esp_ota_handle_t *h);
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *d, size_t n);
esp_err_t esp_ota_end(esp_ota_handle_t h);
esp_err_t esp_ota_abort(esp_ota_handle_t h);
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p);
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void);
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void);
// M0-B (upd_esp.c): partitions and image parsing
typedef struct { uint32_t offset, size; } esp_partition_pos_t;
typedef struct { uint32_t start_addr; esp_image_header_t image; uint32_t image_len; } esp_image_metadata_t;
esp_err_t esp_image_get_metadata(const esp_partition_pos_t *part, esp_image_metadata_t *md);
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t n);
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t n);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t h);
esp_err_t esp_core_dump_image_get(size_t *addr, size_t *size);
esp_err_t esp_core_dump_image_erase(void);
typedef struct esp_flash_s esp_flash_t;
extern esp_flash_t *esp_flash_default_chip;
esp_err_t esp_flash_read(esp_flash_t *c, void *buf, uint32_t addr, uint32_t len);
// nvs
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h);
void nvs_close(nvs_handle_t h);
esp_err_t nvs_commit(nvs_handle_t h);
esp_err_t nvs_erase_all(nvs_handle_t h);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k);
esp_err_t nvs_get_i32(nvs_handle_t h, const char *k, int32_t *v);
esp_err_t nvs_set_i32(nvs_handle_t h, const char *k, int32_t v);
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v);
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v);
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *len);
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v);

// ---------- sensor, PWM ----------
typedef struct sim_tsens *temperature_sensor_handle_t;
typedef struct { int range_min, range_max; int clk_src; } temperature_sensor_config_t;
#define TEMPERATURE_SENSOR_CONFIG_DEFAULT(a, b) {.range_min = (a), .range_max = (b)}
esp_err_t temperature_sensor_install(const temperature_sensor_config_t *c, temperature_sensor_handle_t *h);
esp_err_t temperature_sensor_enable(temperature_sensor_handle_t h);
esp_err_t temperature_sensor_get_celsius(temperature_sensor_handle_t h, float *t);
typedef enum { LEDC_LOW_SPEED_MODE } ledc_mode_t;
typedef enum { LEDC_TIMER_0 } ledc_timer_t;
typedef enum { LEDC_CHANNEL_0 } ledc_channel_t;
typedef enum { LEDC_TIMER_10_BIT = 10 } ledc_timer_bit_t;
typedef enum { LEDC_AUTO_CLK = 0 } ledc_clk_cfg_t;
typedef struct { ledc_mode_t speed_mode; ledc_timer_t timer_num; ledc_timer_bit_t duty_resolution; uint32_t freq_hz;
                 ledc_clk_cfg_t clk_cfg; } ledc_timer_config_t;
typedef struct { int gpio_num; ledc_mode_t speed_mode; ledc_channel_t channel; int intr_type; ledc_timer_t timer_sel;
                 uint32_t duty; int hpoint; } ledc_channel_config_t;
esp_err_t ledc_timer_config(const ledc_timer_config_t *c);
esp_err_t ledc_channel_config(const ledc_channel_config_t *c);
esp_err_t ledc_stop(ledc_mode_t m, ledc_channel_t ch, uint32_t idle);

// ---------- SPI slave ----------
typedef enum { SPI1_HOST = 0, SPI2_HOST = 1 } spi_host_device_t;
#define SPI_DMA_CH_AUTO 3
#define SPICOMMON_BUSFLAG_GPIO_PINS (1 << 4)
typedef struct { int mosi_io_num, miso_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num; int max_transfer_sz; uint32_t flags; } spi_bus_config_t;
typedef struct { size_t length; size_t trans_len; const void *tx_buffer; void *rx_buffer; void *user; } spi_slave_transaction_t;
typedef void (*slave_transaction_cb_t)(spi_slave_transaction_t *trans);   // driver/spi_slave.h:28
typedef struct { int spics_io_num; uint32_t flags; int queue_size; uint8_t mode; slave_transaction_cb_t post_setup_cb, post_trans_cb; } spi_slave_interface_config_t;
esp_err_t spi_slave_initialize(spi_host_device_t h, const spi_bus_config_t *b, const spi_slave_interface_config_t *s, int dma);
esp_err_t spi_slave_free(spi_host_device_t h);
esp_err_t spi_slave_queue_trans(spi_host_device_t h, const spi_slave_transaction_t *t, TickType_t w);
esp_err_t spi_slave_get_trans_result(spi_host_device_t h, spi_slave_transaction_t **t, TickType_t w);
esp_err_t spi_slave_queue_reset(spi_host_device_t h);

// ---------- HTTP ----------
typedef void *httpd_handle_t;
typedef enum { HTTP_GET = 1, HTTP_POST = 3 } httpd_method_t;
typedef struct httpd_req {
    httpd_handle_t handle;
    int method;
    const char *uri;
    size_t content_len;
    void *aux;
    void *user_ctx;
} httpd_req_t;
typedef struct { const char *uri; int method; esp_err_t (*handler)(httpd_req_t *r); void *user_ctx; } httpd_uri_t;
typedef struct { unsigned task_priority; size_t stack_size; uint16_t server_port, max_uri_handlers, max_open_sockets;
                 uint16_t recv_wait_timeout, send_wait_timeout; bool lru_purge_enable; } httpd_config_t;
#define HTTPD_DEFAULT_CONFIG() {.task_priority = 5, .stack_size = 4096, .server_port = 80, .max_uri_handlers = 8, \
                                .max_open_sockets = 7, .recv_wait_timeout = 5, .send_wait_timeout = 5}
#define HTTPD_RESP_USE_STRLEN -1
#define HTTPD_SOCK_ERR_TIMEOUT -3
esp_err_t httpd_start(httpd_handle_t *h, const httpd_config_t *c);
esp_err_t httpd_register_uri_handler(httpd_handle_t h, const httpd_uri_t *u);
esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t n);
esp_err_t httpd_query_key_value(const char *q, const char *k, char *v, size_t n);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *f, char *v, size_t n);
int httpd_req_recv(httpd_req_t *r, char *buf, size_t n);
int httpd_req_to_sockfd(httpd_req_t *r);
esp_err_t httpd_sess_trigger_close(httpd_handle_t h, int fd);
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *s);
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *t);
esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *f, const char *v);
esp_err_t httpd_resp_send(httpd_req_t *r, const char *b, ssize_t n);
esp_err_t httpd_resp_send_chunk(httpd_req_t *r, const char *b, ssize_t n);
esp_err_t httpd_resp_send_err(httpd_req_t *r, int code, const char *m);
#define httpd_resp_sendstr(r, s) httpd_resp_send((r), (s), (s) ? HTTPD_RESP_USE_STRLEN : 0)
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
#define HTTPD_400_BAD_REQUEST 400
#define HTTPD_404_NOT_FOUND 404

// ---------- events, network, Wi-Fi (stubs: network behaviour does not touch the lines) ----------
typedef const char *esp_event_base_t;
typedef void (*esp_event_handler_t)(void *arg, esp_event_base_t b, int32_t id, void *data);
extern esp_event_base_t WIFI_EVENT, IP_EVENT;
#define ESP_EVENT_ANY_ID -1
esp_err_t esp_event_loop_create_default(void);
esp_err_t esp_event_handler_register(esp_event_base_t b, int32_t id, esp_event_handler_t h, void *arg);
typedef struct esp_netif_obj esp_netif_t;
typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip, netmask, gw; } esp_netif_ip_info_t;
esp_err_t esp_netif_init(void);
esp_netif_t *esp_netif_create_default_wifi_sta(void);
esp_netif_t *esp_netif_create_default_wifi_ap(void);
esp_err_t esp_netif_get_ip_info(esp_netif_t *n, esp_netif_ip_info_t *i);
esp_err_t esp_netif_set_hostname(esp_netif_t *n, const char *h);
#define IPSTR "%d.%d.%d.%d"
#define IP2STR(a) 0, 0, 0, 0
char *esp_ip4addr_ntoa(const esp_ip4_addr_t *a, char *buf, int n);
uint32_t ipaddr_addr(const char *s);
typedef struct { esp_netif_ip_info_t ip_info; } ip_event_got_ip_t;
enum { IP_EVENT_STA_GOT_IP = 0 };
enum { WIFI_EVENT_SCAN_DONE = 1, WIFI_EVENT_STA_START = 2, WIFI_EVENT_STA_CONNECTED = 4, WIFI_EVENT_STA_DISCONNECTED = 5, WIFI_EVENT_AP_STACONNECTED = 14,
       WIFI_EVENT_AP_STADISCONNECTED = 15 };
typedef struct { uint8_t ssid[32]; uint8_t ssid_len; uint8_t bssid[6]; uint8_t reason; int8_t rssi; } wifi_event_sta_disconnected_t;
typedef enum { WIFI_MODE_NULL, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA } wifi_mode_t;
typedef enum { WIFI_IF_STA, WIFI_IF_AP } wifi_interface_t;
typedef enum { WIFI_AUTH_OPEN = 0, WIFI_AUTH_WPA2_PSK = 3, WIFI_AUTH_WPA3_PSK = 6, WIFI_AUTH_WPA2_WPA3_PSK = 7 } wifi_auth_mode_t;   // esp_wifi_types_generic.h
typedef enum { WPA3_SAE_PWE_UNSPECIFIED, WPA3_SAE_PWE_HUNT_AND_PECK, WPA3_SAE_PWE_HASH_TO_ELEMENT, WPA3_SAE_PWE_BOTH } wifi_sae_pwe_method_t;
typedef enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM } wifi_ps_type_t;
typedef enum { WIFI_STORAGE_FLASH, WIFI_STORAGE_RAM } wifi_storage_t;
typedef enum { WIFI_BAND_MODE_2G_ONLY = 1, WIFI_BAND_MODE_5G_ONLY = 2, WIFI_BAND_MODE_AUTO = 3 } wifi_band_mode_t;
typedef enum { WIFI_BW_HT20 = 1, WIFI_BW_HT40 = 2 } wifi_bandwidth_t;
#define WIFI_PROTOCOL_11B 1
#define WIFI_PROTOCOL_11G 2
#define WIFI_PROTOCOL_11N 4
#define WIFI_PROTOCOL_11A 32
#define WIFI_PROTOCOL_11AC 64
#define WIFI_PROTOCOL_11AX 128
typedef struct { uint16_t ghz_2g, ghz_5g; } wifi_protocols_t;
typedef struct { wifi_bandwidth_t ghz_2g, ghz_5g; } wifi_bandwidths_t;
typedef int wifi_phy_mode_t;
typedef struct { uint8_t ssid[32]; uint8_t password[64]; uint8_t ssid_len; uint8_t channel; wifi_auth_mode_t authmode;
                 uint8_t ssid_hidden, max_connection; uint16_t beacon_interval; int pmf_cfg; wifi_sae_pwe_method_t sae_pwe_h2e; } wifi_ap_config_t;
typedef struct { uint8_t ssid[32]; uint8_t password[64]; int scan_method; bool bssid_set; uint8_t bssid[6]; uint8_t channel;
                 uint16_t listen_interval; int sort_method; struct { int rssi; wifi_auth_mode_t authmode; } threshold;
                 struct { bool capable, required; } pmf_cfg; } wifi_sta_config_t;
typedef union { wifi_ap_config_t ap; wifi_sta_config_t sta; } wifi_config_t;
typedef struct { uint8_t bssid[6]; uint8_t ssid[33]; uint8_t primary; int second; int8_t rssi; wifi_auth_mode_t authmode;
                 int bandwidth; unsigned phy_11b : 1, phy_11g : 1, phy_11n : 1, phy_11a : 1, phy_11ac : 1, phy_11ax : 1; } wifi_ap_record_t;
typedef struct { struct { uint8_t mac[6]; int8_t rssi; } sta[10]; int num; } wifi_sta_list_t;
typedef enum { WIFI_SCAN_TYPE_ACTIVE = 0, WIFI_SCAN_TYPE_PASSIVE } wifi_scan_type_t;
typedef struct { struct { uint32_t min, max; } active; uint32_t passive; } wifi_scan_time_t;
typedef struct { uint8_t *ssid, *bssid; uint8_t channel; bool show_hidden; wifi_scan_type_t scan_type; wifi_scan_time_t scan_time;
                 uint8_t home_chan_dwell_time; } wifi_scan_config_t;   // esp_wifi_types_generic.h:250-262
typedef struct { uint32_t status; uint8_t number, scan_id; } wifi_event_sta_scan_done_t;
enum { WIFI_REASON_ASSOC_LEAVE = 8, WIFI_REASON_NO_AP_FOUND = 201, WIFI_REASON_HANDSHAKE_TIMEOUT = 204 };
typedef struct { int dummy; } wifi_init_config_t;
#define WIFI_INIT_CONFIG_DEFAULT() {0}
esp_err_t esp_wifi_init(const wifi_init_config_t *c);
esp_err_t esp_wifi_set_storage(wifi_storage_t s);
esp_err_t esp_wifi_set_mode(wifi_mode_t m);
esp_err_t esp_wifi_get_config(wifi_interface_t i, wifi_config_t *c);
esp_err_t esp_wifi_set_config(wifi_interface_t i, wifi_config_t *c);
esp_err_t esp_wifi_start(void);
esp_err_t esp_wifi_stop(void);
esp_err_t esp_wifi_connect(void);
esp_err_t esp_wifi_disconnect(void);
esp_err_t esp_wifi_set_ps(wifi_ps_type_t t);
esp_err_t esp_wifi_get_ps(wifi_ps_type_t *t);
esp_err_t esp_wifi_ap_get_sta_list(wifi_sta_list_t *l);
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *r);
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *c, bool block);
esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *r);
esp_err_t esp_wifi_scan_stop(void);
esp_err_t esp_wifi_clear_ap_list(void);
esp_err_t esp_wifi_set_band_mode(wifi_band_mode_t m);
esp_err_t esp_wifi_get_band_mode(wifi_band_mode_t *m);
esp_err_t esp_wifi_set_protocols(wifi_interface_t i, wifi_protocols_t *p);
esp_err_t esp_wifi_get_protocols(wifi_interface_t i, wifi_protocols_t *p);
esp_err_t esp_wifi_set_bandwidths(wifi_interface_t i, wifi_bandwidths_t *b);
esp_err_t esp_wifi_get_bandwidths(wifi_interface_t i, wifi_bandwidths_t *b);
esp_err_t esp_wifi_sta_get_negotiated_phymode(wifi_phy_mode_t *m);
int64_t esp_wifi_get_tsf_time(wifi_interface_t i);
typedef enum { ESP_WIFI_ACI_VO, ESP_WIFI_ACI_VI, ESP_WIFI_ACI_BE, ESP_WIFI_ACI_BK } esp_wifi_aci_t;
#define TEST_TX_FAIL_MAX 4
typedef struct { uint64_t tb_last_timestamp; uint32_t tb_times, tb_ack_times, tb_rx_try_times, tb_rx_ba_times, tb_rx_hit_times,
                 tx_enable, tx_try_times, tx_succ_times, tx_ack_rx, tx_ba_rx, collision, tx_complete; uint32_t pad[32]; } esp_test_tx_statistics_t;
typedef struct { uint32_t count, src, rc[8]; uint32_t pad[8]; } esp_test_tx_fail_statistics_t;
esp_err_t esp_wifi_enable_tx_statistics(esp_wifi_aci_t a, bool en);
esp_err_t esp_wifi_get_tx_statistics(esp_wifi_aci_t a, esp_test_tx_statistics_t *ts, esp_test_tx_fail_statistics_t *tf);
esp_err_t esp_wifi_clr_tx_statistics(esp_wifi_aci_t a);
void esp_test_clr_hw_statistics(void);
esp_err_t mdns_init(void);
esp_err_t mdns_hostname_set(const char *h);
#define ESP_IPADDR_TYPE_V4 0
typedef struct { union { esp_ip4_addr_t ip4; } u_addr; uint8_t type; } esp_ip_addr_t;
typedef struct mdns_ip_addr_s { esp_ip_addr_t addr; struct mdns_ip_addr_s *next; } mdns_ip_addr_t;
esp_err_t mdns_delegate_hostname_add(const char *hostname, const mdns_ip_addr_t *address_list);
esp_err_t mdns_delegate_hostname_set_address(const char *hostname, const mdns_ip_addr_t *address_list);
uint32_t esp_random(void);
esp_err_t mdns_service_add(const char *inst, const char *svc, const char *proto, uint16_t port, void *txt, size_t n);
int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen);
