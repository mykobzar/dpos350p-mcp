// Processor <-> ESP channel over the SPI0 bus shared with the NOR, a throughput-measurement experiment.
// Included from main.c. The ESP is a slave with an inverted CS: a frame runs while CS = 1, when the NOR is not selected; a frame boundary is
// a short CS = 0 pulse without clocks. CLK, MOSI, CS are inputs only for the ESP.
// MISO is shared with the NOR, and the slave driver does not release it by CS on its own, so the output is enabled only for a window: after a type 1 frame
// and no longer than SL_WINDOW_US. The window is closed by reception of the next transfer, by the timer, or by stopping the experiment.
// Outside the window the pin is an input. With RESET = 0 the channel stops; the supervisor starts it again when the device powers on.
#include <errno.h>
#include "driver/spi_slave.h"
#include "esp_private/spi_slave_internal.h"   // 0.13.5: spi_slave_queue_reset (IDF 5.5.6; private API — re-check on IDF update)
#include "esp_rom_gpio.h"
#include "esp_rom_crc.h"
#include "esp_heap_caps.h"
#include "soc/spi_periph.h"
#include "soc/gpio_sig_map.h"

#define SL_HOST      SPI2_HOST
#define SL_BUF       8192
#define SL_QMAX      8               // 0.10.2: up to 8 slave buffers (as many as memory allows), was 4
#define SL_QMIN      4
#define SL_RESERVE   2               // this many transfers are always queued in the driver for service frames; the rest is credit
#define SL_KEEP_FREE (48 * 1024)     // do not take a buffer if less internal memory than this would remain (Wi-Fi TX peak ~38 KB)
#define SL_TCP_FREE  (72 * 1024)     // 0.10.3: TCP forwarding - free this much internal memory (SND_BUF 22.5 KB + Wi-Fi TX ~38 KB)
#define SL_MIN_FREE  (16 * 1024)     // 0.10.4: below this - target buffer count -1 (not below SL_QMIN), does not grow until forwarding ends
#define SL_STAT_MAGIC 0x31535344u    // "DSS1" - reply to a type 5 frame (stream state, credit)
#define SL_TEMP_MAGIC 0x31545344u    // "DST1" - 0.13.3: temperature and fan after the "DSS1" reply (bytes 36..51)
#define SL_MAGIC     0x314c5344u        // "DSL1"
#define SL_SEED      0x1234abcdu        // pseudo-random pattern: the same generator as in patch/plugin/probe.c
#define SL_WINDOW_US 20000
// M0.2 (No. 89, No. 106; loader spec): the reply window does not open if, from the end of the request frame's transfer (driver callback
// post_trans_cb, sl_post_trans) to enabling the output, more than SL_REPLY_AGE_US has passed - the frame sat in the slave queue or
// processing took longer. The loader considers the line free 3000 + 25 ms after its own last transfer, which is no earlier than
// the end of the frame transfer: the window opens no later than 1 000 ms and lives <= 20 ms - closed no later than 1 020 ms, margin >= 2 005 ms.
// The deadline follows from the timing above.
#define SL_REPLY_AGE_US 1000000
#define SL_REPLY_MAGIC 0x31525344u      // "DSR1"
#define SL_REPLY     4096               // reply to a request: the device reads exactly this much
#define SL_P2D       8192               // PC -> device
#define SL_D2P       (256 * 1024)       // device -> PC, in PSRAM
#define SL_TCP_PORT  5350

#include <fcntl.h>

static TaskHandle_t s_sl_task;          // != NULL from xTaskCreate until the end of teardown in sl_task (the task's last write)
static volatile bool s_sl_stop;
// 0.13.6 (W-5): one lock for sl_start (together with the deferred sl_drv_free) and sl_stop. Callers: the monitor (sl_start, sleep ->
// sl_stop) and HTTP (/api/spi/start, /api/spi/stop) - different tasks. The teardown at the end of sl_task runs without the lock, but only while
// s_sl_task != NULL, and sl_start under the lock refuses immediately when s_sl_task != NULL: start, teardown and the deferred
// driver release do not overlap. sl_stop waits for the task to end while holding the lock; the task does not take it - no deadlock.
#define SL_CTL_WAIT_MS 2000
static SemaphoreHandle_t s_sl_ctl;
static StaticSemaphore_t s_sl_ctl_buf;
static uint32_t s_sl_starts, s_sl_start_dup, s_sl_ctl_timeouts;
static void sl_ctl_init(void) { s_sl_ctl = xSemaphoreCreateMutexStatic(&s_sl_ctl_buf); }
static bool sl_ctl_take(void)
{
    if (s_sl_ctl && xSemaphoreTake(s_sl_ctl, pdMS_TO_TICKS(SL_CTL_WAIT_MS)) == pdTRUE) return true;
    s_sl_ctl_timeouts++;
    return false;
}
static uint8_t *s_sl_rx[SL_QMAX], *s_sl_tx;
static spi_slave_transaction_t s_sl_t[SL_QMAX];
// M0.1-B (review of M0.1 R-1, finding No. 84): a snapshot of the RESET edge counter (lines.c s_ln_rst_edges) for each slave buffer - taken at
// the moment the driver arms a transfer into that buffer (sl_post_setup), i.e. before even one bit of a frame can arrive in the buffer.
// sl_task takes the snapshot of the received buffer into s_sl_rst0; sl_window_open enables the output only if there was not a single
// RESET edge since the buffer was armed: a pulse during the frame transfer, between the end of the transfer and the task picking up the result, during frame parsing or
// window opening - cancels the window. Cost: after a short RESET pulse without a channel stop, a frame in an already armed buffer (one)
// gets no window - the processor repeats the request after the reset.
static volatile uint32_t s_sl_t_rst[SL_QMAX];
static uint32_t s_sl_rst0;
// M0.2 (No. 89, No. 106): end-of-transfer time for each slave buffer (esp_timer us, sl_post_trans; 0 - the transfer into the buffer has not
// finished since the last arming) and the end-of-transfer time of the received frame (sl_task) - for the window deadline SL_REPLY_AGE_US.
static volatile int64_t s_sl_t_end[SL_QMAX];
static int64_t s_sl_rx_end;
static int s_sl_nbuf;                    // 0.10.3: buffers allocated now (slots without one have rx_buffer = NULL)
static volatile int s_sl_want = SL_QMAX; // target: fewer while forwarding over TCP (memory), buffers are freed / taken again
static portMUX_TYPE s_sl_mux = portMUX_INITIALIZER_UNLOCKED;
// 0.10.4: capacity in the last type-5 reply. A buffer may be freed only while the buffers left still cover it plus the
// reserve: the instrument may have that many frames under way until its next status (frames lost in 0.10.3 because buffers
// were freed first and the credit lowered later). The instrument (core 0.10.4) treats a failed status as credit 0.
static volatile int s_cap_last = SL_QMAX;
static volatile int s_sl_in_drv;         // transactions queued in the slave driver
static volatile bool s_sl_closing;
static volatile int s_sl_rel_busy;       // 0.13.5: the forwarding task is inside sl_fwd_release (may be in spi_slave_queue_trans)
static uint32_t s_sl_stops, s_sl_stop_rel_wait;   // stops of the SPI task; stops that gave up waiting for sl_fwd_release
static esp_timer_handle_t s_sl_timer;
static volatile bool s_sl_window;
static uint32_t s_sl_skip;
static uint32_t s_sl_win_flash;          // M0-A: window not opened - an ESP module flash write was in progress
// Type 4 frames (0.10.0): pattern stream for measuring the device -> ESP (-> PC) path. Data - u32 LE, +1 per word, from 0;
// no CRC computed: the pattern checks every word itself. No acknowledgements, the device sends back to back; a lost frame shows up as a jump.
static struct {
    uint32_t frames, bytes, lost_frames, lost_words, bad_words, bad_len, resets, seq_gaps, us, us_max;
    uint32_t next_word, next_seq;
    volatile uint32_t done_seq;          // seq + 1 of the last type-4 frame whose buffer is back in the driver (credit)
    uint32_t held, overruns, stats, cuts;
    int64_t first_us, last_us;
} s_p4;

