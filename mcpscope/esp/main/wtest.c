// Wi-Fi throughput test without the instrument (0.10.0). Included from main.c before spilink.c.
// The ESP is the data SOURCE, the PC is the sink. Test stream: little-endian u32 words, +1 per word, from 0.
//   TCP: the bare stream, nothing else (the PC checks every word).
//   UDP: each datagram = 12-byte header {"DPTS", u32 seq, u32 first_word_index} + counter words first_word_index + i
//        (the format of host/bench/net_rx.py). A lost datagram shows as a seq gap and an index jump.
// Source "spi": the payload comes from SPI frames of type 4 sent by the instrument (spilink.c), not from the ESP.
//   (0.10.2) The test task sends straight from the SPI DMA receive buffers (UDP datagrams of `size` bytes with the 12-byte
//   header written in place over bytes already sent, or TCP send()), no copy, no PSRAM, no per-word check (the PC checks);
//   the buffer goes back to the slave driver only after sending, the instrument waits for credit (type-5 status).
// Power save: automatic (main.c ps_activity): awake while a test runs, MIN_MODEM after PS_IDLE_S of quiet.
#include "esp_private/esp_wifi_he_private.h"

#define WT_MAGIC      0x53545044u       // "DPTS" (host/bench/net_rx.py)
#define WT_HDR        12
#define WT_TCP_MAX    16384
#define WT_UDP_MAX    1472              // one 1500-byte frame: 1500 - 20 IP - 8 UDP
#define WT_YIELD_US   20000             // give lower tasks (web, monitor with the task watchdog) a tick this often

static struct {
    volatile bool busy, stop;
    int proto;                          // 1 tcp, 2 udp
    int src;                            // 0 ESP pattern, 1 SPI frames type 4
    struct sockaddr_in to;
    uint64_t limit;                     // bytes, 0 = no limit
    uint32_t sec, size, rate_kBps, prio, retry;
    // results
    uint64_t bytes;
    uint32_t packets, enomem, eagain, yields, max_gap_us, ring_empty, last_errno;
    int64_t t0, t1;
    char err[40];
} s_wt;

// Forwarding SPI → PC (0.10.2): frames of type 4 stay in their DMA receive buffers. The SPI task hands the transaction to
// this task through s_fwd_q instead of re-queueing it; this task sends the data (UDP datagrams with in-place headers, or
// TCP send() of the payload, blocking is fine here) and only then gives the buffer back to the slave driver
// (sl_fwd_release). The instrument may have at most `capacity` frames unreleased (credit in the type-5 status reply), so
// nothing is dropped: when the air is slow the credit simply stops.
#include "freertos/queue.h"
#include "driver/spi_slave.h"
static QueueHandle_t s_fwd_q;           // spi_slave_transaction_t *, created by sl_start
static struct {
    volatile bool on;                   // the SPI task may hand frames over
    volatile bool inuse;                // this task holds a transaction right now
    int fd, proto;
    uint32_t seq, pl, waits;
    int64_t last_us;
} s_fwd = {.fd = -1};
static void sl_fwd_release(spi_slave_transaction_t *t, uint32_t seq);
static void sl_set_tcp(bool tcp);

static inline void wt_gap(int64_t *last);

// UDP: datagrams of s_fwd.pl data bytes, header written over bytes already sent. Returns false on a socket error / stop.
static bool wt_fwd_udp(uint8_t *frame, uint32_t len)
{
    uint8_t *d = frame + 16;
    uint32_t first, pl = s_fwd.pl;
    memcpy(&first, d, 4);
    for (uint32_t off = 0; off < len; off += pl) {
        uint32_t n = len - off < pl ? len - off : pl;
        uint32_t *h = (uint32_t *)(d + off - WT_HDR);
        h[0] = WT_MAGIC; h[1] = s_fwd.seq; h[2] = first + off / 4;
        while (sendto(s_fwd.fd, h, WT_HDR + n, 0, (struct sockaddr *)&s_wt.to, sizeof(s_wt.to)) < 0) {
            if (errno != ENOMEM && errno != ENOBUFS) { s_wt.last_errno = errno; return false; }
            s_wt.enomem++;              // keep the datagram: wait for a driver TX buffer, credit waits meanwhile
            if (s_wt.stop) return false;
            vTaskDelay(1);
        }
        s_wt.bytes += n;
        s_wt.packets++;
        wt_gap(&s_fwd.last_us);
        s_fwd.seq++;
    }
    return true;
}

