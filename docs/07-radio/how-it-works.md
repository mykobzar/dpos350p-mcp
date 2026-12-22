# How RADIO works

The signal chain of RADIO from the antenna to the audio output: the FPGA part, the CPU part, how the sample rate is
chosen, and the calibrations the app runs. For readers who want to understand the numbers on the screen, and for
developers. Confidence marks are explained in the [root README](../../README.md#confidence-marks).

![Signal chain of RADIO: antenna into CH2, ADC lanes, FPGA down-conversion and IQ frames, CPU demodulation, audio queue and generator DAC](../../images/radio-chain.svg)

*Signal chain of RADIO (drawing, not to scale).*

## 1. Direct RF sampling with the oscilloscope ADC

The device has four dual 8-bit ADCs (MXT2088, AD9288 class), which give eight interleaved "lanes". The sample rate is
`fs = 10 × CLK0`; CLK0 comes from an MS5351M clock synthesizer. The device's safe range is 800–1000 MS/s
([device rules](../08-develop/device-rules.md)); RADIO goes no higher than **950 MS/s**. ✅

RADIO runs the scope in **two-channel mode**, so CH2 gets four lanes and `fs_ch = fs / 2 = 400–475 MS/s`. ✅
FM (87.5–108 MHz) lies in the first Nyquist zone. DAB Band III (174–240 MHz) is close to or above `fs_ch / 2`, so the
upper blocks are received through their alias. The tuning arithmetic handles this; no extra hardware is involved. 🟡
In this mode the front end switches in its 150 MHz filter; how much it weakens Band III was never measured. ❓
CH1 stays free, for example to watch the audio output with a probe.

Two properties of the hardware shape everything below:

1. **Interleaving images.** The four CH2 lanes never match perfectly in delay, gain and offset, so each strong signal
   at `f` leaves images at `k·fs_ch/4 ± f`. A model with the measured delay spread (σ 0.28 ns) gives images at
   −18 dBc near 100 MHz and −12 dBc near 190 MHz. 🟡 The DDC cannot remove them. Two things fight them: the choice of
   `fs` (§4) and the lane-delay calibration (§5).
2. **The register bus and the data stream share the same CPU port lines.** Every register write pauses the IQ stream.
   The FPGA buffers frames to cover these pauses (§2.3). ✅

## 2. FPGA part: the RADIO design `0xF603`

Sources: `radio/common/fpga/` (Verilog). The design is a copy of the common base design (identification, bus, power
button, ADC capture, output to the CPU) plus the RADIO part `rad/rad_part.v`. The pin file and the port E output
conditions are the same as in the FAST scope design. Design rules and the pin check:
[device rules](../08-develop/device-rules.md), [FPGA build and check](../08-develop/fpga-build-and-check.md).

### 2.1 Selecting CH2 samples ✅

In two-channel mode one internal clock (SCLK = fs/16) carries a 16-sample word. The time order of its slots is
`3 6 2 5 1 4 0 7` (lane numbers), so CH1 and CH2 samples alternate. **CH2 sits on the odd slots** (lanes 6, 5, 4, 7).
`0xF603` (parameter `CH2ODD`) delivers eight consecutive CH2 samples per clock. The designs `0xF601` and `0xF602` take
the wrong slots and feed a CH1/CH2 mix into the DDC, which costs 8 dB on FM and 16–29 dB on DAB; the app refuses to run
with them.

### 2.2 DDC: NCO on every sample, then two CIC stages 🟡 (bit-exact in simulation ✅)

| Stage | What it does |
|---|---|
| NCO + mixer | A cos/−sin value for every input sample: table 1K × 18 in BSRAM, two reads per port, 16 × MULT9X9. The wanted frequency moves to exactly 0 Hz. |
| CIC1 ÷8 | Three stages of (1+z⁻¹)²/2 → one complex sample per SCLK (50–59 MS/s) |
| CIC2 ÷R2 | N = 4, R2 = 4…64; output rounded and saturated to 16-bit I/Q. FM uses R2 = 48 (1.04–1.24 MS/s); DAB uses R2 = 12–14 (4.2–4.45 MS/s) |

- A cheaper structure ("coarse shift by m·fs/8, fine NCO later") would leave 74 of the 206 FM channels without a usable
  `fs` (model study `radio/common/model/study.py`).
- With the NCO at the input, aliases inside the channel fall into CIC nulls: −78…−86 dB for FM and −68…−76 dB for
  DAB (model).
- The implementation adds noise 31–32 dB below the thermal noise in the channel (model).
- The Verilog core `rad/rad_ddc.v` matches the Python reference `ddc.run_R` in `radio/common/model/ddc.py` **bit for
  bit** on six vector sets, and catches every planted mutant (`radio/common/fpga/sim/run_ddc.sh`, `run_rad.sh`).

### 2.3 IQ frames to the CPU ✅

- One frame is one CSI line: 384 words of 16 bytes = **6 144 bytes**. A 16-byte header carries a magic number, frame
  type 4, a gap flag, the block number, a 40-bit time stamp, R2, the shift, the epoch and an XOR check. Then come
  **1 532 IQ samples** (int16, little-endian).
- A ring of 5 frames sits in BSRAM. A frame cut by a register pause is sent again with the same number. Lost frames
  are always whole frames and are counted (the number jumps).
- By design the stream survives register pauses of up to about 4.5 ms in FM and about 0.6 ms in DAB without loss. 🟡
  On the test unit: 0 lost frames out of 22 011. ✅
- A separate **raw CH2 snapshot** (6 128 consecutive CH2 samples) feeds the DIAG spectrum, the autorange and the
  lane calibration.

### 2.4 Audio queue to the generator DAC ✅ (simulation) / 🟡 (device: listened, not measured)

- The CPU writes 48 kS/s mono. The FPGA keeps a 2 048-sample queue and interpolates ×4 (CIC N = 3) to the DAC clock
  `CLK1 = 192 kHz`. The app sets CLK1 once, before the stream starts, and never changes it while audio runs.
- The FPGA clamps samples to **`0x2000 ± 3000`** codes, both when they enter the queue and when they leave it.
- Queue empty: fade to mid-scale in about 4.6 ms. No data for 100 ms: fade out (about 15 ms) and switch the output off.
- After the design loads, the output is **off** with the DAC at mid-scale. Only register `0x0900` bit 0 turns it on,
  and the app writes that bit only from the UNMUTE button.
- The generator's offset and amplitude PWM are fixed in the design (2626 / 3990). The app only reads them; if they
  differ, it refuses to turn audio on. With these values the estimated full-scale output is **at most 0.09 Vpp** into
  a high-impedance load. 🟡

### 2.5 Resources and timing of `0xF603` ✅ (Gowin report)

| Resource | Used |
|---|---|
| LUT + ALU | 4 718 + 1 961 |
| FF | 5 491 (80 %) |
| CLS | 4 026 (94 %) |
| BSRAM | 24 of 26 |
| DSP | 4 of 10 |

Timing margins are all +9.6 % or more (sclk +10.4 %, pclk +10.5 %, m3s +9.6 %). Pin check: 148 pins, 0 differences
from the reference, USERCODE `0x0000F603`. The records are in `radio/common/fpga/gates/F603_*`.

## 3. CPU part: the app `/apps/RADIO`

A bare-metal C program for the Cortex-A7. It uses the app core ([core library](../08-develop/core-library.md)) unchanged
and reaches the hardware only through the RADIO register map. It has no disk-write code, no USB and no SD driver. The
DSP files are built with NEON/VFP (`-mfloat-abi=softfp`); the rest uses soft float. The main loop polls the CSI ring,
the touch screen and the watchdog; heavy work is split into small steps.

### 3.1 FM (`radio/common/app/fm/`, the same code as `radio/fm/c/`)

1. Half-band ÷4 → 260–309 kS/s. AFC mixer, channel FIR, FM discriminator.
2. Measurements: level, C/N, multipath, frequency offset, peak deviation, MPX power (BS.412).
3. 19 kHz pilot PLL, stereo detection and blend. **Audio output is mono, (L+R)/2**, because the generator is one
   output.
4. RDS: 57 kHz demodulator, block sync and burst correction, groups 0A/0B/2A/2B/3A/4A, **RT+** (ODA; tags apply only to
   the RadioText they arrived with), **CT** (the device has no real-time clock, so the clock in the status bar comes
   from RDS or DAB), **AF** list, PTY, TP/TA.
5. 50 µs de-emphasis, resampler to 48 kHz with a ppm trim that keeps the audio queue 15–30 ms full.

On the PC the C code matches the Python model on 20 synthetic cases: RDS fields exact, stereo separation 45.6 dB, RDS
BLER 5 % at C/N 13.1 dB. On recordings of real stations it decodes PI, PS, RT and RT+. In the Cortex-A7 emulator the
NEON kernels match the scalar code bit for bit, at about 125 M instructions per second of signal (≈ 11 % of the
core). 🟡 On the device the status bar shows **25 % CPU** in FM. ✅

### 3.2 DAB+ (`radio/common/app/dabmode/`, `radio/dab/pipe/`, `radio/dab/c/`, `radio/dab/aac/`)

1. Resampling from the DDC rate to 2.048 MS/s (`dab/pipe`). The sample-clock loop follows the ADC clock drift.
2. Mode I sync on the null symbol. Integer frequency search **±64 carriers (±64 kHz)**. Fine CFO and SCO tracking.
3. FFT only of the symbols that are needed: phase reference, FIC, and the symbols that carry the chosen sub-channel.
   That is 15–20 FFTs per 96 ms frame instead of 76.
4. FIC: D-QPSK soft bits → Viterbi (NEON) → FIB CRC → ensemble and service list. MSC: time de-interleaving over 16
   CIFs, Viterbi, DAB+ super-frame with RS(120,110) → AAC units → **faad2** (HE-AAC v2, fixed point) → PCM → mono
   48 kHz.
5. PAD: DLS text, **DL Plus** (ARTIST/TITLE), **MOT slideshow** (baseline JPEG through TJpgDec, decoded a few lines per
   call). Time from FIG 0/10. TII decoding.
6. MEAS page values: SNR, MER, BER before and after Viterbi, RS corrections, AAC/FIC CRC rates, frequency offset in
   ppm, constellation, channel response, CIR / echo. Verified against the PC model ✅; on the device no capture of this
   page exists ❓.

On the PC, against the Python model and one recording of ensemble 7B: 489 of 489 AAC units match byte for byte, PCM
matches bit for bit, and the slideshow picture matches byte for byte. ✅ On the device the status bar shows **53 % CPU**
in DAB+. ✅

### 3.3 Character sets

DAB charset 0 (EBU Latin), RDS table E.1 and the TII patterns are built from ETSI EN 300 401 / TS 101 756 and the RDS
standard (`radio/common/app/text/`). welle.io and redsea were used only as independent cross-checks; their code is not
used ([third-party.md](third-party.md)).

## 4. Choosing the sample rate without local station tables ✅ (device) / 🟡 (rule)

The app carries **no table of local stations or levels**. It measures them at each start:

1. After autorange the app takes 4 raw CH2 snapshots at each of 950, 850 and 800 MS/s. It measures the level of every
   candidate: the FM 100 kHz grid, the DAB Band III blocks and the DVB-T channels K21…K48. The result is a level table
   **in RAM**.
2. For every wanted channel and every allowed `fs` it estimates noise plus interference in the channel: ADC noise,
   direct aliases, interleaving images `k·fs_ch/4 ± f` of the measured strong signals (with the calibrated or
   uncalibrated image level), and the lane-offset tones.
3. For each station it picks the `fs` with the largest margin. Within ±1 dB it keeps the current `fs` (no clock
   change); otherwise it takes the higher one. For a scan it covers all channels greedily with few clocks: about 4–5
   clock changes for an FM scan and 6 groups for the 38 DAB blocks (PC model).
4. Allowed `fs`: **800–850 and 950 MS/s** only, the clocks at which the lane receive settings were measured (§6).

If the start-up measurement finds nothing (empty band), all `fs` are equal and the scan still runs (PC scenario `b2`).

## 5. Lane-delay calibration from the antenna signal 🟡 (model ✅, device: converges at some rates)

The app takes short raw CH2 blocks while the DDC is stopped. It finds a strong FM carrier and measures the complex ratio
image/carrier at `k·fs_ch/4 ± f`, separately for +f and −f (cross-spectrum of image and carrier). This separates delay
from gain and gives all four lane delays at once. It then steps the lane clock delays (29 ps per step) in 2–3 rounds.

- Model on 30 random devices: residual delay σ 9 ps; image −18 → −42 dBc at 100 MHz. 🟡
- The calibration runs after every `fs` change and lives in RAM only. Any result other than OK rolls the steps back.
- On the test unit: OK at 800 MS/s (image −36.6 → −37.7 dBc) and 843 MS/s (−35.2 → −42.7 dBc); `not converged` at
  815 MS/s and some other rates ([known-issues.md](known-issues.md) §2). ✅

## 6. Settings applied after every clock change

- **Lane receive settings** (clock edge, "early" offset, duty, per-lane data and clock delays). Without them the
  design keeps its reset values, and rare 0/255 glitches appear around mid-scale. The values are **constants measured
  on the test unit** (`rf_ctl.c`, `RX_800` / `RX_850` / `RX_950`); read [known-issues.md](known-issues.md) §1.
- **Autorange** of the CH2 V/div from a series of snapshots (24 ms or more). It picks the finest range where no lane
  clips and the mean stays inside 48…208. Slow interference (mains hum) is detected and shown as `HUM` /
  `INPUT INTERFERENCE`. The input relays switch at most 5 times per second, with a 60 ms settle time.

## 7. Reference-clock correction ✅

The 25 MHz crystal of the test unit runs fast: the ADC clock was measured at **+184…+198 ppm**. Uncorrected, 101.3 MHz
shows up at 101.280 MHz, and a DAB block near 205 MHz is off by about −40 kHz. The app measures the error itself:

- FM: the carrier offset from the 100 kHz grid of a station with RDS. DAB: the frequency offset of the ensemble.
- An estimate is used only when a second observation (the next 2 s window, another station or an ensemble) confirms
  it within 25 ppm. Results outside **±250 ppm** are discarded; on the test unit one such estimate (13B, +343.9 ppm)
  was ignored.
- The correction goes **only into the DDC tuning word**. The nominal `fs` and everything derived from it stay
  unchanged, so audio does not drop when the correction is applied. ADC and DAC run from the same crystal, so the audio
  rate needs no correction.

Log lines (`correction x10` is in units of 0.1 ppm):

```text
ref clock (FM RDS): <f> kHz offset <Hz> Hz -> correction x10 <n> -> <ppm> ppm
ref clock (DAB): <f> kHz offset <Hz> Hz -> correction x10 <n> -> <ppm> ppm
```

On the test unit, for example, the line for 101300 kHz with offset −17405 Hz ended with a correction of 1843, that is
+184.3 ppm.

Next: [build-and-test.md](build-and-test.md)
