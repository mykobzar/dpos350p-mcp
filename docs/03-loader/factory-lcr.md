# Factory + LCR meter

The factory oscilloscope turned into an LCR / impedance meter: the generator drives a part through a known reference
resistor, both channels record, and the device computes the impedance. A large reading of R, C or L with the secondary
values, a sweep from 100 Hz to 1 MHz and an Open/Short calibration, on the screen and from the PC.

**Needs:** the folder built and installed as in [patched-firmware.md](patched-firmware.md); two probes; reference
resistors.

> **Warning.** The meter **sets both channels to 10X**: put both probe switches on 10X. It drives the generator output,
> so never connect a powered circuit, and discharge capacitors first. When you leave the meter, the output is still
> active until you set amplitude 0 and offset 0 or switch the device off. The PC link reads the disk but does not write it.

✅ marks: checked on the device with the same code installed as an app, **without real parts** (both inputs on the
generator, or open inputs). The screens, controls, sweep and calibration work; the accuracy on real resistors,
capacitors and inductors has not been measured ❓.

![LCR meter: Meter tab](../../images/variant-lcr-meter.png)

*Device screen capture, taken with no part connected: the numbers are not a measurement.*

## How to connect

```
 GEN ──┬── Rref ──┬── part ── GND (probe grounds)
       │          │
      CH1 (A)    CH2 (B)
```

- **Rref**: a resistor of known value: 10 Ω, 100 Ω, 1 kΩ, 10 kΩ or 100 kΩ (1 % metal film is enough; measure it with a
  multimeter and enter the exact value if it differs by more than about 0.5 %).
- **CH1** on the generator side of Rref, **CH2** on the part, both probe grounds at the lower end of the part.
- Both probes on **10X**, and the channel settings on 10X too. The device cannot see the probe switch.
- Keep leads short. The **Wiring** tab draws this circuit with the selected Rref.

![LCR meter: Wiring tab](../../images/variant-lcr-wiring.png)

The current is I = (A - B) / Rref and the impedance is Z = Rref · B / (A - B), with A and B taken as amplitude and phase
at the generator frequency over a whole number of periods.

## What the screen shows

- **Status strip**: peak-to-peak of A and B with a dot (green good, yellow too small, red clipping), frequency, Rref,
  probes. ✅
- **Big reading** (seven-segment digits, 86 px): the main value with its unit and letter R / C / L. ✅
- **Model and accuracy**: series or parallel model, estimated error in %, quality good / fair / poor. ✅
- **Secondary values**: for C — ESR, D, phase, |Z|; for L — R, Q, phase, |Z|; for R — reactance, phase, |Z|; for Z — R,
  X, |Z|, phase. ✅
- **Mini graph** of two periods of A and B: a clean signal, no clipping, the phase shift visible. ✅
- **Hints**: choose another Rref when |Z| is far from it, calibration hints at high frequency, no signal on CH1. ✅

The device sets itself up for the measurement: sine from the generator (2 Vpp, 1 Vpp or less with Rref under 100 Ω),
both channels DC at 10X, timebase for at least 10 periods, Auto trigger on CH1, V/div adjusted to the signal. ✅

## Controls

| Control | Values |
|---|---|
| Kind | Auto / R / C / L / Z (Auto picks by the phase: about 0° → R, negative → C, positive → L) |
| Model | Auto / Series / Parallel |
| Hold | freeze the reading (tapping the digits does the same) |
| Frequency | 100 Hz, 1 kHz, 10 kHz, 100 kHz, 1 MHz ✅ |
| Rref | 10, 100, 1k, 10k, 100k (an exact value from the PC) |
| Tabs | Meter, Sweep, Cal, Wiring |
| LCR | back to the normal oscilloscope view, and again to the meter |

## Frequency sweep

The **Sweep** tab measures 25 frequencies from 100 Hz to 1 MHz (6 per decade) in about a minute. ✅ It plots |Z| on a
logarithmic scale (yellow) and the phase ±90° (blue). Points where B/A is outside 0.03...0.97 are grey (mostly noise).
Tap the graph for a marker with f, |Z|, phase and R / C / L. A resonance is marked where the phase crosses zero. 🟡 (on
the device without parts; no real resonance seen yet)

![LCR meter: Sweep tab](../../images/variant-lcr-sweep.png)

## Open / Short calibration

The **Cal** tab removes the probes and leads from the reading:
1. **Short**: clips together, tap **Short**.
2. **Open**: clips apart, tap **Open**.
3. **Clear** forgets the calibration of the current Rref.

Each step measures the 5 standard frequencies. Every Rref has its own table. The correction is applied to the reading
and to the sweep points. Between the standard frequencies the nearest one is used, rescaled by frequency 🟡. An Open
reading far above Rref is not stored ("far above Rref, not needed"), so noise is not taken for a calibration ✅.

![LCR meter: Cal tab](../../images/variant-lcr-cal.png)

**The calibration lives in memory until power-off** (this variant does not write the disk). The PC can save it and load
it back: `dpos_lcr_cal(action="save", name=...)` / `"load"`. ✅

## Accuracy

The ADC has 8 bits; the meter fits amplitude and phase over about 47 000 samples, so it resolves better than one ADC
step. Expected in the good zone (B/A between about 3 % and 97 %): about ±1-2 % for |Z| and ±0.5-1° for the phase 🟡
(estimate, not measured on parts ❓).

- Accuracy drops fast when B/A is under 3 % or over 97 %: pick Rref close to |Z|. The meter says so.
- At 1 MHz and large |Z| the probe capacitance (about 10-15 pF at 10X) is noticeable: run the Open calibration.
- Very small ESR (under 0.1 Ω) and large L or C at low frequency are at the limit; the error estimate is shown, not hidden.
- Frequencies are limited to 100 Hz...1 MHz.

## From the PC

The same USB / Wi-Fi link and MCP server as [Factory + MCP10](factory-mcp10.md#from-the-pc). The oscilloscope, capture,
generator, analysis and logging tools work as there. The protocol analyzer tools are not in this variant.

| Tool | What it does | Checked |
|---|---|---|
| `dpos_lcr_view` | show the meter; frequency, Rref, kind, model, hold, tab (changes the generator output) | ✅ |
| `dpos_lcr_read` | the current reading: main and secondary values, Z, phase, accuracy | ✅ |
| `dpos_lcr_sweep` | start / stop / read the 25-point sweep | ✅ |
| `dpos_lcr_cal` | open / short / clear / read, save to and load from the PC | ✅ |
| `dpos_lcr_measure`, `dpos_lcr_calibrate` | the same measurement computed on the PC from two recorded channels | 🟡 |
| `dpos_log_start(sources=...)` | log readings over time on the PC | ✅ (as in MCP10) |

## Limits

- No real parts measured yet: treat the numbers as unverified until a check with known parts ❓.
- The settings the meter needs (generator, channels, timebase) are made by the meter; changing them in the factory menus
  disturbs the reading.
- Calibration and settings are not kept after power-off, unless the PC saves and restores them.
- No disk writes from the PC link
  ([patched-firmware.md](patched-firmware.md#the-two-variants-you-can-build)).

Next: [own-patched-build.md](own-patched-build.md)
