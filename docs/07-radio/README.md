# RADIO: FM/RDS and DAB+ receiver on the DPOS350P

RADIO is an app for the loader that turns the device into a broadcast receiver for FM (with RDS) and DAB+. This page is
for anyone with a device that has the loader and the ESP module: what RADIO does, how well it works, what is safe, and
where to read next. No PC is needed while it runs.

RADIO is an example of what the stack is for: each function of the device is a separate app in the loader menu, and
an app can bring its own FPGA design. RADIO brings the design `0xF603`; the loader loads it into the FPGA's SRAM when
you start the app, and switching the device off and on returns it to the stock design. "Standard" (the stock
oscilloscope) is not changed by installing or running RADIO.

- **Antenna → CH2 BNC.** The oscilloscope ADC samples the RF signal directly, at 800–950 MS/s. There is no tuner or
  mixer in front of it.
- **FPGA design RADIO (`0xF603`).** Digital down-conversion (NCO, mixer, CIC decimation) and a stream of IQ frames to
  the CPU.
- **CPU app `/apps/RADIO` (version 0.1.0).** An FM stereo/RDS demodulator, or a DAB+ demodulator with the faad2 AAC
  decoder. The touch screen shows station lists, texts and measurements.
- **Audio → generator output BNC.** 48 kS/s mono goes into an audio queue in the FPGA, then to the 14-bit generator
  DAC. Connect an amplifier or an active speaker there; read [hardware-setup.md](hardware-setup.md) first.

RADIO is licensed **GPL-2.0** as a whole, because it links faad2 (GPL-2.0-or-later). This licence is separate from the
rest of the repository; see [third-party.md](third-party.md).

> **Warning.** RADIO was verified on **one unit only** (the test unit), in one place, with one antenna. Some settings
> are constants measured on that unit. Read [known-issues.md](known-issues.md) §1 before you use it on yours.

## Status