// DPS2 blocks (frame type 6): each block goes out unchanged as one datagram (UDP) or back to back (TCP).
static bool wt_fwd_dps2(uint8_t *frame, uint32_t len)
{
    const uint8_t *d = frame + 16;
    uint32_t off = 0;
    while (off + 32 <= len) {
        uint32_t magic, pl;
        memcpy(&magic, d + off, 4);
        memcpy(&pl, d + off + 24, 4);
        if (magic != 0x32535044u || pl > 1428 || off + 32 + pl > len) break;   // checked and counted by sl_dps2
        if (s_fwd.proto == 1) {
            uint32_t k = 0;
            while (k < 32 + pl) {
                int r = send(s_fwd.fd, d + off + k, 32 + pl - k, 0);
                if (r > 0) k += r;
                else if (errno == ENOMEM || errno == ENOBUFS || errno == EAGAIN) { s_wt.enomem++; vTaskDelay(1); }
                else { s_wt.last_errno = errno; return false; }
                if (s_wt.stop) return false;
            }
        } else {
            while (sendto(s_fwd.fd, d + off, 32 + pl, 0, (struct sockaddr *)&s_wt.to, sizeof(s_wt.to)) < 0) {
                if (errno != ENOMEM && errno != ENOBUFS) { s_wt.last_errno = errno; return false; }
                s_wt.enomem++;
                if (s_wt.stop) return false;
                vTaskDelay(1);
            }
        }
        s_wt.bytes += 32 + pl;
        s_wt.packets++;
        wt_gap(&s_fwd.last_us);
        off += 32 + ((pl + 3) & ~3u);
    }
    return true;
}

// TCP: the bare counter stream, payload straight from the DMA buffer.
static bool wt_fwd_tcp(const uint8_t *frame, uint32_t len)
{
    const uint8_t *d = frame + 16;
    uint32_t off = 0;
    while (off < len) {
        int r = send(s_fwd.fd, d + off, len - off, 0);
        if (r > 0) {
            off += r;
            s_wt.bytes += r;
            s_wt.packets++;
            wt_gap(&s_fwd.last_us);
        } else if (errno == ENOMEM || errno == ENOBUFS) {
            s_wt.enomem++;
            vTaskDelay(1);
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            s_wt.eagain++;
        } else {
            s_wt.last_errno = errno;
            return false;
        }
        if (s_wt.stop) return false;
    }
    return true;
}

static inline void wt_gap(int64_t *last)
{
    int64_t now = esp_timer_get_time();
    uint32_t g = (uint32_t)(now - *last);
    if (g > s_wt.max_gap_us) s_wt.max_gap_us = g;
    *last = now;
}

static inline void wt_maybe_yield(int64_t *last_yield)
{
    int64_t now = esp_timer_get_time();
    if (now - *last_yield > WT_YIELD_US) {
        s_wt.yields++;
        vTaskDelay(1);
        *last_yield = esp_timer_get_time();
    }
}

static bool wt_done(void)
{
    if (s_wt.stop) return true;
    if (s_wt.limit && s_wt.bytes >= s_wt.limit) return true;
    if (s_wt.sec && esp_timer_get_time() - s_wt.t0 >= (int64_t)s_wt.sec * 1000000) return true;
    return false;
}

// Next piece of the ESP's own pattern into buf (n bytes, multiple of 4).
static uint32_t wt_fill(uint8_t *buf, uint32_t n, uint64_t off)
{
    uint32_t *w = (uint32_t *)buf, c = (uint32_t)(off / 4);
    for (uint32_t i = 0; i < n / 4; i++) w[i] = c++;
    return n;
}

