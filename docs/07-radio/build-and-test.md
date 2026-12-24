# Build and test RADIO

How to build the RADIO app and its FPGA design, run the PC tests, and run the checks that must pass before a build goes
to the device. For developers. Everything on this page runs on a PC only and does not contact the device. The
reference build was made on Debian (x86-64).

> **Warning.** Every changed build of the app or the design must pass the pin check (§5) before it goes to the device.
> A failed check means: do not install. Rules for the pins and the FPGA bus:
> [device rules](../08-develop/device-rules.md).

## 1. Tools

| Tool | Version | For |
|---|---|---|
| Arm GNU Toolchain `arm-none-eabi` | 14.2.Rel1 (gcc 14.2.1 20241119) | the app (`APP.BIN`), Cortex-A7 test images |
| host gcc | 14.2.0 (Debian) | host tests, with ASan/UBSan |
| Python 3 + numpy / scipy / matplotlib | 2.5.5 / 1.18.1 / 3.11.2 | reference models, test references, mock-ups |
| Python `unicorn` | 2.1.4 | Cortex-A7 emulator tests (instruction counts, NEON against scalar) |
| Icarus Verilog, Yosys (OSS CAD Suite) | iverilog 14.0 (devel), Yosys 0.70+344 | FPGA simulation benches, rough resource estimate |
| Gowin EDA | V1.9.12.04 | building the FPGA design (`0000F603.FPG`); needs a Gowin licence |
| PC tools of this repository | — | packing `APP.BIN` (header v2) and `APP.INF`, the pin check ([app build and check](../08-develop/app-build-and-check.md)) |

The scripts take tool locations from environment variables:

| Variable | Meaning |
|---|---|
| `TC` | toolchain prefix, for example `…/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-`. If unset, `mk.sh` uses `$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-` |
| `PY` | Python with numpy and scipy |
| `IV` | folder with `iverilog` and `vvp` |
| `PRIM` | Gowin `prim_sim.v` (optional; without it the table model is behavioural) |
| `REC` | your own IQ recordings (§4) |
| `S` | scratch folder for generated references |
| `GOWIN_HOME`, `GOWIN_LIBS` | Gowin EDA IDE folder and the folder with its shared libraries (`build_radio.sh`) |
| `DPOS_DATA` | data folder outside the repository (default `~/dpos-data`); the packer and the loader model read and write under its `scratch/` |

## 2. Build the app

```sh
cd radio/common/app
TC=/path/to/arm-none-eabi- sh mk.sh
```

`mk.sh` compiles the core, `radio/`, `dsp/`, `ui/`, `fm/`, `cal/`, `link/`, `text/` and the DAB+ chain (`dabmode/`,
`../../dab/c`, `../../dab/pipe`, faad2 from `../../dab/aac`). It builds with `-Werror`. The DSP files use NEON/VFP
(`softfp`); the rest uses soft float. Switch jump tables are disabled (`-fno-jump-tables`): code behind a jump table is
invisible to the pin check, so without them the check can follow all code. The app links at `0x43800000`; then
`pack.py` writes `out/RADIO/APP.BIN` and `out/RADIO/APP.INF`. This `APP.INF` names no FPGA design, so this folder alone
shows `NO DESIGN` on the device; the complete folder is made by the packer in §3.

Expected output: the section sizes, then the symbols `plugin_init`, `vectors`, `__load_end`, `__bss_end`,
`__heap_start`. `__bss_end` must stay at or below `0x43FF0000`. For the reference build: `.text` 547 784 bytes,
`__bss_end` `0x43C2C1E0`.

**Check:**

```sh
sha256sum out/RADIO/APP.BIN
```

Expected for the unchanged source: `f7696dc5d72ffbc6762937af38b94b11bec2a82606f6bb3f91ecc6d272ab355d`
(`radio/common/app/reference/SHA256SUMS`). Two builds in a row on the reference machine gave the same bytes; whether
another machine with the same toolchain gives the same hash was not tested. ❓

## 3. Build the FPGA design (needs Gowin)

```sh
cd radio/common/fpga
V=3 GOAL=area LOC=1 BD=20261224 bash build_radio.sh . \
    "${DPOS_DATA:-$HOME/dpos-data}/scratch/radio_build/F603_best" 1 1
```

