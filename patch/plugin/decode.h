/* Protocol decoders (dpos350p/docs/27_protocol_analyzer.md P1–P2), shared by the instrument (ARM) and the PC tests (x86).
 * No device access: input is the list of transitions of each line (sample index of every level change, the level before the
 * first one), output is a list of events in sample time. */
#pragma once
#include <stdint.h>

struct dec_line {                       /* one input line */
	const uint32_t *t;                  /* sample index of each transition, increasing */
	uint32_t n;                         /* number of transitions */
	uint8_t level0;                     /* level before t[0] (0 / 1) */
};

enum dec_kind {
	EV_UART_BYTE = 1,                   /* data = byte; flags: DF_FRAME (stop bit low) */
	EV_I2C_START, EV_I2C_RESTART, EV_I2C_STOP,
	EV_I2C_ADDR,                        /* data = 7-bit address, aux = 1 read / 0 write; flags: DF_NACK */
	EV_I2C_DATA,                        /* data = byte; flags: DF_NACK */
	EV_SPI_BYTE,                        /* data = byte, aux = frame number | bits << 24 for a short last byte (else 0) */
	EV_IR_FRAME,                        /* data = bits as received (LSB first), aux = protocol | bits << 8 | carrier kHz << 16
	                                       (0: demodulated input); flags: DF_CHECK */
	EV_IR_REPEAT,                       /* NEC repeat code; aux = protocol | carrier kHz << 16 */
	EV_OW_RESET,                        /* 1-Wire reset; aux = 1 a device answered (presence pulse) */
	EV_OW_BYTE,                         /* 1-Wire byte; data = byte, aux = number of the byte after the reset; flags: DF_CUT */
	EV_LED,                             /* WS2812 LED; data = 0xGGRRBB as sent, aux = LED number in the chain; flags: DF_CUT */
	EV_DHT,                             /* DHT11/22 reading; data = bytes 0..3 (b0 << 24 ..), aux = checksum byte; DF_CHECK */
	EV_MIDI,                            /* MIDI message; data = status | d1 << 8 | d2 << 16, aux = data bytes | running << 8
	                                       (SysEx: aux = bytes up to F7) */
	EV_DMX_BREAK,                       /* DMX512 break (start of a packet) */
	EV_DMX_SLOT,                        /* DMX512 slot; data = value, aux = slot (0 = start code, 0xffff before a break) */
	EV_MB_FRAME,                        /* Modbus RTU frame; data = addr | fn << 8 | length << 16, aux = bytes 2..5 (b2 low);
	                                       flags: DF_CHECK CRC, DF_FRAME a character had a framing / parity error */
	EV_CAN_FRAME,                       /* CAN frame; data = ID, aux = DLC | IDE << 4 | RTR << 5; flags: DF_CHECK CRC,
	                                       DF_NACK no ACK, DF_FRAME stuff / form error */
	EV_CAN_DATA,                        /* CAN data bytes 0..3 / 4..7: data = b0 << 24 | b1 << 16 | .., aux = count | part << 8 */
	EV_OOK,                             /* 433 MHz remote (EV1527 / PT2262-like PWM): data = code (MSB first), aux = bits | T µs << 8 */
	EV_PS2,                             /* PS/2 byte (device → host); flags: DF_CHECK parity, DF_FRAME start / stop */
	EV_SWD,                             /* SWD transfer; data = value, aux = request byte | ACK << 8; DF_CHECK parity, DF_NACK */
	EV_SWD_RESET,                       /* SWD line reset (≥ 50 ones) */
	EV_TM_BYTE,                         /* TM1637 byte (LSB first, already reversed); flags: DF_NACK */
};
enum { IR_NEC = 1, IR_SAMSUNG, IR_SONY, IR_RC5 };
#define DF_FRAME 1u                     /* UART: framing error */
#define DF_NACK  2u                     /* I2C: not acknowledged */
#define DF_CUT   4u                     /* the element is cut by the end of the record */
#define DF_CHECK 8u                     /* IR: inverted copy does not match (NEC: plain NEC has ~addr/~cmd) */

struct dec_event {
	uint32_t start, end;                /* sample indices */
	uint8_t kind, line, flags, pad;
	uint32_t data, aux;
};

struct dec_out {
	struct dec_event *ev;
	uint32_t n, max;
};

/* Level of a line at sample s, walking forward from *pos (calls must have non-decreasing s for one cursor). */
int dec_level(const struct dec_line *l, uint32_t s, uint32_t *pos);

