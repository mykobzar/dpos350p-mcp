# MCP oscilloscope v2 (`dpos2.mcp2`) — base, 2026-11-08

Server `dpos-scope`: `python -m dpos2.mcp2.server` (from `host/`), control via `DPOS_SCOPE_PORT=usb2|wifi|wifi:IP|tcp:IP:PORT`
(default `usb2`), recordings in `DPOS_SCOPE_DATA` (default `~/dpos-data/dpos350p/scope/DATE/`). Not registered in the Claude
settings. Tested only on the fake device (`fake2.py`, `tests/test_dpos2_mcp2.py`) 🟡; on the device ❓.

## Tools
| Tool | What | Needed from the device |
|---|---|---|
| `scope_status` | app, battery (GET_STATUS byte 16 — level 0…10, byte 17 — guard: 0 normal, 1 low, 2 streams stopped), capabilities | GET_INFO, GET_STATUS ✅ |
| `scope_caps` | capability description: modes, settings, commands with parameters | GET_CAPS (absent — fallback from GET_INFO) |
| `scope_command` | any command from GET_CAPS by name, parameters checked on the PC | GET_CAPS |
| `scope_channel` / `scope_timebase` / `scope_trigger` (+ `_force`, `_stat`) / `scope_measure` | CH_SET, TB_SET, TRIG_SET, TRIG_FORCE, TRIG_STAT, MEAS_READ | these commands in GET_CAPS |
| `scope_frame` / `scope_deep` / `scope_accum` | P1 FRAME_ARM, P2 DEEP_START, P4 ACCUM_START (+ *_STAT) | the mode in `modes` and its commands |
| `scope_record` | P3: stream into `.npy` + `.json` (USB — reception in C `usbrec`; Wi-Fi — `stream_cli.record`, without CSI) | STREAM_* ✅ |
| `scope_view` | a piece of a recording: min/max down to N points per channel, volts or codes, holes | — (PC) |
| `scope_export` | CSV / WAV (PCM 16) / sigrok `.sr` (srzip v2, float32, PulseView) | — |
| `scope_spectrum` | spectrum on the PC (Hann): fundamental, harmonics, THD, SNR, SINAD, ENOB, peaks; full — `.npz` | — |
No capability → refusal with the reason ("the device does not describe … in GET_CAPS" / "the app does not answer GET_CAPS").
Before recording — battery check: guard 2 → refusal; ≤ 2/10 → recordings longer than a minute do not start.

## GET_CAPS 0x0010 — how the core answers (`fw/core/caps.c`, sample — `caps_core_sample.json`)
Collector `caps.c`: built-in parts (versions, FPGA, calibration, battery, transports, P3 stream, command descriptions `cmds_v2.c`) +
inputs and clock from `analog_caps()` (object members go to the top level) + module parts. Modules register themselves:
`caps_part(key, fn)`, `caps_mode("P1", fn)`, `caps_command("NAME", cmd, "members")`; `trig_caps` (part `trigger`) and
`p2rec_caps` (mode P2) are linked through weak references — they appear when the module is built in.
```json
{"v": 1, "core": "core 0.1", "proto": "1.0",
 "fpga": {"armed": true, "usercode": "0xC2DA"},
 "cal": {"present": true, "state_code": 1, "state": "ok", "id": "crc32 of the file"},
 "battery": {"status_level_byte": 16, "status_guard_byte": 17, "of": 10, "guard": ["ok", "low", "streams_stopped"]},
 "transports": {"usb": {"control": "EP2", "data": "EP1 IN", "MBps": 47}, "wifi": {"control": "TCP 5350", "data": "UDP", "MBps": 8.3}},
 "inputs": {"channels": 2, "mv_per_div_1x": [20000, …, 2], "probe": [1, 10, 100], "coupling": ["DC", "AC"], "bw_mhz": [350, 150, 20], …},
 "clock": {"rate_ksps": {"min": 800000, "max": 1000000, "step": 1}, "default_ksps": 950000, "datasheet_ksps": 800000, "chmode": ["both", "ch1", "ch2"], …},
 "trigger": {…},
 "modes": {"P3": {"sources": ["pattern", "buffer", "synth", "csi"], "codecs": ["raw", "rice", "rice-fpga"],
                  "transports": ["usb", "wifi"], "source_ids": {…}, "codec_ids": {…}}, "P2": {…}},
 "commands": {"CH_SET": {"cmd": 256, "doc": "…", "params": [field…], "reply": [field…]}, …}}
```
csi and rice-fpga — only with the FPGA design armed. Currently described: CH_SET, CH_GET, AUTOZERO, AUTOZERO_STAT, TB_SET,
TB_GET, SETTINGS_GET, ZERO_GET, TRIG_FORCE, TRIG_STAT.

**Command field:** `name`, `type` (u8/u16/u32/u64/i8/i16/i32/f32) and as needed: `min`/`max`, `values` (allowed),
`enum` (names → index), `index_of` (value → its index on the wire: V/div, bandwidth), `add` (on the wire = value + add:
channels 1/2 → 0/1), `default`, `keep` (what to send when not set: "do not change"), `const` (not a parameter), `mask_of` (bit i —
whether parameter i is set; unset ones from the list → 0), `optional` (trailing fields: not set — not sent, e.g. `expect_seq`),
`unit`, `doc`. Reply fields named `_…` are hidden; `reply_tail`: `text` / `json` / `hex` — what follows the fields.
Payload — fields back to back, LE, no alignment (`caps.py pack_params/unpack_reply`).

