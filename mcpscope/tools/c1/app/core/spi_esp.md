# SPI0 → ESP: master for the bare core (`spi_esp.c`, `esp_link.c`), 2026-11-08

Our own SPI0 driver without firmware calls, and a responder for the DPOS-PC protocol through the ESP (`Dpos('wifi')`). Builds with
`arm-none-eabi-gcc -mcpu=cortex-a7 -O2 -ffreestanding -Wall -Wextra` without warnings;
**not checked** on the device ❓. Needs from the core: `time_us`, `time_ms`, `delay_us`, `fb_info`, `sys_reset`, `memcpy`, `memset`.

## Files
| file | what |
|---|---|
| `spi_esp.h/.c` | SPI0 controller: clock, CS, polled FIFO exchange, `DSL1` frames, request/reply, pattern stream (type 4) |
| `esp_link.c` | `esp_poll()` (overrides the weak stub in `hooks.c`), `proto_out`, `proto_cmd`; port of `patch/plugin/esplink.c` |
| `proto.c/.h` | copy of `patch/plugin/proto.c/.h` (DPOS-PC frame, CRC, reply repeat) — plain C, no firmware |

❗ `proto_cmd`/`proto_out` exist once per program. If USB also answers with the protocol, the common `proto.c` must be
split (two state instances, or one parser for both channels).

## NOR safety (the main point) ✅ by the controller design, 🟡 not checked on the device
- The NOR listens to the bus only while CS = 0 (`docs/32` §3.3, §8.1). CS is software-driven: `TCR.SS_OWNER = 1`, level `SS_LEVEL`.
- `spi_esp_open()`: first one write `SS_OWNER = 1, SS_LEVEL = 1, SPOL = 1` (the pin does not go low), then the controller,
  the clock, and only at the very end the pin function of PC0..PC3 (function 3, and only if it is not already set — no CS glitch).
- `spi_esp_xfer()` and the stream check before `XCH`: `SS_OWNER = 1, SS_LEVEL = 1, SS_SEL = 0`, otherwise refusal (`guard_refusals`).
- The CS = 0 pulse (frame boundary for the ESP) lasts 2 µs, **only while the controller is idle** (`XCH = 0`), no clocks. The NOR sees
  "select + deselect" without a command — the old plugin did the same.
- A NOR write is impossible without command 0x06 and CS = 0 during the command; here CS = 0 never coincides with clocks.

## SCLK clock (`enum spi_esp_clk`)
Module clock — `SPI0_CLK_REG 0x01C200A0` (source, N, M), divider — `SPI_CCR` (CDR2: mod/(2(n+1)), CDR1: mod/2ⁿ).
PLL_PERIPH0 = 600 MHz (datasheet §4.3.5.6, "should be fixed to 600MHz").

| name | module | divider | SCLK | ✓ |
|---|---|---|---|---|
| `SPI_ESP_25M` | 600/3 = 200 | CDR2 /8 | 25 | ✅ as stock |
| `SPI_ESP_33M` (default) | 200 | CDR2 /6 | 33.3 | ✅ old channel, 0 errors |
| `SPI_ESP_37M5` | 600/8 = 75 | CDR2 /2 | 37.5 | 🟡 ordinary form, within the ESP specification |
| `SPI_ESP_40M` | 600/15 = 40 | **CDR1 n = 0** (/1) | 40 | ❓ divide by 1: the datasheet formula allows it; duty cycle and sampling to be checked with a scope |
| `SPI_ESP_40M_PLL1` | PLL_PERIPH1 → 480, /6 = 80 | CDR2 /2 | 40 | ❓ enables PLL_PERIPH1 (480 MHz) only if it was off (so nobody needs it); the datasheet does not recommend changing it from 600 |
| `SPI_ESP_50M` | 200 | CDR2 /4 | 50 | outside the ESP specification (40), but 0 errors on transmit |

MISO sampling: ≤ 24 MHz `SDM = 1`, above that `SDM = 0, SDC = 0` (as Linux `spi-sun6i.c` and the stock firmware).
Mode 0 (CPOL = CPHA = 0) — as the ESP slave. The old plugin did not touch the mode, the stock TCR was not read on the device ❓;
if it were 3 on the device the ESP would behave differently anyway, so 0 is set explicitly. `spi_esp_close()` restores the found
`SPI0_CLK_REG`, `CCR` and mode (for reading the NOR the stock way).

## Exchange
- Transmit only: `MBC = MTC = STC = len`, `TCR.DHB = 1` — received bits are discarded by the controller, the RX FIFO is not read.
- Read: `MTC = 0` (zeros are sent), `DHB = 0`, words from the RX FIFO as `RF_CNT` allows.
- 64 B FIFO: filled up to 16 words before `XCH`, then topped up by `TF_CNT`. At 40 MHz, 64 B take 12.8 µs;
  if an interrupt delays the CPU, the master just waits for data (the clock stops); this does not disturb the slave 🟡.
- Exchange timeout 50 ms (`timeouts`).
- DMA (DRQ 23, `FCR.TF_DRQ_EN`) is **not done** — polling gives the full bus throughput; DMA is only needed to free the CPU
  (next step: 8 KB DMA descriptor, `TF_DRQ_EN`, TX FIFO threshold 32 B — as Linux).

