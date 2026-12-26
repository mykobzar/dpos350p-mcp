# host/dpos2 — PC side of the v2 stream protocol

The format is the one implemented by the device and the ESP (stage A3: `fw/core/stream.c`, ESP 0.11.0), as described in the
C2 protocol specification (§2.1 and §3 "Implemented"). File format and the rule "the PC stores nothing about the device" — app
architecture notes, §5a. Control goes through `dposlib` frames (protocol `21`, proto_major 1) over Wi-Fi TCP 5350.
Blocks come over UDP from the ESP, one DPS2 block (≤ 1460 B) per datagram. The ESP learns where to send them over HTTP.

| file | what |
|---|---|
| `proto2.py` | DPS2 block (pack/parse, CRC), STREAM_OPEN `<BBBBIII>` / 20 B reply, STAT 19 × u32, RESEND (≤ 32 ranges) |
| `stream.py` | `StreamReceiver` — receive logic without sockets; `NpyWriter`; `UdpStream` — socket and control thread for re-requests; `open_stream`/`close_stream`/`stream_stat`/`resend_control` |
| `stream_cli.py` | recording: ESP (HTTP) → GET_CAL → STREAM_OPEN → receive → STREAM_CLOSE → end and tail re-request → ESP stop → `.npy` + `.json`; summary as one JSON line |
| `real_cli.py` | real recordings: `.npz` slice → BUF_WRITE into the capture buffer → buffer streams raw / Rice B8 / B6 → comparison |
| `rice_dec.c`, `rice_c.py`, `build_rice.sh` | C Rice decoder (ctypes) with a fallback to `rice_ref.decode_bytes` |
| `fake_device.py` | fake device and ESP: control, HTTP `/api/wtest/*`, DPS2 blocks with impairments (drop, reorder, corruption, overwritten ring → kind 3) |
| `../tests/test_dpos2_stream.py` | self-test (pytest) |

## Running

    cd host
    # 60 s, source pattern (bits 32, sample = u32 counter), UDP 5003:
    ../.venv/bin/python dpos2/stream_cli.py --port wifi --udp-port 5003 -t 60 -o ~/dpos-data/rec/dpos2_rec/pattern60
    ../.venv/bin/python dpos2/stream_cli.py --port wifi --bytes 100M         # pattern, arg0 = 100 MB: the device ends the stream itself
    ../.venv/bin/python dpos2/stream_cli.py --port wifi --buffer 0x42000000:1M   # source buffer (bits 8)
    ../.venv/bin/python -m dpos2.fake_device --port 5350 --http 8080 --drop 0.02    # fake device
    ../.venv/bin/python -m pytest -q tests/test_dpos2_stream.py

Options: `--esp IP[:PORT]` (default: the host from `--port`, `none` — do not configure the ESP), `--pc-ip`, `--rate` (rate_kBps),
`--id`, `--esp-sec`, `--no-cal`, `-q`. The ESP password is taken from `DPOS_WIFI_PASS` (name `DPOS_WIFI_USER`, `admin` when not set)
and is never printed; `DPOS_WIFI_PASS` set to an empty value — the module is set up without a password.
Sequence: `POST /api/wtest/spi`; `POST /api/wtest/start?proto=udp&src=spi&ip=PC&port=P&sec=N` (N = t + 30);
STREAM_OPEN; receive; STREAM_CLOSE (reply — STAT); for up to 4 × 1 s wait for the end block and re-requests, then fetch the
tail using `next_seq` from STAT; `POST /api/wtest/stop`.
Progress is printed to stderr once a second, at the end one JSON line. `status: ok` means the end was received and
there are no unrecoverable blocks; otherwise `gaps`.

## Receiving

- The magic `DPS2` and CRC-32 (zlib, bytes 0..27 then the payload) are checked. A bad block is dropped, its number
  becomes a gap.
- `block_seq` is contiguous: 0 — description, then data, the last one — end. Reordering and duplicates are handled. A gap waits
  30 ms, then goes to STREAM_RESEND (ranges, 32 per request). Retry after 0.5 s, up to 6 attempts, then the block is
  lost (`no_resend`). Requests run in a separate thread and do not stop reception.
