# Build, pack and check an app

This page takes an app from source to an install folder that has passed its pin check. It uses the scope app `C1TEST` as
the worked example, and shows how to pack your own app and how to ship an FPGA design with it. It is for developers.
Installing the finished folder is on [../03-loader/apps.md](../03-loader/apps.md).

**Needs:** Linux, Arm GNU Toolchain 14.2.Rel1 ([../02-install/1-pc-setup.md](../02-install/1-pc-setup.md)), Python 3.11+
with the packages of `host/requirements.txt` (the pin check needs `capstone`). Commands run from the repository root.
Nothing on this page touches the device.

> **Warning.** A build that has not passed its pin check must not go to the device. Wrong pin writes can damage it.

## Low level: `mk.sh`

`mcpscope/tools/c1/app/mk.sh` compiles and links one app together with the core:

```sh
cd mcpscope/tools/c1/app
SKIP="$(grep -v '^#' SKIP | tr '\n' ' ')" sh mk.sh c1test
# -> build/c1test/app.bin  app.syms  app.lst  app.elf
```

- Sources: every `core/*.S` and `core/*.c`, `ff/ff.c` and `ff/ffunicode.c` (FatFs R0.16), and `apps/<APP>/*.c` and
  `*.S`. Files named in the `SKIP` environment variable are left out.
- Flags: `-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -nostdlib
  -ffunction-sections -fdata-sections -fno-stack-protector -Wall -Wextra -Werror -Icore -Iff` (full list in `mk.sh`).
  `rice.c`, `p1meas.c`, `fmeas.c` and `decim.c` also get NEON: `-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp`.
- Link: `ld -T core/app.ld --gc-sections --fatal-warnings` plus libgcc. The image `app.bin` is `.text` + `.data`.
- Toolchain: the `TC` prefix, by default `~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-`.
- Expected: the section sizes and the addresses of `plugin_init` (`43800000`), `__load_end`, `__bss_end`,
  `__heap_start`.

## Full build and packing: `build.py`

`mcpscope/tools/c1/app/build.py` builds and packs the `C1TEST` folder in five steps:

1. copies the sources (minus `SKIP`) into a fresh folder under `$DPOS_DATA/scratch/build/` (default `~/dpos-data`),
   which is always deleted afterwards;
2. runs `mk.sh` with the fixed toolchain (`tools/armtc.py`, root folder from `ARM_TC`);
3. writes the listing and section table that the pin check needs;
4. packs `APP.BIN` with `mkplugin.pack_app(..., flags=1)`;
5. writes `APP.INF` with `appinf.build`.