static void wt_tcp(uint8_t *buf)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct timeval tv = {.tv_sec = 2};
    if (fd < 0) { snprintf(s_wt.err, sizeof(s_wt.err), "socket %d", errno); return; }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&s_wt.to, sizeof(s_wt.to)) < 0) {
        snprintf(s_wt.err, sizeof(s_wt.err), "connect errno %d", errno);
        close(fd);
        return;
    }
    s_wt.t0 = esp_timer_get_time();
    int64_t last = s_wt.t0, ly = s_wt.t0;
    while (!wt_done()) {
        uint32_t n = s_wt.size;
        if (s_wt.limit && s_wt.limit - s_wt.bytes < n) n = (uint32_t)(s_wt.limit - s_wt.bytes);
        n = wt_fill(buf, n, s_wt.bytes);
        uint32_t off = 0;
        while (off < n && !s_wt.stop) {
            int r = send(fd, buf + off, n - off, 0);
            if (r > 0) {
                off += r;
                s_wt.bytes += r;
                s_wt.packets++;
                wt_gap(&last);
            } else if (errno == ENOMEM || errno == ENOBUFS) {
                s_wt.enomem++;
                vTaskDelay(1);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                s_wt.eagain++;          // 2 s without room in the send buffer
            } else {
                s_wt.last_errno = errno;
                snprintf(s_wt.err, sizeof(s_wt.err), "send errno %d", errno);
                goto out;
            }
            wt_maybe_yield(&ly);
        }
    }
out:
    s_wt.t1 = esp_timer_get_time();
    shutdown(fd, SHUT_WR);
    close(fd);
}

static void wt_udp(uint8_t *buf)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { snprintf(s_wt.err, sizeof(s_wt.err), "socket %d", errno); return; }
    uint32_t *h = (uint32_t *)buf, seq = 0, pl = s_wt.size - WT_HDR;
    s_wt.t0 = esp_timer_get_time();
    int64_t last = s_wt.t0, ly = s_wt.t0;
    while (!wt_done()) {
        if (s_wt.rate_kBps) {           // pacing: bytes so far may not run ahead of rate × time
            int64_t due = s_wt.t0 + (int64_t)(s_wt.bytes * 1000 / s_wt.rate_kBps);
            int64_t now = esp_timer_get_time();
            if (due - now > 1500) { vTaskDelay(1); ly = esp_timer_get_time(); continue; }
            while (esp_timer_get_time() < due) ;
        }
        uint64_t off = s_wt.bytes;
        uint32_t n = wt_fill(buf + WT_HDR, pl, off);
        h[0] = WT_MAGIC; h[1] = seq; h[2] = (uint32_t)(off / 4);
        for (;;) {
            if (sendto(fd, buf, WT_HDR + n, 0, (struct sockaddr *)&s_wt.to, sizeof(s_wt.to)) >= 0) {
                s_wt.bytes += n;
                s_wt.packets++;
                seq++;
                wt_gap(&last);
                break;
            }
            if (errno != ENOMEM && errno != ENOBUFS) {
                s_wt.last_errno = errno;
                snprintf(s_wt.err, sizeof(s_wt.err), "sendto errno %d", errno);
                goto out;
            }
            s_wt.enomem++;              // driver TX buffers full (lwip.rst: retry after a short delay)
            vTaskDelay(1);
            ly = esp_timer_get_time();
            if (!s_wt.retry) {          // like iperf: the datagram is lost at the sender, seq and offset still advance
                s_wt.bytes += n;
                seq++;
                break;
            }
            if (s_wt.stop) goto out;
        }
        wt_maybe_yield(&ly);
    }
out:
    s_wt.t1 = esp_timer_get_time();
    close(fd);
}

