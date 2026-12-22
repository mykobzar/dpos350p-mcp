/* Chip level of the protocol analyzer (dpos350p/docs/27_protocol_analyzer.md §3, P4; 28 UI6), shared by the instrument (ARM) and
 * the PC tests (x86). Chip descriptions are text files (patch/chips/NAME.chip, on the disk /decoders/chips/): bus, addresses,
 * how to recognise, register model, fields as expressions. The decoded I²C transactions rebuild each device's registers;
 * the fields are computed from them. No device access here; no floating point (the instrument is built soft-float):
 * values are fixed point ×1000. */
#pragma once
#include <stdint.h>
#include "decode.h"

#define CH_MAX_CHIPS   64
#define CH_MAX_FIELDS  12
#define CH_MAX_DEV     16
#define CH_MAX_ENUM    8
#define CH_POOL        8192            /* expression code, all chips */

/* Loads one description file (text); returns the number of chips added, < 0 on a syntax error (*err_line = line). */
int ch_load(const char *text, uint32_t len, uint32_t *err_line);
void ch_clear(void);                   /* forget all descriptions and devices */
void ch_reset_devices(void);           /* forget the devices (new capture session) */
uint32_t ch_count(void);
const char *ch_name(uint32_t i);

/* Feeds the events of one record — each record once; now_ms stamps the update.
 * I²C: dec_i2c output; UART: bytes of one line (dec_uart, line_no as in the events); 1-Wire: dec_onewire output. */
void ch_feed_i2c(const struct dec_event *ev, uint32_t n, uint32_t now_ms);
void ch_feed_uart(const struct dec_event *ev, uint32_t n, uint32_t line_no, uint32_t now_ms);
void ch_feed_onewire(const struct dec_event *ev, uint32_t n, uint32_t now_ms);
void ch_feed_spi(const struct dec_event *ev, uint32_t n, uint32_t mode, uint32_t now_ms);   /* dec_spi output, its mode */
void ch_feed_tm(const struct dec_event *ev, uint32_t n, uint32_t now_ms);                    /* dec_tm1637 output */
uint32_t ch_count_bus(uint32_t bus);   /* descriptions for a bus: 0 I²C, 1 UART, 2 1-Wire, 3 SPI, 4 TM1637 */

/* What the Values tab and MCP show. */
enum { CK_FIELDS, CK_TEXT, CK_BITMAP };
#define CH_MAX_ITEMS 16
struct ch_card {
	uint8_t addr, kind, n_items, rows, cols, height;
	int chip;                          /* -1: unknown device */
	uint8_t sure;                      /* 0: by address only, 1: confirmed (ID register / typical commands) */
	uint32_t age_ms, n_tx;
	char title[32], where[12];         /* where: "0x76" (I²C), "UART CH1", "1-Wire", "SPI", "TM1637" */
	char item[CH_MAX_ITEMS][40];       /* "T 23.45 C"; CK_TEXT: the display rows */
	const uint8_t *bitmap;             /* CK_BITMAP: 128 × height, SSD1306 pages (byte = 8 rows, LSB on top) */
};
uint32_t ch_cards(struct ch_card *out, uint32_t max, uint32_t now_ms);

/* All cards as text for MCP: one line per device "where\tchip\tsure\tage_ms\ttx\titem\titem…" (bitmap as "bitmap=hex"). */
uint32_t ch_values_text(char *buf, uint32_t max, uint32_t now_ms);