// Returns true: hold the transaction for the forwarding task (do not re-queue now).
static bool sl_pattern(uint8_t *p, uint32_t seq, uint32_t len)
{
    const uint32_t *w = (const uint32_t *)(p + 16);
    uint32_t n = len / 4, first = n ? w[0] : 0;
    if (len & 3) { s_p4.bad_len++; return false; }
    if (first == 0 && seq == 0) {       // a new stream from the instrument
        if (s_p4.frames) s_p4.resets++;
        s_p4.done_seq = 0;
    } else if (s_p4.frames) {
        if (seq != s_p4.next_seq) s_p4.seq_gaps++;
        if (first != s_p4.next_word) {
            s_p4.lost_frames++;
            s_p4.lost_words += first - s_p4.next_word;
        }
    }
    bool fwd = s_fwd.on;
    if (!fwd) {                         // forwarded frames are checked by the PC, end to end
        uint32_t bad = 0;
        for (uint32_t i = 1; i < n; i++) bad += w[i] != first + i;
        s_p4.bad_words += bad;
    }
    s_p4.frames++;
    s_p4.bytes += len;
    s_p4.next_word = first + n;
    s_p4.next_seq = seq + 1;
    if (!s_p4.first_us) s_p4.first_us = esp_timer_get_time();
    s_p4.last_us = esp_timer_get_time();
    if (!fwd) return false;
    if (s_sl_in_drv < 1) {              // the instrument sent beyond its credit: keep the driver fed, drop this frame
        s_p4.overruns++;
        return false;
    }
    return true;
}

// Frames of type 6 (0.11.0): DPS2 stream blocks, each ≤ 1460 bytes = one UDP datagram, packed back to back
// (each padded to 4 bytes). Same credit/hold path as type 4; the forwarding task sends every block unchanged as one datagram.
// Here only the outer checks: magic and length of each block, block_seq continuity (resends go backwards: counted apart).
#define DPS2_MAGIC   0x32535044u         // "DPS2"
#define DPS2_HDR     32
#define DPS2_MAXPL   1428
static struct {
    uint32_t frames, blocks, bytes, bad, seq_jumps, seq_back, next_block;
    int64_t first_us, last_us;
} s_p6;

static bool sl_dps2(uint8_t *p, uint32_t seq, uint32_t len)
{
    uint32_t off = 0;
    if (seq == 0) s_p4.done_seq = 0;    // a new stream of frames
    while (off + DPS2_HDR <= len) {
        const uint8_t *b = p + 16 + off;
        uint32_t magic, bseq, pl;
        memcpy(&magic, b, 4);
        memcpy(&bseq, b + 8, 4);
        memcpy(&pl, b + 24, 4);
        if (magic != DPS2_MAGIC || pl > DPS2_MAXPL || off + DPS2_HDR + pl > len) {
            s_p6.bad++;
            break;
        }
        if (s_p6.blocks && bseq != s_p6.next_block) {
            if ((int32_t)(bseq - s_p6.next_block) > 0) s_p6.seq_jumps++;
            else s_p6.seq_back++;        // a resend
        }
        if ((int32_t)(bseq + 1 - s_p6.next_block) > 0 || !s_p6.blocks) s_p6.next_block = bseq + 1;
        s_p6.blocks++;
        s_p6.bytes += DPS2_HDR + pl;
        off += DPS2_HDR + ((pl + 3) & ~3u);
    }
    s_p6.frames++;
    if (!s_p6.first_us) s_p6.first_us = esp_timer_get_time();
    s_p6.last_us = esp_timer_get_time();
    if (!s_fwd.on) return false;
    if (s_sl_in_drv < 1) {
        s_p4.overruns++;
        return false;
    }
    return true;
}

// Slave driver callback after a transfer is armed (spi_slave_interface_config_t.post_setup_cb). IDF 5.5.6
// esp_driver_spi/src/gpspi/spi_slave.c:691-797 spi_intr: the next transfer is taken from the queue and armed in the
// SPI2 interrupt handler (at the end of the previous transfer or on spi_slave_queue_trans -> esp_intr_enable with idle hardware, :495-500), then
// spi_slave_hal_user_start and immediately post_setup_cb (:789-793) - before the first clock of a frame into this buffer. Interrupt context: code in IRAM
// (CONFIG_SPI_SLAVE_ISR_IN_IRAM=y, sdkconfig.c5), data in DRAM (s_sl_t, s_sl_t_rst, s_ln_rst_edges), no calls. Does not touch pins.
static void IRAM_ATTR sl_post_setup(spi_slave_transaction_t *t)
{
    const uint32_t i = (uint32_t)(t - s_sl_t);
    if (i < SL_QMAX) s_sl_t_rst[i] = s_ln_rst_edges;
}

// M0.2 (No. 89, No. 106): slave driver callback at end of transfer (spi_slave_interface_config_t.post_trans_cb). IDF 5.5.6
// spi_slave.c spi_intr: at end of transfer - post_trans_cb(cur_trans) (:728-730), then the result goes to ret_queue (:732-734); the same
// SPI2 interrupt as sl_post_setup: IRAM (CONFIG_SPI_SLAVE_ISR_IN_IRAM=y), esp_timer_get_time - IRAM
// (CONFIG_ESP_TIMER_IN_IRAM=y, esp_timer_impl_systimer.c:68-75). Data in DRAM. Does not touch pins.
static void IRAM_ATTR sl_post_trans(spi_slave_transaction_t *t)
{
    const uint32_t i = (uint32_t)(t - s_sl_t);
    if (i < SL_QMAX) s_sl_t_end[i] = esp_timer_get_time();
}

static void sl_queue(spi_slave_transaction_t *t)
{
    t->trans_len = 0;
    {   // M0.2: end-of-transfer time - reset for each arming (until it is queued, the interrupt does not touch this buffer)
        const uint32_t i = (uint32_t)(t - s_sl_t);
        if (i < SL_QMAX) s_sl_t_end[i] = 0;
    }
    __atomic_add_fetch(&s_sl_in_drv, 1, __ATOMIC_SEQ_CST);
    spi_slave_queue_trans(SL_HOST, t, portMAX_DELAY);
}

// A transaction comes back from use: into the driver again, or — above the target or short of memory — its buffer is freed.
static void sl_back(spi_slave_transaction_t *t)
{
    bool drop;
    taskENTER_CRITICAL(&s_sl_mux);
    drop = s_sl_nbuf > SL_QMIN && s_sl_nbuf > s_sl_want && s_sl_nbuf - 1 - SL_RESERVE >= s_cap_last;
    if (drop) s_sl_nbuf--;
    taskEXIT_CRITICAL(&s_sl_mux);
    if (!drop) {
        sl_queue(t);
        return;
    }
    int i = t - s_sl_t;
    void *buf = t->rx_buffer;
    s_sl_rx[i] = NULL;
    t->rx_buffer = NULL;
    heap_caps_free(buf);
}

// Take buffers again up to the target while memory allows; lower the target when memory runs short (SPI task only).
static void sl_grow(void)
{
    static int64_t last_cut;
    int64_t now = esp_timer_get_time();
    if (s_sl_want > SL_QMIN && now - last_cut > 200000 && heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < SL_MIN_FREE) {
        last_cut = now;                 // the buffer goes once the instrument has seen the lower credit
        s_sl_want = (s_sl_nbuf < s_sl_want ? s_sl_nbuf : s_sl_want) - 1;
        s_p4.cuts++;
        return;
    }
    if (s_sl_nbuf >= s_sl_want || heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < SL_KEEP_FREE + SL_BUF) return;
    for (int i = 0; i < SL_QMAX; i++) {
        if (s_sl_rx[i]) continue;
        if (!(s_sl_rx[i] = heap_caps_aligned_alloc(4, SL_BUF, MALLOC_CAP_DMA))) return;
        memset(&s_sl_t[i], 0, sizeof(s_sl_t[i]));
        s_sl_t[i].length = SL_BUF * 8;
        s_sl_t[i].rx_buffer = s_sl_rx[i];
        s_sl_t[i].tx_buffer = s_sl_tx;
        taskENTER_CRITICAL(&s_sl_mux);
        s_sl_nbuf++;
        taskEXIT_CRITICAL(&s_sl_mux);
        sl_queue(&s_sl_t[i]);
        return;
    }
}