/* Bit length in samples × 256 for UART: the shortest pulse (robust: 5th percentile of the shortest 64), snapped to a standard
 * baud rate when within 3 %. fs_mhz = sample rate in Sa/s × 1000 (0: no snapping). Returns 0 if not enough pulses. */
uint32_t dec_uart_bit(const struct dec_line *l, uint64_t fs_msa, uint32_t *baud_out);

/* UART 8N1, LSB first, idle high (invert: idle low). bit_x256 = bit length in samples × 256. */
void dec_uart(const struct dec_line *l, uint8_t line_no, uint32_t bit_x256, int invert, uint32_t n_samples, struct dec_out *o);

/* UART with parity: 0 none, 1 odd, 2 even (DF_CHECK on a parity error). */
void dec_uart_fmt(const struct dec_line *l, uint8_t line_no, uint32_t bit, int invert, int parity, uint32_t n_samples,
                  struct dec_out *o);

/* I²C: scl, sda. */
void dec_i2c(const struct dec_line *scl, const struct dec_line *sda, uint32_t n_samples, struct dec_out *o);

/* SPI: clock + one data line, 8 bits per byte; mode 0..3 (CPOL = bit 1, CPHA = bit 0); msb_first; a pause on the clock longer
 * than gap_x clock periods starts a new frame (byte counter resets). */
void dec_spi(const struct dec_line *sck, const struct dec_line *data, int mode, int msb_first, uint32_t n_samples,
             struct dec_out *o);

/* IR remotes from a demodulated receiver (TSOP: active low; either polarity — the one that decodes more), or straight with the
 * carrier (most intervals < 60 µs: demodulated here, the carrier goes to aux bits 16..23):
 * NEC (and extended NEC), Samsung32, Sony SIRC 12/15/20, RC5. fs_msa = sample rate in Sa/s × 1000.
 * Returns the idle level found (0 / 1), -1 when nothing was decoded. */
int dec_ir(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* 1-Wire (standard speed), idle high: reset (low ≥ 360 µs) + presence, bits by the low time (< 30 µs = 1), bytes LSB first. */
void dec_onewire(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* WS2812 / SK6812 (800 kHz), idle low: high time ≥ 0.6 µs = 1, 24 bits per LED MSB first (G, R, B), low ≥ 9 µs = reset. */
void dec_ws2812(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* DHT11 / DHT22 (AM2302) one-wire: host start (low ≥ 0.8 ms), sensor answer 80 + 80 µs, 40 bits (high > 48 µs = 1). */
void dec_dht(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* MIDI: groups UART bytes (31250 baud, from dec_uart) into messages, running status, real-time bytes, SysEx. */
void dec_midi(const struct dec_event *in, uint32_t n_in, uint8_t line_no, struct dec_out *o);

/* DMX512: 250 kbaud 8N2, break (low ≥ 88 µs) starts a packet, slot 0 = start code. */
void dec_dmx(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* Modbus RTU: UART at an auto-detected rate, 8E1 or 8N1 (the one with more good CRCs), frames split by silence > 2 chars.
 * Returns the parity used (0 / 2), -1 when the rate was not found. */
int dec_modbus(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o, uint32_t *baud);

/* CAN 2.0A/B from the transceiver's RX (recessive high): bit rate auto (10k…1M), destuffing, CRC-15, ACK. */
void dec_can(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o, uint32_t *rate);

/* 433 MHz OOK remotes from a receiver module (carrier = high): sync (T high + 8..80 T low), then bits as high/low pairs
 * (long high = 1), EV1527 / PT2262 / rc-switch style. */
void dec_ook(const struct dec_line *l, uint8_t line_no, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* PS/2 device → host: data read on the falling edge of CLK, 11 bits (start, 8 data LSB first, odd parity, stop). */
void dec_ps2(const struct dec_line *clk, const struct dec_line *data, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* SWD: SWDIO read on the rising edge of SWCLK; line reset, requests, ACK, 32-bit data + parity (one turnaround cycle). */
void dec_swd(const struct dec_line *clk, const struct dec_line *dio, uint64_t fs_msa, uint32_t n_samples, struct dec_out *o);

/* TM1637 two-wire (CLK, DIO): START / STOP and bytes LSB first with ACK → EV_I2C_START / EV_I2C_STOP / EV_TM_BYTE. */
void dec_tm1637(const struct dec_line *clk, const struct dec_line *dio, uint32_t n_samples, struct dec_out *o);
