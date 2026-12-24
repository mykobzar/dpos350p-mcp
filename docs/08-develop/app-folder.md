# Lay out an app folder

Every function you add to the device is one folder `/apps/<NAME>/` on the internal disk. This page describes that folder
and its files exactly, so that the loader shows your app as whole and starts it. It is for developers.

The reference sources are the loader's parser `mcpscope/loader/src/ldr_apps.c` with its limits in
`mcpscope/loader/src/ldr_apps.h`, the PC-side model and generator `mcpscope/tools/l3/appinf.py`, and the packer
`tools/mkplugin.py`.

## Layout on the internal disk

```text
/apps/
    <NAME>/                 one folder = one app
        APP.INF             description, file list with sums           (required, written LAST at install)
        APP.BIN             the program (the name is set by firmware=)  (required)
        ICON.A4             96 × 96 icon, loader 3.0.0                  (optional)
        ABOUT.TXT           description for the "i" panel, loader 3.0.0 (optional)
        ICON.565            48 × 48 icon, loader 2.6.0 and older        (optional)
        FPGA/               FPGA designs of this app                    (optional)
            0000F603.FPG    <USERCODE, 8 hex digits>.FPG
        CAL/                calibration files                           (optional, not listed in APP.INF)
            <SID 32 hex>_DEVICE.cal
            <SID 32 hex>_<build 8 hex>.cal
        TMP/                scratch folder, only if tmp=1               (optional)
```

| File | What | Required |
|---|---|---|
| `APP.BIN` | the program with a 64-byte header | yes |
| `APP.INF` | name, version, file list with lengths and CRC-32 | yes |
| `ICON.A4` | 96 × 96 menu icon of loader 3.0.0 | no |
| `ABOUT.TXT` | the description in the "i" panel of loader 3.0.0 | no |
| `ICON.565` | 48 × 48 menu icon of loader 2.6.0 and older | no |
| `FPGA/<USERCODE>.FPG` | an FPGA design the loader loads before the start | no |
| `CAL/<SID>_DEVICE.cal`, `CAL/<SID>_<build>.cal` | calibration of this unit, for the device and for one design build | no |

`<SID>` is the CPU's unique ID (32 hex digits), so a calibration file only applies to the unit it was made on.

The loader scans `/apps` itself every time it shows the menu. It has no built-in app list.

## Names and limits

| What | Rule |
|---|---|
| folder `<NAME>` | 1–8 characters `A–Z 0–9 _`, upper case only |
| file and subfolder names | `A–Z a–z 0–9 _ . -`, no spaces, up to 48 characters |
| full path | up to 128 bytes |
| never in any path | `.iso` (any case), `:`, `\`, `~`, `//`, `.` or `..` components, a trailing dot or space, bytes ≥ `0x80` |
| design file | `FPGA/<8 hex>.FPG`, 1 KB … 1 MB |
| calibration file | `CAL/<SID>_DEVICE.cal`, `CAL/<SID>_<build>.cal`, up to 256 KB |

The PC installer also refuses release files under `CAL/` or `TMP/`, files ending in `.new`, and paths of 100 characters
or more (`mcpscope/tools/l3/appinf.py`).

Limits: up to **32 apps** in the menu; up to **8** `design.*` lines per app; design kind names 1–15 characters `A–Z 0–9
_`.

## `APP.INF`

A text file of `key=value` lines, at most 2048 bytes.

- Characters `0x20`–`0x7E` only.
- Lines end with LF; a CR is allowed only directly before LF.
- Lines starting with `#` are skipped.
- The loader skips unknown keys. The PC installer is stricter and also refuses duplicate keys.