## Frames (compatible with ESP 0.8.5…0.9.5 and 0.10.0)
`DSL1`, seq, type, length, data, CRC-32 (zlib), padding to 32 B. Types 1–3 as in `docs/32` §3.3a. New **type 4**:
pattern stream — u32 LE, +1 per word, from 0 (seq 0 and first word 0 = stream start). CRC is computed neither here nor there:
the ESP checks every word (`/api/spi/stat` → `pattern`) and, if `/api/wtest/start?src=spi` is running, forwards the data to the PC.
No acknowledgements: the device sends back to back, frame 8192 B (8172 B data), then a CS pulse and a pause `gap_us` (default 80).

Throughput estimate (unchecked): 8192 B in 1.64 ms at 40 MHz + 82 µs → **4.75 MB/s**; 33.3 MHz → 3.96 MB/s; with `gap_us = 30`
at 40 MHz — 4.9 MB/s. Slave limit: queue of 3 transfers (≈ 3.4 ms at 40 MHz); the channel task on the ESP has
priority 19 since 0.10.0 (above lwIP).

## Protocol commands (`esp_link.c`)
| cmd | name | request | reply |
|---|---|---|---|
| 0x0001 | PING | bytes | the same |
| 0x0002 | GET_INFO | — | 64 B: build `bare0`, caps = MEM_READ, screen from `fb_info()`, `snap_base/size` = frame buffer address and size |
| 0x0003 | GET_STATUS | — | 40 B: frame = ms/20, run_state = 1, mode = 255, battery = `batt_level()`, the rest 0 |
| 0x0004 | GET_LINK_STATS | — | as in `21` |
| 0x0F10 | MEM_READ | u32 addr, u32 len ≤ 65536 | DRAM `0x40000000..0x44000000` only, otherwise E_RANGE |
| 0x0512 | REBOOT | — | reply, then `sys_reset()` after the ESP acknowledges |
| 0x0F40 | STREAM_START | u32 total (0 — until STOP), u32 frame (0 — 8172), u32 gap_us (0 — 80), u32 clk (0 — keep) | u32 SCLK, Hz |
| 0x0F41 | STREAM_STOP | — | as STREAM_STAT |
| 0x0F42 | STREAM_STAT | — | 15 × u32: running, frame, gap_us, sclk_hz, frames, errors, sent_lo, sent_hi, elapsed_us, next_word, xfers, timeouts, guard_refusals, link_ok, link_fail |
| 0x0F43 | SPI_CLOCK | u32 clk | u32 SCLK, Hz |

`clk`: 1 = 25, 2 = 33.3, 3 = 37.5, 4 = 40 (CDR1), 5 = 40 (PLL_PERIPH1), 6 = 50 MHz.

The stream runs in 60 ms slices between exchanges, with a 2.5 ms pause before an exchange (ESP 0.10.1 sends UDP straight from the channel task and processes frames in order), so commands (STAT, STOP) get through during the stream.
Idle load: without a client on the ESP — one short exchange (request + 256 B) every 250 ms (~0.5 ms); client connected
but silent — every 10 ms with a 4 KB read (~1.6 ms at 33 MHz, ~15 % CPU — like the old plugin); when active — back to back.

## How to measure (PC)
```
# device: bare app with esp_poll(); ESP 0.10.0; PC: IP_PC — the PC address in your network
curl -u admin:$P -X POST http://dpos-esp/api/wtest/spi                      # reset the type 4 counters
.venv/bin/python host/bench/net_rx.py udp --port 5002 -t 40 &                # receiver
curl -u admin:$P -X POST "http://dpos-esp/api/wtest/start?proto=udp&ip=$IP_PC&src=spi&sec=35"
python3 - <<'E'                                                               # STREAM_START through Dpos('wifi')
import struct,sys; sys.path.insert(0,'host'); from dposlib.client import Dpos
d=Dpos('wifi'); print(d.request(0x0F40, struct.pack('<4I', 0, 0, 80, 4)))   # 40 MHz
E
curl -u admin:$P http://dpos-esp/api/spi/stat        # pattern: MBps, lost_frames, bad_words
curl -u admin:$P http://dpos-esp/api/wtest/stat      # bytes, MBps, enomem, max_gap_us, ring_drop_bytes
```
(The `d.request` call follows `host/dposlib/client.py`; check the method name.)

## Flow control (ESP 0.10.2) 🟡 built, not checked on the device
- Type 5 frame (32 B, no data) → the ESP opens a MISO window and puts the "DSS1" reply (`SPI_ESP_SMAGIC`): seq, `done_seq`, capacity,
  frames received, `overruns`, `in_drv`, forwarding on, CRC-32 of bytes 4..31. Exchange: frame 5, pause `wait_status_us` (80 µs; on failure
  doubled up to 1 ms and then slowly returned), 256 idle bytes, read 64 bytes.
- `spi_esp_flow_wait(f, q, …)`: frame number q may be sent while q − done_seq < capacity; otherwise status again (after 100 µs).
  The pattern stream (`spi_esp_stream_step`) does this itself; the buffer stream (`spi_esp_frame4`) can call the same
  (`spi_esp_flow_init` once, then `spi_esp_flow_wait` before every frame — frame numbers must run consecutively from 0).
- An ESP without type 5 (before 0.10.2) does not answer → `flow_init` returns 0, the stream runs without credit, as before.
- Cost estimate: with capacity C, one status (~0.3 ms) per C−1 frames; at C = 6 about 3 % of the bandwidth.