static int sl_capacity(void)
{
    int n = s_sl_nbuf < s_sl_want ? s_sl_nbuf : s_sl_want;
    return n > SL_RESERVE ? n - SL_RESERVE : 1;
}

// Called by the forwarding task at its start / end (wtest.c): over TCP leave SL_TCP_FREE of internal memory to lwIP and Wi-Fi.
static void sl_set_tcp(bool tcp)
{
    if (!tcp) {
        s_sl_want = SL_QMAX;
        return;
    }
    int need = SL_TCP_FREE - (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), want = s_sl_nbuf;
    if (need > 0) want -= (need + SL_BUF - 1) / SL_BUF;
    s_sl_want = want < SL_QMIN ? SL_QMIN : want;
    ESP_LOGI(TAG, "SPI link: TCP, buffers %d → %d", s_sl_nbuf, s_sl_want);
}

// The forwarding task gives a held buffer back (sent or not). Called from wtest.c.
// 0.13.5: s_sl_rel_busy is raised before the s_sl_closing check (both seq_cst), so after sl_task sets s_sl_closing and sees
// s_sl_rel_busy == 0 no call can reach spi_slave_queue_trans (that re-enables the SPI2 interrupt) while the driver is freed.
// Rework 2: channel epoch. sl_task hands a buffer to forwarding tagged s_sl_held_ep[i] = s_sl_epoch; it can be returned to the driver
// only once and only in the same epoch. sl_start raises the epoch before s_sl_closing = false, so a buffer from the previous start
// (already queued again in the new driver) does not get queued a second time.
static volatile uint32_t s_sl_epoch = 1;
static volatile uint32_t s_sl_held_ep[SL_QMAX];   // 0 = buffer not held by forwarding
static uint32_t s_sl_stale_rel;                    // returns from a previous epoch or repeated ones - dropped

static void sl_fwd_release(spi_slave_transaction_t *t, uint32_t seq)
{
    __atomic_add_fetch(&s_sl_rel_busy, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&s_sl_closing, __ATOMIC_SEQ_CST) && s_sl_task && t >= s_sl_t && t < s_sl_t + SL_QMAX) {
        int i = t - s_sl_t;
        uint32_t ep = __atomic_load_n(&s_sl_epoch, __ATOMIC_SEQ_CST);
        if (__atomic_compare_exchange_n(&s_sl_held_ep[i], &ep, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            sl_back(t);
            s_p4.done_seq = seq + 1;
        } else {
            s_sl_stale_rel++;
        }
    }
    __atomic_sub_fetch(&s_sl_rel_busy, 1, __ATOMIC_SEQ_CST);
}

static struct {
    uint32_t frames, bytes, bad_magic, bad_crc, seq_gaps, empty, reads, windows, win_try, window_timeouts, d_frames, d_bytes, d_no_room, reqs, d_us, d_us_max;
    int64_t first_us, last_us;
    uint32_t next_seq;
} s_sl;

// TCP <-> SPI bridge rings: counters of everything transferred, one side writes, the other reads.
static uint8_t *s_p2d, *s_d2p;
static volatile uint32_t s_p2d_wr, s_p2d_rd, s_d2p_wr, s_d2p_rd, s_conn, s_d_seq;
static volatile bool s_tcp_on;

// M0.1 (No. 71): MISO is never driven by the GPIO register level, not even for an instant. Closing - like pins_release_now (main.c): first clear the
// GPIO output-enable bit (enable_w1tc; while the SPI2 signal with peripheral-controlled enable is selected, this does not change the pin), then return
// the pin from the SPI2 signal to GPIO (out_sel = GPIO, enable = the already cleared bit: the pin is released), then input via the driver.
// No step enables the output: gpio_ll_output_disable - a write to enable_w1tc, gpio_ll_matrix_out_default - a write to
// func_out_sel_cfg (hal/esp32c5 gpio_ll.h:291-294, 337-343); gpio_set_direction(INPUT) → gpio_input_enable, gpio_output_disable
// (enable_w1tc, oen_sel = 1, IO_MUX — GPIO), gpio_od_disable (esp_driver_gpio/src/gpio.c:206-219, 231-236, 315-345).
// The previous close (0.14.0) selected GPIO with a ROM function while the enable bit was set - an instant of output at the register level (0).
static void sl_window_close(void)
{
    gpio_ll_output_disable(&GPIO, PIN_MISO);
    gpio_ll_matrix_out_default(&GPIO, PIN_MISO);
    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT);
    s_sl_window = false;
    ln_cmd_clr(BIT(PIN_MISO));       // M0-A (Lin-5): after the output is disabled
}

static uint32_t s_sl_leaks;              // how many times outputs to the device were found after the window closed
static uint32_t s_sl_win_off;            // M0.1 (No. 80): window not opened - RESET = 0 at the moment of enabling the output
static uint32_t s_sl_win_edge;           // M0.1-B: window not opened - there was a RESET edge after the buffer was armed
static uint32_t s_sl_win_noisr;          // M0.1-B (B2-2): window not opened - the GPIO interrupt service was not installed
static uint32_t s_sl_win_late;           // M0.2 (No. 89, No. 106): window not opened - the request frame is older than SL_REPLY_AGE_US
static int64_t s_sl_win_age_max;         // M0.2: largest request-frame age at an opened window, us (margin against the deadline)

static void sl_timer_cb(void *arg)
{
    if (s_sl_window) {
        sl_window_close();
        s_sl.window_timeouts++;
    }
}

static void sl_window_open(void)
{
    // M0.1 (No. 79): stop the previous window's timer first. Previously the window flag was set before esp_timer_stop: the previous window's timer
    // (esp_timer task, priority 22, above the channel task) managed to close the already new window, after which the output was enabled with
    // s_sl_window = false - MISO remained an output outside the window (neither the timer nor a read closed it any more). A stopped
    // timer does not fire; single core - while this task runs, the timer handler does not execute.
    esp_timer_stop(s_sl_timer);
    if (s_sl_window) sl_window_close();               // repeated request with the window open: close the previous one, the new one gets its own 20 ms
    if (gpio_get_level(PIN_RESET) == 0) return;      // the device is powering off or resetting: do not drive the bus
    // M0-A: an ESP module flash write is in progress - no window (the 20 ms timer does not run during it; main.c flash_wr_take). The processor
    // repeats the request (no reply may come during an erase).
    portENTER_CRITICAL(&s_fl_mux);
    const bool fw = s_flash_wr > 0;
    if (!fw) s_sl_window = true;
    portEXIT_CRITICAL(&s_fl_mux);
    if (fw) {
        s_sl_win_flash++;
        return;
    }
    s_sl.win_try++;                  // M0.1-B (review B2-3): open attempts; s_sl.windows - after the check, only opened windows
    // M0.1 (No. 71): the pin is GPIO, input, output disabled (gpio_set_direction(INPUT) does not enable the output, see sl_window_close). The SPI2
    // signal is connected by ROM gpio_matrix_out (esp32c5.rom.api.ld:21): per disassembly of the C5 ROM (esp-rom-elfs 20260528,
    // esp32c5_rev100_rom.elf 0x4002663e, rev0 0x40024ca4) first a single func_out_sel_cfg write (out_sel = spiq_out, oen_sel = 0 -
    // enable from the peripheral), then GPIO_ENABLE_W1TS: from the very first write SPI2 drives the pin, the GPIO register level is never output.
    // The previous open (0.14.0) enabled the output with gpio_set_direction(OUTPUT) - an instant of output at the GPIO register level before SPI2 was connected.
    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT);
    // M0.1 (No. 80): the output is enabled under the same lock as the RESET interrupt (lines.c ln_reset_isr), reading RESET and the
    // window flag right here: the RESET = 0 interrupt has either already run (flag cleared or RESET reads 0 - output not enabled), or
    // arrives later and releases MISO itself.
    // M0.1-B (R-1): the RESET edge counter is also compared with the snapshot taken at frame reception - a short pulse that happened before this
    // lock (level already 1) cancels the window; a pulse after it is caught by the interrupt on the edge, which releases MISO.
    // M0.1-B (review B2-2): the GPIO interrupt service was not installed (lines.c ln_watch_start, s_ln_isr_err) - RESET edges are not
    // counted and the interrupt does not release MISO: the window does not open at all (safe side; counted in win_noisr, watch_ok = false).
    // M0.2 (No. 89, No. 106): request-frame age - from the end of its transfer (sl_post_trans) to this point, under the same lock
    // as enabling the output: older than SL_REPLY_AGE_US (sat in the queue or processing took too long; no end of transfer - 0) -
    // the window does not open, the loader may already consider the line free. The frame is still processed as usual.
    portENTER_CRITICAL(&s_ln_mux);
    const bool edge = s_ln_rst_edges != s_sl_rst0;
    const bool noisr = s_ln_isr_err != ESP_OK;
    const int64_t age = s_sl_rx_end > 0 ? esp_timer_get_time() - s_sl_rx_end : INT64_MAX;
    const bool late = age < 0 || age > SL_REPLY_AGE_US;
    const bool on = s_sl_window && gpio_ll_get_level(&GPIO, PIN_RESET) && !edge && !noisr && !late;
    if (on) {
        s_ln_cmd |= BIT(PIN_MISO);   // M0-A (Lin-5): before the output is enabled
        esp_rom_gpio_connect_out_signal(PIN_MISO, spi_periph_signal[SL_HOST].spiq_out, false, false);
    } else {
        s_sl_window = false;
    }
    portEXIT_CRITICAL(&s_ln_mux);
    if (!on) {
        if (noisr) s_sl_win_noisr++;
        else if (edge) s_sl_win_edge++;
        else if (late) s_sl_win_late++;
        else s_sl_win_off++;
        return;
    }
    s_sl.windows++;
    if (age > s_sl_win_age_max) s_sl_win_age_max = age;
    esp_timer_start_once(s_sl_timer, SL_WINDOW_US);
}