| Key | Required | Value |
|---|---|---|
| `format` | yes | `1` |
| `name` | yes | menu name, 1–31 characters |
| `text` | yes | one-line description, up to 60 characters |
| `version` | yes | up to 16 characters |
| `firmware` | yes | file name of the program in this folder (no `/`), normally `APP.BIN` |
| `icon` | no | file name of the 48 × 48 icon; loader 3.0.0 checks it but does not draw it |
| `icon96`, `color`, `data`, `about` | no | [menu fields](#menu-fields) of loader 3.0.0 |
| `design.<KIND>` | no | one line per FPGA design: `design.FAST=FPGA/0000F2FA.FPG` |
| `design_default` | if any `design.*` exists | the kind started from the menu; not allowed without designs |
| `cal` | no | `required` (refuse to start without calibration) or `optional` (default) |
| `tmp` | no | `1` if the app has a `TMP/` folder, `0` (default) |
| `sum.<path>` | yes, for the firmware, the icons, the description and every design | `<length in decimal>,<CRC-32 as 8 hex digits>` |

Loader 3.0.0 draws with its own font and shows every character that is allowed here. The generator below accepts fewer
in `name`, `text` and `version`: letters, digits, space and `! % ( ) * + , - . / : = ? _`, because older loaders have no
other glyphs.

The RADIO app's file (`release/RADIO/APP.INF`), as a real example:

```text
format=1
name=RADIO
text=FM/DAB+ receiver (RADIO FPGA design F603)
version=0.1.0
firmware=APP.BIN
icon=ICON.565
design.RADIO=FPGA/0000F603.FPG
design.RADIO_F602=FPGA/0000F602.FPG
design.RADIO_F601=FPGA/0000F601.FPG
design_default=RADIO
cal=optional
tmp=0
sum.APP.BIN=550068,7AF0F37F
sum.ICON.565=4608,FD0E07EA
sum.FPGA/0000F603.FPG=444426,C15DFA15
sum.FPGA/0000F602.FPG=444426,E4A0EF8D
sum.FPGA/0000F601.FPG=444426,8A5390A5
color=3
icon96=ICON.A4
sum.ICON.A4=4608,DA37C6E9
about=ABOUT.TXT
sum.ABOUT.TXT=730,2100579E
```

Do not write the file by hand. Generate it with `build()` in `mcpscope/tools/l3/appinf.py`: it computes the `sum.` lines
and applies the same checks as the installer. `mcpscope/tools/c1/app/build.py` and the RADIO packers do this. An example
call is on [app-build-and-check.md](app-build-and-check.md#pack-your-own-app-by-hand).

## Menu fields

Four optional keys give the app its look in the menu of loader 3.0.0. What each one looks like, with an example:
[../03-loader/apps.md](../03-loader/apps.md#what-the-menu-shows-for-an-app).

| Key | Value | If it is missing |
|---|---|---|
| `icon96` | file name, usually `ICON.A4`, with its `sum.` line | the "no icon" picture |
| `color` | one digit, 1–7 | grey tile |
| `data` | 1–30 characters `0x20`–`0x7E` | no `DATA` mark |
| `about` | file name, usually `ABOUT.TXT`, with its `sum.` line | no description text in the "i" panel |

- **`ICON.A4`:** exactly **4608 bytes**, no header. 96 × 96 pixels, 4 bits per pixel: the coverage 0–15 of one colour.
  Rows from the top, pixels from the left, the left pixel of a pair in the high four bits.
- **`ABOUT.TXT`:** 1–4096 bytes, characters `0x20`–`0x7E`, lines end with LF or CRLF. The loader joins lines that have
  no empty line between them into one paragraph, so put an empty line before every new paragraph and every list item.
- A wrong value, or a file that is missing or does not match its sum, only drops that field. It never makes the app
  "damaged". The general rules of `APP.INF` still apply, for example the limit of 2048 bytes.
- Loader 2.6.0 and older skip these keys, so one folder serves both.

The tool `mcpscope/tools/l3/menufields.py` adds the fields to a copy of a ready folder and computes the sums. The
builders do not write these keys: run it again after every rebuild of the app.

```sh
.venv/bin/python mcpscope/tools/l3/menufields.py /abs/out/MYAPP /abs/out/menu/MYAPP \
    --icon icon.npy --color 4 --data "Chip descriptions" --about about.txt
```

`icon.npy` is a 96 × 96 NumPy array with values 0–15. `--name` and `--text` replace the name and the short description.
The folder above `MYAPP` must exist, `MYAPP` in it must not. The folders of this project get their fields from
`mcpscope/tools/l3/appfolders/build.py`, with the icons and texts next to it.

## `ICON.565`

The icon of loader 2.6.0 and older. Loader 3.0.0 does not draw it.

- 48 × 48 pixels, RGB565 with the low byte first, rows top to bottom.
- Exactly **4608 bytes**, no header, no transparency.
- With a wrong length no icon is drawn; the app is not considered damaged.

## `APP.BIN`

Header version 2, 64 bytes, little-endian (`tools/mkplugin.py`):

| Offset | Field | Value |
|---|---|---|
| 0 | `magic` | `0x50434D44` ("DMCP") |
| 4 | `hdr_version` | `2` |
| 8 | `load_addr` | where the payload goes; the core uses `0x43800000` |
| 12 | `size` | payload bytes, non-zero, multiple of 4 |
| 16 | `entry` | offset of the entry point in the payload, `< size` |
| 20 | `sum` | 32-bit sum of all payload words |
| 24 | `fw_tag` | `0x20250619` (the stock firmware 2025-06-19) |
| 28 | `flags` | bit 0 = "takes over the device" (always set for core apps) |
| 32 | `name[32]` | UTF-8, NUL-padded, 1–31 bytes |
| 64 | payload | `.text` + `.data` of your ELF |

The app region is `0x43800000 ≤ load_addr` and `load_addr + size ≤ 0x43FF0000` (just under 8 MB, BSS and heap included).

Before a start, the loader checks:

- magic, version, region, size and entry;
- that the file length is `64 + size`;
- the length and CRC-32 of the whole file against `sum.` in `APP.INF`;
- the payload word sum.

`fw_tag` is checked by `mkplugin.py check`, not by the loader.

Pack and check:

```sh
python3 tools/mkplugin.py app build/myapp/app.bin build/myapp/app.syms /abs/out/MYAPP/APP.BIN --name "My app" --flags 1
python3 tools/mkplugin.py check /abs/out/MYAPP/APP.BIN
```

Expected from `check`: a line starting with `OK:` that shows the app name, payload size, `load 0x43800000`, `entry
+0x0`, `fw_tag 20250619` and `flags 0x1`.

The entry is the symbol `plugin_init` from `app.syms`. In Python, `mkplugin.pack_app(payload, entry, load, name, flags)`
does the same; `build.py` uses it.

## App states in the menu

| State | Menu | Start |
|---|---|---|
| whole | shown | yes |
| whole, but the default design is missing or bad | dimmed, `FPGA design missing` or `FPGA design damaged` | no |
| unfinished (no `APP.INF`) | dimmed, `Not fully installed` | no |
| damaged (bad `APP.INF`, missing file, wrong sum, bad header) | dimmed, `Damaged`; the PC gets the exact reason | no |
| not an app (wrong folder name, …) | hidden | — |

A folder whose `APP.INF` has `kind=stock-patch` is not an app but a variant of the factory firmware:
[../03-loader/patched-firmware.md](../03-loader/patched-firmware.md).

## FPGA designs and calibration

- A design file is the Gowin bitstream from the FPGA build (`impl/pnr/*.bin`), copied unchanged and named after its
  USERCODE. A typical size is 444 426 bytes. Building a design: [fpga-build-and-check.md](fpga-build-and-check.md).
- An app **may ship no design**. It then runs with whatever design is in the FPGA, which after power-on is the stock
  one.
- Calibration files are not listed in `APP.INF`. Each carries its own checksum. They are written by the PC installer
  (`installer.py cal`, see [../03-loader/apps.md](../03-loader/apps.md)) or by the app itself under the rule in
  [device-rules.md](device-rules.md#disk-writes). The loader hands them to the app in memory
  ([app-runtime.md](app-runtime.md)).

Next: [app-runtime.md](app-runtime.md)
