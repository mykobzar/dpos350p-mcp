# Build and check the FAST FPGA design

How to build the FAST design from source, what result to expect, and which checks a design passes before it may go to
the device. For developers who change the design. Confidence marks are explained in the [root
README](../../README.md#confidence-marks). What the design does: [fpga-fast.md](fpga-fast.md).

> **Warning.** A design that has not passed the pin check can drive a CPU pin against an output and damage the device.
> No modified design goes to the device without the checks below. Pin and bus rules: [device-rules.md](device-rules.md).

## Toolchain

| Tool | Version | Notes |
|---|---|---|
| Gowin EDA for Linux, **Standard** edition | **V1.9.12.04** | needs a licence file from Gowin, bound to the network card (MAC) of the build machine. Command-line build through `gw_sh`, headless (`QT_QPA_PLATFORM=offscreen`, `DISPLAY` unset; the script does this) |
| Gowin EDA Education | V1.9.11.03 | ❓ never used to build FAST; whether it supports GW1N-9C with these options is not checked |
| Icarus Verilog | 14.0 (devel) | simulation benches in `mcpscope/tools/f1/`, `mcpscope/tools/f2/` |
| Apicula (from OSS CAD Suite build 2026-11-06) | 0.36.dev | used only to **read** Gowin bitstreams in the SSRAM check |
| Yosys 0.70, nextpnr-himbaechel 0.11.1, Apicula | OSS CAD Suite build 2026-11-06 | ❓ FAST has never been built with the open toolchain. nextpnr does not report timing of the I/O logic, and FAST depends on IODELAY, OSER8, ODDR, DCS and CLKDIV placement with tight margins |

## Build

1. Put all sources in one flat folder; the script expects that.
   ```sh
   mkdir -p build/fast-src
   cp mcpscope/fpga/*.v mcpscope/fpga/loc.cst mcpscope/fpga/fast/*.v \
      patch/fpga/scope/scope_eq176.cst patch/fpga/scope/scope_eq176_d24.cst build/fast-src/
   ```
2. Point the script at your Gowin install:
   - `GOWIN_HOME`: the Gowin EDA `IDE` folder (default `~/opt/fpga/gowin_std/IDE`);
   - `GOWIN_LIBS`: a folder of extra shared libraries the Gowin tools need on your system (default
     `~/opt/fpga/gowin_libs`).

   The same variables are used by `mcpscope/fpga/build_f1.sh` and `radio/common/fpga/build_radio.sh`.
3. Build with the options of the released design: place option 4, route option 1, map option 2, goal timing, and the
   fixed cells of the CPU output clock from `loc.cst` (`LOC=1`).
   ```sh
   LOC=1 GOAL=timing MAP=2 bash mcpscope/fpga/fast/build_f2.sh build/fast-src build/fast 4 1
   ```
4. Check the result. Expected: `build/fast/impl/pnr/s.bin` and `build/fast/DESIGN.sha256`. The released design has
   ```text
   746587504f02fe5d9e8f8341a603eab8249555fef813eed11238edfd07909144  impl/pnr/s.bin
   ```
   This is the same file as `release/C1TEST/FPGA/0000F2FA.FPG` (see `release/SHA256SUMS`). The app build packs `s.bin`
   under that name. If the build fails, `build/fast/err.txt` and `build/fast/log.txt` show the Gowin errors.

The script stops before Gowin runs if:

| Check | Exit code |
|---|---|
| `scope_eq176.cst` is not byte-identical to the reference (sha256 `e98bebdd6ea6a8bc7b42426461cd8c056e68f431ce54b07b7b090dfb7c52ca08`) | 3 |
| `scope_eq176_d24.cst` is not the reference (sha256 `2c6d5024125fb5a73c8616941d20b4d5700ccce74b581796cbfd2df8278a00f1`) or differs from `scope_eq176.cst` by anything other than `DRIVE=24` on `adc_clk[0..7]` | 3 |
| `loc.cst` contains more than the `INS_LOC` lines of the CPU output clock cells | 5 |
| the lane clock patterns in `fast.v` and `osnova.v` differ | 6 |
| the USERCODE in `fast.v` is missing or not unique | 7 |

The build writes `SOURCES.sha256` with the sums of every input file.

## Timing is tight

Gowin's placement depends on everything in the netlist, even the build-date constant (`0x20261211` in `fast.v`). In a
sweep of about 40 placements of the same RTL, with different options and date constants, one met the FAST timing check;
that one is the released design. If you change anything, expect to search placements again: vary the place and route
options and the date constant, and run the timing checks below on each result.

🟡 A rebuild with the same tool version, options and sources should give the same `s.bin`; check the sha256 above on your
machine.

## Pin check

Every design passes these checks before it goes to the device. The tools are in `mcpscope/tools/` and run as the Python
package `mcpscope.tools` from the repository root; the tools call this check "gate".

| Check | Tool |
|---|---|
| all 148 pins against the project's pin list; pin-file checksum; allowed build options | `python3 -m mcpscope.tools.c1.pins.pincheck build <build dir> --design <s.bin> --json <out>` |
| JTAG snapshot after the first load: the direction of every pin against the list | `python3 -m mcpscope.tools.c1.pins.pincheck snap <snapshot.npz>` |
| the conditions under which the design drives port E | `mcpscope/tools/f1/porte_scan.py` |
| no flip-flops in SSRAM-mode CFUs, and reset bits equal to INIT (Gowin V1.9.12.04 does not set them, which gives wrong values after load) | `mcpscope/tools/f1/ssram_scan.sh <build dir> <out>` |
| timing paths of FAST with the check's margin | `mcpscope/tools/f2/f2h_paths.py --fast <timing report>`, `mcpscope/tools/f1/timing_f1.py` |
| CPU output window from the SDF | `mcpscope/tools/f1/window_gate.sh`, `mcpscope/tools/f1/window_f12.py` |
| lane order and placement against a model at all clock duties | `mcpscope/tools/f2/lane_place.sh` (Icarus with the Gowin primitive models) |
| bit-exact simulation of frames, loader and stock-firmware reads | `mcpscope/tools/f1/run_sim.sh`, `mcpscope/tools/f2/ref_blk.py` |
| the pass record that the app build and the first load require | `mcpscope/tools/c1/firstload/gate.py` |

`pincheck.py` exits with 0 when there are no discrepancies, 1 when there are (each one is printed with their count), and
2 when its input files could not be read. It prints the sha256 of the checked design file.

The pass record is a JSON file `{"gate": "pins", "entries": [...]}`. An entry has the kind `fpga`, the design's sha256
and USERCODE, `"pins_gate": "pass"`, `"discrepancies": 0`, and the results of two separate runs of `pincheck.py`; the
full format is at the top of `gate.py`. The app build and the first load refuse a design whose sha256 has no passing
entry. Let a second person run the pin check on their own build before you write the record.

The Gowin primitive simulation models (`prim_sim.v`) come with the Gowin install and are not in this repository; point
the variable `PRIM` at them. Which benches cannot run in a fresh clone: [tests.md](tests.md).

## Ship the design

The design goes to the device inside an app folder, as `FPGA/<USERCODE>.FPG`, packed by the app build:
[app-build-and-check.md](app-build-and-check.md). The ESP module loads it when the loader starts the app.

Back: [08-develop](README.md)
