/* SPI0 master → ESP32-C5 slave, on the bus shared with the SPI NOR (dpos350p/docs/32 §3.3, §3.3a, §8.1; fw/core/spi_esp.md).
 * No calls into the stock firmware. Polling of the 64-byte FIFO; DMA (DRQ 23) is not used yet.
 *
 * NOR safety, the one rule: the NOR listens only while CS = 0. CS is under software control (TCR SS_OWNER = 1) and stays 1
 * during every transfer; a frame boundary is a short CS = 0 pulse with the controller idle (no clocks). spi_esp_xfer() refuses
 * to start unless TCR shows SS_OWNER = 1, SS_LEVEL = 1, SS_SEL = 0. Nothing here ever sends a byte with CS = 0.
 *
 * Frame format (same as patch/plugin/esplink.c ↔ dpos350p/esp/fw/main/spilink.c, unchanged):
 *   u32 "DSL1", u32 seq, u32 type, u32 len, len bytes, u32 CRC-32 (zlib) of the data; padded to a multiple of 32 bytes.
 *   type 1 probe, 2 request (u32 ack, u32 want), 3 data to the PC, 4 pattern stream (new, ESP 0.10.0: no CRC check, the
 *   ESP verifies the u32 counter itself and may forward the payload to the PC over TCP/UDP).
 * ESP reply to a request: u32 "DSR1", seq, conn, base, have, credit, last data seq, data[have], CRC-32 of bytes 4..28+have. */
#pragma once
#include "hw.h"

/* SCLK choices. The ESP32-C5 slave is specified up to 40 MHz (datasheet v1.5, TRM v1.1 §33.3); 50 MHz is out of spec. */
enum spi_esp_clk {
	SPI_ESP_KEEP = 0,       /* leave SPI0_CLK_REG and CCR as found */
	SPI_ESP_25M,            /* PLL_PERIPH0 600/3 = 200 MHz, CDR2 /8 */
	SPI_ESP_33M,            /* 200 MHz, CDR2 /6 = 33.3 MHz (the old plugin's speed) */
	SPI_ESP_37M5,           /* 600/8 = 75 MHz, CDR2 /2 */
	SPI_ESP_40M,            /* 600/15 = 40 MHz, CDR1 /1 (module clock = SCLK; check duty cycle on the scope) */
	SPI_ESP_40M_PLL1,       /* PLL_PERIPH1 set to 480 MHz (only if it was off), /6 = 80 MHz, CDR2 /2: the regular form */
	SPI_ESP_50M,            /* 200 MHz, CDR2 /4 — out of the ESP spec */
	SPI_ESP_60M,            /* 600/5 = 120 MHz, CDR2 /2 — out of the ESP spec (data under CRC, 2026-11-08 test) */
	SPI_ESP_75M,            /* 600/8 = 75 MHz, CDR1 /1 — out of the ESP spec */
	SPI_ESP_86M,            /* 600/7 = 85.7 MHz, CDR1 /1 */
	SPI_ESP_100M,           /* 600/6 = 100 MHz, CDR1 /1: the V3s SPI limit */
	SPI_ESP_CLK_N
};

#define SPI_ESP_FRAME    8192u                  /* ESP slave transaction size (SL_BUF) */
#define SPI_ESP_MAXDATA  (SPI_ESP_FRAME - 20u)  /* 8172 bytes of data in one frame */
#define SPI_ESP_MAGIC    0x314c5344u            /* "DSL1" */
#define SPI_ESP_RMAGIC   0x31525344u            /* "DSR1" */

struct spi_esp_stats {
	u32 xfers, timeouts, guard_refusals, cs_pulses;
	u32 bytes_out, bytes_in;
};
extern struct spi_esp_stats spi_esp_stats;

int spi_esp_open(enum spi_esp_clk clk);         /* take the bus (pins, clock, mode 0, CS = 1); 0 ok, <0 refused */
void spi_esp_close(void);                       /* give back the clock/CCR/TCR mode found at open (for NOR users) */
int spi_esp_set_clock(enum spi_esp_clk clk);    /* while open; 0 ok */
int spi_esp_set_clocks(enum spi_esp_clk base, enum spi_esp_clk data);   /* reads at base, write-only frames >= 1 KiB at data */
u32 spi_esp_hz(void);                           /* SCLK in Hz as configured (0 = unknown, KEEP) */
void spi_esp_cs_pulse(u32 gap_us);              /* CS = 0 for 2 us with no clocks, then gap_us for the ESP to queue */

