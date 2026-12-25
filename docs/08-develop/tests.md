# Run the PC test suites

This page lists the test suites that run on the PC without the device, how to start them, and what a fresh clone of this
repository cannot run. It is for developers who change the loader, an app, the PC side, an FPGA design, the ESP module
firmware or RADIO. These suites are not needed to install or use anything.

**Needs:** the Python environment of [../02-install/1-pc-setup.md](../02-install/1-pc-setup.md) (`pytest`, `capstone`,
`unicorn`, `numpy` from `host/requirements.txt`), the ARM toolchain for suites that compile device code, `gcc` for the C
models. Commands run from the repository root.

## Give pytest its own temporary folder

The tests write many temporary files. Always pass `--basetemp` with a folder of your own, on a disk with room:

```sh
python3 -m pytest -q <suite> --basetemp "$PWD/.pytest-tmp"
```

Build helpers also put temporary folders under `$DPOS_DATA/scratch/` (default `~/dpos-data`) and delete them afterwards.

## Suites

| Part | Command | What it covers |
|---|---|---|
| loader | `python3 -m pytest -q mcpscope/loader/tests mcpscope/loader/check --basetemp …` | the real loader sources compiled for the PC (`mcpscope/loader/host/`) and run on a model of the internal disk built with FatFs R0.13c (`mcpscope/tools/l0/third_party/fatfs-r0.13c`): menu with pages, "i" panel and one-touch start; on-screen questions with the 2-second hold, timeouts and a finger already on the screen; loader update with a link loss or power cut after every disk write; app list and app delete; the ESP channel and the Wi-Fi channel; the loader's own check tools |
| app (`C1TEST` and the core) | `python3 -m pytest -q mcpscope/tools/c1/app/tests mcpscope/tools/c1/scen/tests --basetemp …` | static checks of the core and the build, port E model mutants, calibration disk writes, frequency measurement, USB interrupts; scenario logic. With `C1_REBUILD=1` the static suite also rebuilds the app twice and compares the bytes |
| app tools | `python3 -m pytest -q mcpscope/tools/c1/firstload/tests mcpscope/tools/c1/pins/tests mcpscope/tools/c1/sim mcpscope/tools/c1/ref --basetemp …` | FPGA first-load check and its record, pin tools, loader-signature and service models |
| Service app | `python3 -m pytest -q mcpscope/tools/service --basetemp …` | the app's screens, backup, restore and recovery code on models of the flash and the disk, its pin check, the PC programs against fake devices |
| install and link tools | `python3 -m pytest -q mcpscope/tools/l1/tests mcpscope/tools/l2/tests mcpscope/tools/l3/tests mcpscope/tools/l4/tests mcpscope/tools/m0/tests mcpscope/tools/wifi/tests mcpscope/tools/tests --basetemp …` | `APP.INF` model, installer order and refusals, loader update over USB and Wi-Fi, disk backup, ESP module tools |
| PC side and MCP | `python3 -m pytest -q host/tests --basetemp …` | protocol 2.4 codec, `DPS2` streams, USB and UDP transports, the MCP server against a fake device, stage-0 emulation |
| MCP, offline only | `python3 -m pytest -q host/tests/test_p10_z2.py host/tests/test_dpos2_mcp2.py --basetemp …` | the quick check from [../06-mcp/install.md](../06-mcp/install.md) |
| stage 0 | see [../02-install/3-stage0.md](../02-install/3-stage0.md) | the patched `.iso` and stage 0 in the Unicorn emulator; mandatory before flashing |
| FPGA designs | `bash mcpscope/tools/f1/run_sim.sh`, `python3 -m pytest -q mcpscope/tools/f2/tests …`, other benches in `mcpscope/tools/f1/` and `f2/` | simulation benches and timing/placement checks; see [fpga-build-and-check.md](fpga-build-and-check.md) |
| ESP module firmware | `cd mcpscope/esp && ./test/run_tests.sh && ./test/lines/run.sh` | fan, key, network and update logic with gcc + ASan/UBSan; the line rules; expected results on [../04-esp32/8-verification.md](../04-esp32/8-verification.md) |
| RADIO | see [../07-radio/build-and-test.md](../07-radio/build-and-test.md) | FM and DAB+ in C against Python models, the app against a model of its FPGA design, FPGA benches |