- The RESEND reply (queued, overwritten) is only counted. Overwritten blocks arrive as **kind 3 with the same block_seq**
  (cause 1), the PC marks them `ring_overwritten`.
- kind 1: the JSON is stored in `descriptions`. kind 2: the JSON (`blocks`, `samples`, `resent`) is stored in `end`.

## Files (self-contained)

- `NAME.npy`: raw samples, `|u1` (bits 8, buffer) / `<u2` (≤ 16) / `<u4` (bits 32, pattern). Index `i` is sample
  `first_sample = base_sample + i`. Written at offsets (`pwrite`, sparse file), the header is written on close.
  Read with `np.load(..., mmap_mode='r')`. Holes are zeros.
- `NAME.json`: `format: dpos2-stream`, `bits`, `codec`, `base_sample`, `n_samples`, `descriptions`, `end`, `gaps`
  (`first_sample`, `index`, `n_samples`, `cause`), `device_gap_blocks` (kind 3: number, cause, oldest/next),
  `open_request`/`open_reply`, `device_stat` (STAT after close), `calibration` (GET_CAL reply or error text),
  `stats`, `pc_ip`, `udp_port`, `esp_reply`, `recorded_at`. Nothing about the device is stored on the PC or mixed in.
- **codec 1 (Rice), fast path:** C decoder `rice_dec.c` → `_rice_dec.so` (build with `sh dpos2/build_rice.sh`, gcc on the PC),
  via ctypes (`rice_c.py`): 97–117 MS/s, every block is decoded on reception and written straight to `.npy`
  (`compression.decoder = "c (live)"`). Bit for bit with `rice_ref.py`: `pytest tests/test_rice_c.py` (reference, core encoder,
  device recordings `~/dpos-data/rec/dpos2_rec`). `--keep-rice` — keep the compressed blocks in `NAME.rice` (`<QII first, n, len>` + payload).
- Without `_rice_dec.so` — fallback path: codec 0 is written immediately. **codec 1 (Rice)**: blocks are accumulated in `NAME.npy.rice.part` during reception and in `finish()`
  decoded (`fpga/scope9/rice_ref.decode_bytes`, ~0.7 MS/s in Python) into `.npy` as B-bit codes q (`|u1`, 8-bit
  scale ≈ q·2^(8−B)); the midpoint comes from the description (kind 1, `rice.mid`). `.json` has `compression`: samples, payload_bytes,
  bits_per_sample, ratio_vs_8bit, ratio_vs_B, bad_blocks, decode_seconds. Other codecs — `unsupported_codec`.
- Source synth (2): `--synth AMP:NOISE:PERIOD --samples N`; formula — `proto2.synth_samples` (as in the core).

## Self-test (2026-11-08, format A3)

`pytest tests/test_dpos2_stream.py`: 6 tests passed, three runs in a row, about 7 s each.
- `test_formats`: block, CRC, magic 0x32535044, STREAM_OPEN/STAT/RESEND bytes.
- `test_clean_bytes`: pattern, arg0 = 3000 blocks. The device ends the stream itself. All u32 samples match the counter,
  HTTP to the ESP goes in the order spi → start (proto=udp, src=spi, ip, port) → stop.
- `test_impaired`: drop 3 %, reorder 2 %, corruption 1 %, re-request loss 20 %, guaranteed loss of blocks 1, 2,
  800, 801, 1500, of which 800/801 are "overwritten". Expected and obtained: everything re-fetched, 800/801 arrived as kind 3, one hole of
  714 samples in place of these blocks, the rest matches the counter.
- `test_duration_close`: stop by time and STREAM_CLOSE. End received, `n_samples` = `end.samples`.
- `test_buffer_source`: buffer, 100 000 bytes, drop 5 %. Everything re-fetched, bits 8.
- Manual CLI run against `fake_device` (4.5 MB/s, drop 2 %, reorder 1 %, corruption 0.5 %, 5 s): 5.6 million samples,
  386 blocks re-fetched, 0 lost, `status: ok`.

## MCP server of the bare app (`mcp_server.py`)