static bool fs_frame(uint8_t *p, uint32_t seq, uint32_t type, uint32_t len);   // fpgaspi.c (0.13.0, C4)
static void upd_cpu_seen(void);                                                // M0-B upd_esp.c: valid processor frame
static void upd_link_started(void);                                            // M0-B upd_esp.c: channel started - the "silence" count restarts
static bool upd_sl_frame(uint8_t *p, uint32_t seq, uint32_t type, uint32_t len); // M0-B upd_esp.c: frames 9, 10, 11

static bool sl_frame(uint8_t *p, uint32_t n)
{
    const uint32_t *h = (const uint32_t *)p;
    if (h[0] != SL_MAGIC) {
        s_sl.bad_magic++;
        return false;
    }
    uint32_t seq = h[1], type = h[2], len = h[3];
    if (len + 20 > n || len > SL_BUF - 20) {
        s_sl.bad_magic++;
        return false;
    }
    if (type == 4 || type == 6) { upd_cpu_seen(); ps_activity(); }   // a stream: awake now (first frame), stays awake while frames come; M0-B: the processor is responding
    if (type == 4) return sl_pattern(p, seq, len);
    if (type == 6) return sl_dps2(p, seq, len);
    uint32_t crc;
    memcpy(&crc, p + 16 + len, 4);
    if (esp_rom_crc32_le(0, p + 16, len) != crc) {
        s_sl.bad_crc++;
        return false;
    }
    upd_cpu_seen();                     // M0-B: the processor is responding (Wi-Fi exception)
    if (type == 7 || type == 8) return fs_frame(p, seq, type, len);   // C4: FPGA design from the launcher
    if (type >= 9 && type <= 11) {      // M0-B: ESP module update and settings (mcpscope/esp/FRAMES.md)
        // Frames 9-11 may write the ESP module flash (cache disabled, window timer stopped): close the previous reply's window before that.
        if (s_sl_window) { esp_timer_stop(s_sl_timer); sl_window_close(); }
        if (upd_sl_frame(p, seq, type, len)) { s_sl_skip = 1; sl_window_open(); }
        return false;
    }
    if (type == 3 && seq == s_d_seq) s_sl.seq_gaps++;   // repeated frames: the device did not see the acknowledgement or the frame was lost
    s_sl.frames++;
    s_sl.bytes += len + 20;
    if (!s_sl.first_us) s_sl.first_us = esp_timer_get_time();
    s_sl.last_us = esp_timer_get_time();
    if (type == 1) {
        // Measurement: the device reads a known pattern. The channel writes replies into this buffer, so the pattern is placed every time.
        uint32_t x = SL_SEED, *o = (uint32_t *)s_sl_tx;
        for (int i = 0; i < SL_BUF / 4; i++) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            o[i] = x;
        }
        s_sl_skip = 1;
        sl_window_open();
    } else if (type == 2 && len == 8) {
        s_sl.reqs++;
        // Device request: how much it has received and how much it reads; the reply carries bytes from the PC, room for its data, the number of its last frame.
        uint32_t ack, want, *r = (uint32_t *)s_sl_tx;
        memcpy(&ack, p + 16, 4);
        memcpy(&want, p + 20, 4);
        if ((int32_t)(ack - s_p2d_rd) > 0 && (int32_t)(s_p2d_wr - ack) >= 0) s_p2d_rd = ack;
        uint32_t base = s_p2d_rd, have = s_p2d_wr - base, room = (want > SL_REPLY ? SL_REPLY : want) - 32;
        if (have > room) have = room;
        if (have || (s_tcp_on && s_d2p_wr != s_d2p_rd)) ps_activity();   // the PC is talking (idle polls alone do not count)
        for (uint32_t i = 0; i < have; i++) s_sl_tx[28 + i] = s_p2d[(base + i) % SL_P2D];
        r[0] = SL_REPLY_MAGIC; r[1] = seq; r[2] = s_tcp_on ? s_conn : 0; r[3] = base; r[4] = have;
        r[5] = s_tcp_on ? SL_D2P - (s_d2p_wr - s_d2p_rd) : 0;
        r[6] = s_d_seq;
        uint32_t c = esp_rom_crc32_le(0, s_sl_tx + 4, 24 + have);
        memcpy(s_sl_tx + 28 + have, &c, 4);
        // 0.13.4: the tail up to byte 52 is zeros: a type 2 reply is shorter, and a "DST1" from the previous status (type 5) could remain there.
        // M0-A: up to LN_SL_END - also the "DLN1" block (lines, Lin-5) of the previous status.
        if (32 + have < LN_SL_END) memset(s_sl_tx + 32 + have, 0, LN_SL_END - (32 + have));
        s_sl_skip = 1;
        sl_window_open();
    } else if (type == 5) {
        // 0.10.2: stream state for flow control (credit). Reply is 36 bytes, the device reads 64:
        // "DSS1", seq, done_seq, capacity, frames, overruns, in_drv, fwd_on, CRC-32 of bytes 4..31.
        // 0.13.3: then (bytes 36..51, the old kernel ignores them) - "DST1", s32 chip temperature x10 degC (INT16_MIN = none),
        // u32 fan: bits 0..7 percent, 8 overheat, 9 raised by stream, 10 raise during stream allowed; CRC-32 of bytes 36..47.
        uint32_t *r = (uint32_t *)s_sl_tx;
        s_p4.stats++;
        r[0] = SL_STAT_MAGIC; r[1] = seq; r[2] = s_p4.done_seq; r[3] = s_cap_last = sl_capacity();
        r[4] = s_p4.frames; r[5] = s_p4.overruns; r[6] = s_sl_in_drv; r[7] = s_fwd.on;
        r[8] = esp_rom_crc32_le(0, s_sl_tx + 4, 28);
        r[9] = SL_TEMP_MAGIC; r[10] = (uint32_t)(int32_t)s_temp_x10;
        r[11] = (uint32_t)(s_fan_pct & 0xFF) | (s_fan_hot ? 1u << 8 : 0) | (s_fan_stream ? 1u << 9 : 0) |
                (s_fan_stream_boost ? 1u << 10 : 0);
        r[12] = esp_rom_crc32_le(0, s_sl_tx + 36, 12);
        ln_sl_status(r);                 // M0-A (Lin-5): bytes 52..79 - "DLN1", lines to the device (lines.c)
        s_sl_skip = 1;
        sl_window_open();
    } else if (type == 3 && s_tcp_on && seq != s_d_seq && SL_D2P - (s_d2p_wr - s_d2p_rd) < len) {
        s_sl.d_no_room++;
    } else if (type == 3 && s_tcp_on && seq != s_d_seq) {
        ps_activity();
        s_sl.d_frames++;
        s_sl.d_bytes += len;
        uint32_t at = s_d2p_wr % SL_D2P, first = len < SL_D2P - at ? len : SL_D2P - at;
        memcpy(s_d2p + at, p + 16, first);
        memcpy(s_d2p, p + 16 + first, len - first);
        s_d2p_wr += len;
        s_d_seq = seq;                   // a repeat of the same frame is not duplicated
    }
    return false;
}