// SPI → PC: receive held transactions, send, release. The end gives every held buffer back.
static void wt_spi_forward(void)
{
    int fd = socket(AF_INET, s_wt.proto == 1 ? SOCK_STREAM : SOCK_DGRAM, 0), one = 1;
    if (fd < 0) { snprintf(s_wt.err, sizeof(s_wt.err), "socket %d", errno); return; }
    if (s_wt.proto == 1) {
        struct timeval tv = {.tv_sec = 2};
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, (struct sockaddr *)&s_wt.to, sizeof(s_wt.to)) < 0) {
            snprintf(s_wt.err, sizeof(s_wt.err), "connect errno %d", errno);
            close(fd);
            return;
        }
    }
    s_fwd.fd = fd;
    s_fwd.proto = s_wt.proto;
    s_fwd.seq = 0;
    s_fwd.pl = s_wt.size - WT_HDR;
    s_wt.t0 = s_fwd.last_us = esp_timer_get_time();
    sl_set_tcp(s_wt.proto == 1);        // TCP: fewer slave buffers (memory for TCP_SND_BUF and Wi-Fi TX); UDP: full target
    s_fwd.on = s_fwd_q != NULL;
    if (!s_fwd.on) snprintf(s_wt.err, sizeof(s_wt.err), "SPI link not running");
    while (s_fwd.on && !wt_done()) {
        spi_slave_transaction_t *t;
        if (xQueueReceive(s_fwd_q, &t, pdMS_TO_TICKS(20)) != pdTRUE) continue;
        s_fwd.inuse = true;
        uint8_t *f = t->rx_buffer;
        uint32_t seq, len;
        memcpy(&seq, f + 4, 4);
        uint32_t type;
        memcpy(&len, f + 12, 4);
        memcpy(&type, f + 8, 4);
        bool ok = type == 6 ? wt_fwd_dps2(f, len) : s_wt.proto == 1 ? wt_fwd_tcp(f, len) : wt_fwd_udp(f, len);
        sl_fwd_release(t, seq);
        s_fwd.inuse = false;
        if (!ok) {
            if (!s_wt.err[0] && !s_wt.stop) snprintf(s_wt.err, sizeof(s_wt.err), "send errno %d", (int)s_wt.last_errno);
            break;
        }
    }
    s_fwd.on = false;
    s_wt.t1 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(5));       // a frame being handed over right now
    spi_slave_transaction_t *t;
    while (s_fwd_q && xQueueReceive(s_fwd_q, &t, 0) == pdTRUE) {
        uint32_t seq;
        memcpy(&seq, (uint8_t *)t->rx_buffer + 4, 4);
        sl_fwd_release(t, seq);         // not sent: the PC sees the jump
    }
    if (s_wt.proto == 1) shutdown(fd, SHUT_WR);
    close(fd);
    s_fwd.fd = -1;
    sl_set_tcp(false);                  // buffers are taken again by the SPI task while memory allows
}

static void wt_task(void *arg)
{
    uint32_t cap = s_wt.proto == 1 ? s_wt.size : WT_UDP_MAX;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) {
        snprintf(s_wt.err, sizeof(s_wt.err), "no memory");
    } else {
        ESP_LOGI(TAG, "Wi-Fi measurement: %s, source %s, chunk %u", s_wt.proto == 1 ? "TCP" : "UDP", s_wt.src ? "SPI" : "ESP",
                 (unsigned)s_wt.size);
        if (s_wt.src == 1) wt_spi_forward();
        else if (s_wt.proto == 1) wt_tcp(buf);
        else wt_udp(buf);
        free(buf);
        int ms = (int)((s_wt.t1 - s_wt.t0) / 1000);
        ESP_LOGI(TAG, "Wi-Fi measurement: %llu B in %d ms, ENOMEM %u, pause up to %u us %s", (unsigned long long)s_wt.bytes, ms,
                 (unsigned)s_wt.enomem, (unsigned)s_wt.max_gap_us, s_wt.err);
    }
    s_wt.busy = false;
    fan_update();                       // every end of a stream (stop, sec, limit, error) lowers the fan here
    vTaskDelete(NULL);
}

static int q_int(const char *q, const char *k, int def)
{
    char v[16];
    return httpd_query_key_value(q, k, v, sizeof(v)) == ESP_OK ? atoi(v) : def;
}