Confidence marks are explained in the [root README](../../README.md#confidence-marks).

| Feature | State | Numbers | Verified on |
|---|---|---|---|
| FM reception with RDS | works | 20–23 stations in a scan; C/N up to 29.8 dB; RDS BLER 0 % | 1 unit |
| FM audio | works | heard by ear; output level not measured | 1 unit |
| DAB+ reception | works | ensemble 7B, 12 services; AAC OK 100 %; SNR 18.9–19.7 dB | 1 unit |
| DAB+ audio, DLS, DL Plus, slideshow | works | heard by ear; slideshow picture decoded | 1 unit |
| Reference-clock correction | works | measured error +184…+198 ppm, corrected by the app | 1 unit |
| Lane-delay calibration | partly | converges at 800 and 843 MS/s, not at 815 MS/s and some other rates | 1 unit |
| Audio output level, resistance, distortion | not there | never measured | not verified |
| Sensitivity in dBµV | not there | never measured | not verified |

## Pages

Read them in this order.

| Page | What it answers |
|---|---|
| [hardware-setup.md](hardware-setup.md) | Antenna, choke, battery or power bank, what to connect to the generator output, volume |
| [install-and-use.md](install-and-use.md) | Install `/apps/RADIO`, start it, use the screens, exit, remove |
| [known-issues.md](known-issues.md) | Constants tied to the test unit, open points, what is not supported |
| [how-it-works.md](how-it-works.md) | Signal chain: FPGA part, CPU part, sample-rate choice, calibrations, clock correction |
| [build-and-test.md](build-and-test.md) | Build the app and the FPGA design, PC tests, checks before the device |
| [third-party.md](third-party.md) | faad2, TJpgDec, the Terminus font; cross-check sources; versions, licences, sums |

## Screenshots

Screen captures from the test unit, read over the debug link, unless the caption says "mock-up".

| | |
|---|---|
| ![FM LIST page on the device: three columns of stations after a scan](../../images/radio-fm-list.png) | ![FM MAIN page on the device: RADIOBOB, STEREO, RDS, C/N 21 dB](../../images/radio-fm-main.png) |
| **FM LIST** (device screen capture): 21 stations after a scan. The selected station shows `ST RDS D46A Rock M`. | **FM MAIN** (device screen capture): RADIOBOB, STEREO, RDS OK, PI D46A, PTY Rock Music, C/N 21 dB. This capture comes from a build before the reference-clock and RT+ corrections. Two things differ from version 0.1.0: the frequency reads 101.20 MHz instead of 101.30 MHz, and ARTIST/TITLE are cut from the wrong part of the RadioText. |
| ![FM MEAS page on the device: level, C/N, pilot, deviation, RDS BLER, AF list](../../images/radio-fm-meas.png) | ![DAB+ MAIN page on the device: hr4 Rhein-Main with DL Plus text](../../images/radio-dab-main.png) |
| **FM MEAS** (device screen capture, same build as FM MAIN): level −35.2 dBFS, C/N 22.2 dB, pilot 8.9 %, deviation 74.4 kHz peak, RDS BLER 0.0 %, clock from RDS CT, AF list. | **DAB+ MAIN** (device screen capture): hr4 Rhein-Main, ensemble hr Radio, 7B 190.640 MHz, DAB+ 88 kbit/s EEP 3-A, SNR 19.7 dB, AAC OK 100 %, DL Plus ARTIST/TITLE. |
| ![DAB+ LIST page on the device: ensembles on the left, services on the right](../../images/radio-dab-list.png) | ![DIAG page mock-up: raw CH2 spectrum and waterfall](../../images/radio-diag-mockup.png) |
| **DAB+ LIST** (device screen capture): ensemble 7B with 12 services. 10A and 13B show 0 services; they are probably false locks ([known-issues.md](known-issues.md) §2). | **DIAG** page: **mock-up drawn on the PC with synthetic data, not a device capture.** The page on the device has the same layout: spectrum of the raw CH2 signal, waterfall, noise floor, ADC peak. |

The DAB+ MAIN page also showed the MOT slideshow (an album cover). That capture is not shown because it contains a
third-party picture.

## Results on the test unit

App version 0.1.0 (`APP.BIN` sha256 `f7696dc5…ab355d`), FPGA design `0xF603` (`0000F603.FPG` sha256 `edd6b91d…4aaf47`),
loader 2.4.0. Indoor antenna in CH2 with a choke from CH2 to ground ([hardware-setup.md](hardware-setup.md) §2).

| What | Result | Conditions |
|---|---|---|
| FM scan 87.5–108 MHz | **21–23 stations** | power bank, CH2 autorange settled at 5 mV/div |
| FM scan 87.5–108 MHz | **20 stations** | internal battery |
| FM, strong local station (RADIOBOB, 101.3 MHz) | **STEREO, RDS OK**, PI D46A, PS, PTY, RT, RT+, CT, AF; RDS BLER 0 % | — |
| C/N of that station | **29.7–29.8 dB** | power bank, 5 mV/div |
| C/N of that station | **21–23 dB** | internal battery |
| FM audio | sound present and normal, by ear | UNMUTE pressed on the screen |
| DAB+ scan, Band III (5A–13F, 38 blocks) | **ensemble 7B "hr Radio"** (190.640 MHz, −28/−29 dBFS), **12 services** | power bank |
| DAB+ service hr4 (DAB+ 88 kbit/s EEP 3-A) | **AAC OK 100 %, SNR 18.9–19.7 dB**, DLS text, DL Plus ARTIST/TITLE, slideshow picture decoded | power bank |
| DAB+ audio | sound present, by ear | UNMUTE pressed on the screen |
| CPU load (status bar) | FM **25 %**, DAB+ **53 %** | one Cortex-A7 at 1152 MHz |
| Reference clock of the unit | ADC clock **+184…+198 ppm** fast: +198.5 ppm and +184.3 ppm from FM RDS, +194.7 ppm from DAB | the app measures and corrects it itself; uncorrected, DAB+ found no ensemble |
| Frame transport | **22 011 IQ frames, 0 lost, 0 bad, 0 audio underruns**, longest register pause on the bus 1.9 ms | status after 334 s of running |

Without the choke and on the USB charger the results are much worse: no station at all, or one station at the
threshold. [hardware-setup.md](hardware-setup.md) §2 has the numbers.

**Not done:** sensitivity in dBµV, measurement of the audio output (resistance, level, distortion), a test on a second
device, a test in another place.

## Safety in one paragraph

The app writes only to the FPGA registers that the RADIO design defines. It never writes to the internal disk:
station lists, pictures and logs live in RAM, so every start begins with a new scan. The audio output is **off** at
start and stays off after a scan or a station change; only a finger on the **UNMUTE** button turns it on. The volume
starts at 10 %, and samples are limited to `0x2000 ± 3000` codes in the app and again in the FPGA. While the FPGA
design loads (2.8–3.8 s), the generator output is not controlled and may sit near +3.5 V DC 🟡. **Connect your
amplifier after the app has started, and disconnect it before you exit.** Details:
[hardware-setup.md](hardware-setup.md) §4. General rules for the device (battery, recovery):
[safety](../01-overview/safety.md), [recovery](../01-overview/recovery.md).

## Where the code is

| Repository path | Contents |
|---|---|
| `radio/common/app/` | CPU app: `radio/` (control, UI, audio), `fm/` (FM receiver), `dabmode/` (DAB+ mode), `dsp/`, `ui/`, `text/`, `cal/`, `link/`, `core/` (copy of the app core, see [core library](../08-develop/core-library.md)), host tests |
| `radio/fm/` | FM receiver in C (`c/`), its Python reference model (`model/`), Cortex-A7 emulator tests |
| `radio/dab/` | DAB/DAB+ receiver in C (`c/`), IQ → audio pipeline (`pipe/`), faad2 port (`aac/`), Python model (`model/`) |
| `radio/common/fpga/` | RADIO FPGA design (Verilog), copy of the base design, simulation benches, build script, pin-check records for `0xF603` |
| `radio/common/model/` | DDC study and bit-exact reference (`ddc.py`), test vectors, lane-delay calibration model |
| `radio/common/pkg/` | Packer of the `/apps/RADIO` folder, reference sha256 list |
| `radio/common/tools/` | `radio_pc` (status and screenshots over Wi-Fi, for debugging), ADALM-Pluto recording script |
| `radio/common/ui/` | Screen mock-ups and the script that draws them |
| `radio/LICENSE`, `radio/third_party/` | GPL-2.0 text; the OFL text of the Terminus font |

The build and test scripts use relative paths between `radio/common/`, `radio/fm/` and `radio/dab/`; keep that layout.

## Known limits

- Verified on one unit, in one place, with one antenna and one local DAB+ ensemble.
- Lane receive settings and allowed sample rates are tied to the test unit ([known-issues.md](known-issues.md) §1).
- Mono output only; no AM, no air band, no classic DAB (MP2); nothing is saved between starts
  ([known-issues.md](known-issues.md) §4).
- To leave RADIO you must switch the device off and on ([install-and-use.md](install-and-use.md) §4).

Next: [hardware-setup.md](hardware-setup.md)