Tools (replies with `caveats`; large arrays are not put into replies):
| tool | what |
|---|---|
| `dpos2_status` | GET_INFO (build, protocol, capabilities, frame buffer), battery from GET_STATUS, GET_LINK_STATS (the bare app does not support it — the reply says so), ESP: `/api/status` (version, RSSI, channel) + `/api/wifi/phy` (phymode) |
| `dpos2_screenshot` | MEM_READ of the frame buffer by `snap_base`/sizes from GET_INFO → PNG, reply — path |
| `dpos2_record` | v2 stream recording (logic of `stream_cli.record`): `seconds` or `samples`, `source` pattern/synth/buffer, `codec` raw/rice, `bits` (B), `order`, `mid`, synth parameters; pattern/synth checked against the source formula, buffer — against the uploaded slice; reply — summary and `.npy`/`.json` paths |
| `dpos2_view` | "a piece of a recording": `[start, stop)` samples (or `t0…t1` once the description carries the sample rate) → min/max down to `points` (≤ 2000), statistics, holes in the range |
| `dpos2_upload_buffer` | BUF_WRITE 0x0F57 of an `.npz` slice (as `real_cli.py`) or a u8 `.npy` into the capture buffer 0x40100000…0x41F00000, spot check with MEM_READ; address and length are kept only in process memory for the next `dpos2_record(source="buffer")` |

Environment: `DPOS2_PORT` (`wifi` by default, `wifi:IP`, `tcp:HOST:PORT`), `DPOS2_ESP` (ESP HTTP `IP[:PORT]`; for `wifi` —
the same host; `none` — do not configure), `DPOS2_UDP_PORT` (5003), `DPOS2_PC_IP`, `DPOS2_DATA_DIR` (`~/dpos-data/dpos350p/dpos2`, a subfolder
per date: recordings, `screens/`, `uploads/`). Nothing about the device is stored on the PC: everything needed is in the recording's `.json`.
The ESP password comes from `DPOS_WIFI_*` and never appears in replies.

Connecting to Claude Code — add to `.mcp.json` under `mcpServers`:
```json
"dpos2": {
  "command": ".venv/bin/python",
  "args": ["-c", "import sys; sys.path.insert(0,'host'); from dpos2.mcp_server import main; main()"],
  "env": {"DPOS2_PORT": "wifi", "DPOS2_UDP_PORT": "5003"}
}
```
or with the command `claude mcp add dpos2 --env DPOS2_PORT=wifi -- .venv/bin/python -c "import sys; sys.path.insert(0,'host'); from dpos2.mcp_server import main; main()"`.
Do not connect the `dpos350p` server (old plugin) and `dpos2` to the device over Wi-Fi at the same time: the ESP module holds one
control client, a new one displaces the old one. UDP 5003 on the PC must be free (`c2_quick.py`/`stream_cli.py` not running).

Check: `../.venv/bin/python -m pytest -q tests/test_dpos2_mcp.py` — 8 tests against `fake_device` (state, screenshot
by pixels, pattern recording of 200 000 samples + view, synth Rice B6 1 s, rice refused for pattern, 200 KB upload + buffer
recording with Rice and comparison, no connection). Passed twice in a row together with `test_dpos2_stream.py` (19 tests).

## Open questions on the specification

Questions that remain after implementing A3 (§2.1, §3):

1. **Overflow during capture.** Currently kind 3 only means "overwritten in the ring", with the number of the requested block.
   A gap caused by an overflow during capture (the original meaning of kind 3 in the §3 table) is not implemented. If it appears, the
   causes must be distinguished: the PC already reads the u32 cause, and for cause ≠ 1 with `first_sample`/`n_samples` ≠ 0 it marks the hole as
   `device_overflow`.
2. **Tail when the end is lost.** If the kind 2 block is lost, the PC knows its number only from STAT (`next_seq`), so after
   CLOSE it requests STAT once more. Proposal: the STREAM_CLOSE reply should already account for the end block.
3. **Re-request queue.** Is its limit 32 ranges for the whole device queue (E_BUSY) or per request? The PC sends 32 at a time and
   on E_BUSY simply retries later.
4. **sample_rate = 0 in the description.** Recording signals needs the sample rate and calibration. Currently the bare app
   does not support GET_CAL; the PC writes the error text into `.json`.
5. **proto_major.** §2 says 2, frames go with 1.
6. **Sample at bits 9..16** (for the future): the PC writes u16 LE, right-aligned, without packing.