// POST /api/wtest/start?proto=tcp|udp&ip=A.B.C.D&port=N(5001 tcp, 5002 udp)[&src=esp|spi][&mb=M][&sec=S][&size=B][&rate=kB/s][&retry=1][&prio=P]
static esp_err_t h_wt_start(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[200] = "", v[20];
    if (s_wt.busy) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy");
    }
    httpd_req_get_url_query_str(req, q, sizeof(q));
    int proto = httpd_query_key_value(q, "proto", v, sizeof(v)) == ESP_OK && !strcmp(v, "udp") ? 2 : 1;
    int src = httpd_query_key_value(q, "src", v, sizeof(v)) == ESP_OK && !strcmp(v, "spi") ? 1 : 0;
    char ip[20] = "";
    httpd_query_key_value(q, "ip", ip, sizeof(ip));
    int port = q_int(q, "port", proto == 1 ? 5001 : 5002);   // host/bench/net_rx.py defaults
    int size = q_int(q, "size", proto == 1 ? 2880 : 1460);
    if (!ip[0] || inet_addr(ip) == INADDR_NONE || port <= 0 || port > 65535) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "need ip, port");
    }
    if (proto == 1 && (size < 256 || size > WT_TCP_MAX)) size = 2880;
    if (proto == 2 && (size < 64 || size > WT_UDP_MAX)) size = 1460;
    size &= ~3;
    memset(&s_wt, 0, sizeof(s_wt));
    s_wt.proto = proto;
    s_wt.src = src;
    s_wt.size = size;
    s_wt.limit = (uint64_t)q_int(q, "mb", src ? 0 : 100) * 1048576;
    s_wt.sec = q_int(q, "sec", 0);
    s_wt.rate_kBps = q_int(q, "rate", 0);
    s_wt.retry = q_int(q, "retry", 1);
    s_wt.prio = q_int(q, "prio", 10);                        // below the SPI task (19): SPI must not drop
    if (s_wt.prio < 1 || s_wt.prio > 17) s_wt.prio = 10;     // below lwIP (18) and Wi-Fi (23)
    s_wt.to.sin_family = AF_INET;
    s_wt.to.sin_port = htons(port);
    s_wt.to.sin_addr.s_addr = inet_addr(ip);
    s_wt.busy = true;
    ps_activity();                      // the monitor keeps it awake while s_wt.busy
    fan_update();                       // 0.12.3: stream over Wi-Fi → fan at least 75 % (main.c, fan_logic.c)
    if (xTaskCreate(wt_task, "wtest", 4096, NULL, s_wt.prio, NULL) != pdPASS) {
        s_wt.busy = false;
        fan_update();
        return httpd_resp_sendstr(req, "ESP_ERR_NO_MEM");
    }
    return httpd_resp_sendstr(req, "ESP_OK");
}

static esp_err_t h_wt_stop(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    s_wt.stop = true;
    for (int i = 0; i < 50 && s_wt.busy; i++) vTaskDelay(pdMS_TO_TICKS(20));
    return httpd_resp_sendstr(req, s_wt.busy ? "ESP_FAIL" : "ESP_OK");
}

