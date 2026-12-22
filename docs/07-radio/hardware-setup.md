# Set up the antenna, power and audio output for RADIO

What to connect to the device before you listen: antenna, choke, power source and the audio output. For readers who have
RADIO installed. Each item carries a confidence mark; the marks are explained in the
[root README](../../README.md#confidence-marks).

**Needs:** RADIO installed ([install-and-use.md](install-and-use.md)), an antenna with a BNC plug, an amplifier or an
active speaker with a line input.

> **Warning.** While the FPGA design loads, the generator output may sit near +3.5 V DC for seconds. Connect the
> amplifier only after the app has started (§4).

## 1. Antenna into CH2

- Plug the antenna into the **CH2** BNC. The app uses only CH2; CH1 stays free, for example to watch the audio output
  with a probe. ✅
- The type of the antenna used on the test unit was not recorded. ❓
- The CH2 input is 1 MΩ / 14 pF and has no 50 Ω setting. At 100–200 MHz the 14 pF alone is about 114–60 Ω of
  reactance, so the input behaves more like a small capacitor than like 1 MΩ. 🟡
- **Never feed a transmitter into CH2.** For a test signal use only a cable from an SDR at a software-reduced level,
  never a transmission over the air on broadcast frequencies.

## 2. Fit a choke from CH2 to ground

A bare antenna on the 1 MΩ input picks up slow interference (mains hum). The autorange must then choose a coarse V/div
range, and the signal disappears in the 8-bit quantisation. A choke across the input removes the hum:

| Power | Input | Interference on CH2 | Autorange | Result |
|---|---|---|---|---|
| USB charger | antenna only | **1.8–2.5 V p-p** | 500 mV/div | no stations |
| internal battery | antenna only | 350–410 mV p-p | 100 mV/div | one station at the threshold, C/N 1–3 dB |
| internal battery | **antenna + choke** | no `HUM` shown | — | **20 stations**, RADIOBOB C/N 21–23 dB, RDS OK; DAB+: no ensemble |
| **power bank** | **antenna + choke** | none | **5 mV/div** | **FM 21–23 stations, C/N ≈ 30 dB; DAB+ 7B with 12 services** |

All rows: test unit, same place, same antenna. ✅

- Connect the choke from the CH2 centre conductor to ground, across the input. At RF it is a high reactance; at mains
  frequencies it is close to a short circuit.
- The value of the choke used on the test unit was not recorded. ❓ Analysis suggests 0.47–0.68 µH. 🟡
- A 50 Ω or 75 Ω load (or a high-pass filter) across the input should also work, but was never tried. ❓
- When the app sees hum, the status bar shows `HUM` instead of `CH2`, and the message line alternates with
  `INPUT INTERFERENCE (hum) <n> mV p-p: add 50 ohm load`. Fit the choke (or a load).
- The source of the interference was not identified; most of it came with the USB charger connected. ❓

## 3. Power from the battery or a power bank, not the charger

- On the USB charger the interference was 5–7 times stronger (table above). Use the internal battery or a power
  bank. ✅
- Whether another power bank is just as clean is unknown. ❓
- The loader loads an FPGA design only with the battery at **50 % or more**.
- RADIO stops by itself after the battery has been at 1/10 for 30 s: audio fades out and switches off, the stream stops,
  and the message line shows `BATTERY 10 %: receiver and audio stopped - charge the device`. On low battery it also
  refuses an FM ↔ DAB+ mode change.
- The device has one USB port: it either charges or carries data, not both at once.

Battery rules for the whole device: [safety](../01-overview/safety.md).

## 4. Connect the audio output safely

The audio comes out of the **generator output BNC**; the device has no audio codec and no speaker. What is known about
that output:

| Property | Known | Mark |
|---|---|---|
| DAC | 14 bit, a 125 MS/s part; RADIO clocks it at 192 kHz | ✅ |
| Coupling | **DC-coupled**: the offset PWM passes straight to the output | ✅ |
| Output resistance | unknown; not in the manual | ❓ |
| Short-circuit protection, maximum current | unknown; assume there is none | ❓ |
| Level in RADIO | offset and amplitude PWM fixed at 2626 / 3990 → at most about **0.09 Vpp** at full scale into a high-impedance load (estimated from generator measurements) | 🟡 |
| During FPGA design load (2.8–3.8 s) | all FPGA pins float with pull-ups; the offset PWM goes to 1, so the output may sit near **+3.5 V DC** for seconds | 🟡 estimate, not measured |
| Clock failure | if the FPGA system clock stops, the PWMs freeze and the output may go to an extreme offset | 🟡 |
| Audio on the test unit | FM and DAB+ sound present, by ear; the audio equipment used was not recorded | ✅ sound, ❓ equipment |

The app treats the output as if anything could be connected (passive speaker, headphones, a short circuit). Follow these
rules:

1. Use an **amplifier or an active speaker with a line input**. The level is well under 0.1 Vpp, so a high-gain input
   helps. 🟡
2. Connect passive speakers or headphones only through a **series capacitor** or a small amplifier. A DC offset
   through a coil is harmful. 🟡
3. **Connect after the app has started and disconnect before you exit.** For the first 20 s after start the message
   line of every page shows `Output CH1 ~+3.5 V while starting: connect phones only now`. While the design loads the
   output can sit near +3.5 V, and no software can prevent that.
4. Never short the output to test it.

## 5. Volume and UNMUTE

- At start the output is **off** (DAC at mid-scale). It stays off after a scan and after you select a station.
- The only way to turn it on is the **UNMUTE** button **on the touch screen**. The app refuses UNMUTE requests from the
  PC link; `VOL +` / `VOL -` from the PC are allowed.
- Volume starts at **10 %**. `VOL +` steps by 2 % up to 20 %, then by 5 % up to 100 %. `VOL -` works the same way down,
  to a minimum of 2 %.
- Switching on ramps the sound up over 50 ms. MUTE, EXIT and low battery ramp it down over 20 ms and then switch the
  output off.
- A new station or service at the same sample rate keeps audio on, with a short fade. When the sample rate must change,
  audio goes off during the clock change and comes back by itself if it was on.
- An FM ↔ DAB+ mode change, MUTE, EXIT, low battery, an error or the FPGA watchdog turn audio off until you press
  UNMUTE again.
- At any volume, samples stay within `0x2000 ± 3000` codes in the app and again in the FPGA. ✅

If the generator settings are not the expected ones, UNMUTE shows `Audio output not available (generator setup)` and
the output stays off.

## 6. Probe on CH1 (optional)

CH1 can watch the audio output through a probe; the app does not use CH1. The FPGA source has an optional CH1 monitor
block, but it is not built into `0xF603`. ❓ Never used on the test unit.

Next: [install-and-use.md](install-and-use.md)