// T8: the first line of a client on port 5350 against the admin password in force since the start (main.c s_admin_pw - the same one
// the web login uses; not read from NVS here, so a changed password works for both logins only after the restart). SET UP only;
// the comparison takes the same time for every content. "DPOSAUTH " + 63 = 72 characters.
static bool sl_auth_line_ok(const char *line, size_t n)
{
    char want[80] = "DPOSAUTH ";
    const bool have = s_auth_set;
    if (have) memcpy(want + 9, s_admin_pw, sizeof(s_admin_pw));
    const bool ok = have && auth_ct_equal(line, n, want, strlen(want));
    auth_wipe(want, sizeof(want));
    // SET UP by the stored choice "no login" (project decision 2026-12-25): no password is compared, yet the first line must still be
    // a DPOSAUTH line (with any password or none) and not a request line of a browser - setup_logic.h setup_open_line_ok.
    if (auth_open()) return setup_open_line_ok(line, n);
    return ok;
}

// One client on port 5350. First the line "DPOSAUTH password\n", then the DPOS-PC protocol stream in both directions.
static int sl_tcp_serve(int fd, int ls)
{
    char line[80];
    int n = 0, one = 1;
    struct timeval tv = {.tv_sec = 5};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    while (n < sizeof(line) - 1) {
        int r = recv(fd, line + n, 1, 0);
        if (r <= 0) return -1;
        if (line[n] == '\n') break;
        n++;
    }
    line[n] = 0;
    const bool pass_ok = sl_auth_line_ok(line, n);
    auth_wipe(line, sizeof(line));
    if (!pass_ok) {
        ESP_LOGW(TAG, "link: wrong password");
        return -1;
    }
    s_tcp_on = false;
    s_p2d_rd = s_p2d_wr = 0;
    s_d2p_rd = s_d2p_wr = 0;
    s_conn++;
    if (!s_conn) s_conn = 1;
    s_tcp_on = true;
    ps_activity();
    ESP_LOGI(TAG, "link: client connected");
    int next = -1;
    for (;;) {
        int moved = 0;
        next = accept(ls, NULL, NULL);    // a new client displaces the old one: a hung connection does not hold the port
        if (next >= 0) break;
        uint32_t room = SL_P2D - (s_p2d_wr - s_p2d_rd), at = s_p2d_wr % SL_P2D;
        if (room) {
            int r = recv(fd, s_p2d + at, room < SL_P2D - at ? room : SL_P2D - at, MSG_DONTWAIT);
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) break;
            if (r > 0) { s_p2d_wr += r; moved = 1; ps_activity(); }
        }
        uint32_t have = s_d2p_wr - s_d2p_rd;
        at = s_d2p_rd % SL_D2P;
        if (have) {
            uint32_t k = have < SL_D2P - at ? have : SL_D2P - at;
            if (k > 2880) k = 2880;           // two segments per call, as in the iperf example
            int r = send(fd, s_d2p + at, k, MSG_DONTWAIT);
            if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) break;
            if (r > 0) { s_d2p_rd += r; moved = 1; ps_activity(); }
        }
        if (!moved) vTaskDelay(1);
    }
    s_tcp_on = false;
    ESP_LOGI(TAG, "link: client disconnected");
    return next;
}

static void sl_tcp_task(void *arg)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(SL_TCP_PORT)};
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    bind(ls, (struct sockaddr *)&a, sizeof(a));
    listen(ls, 2);
    fcntl(ls, F_SETFL, fcntl(ls, F_GETFL, 0) | O_NONBLOCK);
    for (int fd = -1;;) {
        if (fd < 0) fd = accept(ls, NULL, NULL);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        int next = sl_tcp_serve(fd, ls);
        close(fd);
        fd = next;
    }
}

static volatile bool s_sl_drv_left;     // rework 1: slave driver left in place on stop (see end of sl_task)

// SPI0 bus lines to the ESP - inputs without pulls (like pins_safe, main.c); the button key and JTAG are not touched.
// Before rework 3, spi_slave_free -> spicommon_bus_free_io_cfg -> gpio_reset_pin (gpio.c:462-480) set a pull-up on MOSI/CLK;
// now the driver gets no pins (sl_start); the function is kept for the failure path and as a safeguard.
static void sl_lines_quiet(void)
{
    gpio_config_t c = {.pin_bit_mask = BIT64(PIN_CS) | BIT64(PIN_MOSI) | BIT64(PIN_CLK) | BIT64(PIN_MISO), .mode = GPIO_MODE_INPUT,
                       .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE};
    gpio_config(&c);
}

static void sl_drv_free(void)
{
    spi_slave_queue_reset(SL_HOST);
    spi_slave_free(SL_HOST);
    s_sl_drv_left = false;
}