- Arguments: source folder, build folder, place, route. The build folder must be outside the repository; the script
  refuses a folder inside it (exit code 8). The path above is where the packer looks for the design.
- `V=3` selects variant `0xF603`: in a copy of `radio.v` the script sets USERCODE `F603`, the generator PWM clock from
  the oscillator and the CH2 odd-slot input. Each substitution must hit exactly one line, otherwise the script stops
  (exit code 7). `V=1` and `V=2` build `0xF601` and `0xF602`.
- The pin file is the 24 mA ADC-clock variant of the base pin file, the same as in the FAST scope design. The script
  checks its sha256 and that it equals the base pin file plus the drive setting.
- `BD` (build date, `YYYYMMDD`) is written into the design's signature register and selects the placement. With these
  settings `impl/pnr/s.bin` has sha256 `edd6b91dca8ffd068601401bca7a5686540b6abf1c569f3d659ec124944aaf47`
  (`gates/F603_best_DESIGN.sha256`); two builds gave the same bytes.
- Timing must show at least +5 % margin on every clock (`gates/F603_best_timing.txt`; reference build: worst +9.6 %).

`base_eq.sh` shows that the base copy in `radio/common/fpga/base/` is unchanged: it builds the plain base design from
that copy and from the base sources, and the two bitstreams must match byte for byte (reference: `582c8b28…`).

```sh
bash radio/common/fpga/base_eq.sh
```

Exit code 0: match; 1: differ; 2: no build (licence or error).

