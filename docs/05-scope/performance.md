# Measured performance of the scope

The numbers measured with the scope app `C1TEST` and the FAST design `0xF2FA`: capture, series, upload, ADC quality.
For anyone who needs to know what the oscilloscope delivers and under which conditions. Confidence marks are explained
in the [root README](../../README.md#confidence-marks).

## Conditions

- One unit, the test unit. Scope app `C1TEST` 0.2.0 with FAST `0xF2FA`, channel CH1.
- CH1 of the test unit is permanently connected to the generator output, so every test signal is the device's own
  generator sine.
- Frames per second are counted from the FPGA time stamps.

## Capture and series

| What | Result |
|---|---|
| frame upload FPGA → CPU | 4 957–4 972 ticks of 12 MHz per 8-line frame ≈ 118.5–118.9 MB/s. The bus ceiling at 950 MS/s is 118.75 MB/s; the spread comes from the header, line alignment and the 12 MHz counter resolution. The bus runs at full speed |
| full frames per second into CPU memory | **2 151 frames/s**, with and without per-frame measurements |
| shorter frames | 1 CSI line: 57.1 µs ≈ 17 500 frames/s; 2 lines: 8 780 frames/s; 8 lines (full frame): 2 150 frames/s |
| end of frame → ready for the next trigger | 413.6–414.2 µs |
| interrupt latency | 1.0–1.6 µs (12–19 ticks of 12 MHz); no gaps down to a pause of 32 SCLK between frames |
| series length | **1 024 frames** (the app's limit), frame numbers consecutive, 0 doubtful frames |
| series upload to the PC over USB, control over Wi-Fi | **45.20 MB/s**, 3 runs, 0 errors |
| series without the PC | Wi-Fi client away for 10.6 s: the series continued, 0 gaps |

## Through the MCP server

| What | Result |
|---|---|
| design, channel, sample rate and trigger set through MCP tools | done over Wi-Fi |
| series over Wi-Fi | 500 frames, 0 doubtful; scale (100 mV/div) taken from the series description |
| series over USB | 500 frames, 0 doubtful |
| frames per second | **2 151.1**, with and without measurements, pause 32 SCLK |
| trigger position: header value against the PC's recomputation from the raw samples, same rule | **1 000 frames, 0 mismatches** |
| series upload over USB, control on the same USB link | **44.722 / 44.733 / 44.743 MB/s**, 1 024 frames, 0 errors |

![500 overlaid frames and one long frame read through the MCP server](../../images/scope-series-frames.png)

*Plot made on the PC from series files of the test unit read through the MCP server. Left: 500 frames of one series over
USB, overlaid, rising-edge trigger on CH1 at t = 0. Right: one long frame of 48 032 samples (50.6 µs at 950 MS/s).
**Raw ADC codes, no per-lane correction.** The small comb with an 8-sample period is the mismatch between the ADC's
interleaved lanes: `LANECAL` was never taken for `0xF2FA`, so the codes are shown as they arrive.*

### Two numbers for the USB upload

The same 1 024 frames (≈ 49.3 MB) arrive at 45.20 MB/s in one condition and at 44.72–44.74 MB/s in the other: 1.07 %
slower, about 11.8 ms more per series, about 11.5 µs more per frame. No data is lost or wrong.

| Condition | Upload |
|---|---|
| control commands over Wi-Fi, USB carries only data | 45.20 MB/s |
| control and data on the same USB link, through the MCP server | 44.72–44.74 MB/s |

❓ The cause is not established. If upload speed matters, send control over Wi-Fi and read the series over USB
([06-mcp/install.md](../06-mcp/install.md#5-choose-the-link)).

## ADC quality against the stock firmware at 950 MS/s

Metric "code-density error": the spread of the width of each code of a lane, relative to a reference capture, over the
common code range. Lower is better. "Missing codes": codes that never appear.

| Lane | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| FAST `0xF2FA` | .24 | .20 | .26 | .20 | .22 | .17 | .20 | .17 |
| stock firmware | .24 | .23 | .27 | .20 | .24 | .18 | .23 | .23 |
| missing codes, FAST | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| missing codes, stock | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

Result: **not worse than the stock firmware on 8 of 8 lanes**. At 1000 MS/s, where the stock firmware has no
reference, the error is .20–.36 and the missing codes per lane are 1 0 4 0 0 0 3 3. 🟡 One run of 16 frames per point;
the run-to-run spread was not measured, so small differences are not significant.

## Full-scale sine

Sine spanning 212–223 codes (no clipping), 3 × 16 frames per point. Limits per lane: ENOB ≥ 5.4, SFDR ≥ 45 dB,
0 missing codes.

| Sample rate | Lanes within limits | Worst |
|---|---|---|
| 800 MS/s | **8 of 8** | SFDR 47.7 dB (lane 7) |
| 850 MS/s | **8 of 8** | SFDR 46.3 dB (lane 6) |
| 950 MS/s | **7 of 8** | lane 0: code 156 missing, SFDR 44.8 dB |
| 1000 MS/s | **4 of 8** | lane 0: codes 156/157 missing, SFDR 42.0 dB; lane 2: SFDR 42.5 dB; lane 6: codes 26/186 missing, SFDR 43.4 dB; lane 7: codes 56/88/120/184 missing |

ENOB is 5.61–6.07 on all lanes at all four rates.

### What limits lane 0

🟡 From analysis, not a hardware proof:

- Lane 0 has two jumps in the ADC transfer function near codes 102 and 156, about 1.9 codes each, of the same size as
  with the stock firmware. They grow with the clock rate and with a short clock-low phase.
- Nothing inside the FPGA design can remove them. A non-linearity table in the calibration can correct the shape but
  cannot bring back a missing code.
- A comparison with the stock firmware at 950 MS/s exists only under unequal conditions (stock capture: span 143 codes,
  2.97 MHz): ENOB is higher with FAST on every lane (5.72–5.92 against 5.19–5.38); SFDR is mixed
  (worst lane 44.8 against 44.4 dB). ❓ There is no comparison under equal conditions.
- On lanes 1, 4, 5 and 7 SFDR is limited by drift in FFT bins 1–2 (48.7–52.1 dB without them), probably too short a
  settling time after the offset PWM changes.

## Single measurements

| What | Result |
|---|---|
| app start to ready | 0.2 s |
| FPGA design load by the ESP module | 2.8–3.8 s |
| CPU output link, test counter | 0 errors over the whole delay window at 850, 950 and 1000 MS/s |
| channel settings (V/div 0…11, bandwidth, coupling, position) | 20 of 20 correct |
| for comparison: continuous USB stream of a bare-metal test app that is not part of this repository | 44.4 MB/s |

## Small open points

- With two channels the series description would take 1 424 of its 1 428 bytes. This matters only for a future
  two-channel design.
- `TRIG_GET` with a level in µV can write to the design and stop a FAST frame that runs outside a series.
- `SERIES_ARM` refused because the design is not admitted returns a generic text instead of its own error code.

Back: [05-scope](README.md)
