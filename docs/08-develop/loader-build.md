# Build and check stage 0 and the loader

For developers who change stage 0 or the loader, the base that keeps "Standard" available and starts every app. It
covers the build, the reference hashes, the pin check every loader build must pass before it goes to the device, and the
loader's own model tests. Installing the prebuilt files needs none of this
([../02-install/README.md](../02-install/README.md)).

**Needs:** the ARM toolchain and the Python environment of [../02-install/1-pc-setup.md](../02-install/1-pc-setup.md).

> **Warning.** A loader build that has not passed the pin check of section 3 must not go to the device. A changed stage
> 0 must pass the stage-0 emulation on the patched `.iso` before flashing
> ([../02-install/3-stage0.md](../02-install/3-stage0.md#by-hand-with-your-own-stage-0-build)).

Run every command from the repository root.

## 1. Stage 0

Stage 0 is `patch/loader/loader.c`. The linker script `patch/loader/loader.ld` places it in the zero gap of the stock
image at `0x40093f00` (at most `0xfe0` bytes). The stock firmware addresses it calls are in `patch/loader/fw.h`.

```sh
cd patch/loader && sh build.sh && cd ../..
mkdir -p patch/build
cp patch/loader/loader.bin patch/build/loader.bin
sha256sum patch/build/loader.bin
```

Expected: 484 bytes, sha256 `c380a06af0f337dc68e6c64ebf84b4663d15273ccaa49c69518bd37d46215fcf`, the same as
`release/stage0/loader.bin`. The linker prints a warning about a LOAD segment with RWX permissions; it is expected.

Then continue with [../02-install/3-stage0.md](../02-install/3-stage0.md#by-hand-with-your-own-stage-0-build): the
one command of its step 1 if the hash is the one above, the steps by hand if you changed stage 0.

## 2. The loader

```sh
sh mcpscope/loader/build.sh "$PWD/build/loader"
python3 tools/mkplugin.py pack build/loader/loader.bin build/loader/loader.syms build/loader/DPOSMCP.BIN
python3 tools/mkplugin.py check build/loader/DPOSMCP.BIN
sha256sum build/loader/DPOSMCP.BIN
```

- `mcpscope/loader/build.sh` compiles `mcpscope/loader/src/loader.c`, which includes most of the other `src/*.c` files
  as one unit, then the screens `src/ldr_ui.c` and the drawing library `src/fnui/`, with
  `-marm -mcpu=cortex-a7 -mfloat-abi=soft -Os -ffreestanding -nostdlib … -Werror`. Linker script:
  `mcpscope/loader/src/loader.ld`.
- `tools/mkplugin.py pack` adds the 32-byte header that stage 0 checks. `check` repeats every condition of stage 0:
  - magic `DMCP` (`0x50434D44`);
  - load address `0x43100000`;
  - size not zero, a multiple of 4, at most 8 MB;
  - entry inside the payload;
  - 32-bit word sum of the payload.

  A file that passes `check` is accepted by stage 0. Stage 0 does not check `hdr_version`, `fw_tag` and `flags`; `check`
  reports wrong values there as packing mistakes.

Expected for version 3.0.0 (`mcpscope-ldr70`): `payload 142816 bytes`, file size **142 848 bytes**, sha256
`9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8`, equal to `release/loader/DPOSMCP.BIN`. A rebuild
from this repository gives the same file ✅. The hashes of all 58 source files are in `mcpscope/ref/l70/SOURCES.sha256`;
the record of the pin check is in `mcpscope/ref/l70/`. Earlier versions have their records in `mcpscope/ref/l60/`,
`mcpscope/ref/l41b/` and `mcpscope/ref/l41/`. The fonts of the menu are part of the loader (`src/fnui/fonts/`, a
derivative of Ubuntu Condensed under the Ubuntu Font Licence); the build needs no file from the stock firmware.

If your hash differs, your toolchain or sources differ. Do not install that file until you know why.

The version lives in `LDR_VERSION` and the build string in `PLUGIN_BUILD` in `mcpscope/loader/src/loader.c`. Change the
build string with every build you install, so that `info` and `--expect-version` can tell builds apart.

## 3. The pin check

Every CPU program build gets a check of pins and directions before it goes to the device. The tools call it the "gate"
(`mcpscope/loader/check/README.md`).

```sh
.venv/bin/python mcpscope/loader/check/gate.py check --loader-dir mcpscope/loader \
    --bin build/loader/DPOSMCP.BIN --notes NOTES.txt --out "$PWD/build/gate"
```

What it does:

1. **Rebuild.** It rebuilds the image from `mcpscope/loader/build.sh` and `src/` in a fresh scratch folder under
   `$DPOS_DATA/scratch/build/` (default `~/dpos-data/scratch/build/`), always deleted afterwards, with the toolchain at
   `~/opt/…` or in `ARM_TC`; `TC` has no effect. The rebuild must equal your `--bin` **byte for byte**.
2. **Port E test** (`mcpscope/loader/check/porte/`). It compiles the loader's own FPGA-bus code (`src/pe_bus.c`,
   `src/fpga_id.c`, `src/ldr_fpga.c`) for the PC and runs every PIO register access against a model of the registers and
   the board. The model checks the bus rules (the checker calls them `PE-1`…`PE-5`): no two outputs driving the same
   line, the order of strobes and pauses, and no access to the touch-controller pins `PE22`/`PE24`. Result for 3.0.0:
   **892 scenarios, 0 violations, 0 output clashes, 0 calls to stock FPGA-bus functions**.
3. **pincheck** (`mcpscope/loader/check/pincheck/`). It disassembles the rebuilt ELF with capstone, finds **every**
   store to any PIO port register, turns each store into pins and compares them with the pin table
   `pincheck/pins_s0.py`. Anything it cannot resolve is a failure. Result for 3.0.0: listing equals the image, coverage
   19 270/19 270 words, 18 PIO store sites, 0 mismatches, 0 unresolved, with the dated exception described below.

Expected: the last line is the gate verdict "passed", exit code 0. The rules the pins are checked against:
[device-rules.md](device-rules.md).

### The dated exception for the font and colour data

**The pin check passed loader 3.0.0 on 2026-12-24 only. From 2026-12-25 on it refuses every build of 3.0.0, also an
unchanged one, until the exception described here is reviewed again.**

- pincheck refuses any data word in the image that looks like the address of a peripheral register. Among the bytes of
  the fonts and colour tables of the screen library, 29 words look like that by chance.
- `mcpscope/loader/check/pincheck/kit_data.py` lets exactly these words pass. The exception names five tables, is bound
  to the length and the sha256 of each one, and is valid on one day, 2026-12-24. On any other day, or if a table
  changed, the words stay unresolved and the check does not pass.
- It rests on the finding that no code reads these tables as 32-bit words and uses them as addresses. The check lists
  the places a reviewer has to read for that; for 3.0.0 there are none.

What this means for you:

- **The released file.** The passed check is recorded in `mcpscope/ref/l70/` (`gate_check.txt`, `gate_pins.json`), bound
  to the sha256 of the file. Your own unchanged build has the same sha256, so the record covers it.
- **A changed loader.** There is no passed check for it. Someone other than the author has to review the exception for
  that build first. Do not install the build before that.

### The notes file

The loader calls some stock firmware functions (file system, drawing, touch, SPI). pincheck cannot see inside them, so
each call needs a written reason in a notes file. The hand-written reasons are in
`mcpscope/loader/check/pincheck/notes/fw_reasons.txt`. The complete notes file for a build is generated by
`mcpscope/loader/check/pincheck/mknotes.py`, which adds an automatic closure of each stock function computed from a
decompilation of the stock firmware.

❓ That decompilation is FNIRSI's code and is not in this repository, nor is the generated notes file of the reference
build. To run step 3 yourself you need your own decompilation of `eGON.EXE` (see `mknotes.py --help` and `fwcalls.py`).
Without it, steps 1 and 2 still run; step 3 reports the stock calls as unresolved and the gate verdict is "not passed",
whatever the date.

## 4. Model tests

`mcpscope/loader/tests/` (with `mcpscope/loader/host/`) compiles the real loader sources for the PC and runs them on a
model of the device disk built from FatFs R0.13c (`mcpscope/tools/l0/third_party/fatfs-r0.13c`). They cover:

- the menu: pages, touch, the "i" panel, messages and one-touch start (`test_menu_ui.py`, `test_ldr_ui.py`,
  `test_ldr_text.py`), and the menu fields of app folders (`test_menufields.py`);
- the build of the released image (`test_build_l70.py`) and the same replies to the PC as in 2.6.0
  (`test_pc_replies_260.py`, `test_pc_same_260.py`);
- on-screen questions, including the 2-second hold, timeouts and a finger already on the screen;
- a loader update with a link loss or a power cut after every disk write;
- the app list, app delete, the ESP module link and the Wi-Fi link.

```sh
.venv/bin/python -m pytest mcpscope/loader/tests -q --basetemp "$PWD/.pytest-loader"
```

Many tests start from an image of the device disk that is not shipped, so in a fresh clone they **skip or fail** ❓. What
a fresh clone cannot run: [tests.md](tests.md).