**Packing the app folder.** `radio/common/pkg/mk_pkg.py` takes `out/RADIO/APP.BIN` and the design bitstreams, checks the
pin-check record of each design, writes `APP.INF` and `ICON.565`, names the bitstream `FPGA/0000F603.FPG` and writes
`FILES_FOR_DEVICE.sha256`; the folder goes to `radio/common/pkg/RADIO/`. It reproduces the program, the designs and
`ICON.565` of the released folder; the icon and description for the loader 3.0.0 menu are added afterwards with
`mcpscope/tools/l3/appfolders/build.py RADIO` ([menu fields](../08-develop/app-folder.md#menu-fields)). It requires the
reference `APP.BIN` and the reference builds of `0xF603`, `0xF602` and `0xF601`, and stops on any other hash. To pack a
changed build, use the general packer ([app build and check](../08-develop/app-build-and-check.md)).
`radio/common/pkg/verify_loader.py` runs the folder through a model of the loader's app list and start logic (install,
state "whole", choice of design, start, delete with the on-screen question).

## 4. Tests on the PC

Most end-to-end tests feed **real broadcast IQ recordings**. They were made with an ADALM-Pluto SDR
(`radio/common/tools/pluto_rec.py`) and are **not in the repository** (size, broadcast content). To run those tests,
record your own:

| Recording | Format |
|---|---|
| FM, one station | `int16 I, int16 Q` little-endian (`.cs16`), full scale ±2048, 1 MS/s, LO 250 kHz below the station; 15 s |
| DAB block | same format, 2.048 MS/s, centred on the block; 20 s |

Tests that check exact text (PS, RT, DLS) expect the stations of the reference recordings. With your own recordings,
compare the output by eye or update the expected strings. Tests marked "synthetic" need no recording.

| Command (from the repository root) | What it checks | Needs |
|---|---|---|
| `make -C radio/fm/c/test S=$S run` | FM in C against the Python model: RDS bit-exact (11 cases), filters, whole receiver on 20 synthetic cases | synthetic |
| `sh radio/fm/c/test/mut_rtp.sh $S` | 5 mutants of the RT+ rules; each must fail its own case | synthetic |
| `make -C radio/fm/c/test real` | FM on recordings (PI/PS/RT/RT+, stereo) | FM recordings |
| `sh radio/fm/c/emu/run.sh` | Cortex-A7 images in the emulator: NEON equals scalar bit for bit, instruction counts | synthetic + recording |
| `make -C radio/dab/c/test S=$S run` / `mut` | DAB in C against the Python model: sync, OFDM, FIC, MSC, PAD (6 tests); the mutant "±20 search" must fail | DAB recording |
| `sh radio/dab/pipe/mk.sh host && radio/dab/pipe/build/host/t_units` | resampler, audio rate, DAC codes | synthetic |
| `t_pipe`, `mkradio`, `pipe_emu.py` in `radio/dab/pipe/test/` | full IQ → audio pipeline against the reference, ppm drift, frame loss, Cortex-A7 cost | DAB recording |
| `sh radio/dab/aac/mk.sh` | faad2 port: host build, fault tests (memory exhaustion → error code, stack canary), Cortex-A7 image | AAC units written by `dab_host` from a DAB recording; reference `libfaad_fixed.so` built from upstream faad2 2.11.4 ([third-party.md](third-party.md)) |
| `sh radio/common/app/host/run_host.sh $OUT` | **whole app against a model of the RADIO design**: 34 scenarios plus mutants (list below) | FM + DAB recordings |
| `sh radio/common/app/host_dab/run.sh` | DAB+ mode of the app against the model | DAB recording |
| `sh radio/common/app/cal/test/run_host.sh` | lane-delay calibration in C against the Python model | synthetic |
| `sh radio/common/app/link/host/run_tests.sh` | PC link protocol and `radio_pc` against a fake ESP module | none |
| `sh radio/common/app/ui/run_host.sh` | the screen layer drawn on the PC equals the mock-ups pixel for pixel | none |
| `make -C radio/common/app/text/test` | character tables, TII | stored text data in `test/data/` (no IQ) |
| `bash radio/common/fpga/sim/run_ddc.sh` | DDC core bit-exact against the `radio/common/model/ddc.py` vectors, 6 mutants | vectors in `radio/common/model/vectors/` |
| `bash radio/common/fpga/sim/run_rad.sh` (about 8 min) | whole RADIO part: 6 scenarios bit-exact, 10 mutants | same |
| `bash radio/common/fpga/sim/run_ch2.sh` | real capture word and CH2 slot selection; the "`0xF602` layout" mutant must fail | none |
| `bash radio/common/fpga/sim/audio/run_aud.sh`, `ana/run_ana.sh`, `V=3 bash top/run_top.sh` | audio block (25 runs), generator PWM from the oscillator, the top level | none |

On every register write the app test (`run_host.sh`) checks that:

- audio is never on without UNMUTE;
- samples stay within ±3000 codes of mid-scale, and audio ramps down before it goes off;
- CLK1 is set only to 192 kHz and only once; CLK0 never changes during output and never exceeds 95 MHz;
- nothing is written outside the allowed registers;
- the input relays switch at most 5 times per second, and a bus pause lasts at most 3 ms;
- the state after exit is the safe one.

Reference results: all 34 app scenarios pass and every mutant is caught; the FM, DAB, pipeline, link and calibration
tests pass; the FPGA benches report "correct" and catch their mutants. The simulation records are in
`radio/common/fpga/gates/F603_run_*.txt`. Test suites of the whole repository: [tests](../08-develop/tests.md).

## 5. Checks before anything goes to the device

Every build of a design or an app passes a pin-and-direction check (the pin check; the tools call it "gate") before it
goes to the device. The general tools and rules: [app build and check](../08-develop/app-build-and-check.md),
[FPGA build and check](../08-develop/fpga-build-and-check.md).

**App check:**

```sh
cd radio/common/app
python3 check/gate_radio.py --folder out/RADIO --out /abs/gate-out --manual check/pio_manual.txt
```

It uses the scope app's check tool (`mcpscope/tools/c1/app/check/gate_c1.py`) unchanged, and runs four steps:

1. A rebuild gives identical bytes.
2. Port E test (the lines shared by the FPGA bus and the data stream): 0 violations.
3. Every place in the listing that writes a GPIO register is listed and checked by hand: 107 places plus 6 indirect
   ones (`check/pio_manual.txt`), 0 differences.
4. Instruction classes. For the reference build the tool reports "not passed" because of one false alarm: font data
   that the listing parser takes for code. `check/gate5_exception.txt` explains it; the exception is bound to the
   reference listing (sha256 `940b7fe7…d26ae0`) and is void for any other build.

**Design check** for `0xF603` (records in `radio/common/fpga/gates/F603_*`): pins (148 pins, 0 differences; wrapper
`radio/common/fpga/tools/pins_f6.py`), the PE0 timing window, the SSRAM / initial-value scan, and all simulations of §4.
On the test unit, after the first load of the design, a JTAG read-back of all 144 user pins against the expected state
showed 0 differences.

If you change the code, run the checks again. **A failed check means: do not install.**

Next: [third-party.md](third-party.md)
