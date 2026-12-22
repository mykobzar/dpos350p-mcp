# Protocol v2 stream (`stream.c`), 2026-11-08

Block format and commands — `dpos350p/docs/45` §2.1, §3 (numbers there as well). This note describes how it is built in the core. Built by `fw/build.sh`
(`-Werror`) ✅; block format, CRC and resend were checked on the PC (stream.c on x86 with stubs, Python parser, zlib.crc32) ✅;
not checked on the device ❓.

## Path
`STREAM_OPEN` → block kind 1 (JSON) → data blocks from the source → on `STREAM_CLOSE` or end of the source, block kind 2.
Every block is written straight into the ring (slot `block_seq % N`, 1472 B) with its CRC; an SPI frame of type 6 is assembled from pointers to the slots
(`spi_esp_frame_segs`, no copy), up to 5 blocks (7300 B of 8172). Before every frame — ESP credit (`spi_esp_flow_wait`, ESP 0.10.2+;
an old ESP has no credit — frames go as they are). ESP 0.11.0 sends every block as one datagram without changes.

## Resend
`STREAM_RESEND` queues ranges (up to 32); when a frame is assembled, repeats go first. A number older than `oldest_seq`
(ring overwritten) → block kind 3 with the same number. Resend also works after the end of the stream (state 3), until the next `STREAM_OPEN`.

## Sources
| source | sample | data |
|---|---|---|
| 0 pattern | u32, bits 32 | counter: word = (u32)first_sample + i (the same pattern as in `docs/44`) |
| 1 buffer | byte, bits 8 | DRAM memory addr..addr+len (for example, the capture buffer); further — through `stream_fill_fn` (stub in `stream.h`) |
| 2 synth | byte, bits 8 | 128 + amp·sin(2πi/period) + noise ±noise, a pure function of the index (`synth()`), no ADC — to measure compression and speed |

## Codec 1: Rice (2026-11-08)
`rice.c`: Rice packet bit-exact with `fpga/scope9/rice_ref.py` (check `fw/tools/rice_host_test.py`, 77 cases ✅). Into the stream —
`rice_packet_fit()`: a packet takes as many 64-sample blocks as still fit into the payload (the last block is rolled back), so
a DPS2 block is filled almost completely and holds only whole packets. Parameters — byte 3 and arg2 of the OPEN request (`docs/45` §2.1).
Whole-path check on x86: `sh fw/tools/stream_host/run.sh` (stream.c + rice.c with stubs → blocks → decoder → comparison with
`synth_samples`) ✅. Encoder time — `encode_us` in the end block.

Encoder speed. v1 (scalar, -O2): on the device **13.4 MS/s** ✅ (21 M synth samples, encode_us 1.57 s, 2026-11-08).
v2 (2026-11-08): full 64-sample block — vector pass (GCC generic vectors, 16 × u8: NEON on A7, SSE on PC, bit-exact —
`rice_host_test.py` 77 cases ✅): quantisation, midpoint, predictor via shifted loads, zigzag, code lengths for all
k in byte accumulators; a second vector pass — values and code lengths of the chosen mode; writing two codes per call into a
32-bit word (no 64-bit shifts). rice.c — `-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp` (mk.sh); the FPU is enabled by
`rice_simd_init()` on OPEN with Rice. PC: 115–147 MS/s (was 45–55). A7 from the listing: analysis 536 instructions per block
(465 NEON, Q operations ~2 cycles) ≈ 14 cycles/sample, codes ~3, writing 16 instructions per pair ≈ 8–9, block ~1 → **≈ 27 cycles ≈
40 MS/s** 🟡 (measure with `encode_us`). The buffer source with Rice encodes straight from RAM (no copy); synth v2 — period table
(≤ 4096) + noise, ~15 instructions/sample 🟡.

**synth v2** (2026-11-08): sine of (i mod period) — exactly periodic (v1 computed the phase i·step, which drifted when period ∤ 2^32);
synth v1 recordings will not match the v2 formula.

## Real data: BUF_WRITE 0x0F57
Writes only into the capture buffer (`fpga_csi.md`), chunks ≤ 1020 B. `host/dpos2/real_cli.py`: slice of a recording (scope8 snapshots joined in
time order at 950 MS/s, or streams of one bus lane) → upload (batches via `request_many`, spot check with MEM_READ) → streams
source=buffer raw / Rice B8 / Rice B6 → comparison with the uploaded data. Checked with a fake device (test `test_real_upload`) ✅.

## Working together
One stream on the bus: `STREAM_OPEN` stops the old pattern stream (0x0F40) and `BUF_STREAM` (0x0F54); starting either of them
stops this one (`stream_stop`). Called from `esp_poll()` in 60 ms slices, like the other streams. Rate limit — `rate_kBps`.

## Memory
A 16 MB ring is taken on the first `STREAM_OPEN` and is never returned (`mem_alloc` has no free). If the pools are busy (capture buffer),
8, 4 or 1 MB is taken; `ring_blocks` in the OPEN reply and in STAT.

## How to measure (PC)
```
curl -u admin:$P -X POST http://dpos-esp/api/wtest/spi                   # reset the ESP counters
curl -u admin:$P -X POST "http://dpos-esp/api/wtest/start?proto=udp&src=spi&ip=$IP&port=5003&sec=40"
# receiver host/dpos2 on UDP 5003; then through Dpos('wifi'):
d.request(0x0020, struct.pack('<BBBBIII', 1, 0, 1, 0, 0, 0, 0))          # pattern, no end
d.request(0x0023, b'\x01'); d.request(0x0022, struct.pack('<BBHII', 1, 1, 0, first, count)); d.request(0x0021, b'\x01')
curl -u admin:$P http://dpos-esp/api/spi/stat                            # dps2: blocks, bad, seq_jumps, MBps
```
Bus clock — `SPI_CLOCK` (0x0F43, 4 = 40 MHz) before `STREAM_OPEN`.