static void sl_task(void *arg)
{
    for (int i = 0; i < SL_QMAX; i++)
        if (s_sl_rx[i]) sl_queue(&s_sl_t[i]);
    while (!s_sl_stop && gpio_get_level(PIN_RESET)) {
        spi_slave_transaction_t *t;
        sl_grow();
        if (spi_slave_get_trans_result(SL_HOST, &t, pdMS_TO_TICKS(50)) != ESP_OK) continue;
        {   // M0.1-B (R-1, No. 84): RESET edge snapshot taken when this buffer was armed (sl_post_setup) - before the frame was received
            const uint32_t i = (uint32_t)(t - s_sl_t);
            s_sl_rst0 = i < SL_QMAX ? s_sl_t_rst[i] : s_ln_rst_edges - 1;   // foreign buffer (never happens) - no window
            s_sl_rx_end = i < SL_QMAX ? s_sl_t_end[i] : 0;                  // M0.2: end of this frame's transfer (0 - no window)
        }
        __atomic_sub_fetch(&s_sl_in_drv, 1, __ATOMIC_SEQ_CST);
        bool hold = false;
        // The length from the driver lags by one transfer (measured 2026-11-07), so the frame is recognized by its contents.
        uint32_t *w = t->rx_buffer;
        if (w[0] == SL_MAGIC) {
            int64_t t0 = esp_timer_get_time();
            uint32_t type = w[2];        // the direct UDP path writes datagram headers over w[1..3]
            hold = sl_frame(t->rx_buffer, SL_BUF);
            int32_t dt = (int32_t)(esp_timer_get_time() - t0);
            if (type == 3) {
                s_sl.d_us += dt;
                if (dt > s_sl.d_us_max) s_sl.d_us_max = dt;
            } else if (type == 4 || type == 6) {
                s_p4.us += dt;
                if (dt > s_p4.us_max) s_p4.us_max = dt;
            }
            w[0] = 0;
            if (hold) __atomic_store_n(&s_sl_held_ep[t - s_sl_t], s_sl_epoch, __ATOMIC_SEQ_CST);   // before handing over: forwarding returns it immediately
            if (hold && xQueueSend(s_fwd_q, &t, 0) == pdTRUE) {
                s_p4.held++;
                continue;                // the forwarding task re-queues it after sending
            }
            if (hold) __atomic_store_n(&s_sl_held_ep[t - s_sl_t], 0, __ATOMIC_SEQ_CST);   // not handed over: return it ourselves
            if (type == 4 || type == 6) s_p4.done_seq = w[1] + 1;   // w[1] is still the frame seq: nothing wrote over it
        } else if (s_sl_window) {
            // After a request the first transfer is a dummy, the second reads the reply.
            if (s_sl_skip) {
                s_sl_skip--;
            } else {
                s_sl.reads++;
                esp_timer_stop(s_sl_timer);
                sl_window_close();
                if (pins_driven() & (BIT(PIN_CS) | BIT(PIN_MOSI) | BIT(PIN_CLK) | BIT(PIN_MISO))) s_sl_leaks++;   // JTAG lines are not counted here
            }
        } else {
            s_sl.empty++;                // CS pulse without data, NOR accesses
        }
        sl_back(t);
    }
    __atomic_store_n(&s_sl_closing, true, __ATOMIC_SEQ_CST);   // the forwarding task stops giving buffers back
    s_fwd.on = false;
    for (int i = 0; i < 20 && s_fwd.inuse; i++) vTaskDelay(pdMS_TO_TICKS(5));
    int w = 0;
    for (; w < 100 && __atomic_load_n(&s_sl_rel_busy, __ATOMIC_SEQ_CST); w++) vTaskDelay(pdMS_TO_TICKS(10));
    bool can_free = w < 100;
    esp_timer_stop(s_sl_timer);
    if (s_sl_window) sl_window_close();
    // 0.13.5 (ESK-4 Z1). spi_slave_free() IDF 5.5.6 deletes trans_queue/ret_queue first and frees the interrupt last
    // (spi_slave.c:332-344): an SPI2 interrupt in between ran spi_intr on the freed queue (Load access fault in 0.13.4).
    // So the source is put out first, then the driver is freed:
    // 1) CS input of SPI2 to the constant "not selected" (spics_in = 1): a transfer under way ends here, with the queues
    //    still valid (spi_intr may run now — safely); no new transfer can start, so DMA stops moving data.
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, spi_periph_signal[SL_HOST].spics_in, false);
    // 2) (in sl_drv_free) spi_slave_queue_reset(): esp_intr_disable() routes the SPI2 source to the disabled line of the interrupt matrix
    //    (intr_alloc.c esp_intr_disable, source >= 0), then empties trans_queue. Only spi_slave_queue_trans() enables it again,
    //    and nobody calls it now (this task; the forwarding task is shut out above). The level of trans_done may stay set —
    //    it reaches no CPU line. Single core: spi_intr cannot be running while this task runs.
    // 3) free: the queues are deleted with the interrupt already off; esp_intr_free disables again and drops the handler.
    // Rework 1: the forwarding task did not leave sl_fwd_release within 1 s - it may be inside spi_slave_queue_trans and enable the
    // interrupt after step 2. Then the driver is not freed (it is alive, the interrupt is safe); sl_start frees it once the flag drops.
    if (can_free) sl_drv_free();
    else {
        s_sl_drv_left = true;
        s_sl_stop_rel_wait++;
        ESP_LOGE(TAG, "SPI link: forwarding did not release a buffer within 1 s, slave driver not freed");
    }
    s_sl_stops++;
    // 0.13.6 (W-5): only the channel lines (CS, MOSI, CLK, MISO - inputs without pulls), not pins_safe(): that one sets the button key (GPIO3)
    // as an input and resets JTAG. A stop on RESET = 0 runs without locks - during FPGA design loading it would release the key.
    // The key is released only by whoever pressed it: the N ms press timer, rule 5.3 at the end of loading (key_rule_check), the command
    // "release key" (frame 10 op 6, /api/button/release, ?ms=0), RESET = 0 for > 5 s (btn_off_cb), sleep, crash (M1-A).
    sl_lines_quiet();
    ESP_LOGI(TAG, "SPI link stopped, outputs to the device: 0x%x", (unsigned)pins_driven());
    __atomic_store_n(&s_sl_task, NULL, __ATOMIC_SEQ_CST);   // after teardown: only now may sl_start proceed
    vTaskDelete(NULL);
}

static esp_err_t sl_start_locked(void)
{
    if (__atomic_load_n(&s_sl_task, __ATOMIC_SEQ_CST)) { s_sl_start_dup++; return ESP_ERR_INVALID_STATE; }   // running or being torn down
    if (!gpio_get_level(PIN_RESET)) return ESP_ERR_INVALID_STATE;
    if (s_sl_drv_left) {                 // s_sl_closing is still true: no new entries into sl_fwd_release with a queue
        if (__atomic_load_n(&s_sl_rel_busy, __ATOMIC_SEQ_CST)) return ESP_ERR_INVALID_STATE;
        sl_drv_free();                   // CS is already on the "not selected" constant since the end of sl_task
        sl_lines_quiet();                // since rework 3 the driver does not hold the pins and free does not touch them; kept as a safeguard
    }
    if (!s_sl_timer) {
        const esp_timer_create_args_t a = {.callback = sl_timer_cb, .name = "sl_win"};
        ESP_RETURN_ON_ERROR(esp_timer_create(&a, &s_sl_timer), TAG, "timer");
    }
    // Receive buffers: at least SL_QMIN, more (up to SL_QMAX) while SL_KEEP_FREE of internal memory stays free.
    // Kept for good once taken. Each buffer beyond SL_RESERVE is one frame of credit for the instrument.
    if (!s_sl_nbuf) {
        for (int i = 0; i < SL_QMAX; i++) {
            if (i >= SL_QMIN && heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < SL_KEEP_FREE + SL_BUF) break;
            if (!(s_sl_rx[i] = heap_caps_aligned_alloc(4, SL_BUF, MALLOC_CAP_DMA))) break;
            s_sl_nbuf = i + 1;
        }
        if (s_sl_nbuf < SL_QMIN) return ESP_ERR_NO_MEM;
        ESP_LOGI(TAG, "SPI link: buffers %d, credit %d, free internal %u", s_sl_nbuf, s_sl_nbuf - SL_RESERVE,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    if (!s_fwd_q && !(s_fwd_q = xQueueCreate(SL_QMAX, sizeof(spi_slave_transaction_t *)))) return ESP_ERR_NO_MEM;
    xQueueReset(s_fwd_q);
    s_sl_in_drv = 0;
    __atomic_add_fetch(&s_sl_epoch, 1, __ATOMIC_SEQ_CST);   // rework 2: returns from the previous start are no longer accepted
    for (int i = 0; i < SL_QMAX; i++) s_sl_held_ep[i] = 0;
    __atomic_store_n(&s_sl_closing, false, __ATOMIC_SEQ_CST);
    if (!s_sl_tx) {
        if (!(s_sl_tx = heap_caps_aligned_alloc(4, SL_BUF, MALLOC_CAP_DMA))) return ESP_ERR_NO_MEM;
        uint32_t x = SL_SEED, *w = (uint32_t *)s_sl_tx;
        for (int i = 0; i < SL_BUF / 4; i++) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            w[i] = x;
        }
    }
    if (!s_p2d && !(s_p2d = heap_caps_malloc(SL_P2D, MALLOC_CAP_SPIRAM))) return ESP_ERR_NO_MEM;   // PSRAM since 0.10.0
    if (!s_d2p && !(s_d2p = heap_caps_malloc(SL_D2P, MALLOC_CAP_SPIRAM)) ) return ESP_ERR_NO_MEM;
    static bool tcp_up;
    if (!tcp_up && auth_state_now() == AUTH_SET_UP &&          // T8 §2.2: port 5350 is opened in SET UP only
        xTaskCreate(sl_tcp_task, "dpostcp", 4096, NULL, 4, NULL) == pdPASS) tcp_up = true;
    // Rework 3: the driver is given no pins at all (all -1, GPIO_PINS flag). IDF 5.5.6 then touches no pins anywhere:
    // spicommon_bus_initialize_io configures only pins >= 0 (spi_common.c:651-716), and spicommon_bus_free_io_cfg calls
    // gpio_reset_pin (pull-up, gpio.c:466-468) only for GPIO_IS_VALID_GPIO (spi_common.c:745-757) - neither in
    // spi_slave_free nor in the cleanup: of a failed spi_slave_initialize. The DUAL flag with a MOSI output (spi_common.c:603-608, 660-662)
    // now has nothing to apply to. The SPI2 inputs are routed by us through the matrix the same way IDF does for a slave without DUAL
    // (gpio_input_enable + esp_rom_gpio_connect_in_signal + FUNC_GPIO, spi_common.c:660-670, 704-714), but the output is not enabled.
    spi_bus_config_t bus = {.mosi_io_num = -1, .miso_io_num = -1, .sclk_io_num = -1, .quadwp_io_num = -1,
                            .quadhd_io_num = -1, .max_transfer_sz = SL_BUF, .flags = SPICOMMON_BUSFLAG_GPIO_PINS};
    spi_slave_interface_config_t sl = {.spics_io_num = -1, .queue_size = SL_QMAX, .mode = 0,
                                       .post_setup_cb = sl_post_setup,    // M0.1-B (No. 84): RESET edge snapshot when a buffer is armed
                                       .post_trans_cb = sl_post_trans};   // M0.2 (No. 89, No. 106): end-of-transfer time
    esp_err_t e = spi_slave_initialize(SL_HOST, &bus, &sl, SPI_DMA_CH_AUTO);
    sl_lines_quiet();                    // inputs without pulls on any outcome (gpio_config: FUNC_GPIO, input, output off)
    if (e != ESP_OK) {
        __atomic_store_n(&s_sl_closing, true, __ATOMIC_SEQ_CST);
        ESP_LOGE(TAG, "slave: %s", esp_err_to_name(e));
        return e;
    }
    esp_rom_gpio_connect_in_signal(PIN_MOSI, spi_periph_signal[SL_HOST].spid_in, false);
    esp_rom_gpio_connect_in_signal(PIN_CLK, spi_periph_signal[SL_HOST].spiclk_in, false);
    esp_rom_gpio_connect_in_signal(PIN_CS, spi_periph_signal[SL_HOST].spics_in, true);   // last; active when CS = 1
    if (pins_driven()) ESP_LOGE(TAG, "SPI link: outputs left on 0x%x", (unsigned)pins_driven());
    memset(&s_sl, 0, sizeof(s_sl));
    for (int i = 0; i < SL_QMAX; i++) {
        if (!s_sl_rx[i]) continue;
        memset(&s_sl_t[i], 0, sizeof(s_sl_t[i]));
        s_sl_t[i].length = SL_BUF * 8;
        s_sl_t[i].rx_buffer = s_sl_rx[i];
        s_sl_t[i].tx_buffer = s_sl_tx;
    }
    s_sl_stop = false;
    s_sl_starts++;
    ESP_LOGI(TAG, "SPI link started");
    // Priority 19 (0.10.0; was 5): above lwIP (18) and the PC forwarding task, below Wi-Fi (23). The slave queue is 3 transfers,
    // at 40 MHz that is ~3.4 ms of margin; if the task is delayed longer, a device frame is lost. Frame processing is short (< 1 ms).
    upd_link_started();                  // M0-B: "processor not responding" is counted only from this start (review S-1)
    if (xTaskCreate(sl_task, "spilink", 6144, NULL, 19, &s_sl_task) == pdPASS) return ESP_OK;
    // Rework 3: the task was not created - roll back the start immediately. There are no queued transfers (only sl_task queues them), the interrupt
    // is allocated with ESP_INTR_FLAG_INTRDISABLED (spi_slave.c:303) and was never enabled: freeing is safe, the channel can be started again.
    s_sl_task = NULL;
    __atomic_store_n(&s_sl_closing, true, __ATOMIC_SEQ_CST);
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, spi_periph_signal[SL_HOST].spics_in, false);
    sl_drv_free();
    sl_lines_quiet();
    ESP_LOGE(TAG, "SPI link: task not created, driver freed");
    return ESP_ERR_NO_MEM;
}

