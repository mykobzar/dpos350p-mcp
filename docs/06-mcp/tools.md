# MCP tools of the `dpos-scope` server

What each tool of the MCP server does, which tools work with the scope app, and a typical session. For MCP and AI users.
Confidence marks are explained in the [root README](../../README.md#confidence-marks).

Source: `host/dpos2/mcp2/` (`server.py` and the modules it registers). The "Device" column says what each tool does with
the scope app `C1TEST` and the FAST design `0xF2FA`:

| Mark | Meaning |
|---|---|
| ✅ | used through MCP on the test unit |
| works | the app describes the command in `GET_CAPS`; tested against the fake device only 🟡 |
| refuses | the app does not offer this mode; the tool answers with the reason |
| file | works on files on the PC; no device needed |

## Device and settings

| Tool | What it does | Device |
|---|---|---|
| `scope_status` | app, protocol, battery level and guard, what the app can do | ✅ |
| `scope_caps` | the app's self-description (`GET_CAPS`): modes, settings, commands with parameters; `raw` = as sent | ✅ |
| `scope_command` | any command from `GET_CAPS` by name; parameters checked on the PC against the description | ✅ |
| `scope_events` | events since the last call: settings changed by another client, battery, series progress | works |
| `scope_design` | the running FPGA design (kind, build, capability table), known designs, which modes are available and why not | ✅ |
| `scope_channel` | `CH_SET`: channel, on/off, V/div, probe factor (**the user states it**), coupling, bandwidth, offset | ✅ |
| `scope_timebase` | `TB_SET`: sample rate in kS/s, 800 000…1 000 000 | ✅ |
| `scope_trigger` | `TRIG_SET`: type (only `edge` on `0xF2FA`), source, mode; level, hysteresis and slope in `params` | ✅ |
| `scope_trigger_force`, `scope_trigger_stat` | force a trigger; trigger state | refuses (not in the app's command list) |
| `scope_measure` | FPGA measurements of the last frame | refuses |

## Series (the scope's main mode)

| Tool | What it does | Device |
|---|---|---|
| `scope_series_arm` | arm a series: N frames, pre/post samples (rounded up to 16), start event (`wait`, `auto`, `none`, `command`; `timed` and `generator` are refused by `0xF2FA`), ring mode, per-frame measurements, time limit, pause between frames | ✅ |
| `scope_series_stat` | state, frames ready, doubtful frames, missed triggers (counted separately) | ✅ |
| `scope_series_stop` | stop; `free=True` also releases the memory (the frames are lost) | ✅ |
| `scope_series_read` | upload over USB or Wi-Fi to files: `NAME.dps2` (raw blocks), `NAME.dps2.json` (summary), `NAME.npy` (frames × samples, `uint8` codes), `NAME.frames.json` (per frame: number, flags, marks, trigger place, time stamp), `NAME.cal` (the device's calibration) | ✅ over USB and Wi-Fi |
| `scope_series_view` | one frame of a series: span, min/max envelope, trigger position, flags; volts when calibration and probe are known, otherwise codes | works |

## Modes the scope app does not offer

These tools serve modes of other apps. With the scope app they answer `the device does not describe it in GET_CAPS`.

| Tool | Mode | Device |
|---|---|---|
| `scope_frame`, `scope_frame_capture`, `scope_frame_view` | segmented frames from FPGA memory, with time stamps | refuses |
| `scope_deep`, `scope_deep_record` | deep record into CPU memory | refuses |
| `scope_record`, `scope_stream`, `scope_view_time` | continuous stream to `.npy`, gaps marked, automatic rate reduction | refuses; ❓ for the `buffer` source, because the app lists `BUF_*` commands |
| `scope_accum`, `scope_accum_run` | averaging of N triggered frames | refuses |
| `scope_capture` | one frame by `CAPTURE`, streamed back | ❓ `CAPTURE` is in the app's list but was not exercised |
| `scope_equivalent_time` | equivalent-time reconstruction on the PC from a segmented-frame record | file |

## Analysis on the PC

| Tool | What it does |
|---|---|
| `scope_view` | a piece of a record: min/max to N points, statistics, gaps |
| `scope_export` | CSV, WAV (PCM 16) or sigrok `.sr` (PulseView) |
| `scope_spectrum` | Hann FFT: fundamental, harmonics, THD, SNR, SINAD, ENOB, peaks |
| `scope_analyze` | min/max/RMS, levels, frequency and period with spread, duty, pulse widths, 10–90 % edges |
| `scope_trend` | statistics in windows over a long record |
| `scope_transfer` | gain and phase between two channels (Welch, coherence-gated) |
| `scope_decode` | UART, I²C and SPI decoding from a record |
| `scope_report` | PNG + HTML report next to the record |

❓ These tools were written for the continuous-record format; whether they accept series files directly is not
checked. Use `scope_series_view` for series.

## A typical session

1. `scope_status`, then `scope_design`.
   Expected: kind FAST, build `0xF2FA`.
2. Ask the user what is connected to CH1 and which probe factor is set on the probe.
3. Set the input, rate and trigger:
   `scope_channel(ch=1, vdiv_mV=…, probe=…)`, `scope_timebase(rate_ksps=950000)`,
   `scope_trigger(type="edge", source="CH1", params={…level, hysteresis…})`.
4. `scope_series_arm(frames=500, pre=…, post=…, event="wait")`, then `scope_series_stat` until the series is done.
5. `scope_series_read(transport="usb")`, then `scope_series_view(file=…, frame=0)`.
6. If the generator was used, switch it off: `scope_command(name="GEN_OFF")`.

Back: [06-mcp](README.md)