With `--icon FILE` it also puts the menu icon into the folder as `ICON.565` and adds `icon=ICON.565` and its `sum.` line
to `APP.INF`; the file must be exactly 4608 bytes ([app-folder.md](app-folder.md#icon565)). `APP.BIN` does not change.

Build the released `C1TEST` with the FAST design:

```sh
python3 mcpscope/tools/c1/app/build.py --out /abs/out/scope \
    --design release/C1TEST/FPGA/0000F2FA.FPG --design-gate mcpscope/ref/p6/int/gate_pins.json --design-kind FAST \
    --icon mcpscope/tools/c1/app/ICON.565
```

Expected in `/abs/out/scope/`: `app.bin`, `app.syms`, `app.elf`, `listing.lst`, `sections.txt`, `SOURCES.sha256`,
`SHA256SUMS`, and the install folder:

```text
C1TEST/APP.BIN
C1TEST/APP.INF
C1TEST/ICON.565
C1TEST/FPGA/0000F2FA.FPG
```

The tool prints the sha256 of each file. Expected (`mcpscope/ref/p10b/pkg/FILES_FOR_DEVICE.sha256`):

```text
86c2bafd47a6ceb54b6453c412239829a5fcae9e37e389b21294cd72389e9322  C1TEST/APP.BIN
90ca0292eebf223aa6775459f0de8fbe12ea61cafc4ef130cd576212bd2e3098  C1TEST/APP.INF
083a9945367d960eac9eecc43b25f4cc5bb64627d50422d7d11049167c4bb332  C1TEST/ICON.565
746587504f02fe5d9e8f8341a603eab8249555fef813eed11238edfd07909144  C1TEST/FPGA/0000F2FA.FPG
```

A rebuild of this repository's sources with Arm GNU Toolchain 14.2.Rel1 gives these four files byte for byte ✅. With
another toolchain version the bytes will differ.

The released folder has three more things for the menu of loader 3.0.0: `ICON.A4`, `ABOUT.TXT` and the
[menu fields](app-folder.md#menu-fields) in `APP.INF`, with a new tile name and description. Add them to your build:

```sh
.venv/bin/python mcpscope/tools/l3/appfolders/build.py C1TEST /abs/out/scope/C1TEST --out /abs/out/menu
```

Expected: `/abs/out/menu/C1TEST/` equals `release/C1TEST/` byte for byte ✅ (hashes in `release/SHA256SUMS`). The pin
check below runs on the folder without the menu fields; `APP.BIN` and the design are the same in both.

`build.py` refuses a design file that has no passing pin-check record with the same sha256 (`--design-gate`), and
`--design` and `--design-gate` only work together. `--design-kind` is `BASE` (default) or `FAST`.

**`build.py` is hardwired to `apps/c1test` and the folder `C1TEST`** (constants `APP_DIR`, `APP_NAME`, `INF` at the top
of the file). For your own app, change those constants in a copy, or pack by hand as below.

## Pack your own app by hand

1. Build it with `mk.sh` (above), for example as `apps/myapp/`.
2. Pack `APP.BIN`:
   ```sh
   mkdir -p /abs/out/MYAPP
   python3 tools/mkplugin.py app mcpscope/tools/c1/app/build/myapp/app.bin mcpscope/tools/c1/app/build/myapp/app.syms \
       /abs/out/MYAPP/APP.BIN --name "My app" --flags 1
   python3 tools/mkplugin.py check /abs/out/MYAPP/APP.BIN
   ```
   Expected: a line starting with `OK:`.
3. Write `APP.INF` with `appinf.build`:
   ```sh
   python3 - <<'EOF'
   import sys; sys.path[:0] = ['.', 'tools']
   from mcpscope.tools.l3 import appinf
   app = open('/abs/out/MYAPP/APP.BIN', 'rb').read()
   inf = appinf.build('My app', 'One line about it', '0.0.1', 'APP.BIN', {'APP.BIN': app}, cal='optional', tmp=0)
   open('/abs/out/MYAPP/APP.INF', 'wb').write(inf)
   EOF
   ```
   Check: the file has a `sum.APP.BIN=<length>,<CRC-32>` line. `build()` raises an error for anything the loader would
   call damaged. Its full signature is `build(name, text, version, firmware, files, icon=None, designs=None,
   default=None, cal=None, tmp=None)`; `files` maps every path in the folder to its bytes.

The same call with the `C1TEST` files (including `ICON.565`), `icon='ICON.565'`,
`designs={'FAST': 'FPGA/0000F2FA.FPG'}, default='FAST'` gives the `APP.INF` of `build.py` byte for byte.

After that, add an icon, a colour and a description for the menu if you like: [menu fields](app-folder.md#menu-fields).

The RADIO packers are a second, working example for an app that is not `C1TEST`: `radio/common/app/pack.py` (app without
a design) and `radio/common/pkg/mk_pkg.py` (folder with designs and icon). See
[../07-radio/build-and-test.md](../07-radio/build-and-test.md).

## Menu icons

The 96 × 96 icons of the loader 3.0.0 menu are in `mcpscope/tools/l3/appfolders/icons/`, as drawings (`.svg`) and as
arrays for `menufields.py` (`.npy`). Format and tool: [menu fields](app-folder.md#menu-fields). The icon of "Standard"
is built into the loader.

Loader 2.6.0 and older show the 48 × 48 `ICON.565`. `tools/icons/mkicons.py` draws the project's icons in this format.
It needs `numpy` and `pillow` (`host/requirements.txt`).

```sh
mkdir -p /abs/out/icons
python3 tools/icons/mkicons.py /abs/out/icons
```

Expected in `/abs/out/icons/`: `standard.565`, `c1test.565`, `mcp10.565` and `lcr.565` (4608 bytes each), with previews
`<name>_x1.png` (1:1) and `<name>_x5.png` (5×). `c1test.565` equals `mcpscope/tools/c1/app/ICON.565` byte for byte. An
icon goes into the folder with `build.py --icon`. Your own icon can come from any tool that writes 4608 bytes of RGB565,
low byte first.

## The pin check

The tools call it the "gate". It is mandatory before an app goes to the device.

```sh
python3 mcpscope/tools/c1/app/check/gate_c1.py --folder /abs/out/scope/C1TEST --out /abs/gate \
    --design release/C1TEST/FPGA/0000F2FA.FPG --design-gate mcpscope/ref/p6/int/gate_pins.json --design-kind FAST \
    --icon mcpscope/tools/c1/app/ICON.565 --cal-write --manual mcpscope/ref/p10b/pkg/pio_manual.txt
```

`--cal-write` is needed for any build that contains the calibration write (`core/caldisk.c`): only then are the SD pins
`PF0…PF5` allowed. The flag is refused if the build's `SOURCES.sha256` does not declare that write.
`--icon` is needed when the folder has an `ICON.565`: the rebuild must produce the same files as the folder.

What it does:

1. **Rebuild** from scratch and compare every file of your folder (`APP.BIN`, `APP.INF`, the icon and the designs) with
   the rebuilt one, byte for byte.
2. **Port E model test** on the same sources (`check/porte_run.py`, which drives
   `mcpscope/loader/check/porte/pemodel.c`): the bus rules of [device-rules.md](device-rules.md#the-fpga-bus-on-port-e),
   output clashes, pauses, `PE22`/`PE24`.
3. **pincheck** (`mcpscope/loader/check/pincheck/pincheck.py`) on the listing of the rebuilt ELF. It finds every write
   to a CPU port register.
4. **Pin table**: every port write is turned into pins and compared with the pin table of
   [device-rules.md](device-rules.md#cpu-pins-allwinner-r11--v3s). Writes whose value the listing does not show are
   explained in the manual file.
5. **Everything pincheck did not resolve** (Thumb libgcc, indirect calls, non-PIO peripherals) is classified by kind. An
   unknown kind is a failure.

Expected last line: `GATE VERDICT (steps 1, 2, 4, 5): passed`. "Passed" means steps 1, 2, 4 and 5 have no refusals.
pincheck's own verdict is printed on a separate line. For apps built from the core it is always a non-zero exit code,
because pincheck does not parse Thumb libgcc, the vector table or indirect calls. That is a known limitation of
pincheck, not a pass.

For the `C1TEST` build above, step 2 reports 0 violations, and pincheck finds 115 store sites to port registers.

### The manual file

Plain text, `#` starts a comment. Lines:

| Line | Meaning |
|---|---|
| `listing-sha256 <sha256>` | the listing this file explains; a file for another listing is refused |
| `pio ADDRESS WORD PIN=VALUE,… reason` | a port write: which pins it sets (`PE8=0`) or keeps (`PE16..PE31=r`, written as read) |
| `piox ADDRESS WORD REGISTER PINS reason` | a port write whose register pincheck only knows as "somewhere in the peripheral area" |
| `nonpio ADDRESS WORD reason` | a store that is not to a port register |
| `unvisited FUNCTION COUNT reason` | code pincheck did not reach, with the reason |

The manual file for the released `C1TEST` build is `mcpscope/ref/p10b/pkg/pio_manual.txt`; pass it with `--manual` as in
the command above. Its first line names the listing it explains (`listing-sha256`), so it fits only an unchanged
rebuild of the released sources. `mcpscope/ref/c1/b/pio_manual.txt` is a second example of the format; it belongs to
another listing and is refused for the released build. After you change the app, the listing changes: write a manual
file for your own listing, with one line for every site the check reports as unexplained.

### Port E model only

```sh
python3 mcpscope/tools/c1/app/check/porte_run.py                  # main code paths
python3 mcpscope/tools/c1/app/check/porte_run.py --target fast    # fast-write path of the FAST design
python3 mcpscope/tools/c1/app/check/porte_run.py --target power   # power-off path
```

## Ship an FPGA design with the app

1. **Pass the design's own pin check.** An FPGA design has a separate check of pins, directions, timing and simulation,
   which ends in a record file (JSON). See [fpga-build-and-check.md](fpga-build-and-check.md) and
   `mcpscope/tools/c1/firstload/gate.py`.
2. **Name it and list it.** The file is `FPGA/<USERCODE 8 hex>.FPG`; `APP.INF` gets `design.<KIND>=FPGA/….FPG` and
   `design_default=<KIND>`. `build.py --design FILE --design-gate GATE.json` does both and refuses a design without a
   passing record.
3. **Make it identify itself.** The design must answer the loader: `0x0001` = `A5 A5 5A 5A`, and at `0x006C` the
   signature "S9", the map version, a build number equal to the file name, and the checksum. **The loader refuses any
   other design.**
4. **Know how it is loaded.** At the start, the loader sends the file to the ESP module, which loads it into FPGA SRAM
   over JTAG (battery ≥ 50 %). The loader then identifies the design and passes `fpga_usercode` and `design_kind` in the
   boot-info block ([app-runtime.md](app-runtime.md#the-boot-info-block-dbi1-at-0x43700000)).

Without the ESP module an app with a design cannot start. An app without designs can.

## Third-party code in the app

| Code | Source | Licence |
|---|---|---|
| FatFs R0.16 with ChaN's patches 1 and 2 (`mcpscope/tools/c1/app/ff/`) | elm-chan.org | FatFs licence (BSD-style, 1 clause): `ff/LICENSE.txt`, `ff/SOURCE.md` |
| 16 × 32 font (`core/font.h`, generated) | Terminus font | SIL OFL 1.1 |

Register values of the Allwinner peripherals (USB MUSB, CSI, CCU) come from the V3s datasheet, from analysis of the
stock firmware, and from the Linux, U-Boot and TinyUSB drivers used as read-only references; the file headers name them
(for example the top of `core/usb_musb.c`). The full list is in [../../THIRD_PARTY.md](../../THIRD_PARTY.md).

Next: [example-app.md](example-app.md)