static esp_err_t sl_start(void)
{
    if (!sl_ctl_take()) return ESP_ERR_TIMEOUT;
    esp_err_t e = sl_start_locked();
    xSemaphoreGive(s_sl_ctl);
    return e;
}

// ESP_OK - no channel task; ESP_FAIL - did not finish within 1.5 s (sl_start refuses until it does); ESP_ERR_TIMEOUT - lock.
static esp_err_t sl_stop(void)
{
    if (!sl_ctl_take()) return ESP_ERR_TIMEOUT;
    s_sl_stop = true;
    for (int i = 0; i < 150 && __atomic_load_n(&s_sl_task, __ATOMIC_SEQ_CST); i++)
        vTaskDelay(pdMS_TO_TICKS(10));   // 0.13.5: teardown may wait up to ~1.1 s
    esp_err_t e = __atomic_load_n(&s_sl_task, __ATOMIC_SEQ_CST) ? ESP_FAIL : ESP_OK;
    xSemaphoreGive(s_sl_ctl);
    return e;
}

static esp_err_t h_spi_start(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    return httpd_resp_sendstr(req, esp_err_to_name(sl_start()));
}

// 0.13.6 (W-5): during FPGA design loading (and any JTAG use, s_fl_busy) - refusal 409; the flag is held for the whole stop so that
// loading does not start in the middle of it (the launcher gets FS_E_BUSY and retries).
static esp_err_t h_spi_stop(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (!fl_busy_take()) {
        s_grd_stop_busy++;
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy: FPGA load or JTAG in progress");
    }
    esp_err_t e = sl_stop();
    fl_busy_give();
    return httpd_resp_sendstr(req, esp_err_to_name(e));
}

// Device reset: the pin only pulls RESET to ground, then becomes an input again (open drain, external pull-up). The NOR is not touched.
// A way out of an app hang when the button is not available.
static esp_err_t h_reset(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    if (s_sl_window) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "window open");
    }
    // 0.13.6 (W-5): not during FPGA design loading - the flag is also held for the RESET pulse (loading will not start in the middle of it).
    if (!fl_busy_take()) {
        s_grd_reset_busy++;
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy: FPGA load or JTAG in progress");
    }
    httpd_resp_sendstr(req, "ESP_OK");
    vTaskDelay(pdMS_TO_TICKS(100));
    ln_cmd_set(BIT(PIN_RESET));      // M0-A (Lin-5): the reset pulse is a command
    gpio_set_level(PIN_RESET, 0);
    gpio_set_direction(PIN_RESET, GPIO_MODE_INPUT_OUTPUT_OD);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_direction(PIN_RESET, GPIO_MODE_INPUT);
    ln_cmd_clr(BIT(PIN_RESET));
    fl_busy_give();
    ESP_LOGW(TAG, "device reset by the RESET line");
    return ESP_OK;
}

static esp_err_t h_spi_stat(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "running", __atomic_load_n(&s_sl_task, __ATOMIC_SEQ_CST) != NULL);
    cJSON_AddNumberToObject(j, "starts", s_sl_starts);               // 0.13.6: successful starts since boot
    cJSON_AddNumberToObject(j, "start_dup", s_sl_start_dup);         // start refused: the task was running or tearing down
    cJSON_AddNumberToObject(j, "ctl_timeouts", s_sl_ctl_timeouts);   // start/stop gave up waiting 2 s for the channel lock
    cJSON *g = cJSON_AddObjectToObject(j, "fpga_guard");             // 0.13.6: paths held off while an FPGA load / JTAG user runs
    cJSON_AddBoolToObject(g, "busy", s_fl_busy);
    cJSON_AddBoolToObject(g, "restart_wait", s_restart_wait);     // a restart waits: new loads / JTAG users get busy
#ifdef PIN_BTN
    cJSON_AddBoolToObject(g, "button_held", s_btn_until_us != 0);
