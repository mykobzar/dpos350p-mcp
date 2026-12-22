# The FAST FPGA design

What the FAST design (`0xF2FA`) does, its blocks, its capability table, its register groups and its clocks. For
developers who change the design or write software against it. Confidence marks are explained in the [root
README](../../README.md#confidence-marks).

FAST is the FPGA design of the scope app ([05-scope](../05-scope/README.md)): an example of an app that brings its own
FPGA design while the stock design stays in the chip's own flash. To build and check it:
[fpga-build-and-check.md](fpga-build-and-check.md).

Sources: `mcpscope/fpga/` (shared base `mcb_*.v`, `s9_ana.v`, `osnova.v`, `loc.cst`, `build_f1.sh`),
`mcpscope/fpga/fast/` (the FAST part and `build_f2.sh`), `patch/fpga/scope/` (pin constraint files). Target: Gowin
**GW1N-LV9EQ176C6/I5**, device version C. The RTL is the reference for every register and bit.

## FPGA designs on this device

- After every power-on the FPGA holds the **stock** design, loaded from the FPGA's own configuration flash. This project
  never writes that flash.
- An app's design is loaded **into FPGA SRAM only** and is gone at power-off.
- The ESP module loads app designs over JTAG; the CPU cannot. While the design reloads, the FPGA releases the power-hold
  line, so the module holds the power button for the duration of the load.
- All of this project's designs share one base (`mcb_*` modules: clocks, register bus with 16-bit addresses, power and
  button, ADC lane receivers, output to the CPU, generator). On top of it sit the kinds:

| Kind | USERCODE | What it is |
|---|---|---|
| BASE | `0xF1xx` | test design |
| FAST | `0xF2xx`, released `0xF2FA` | full-rate frames in FPGA memory, edge trigger, generator; used by the scope app |
| RADIO | `0xF6xx` | receiver front end of the RADIO app ([07-radio](../07-radio/how-it-works.md)) |
| STREAM | — | continuous streaming: not built |

Every design reports a capability table (kind, frame depth, trigger kinds, which blocks exist). The app and the PC read
it instead of hard-coding features. Rules for pins and the CPU ↔ FPGA bus: [device-rules.md](device-rules.md).

## What FAST does

The design receives the eight ADC lanes, puts the samples of one channel in time order as 16-sample words, keeps a frame
in block RAM around a trigger event, and sends finished frames with a header to the CPU over the CSI port. It also
drives the generator DAC and handles the power-hold line and the power button.

| Block | File | Function |
|---|---|---|
| top | `fast/fast.v` | `scope_top`: base with kind 2 (FAST) plus the FAST part; USERCODE `0xF2FA`, build-date constant `0x20261211` |
| base | `mcb_base.v` | PLL and common clock start, clock switch for the output, block read multiplexer, **all port E pins: the only place with outputs to the CPU bus** |
| register bus | `mcb_bus.v` | 16-bit address with auto-increment; reset when the clock stops |
| power, button | `mcb_osc.v` | runs from the internal oscillator: power hold and button; works without the ADC clock |
| service | `mcb_svc.v` | identity, capability table, status |
| lane receivers | `mcb_rx.v` | ADC lane clocks and input delays (IODELAY steps), clock-phase selection |
| word | `mcb_word.v` | samples of 8 lanes → 16-sample words in time order (order derived from the clock pattern) |
| output | `mcb_out.v` | frames to the CPU: header, pause between frames, test counter mode |
| generator | `mcb_gen.v` | 2 048-point waveform memory → 14-bit DAC; output only when a waveform is loaded |
| input | `s9_ana.v` | channel front-end controls: relays, attenuators, offset PWM |
| trigger | `fast/fst_trig.v`, `fast/trig_cmpp.v` | edge rising, falling or any, with hysteresis; compares 16 samples per word |
| frame memory | `fast/fst_ring.v` | 3 072 words (24 BSRAM blocks), one segment, pre/post trigger, "auto", frame header |
| frame upload | `fast/fst_frm.v`, `fast/frm_pclk.v` | upload on request, line padding for CSI, pause |
| FAST part | `fast/fst_part.v` | word counter, PE1 input, block assembly |

File names without a folder are in `mcpscope/fpga/`; `fast/` is `mcpscope/fpga/fast/`.

## Capability table

What the design reports, read by the app and passed to the PC in `GET_CAPS`:

| Field | Value |
|---|---|
| kind | FAST (2) |
| frame depth | 3 072 words (49 152 samples) |
| segments | 1 |
| trigger kinds | 1 (edge) |
| sample bits | 8 |
| generator | 2 048 points |
| frame header, test counter | present |
| second channel | **absent** |
| lane correction block | **absent** |

## Register groups

🟡 Groups and addresses as the app uses them; for the exact bit meanings read the RTL.

| Addresses | Group |
|---|---|
| `0x0000`–`0x00FF` | identity, kind (`0x0031`), capability table (`0x0034`…), status, service, power |
| `0x0100`–`0x01FF` | lane receivers: clock duty (`0x0101`), clock shift (`0x0102`), delay steps (`0x0103`, `0x0104`), lane order (`0x0108`–`0x010F`), lane positions (`0x0110` + lane), output phase (`0x0120`), early-sample select (`0x0130`) |
| `0x0300`–`0x03FF` | channel input; CH1 offset PWM `0x0310` (2 bytes, 200…3900) |
| `0x0400`–`0x04FF` | trigger (`0x0400`…`0x0450`), lane thresholds (`0x0460`…) |
| `0x0600`–`0x06FF` | frame memory and header |
| `0x0900`–`0x09FF` | generator |
| `0x0A00`–`0x0AFF` | frame upload (`0x0A20`…`0x0A2D`), pause (`0x0A30`, default 32 SCLK), `0x0A32` |

## Clocks

The ADC clock comes from the MS5351M at 80–100 MHz. The PLL multiplies it by 5 to FCLK.

| Clock | Derivation | Range | At 950 MS/s |
|---|---|---|---|
| FCLK | ADC clock × 5 | 400–500 MHz | 475 MHz |
| PCLK, lane clock | FCLK / 4 | 100–125 MHz | 118.75 MHz |
| SCLK, word clock | FCLK / 8 | 50–62.5 MHz | 59.375 MHz |
| CPU output clock | FCLK / 3 | 133–167 MHz | 158.3 MHz |

## ADC clock pins at 24 mA

FAST drives the eight ADC clock pins at **24 mA**. The pin file is `patch/fpga/scope/scope_eq176_d24.cst`; its only
difference from `scope_eq176.cst` is `DRIVE=24` on `adc_clk[0..7]`, and the build script checks exactly that.

Measured on the test unit:

- With weaker drive the two halves of the ADC clock period were unequal at the ADC ("stretch" 0.57 ns), and the ADC
  answered with missing codes and uneven code widths.
- At 12 mA lanes 0, 3 and 4 still failed at 950 MS/s.
- At 24 mA the stretch fell to 0.41 / 0.37 ns, and the ADC quality was not worse than with the stock design on all 8
  lanes at 950 MS/s ([performance](../05-scope/performance.md#adc-quality-against-the-stock-firmware-at-950-mss)).

**Do not lower the drive of these pins.** 🟡 The ADC input diode current at 24 mA was checked by analysis, not measured.

## Loading

The ESP module loads the design over JTAG when the loader starts `C1TEST`. On the test unit it takes 2.8–3.8 s. The
battery must be at least 50 %. The input relays click during the load because the pins are released; that is normal. The
stock design returns at the next power-off.

Next: [fpga-build-and-check.md](fpga-build-and-check.md)