/* One transfer with CS = 1. len: multiple of 4. out = 0: dummy (zero) bytes; in = 0: received bytes dropped (DHB). */
int spi_esp_xfer(const u32 *out, u32 *in, u32 len);

u32 spi_esp_crc32(const void *p, u32 n);
u32 spi_esp_crc32_cont(u32 crc, const void *p, u32 n);   /* continue: crc32(a||b) = cont(crc32(a), b) */        /* CRC-32/ISO-HDLC, the same as zlib, proto_crc32, esp_rom_crc32_le(0,..) */

/* Build and send one frame (CS pulse before and after). data may be 0 for len = 0. Returns 0 ok. */
int spi_esp_frame(u32 type, u32 seq, const void *data, u32 len, u32 gap_us);

/* Request/reply exchange (type 2): REQ → wait → 256 dummy bytes → read `want` bytes into reply.
 * Returns 1 = good reply (magic, seq, length, CRC checked), 0 = none; *why = failing step (1..7). */
int spi_esp_request(u32 seq, u32 ack, u32 want, u32 wait_us, u32 *reply, u32 *why);

/* Flow control (ESP 0.10.2+): type-5 status frame → reply "DSS1": seq, done_seq (seq + 1 of the last type-4 frame whose
 * buffer the ESP has back), capacity (frames it can hold), frames, overruns, in_drv, fwd_on, CRC-32 of bytes 4..31.
 * A type-4 frame with sequence number q may go only while q - done_seq < capacity. Older ESP: no reply → flow off. */
#define SPI_ESP_SMAGIC   0x31535344u            /* "DSS1" */
struct spi_esp_flow {
	u32 on, cap, done, overruns;    /* last status */
	u32 seq, polls, poll_fail, waits, wait_us, wait_status_us;
};
int spi_esp_status(struct spi_esp_flow *f, u32 gap_us);                 /* one status exchange; 1 = good reply */
/* ESP 0.13.3+: the status reply also carries "DST1": chip temperature ×10 °C (INT16_MIN = none) and the fan (bits 0..7 %,
 * 8 hot, 9 raised by a stream, 10 raise allowed), own CRC; older ESP — no such part (left as "not known"). */
#define SPI_ESP_TMAGIC   0x31545344u            /* "DST1" */
int spi_esp_temp(s32 *t_x10, u32 *fan, u32 *age_ms);   /* 1 = known (age = ms since the reply that carried it) */
int spi_esp_flow_init(struct spi_esp_flow *f, u32 gap_us);              /* 1 = the ESP gives credit (flow on) */
/* Wait until frame `next_seq` may go (asks the ESP when the known credit is used up). 1 = send, 0 = budget over. */
int spi_esp_flow_wait(struct spi_esp_flow *f, u32 next_seq, u32 gap_us, u32 budget_us);

/* Pattern stream (type 4): u32 counter words from 0, frames of `frame` data bytes, CS gap `gap_us`; with an ESP 0.10.2+
 * frames go only on credit (lossless), otherwise as fast as the bus allows. */
struct spi_esp_stream {
	u32 total;              /* bytes to send, 0 = until stopped */
	u32 frame;              /* data bytes per frame, multiple of 4, ≤ SPI_ESP_MAXDATA */
	u32 gap_us;             /* pause after the CS pulse (old link: 80 us) */
	u32 running;
	u32 next_word, seq, frames, errors;
	u64 sent;
	u32 t0_us, t1_us;
	u32 flow_checked;
	struct spi_esp_flow fl;
};
void spi_esp_stream_start(struct spi_esp_stream *s, u32 total, u32 frame, u32 gap_us);
int spi_esp_stream_step(struct spi_esp_stream *s, u32 budget_us);   /* sends frames for ≤ budget; 1 = still running */

/* One type-4 frame from memory: payload = pre[npre] words, then data[nd] words (≤ SPI_ESP_MAXDATA bytes in all); CS pulse
 * before if needed and st.dirty after (the caller pulses CS with its gap). 0 ok. Used by the buffer stream (fpga_cmds.c). */
int spi_esp_frame4(u32 seq, const u32 *pre, u32 npre, const u32 *data, u32 nd);

/* One frame whose data are memory segments of u32 words (≤ SPI_ESP_MAXDATA bytes in all), no frame CRC (0). Type 6 = DPS2
 * blocks (stream.c). CS pulse before if needed; the caller pulses after with its gap. 0 ok. */
struct spi_esp_seg { const u32 *p; u32 words; };
int spi_esp_frame_segs(u32 type, u32 seq, const struct spi_esp_seg *seg, u32 nseg);