#endif
    cJSON_AddNumberToObject(g, "stop_busy", s_grd_stop_busy);        // /api/spi/stop answered 409
    cJSON_AddNumberToObject(g, "reset_busy", s_grd_reset_busy);      // /api/reset answered 409
    cJSON_AddNumberToObject(g, "sleep_defer", s_grd_sleep_defer);    // monitor ticks (2 s) that put sleep off
    cJSON_AddNumberToObject(g, "rollback_defer", s_grd_rollback_defer);
    cJSON_AddNumberToObject(g, "restart_defer", s_grd_restart_defer);
    cJSON_AddNumberToObject(g, "load_off", s_grd_load_off);          // 0.13.7: instrument went off (RESET = 0) mid-load: key released, load aborted
    cJSON_AddNumberToObject(g, "load_off_release_us", s_grd_load_off_us);   // from the first RESET = 0 sample to the release (last case) // /api/reboot or OTA restart waited for the load
    cJSON_AddNumberToObject(g, "restore_off", s_grd_restore_off);    // 0.13.8: SRAM touched, stock not restored because RESET = 0 (no JTAG)
    cJSON_AddNumberToObject(g, "restore_unverified", s_grd_restore_unver);   // 0.13.10: 0x3C sent, Done/Edit not confirmed after 200 ms
    cJSON_AddNumberToObject(g, "flash_busy", s_grd_flash_busy);      // 0.13.9: flash-writing HTTP requests answered 409 during a load
    cJSON_AddNumberToObject(g, "load_flash", s_grd_load_flash);
    cJSON_AddNumberToObject(g, "flash_win", s_grd_flash_win);        // M0-A: flash write refused - the MISO window did not close within 50 ms
    cJSON_AddNumberToObject(g, "win_off", s_sl_win_off);             // M0.1 (No. 80): MISO window not opened - RESET = 0 when the output was to be enabled
    cJSON_AddNumberToObject(g, "win_edge", s_sl_win_edge);           // M0.1-B (R-1): MISO window not opened - RESET edge after the buffer was armed
    cJSON_AddNumberToObject(g, "win_noisr", s_sl_win_noisr);         // M0.1-B (B2-2): MISO window not opened - no GPIO interrupt service
    cJSON_AddNumberToObject(g, "win_late", s_sl_win_late);           // M0.2 (No. 89, No. 106): MISO window not opened - frame older than 1 s
    cJSON_AddNumberToObject(g, "win_age_max_us", (double)s_sl_win_age_max);   // M0.2: largest frame age at an opened window
    cJSON_AddNumberToObject(g, "win_flash", s_sl_win_flash);         // M0-A: MISO window not opened - a flash write was in progress      // 0.13.9: LOAD refused while an ESP flash write / OTA was running
    cJSON_AddNumberToObject(j, "stops", s_sl_stops);                 // 0.13.5: SPI task stops since boot
    cJSON_AddNumberToObject(j, "stop_rel_wait", s_sl_stop_rel_wait); // stops that gave up waiting for the forwarding task (1 s)
    cJSON_AddBoolToObject(j, "drv_left", s_sl_drv_left);
    cJSON_AddNumberToObject(j, "stale_rel", s_sl_stale_rel);         // buffers returned from an older start or twice (dropped)             // driver kept after such a stop; freed by the next start
    cJSON_AddNumberToObject(j, "bufs", s_sl_nbuf);              // slave receive buffers now (0.10.3: fewer while TCP forwarding)
    cJSON_AddNumberToObject(j, "bufs_want", s_sl_want);
    cJSON_AddNumberToObject(j, "cap_last", s_cap_last);         // credit in the last type-5 reply
    cJSON_AddNumberToObject(j, "mem_cuts", s_p4.cuts);          // target lowered for memory (< 16 KB free)
    cJSON_AddNumberToObject(j, "credit", sl_capacity());        // frames the instrument may have unreleased
    cJSON_AddNumberToObject(j, "in_drv", s_sl_in_drv);
    cJSON_AddNumberToObject(j, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(j, "internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddBoolToObject(j, "window", s_sl_window);
    cJSON_AddBoolToObject(j, "client", s_tcp_on);
    cJSON_AddNumberToObject(j, "frames", s_sl.frames);
    cJSON_AddNumberToObject(j, "bytes", s_sl.bytes);
    cJSON_AddNumberToObject(j, "bad_magic", s_sl.bad_magic);
    cJSON_AddNumberToObject(j, "bad_crc", s_sl.bad_crc);
    cJSON_AddNumberToObject(j, "seq_gaps", s_sl.seq_gaps);
    cJSON_AddNumberToObject(j, "empty", s_sl.empty);
    cJSON_AddNumberToObject(j, "leaks", s_sl_leaks);
    cJSON_AddNumberToObject(j, "pins_driven", pins_driven());
    cJSON_AddNumberToObject(j, "reads", s_sl.reads);
    cJSON_AddNumberToObject(j, "reqs", s_sl.reqs);
    cJSON_AddNumberToObject(j, "d_frames", s_sl.d_frames);
    cJSON_AddNumberToObject(j, "d_bytes", s_sl.d_bytes);
    cJSON_AddNumberToObject(j, "d_no_room", s_sl.d_no_room);
    cJSON_AddNumberToObject(j, "d_us", s_sl.d_us);
    cJSON_AddNumberToObject(j, "d_us_max", s_sl.d_us_max);
    cJSON_AddNumberToObject(j, "windows", s_sl.windows);
    cJSON_AddNumberToObject(j, "window_timeouts", s_sl.window_timeouts);
    cJSON_AddNumberToObject(j, "span_ms", (s_sl.last_us - s_sl.first_us) / 1000.0);
    cJSON *q = cJSON_AddObjectToObject(j, "dps2");         // frames of type 6 (0.11.0)
    cJSON_AddNumberToObject(q, "frames", s_p6.frames);
    cJSON_AddNumberToObject(q, "blocks", s_p6.blocks);
    cJSON_AddNumberToObject(q, "bytes", s_p6.bytes);
    cJSON_AddNumberToObject(q, "bad", s_p6.bad);
    cJSON_AddNumberToObject(q, "seq_jumps", s_p6.seq_jumps);
    cJSON_AddNumberToObject(q, "seq_back", s_p6.seq_back);
    cJSON_AddNumberToObject(q, "next_block", s_p6.next_block);
    double ms6 = (s_p6.last_us - s_p6.first_us) / 1000.0;
    cJSON_AddNumberToObject(q, "MBps", ms6 > 0 ? s_p6.bytes / 1048.576 / ms6 : 0);
    cJSON *p = cJSON_AddObjectToObject(j, "pattern");      // frames of type 4
    double ms = (s_p4.last_us - s_p4.first_us) / 1000.0;
    cJSON_AddNumberToObject(p, "frames", s_p4.frames);
    cJSON_AddNumberToObject(p, "bytes", s_p4.bytes);
    cJSON_AddNumberToObject(p, "span_ms", ms);
    cJSON_AddNumberToObject(p, "MBps", ms > 0 ? s_p4.bytes / 1048.576 / ms : 0);
    cJSON_AddNumberToObject(p, "lost_frames", s_p4.lost_frames);
    cJSON_AddNumberToObject(p, "lost_words", s_p4.lost_words);
    cJSON_AddNumberToObject(p, "bad_words", s_p4.bad_words);
    cJSON_AddNumberToObject(p, "seq_gaps", s_p4.seq_gaps);
    cJSON_AddNumberToObject(p, "bad_len", s_p4.bad_len);
    cJSON_AddNumberToObject(p, "resets", s_p4.resets);
    cJSON_AddNumberToObject(p, "next_word", s_p4.next_word);
    cJSON_AddNumberToObject(p, "proc_us_max", s_p4.us_max);
    cJSON_AddNumberToObject(p, "proc_us_avg", s_p4.frames ? (double)s_p4.us / s_p4.frames : 0);
    cJSON_AddNumberToObject(p, "done_seq", s_p4.done_seq);
    cJSON_AddNumberToObject(p, "held", s_p4.held);
    cJSON_AddNumberToObject(p, "overruns", s_p4.overruns);      // frames beyond credit (dropped to keep the driver fed)
    cJSON_AddNumberToObject(p, "stat_reqs", s_p4.stats);

    return send_json(req, j);
}

// POST /api/wtest/spi — zero the counters of type-4 frames (pattern stream from the instrument) before a run.
static esp_err_t h_wt_spi(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    memset(&s_p4, 0, sizeof(s_p4));
    memset(&s_p6, 0, sizeof(s_p6));
    return httpd_resp_sendstr(req, "ESP_OK");
}
