# RADIO: what is tied to the test unit, what is open, what is not supported

What to check before you run RADIO 0.1.0 (design `0xF603`) on another unit, and the limits that remain. For users and
developers. Everything here was seen on one unit in one place. Confidence marks are explained in the
[root README](../../README.md#confidence-marks).

## 1. Constants measured on the test unit

Read this before you try another unit.

| What | Why it matters | What to do |
|---|---|---|
| **Lane receive settings** (`radio/common/app/radio/rf_ctl.c`, constants `RX_800`, `RX_850`, `RX_950`: clock edge `0x66` / `0xCC`, "early" `0x91` / `0xB3`, per-lane clock delays, data delays) | Measured on the test unit by the scope's receive calibration. With wrong values the design keeps its reset values, and rare 0/255 glitches appear around mid-scale. Your unit may need other values. ❓ | Run the receive calibration of the scope app on your unit ([calibration](../05-scope/calibration.md)) and put your values into `rf_ctl.c`, then rebuild ([build-and-test.md](build-and-test.md)). The log line `rx set ok (<n>): fs <f> kHz, edge <e>, early <x>` and the value `glitch snaps 0` in the autorange log line show whether the settings fit. |
| Allowed sample rates: 800–850 and 950 MS/s | Limited to the clocks at which the receive settings above were measured | Keep these limits unless you have your own calibration |
| Reference-clock error | +184…+198 ppm on the test unit. The app measures and corrects it itself, up to ±250 ppm | On a unit with an error beyond ±250 ppm the correction is discarded. FM still tunes through its AFC; DAB+ copes with an offset of up to ±64 kHz. ❓ |

## 2. Open on the device

1. **Lane-delay calibration does not converge at some sample rates.** ✅ It reports OK at 800 and 843 MS/s and
   `not converged` at 815 MS/s and some other rates. The cause is not known. When it fails, the app rolls back to
   uncalibrated delays and plans the sample rate with the uncalibrated image level, so reception continues with weaker
   image suppression ([how-it-works.md](how-it-works.md) §5).
2. **Possible false DAB ensembles.** ✅ A scan also listed 10A (209.936 MHz, −48 dBFS) and 13B (232.496 MHz,
   −36 dBFS) as `ensemble (service list incomplete)` with 0 services. Their frequency offsets were +47 / −37 kHz, and
   they resynchronised on 49 of 55 and 40 of 45 frames. They are probably false locks of the ±64 kHz frequency search,
   or weak real ensembles. ❓
3. **The audio output was never measured** ❓: output resistance, level, distortion, the DC step at start, image tones
   near 192 kHz. The level figures in [hardware-setup.md](hardware-setup.md) §4 are estimates.
4. **Sensitivity in absolute units is unknown** ❓. There is no dBµV figure; the `AT INPUT` field on the MEAS page
   shows `--`.
5. **How much the 150 MHz filter of two-channel mode weakens Band III** was never measured ❓.
6. **Choke value and antenna type** were not recorded ❓ ([hardware-setup.md](hardware-setup.md) §2).
7. **The source of the mains interference** is not known ❓. It is strongest with the USB charger connected.

## 3. Open in the code

None of these is a hardware risk.

- The DAB mode switch (`rf_mode_dab`) contains a blocking wait (`scan_wait`).
- Writes to the generator PWM registers `0x0314` / `0x0316` have a narrow clock-domain margin in the design. The app
  never writes them, so there is no effect.
- The FPGA has no lane gain correction: it did not fit (FF 88.6 %). Gain mismatch is only estimated in the CPU.
- The pin-check tool reports one false alarm: font data in the listing that its parser takes for code. The exception
  and its reason are in `radio/common/app/check/gate5_exception.txt` ([build-and-test.md](build-and-test.md) §5).
- Never tried: reception far from transmitters, other countries' band plans (the FM grid is 100 kHz and the scan covers
  87.5–108 MHz), DAB+ ensembles other than the one local ensemble.

## 4. Not supported

- **Stereo output**: there is one generator output. FM stereo is detected and shown, but the output is (L+R)/2.
- **AM and the air band.**
- **Classic DAB (MP2)**: such services are listed but not played; the app shows
  `DAB (MP2) service: not supported, DAB+ only`.
- **Saving station lists or settings**: the app never writes to the internal disk, so every start scans again.
- **PNG or progressive-JPEG slideshow pictures**: they are counted and skipped.

Next: [how-it-works.md](how-it-works.md)