Without GET_CAPS (old core, E_UNKNOWN_CMD): P3 (pattern/buffer/synth, csi when bit 18 of GET_INFO.caps is set) and status.

## Calibration and settings in a recording
- `scope_record` reads GET_CAL (`fw/core/cal.c`: 20 B header + the bytes of the C3 calibration file, in pages) → **NAME.cal** next to the
  recording, in `.json` — `calibration: {state, id, file}`; and SETTINGS_GET (`analog_describe`) → `settings` (per channel
  `vdiv_idx`, `probe`, `duty`, …). Settings are those at the start of the recording.
- Volts — `dpos2.calfile.volts(codes, CalFile, channel, vdiv_idx, pwm=duty, probe)`; for B < 8 the codes are first ×2^(8−B).
  Sources pattern/synth are not voltages. No file/settings/probe — codes and the reason.

## Differences from the C2 protocol specification — what is done differently or not yet
| specification | current state | what to do |
|---|---|---|
| §0.2: design signature, transforms, measurements in GET_CAPS | `fpga.sig` (ID register bytes at FPGA_ARM), 16-bit `usercode`; `xforms` (part `xform` of module xform.c), `measurements` (MEAS_READ / FRAME_STAT) ✅ | — |
| §0.2: "sample rates" | `sample_rates` (Hz) ✅ + `clock.rate_ksps` from analog.c | — |
| §0.3 CH_SET: "offset (V)" | `offset_codes` / `duty` / `offset_uv` (µV), mask of set fields; channel 0/1 and V/div as an index on the wire | described with the `add`/`index_of`/`mask_of` fields |
| §0.3 TB_SET: rate reduction, bit depth | `decim_*`/`bits` = 0 until stage 1.6 (`const` in the description) | open in the description at 1.6 |
| §0.3 TRIG_SET | 64/96 B with conditions, described by fields `a_*`, group `B` (`b_*`) ✅ | — |
| §0.3 FRAME_* (P1), DEEP_* (P2), ACCUM_* (P4) | modes P1/P2/P4 and their commands in GET_CAPS ✅ (P4 — `p4_caps`, P2 — `p2rec_caps`, if present) | — |
| §0.3 GET_STATUS: + ESP temperature, mode, settings_seq | ✅ settings_seq (4), run_state (12), P1–P4 busy (15), channels (20), rate in mS/s (28), ESP temperature s16 ×10 (38; 0x8000 — the ESP does not send it over SPI) | ESP: temperature in the SPI reply (needs a new ESP build) |
| §0.4: the recording description carries calibration and channels | the core's kind 1 block — without input settings and calibration; the MCP adds them to `.json` itself (at the start of the recording) | core: analog_describe and calibration id in kind 1, a new kind 1 on settings change |
| §0.5 events | ✅ core `events.c` (codes 0x0E01…0x0E08, flag F_EVENT = 2), PC `Dpos.poll_events`, `scope_events`; stream overflow (EV_GAP) is not sent — needs a call in stream.c | call `ev_post(EV_GAP, …)` where stream.c sends kind 3 |
| §2 proto_major 2 | ✅ core 2; the `dposlib` client switches by itself on E_VERSION | — |
| "Decisions": GET_CAL — JSON | binary: header + C3 file | README and MCP updated to the binary form |

## FAST design of the C1TEST test app — `fast.py`, `../series.py`, `../c1layouts.py`
GET_CAPS of C1TEST carries the sections `design`, `design.caps`, `modes` (an unavailable mode — reason and `need_design`); `scope_status` and `scope_design`
show them. The PC takes all commands (SERIES_*, TB_*, TRIG_*, DESIGN_*) only from GET_CAPS (protocol 2.4); the PC has no layouts of its own.
| Tool | What |
|---|---|
| `scope_design` | DESIGN_GET + DESIGN_LIST + modes per design (read only) |
| `scope_series_arm` / `_stat` / `_stop` | SERIES_ARM / STAT / STOP: N frames, pre/post trigger, event mode, ring, measurements |
| `scope_series_read` | download over USB or Wi-Fi: NAME.dps2 + .dps2.json + .npy (frames × samples, uint8) + .frames.json (per frame: flags, marks, position, timestamp) + .cal |
| `scope_series_view` | a frame: peak-to-peak, envelope, trigger position; volts from GET_CAL and CH_GET (the probe setting is given by the user), otherwise codes |
Doubtful frames (flags 4, 6, corrupted header, FIFO, gap) are marked, not dropped; flag 3 has a separate counter.
Refusal E_UNSUPPORTED "needs design X" (detail 0x02KK): the server sends DESIGN_SWITCH itself (automatic, at most 2 per session, `DPOS_SCOPE_AUTOSWITCH=0` —
turns it off), waits for the device to come back and repeats the command; while the device answers "via the loader" (0x0100) the refusal is returned with the design name.
Tested only on the fake device (`fake2.FakeC1Test`, `tests/test_p10_z2.py`) 🟡; on the device ❓. Acceptance — `tools/mcp2_accept.py --c1test`.
