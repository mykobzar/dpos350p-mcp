# The oscilloscope

The project turns the DPOS350P into a universal instrument: functions load as separate apps from the loader menu, each
with its own FPGA design, while the stock mode ("Standard") stays untouched. The oscilloscope is one such app: `C1TEST`
with its own FPGA design FAST, a fast one-channel oscilloscope that a PC program or an AI agent controls.

This page is for anyone who wants to capture signals with it: what it does, what it does not do, and the shortest way
to a first capture. Confidence marks are explained in the [root README](../../README.md#confidence-marks).

The oscilloscope is three parts that work together:

| Part | What it is | Where |
|---|---|---|
| scope app `C1TEST` 0.2.0 | a bare-metal program for the CPU; replaces the stock firmware while it runs | `mcpscope/tools/c1/app/`, prebuilt in `release/C1TEST/` |
| FPGA design FAST `0xF2FA` | receives the ADC, keeps frames around a trigger, drives the generator | `mcpscope/fpga/`, `mcpscope/fpga/fast/` |
| PC library and MCP server | sets the device up, uploads series, stores them with the calibration | `host/dposlib/`, `host/dpos2/`, see [06-mcp](../06-mcp/README.md) |

There is no waveform on the device screen. You see the signal on the PC.

## What it does

- One channel (CH1), 800–1000 MS/s, 8-bit samples, frames of up to 49 152 samples held in FPGA memory.
- Edge trigger (rising or falling) with hysteresis; pre- and post-trigger length in steps of 16 samples.
- Series start modes: "wait for trigger" (the mode measured on the test unit); "auto", "no trigger" and "on PC command"
  exist in the code. "Timed" and "from generator" start are refused by the FAST design.
- **Series** of up to 1 024 frames captured into CPU memory at **2 151 full frames per second**, uploaded afterwards
  over USB (about 45 MB/s) or over Wi-Fi. Optional per-frame measurements on the CPU.
- Channel settings (V/div, coupling, bandwidth limit, offset), sample rate, built-in sine generator.
- Receive calibration per lane, stored on the device.
- Full control through MCP tools (`scope_design`, `scope_channel`, `scope_timebase`, `scope_trigger`, `scope_series_*`).

## What it does not do

- No second channel: the FAST design has no CH2 path.
- No other trigger kinds than edge.
- No 6-bit or 4-bit modes, no decimation.
- No waveform display on the device.
- No switch of FPGA design without a power cycle.

## Status

All rows were verified on one unit, the test unit, with CH1 permanently connected to the generator output.

| Part | State | Numbers | Verified on |
|---|---|---|---|
| capture into FPGA memory and upload to the CPU | works | 118.5–118.9 MB/s at 950 MS/s; 2 151 frames/s | 1 unit |
| series of frames | works | 1 024 frames, 0 doubtful; continues 10.6 s without the PC client | 1 unit |
| series upload over USB | works | 45.20 MB/s (control over Wi-Fi), 44.72–44.74 MB/s (control on the same USB) | 1 unit |
| series over Wi-Fi through MCP | works | 500 frames, 0 doubtful | 1 unit |
| edge trigger | works | trigger position: 1 000 frames, 0 mismatches | 1 unit |
| ADC quality against the stock firmware at 950 MS/s | works | not worse on 8 of 8 lanes | 1 unit |
| full-scale sine within limits | partly | 8/8 lanes at 800 and 850 MS/s, 7/8 at 950, 4/8 at 1000 | 1 unit |
| receive calibration `RXCAL` | works | all 8 lanes passed | 1 unit |
| lane zero/gain calibration `LANECAL` | not there | never taken for `0xF2FA` | not verified |
| channel settings | works | 20 of 20 | 1 unit |
| second channel, other triggers, 6/4-bit | not there | — | — |

Measurement details: [performance.md](performance.md). Project-wide table: [status](../01-overview/status.md).

## Quick start

**Needs:** stage 0 and the loader installed ([02-install](../02-install/README.md)); the ESP module fitted, because the
module loads the FAST design ([04-esp32](../04-esp32/README.md)); the PC side installed
([06-mcp/install.md](../06-mcp/install.md)).

> **Warning.** Everything here was verified on one unit only. The way back from any app is: power off, then power on
> while touching the screen; the stock firmware starts. Details: [recovery](../01-overview/recovery.md).

1. Take the prebuilt folder `release/C1TEST/`, or build your own
   ([08-develop/app-build-and-check.md](../08-develop/app-build-and-check.md)). A modified build must pass the pin
   check before it goes to the device.
2. Install the folder through the loader. Battery at least 40 %.
   ```sh
   python3 -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST --rollback-dir /abs/rollback --dry-run
   ```
   Expected: the plan of writes; run it again without `--dry-run`, with `--yes` and `DPOS_ROLLOUT_OK=1`. The full
   procedure, with its checks, is in [03-loader/apps.md](../03-loader/apps.md).
3. Charge the device to at least 50 %, power on, touch the tile **PC oscilloscope** once in the loader menu (in loader
   2.6.0: twice). The ESP module loads
   `0000F2FA.FPG` in 2.8–3.8 s; the input relays click during the load, which is normal.
   Expected: the app's status screen ([app.md](app.md)) shows design `F2FA`.
4. Run the receive calibration once per sample rate you use ([calibration.md](calibration.md)).
5. Start the MCP server and ask your agent for a capture ([06-mcp](../06-mcp/README.md)).
6. To leave the app, **switch the device off** with the power button ([app.md](app.md#leave-the-app)).

Stop at 10 % battery. The device has one USB port: while it carries data it does not charge.

## Pages

- [app.md](app.md) — the app on the device: screen, buttons, leaving it.
- [calibration.md](calibration.md) — what is stored on the device and how to run the receive calibration.
- [performance.md](performance.md) — measured numbers: capture, series, upload, ADC quality.

For developers: the FAST design is described in [08-develop/fpga-fast.md](../08-develop/fpga-fast.md), its build in
[08-develop/fpga-build-and-check.md](../08-develop/fpga-build-and-check.md), the app ↔ PC protocol in
[08-develop/protocol.md](../08-develop/protocol.md).

## Known limits

- One channel only; the FAST design has no CH2 path (capability table).
- One trigger kind: edge, rising or falling, with hysteresis.
- 8-bit samples only.
- One segment per frame.
- The generator outputs a sine only.
- Lane zero/gain calibration (`LANECAL`) was never taken for `0xF2FA`. The PC can correct lanes from a calibration
  file; the FPGA cannot. Until it is taken, frames show a small 8-sample comb.
- The app cannot switch FPGA designs. `DESIGN_SWITCH` is refused with a text that tells you to power off and choose the
  design in the loader menu.
- Leaving the app needs a power cycle.

Next: [app.md](app.md)