static esp_err_t h_wt_stat(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    cJSON *j = cJSON_CreateObject();
    int64_t end = s_wt.busy ? esp_timer_get_time() : s_wt.t1;
    double ms = s_wt.t0 && end > s_wt.t0 ? (end - s_wt.t0) / 1000.0 : 0;
    cJSON_AddBoolToObject(j, "running", s_wt.busy);
    cJSON_AddStringToObject(j, "proto", s_wt.proto == 2 ? "udp" : "tcp");
    cJSON_AddStringToObject(j, "src", s_wt.src ? "spi" : "esp");
    cJSON_AddNumberToObject(j, "size", s_wt.size);
    cJSON_AddNumberToObject(j, "bytes", (double)s_wt.bytes);
    cJSON_AddNumberToObject(j, "ms", ms);
    cJSON_AddNumberToObject(j, "MBps", ms > 0 ? s_wt.bytes / 1048.576 / ms : 0);
    cJSON_AddNumberToObject(j, "packets", s_wt.packets);
    cJSON_AddNumberToObject(j, "enomem", s_wt.enomem);
    cJSON_AddNumberToObject(j, "eagain", s_wt.eagain);
    cJSON_AddNumberToObject(j, "max_gap_us", s_wt.max_gap_us);
    cJSON_AddNumberToObject(j, "yields", s_wt.yields);
    cJSON_AddNumberToObject(j, "internal_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    cJSON_AddNumberToObject(j, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(j, "internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddStringToObject(j, "error", s_wt.err);
    return send_json(req, j);
}

// ---------- Wi-Fi protocol, bandwidth, power save ----------


static const char *ps_name(wifi_ps_type_t p)
{
    return p == WIFI_PS_NONE ? "none" : p == WIFI_PS_MIN_MODEM ? "min" : "max";
}

// POST /api/wifi/mode?proto=ax|ac|n|a&bw=20|40&ps=auto|none|min|max&band=5|2|a — until reboot (ps=auto is the default).
// HT40 exists only in 11n/11an: bw=40 with proto=ax/ac is refused by the driver (esp_wifi.h, set_bandwidths attention 2).
static esp_err_t h_wifi_mode(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    char q[96] = "", v[8];
    httpd_req_get_url_query_str(req, q, sizeof(q));
    bool reconnect = false;
    esp_err_t eb = ESP_OK, ep = ESP_OK, ew = ESP_OK, es = ESP_OK;
    if (httpd_query_key_value(q, "ps", v, sizeof(v)) == ESP_OK) {
        s_ps_auto = !strcmp(v, "auto");
        s_ps = !strcmp(v, "min") ? WIFI_PS_MIN_MODEM : !strcmp(v, "max") ? WIFI_PS_MAX_MODEM : WIFI_PS_NONE;
        if (s_ps_auto) ps_activity();
        else ps_set(s_ps);
    }
    char band[4] = "", proto[4] = "", bw[4] = "";
    httpd_query_key_value(q, "band", band, sizeof(band));
    httpd_query_key_value(q, "proto", proto, sizeof(proto));
    httpd_query_key_value(q, "bw", bw, sizeof(bw));
    if (band[0] || proto[0] || bw[0]) {
        reconnect = true;
        s_ht40 = false;                 // manual choice: no automatic fallback
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
#if CONFIG_IDF_TARGET_ESP32C5
    if (band[0]) {
        s_band5 = false;                // the monitor fallback no longer applies
        eb = esp_wifi_set_band_mode(band[0] == '2' ? WIFI_BAND_MODE_2G_ONLY : band[0] == '5' ? WIFI_BAND_MODE_5G_ONLY : WIFI_BAND_MODE_AUTO);
    }
    if (proto[0]) {
        wifi_protocols_t p = {0};
        if (!strcmp(proto, "ax")) {
            p.ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AX;
            p.ghz_5g = WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11AX;
        } else if (!strcmp(proto, "ac")) {
            p.ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N;
            p.ghz_5g = WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AC;
        } else if (!strcmp(proto, "a")) {
            p.ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G;
            p.ghz_5g = WIFI_PROTOCOL_11A;
        } else {                        // n: the only mode with 40 MHz
            p.ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N;
            p.ghz_5g = WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N;
        }
        ep = esp_wifi_set_protocols(WIFI_IF_STA, &p);
    }
    if (bw[0]) {
        wifi_bandwidths_t w = {.ghz_2g = WIFI_BW_HT20, .ghz_5g = atoi(bw) == 40 ? WIFI_BW_HT40 : WIFI_BW_HT20};
        ew = esp_wifi_set_bandwidths(WIFI_IF_STA, &w);
    }
#endif
    if (reconnect) esp_wifi_connect();
    char r[160];
    snprintf(r, sizeof(r), "{\"band\":\"%s\",\"protocols\":\"%s\",\"bandwidths\":\"%s\",\"ps\":\"%s\",\"reconnect\":%s}",
             esp_err_to_name(eb), esp_err_to_name(ep), esp_err_to_name(ew), esp_err_to_name(es), reconnect ? "true" : "false");
    ESP_LOGI(TAG, "Wi-Fi: %s %s", q, r);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, r);
}

// GET /api/wifi/phy[?clear=1] — what the driver tells about the link. The TX MCS is not available through a public API;
// the negotiated PHY mode, the AP record and the TX statistics (retries, no_mem, RTT) are.
static esp_err_t h_wifi_phy(httpd_req_t *req)
{
    if (!auth_ok(req)) return ESP_OK;
    static const char *const MODES[] = {"LR", "11b", "11g", "11a", "HT20", "HT40", "HE20", "VHT20"};
    cJSON *j = cJSON_CreateObject();
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddStringToObject(j, "ssid", (char *)ap.ssid);
        cJSON_AddNumberToObject(j, "rssi", ap.rssi);
        cJSON_AddNumberToObject(j, "channel", ap.primary);
        cJSON_AddNumberToObject(j, "second", ap.second);
        cJSON_AddNumberToObject(j, "ap_bandwidth", ap.bandwidth);
        char ph[40];
        snprintf(ph, sizeof(ph), "%s%s%s%s%s%s", ap.phy_11b ? "b" : "", ap.phy_11g ? "g" : "", ap.phy_11a ? "a" : "",
                 ap.phy_11n ? "n" : "", ap.phy_11ac ? "ac" : "", ap.phy_11ax ? "ax" : "");
        cJSON_AddStringToObject(j, "ap_phy", ph);
    } else {
        cJSON_AddBoolToObject(j, "connected", false);
    }
    wifi_phy_mode_t pm;
    if (esp_wifi_sta_get_negotiated_phymode(&pm) == ESP_OK)
        cJSON_AddStringToObject(j, "phymode", pm < sizeof(MODES) / sizeof(MODES[0]) ? MODES[pm] : "?");
    wifi_protocols_t p;
    if (esp_wifi_get_protocols(WIFI_IF_STA, &p) == ESP_OK) {
        cJSON_AddNumberToObject(j, "proto_2g", p.ghz_2g);   // bits: 1 b, 2 g, 4 n, 0x10 a, 0x20 ac, 0x40 ax
        cJSON_AddNumberToObject(j, "proto_5g", p.ghz_5g);
    }
    wifi_bandwidths_t w;
    if (esp_wifi_get_bandwidths(WIFI_IF_STA, &w) == ESP_OK) {
        cJSON_AddNumberToObject(j, "bw_2g", w.ghz_2g == WIFI_BW_HT40 ? 40 : 20);
        cJSON_AddNumberToObject(j, "bw_5g", w.ghz_5g == WIFI_BW_HT40 ? 40 : 20);
    }
#if CONFIG_IDF_TARGET_ESP32C5
    wifi_band_mode_t bm;
    if (esp_wifi_get_band_mode(&bm) == ESP_OK) cJSON_AddNumberToObject(j, "band_mode", bm);   // 1 2.4, 2 5, 3 auto
#endif
    wifi_ps_type_t ps;
    if (esp_wifi_get_ps(&ps) == ESP_OK) cJSON_AddStringToObject(j, "ps", ps_name(ps));
    cJSON_AddBoolToObject(j, "ps_auto", s_ps_auto);
    cJSON_AddNumberToObject(j, "ps_switches", s_ps_switches);
    cJSON_AddNumberToObject(j, "idle_s", (esp_timer_get_time() - s_act_us) / 1e6);
    cJSON_AddNumberToObject(j, "tsf_us", (double)esp_wifi_get_tsf_time(WIFI_IF_STA));
#if CONFIG_ESP_WIFI_ENABLE_WIFI_TX_STATS
    static esp_test_tx_statistics_t ts;
    static esp_test_tx_fail_statistics_t tf[TEST_TX_FAIL_MAX];
    memset(&ts, 0, sizeof(ts));
    memset(tf, 0, sizeof(tf));
    if (esp_wifi_get_tx_statistics(ESP_WIFI_ACI_BE, &ts, tf) == ESP_OK) {
        cJSON *t = cJSON_AddObjectToObject(j, "tx_be");
        uint32_t fails = 0;
        for (int i = 1; i < TEST_TX_FAIL_MAX; i++) fails += tf[i].count;
        cJSON_AddNumberToObject(t, "enable", ts.tx_enable);
        cJSON_AddNumberToObject(t, "complete", ts.tx_complete);
        cJSON_AddNumberToObject(t, "succ", ts.tx_succ);
        cJSON_AddNumberToObject(t, "fail", fails);
        cJSON_AddNumberToObject(t, "no_mem", ts.tx_no_mem);
        cJSON_AddNumberToObject(t, "retry", ts.retry_edca);
        cJSON_AddNumberToObject(t, "rx_ack", ts.rx_ack);
        cJSON_AddNumberToObject(t, "rx_ba", ts.rx_ba);
        cJSON_AddNumberToObject(t, "ba_bitmap_avg", ts.rx_ba ? (double)ts.rx_tot_bitmap / ts.rx_ba : 0);
        cJSON_AddNumberToObject(t, "collision", ts.collision);
        cJSON_AddNumberToObject(t, "timeout", ts.timeout);
        cJSON_AddNumberToObject(t, "rtt_max_us", ts.tx_max_rtt);
        cJSON_AddNumberToObject(t, "seq_rtt_max_us", ts.tx_seq_max_rtt);
    }
    char q[24], v[4];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "clear", v, sizeof(v)) == ESP_OK &&
        v[0] == '1') {
        esp_wifi_clr_tx_statistics(ESP_WIFI_ACI_BE);
        esp_test_clr_hw_statistics();
    }
#endif
    return send_json(req, j);
}