## What a fresh clone cannot run

The repository does not include some reference files the suites compare against, or tools with their own licence. These
tests skip or fail in a fresh clone. That says nothing about the published builds, whose hashes are checked on
[app-build-and-check.md](app-build-and-check.md) and [loader-build.md](loader-build.md).

| Suite or tool | What happens | Why |
|---|---|---|
| loader tests (`mcpscope/loader/tests`) | many tests skip or fail ❓ | they start from a saved disk image that holds a previous loader, and from saved build outputs; these are not in the repository |
| tests of the firmware variants (`mcpscope/loader/tests/test_stockpatch*.py`) | the logic tests run on synthetic data; the others are skipped | they need your own factory `.iso` and the patched base `.iso` ([../02-install/3-stage0.md](../02-install/3-stage0.md)); the restart tests also need a built loader (`SP_LDR_DIR=build/loader`) and your own copy of the boot loader as `dpos350p/ref/boot/bt0.bin` |
| `mcpscope/tools/c1/app/tests/test_app_static.py` | about ten tests fail ❓ | they compare with saved reference builds (`mcpscope/ref/f1/b/build*`, `mcpscope/ref/f2/u8/base/build`) and with the sources the core was copied from (`fw/core`), and one expects a review note `core/usb_musb_review.md`; none of these are in the repository. The other tests in that folder do not depend on them |
| `gate_c1.py` on a changed app | steps 4 and 5 do not pass until you supply a manual file for your listing | a manual file is bound to one listing by its sha256. The file for the released `C1TEST` is `mcpscope/ref/p10b/pkg/pio_manual.txt`; how to run the check: [app-build-and-check.md](app-build-and-check.md#the-pin-check) |
| loader pin check, step 3 | cannot pass | it needs your own decompilation notes of the stock `eGON.EXE`, and for loader 3.0.0 a renewed [exception for the font data](loader-build.md#the-dated-exception-for-the-font-and-colour-data), which was valid on 2026-12-24 only |
| `f1/run_sim.sh`, `f1/out_eq.sh`, `f1/fifo_eq.sh`, `f1/lane_dir.sh`, `f1/pe0_dir.sh`, `f2/cdc_sim.sh`, `f2/lane_place.sh`, `f2/u_gates.sh` | stop at the step that builds an old version of a file for comparison | they read that version with `git show <commit>:…`; those commits are not in this repository |
| stock-firmware scenarios of `f1/run_sim.sh` (`stock1000`, `stock0`), `f1/stock_trace.py` | not there; `f1/test_traces.py` is skipped | the model was written from the decompiled stock firmware and is not included |
| FPGA simulation with Gowin primitives | needs `PRIM` | Gowin `prim_sim.v` is part of Gowin EDA and not included |
| two tests of `host/tests/test_stage0_emu.py` | must be deselected; `tools/make_stage0_iso.py` does it itself | they compare with a first patched image that is not included ([../02-install/3-stage0.md](../02-install/3-stage0.md)) |
| stage-0 emulation (`host/tests/test_stage0_emu.py`) | errors with "file not found" until you follow [../02-install/3-stage0.md](../02-install/3-stage0.md); errors at import, and is never skipped, in a Python without `unicorn` | it needs your own official update file `DPOS350P-FNIRSI-2025619.iso`, the patched `.iso` and the test plugin built from it |
| two tests of `host/tests/test_make_stage0_iso.py` | skipped | they need your own official update file at `dpos350p/fw/DPOS350P-FNIRSI-2025619.iso` or at the path in `DPOS_STAGE0_STOCK` |
| RADIO tests that check exact station text | need recordings | they expect recordings of specific stations; see [../07-radio/build-and-test.md](../07-radio/build-and-test.md) |

## Tool locations

The FPGA benches find their tools through `IV` (folder with `iverilog` and `vvp`, default
`~/opt/fpga/oss-cad-suite/bin`), `PRIM`, `GOWIN_HOME` and `GOWIN_LIBS`; the build helpers through `ARM_TC`, `TC` and
`DPOS_DATA`. The full table is in [README.md](README.md#tool-locations).
